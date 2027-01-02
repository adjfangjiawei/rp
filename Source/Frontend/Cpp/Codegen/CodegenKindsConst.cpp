// Emitter 方法定义：computeKinds 主干编排与常量格三件（kindsConstTable/Cells/BadScan；
// ConstEvaluator 求值器在 CodegenKindsInternal.h，原全在 CodegenKinds.cpp）。
#include "CodegenEmitter.h"
#include "KindsEmitter.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>

#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"
#include "KindsScanEmitter.h"

namespace rp::cli {
    namespace detail {

        void KindsEmitter::computeKinds() {
            if (em_.kindsComputed || !em_.sys || !em_.pf) return;
            em_.kindsComputed = true;
            std::map<std::string, Acc> cells, slots, paramIn;
            std::map<std::string, std::vector<std::pair<bool, std::string>>> nameKeys;
            std::set<std::pair<bool, std::string>> indexBases;
            std::vector<Edge> edges;
            static const bool timingK = std::getenv("RP_TIMING") != nullptr;
            using kClk = std::chrono::steady_clock;
            const auto kT0 = kClk::now();
            kindsConstTable();
            const auto kT1 = kClk::now();
            kindsConstCells();
            const auto kT2 = kClk::now();
            kindsKnownContent(cells, slots, paramIn, nameKeys, indexBases, edges);
            const auto kT3 = kClk::now();
            KindsScanEmitter(em_).kindsScanAndStamp(cells, slots, paramIn);
            if (timingK) {
                const auto ms = [](kClk::time_point a, kClk::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
                std::cerr << "计时 kinds: constTable=" << ms(kT0, kT1) << "ms constCells=" << ms(kT1, kT2) << "ms knownContent=" << ms(kT2, kT3)
                          << "ms scanStamp=" << ms(kT3, kClk::now()) << "ms\n";
            }
        }

        // 阶段二：编译期常量整数表（原 computeKinds 内联段）
        void KindsEmitter::kindsConstTable() {
            // ---- 编译期常量整数表：唯一字面量赋值且全程无写回的格/槽 -> 常量值（内容折叠计数用） ----
            {
                std::unordered_map<std::string, int> assignCnt;
                std::unordered_map<std::string, long long> assignVal;
                std::unordered_set<std::string> written;
                const auto litIntText = [](const std::string& txt, long long& out) -> bool {
                    uint64_t lo = 0, hi = 0;
                    if (!splitI128Text(txt.empty() ? "0" : txt, lo, hi)) return false;
                    const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                    if (hi != se) return false;
                    out = (long long)lo;
                    return true;
                };
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        long long v = 0;
                        bool isLit = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            isLit = litIntText(vs.intText, v);
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                                 vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Int)
                                isLit = litIntText(ve.intText, v);
                        }
                        const auto dk = dstOfVar(vs, fid);
                        if (dk.second.empty()) continue;
                        if (isLit) { assignCnt[dk.second]++; assignVal[dk.second] = v; }
                        else assignCnt[dk.second] += 2;
                    }
                    const auto markWrite = [&](const Expr& te, int fid2) {
                        if (te.kind != ExprKind::Name) return;
                        const auto dk = resolveName(te, fid2);
                        if (!dk.second.empty()) written.insert(dk.second);
                    };
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::Call && e.callSite >= 0) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                const FunctionDecl& fnT = functionAt(*em_.sys, cs.targetFile, cs.targetFunc);
                                for (size_t j = 0; j < e.args.size(); ++j) {
                                    const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                    if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                        e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                        markWrite(pf2.exprs[(size_t)e.args[j]], fid);
                                }
                            }
                        }
                    }
                }
                for (const auto& kv : assignVal)
                    if (assignCnt[kv.first] == 1 && !written.count(kv.first))
                        em_.constIntByKey[kv.first] = kv.second;
            }
        }


        // 阶段二补：编译期常量格表（唯一写、无写回/逃逸、下标从不写、初值及传递转换均编译期可确定的全局格）
        // 命中格零存储：不落格声明、初始化不写、读点由 constCellTVal 代入常量（规则1/2 的发射层实现）
        void KindsEmitter::kindsConstCells() {
            static const bool timingK = std::getenv("RP_TIMING") != nullptr;
            using kClk = std::chrono::steady_clock;
            const auto msK = [](kClk::time_point a, kClk::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
            const auto kT0 = kClk::now();
            ConstCellScan st;
            kindsConstBadScan(st);
            const auto kT1 = kClk::now();
            ConstEvaluator ev{em_, st};
            ev.seqScan();
            const auto kT2 = kClk::now();
            ev.topCallPollution();
            const auto kT3 = kClk::now();
            kindsConstAdmitFinal(st);
            kindsConstAdmitRepeat(st);
            kindsConstAdmitForward(st);
            kindsConstRegTag();
            if (timingK)
                std::cerr << "计时 constCells: bad=" << msK(kT0, kT1) << "ms seq=" << msK(kT1, kT2) << "ms topPoll=" << msK(kT2, kT3)
                          << "ms admit=" << msK(kT3, kClk::now()) << "ms\n";
        }

        void KindsEmitter::kindsConstBadScan(ConstCellScan& st) {
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (const VarStmt& vs : pf2.variables) {
                    if (vs.form == VarForm::ExternDecl || vs.addrAliased || vs.addrDeadInit || vs.addrBind) continue;
                    if (vs.valueKind == VarValueKind::ImplicitNone && !vs.clearValue) continue;
                    const auto dk = dstOfVar(vs, fid);
                    if (!dk.first || dk.second.empty()) continue;
                    st.writeCnt[dk.second]++;
                    st.globalKeys.insert(dk.second);
                }
                const auto keyOf = [&](const Expr& te, int fid2) -> std::string {
                    const auto dk = resolveName(te, fid2);
                    return dk.first ? dk.second : std::string();
                };
                const auto markBad = [&](const std::string& k) { if (!k.empty()) st.bad.insert(k); };
                const auto markBadF = [&](const std::string& k) { if (!k.empty()) st.fwdBad.insert(k); };  // 直传专属排除（性能纪律：排除必须指名来源，顶层箭头写不算）
                for (const Expr& e : pf2.exprs) {
                    if (e.dead) continue;  // 死表达式不污染常量格准入
                    // 函数内对格的任何触碰（读亦然）一律标坏——不是保守回避，是零存储直传的正确性下界（指名来源）：
                    // 直传格顶层写不落内存存储，函数体读点只能装载格内存；若该格被任一函数读过却仍准入直传，
                    // 函数将读到未落格的旧值。放宽的前提是调用点物化机制（写点登记在调用前强制落格并擦除），
                    // 该机制不存在前此行不可收窄；局部槽键另受 kindsConstAdmitForward 全局键限定不入准入域。
                    if (e.kind == ExprKind::Name && e.encFunc >= 0) { em_.dynGone<void>("slowpath-func-name-touch"); }  // 慢路径桩：函数内触碰格子使直传/常量域失效（零存储直传无调用点物化，见上注释）；命中即崩溃，禁静默降级
                    if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        const Expr& tgt = pf2.exprs[(size_t)e.a];
                        // 简单名顶层赋值由阶段二顺序追踪按终值接管，不再整键排除；索引基与函数内赋值仍排除
                        if (!(tgt.kind == ExprKind::Name && e.encFunc < 0)) {
                            { em_.dynGone<void>("slowpath-constdom-assign-target"); markBad(keyOf(tgt, fid)); markBadF(keyOf(tgt, fid)); }  // 慢路径桩：赋值目标非顶层名整键排除直传/常量域
                        }
                        if ((tgt.kind == ExprKind::Index || tgt.kind == ExprKind::DotIndex) && tgt.a >= 0 &&
                            tgt.a < (int)pf2.exprs.size()) {
                            { em_.dynGone<void>("slowpath-constdom-indexbase-assign"); markBad(keyOf(pf2.exprs[(size_t)tgt.a], fid)); markBadF(keyOf(pf2.exprs[(size_t)tgt.a], fid)); }  // 慢路径桩：索引写基底整键排除直传/常量域
                        }
                    }
                    if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        em_.dynGone<void>("slowpath-constdom-arrow-base");  // 慢路径桩：箭头基底整键排除常量终值域（写回登记直传不抵此排除）
                        markBad(keyOf(pf2.exprs[(size_t)e.a], fid));
                        // 顶层 Name 箭头写不进直传排除集（性能纪律：↑/↓ 是直传域第一公民）；函数内/字段箭头写仍排除（域外/部分写）
                        const Expr& atgt = pf2.exprs[(size_t)e.a];
                        if (!(atgt.kind == ExprKind::Name && e.encFunc < 0)) { em_.dynGone<void>("slowpath-constdom-arrow-fwd"); markBadF(keyOf(atgt, fid)); }  // 慢路径桩：非顶层名箭头写排除直传域
                    }
                    if (e.kind == ExprKind::Index && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        em_.dynGone<void>("slowpath-constdom-index-read");  // 慢路径桩：索引读基底整键排除直传/常量域
                        markBad(keyOf(pf2.exprs[(size_t)e.a], fid)); markBadF(keyOf(pf2.exprs[(size_t)e.a], fid));
                    }
                    if (e.kind == ExprKind::Call && e.callSite >= 0) {
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                            const FunctionDecl& fnT = functionAt(*em_.sys, cs.targetFile, cs.targetFunc);
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                    e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size()) {
                                    { em_.dynGone<void>("slowpath-constdom-outparam-arg"); markBad(keyOf(pf2.exprs[(size_t)e.args[j]], fid)); markBadF(keyOf(pf2.exprs[(size_t)e.args[j]], fid)); }  // 慢路径桩：输出实参名整键排除直传/常量域
                                }
                            }
                        }
                        const std::string last = e.parts.empty() ? std::string() : e.parts.back();
                        if ((last == "address" || last == "getaddress") && !e.args.empty() &&
                            e.args[0] >= 0 && e.args[0] < (int)pf2.exprs.size()) {
                            { em_.dynGone<void>("slowpath-constdom-address-arg"); markBad(keyOf(pf2.exprs[(size_t)e.args[0]], fid)); markBadF(keyOf(pf2.exprs[(size_t)e.args[0]], fid)); }  // 慢路径桩：address() 实参名整键排除直传/常量域
                        }
                    }
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli
