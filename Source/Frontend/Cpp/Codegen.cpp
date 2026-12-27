// 模块 IR 生成（#18 F4）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性。符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
// 跨文件引用在链接时解析；无函数文件仍返回骨架阶段的空模块文本。
#include "Codegen.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"

namespace rp::cli {

    namespace {

        // 段名/名字编码为 LLVM 安全标识符片段：`.` 与 `$` 转义，其余非 [$A-Za-z0-9_] 字节十六进制转义
        std::string escapeSymbol(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 4);
            char buf[8];
            for (const unsigned char c : text) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
                    out += (char)c;
                } else if (c == '.') {
                    out += "$d";
                } else if (c == '$') {
                    out += "$s";
                } else {
                    std::snprintf(buf, sizeof(buf), "$x%02x", (unsigned)c);
                    out += buf;
                }
            }
            return out;
        }

        std::string pathTag(const std::filesystem::path& path) {
            return rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, path.string())).substr(0, 8);
        }

        // 函数的确定性符号名：段落顶层 rpF$<段落>$<名字>；文件顶层带文件路径短标签（同名文件
        // 分属不同目录时不冲突）；嵌套函数在外层符号后追加 $名字链。
        std::string functionSymbol(const rp::modules::System& system, int fileId, int funcIdx) {
            const std::filesystem::path& path = system.filePaths()[(size_t)fileId];
            const rp::modules::ParsedFile& pf = system.file(path).parsed;
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)funcIdx];
            if (fn.parentFunc >= 0) {
                return functionSymbol(system, fileId, fn.parentFunc) + "$" + escapeSymbol(fn.name);
            }
            if (fn.segment.empty()) {
                return "rpF$" + escapeSymbol(pf.stem) + "$h" + pathTag(path) + "$" + escapeSymbol(fn.name);
            }
            return "rpF$" + escapeSymbol(fn.segment) + "$" + escapeSymbol(fn.name);
        }

        const rp::modules::FunctionDecl& functionAt(const rp::modules::System& system, int fileId, int funcIdx) {
            return system.file(system.filePaths()[(size_t)fileId]).parsed.functions[(size_t)funcIdx];
        }

    }  // namespace

    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable) {
        const rp::modules::ParsedFile& pf = file.parsed;
        bool hasTopCall = false;
        for (const rp::modules::CallSite& call : pf.calls) {
            if (call.enclosingFunc < 0 && call.targetFunc >= 0) hasTopCall = true;
        }
        if (pf.functions.empty() && !hasTopCall) return "; rp 预编译模块\n";

        std::string ir = "; rp module\n";
        // 符号缓存与调用分桶：万级函数/调用时逐个函数全量扫 calls 与逐次重拼符号（含父链递归
        // 与路径哈希）是平方项；桶与缓存只改遍历方式，生成字节与旧版逐项一致。
        std::unordered_map<long long, std::string> symCache;
        const auto symOf = [&](int fid, int fi) -> const std::string& {
            const long long key = ((long long)fid << 32) | (unsigned int)(fi + 1);
            const auto it = symCache.find(key);
            if (it != symCache.end()) return it->second;
            return symCache.emplace(key, functionSymbol(system, fid, fi)).first->second;
        };
        std::vector<std::vector<int>> callsByFunc(pf.functions.size());
        for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
            const int enc = pf.calls[(size_t)ci].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) callsByFunc[(size_t)enc].push_back(ci);
        }
        // 跨文件被调函数的声明（导出的默认可见；未导出但同段跨文件调用的用 hidden，
        // 可静态链接不可见于动态符号表）。本文件定义的符号无需声明。
        {
            std::unordered_set<std::string> declared;
            for (const rp::modules::CallSite& call : pf.calls) {
                if (call.targetFunc < 0 || call.targetFile == pf.fileId) continue;
                const std::string& sym = symOf(call.targetFile, call.targetFunc);
                if (!declared.insert(sym).second) continue;
                ir += functionAt(system, call.targetFile, call.targetFunc).exported ? "declare void @" : "declare hidden void @";
                ir += sym;
                ir += "()\n";
            }
        }
        // 函数定义：函数体中已解析的调用按扫描顺序生成 call（嵌套定义各成其函数）
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)fi];
            const char* linkage = fn.parentFunc >= 0 ? "define internal void @" : (fn.exported ? "define void @" : "define hidden void @");
            ir += linkage;
            ir += symOf(pf.fileId, fi);
            ir += "() {\nentry:\n";
            for (const int ci : callsByFunc[(size_t)fi]) {
                const rp::modules::CallSite& call = pf.calls[(size_t)ci];
                if (call.targetFunc < 0) continue;
                ir += "  call void @";
                ir += symOf(call.targetFile, call.targetFunc);
                ir += "()\n";
            }
            ir += "  ret void\n}\n";
        }
        // 顶层调用：每文件一次的初始化（全部已解析的顶层调用按序执行），经 global_ctors
        // 在可执行程序启动/.so 装载时运行（与 12 篇“被导入时执行顶层语句”同口径）。
        // 块 priority（09.6 篇）决定本文件内的执行顺序：数字小者先、无 priority 排显式之后、
        // 同级保书写序；文件内无任何 priority 时与扫描序逐项一致（输出字节不变）。
        if (hasTopCall) {
            const std::string initSym = "rpInit$" + escapeSymbol(pf.stem) + "$h" + pathTag(pf.path);
            std::vector<const rp::modules::CallSite*> topCalls;
            for (const rp::modules::CallSite& call : pf.calls) {
                if (call.enclosingFunc >= 0 || call.targetFunc < 0) continue;
                topCalls.push_back(&call);
            }
            bool anyPriority = false;
            for (const rp::modules::DeclaredModule& decl : pf.declared) {
                if (decl.priority >= 0) { anyPriority = true; break; }
            }
            if (anyPriority) {
                std::unordered_map<std::string, int> segPriority;
                std::vector<std::string> fullNames(pf.declared.size());
                for (size_t di = 0; di < pf.declared.size(); ++di) {
                    const rp::modules::DeclaredModule& decl = pf.declared[di];
                    fullNames[di] = decl.parent >= 0 ? fullNames[(size_t)decl.parent] + "." + decl.segment : decl.segment;
                    if (decl.priority >= 0) segPriority.emplace(fullNames[di], decl.priority);
                }
                const auto keyOf = [&](const rp::modules::CallSite& call) {
                    const auto it = segPriority.find(call.segment);
                    return it == segPriority.end() ? INT_MAX : it->second;
                };
                std::stable_sort(topCalls.begin(), topCalls.end(),
                                 [&](const rp::modules::CallSite* a, const rp::modules::CallSite* b) { return keyOf(*a) < keyOf(*b); });
            }
            ir += "define internal void @";
            ir += initSym;
            ir += "() {\nentry:\n";
            for (const rp::modules::CallSite* call : topCalls) {
                ir += "  call void @";
                ir += symOf(call->targetFile, call->targetFunc);
                ir += "()\n";
            }
            ir += "  ret void\n}\n";
            ir += "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @";
            ir += initSym;
            ir += ", ptr null }]\n";
        }
        // C 入口（内部符号，不需用户定义任何特殊函数）：入口文件的顶层调用已由
        // global_ctors 在启动时执行；编可执行程序时补一个只返回 0 的入口使链接成立，
        // 函数名叫什么都与入口无关（叫 main 的函数也只是普通函数，被顶层调用到才执行）。
        if (isEntry && (forExecutable || hasTopCall)) {
            ir += "define i32 @main() {\nentry:\n  ret i32 0\n}\n";
        }
        return ir;
    }

}  // namespace rp::cli
