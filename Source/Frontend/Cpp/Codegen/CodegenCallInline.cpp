#include "CodegenEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"

// Emitter 方法定义：调用与参数传递（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        // 参数代入内联发射：实参先求值一次，函数体在被调帧下直接发射，形参读取实参寄存器值
        bool Emitter::tryEmitInlineCall(const Expr& e, int eidx) {
            if (!pf || e.callSite < 0 || e.callSite >= (int)pf->calls.size()) { dynGone<void>("slowpath-inline-callsite"); return false; }  // 慢路径桩：调用站点不可索引
            return tryEmitInlineCallFor(e, eidx, pf->calls[(size_t)e.callSite]);
        }

        // 参数代入内联（显式目标版）：逐点折叠解析后的直调（3.12/3.13，如 cb(v) 经帧绑定
        // 解析为 inc）以解析后 CallSite 试内联——原站点 targetFunc 未定、走原版必拒
        bool Emitter::tryEmitInlineCallFor(const Expr& e, int eidx, const CallSite& cs) {
            if (!pf) { dynGone<void>("slowpath-inline-nopf"); return false; }
            if (cs.targetFunc < 0 || cs.targetFile != fileId) { dynGone<void>("slowpath-inline-target"); return false; }  // 慢路径桩：间接/跨文件调用不内联
            const int fi = cs.targetFunc;
            if (fi < 0 || fi >= (int)pf->functions.size()) { dynGone<void>("slowpath-inline-targetrange"); return false; }
            if ((int)inlineStack.size() >= 3) { dynGone<void>("slowpath-inline-depth"); return false; }  // 慢路径桩：内联帧深超限
            for (const InlineFrame& fr : inlineStack)
                if (fr.enc == fi) { dynGone<void>("slowpath-inline-recursive"); return false; }  // 慢路径桩：递归调用不内联
            if (!inlineEligible(fi)) { dynGone<void>("slowpath-inline-ineligible"); return false; }  // 慢路径桩：内联资格门拒绝（谓词内部各门由本桩兜底）
            const FunctionDecl& fn = pf->functions[(size_t)fi];
            const int np = (int)fn.params.size();
            // 实参纯净性：子树含调用/赋值/箭头时快照求值与普通调用的次序不可等同，回退
            const auto subtreeImpure = [&](int root) {
                std::vector<int> stack{root};
                int guard = 0;
                while (!stack.empty()) {
                    const int i = stack.back();
                    stack.pop_back();
                    if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                    const Expr& ex = pf->exprs[(size_t)i];
                    // 虚重复单箭头（假变长）放行内联：次数在调用点求值一次、总份数随实参值(TVal.repTotal/lenVal)携带，
                    // 与普通调用的求值次序一致；拼接形箭头与含写回/调用的子式仍回退普通调用
                    const bool fakeRepArrow = ex.kind == ExprKind::ArrowSeg && ex.repBase >= 0 &&
                        ex.arrowRun == "\xE2\x86\x91";
                    if ((ex.kind == ExprKind::Call || ex.kind == ExprKind::Assign ||
                        ex.kind == ExprKind::ArrowChain || (ex.kind == ExprKind::ArrowSeg && !fakeRepArrow)))
                        return true;
                    if (ex.a >= 0) stack.push_back(ex.a);
                    if (ex.b >= 0) stack.push_back(ex.b);
                    for (const int a : ex.args) stack.push_back(a);
                }
                return false;
            };
            for (const int ai : e.args)
                if (subtreeImpure(ai)) { dynGone<void>("slowpath-inline-impurearg"); return false; }  // 慢路径桩：实参子树含调用/赋值/箭头
            // 实参引用的全局名若被函数体直写，快照值与逐点读格不同，回退普通调用
            {
                std::set<std::string> argNames, bodyWNames;
                const auto collectNames = [&](int root) {
                    std::vector<int> stack{root};
                    int guard = 0;
                    while (!stack.empty()) {
                        const int i = stack.back();
                        stack.pop_back();
                        if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                        const Expr& ex = pf->exprs[(size_t)i];
                        if (ex.kind == ExprKind::Name && !ex.parts.empty() &&
                            (ex.bindKind == VarBinding::TrueGlobal || ex.bindKind == VarBinding::BlockGlobal ||
                             ex.bindKind == VarBinding::LiteralGlobal))
                            argNames.insert(ex.parts[0]);
                        if (ex.a >= 0) stack.push_back(ex.a);
                        if (ex.b >= 0) stack.push_back(ex.b);
                        for (const int a : ex.args) stack.push_back(a);
                    }
                };
                for (const int ai : e.args) collectNames(ai);
                if (!argNames.empty()) {
                    const auto isGlobalKind = [](VarBinding k) {
                        return k == VarBinding::TrueGlobal || k == VarBinding::BlockGlobal ||
                               k == VarBinding::LiteralGlobal;
                    };
                    for (const VarStmt& vs : pf->variables) {
                        if (vs.enclosingFunc != fi || !isGlobalKind(vs.binding)) continue;
                        if (vs.form == VarForm::Assign || vs.form == VarForm::GlobalAssign ||
                            vs.form == VarForm::ColonEq || vs.form == VarForm::ExternAssign) {
                            const std::string nm = vs.lhsParts.empty() ? vs.name : vs.lhsParts[0];
                            if (!nm.empty()) bodyWNames.insert(nm);
                        }
                    }
                    for (int ei = 0; ei < (int)pf->exprs.size(); ++ei) {
                        const Expr& ex = pf->exprs[(size_t)ei];
                        if (ex.encFunc != fi) continue;
                        if ((ex.kind == ExprKind::Assign || ex.kind == ExprKind::ArrowSeg) &&
                            ex.a >= 0 && ex.a < (int)pf->exprs.size()) {
                            const Expr& tgt = pf->exprs[(size_t)ex.a];
                            if (tgt.kind == ExprKind::Name && !tgt.parts.empty() && isGlobalKind(tgt.bindKind))
                                bodyWNames.insert(tgt.parts[0]);
                        }
                    }
                    for (const std::string& nm : argNames)
                        if (bodyWNames.count(nm)) { dynGone<void>("slowpath-inline-globalwrite"); return false; }  // 慢路径桩：实参全局名被函数体直写
                }
            }
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> argUsed(e.args.size(), 0);
            for (size_t j = 0; j < e.args.size(); ++j) {
                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                if (pi >= 0 && pi < np && !fn.params[(size_t)pi].output) {
                    argUsed[j] = 1;
                    argExprOfParam[(size_t)pi] = e.args[j];
                }
            }
            // 函数值参数逐点折叠门（规范 3.12/3.13）：实参须解析为已知常量候选，否则本
            // 调用点不内联（回退普通调用/存储间接调用发射），且须在发射任何实参之前判定
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                if (!pm.paramFuncValue || pm.output) continue;
                int ae9 = argExprOfParam[(size_t)i];
                if (ae9 < 0 && pm.hasDefault && pm.defaultExpr >= 0) ae9 = pm.defaultExpr;
                std::pair<int, int> fc9;
                if (ae9 < 0 || ae9 >= (int)pf->exprs.size() ||
                    !inlineFuncConstOf(pf->exprs[(size_t)ae9], fc9)) { dynGone<void>("slowpath-inline-funcparam"); return false; }  // 慢路径桩：函数值实参非常量候选
            }
            InlineFrame fr;
            fr.enc = fi;
            for (size_t j = 0; j < e.args.size(); ++j)
                if (!argUsed[j]) (void)emitValueT(e.args[j]);
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                TVal v;
                if (pm.paramFuncValue && !pm.output) v = makeNoneT();  // 函数值形参不求值实参：被调者由 fr.funcConst 逐点绑定承载（门已验常量可解析）；funcRef 实参名无格可读，求值必崩（fn312 多候选形态）
                else if (argExprOfParam[(size_t)i] >= 0) v = emitValueT(argExprOfParam[(size_t)i]);
                else if (pm.hasDefault && pm.defaultExpr >= 0) v = emitForeignDefaultT(fileId, pm.defaultExpr);
                else v = makeNoneT();
                if (argExprOfParam[(size_t)i] >= 0 && v.repTotal.empty() &&
                    !FlatPiecesEmitter(*this).hasEntry(argExprOfParam[(size_t)i])) {  // F: 跟踪切片实参不盖重复基底章
                    // 实参为名/格载运行期虚重复时快照在调用方槽/寄存器表：随别名值穿透（规范 3.11 直达链）
                    const int aei9 = argExprOfParam[(size_t)i];
                    const auto itr9 = repTotalRegByExpr.find(aei9);
                    if (itr9 != repTotalRegByExpr.end()) v.repTotal = itr9->second;
                    else if (!snapPtrOf(aei9).empty()) v.repTotal = loadSnapVal(addrOfName(pf->exprs[(size_t)aei9]));
                    if (v.repBase < 0 && pf->exprs[(size_t)aei9].repBase >= 0) v.repBase = pf->exprs[(size_t)aei9].repBase;
                }
                if (pm.paramFuncValue && !pm.output) {
                    const int ae9 = argExprOfParam[(size_t)i] >= 0 ? argExprOfParam[(size_t)i] : pm.defaultExpr;
                    std::pair<int, int> fc9;
                    if (ae9 >= 0 && ae9 < (int)pf->exprs.size() &&
                        inlineFuncConstOf(pf->exprs[(size_t)ae9], fc9)) fr.funcConst[i] = fc9;
                }
                fr.params[i] = v;
            }
            const int savedEnc = curEnc;
            const std::string savedRet = retLabel;
            std::vector<CellInfo> savedSlotInfo = curSlotInfo;
            std::vector<std::string> savedSlotPtr = slotPtr;
            const CellFacts savedFacts = snapFacts();
            const FlatPiecesState savedFp = flatPiecesState;
            const LiteralSourceState savedLit = litSourceState;
            flatPiecesState = FlatPiecesState();  // F: 内联体独立跟踪，返回后恢复调用方状态
            const std::string endLabel = freshLabel();
            inlineStack.push_back(fr);
            curEnc = fi;
            retLabel = endLabel;
            curSlotInfo.assign((size_t)np, CellInfo{});
            slotPtr.assign((size_t)np, "");
            for (int i = 0; i < np; ++i) {
                const std::string sk = std::to_string(fileId) + ":" + std::to_string(fi) + ":" + std::to_string(i);
                const auto sit = slotInfoByKey.find(sk);
                if (sit != slotInfoByKey.end()) curSlotInfo[(size_t)i] = sit->second;
            }
            for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)stmtDone.size(); ++si)
                stmtDone[(size_t)si] = 0;
            emitStmtRange(fn.bodyBegin, fn.bodyEnd);
            line("br label %" + endLabel);
            block(endLabel);
            inlineStack.pop_back();
            curEnc = savedEnc;
            retLabel = savedRet;
            curSlotInfo = std::move(savedSlotInfo);
            slotPtr = std::move(savedSlotPtr);
            {
                CellFacts cur = snapFacts();
                restoreFacts(mergeFacts(savedFacts, cur));
            }
            flatPiecesState = savedFp;
            LiteralSourceEmitter(*this).restoreDropChanged(savedLit);  // 内联体写格不冒充调用方来源
            return true;
        }

    }  // namespace detail
}  // namespace rp::cli
