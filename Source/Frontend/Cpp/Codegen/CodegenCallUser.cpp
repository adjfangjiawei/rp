#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "StoreEmitter.h"
#include "StrCompare.h"
#include "LiteralSource.h"

// CallEmitter 方法定义：用户调用实参绑定与签名构建（emitUserCallT/emitDirectUserCall/bindUserCallArgs/buildUserCallSig/finishUserCall；类声明在 CallEmitter.h；自 CodegenCallEmit.cpp 拆出）。


namespace rp::cli {
    namespace detail {


        TVal CallEmitter::emitUserCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            const CallSite* cs = (e.callSite >= 0 && e.callSite < (int)em_.pf->calls.size())
                ? &em_.pf->calls[(size_t)e.callSite] : nullptr;
            if (cs && cs->viaFuncStored) return emitViaFuncStoredCall(e, *cs, outPtrs);
            if (!cs || cs->targetFunc < 0 || cs->targetFile < 0) {
                em_.dynGone<void>("slowpath-call-unresolved");  // 慢路径桩：调用目标未解析静默求值实参后丢弃，命中即崩溃
                for (const int ai : e.args) (void)ValueEmitter(em_).emitValueT(ai);
                return ValueEmitter(em_).makeNoneT();
            }
            return emitDirectUserCall(e, eidx, outPtrs, *cs);
        }

