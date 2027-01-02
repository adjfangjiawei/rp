// 模块收尾三件：运行时符号按需裁剪（pruneUnreferencedRtSyms）、裸 _start 形态转换
// （tryNakedStart）与 rng 准入扫描（scanRngOnce/scanRngThread 及其深度扫描）
// （原在 Codegen.cpp，拆分见 CodegenModuleInternal.h 声明）。
#include "Codegen.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"
#include "CodegenEmitter.h"
#include "StrCompare.h"
#include "Backend.h"
#include "CodegenModuleInternal.h"

namespace rp::cli {
    namespace detail {

        // 按需符号收集裁剪：删除当前模块全文未被引用的运行时声明行——外部函数 declare、
        // %rp.Str/%rp.Bytes 类型声明、@.rp.s.* 内置常量。引用按符号名全文出现次数判定
        // （声明行自身恰出现 1 次；名字后紧跟字母/数字不算同名引用：@write 不被 @writev
        // 误留存、@.rp.s.tn.int 与 .intcore 互不干扰）。未引用声明本不产代码，裁剪只省
        // 前端文本与 LLVM 解析节点；泛误留存无害。连跑两轮剥净 declare 牵连的类型声明。

        std::string pruneUnreferencedRtSyms(const std::string& text) {
            // 行视图迭代（与旧切分逐字等价：文本以 \n 结尾不产生空尾行，末行无 \n 仍为一行，
            // 输出行尾恒补 \n）；候选符号识别口径与旧版逐字一致。
            const auto identChar = [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            };
            const auto tokenChar = [&](char c) {
                return identChar(c) || c == '.' || c == '$' || c == '-';
            };
            const auto forEachLine = [&](auto&& fn) {
                const std::string_view sv(text);
                for (size_t b = 0; b < sv.size();) {
                    const size_t e = sv.find('\n', b);
                    if (e == std::string_view::npos) { fn(sv.substr(b), b); break; }
                    fn(sv.substr(b, e - b), b);
                    b = e + 1;
                }
            };
            // 候选行首字符互斥（d/%/@），先分派再比对前缀——每行 4 次前缀比较在百万行上可观
            const auto candidateOf = [](std::string_view ln) -> std::string_view {
                if (ln.empty()) return {};
                switch (ln[0]) {
                    case 'd':
                        if (ln.starts_with("declare ")) {
                            const size_t at = ln.find('@');
                            const size_t lp = at == std::string_view::npos ? at : ln.find('(', at);
                            if (at != std::string_view::npos && lp != std::string_view::npos && lp > at)
                                return ln.substr(at, lp - at);
                        }
                        return {};
                    case '%':
                        if (ln.starts_with("%rp.Str = type")) return "%rp.Str";
                        if (ln.starts_with("%rp.Bytes = type")) return "%rp.Bytes";
                        return {};
                    case '@':
                        if (ln.starts_with("@.rp.s.")) {
                            const size_t eq = ln.find(" =");
                            if (eq != std::string_view::npos) return ln.substr(0, eq);
                        }
                        return {};
                    default:
                        return {};
                }
            };
            // 候选集：视图指向 text（调用期存活），去重后计数。无候选时输出与旧重建一致
            // （仅末行缺 \n 时补一字符），免整文重建。
            std::vector<std::string_view> cand;
            std::vector<size_t> candLineStarts;
            {
                std::unordered_set<std::string_view> seen;
                forEachLine([&](std::string_view ln, size_t lineStart) {
                    const std::string_view sym = candidateOf(ln);
                    if (sym.empty()) return;
                    candLineStarts.push_back(lineStart);
                    if (seen.insert(sym).second) cand.push_back(sym);
                });
            }
            if (cand.empty()) {
                std::string out = text;
                if (!out.empty() && out.back() != '\n') out += '\n';
                return out;
            }
            // 简单名（@/% 后全为 token 字符）走下方字典树单趟计数；含引号等非 token 字符的
            // 名回退旧法逐名全量 find，语义逐字保持。
            const auto simpleName = [&](std::string_view s) {
                if (s.size() < 2 || (s[0] != '@' && s[0] != '%')) return false;
                for (size_t i = 1; i < s.size(); ++i)
                    if (!tokenChar(s[i])) return false;
                return true;
            };
            std::unordered_map<std::string_view, long long> counts;
            {
                std::vector<std::string_view> simpleCand;
                std::vector<std::string_view> complexCand;
                for (const std::string_view s : cand) {
                    if (simpleName(s)) simpleCand.push_back(s);
                    else complexCand.push_back(s);
                }
                // 简单名计数：候选名册建前缀字典树，全文仅在 @/% 起始处起步多模式匹配——
                // 模式在深度 d 处为终结节点且其后字符非 identChar（或已达文末）计一次，
                // 与旧逐名 find 计数（子串出现且后随字符非 identChar）逐次等价：每次匹配
                // 出现恰在 @(%) 起始被走出一次，长短模式在同起点可同计（与旧法同）。
                // 扫描成本与文本长度成正比、与候选数无关（路径深度 ≤ 最长候选名）。
                std::vector<long long> patCounts(simpleCand.size(), 0);
                if (!simpleCand.empty()) {
                    struct TrieNode {
                        std::vector<std::pair<char, int>> child;
                        int pat = -1;
                    };
                    std::vector<TrieNode> nodes(1);
                    for (int pi = 0; pi < (int)simpleCand.size(); ++pi) {
                        int node = 0;
                        for (const char ch : simpleCand[(size_t)pi]) {
                            int next = -1;
                            for (const auto& [c2, to] : nodes[(size_t)node].child)
                                if (c2 == ch) { next = to; break; }
                            if (next < 0) {
                                next = (int)nodes.size();
                                nodes[(size_t)node].child.emplace_back(ch, next);
                                nodes.emplace_back();
                            }
                            node = next;
                        }
                        nodes[(size_t)node].pat = pi;
                    }
                    const std::string_view sv(text);
                    for (size_t i = 0; i < sv.size(); ++i) {
                        const char c0 = sv[i];
                        if (c0 != '@' && c0 != '%') continue;
                        int node = 0;
                        for (size_t d = 0; i + d < sv.size(); ++d) {
                            const char ch = sv[i + d];
                            int next = -1;
                            for (const auto& [c2, to] : nodes[(size_t)node].child)
                                if (c2 == ch) { next = to; break; }
                            if (next < 0) break;
                            node = next;
                            const int pat = nodes[(size_t)node].pat;
                            if (pat >= 0) {
                                const size_t endPos = i + d + 1;
                                if (endPos >= sv.size() || !identChar(sv[endPos])) ++patCounts[(size_t)pat];
                            }
                        }
                    }
                }
                counts.reserve(simpleCand.size() + complexCand.size());
                for (int pi = 0; pi < (int)simpleCand.size(); ++pi)
                    counts.emplace(simpleCand[(size_t)pi], patCounts[(size_t)pi]);
                for (const std::string_view s : complexCand) {
                    long long n = 0;
                    const std::string needle(s);
                    for (size_t p = text.find(needle); p != std::string::npos; p = text.find(needle, p + 1)) {
                        const size_t after = p + needle.size();
                        if (after >= text.size() || !identChar(text[after])) ++n;
                    }
                    counts.emplace(s, n);
                }
            }
            // 输出按保留区间批量拷贝：只遍历候选行（收集趟已记行首偏移），无引用者整行
            // 切除并刷出此前保留区间；末行无 \n 且保留（尾部区间非空）时补行尾，
            // 与旧逐行重建逐字一致。
            std::string out;
            out.reserve(text.size());
            {
                const std::string_view sv(text);
                size_t segB = 0;
                for (const size_t b : candLineStarts) {
                    const size_t e = sv.find('\n', b);
                    const size_t lineEnd = e == std::string_view::npos ? sv.size() : e;
                    const std::string_view sym = candidateOf(sv.substr(b, lineEnd - b));
                    const auto it = sym.empty() ? counts.end() : counts.find(sym);
                    if (it != counts.end() && it->second <= 1) {  // 仅声明处出现：无引用，裁剪
                        out.append(sv.data() + segB, b - segB);
                        segB = e == std::string_view::npos ? sv.size() : e + 1;
                    }
                }
                out.append(sv.data() + segB, sv.size() - segB);
                if (segB < sv.size() && sv.back() != '\n') out.push_back('\n');
            }
            return out;
        }

