#include "CodegenEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        void StmtEmitter::emitStmt(const Stmt& s) {
            if (s.dead) return;  // 编译期可决定死分支内的语句不发射（表达式未被检查）
            switch (s.kind) {
                case StmtKind::ReturnStmt:
                    if (!em_.retLabel.empty()) {
                        em_.line("br label %" + em_.retLabel);
                        em_.block(em_.freshLabel());   // 返回后的不可达续块，承接其后语句
                    }
                    return;
                case StmtKind::DeleteStmt: {
                    // 释放变量堆指针并置 none（登记保留，再赋值重新分配；未绑定则无事发生） 非 * 开头变量永远不能持有堆存储。
                    if (s.expr >= 0 && s.expr < (int)em_.pf->exprs.size()) {
                        const std::string ptr = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)s.expr]);
                        if (!ptr.empty()) {
                            // 只释放自有拷贝缓冲：bytes(6)/tuple(7) 经 deepcopy 必为新缓冲；
                            // 字符串(5)仅自有（field2==1）时递减引用归零释放，字面量与共享别名不动
                            const std::string v = em_.dynGone<std::string>("loadFrom");
                            const std::string tg = em_.fresh(), c6 = em_.fresh(), c7 = em_.fresh(), cor = em_.fresh();
                            const std::string Lok = em_.freshLabel(), Ldone = em_.freshLabel();
                            em_.dynGone<void>("dyn-line-emit");
                            em_.line(c6 + " = icmp eq i64 " + tg + ", 6");
                            em_.line(c7 + " = icmp eq i64 " + tg + ", 7");
                            em_.line(cor + " = or i1 " + c6 + ", " + c7);
                            em_.brIf(cor, Lok, Ldone);
                            em_.block(Lok);
                            const std::string dp = em_.fresh();
                            em_.dynGone<void>("dyn-line-emit");
                            em_.line("call void @free(ptr " + dp + ")");
                            em_.br(Ldone);
                            em_.block(Ldone);
                            StoreEmitter(em_).emitStrDecrefVal(v);
                            StoreEmitter(em_).storeTo(ptr, em_.noneVal(), true, -1, true);
                        }
                    }
                    return;
                }
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt:
                    if (s.varIndex >= 0) emitVarStmtByIndex(s.varIndex);
                    return;
                case StmtKind::ExprStmt:
                case StmtKind::BindStmt:
                    if (s.expr >= 0) (void)ValueEmitter(em_).emitValueT(s.expr);
                    return;
                case StmtKind::PrintStmt: {
                    if (PrintEmitter(em_).emitPrintKnownText(s)) return;  // 编译期可确定输出整段直发（无逐字节判定）
                    if (FlatPiecesEmitter(em_).tryPrintPieces(s)) return;  // F: 跟踪变量切片/三片直打
                    if (PrintEmitter(em_).emitPrintRepeatLit(s)) return;
                    if (PrintEmitter(em_).emitPrintRep(s)) return;
                    if (PrintEmitter(em_).emitPrintTypeOfTag(s)) return;
                    if (PrintEmitter(em_).emitPrintConcat(s)) return;
                    if (PrintEmitter(em_).emitPrintSingleString(s)) return;
                    if (PrintEmitter(em_).emitPrintKnownInt(s)) return;
                    if (PrintEmitter(em_).emitPrintRegTag(s)) return;
                    if (PrintEmitter(em_).emitPrintUnionCell(s)) return;
                    if (PrintEmitter(em_).emitPrintSingleInt(s)) return;
                    if (PrintEmitter(em_).emitPrintBool(s)) return;
                    if (PrintEmitter(em_).emitPrintKnownFloat(s)) return;
                    em_.dynGone<void>("print-dyn");  // 极严重(已删路径): 其余静态类型打印原走通用值盒, 已删, 待 typed 重写
                    return;
                }
                case StmtKind::DestructureStmt: emitDestructure(s); return;
                case StmtKind::IfStmt: emitIf(s); return;
                case StmtKind::WhileStmt: emitWhile(s); return;
                case StmtKind::SwitchStmt: emitSwitch(s); return;
            }
        }

        void StmtEmitter::emitDestructure(const Stmt& s) {
            if (s.expr < 0 || s.expr >= (int)em_.pf->exprs.size()) return;
            const Expr& root = em_.pf->exprs[(size_t)s.expr];
            if (root.kind == ExprKind::Call) {
                std::vector<std::string> ptrs;
                (void)CallEmitter(em_).emitCall(root, s.expr, &ptrs);
                const CallSite* cs = (root.callSite >= 0 && root.callSite < (int)em_.pf->calls.size())
                    ? &em_.pf->calls[(size_t)root.callSite] : nullptr;
                if (cs && cs->targetFunc >= 0 && cs->targetFile >= 0) {
                    const FunctionDecl& fn = functionAt(*em_.sys, cs->targetFile, cs->targetFunc);
                    size_t oi = 0;
                    for (size_t i = 0; i < fn.params.size(); ++i) {
                        if (!fn.params[i].output) continue;
                        if (oi < s.destructureNames.size() && i < ptrs.size() && !ptrs[i].empty()) {
                            std::string dv;
                            if (oi < em_.lastCallOutInfos.size() && em_.lastCallOutInfos[oi].native())
                                dv = em_.dynGone<std::string>("packToDyn");
                            else dv = em_.dynGone<std::string>("loadFrom");
                            StoreEmitter(em_).storeToExpr(s.destructureNames[oi], dv);
                        }
                        ++oi;
                    }
                }
                return;
            }
            const std::string v = ValueEmitter(em_).emitValue(s.expr);
            for (size_t i = 0; i < s.destructureNames.size(); ++i) {
                const std::string ev = em_.dynGone<std::string>("callRt");
                StoreEmitter(em_).storeToExpr(s.destructureNames[i], ev);
            }
        }

        void StmtEmitter::emitIf(const Stmt& s) {
            const LiteralSourceState litPreBranch = em_.litSourceState;
            FlatPiecesEmitter(em_).prepareBranch(s);  // F: 分支体内写在入口预物化
            em_.litSourceState = litPreBranch;  // prepare 已物化缓冲（逻辑内容不变）：来源条目恢复供 mergeIf 汇合
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            std::string c = "true";
            if (s.cond >= 0) { TVal cvT = ValueEmitter(em_).emitValueT(s.cond); c = ValueEmitter(em_).truthyT(cvT, s.cond); }
            const CellFacts snapPre = em_.snapFacts();
            const FlatPiecesState fpPre = em_.flatPiecesState;
            const LiteralSourceState litPre = em_.litSourceState;  // 来源跟踪：分支前快照（汇合见 mergeIf）
            FlatPiecesState fpElse;
            LiteralSourceState litElse;
            const auto savedTagPre = em_.regTagBySym;
            const auto savedPayloadPre = em_.regPayloadBySym;
            const std::string LpreBlock = em_.curBlock;
            const bool tailHere = em_.stmtTailCtx;  // TCO: if 本身在函数尾位时两分支尾句可转回边（init 区间不传递，仍走默认非尾）
            const std::string Lt = em_.freshLabel(), Le = em_.freshLabel(), Lend = em_.freshLabel();
            const bool hasElse = s.elseBegin >= 0 && s.elseEnd > s.elseBegin;
            em_.brIf(c, Lt, hasElse ? Le : Lend);
            em_.block(Lt);
            emitStmtRange(s.thenBegin, s.thenEnd, tailHere);
            const CellFacts snapT = em_.snapFacts();
            const FlatPiecesState fpThen = em_.flatPiecesState;
            const LiteralSourceState litThen = em_.litSourceState;
            const auto thenTag = em_.regTagBySym;
            const auto thenPayload = em_.regPayloadBySym;
            const std::string LtEndBlock = em_.curBlock;
            em_.br(Lend);
            CellFacts merged;
            std::unordered_map<std::string, std::string> elseTag;
            std::unordered_map<std::string, std::string> elsePayload;
            std::string LeEndBlock;
            if (hasElse) {
                em_.restoreFacts(snapPre);
                em_.flatPiecesState = fpPre;  // F: else 支从分支前状态重新发射
                em_.litSourceState = litPre;
                em_.regTagBySym = savedTagPre;
                em_.regPayloadBySym = savedPayloadPre;
                em_.block(Le);
                emitStmtRange(s.elseBegin, s.elseEnd, tailHere);
                const CellFacts snapE = em_.snapFacts();
                fpElse = em_.flatPiecesState;
                litElse = em_.litSourceState;
                elseTag = em_.regTagBySym;
                elsePayload = em_.regPayloadBySym;
                LeEndBlock = em_.curBlock;
                em_.br(Lend);
                merged = em_.mergeFacts(snapT, snapE);
            } else {
                merged = em_.mergeFacts(snapT, snapPre);
            }
            em_.block(Lend);
            {
                // 寄存器 tag 汇合：tag 码全程活在寄存器，汇合块 phi（前驱 = 条件前块/then 末块[/else 末块]），无静态格、无拷贝
                std::set<std::string> allKeys;
                for (const auto& kv : savedTagPre) allKeys.insert(kv.first);
                for (const auto& kv : thenTag) allKeys.insert(kv.first);
                for (const auto& kv : elseTag) allKeys.insert(kv.first);
                for (const std::string& k : allKeys) {
                    const std::string preV = savedTagPre.count(k) ? savedTagPre.at(k) : "0";
                    const std::string thenV = thenTag.count(k) ? thenTag.at(k) : preV;
                    const std::string elseV = elseTag.count(k) ? elseTag.at(k) : preV;
                    if (thenV == preV && (!hasElse || elseV == preV)) { em_.regTagBySym[k] = preV; continue; }
                    const std::string ph = em_.fresh();
                    std::string inc;
                    if (hasElse) inc = "[ " + thenV + ", %" + LtEndBlock + " ], [ " + elseV + ", %" + LeEndBlock + " ]";
                    else inc = "[ " + preV + ", %" + LpreBlock + " ], [ " + thenV + ", %" + LtEndBlock + " ]";
                    em_.line(ph + " = phi i64 " + inc);
                    em_.regTagBySym[k] = ph;
                }
                // kind3 载荷汇合：与 tag 同汇合点 phi（前驱与 tag phi 一致），未写分支沿汇合前载荷；tag 非 kind3 时载荷不可达
                {
                    std::set<std::string> allPKeys;
                    for (const auto& kv : savedPayloadPre) allPKeys.insert(kv.first);
                    for (const auto& kv : thenPayload) allPKeys.insert(kv.first);
                    for (const auto& kv : elsePayload) allPKeys.insert(kv.first);
                    for (const std::string& k : allPKeys) {
                        const std::string preV = savedPayloadPre.count(k) ? savedPayloadPre.at(k) : "0";
                        const std::string thenV = thenPayload.count(k) ? thenPayload.at(k) : preV;
                        const std::string elseV = elsePayload.count(k) ? elsePayload.at(k) : preV;
                        if (thenV == preV && (!hasElse || elseV == preV)) { em_.regPayloadBySym[k] = preV; continue; }
                        const std::string ph = em_.fresh();
                        std::string inc;
                        if (hasElse) inc = "[ " + thenV + ", %" + LtEndBlock + " ], [ " + elseV + ", %" + LeEndBlock + " ]";
                        else inc = "[ " + preV + ", %" + LpreBlock + " ], [ " + thenV + ", %" + LtEndBlock + " ]";
                        em_.line(ph + " = phi i64 " + inc);
                        em_.regPayloadBySym[k] = ph;
                    }
                }
            }
            LiteralSourceEmitter(em_).mergeIf(litPre, litThen, hasElse ? &litElse : nullptr, LtEndBlock, LeEndBlock, LpreBlock);
            em_.restoreFacts(merged);
            FlatPiecesEmitter(em_).mergeBranch(fpPre, fpThen, hasElse ? &fpElse : nullptr);
        }

        // 循环写集扫描（性能纪律：写集必须指名到格，禁止无来源整批失效）：
        // mode=2 硬整批仅用于真不可分辨形态（写入目标无法归属到格，指名来源=该目标表达式本身）；
        // 调用走 mode=1——被调方只能写全局格与显式引用实参格（局部格无逃逸通道：取址/别名格已被
        // 直传/事实准入排除在外），故调用后失效 = 写集 ∪ 全部全局格，不连坐无关局部格；
        // 解构按其目标表达式逐个归属。写集在 mode=1 下仍完整走完（收集不中断）。
        std::unordered_set<std::string> StmtEmitter::loopWrittenPtrs(int begin, int end, int& mode) {
            std::unordered_set<std::string> written;
            mode = 0;
            if (!em_.pf || begin < 0 || end <= begin) { mode = 2; return written; }
            std::unordered_set<int> seen;
            std::vector<int> stack;
            auto noteTarget = [&](int tIdx) {
                if (tIdx < 0 || tIdx >= (int)em_.pf->exprs.size()) { em_.dynGone<void>("slowpath-loop-target-range"); mode = 2; return; }  // 慢路径桩：循环写目标越界不可分辨
                const Expr& t = em_.pf->exprs[(size_t)tIdx];
                if (t.kind == ExprKind::Name || t.kind == ExprKind::DotIndex) {
                    const std::string ptr = ValueEmitter(em_).addrOfName(t);
                    if (!ptr.empty()) written.insert(ptr); else { em_.dynGone<void>("slowpath-loop-target-unresolved"); mode = 2; }
                } else { em_.dynGone<void>("slowpath-loop-target-form"); mode = 2; }
            };
            for (int si = begin; si < end && si < (int)em_.pf->stmts.size() && mode < 2; ++si) {
                const Stmt& st = em_.pf->stmts[(size_t)si];
                if (st.kind == StmtKind::DestructureStmt)
                    for (const int tn : st.destructureNames) noteTarget(tn);
                if (st.expr >= 0) stack.push_back(st.expr);
                if (st.cond >= 0) stack.push_back(st.cond);
                while (!stack.empty() && mode < 2) {
                    int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= (int)em_.pf->exprs.size() || !seen.insert(ei).second) continue;
                    const Expr& e = em_.pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Call) {
                        em_.dynGone<void>("slowpath-loop-call");  // 慢路径桩：循环体内调用使全局格事实/直传失效（无调用点物化/失效精化前禁静默降级）
                        if (mode < 1) mode = 1;
                        // 调用实参根格（↑ 写回在调用点 writeback 处理，此处登记防调用前读点冒充上一轮值）：
                        for (const int ai : e.args) {
                            if (ai < 0 || ai >= (int)em_.pf->exprs.size()) continue;
                            const Expr& ae = em_.pf->exprs[(size_t)ai];
                            if (ae.kind == ExprKind::ArrowSeg && ae.a >= 0) noteTarget(ae.a);
                            else if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                                const std::string ptr = ValueEmitter(em_).addrOfName(ae);
                                if (!ptr.empty()) written.insert(ptr);
                            }
                        }
                    }
                    if (e.kind == ExprKind::Assign) noteTarget(e.a);
                    else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteTarget(e.a);
                    else if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Append && e.a >= 0) noteTarget(e.a);
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
            return written;
        }

        // 循环体入口事实失效：只失效体内被写格（回边携带），写集外格的 cellLen/cellProv 跨轮保留；
        // 含调用时只加失效全部全局格（'@' 键：被调方可写任意全局格，来源见 loopWrittenPtrs），
        // 局部格事实保留；仅目标不可分辨的硬整批才整表清空。
        void StmtEmitter::clearLoopCarriedFacts(int begin, int end) {
            int mode = 0;
            const std::unordered_set<std::string> written = loopWrittenPtrs(begin, end, mode);
            if (mode >= 2) { em_.dynGone<void>("slowpath-loop-facts-blanket"); em_.cellProv.clear(); em_.cellLen.clear(); em_.cellStrLen.clear(); em_.unionFreshZero.clear(); return; }  // 慢路径桩（不可达兜底，遭遇点已在 loopWrittenPtrs 崩溃）
            for (const auto& ptr : written) { em_.cellProv.erase(ptr); em_.cellLen.erase(ptr); em_.cellStrLen.erase(ptr); em_.unionFreshZero.erase(ptr); }
            if (mode == 1) {
                for (auto it = em_.cellProv.begin(); it != em_.cellProv.end();) it = (!it->first.empty() && it->first[0] == '@') ? em_.cellProv.erase(it) : std::next(it);
                for (auto it = em_.cellLen.begin(); it != em_.cellLen.end();) it = (!it->first.empty() && it->first[0] == '@') ? em_.cellLen.erase(it) : std::next(it);
                for (auto it = em_.cellStrLen.begin(); it != em_.cellStrLen.end();) it = (!it->first.empty() && it->first[0] == '@') ? em_.cellStrLen.erase(it) : std::next(it);
                for (auto it = em_.unionFreshZero.begin(); it != em_.unionFreshZero.end();) it = (!(*it).empty() && (*it)[0] == '@') ? em_.unionFreshZero.erase(it) : std::next(it);
            }
        }


        inline void StmtEmitter::emitStmtRange(int b, int e, bool tail) {
            if (b < 0) return;
            const bool savedTailCtx9 = em_.stmtTailCtx;
            const int savedTailRoot9 = em_.tailCallRootExpr;
            std::vector<int> direct9;
            for (int i9 = b; i9 < e && i9 < (int)em_.pf->stmts.size();) {
                const int nx9 = rp::modules::stmtSpanEnd(em_.pf->stmts, i9);
                if (em_.pf->stmts[(size_t)i9].enclosingFunc == em_.curEnc && !em_.pf->stmts[(size_t)i9].dead) direct9.push_back(i9);
                i9 = nx9 > i9 ? nx9 : i9 + 1;
            }
            // 直接子节点迭代：嵌套语句由父语句发射负责，扁平逐个访问随深度指数重复（stmtDone 守卫仍保留）
            for (int i = b; i < e && i < (int)em_.pf->stmts.size();) {
                const int nx = rp::modules::stmtSpanEnd(em_.pf->stmts, i);
                if (em_.pf->stmts[(size_t)i].enclosingFunc != em_.curEnc) { i = nx > i ? nx : i + 1; continue; }  // 嵌套函数体语句：只在本函数被调时发射
                if (em_.pf->stmts[(size_t)i].dead) { i = nx > i ? nx : i + 1; continue; }  // 编译期可决定死分支：不发射（表达式未被检查）
                // 连续 print 同一寄存器 tag 变量折叠：只对 tag 寄存器判一次（各选项块内连打多遍）
                if (em_.pf->stmts[(size_t)i].kind == StmtKind::PrintStmt &&
                    !(i < (int)em_.stmtDone.size() && em_.stmtDone[(size_t)i])) {
                    std::string fkey;
                    const int run = PrintEmitter(em_).regTagPrintRun(i, e, fkey);
                    if (run >= 2) {
                        em_.stmtTailCtx = false; em_.tailCallRootExpr = -1;  // print 直打折叠不是尾调用点
                        for (int j = i; j < i + run && j < (int)em_.stmtDone.size(); ++j) em_.stmtDone[(size_t)j] = 1;
                        PrintEmitter(em_).emitPrintRegTagRun(fkey, run);
                        i += run;
                        continue;
                    }
                }
                // 连续 print 融合：小整数+静态文本段一次容量判定与一次游标写回（语句序步骤）
                if (em_.pf->stmts[(size_t)i].kind == StmtKind::PrintStmt &&
                    !(i < (int)em_.stmtDone.size() && em_.stmtDone[(size_t)i])) {
                    const auto stepAtR = [&](int p, FusionAct& act) -> bool {
                        if (p < 0 || p >= e || p >= (int)em_.pf->stmts.size()) return false;
                        act.type = em_.pf->stmts[(size_t)p].kind == StmtKind::PrintStmt ? 0 : 1;
                        act.idx = p;
                        return true;
                    };
                    const int frun = PrintEmitter(em_).printFusionRunSteps(stepAtR, i);
                    if (frun >= 2) {
                        em_.stmtTailCtx = false; em_.tailCallRootExpr = -1;  // print 融合直打不是尾调用点
                        for (int j = i; j < i + frun && j < (int)em_.stmtDone.size(); ++j) em_.stmtDone[(size_t)j] = 1;
                        PrintEmitter(em_).emitPrintFusionSteps(stepAtR, i, frun);
                        i += frun;
                        continue;
                    }
                }
                if (!(i < (int)em_.stmtDone.size() && em_.stmtDone[(size_t)i])) {
                    if (i < (int)em_.stmtDone.size()) em_.stmtDone[(size_t)i] = 1;
                    // TCO 尾位置：本区间在尾部（tail）且其后直接子句仅剩裸 return（↑）时本句为函数尾位；
                    // if/switch 分支据 stmtTailCtx 向下传递；根 call 语句登记尾调根表达式（仅裸 call 语句可转回边）
                    bool effTail9 = tail;
                    if (effTail9) {
                        for (const int dj9 : direct9) {
                            if (dj9 > i && em_.pf->stmts[(size_t)dj9].kind != StmtKind::ReturnStmt) { effTail9 = false; break; }
                        }
                    }
                    em_.stmtTailCtx = effTail9;
                    const Stmt& st9 = em_.pf->stmts[(size_t)i];
                    em_.tailCallRootExpr = (effTail9 && st9.kind == StmtKind::ExprStmt && st9.expr >= 0 &&
                                        st9.expr < (int)em_.pf->exprs.size() && em_.pf->exprs[(size_t)st9.expr].kind == ExprKind::Call)
                                           ? st9.expr : -1;
                    emitStmt(em_.pf->stmts[(size_t)i]);
                }
                i = nx > i ? nx : i + 1;
            }
            em_.stmtTailCtx = savedTailCtx9;
            em_.tailCallRootExpr = savedTailRoot9;
        }

        // 函数入口布格：输出参数格直接用入参 ptr，输入参数与局部一律新建格并清零



        void StmtEmitter::copyInShadows(const Stmt& s) {
            for (const InitShadowInfo& info : s.initShadows) {
                if (info.shadowRec < 0 || info.shadowRec >= (int)em_.pf->variables.size()) continue;
                const std::string dst = em_.slotAt(em_.pf->variables[(size_t)info.shadowRec].slot);
                std::string v = em_.noneVal();
                if (isLocalish(info.outerKind)) v = em_.dynGone<std::string>("loadFrom");
                else if (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)
                    v = em_.dynGone<std::string>("loadFrom");
                StoreEmitter(em_).storeTo(dst, v);
                if (StoreEmitter(em_).infoForPtr(dst).native()) em_.detachFreshForCellLoad(v);
            }
        }
    }  // namespace detail
}  // namespace rp::cli