        // 已解析目标的用户调用直发（普通调用与逐点折叠的间接调用共用）
        TVal CallEmitter::emitDirectUserCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs, const CallSite& csRef) {
            const CallSite* cs = &csRef;
            // 逐点折叠解析后的直调（规范 3.12/3.13，如 cb(v) 经帧绑定解析为 inc）：语句位结果
            // none 时先试参数代入内联直达被调体（实参假变长随帧穿透至 sink、被调体直接打印），
            // 不可折叠再回退普通调用。诸门判定均在发射任何实参之前，试败无副作用
            if (outPtrs == nullptr && eidx >= 0 && cs->targetFile == em_.fileId && em_.singleTypeOf(eidx) == "none" &&
                tryEmitInlineCallFor(e, eidx, csRef))
                return ValueEmitter(em_).makeNoneT();
            const FunctionDecl& fn = functionAt(*em_.sys, cs->targetFile, cs->targetFunc);
            const std::string sym = em_.symOf(cs->targetFile, cs->targetFunc);
            CallEmitter(em_).ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cs->targetFile << 32) | (unsigned int)cs->targetFunc;
            const bool nativeAbi = em_.sigNativeAbiFor(sym, fn);
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, cs, sigKey, nativeAbi, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            // 返回虚重复（运行期次数）：计次快照自对应形参的实参寄存器派生并按调用表达式登记，
            // 调用方打印读点据此流式（规范 3.15：快照随返回值在寄存器中传播）
            if (e.repRuntime && e.repCountParam >= 0 && e.repCountParam < np && argExprOfParam[(size_t)e.repCountParam] >= 0) {
                const int cp9 = e.repCountParam;
                const std::string cv9 = ValueEmitter(em_).int64OfT(paramArgT[(size_t)cp9], argExprOfParam[(size_t)cp9]);
                if (!cv9.empty()) {
                    const std::string t1 = em_.fresh();
                    em_.line(t1 + " = add nsw i64 " + cv9 + ", 1");
                    const std::string t2 = em_.fresh();
                    em_.line(t2 + " = icmp slt i64 " + t1 + ", 0");
                    const std::string t3 = em_.fresh();
                    em_.line(t3 + " = select i1 " + t2 + ", i64 0, i64 " + t1);
                    em_.repTotalRegByExpr[eidx] = t3;
                }
            }
            const std::string sig = buildUserCallSig(e, fn, sigKey, nativeAbi, paramArgT, argExprOfParam, paramPtr);
            LiteralSourceEmitter(em_).materializeEligibleGlobals();  // 调用前物化资格全局格（被调方可能读到缓冲）
            em_.line("call void @" + sym + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, nativeAbi, paramPtr, outPtrs);
        }

        std::string CallEmitter::resolveUserOutPtr(int aidx, const CellInfo& oi, bool nativeAbi) {
            const Expr& ae = em_.pf->exprs[(size_t)aidx];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string pp = ValueEmitter(em_).addrOfName(ae);
                if (!pp.empty()) return pp;
            }
            if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                const Expr& base = em_.pf->exprs[(size_t)ae.a];
                if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                    const std::string bp = ValueEmitter(em_).addrOfName(base);
                    if (!bp.empty()) {
                        CellInfo binfo = StoreEmitter(em_).infoForPtr(bp);
                        if (binfo.kind == CellKind::Tuple) {
                            TVal it = ValueEmitter(em_).emitValueT(ae.b);
                            const std::string iraw = ValueEmitter(em_).int64OfT(it, ae.b);
                            if (!iraw.empty()) {
                                const int n = (int)binfo.shape.elemTypes.size();
                                const std::string adj = em_.fresh(), neg = em_.fresh(), nn = em_.fresh();
                                em_.line(neg + " = icmp slt i64 " + iraw + ", 0");
                                em_.line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                                em_.line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                std::string sel;
                                for (int i = 0; i < n; ++i) {
                                    const std::string ep = em_.fresh();
                                    em_.line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                    if (sel.empty()) { sel = ep; continue; }
                                    const std::string c = em_.fresh(), s2 = em_.fresh();
                                    em_.line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                    em_.line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                    sel = s2;
                                }
                                if (!sel.empty()) return sel;
                            }
                        }
                    }
                }
            }
            if (nativeAbi || oi.native()) {
                TVal v = ValueEmitter(em_).emitValueT(aidx);
                const std::string tmp = em_.fresh();
                const std::string ty = KindsEmitter(em_).tyForInfo(oi);
                em_.line(tmp + " = alloca " + ty);
                em_.line("store " + ty + " " + em_.zeroTextForInfo(oi) + ", ptr " + tmp);
                StoreEmitter(em_).storeTyped(tmp, v, oi, aidx);
                return tmp;
            }
            return addrOfArg(aidx);
        }

        void CallEmitter::bindUserCallArgs(const Expr& e, const FunctionDecl& fn, const CallSite* cs, long long sigKey, bool nativeAbi,
                                       std::vector<TVal>& paramArgT, std::vector<int>& argExprOfParam, std::vector<char>& hasArgT,
                                       std::vector<std::string>& paramPtr, std::vector<char>& argUsed) {
            const int np = (int)fn.params.size();
            const auto resolveOut = [&](int aidx, const CellInfo& oi) -> std::string {
                const Expr& ae = em_.pf->exprs[(size_t)aidx];
                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                    const std::string pp = ValueEmitter(em_).addrOfName(ae);
                    if (!pp.empty()) return pp;
                }
                if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                    const Expr& base = em_.pf->exprs[(size_t)ae.a];
                    if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                        const std::string bp = ValueEmitter(em_).addrOfName(base);
                        if (!bp.empty()) {
                            CellInfo binfo = StoreEmitter(em_).infoForPtr(bp);
                            if (binfo.kind == CellKind::Tuple) {
                                TVal it = ValueEmitter(em_).emitValueT(ae.b);
                                const std::string iraw = ValueEmitter(em_).int64OfT(it, ae.b);
                                if (!iraw.empty()) {
                                    const int n = (int)binfo.shape.elemTypes.size();
                                    const std::string adj = em_.fresh(), neg = em_.fresh(), nn = em_.fresh();
                                    em_.line(neg + " = icmp slt i64 " + iraw + ", 0");
                                    em_.line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                                    em_.line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                    std::string sel;
                                    for (int i = 0; i < n; ++i) {
                                        const std::string ep = em_.fresh();
                                        em_.line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                        if (sel.empty()) { sel = ep; continue; }
                                        const std::string c = em_.fresh(), s2 = em_.fresh();
                                        em_.line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                        em_.line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                        sel = s2;
                                    }
                                    if (!sel.empty()) return sel;
                                }
                            }
                        }
                    }
                }
                if (nativeAbi || oi.native()) {
                    TVal v = ValueEmitter(em_).emitValueT(aidx);
                    const std::string tmp = em_.fresh();
                    const std::string ty = KindsEmitter(em_).tyForInfo(oi);
                    em_.line(tmp + " = alloca " + ty);
                    em_.line("store " + ty + " " + em_.zeroTextForInfo(oi) + ", ptr " + tmp);
                    StoreEmitter(em_).storeTyped(tmp, v, oi, aidx);
                    return tmp;
                }
                return addrOfArg(aidx);
            };
            for (size_t j = 0; j < e.args.size(); ++j) {
                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                if (pi >= 0 && pi < np) {
                    argUsed[j] = 1;
                    if (fn.params[(size_t)pi].output)
                        paramPtr[(size_t)pi] = resolveUserOutPtr(e.args[j], CallEmitter(em_).sigInfoOf(sigKey, true, pi), nativeAbi);
                    else {
                        const Expr& ae2 = em_.pf->exprs[(size_t)e.args[j]];
                        // 函数值实参：按目标参数形态传值（常量化参数传零值不存地址；存储形态传 tag+地址）
                        paramArgT[(size_t)pi] = ae2.funcValue ? funcArgValueT(ae2, fn.params[(size_t)pi])
                                                             : ValueEmitter(em_).emitValueT(e.args[j]);
                        hasArgT[(size_t)pi] = 1;
                        argExprOfParam[(size_t)pi] = e.args[j];
                    }
                }
            }
            for (size_t j = 0; j < e.args.size(); ++j)
                if (!argUsed[j]) (void)ValueEmitter(em_).emitValueT(e.args[j]);
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                if (pm.output) {
                    if (paramPtr[(size_t)i].empty()) {
                        const CellInfo oi = CallEmitter(em_).sigInfoOf(sigKey, true, i);
                        if (nativeAbi || oi.native()) {
                            const std::string tmp = em_.fresh();
                            const std::string ty = KindsEmitter(em_).tyForInfo(oi);
                            em_.line(tmp + " = alloca " + ty);
                            em_.line("store " + ty + " " + em_.zeroTextForInfo(oi) + ", ptr " + tmp);
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                StoreEmitter(em_).storeTyped(tmp, emitForeignDefaultT(cs->targetFile, pm.defaultExpr), oi);
                            paramPtr[(size_t)i] = tmp;
                        } else {
                            const std::string tmp = em_.fresh();
                            em_.dynGone<void>("dyn-line-emit");
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                StoreEmitter(em_).storeTo(tmp, emitForeignDefault(cs->targetFile, pm.defaultExpr));
                            else
                                StoreEmitter(em_).storeTo(tmp, em_.noneVal());
                            paramPtr[(size_t)i] = tmp;
                        }
                    }
                } else if (!hasArgT[(size_t)i]) {
                    if (pm.hasDefault && pm.defaultExpr >= 0)
                        paramArgT[(size_t)i] = nativeAbi ? emitForeignDefaultT(cs->targetFile, pm.defaultExpr)
                                                         : em_.dynGone<TVal>("makeDynT");
                    else
                        paramArgT[(size_t)i] = ValueEmitter(em_).makeNoneT();
                    hasArgT[(size_t)i] = 1;
                }
            }
        }

        std::string CallEmitter::buildUserCallSig(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<TVal>& paramArgT, const std::vector<int>& argExprOfParam,
                                              const std::vector<std::string>& paramPtr) {
            const int np = (int)fn.params.size();
            const auto fsigItC = em_.fnSigByKey.find(sigKey);
            // 运行期虚重复形参：取实参快照总份数（实参 TVal.repTotal / 寄存器表 / 快照槽三路取源）
            const auto paramRepFactor = [&](int pi2) -> std::string {
                const TVal& at9 = paramArgT[(size_t)pi2];
                if (!at9.repTotal.empty()) return at9.repTotal;
                const int aei2 = (pi2 >= 0 && pi2 < (int)argExprOfParam.size()) ? argExprOfParam[(size_t)pi2] : -1;
                const auto itr2 = em_.repTotalRegByExpr.find(aei2);
                if (itr2 != em_.repTotalRegByExpr.end()) return itr2->second;
                if (aei2 >= 0 && !ValueEmitter(em_).snapPtrOf(aei2).empty())
                    return ValueEmitter(em_).loadSnapVal(ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)aei2]));
                if (at9.repBase < 0) return std::string("0");  // 本调用点实参非虚重复：快照载体无人消费（汇合读点已另行判定）
                em_.dynGone<void>("rep-param-snap");
                return std::string();
            };
            std::string sig;
            for (int i = 0; i < np; ++i) {
                // 常量化函数值参数不传操作数（被调体内经该参数的调用已直达常量目标，规范 3.11）
                if (!fn.params[(size_t)i].output && fn.params[(size_t)i].paramFuncValue && fn.params[(size_t)i].paramFuncConstFile >= 0) continue;
                if (!sig.empty()) sig += ", ";
                if (fn.params[(size_t)i].output) sig += "ptr " + paramPtr[(size_t)i];
                else if (fsigItC != em_.fnSigByKey.end() && i < (int)fsigItC->second.inAlias.size() && fsigItC->second.inAlias[(size_t)i]) {
                    // 只读参数别名：名字实参直传原格指针（同种类同内联长才可）；其余落临时格
                    const CellInfo ii = CallEmitter(em_).sigInfoOf(sigKey, false, i);
                    std::string pp;
                    const int aei = argExprOfParam[(size_t)i];
                    if (aei >= 0 && aei < (int)em_.pf->exprs.size()) {
                        const Expr& ae = em_.pf->exprs[(size_t)aei];
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) pp = ValueEmitter(em_).addrOfName(ae);
                    }
                    // 物化参数（写参类）：别名指针只指向本调用的临时格（下方强制构造），
                    // 绝不直传实参格——被调帧写 t 只落临时格，副本语义与无条件写同理。
                    const bool forceTemp = fn.params[(size_t)i].paramOwnMaxLen >= 0;
                    if (forceTemp) pp.clear();
                    if (!pp.empty()) {
                        const CellInfo pi2 = StoreEmitter(em_).infoForPtr(pp);
                        bool aliasOk = pi2.kind == ii.kind;
                        if (aliasOk && ii.kind == CellKind::Str && ii.inlineTerm) {
                            // 终止符借用：实参格须同宽，或自带 \0 槽且内容宽不超统一宽
                            // （\0 槽保证借用不越实参格宽；rp 长度仍只取编译期事实）；其余落下方临时格补零。
                            aliasOk = pi2.inlineLen == ii.inlineLen ||
                                      (pi2.inlineTerm && pi2.inlineLen >= 0 && pi2.inlineLen <= ii.inlineLen);
                        } else if (aliasOk && ii.kind == CellKind::Str && ii.inlineLen > 0) {
                            aliasOk = pi2.inlineLen == ii.inlineLen;
                        }
                        if (!aliasOk) pp.clear();
                    }
                    if (pp.empty()) {
                        pp = em_.fresh();
                        const std::string ty = KindsEmitter(em_).tyForInfo(ii);
                        em_.line(pp + " = alloca " + ty);
                        em_.line("store " + ty + " " + em_.zeroTextForInfo(ii) + ", ptr " + pp);
                        StoreEmitter(em_).storeTyped(pp, paramArgT[(size_t)i], ii, aei);
                    }
                    sig += "ptr " + pp;
                }
                else if (nativeAbi) {
                    const CellInfo ii = CallEmitter(em_).sigInfoOf(sigKey, false, i);
                    TVal cv = ValueEmitter(em_).convertNativeToInfo(paramArgT[(size_t)i], ii);
                    sig += KindsEmitter(em_).tyForInfo(ii) + " " + cv.v;
                } else sig += em_.dynGone<std::string>("sig-arg-dyn") + em_.dynGone<std::string>("packToDyn");
            }
            // 运行期虚重复形参：快照总份数作隐藏 i64 参数随调用传递（规范 3.2 寄存器穿透）
            for (int i = 0; i < np; ++i) {
                if (fn.params[(size_t)i].paramRepSnap) {
                    if (!sig.empty()) sig += ", ";
                    sig += "i64 " + paramRepFactor(i);
                }
            }
            {
                const auto cit = em_.capturesByKey.find(sigKey);
                if (cit != em_.capturesByKey.end())
                    for (const auto& ci : cit->second) {
                        if (!sig.empty()) sig += ", ";
                        sig += "ptr " + em_.captureArgOf(ci, 0);
                    }
            }
            return sig;
        }

        TVal CallEmitter::finishUserCall(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<std::string>& paramPtr, std::vector<std::string>* outPtrs) {
            {   // 调用后失效：全局格被调方可能读写（资格格已在调用前物化、缓冲新鲜）；非资格条目整清；
                // 资格局部格被调方不可达（扫描规则排除形参/取址/实参形态），条目保留，读点仍直取池。
                auto& lmp = em_.litSourceState.byPtr;
                for (auto it = lmp.begin(); it != lmp.end();) {
                    const bool keepLocal = !it->first.empty() && it->first[0] != '@' && LiteralEmitter(em_).litEligible(it->first);
                    if (keepLocal) ++it; else it = lmp.erase(it);
                }
            }
            const int np = (int)fn.params.size();
            for (size_t j = 0; j < e.args.size(); ++j) {
                const Expr& ae = em_.pf->exprs[(size_t)e.args[j]];
                if (ae.movedFrom) {
                    const std::string pp = ValueEmitter(em_).addrOfName(ae);
                    if (!pp.empty()) StoreEmitter(em_).storeTo(pp, em_.noneVal());
                }
            }
            std::vector<int> outs;
            for (int i = 0; i < np; ++i) if (fn.params[(size_t)i].output) outs.push_back(i);
            em_.lastCallOutPtrs.clear();
            em_.lastCallOutInfos.clear();
            for (const int oi2 : outs) {
                em_.lastCallOutPtrs.push_back(paramPtr[(size_t)oi2]);
                em_.lastCallOutInfos.push_back(CallEmitter(em_).sigInfoOf(sigKey, true, oi2));
            }
            if (outPtrs) *outPtrs = paramPtr;
            if (outs.empty()) return ValueEmitter(em_).makeNoneT();
            if (outs.size() == 1) {
                const CellInfo oi = CallEmitter(em_).sigInfoOf(sigKey, true, outs[0]);
                if (oi.native()) return StoreEmitter(em_).loadTyped(paramPtr[(size_t)outs[0]], oi);
                return em_.dynGone<TVal>("makeDynT");
            }
            if (nativeAbi) {
                bool allNat = true;
                for (const int oi2 : outs) {
                    const CellInfo oi = CallEmitter(em_).sigInfoOf(sigKey, true, oi2);
                    if (!oi.native() || oi.kind == CellKind::Tuple) allNat = false;
                }
                if (allNat) {
                    TupleShape sh;
                    std::vector<TVal> elems;
                    for (const int oi2 : outs) {
                        const CellInfo oi = CallEmitter(em_).sigInfoOf(sigKey, true, oi2);
                        sh.elemTypes.push_back(oi.typeName);
                        sh.elemTys.push_back(KindsEmitter(em_).tyForInfo(oi));
                        elems.push_back(StoreEmitter(em_).loadTyped(paramPtr[(size_t)oi2], oi));
                    }
                    sh.llvmTy = "{ ";
                    for (size_t i = 0; i < sh.elemTys.size(); ++i) {
                        if (i) sh.llvmTy += ", ";
                        sh.llvmTy += sh.elemTys[i];
                    }
                    sh.llvmTy += " }";
                    return ValueEmitter(em_).buildTupleT(elems, sh);
                }
            }
            {
                const std::string arr = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                for (size_t k = 0; k < outs.size(); ++k) {
                    const int pi = outs[k];
                    const CellInfo oi = CallEmitter(em_).sigInfoOf(sigKey, true, pi);
                    std::string dv;
                    if (oi.native()) dv = em_.dynGone<std::string>("packToDyn");
                    else dv = StoreEmitter(em_).emitStrEscapeCopy(em_.dynGone<std::string>("loadFrom"));
                    const std::string ep = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                }
                return em_.dynGone<TVal>("makeDynT");
            }
        }

    }  // namespace detail
}  // namespace rp::cli