        // 裸入口形态（极简封板：单模块程序零外部引用时，入口直接以 naked @_start 出现，
        // sys_write 后内联 sys_exit(60,0)，连 @main 与后端 _start stub 一并省去）。
        // 准入须极窄：@main 函数体无非 asm 调用、无 alloca/invoke、行数小（裸函数无栈帧
        // _setup，寄存器溢出即坏）、恰一条末尾 ret i32 0、全模块零 declare 残留（=零外部
        // 引用）、@main 全文仅定义处一现。任一不合即原样返回，@main + 后端 stub 兜底。
        void tryNakedStart(std::string& ir) {
            const std::string header = "define i32 @main() {\n";
            const size_t hp = ir.find(header);
            if (hp == std::string::npos) return;
            const size_t bodyStart = hp + header.size();
            const size_t ep = ir.find("\n}\n", bodyStart);
            if (ep == std::string::npos) return;
            const std::string body = ir.substr(bodyStart, ep - bodyStart);
            const auto countOf = [&](const char* needle) {
                long long n = 0;
                for (size_t p = body.find(needle); p != std::string::npos; p = body.find(needle, p + 1)) ++n;
                return n;
            };
            if (countOf("ret i32") != 1) return;
            const std::string tailRet = "  ret i32 0";
            if (body.size() < tailRet.size() || body.compare(body.size() - tailRet.size(), tailRet.size(), tailRet) != 0) return;
            if (body.find(" invoke") != std::string::npos ||
                body.find(" landingpad") != std::string::npos || body.find("%__exit60") != std::string::npos) return;
            // alloca 允许：正文不含真实调用（下查内联 asm / rdtsc intrinsic），栈缓冲仅 align 1 访存，
            // 裸入口 rsp 由内核对齐、LLVM 按帧布局发栈调整，正确性不依赖调用对齐约定
            if (countOf("\n") > 400) return;
            for (size_t p = body.find(" call "); p != std::string::npos; p = body.find(" call ", p + 1)) {
                const size_t lp = body.find('(', p);
                if (lp == std::string::npos) return;
                const std::string callHead = body.substr(p, lp - p);
                // 入围: 内联 asm、@llvm.readcyclecounter(落 rdtsc, 无调用), 及内部定义的浮点格式化
                // 函数 @rp.rt.fmt_f64(纯整数定长肢体运算, 零 libc 调用; 其辅助函数 @rp.rt.limb_*
                // 同为内部定义)——含通用浮点打印的极简程序由此可转裸 _start(形态探测以实际链接为准)
                if (callHead.find(" asm ") == std::string::npos && callHead.find("@llvm.readcyclecounter") == std::string::npos && callHead.find("@rp.rt.fmt_f64") == std::string::npos) return;
            }
            for (size_t p = ir.find("\ndeclare "); p != std::string::npos; p = ir.find("\ndeclare ", p + 1)) {
                const size_t at = ir.find('@', p + 9);
                if (at == std::string::npos) return;
                if (ir.compare(at, 6, "@llvm.") != 0) return;  // 非 intrinsic 的外部声明残留 = 程序仍依赖 libc 面
            }
            long long mainRefs = 0;
            for (size_t p = ir.find("@main"); p != std::string::npos; p = ir.find("@main", p + 1)) ++mainRefs;
            if (mainRefs != 1) return;  // 别处引用 @main（保守排除）
            std::string newBody = body.substr(0, body.size() - tailRet.size());
            newBody += "  %__exit60 = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},~{rcx},~{r11}\"(i64 60, i64 0)\n  unreachable";
            ir = ir.substr(0, hp) + "define void @_start() naked {\n" + newBody + ir.substr(ep);
        }

