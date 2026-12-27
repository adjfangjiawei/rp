// 模块 IR 生成（#18 F4 + #20）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性；变量声明/赋值按绑定生成全局单元存取（块变量/真全局/专有）
// 与局部槽位存取。符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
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

        // ---------- 变量单元符号（#20） ----------
        // 值表示：i8 单元，0=none、1=false、2=true（bool/none 两型共用一格，赋值即写整格）。
        std::string trueCellSymbol(const std::string& scope, const std::string& name) {
            return "rpG$" + escapeSymbol(scope) + "$" + escapeSymbol(name);
        }
        std::string blockCellSymbol(int cellFile, int cellBlock, const std::string& name) {
            return "rpB$f" + std::to_string(cellFile) + "$" + std::to_string(cellBlock) + "$" + escapeSymbol(name);
        }
        std::string privateCellSymbol(int fileId, int funcIdx, const std::string& name) {
            return "rpP$f" + std::to_string(fileId) + "$" + std::to_string(funcIdx) + "$" + escapeSymbol(name);
        }
        std::string cellSymbol(rp::modules::VarBinding kind, const std::string& scope, int cellFile, int cellBlock,
                               const std::string& name, int fileId, int encFunc) {
            switch (kind) {
                case rp::modules::VarBinding::TrueGlobal: return trueCellSymbol(scope, name);
                case rp::modules::VarBinding::BlockGlobal: return blockCellSymbol(cellFile, cellBlock, name);
                case rp::modules::VarBinding::PrivateGlobal: return privateCellSymbol(fileId, encFunc, name);
                default: return {};
            }
        }

        // 发射一条变量语句（局部槽映射 slotOf：名 -> %sN）。counter 为本函数临时名计数。
        void emitVarStmt(std::string& ir, const rp::modules::VarStmt& stmt, int fileId,
                         const std::unordered_map<std::string, std::string>& slotOf, int& counter) {
            using namespace rp::modules;
            const auto fresh = [&]() { return "%t" + std::to_string(counter++); };
            const auto ptrOf = [&](VarBinding kind, const std::string& scope, int cellFile, int cellBlock,
                                   const std::string& name) -> std::string {
                if (kind == VarBinding::Local) {
                    const auto it = slotOf.find(name);
                    return it == slotOf.end() ? std::string("%s0") : it->second;
                }
                return "@" + cellSymbol(kind, scope, cellFile, cellBlock, name, fileId, stmt.enclosingFunc);
            };
            const auto emitValue = [&]() -> std::string {
                switch (stmt.valueKind) {
                    case VarValueKind::ImplicitNone:
                    case VarValueKind::NoneLit: return "0";
                    case VarValueKind::FalseLit: return "1";
                    case VarValueKind::TrueLit: return "2";
                    case VarValueKind::Ref: {
                        const std::string tmp = fresh();
                        ir += "  " + tmp + " = load i8, ptr " +
                              ptrOf(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                    stmt.valueCellName.empty() ? stmt.valueParts.back() : stmt.valueCellName) +
                              "\n";
                        return tmp;
                    }
                }
                return "0";
            };
            if (stmt.form == VarForm::ExternDecl || stmt.form == VarForm::ImportBind) return;  // 纯绑定声明，无运行时动作
            const std::string lhsPtr = ptrOf(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                             stmt.cellName.empty() ? stmt.name : stmt.cellName);
            if (stmt.binding == VarBinding::PrivateGlobal &&
                (stmt.form == VarForm::GlobalSemi || stmt.form == VarForm::GlobalAssign)) {
                // 专有变量：只在第一次执行到声明时赋值（守卫单元），之后保留
                const std::string value = emitValue();
                const std::string cell = privateCellSymbol(fileId, stmt.enclosingFunc, stmt.name);
                const std::string guard = cell + "$init";
                const std::string g = fresh();
                const std::string c = fresh();
                const std::string k = std::to_string(counter++);
                ir += "  " + g + " = load i8, ptr @" + guard + "\n";
                ir += "  " + c + " = icmp eq i8 " + g + ", 0\n";
                ir += "  br i1 " + c + ", label %gd" + k + ", label %gs" + k + "\n";
                ir += "gd" + k + ":\n";
                ir += "  store i8 " + value + ", ptr @" + cell + "\n";
                ir += "  store i8 1, ptr @" + guard + "\n";
                ir += "  br label %gj" + k + "\n";
                ir += "gs" + k + ":\n";
                ir += "  br label %gj" + k + "\n";
                ir += "gj" + k + ":\n";
                return;
            }
            const std::string value = emitValue();
            ir += "  store i8 " + value + ", ptr " + lhsPtr + "\n";
        }

    }  // namespace

    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable) {
        const rp::modules::ParsedFile& pf = file.parsed;
        bool hasTopCall = false;
        bool hasTopVar = false;
        for (const rp::modules::CallSite& call : pf.calls) {
            if (call.enclosingFunc < 0 && call.targetFunc >= 0) hasTopCall = true;
        }
        for (const rp::modules::VarStmt& var : pf.variables) {
            if (var.enclosingFunc < 0 && var.form != rp::modules::VarForm::ImportBind &&
                var.binding != rp::modules::VarBinding::Unresolved) { hasTopVar = true; break; }
        }
        if (pf.functions.empty() && !hasTopCall && !hasTopVar) return "; rp 预编译模块\n";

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
        std::vector<std::vector<int>> varsByFunc(pf.functions.size());
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const int enc = pf.variables[(size_t)vi].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) varsByFunc[(size_t)enc].push_back(vi);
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
        // 变量全局单元声明/定义（#20）：本文件拥有的单元定义，其余 external 引用；按语句首见序确定性输出。
        {
            using namespace rp::modules;
            std::vector<std::pair<std::string, bool>> cells;  // (符号, 本文件拥有)
            std::unordered_set<std::string> seen;
            const auto addCell = [&](const std::string& sym, int ownerFile) {
                if (sym.empty() || !seen.insert(sym).second) return;
                cells.push_back({sym, ownerFile == pf.fileId});
            };
            for (const VarStmt& stmt : pf.variables) {
                if (stmt.binding == VarBinding::BlockGlobal || stmt.binding == VarBinding::TrueGlobal)
                    addCell(cellSymbol(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                       stmt.cellName.empty() ? stmt.name : stmt.cellName, pf.fileId, stmt.enclosingFunc), stmt.cellFile);
                if (stmt.binding == VarBinding::PrivateGlobal) {
                    const std::string cell = privateCellSymbol(pf.fileId, stmt.enclosingFunc, stmt.name);
                    addCell(cell, pf.fileId);
                    addCell(cell + "$init", pf.fileId);
                }
                if (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)
                    addCell(cellSymbol(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                       stmt.valueCellName.empty() ? stmt.valueParts.back() : stmt.valueCellName, pf.fileId, stmt.enclosingFunc), stmt.valueCellFile);
                if (stmt.valueBinding == VarBinding::PrivateGlobal) {
                    const std::string cell = privateCellSymbol(pf.fileId, stmt.enclosingFunc, stmt.valueParts.back());
                    addCell(cell, pf.fileId);
                    addCell(cell + "$init", pf.fileId);
                }
            }
            for (const auto& [sym, owned] : cells) {
                ir += owned ? "@" + sym + " = global i8 0\n" : "@" + sym + " = external global i8\n";
            }
        }
        // 函数定义：函数体中已解析的调用与变量语句按位置序生成（嵌套定义各成其函数）
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)fi];
            const char* linkage = fn.parentFunc >= 0 ? "define internal void @" : (fn.exported ? "define void @" : "define hidden void @");
            ir += linkage;
            ir += symOf(pf.fileId, fi);
            ir += "() {\nentry:\n";
            int counter = 0;
            std::unordered_map<std::string, std::string> slotOf;
            if (!varsByFunc[(size_t)fi].empty()) {
                std::vector<std::string> localNames;
                const auto noteLocal = [&](const std::string& name) {
                    if (slotOf.count(name)) return;
                    slotOf.emplace(name, "%s" + std::to_string(localNames.size()));
                    localNames.push_back(name);
                };
                for (const int vi : varsByFunc[(size_t)fi]) {
                    const rp::modules::VarStmt& stmt = pf.variables[(size_t)vi];
                    if (stmt.binding == rp::modules::VarBinding::Local) noteLocal(stmt.name);
                    if (stmt.valueBinding == rp::modules::VarBinding::Local && stmt.valueKind == rp::modules::VarValueKind::Ref)
                        noteLocal(stmt.valueParts.back());
                }
                for (const std::string& name : localNames) {
                    ir += "  " + slotOf[name] + " = alloca i8\n";
                    ir += "  store i8 0, ptr " + slotOf[name] + "\n";
                }
                struct BodyEv { int line; int col; bool isCall; int idx; };
                std::vector<BodyEv> events;
                for (const int ci : callsByFunc[(size_t)fi])
                    events.push_back({pf.calls[(size_t)ci].location.line, pf.calls[(size_t)ci].location.col, true, ci});
                for (const int vi : varsByFunc[(size_t)fi])
                    events.push_back({pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col, false, vi});
                std::stable_sort(events.begin(), events.end(), [](const BodyEv& a, const BodyEv& b) {
                    return a.line != b.line ? a.line < b.line : a.col < b.col;
                });
                for (const BodyEv& ev : events) {
                    if (ev.isCall) {
                        const rp::modules::CallSite& call = pf.calls[(size_t)ev.idx];
                        if (call.targetFunc < 0) continue;
                        ir += "  call void @";
                        ir += symOf(call.targetFile, call.targetFunc);
                        ir += "()\n";
                    } else {
                        emitVarStmt(ir, pf.variables[(size_t)ev.idx], pf.fileId, slotOf, counter);
                    }
                }
            } else {
                for (const int ci : callsByFunc[(size_t)fi]) {
                    const rp::modules::CallSite& call = pf.calls[(size_t)ci];
                    if (call.targetFunc < 0) continue;
                    ir += "  call void @";
                    ir += symOf(call.targetFile, call.targetFunc);
                    ir += "()\n";
                }
            }
            ir += "  ret void\n}\n";
        }
        // 顶层调用与顶层变量语句：每文件一次的初始化，经 global_ctors 在启动/装载时运行
        //（与 12 篇“被导入时执行顶层语句”同口径）。块 priority（09.6 篇）决定本文件内的
        // 执行顺序：数字小者先、无 priority 排显式之后、同级保书写序；无变量文件与旧版逐项一致。
        if (hasTopCall || hasTopVar) {
            const std::string initSym = "rpInit$" + escapeSymbol(pf.stem) + "$h" + pathTag(pf.path);
            std::unordered_map<std::string, int> segPriority;
            bool anyPriority = false;
            for (const rp::modules::DeclaredModule& decl : pf.declared) {
                if (decl.priority >= 0) { anyPriority = true; break; }
            }
            if (anyPriority || hasTopVar) {
                std::vector<std::string> fullNames(pf.declared.size());
                for (size_t di = 0; di < pf.declared.size(); ++di) {
                    const rp::modules::DeclaredModule& decl = pf.declared[di];
                    fullNames[di] = decl.parent >= 0 ? fullNames[(size_t)decl.parent] + "." + decl.segment : decl.segment;
                    if (decl.priority >= 0) segPriority.emplace(fullNames[di], decl.priority);
                }
            }
            const auto keyOf = [&](const std::string& segment) {
                const auto it = segPriority.find(segment);
                return it == segPriority.end() ? INT_MAX : it->second;
            };
            ir += "define internal void @";
            ir += initSym;
            ir += "() {\nentry:\n";
            if (!hasTopVar) {
                std::vector<const rp::modules::CallSite*> topCalls;
                for (const rp::modules::CallSite& call : pf.calls) {
                    if (call.enclosingFunc >= 0 || call.targetFunc < 0) continue;
                    topCalls.push_back(&call);
                }
                if (anyPriority) {
                    std::stable_sort(topCalls.begin(), topCalls.end(),
                                     [&](const rp::modules::CallSite* a, const rp::modules::CallSite* b) { return keyOf(a->segment) < keyOf(b->segment); });
                }
                for (const rp::modules::CallSite* call : topCalls) {
                    ir += "  call void @";
                    ir += symOf(call->targetFile, call->targetFunc);
                    ir += "()\n";
                }
            } else {
                struct TopEv { int prio; int line; int col; bool isCall; int idx; int seq; };
                std::vector<TopEv> events;
                int seq = 0;
                for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
                    const rp::modules::CallSite& call = pf.calls[(size_t)ci];
                    if (call.enclosingFunc >= 0 || call.targetFunc < 0) continue;
                    events.push_back({keyOf(call.segment), call.location.line, call.location.col, true, ci, seq++});
                }
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    const rp::modules::VarStmt& stmt = pf.variables[(size_t)vi];
                    if (stmt.enclosingFunc >= 0 || stmt.form == rp::modules::VarForm::ImportBind ||
                        stmt.binding == rp::modules::VarBinding::Unresolved) continue;
                    events.push_back({keyOf(stmt.segment), stmt.location.line, stmt.location.col, false, vi, seq++});
                }
                std::stable_sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
                    if (a.prio != b.prio) return a.prio < b.prio;
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.seq < b.seq;
                });
                const std::unordered_map<std::string, std::string> noSlots;
                int counter = 0;
                for (const TopEv& ev : events) {
                    if (ev.isCall) {
                        const rp::modules::CallSite& call = pf.calls[(size_t)ev.idx];
                        ir += "  call void @";
                        ir += symOf(call.targetFile, call.targetFunc);
                        ir += "()\n";
                    } else {
                        emitVarStmt(ir, pf.variables[(size_t)ev.idx], pf.fileId, noSlots, counter);
                    }
                }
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