    // random 调用点唯一性扫描（无状态播种准入）：全文件恰一个 random 调用表达式，且其所在语句为
    // 文件顶层直线段（enclosingFunc<0、嵌套深度 0、非 while 条件/范围端点、非死分支、经变量初值直发亦可）时
    // 返回 true——该调用恰执行一次，本模块 .rp.rng 播种后无任何后续读者，可整体消除（CodegenCallEmit random 分支）。
    // 调用点总数按表达式池全量计（函数体/死代码内同样计入，保守拒绝）；深度按语句跨度递归归属。
    inline int scanRngSiteDepths(const rp::modules::ParsedFile& pf, std::vector<int>& depths) {
        const int INF = 1 << 28;
        std::vector<int> stmtDepth(pf.stmts.size(), INF);
        const std::function<void(int, int, int)> walkStmts = [&](int b, int e, int depth) {
            for (int i = b; i < e;) {
                const int nx = rp::modules::stmtSpanEnd(pf.stmts, i);
                const Stmt& s = pf.stmts[(size_t)i];
                if (!s.dead && s.enclosingFunc < 0) stmtDepth[(size_t)i] = depth;
                if (!s.dead) {
                    if (s.initBegin >= 0 && s.initEnd > s.initBegin) walkStmts(s.initBegin, s.initEnd, depth + 1);
                    if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) walkStmts(s.thenBegin, s.thenEnd, depth + 1);
                    if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin) walkStmts(s.elseBegin, s.elseEnd, depth + 1);
                    for (const auto& c : s.cases)
                        if (c.begin >= 0 && c.end > c.begin) walkStmts(c.begin, c.end, depth + 1);
                }
                i = nx > i ? nx : i + 1;
            }
        };
        walkStmts(0, (int)pf.stmts.size(), 0);
        std::unordered_map<int, int> exprDepth;
        const std::function<void(int, int)> walkExpr = [&](int idx, int depth) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            const auto it = exprDepth.find(idx);
            if (it != exprDepth.end() && it->second <= depth) return;
            exprDepth[idx] = depth;
            const Expr& e = pf.exprs[(size_t)idx];
            walkExpr(e.a, depth);
            walkExpr(e.b, depth);
            for (int a2 : e.args) walkExpr(a2, depth);
        };
        for (size_t si = 0; si < pf.stmts.size(); ++si) {
            const int d = stmtDepth[si];
            if (d >= INF) continue;
            const Stmt& s = pf.stmts[si];
            const int ed = (s.kind == StmtKind::WhileStmt) ? INF : d;  // while 条件/端点逐轮求值，不算恰一次
            if (ed >= INF) continue;
            walkExpr(s.expr, ed);
            walkExpr(s.cond, ed);
            for (int re : s.rangeEnds) walkExpr(re, ed);
            for (const auto& c : s.cases)
                for (int ce : c.exprs) walkExpr(ce, ed);
            if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size())
                walkExpr(pf.variables[(size_t)s.varIndex].exprIndex, ed);
        }
        // 无语句归属的变量记录初值（文件顶层 var 事件直发）：enclosingFunc<0 计深度 0，已归属者不重复
        for (const auto& v : pf.variables) {
            if (v.exprIndex < 0 || exprDepth.count(v.exprIndex)) continue;
            walkExpr(v.exprIndex, v.enclosingFunc < 0 ? 0 : INF);
        }
        depths.clear();
        int sites = 0;
        for (size_t ei = 0; ei < pf.exprs.size(); ++ei) {
            const Expr& e = pf.exprs[ei];
            if (e.kind == ExprKind::Call && !e.parts.empty() && e.parts.back() == "random") {
                ++sites;
                const auto it = exprDepth.find((int)ei);
                depths.push_back((it == exprDepth.end()) ? INF : it->second);
            }
        }
        return sites;
    }

    // 无状态播种准入：全文件唯一位点且恰执行一次（深度 0；语义见 scanRngSiteDepths 头注释）
    bool scanRngOnce(const rp::modules::ParsedFile& pf) {
        std::vector<int> d;
        return scanRngSiteDepths(pf, d) == 1 && !d.empty() && d[0] == 0;
    }

    // 线程化准入：至少一个位点且全部位点顶层直线恰各执行一次（深度全 0）——状态可 SSA 接力贯穿
    // 顶层事件序（CodegenCallEmit random 分支 rngThread），@.rp.rng 无发射点引用；
    // 任一位点在函数体/循环/条件嵌套内即整体回退有状态路径。
    bool scanRngThread(const rp::modules::ParsedFile& pf, int& siteCount) {
        std::vector<int> d;
        siteCount = 0;
        if (scanRngSiteDepths(pf, d) < 1) return false;
        for (int x : d)
            if (x != 0) return false;
        siteCount = (int)d.size();
        return true;
    }

    }  // namespace detail
}  // namespace rp::cli
