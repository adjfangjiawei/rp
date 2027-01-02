#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "StoreEmitter.h"
#include "StrCompare.h"
#include "LiteralSource.h"

// Emitter 方法定义：调用与参数传递（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        TVal CallEmitter::emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            if (e.foldedBasic) {
                std::string sym;
                if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                    sym = LiteralEmitter(em_).litSymFor(em_.fileId, 'e', eidx, e.textValue, e.basicKind == BasicKind::Bytes);
                for (const int ai : e.args) (void)ValueEmitter(em_).emitValueT(ai);
                return ValueEmitter(em_).makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
            }
            const std::string last = e.parts.empty() ? std::string() : e.parts.back();
            const bool single = e.parts.size() == 1;
            std::string canon;
            if (single && isConversionCallName(last, canon))
                return emitConversionCallT(e, canon);
            if (single && isExprBuiltinName(last))
                return emitBuiltinCallT(e, last);
            // 尾位置自递归（TCO）：优先于参数代入内联——自内联一层只挡回边、无收益（纯标量帧槽，无堆存储参与）
            if (outPtrs == nullptr && eidx >= 0 && eidx == em_.tailCallRootExpr && tryEmitTcoRestart(e, eidx))
                return ValueEmitter(em_).makeNoneT();
            // 参数代入内联：结果为 none 的语句位调用走代入发射（其余回退普通调用）
            if (outPtrs == nullptr && em_.singleTypeOf(eidx) == "none" && tryEmitInlineCall(e, eidx))
                return ValueEmitter(em_).makeNoneT();
            em_.dynGone<void>("slowpath-ordinary-call");  // 慢路径桩：普通调用发射（内联/TCO 未达，含值上下文调用），命中即崩溃
            return emitUserCallT(e, eidx, outPtrs);
        }

        bool CallEmitter::tryEmitTcoRestart(const Expr& e, int eidx) {
            (void)eidx;
            if (!em_.stmtTailCtx || em_.tcoLabel.empty() || !em_.inlineStack.empty() || em_.curEnc < 0) { em_.dynGone<void>("slowpath-tco-context"); return false; }
            if (e.callSite < 0 || e.callSite >= (int)em_.pf->calls.size()) { em_.dynGone<void>("slowpath-tco-callsite"); return false; }
            const CallSite& cs9 = em_.pf->calls[(size_t)e.callSite];
            if (cs9.viaFuncStored || cs9.targetFile != em_.fileId || cs9.targetFunc != em_.curEnc) { em_.dynGone<void>("slowpath-tco-target"); return false; }
            for (const int ai9 : e.args)
                if (ai9 >= 0 && ai9 < (int)em_.pf->exprs.size() && em_.pf->exprs[(size_t)ai9].movedFrom) { em_.dynGone<void>("slowpath-tco-movedarg"); return false; }  // moved 置 none 须经普通调用收尾（finishUserCall）
            const FunctionDecl& fn9 = functionAt(*em_.sys, cs9.targetFile, cs9.targetFunc);
            const long long sigKey9 = ((long long)cs9.targetFile << 32) | (unsigned int)cs9.targetFunc;
            if (!em_.sigNativeAbiFor(em_.symOf(cs9.targetFile, cs9.targetFunc), fn9)) { em_.dynGone<void>("slowpath-tco-abi"); return false; }
            const int np9 = (int)fn9.params.size();
            std::vector<TVal> paramArgT9((size_t)np9);
            std::vector<int> argExprOfParam9((size_t)np9, -1);
            std::vector<char> hasArgT9((size_t)np9, 0);
            std::vector<std::string> paramPtr9((size_t)np9);
            std::vector<char> argUsed9(e.args.size(), 0);
            bindUserCallArgs(e, fn9, &cs9, sigKey9, true, paramArgT9, argExprOfParam9, hasArgT9, paramPtr9, argUsed9);
            emitTcoRestart(fn9, sigKey9, paramArgT9);
            return true;
        }

        void CallEmitter::emitTcoRestart(const FunctionDecl& fn, long long sigKey, const std::vector<TVal>& paramArgT) {
            // 实参先全求值（bind 已发射、转换在回边前同块完成）再逐槽回填：回填序不影响求值结果
            const int np = (int)fn.params.size();
            std::vector<std::pair<std::string, std::string>> vals9;
            for (int i = 0; i < np; ++i) {
                const CellInfo ii9 = CallEmitter(em_).sigInfoOf(sigKey, false, i);
                TVal cv9 = ValueEmitter(em_).convertNativeToInfo(paramArgT[(size_t)i], ii9);
                vals9.emplace_back(KindsEmitter(em_).tyForInfo(ii9), cv9.v);
            }
            // 回边事实 = 函数头快照（新帧语义的编译期镜像）：长度/省/标签寄存器/元组事实复位；
            // 本地槽运行时清零、形参槽写入新值，帧槽前向失效（防入口 SSA 跨迭代冒充）
            em_.restoreFacts(em_.tcoEntryFacts);
            em_.flatPiecesState = em_.tcoEntryFp;
            em_.regTagBySym = em_.tcoEntryTag;
            em_.regPayloadBySym = em_.tcoEntryPayload;
            em_.tupleElemFacts = em_.tcoEntryTuple;
            em_.lastCallOutPtrs.clear();
            em_.lastCallOutInfos.clear();
            for (const int zi9 : em_.tcoZeroSlots) {
                const CellInfo& ci9 = em_.curSlotInfo[(size_t)zi9];
                em_.line("store " + KindsEmitter(em_).tyForInfo(ci9) + " " + em_.zeroTextForInfo(ci9) + ", ptr " + em_.slotPtr[(size_t)zi9]);
                em_.ssaForwardBySym.erase(em_.stripCopySuffix(em_.slotPtr[(size_t)zi9].substr(1)));
            }
            for (int i = 0; i < np; ++i) {
                em_.line("store " + vals9[(size_t)i].first + " " + vals9[(size_t)i].second + ", ptr " + em_.slotPtr[(size_t)i]);
                em_.ssaForwardBySym.erase(em_.stripCopySuffix(em_.slotPtr[(size_t)i].substr(1)));
            }
            em_.line("br label %" + em_.tcoLabel);
            em_.block(em_.freshLabel());
        }

        // 转换调用（int/float/str/hex-*/binary-*/base-*）：原生快路径或带类型戳的运行时转换
        TVal CallEmitter::emitConversionCallT(const Expr& e, const std::string& canon) {
            std::vector<TVal> av2;
            for (const int ai : e.args) av2.push_back(ValueEmitter(em_).emitValueT(ai));
            TVal v = av2.empty() ? ValueEmitter(em_).makeNoneT() : av2[0];
            const CellInfo tinfo = em_.infoForType(canon);
            if (tinfo.native() && em_.isPlainNativeType(normalizeTypeName(canon)) && !v.isDyn()) {
                const TKind vc = parseTypeName(v.typeName).kind;
                if (vc == TKind::Int || vc == TKind::Float || vc == TKind::Bool || vc == TKind::None)
                    return ValueEmitter(em_).convertNativeToInfo(v, tinfo);
            }
            const long long ccode = typeCodeOf(canon);
            const auto stampCode = [&](const std::string& r) -> std::string {
                if (ccode == 0) return r;
                const std::string r2 = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                return r2;
            };
            const std::string dv = em_.dynGone<std::string>("packToDyn");
            if (canon.rfind("hex-", 0) == 0) return em_.dynGone<TVal>("makeDynT");
            if (canon.rfind("binary-", 0) == 0) return em_.dynGone<TVal>("makeDynT");
            if (canon.rfind("base-", 0) == 0) {
                const size_t d = canon.find('-', 5);
                long long base = 10;
                if (d != std::string::npos && d > 5) base = std::atoll(canon.substr(5, d - 5).c_str());
                return em_.dynGone<TVal>("makeDynT");
            }
            if (canon.find("float") != std::string::npos) return em_.dynGone<TVal>("makeDynT");
            return em_.dynGone<TVal>("makeDynT");
        }

        // 表达式层内建（str/type/len/number/bytes/bool/chr/ord/hex/bin/frombase/tobase/random/getaddress/address）
        TVal CallEmitter::emitBuiltinCallT(const Expr& e, const std::string& last) {
            if (last == "ord" && !e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)em_.pf->exprs.size()) {
                {   // ord 静态折叠：实参内容已知且为单字节 ASCII → 码点字面量（其余形态走下方路径）
                    StrCompareEmitter strCmp(em_);
                    std::string ot;
                    if (strCmp.knownTextOf(e.args[0], ot) && ot.size() == 1 && (unsigned char)ot[0] < 128)
                        return ValueEmitter(em_).makeLiteralT(BasicKind::Int, std::to_string((unsigned char)ot[0]), 0.0, false, "", "", "int-64");
                }
                const Expr& ae = em_.pf->exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0 && em_.isStringTypeSet(ae.a) && em_.isInt64TypeSet(ae.b)) {
                    TVal bv = ValueEmitter(em_).emitValueT(ae.a);
                    TVal iv = ValueEmitter(em_).emitValueT(ae.b);
                    std::string pa, la2, ka;
                    const std::string iraw = ValueEmitter(em_).int64OfT(iv, ae.b);
                    if (!iraw.empty() && ValueEmitter(em_).strFieldsOf(bv, ae.a, pa, la2, ka)) {
                        const std::string ep = em_.fresh(), byte = em_.fresh(), bz = em_.fresh(), lt = em_.fresh();
                        em_.line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                        em_.line(byte + " = load i8, ptr " + ep);
                        em_.line(bz + " = zext i8 " + byte + " to i64");
                        em_.line(lt + " = icmp ult i64 " + bz + ", 128");
                        const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ljoin = em_.freshLabel();
                        em_.brIf(lt, Lfast, Lslow);
                        em_.block(Lfast);
                        const std::string predF = em_.curBlock;
                        em_.br(Ljoin);
                        em_.block(Lslow);
                        const std::string t0 = em_.fresh(), t1 = em_.fresh(), t2 = em_.fresh();
                        em_.dynGone<void>("dyn-line-emit");
                        em_.dynGone<void>("dyn-line-emit");
                        em_.dynGone<void>("dyn-line-emit");
                        const std::string rs = em_.dynGone<std::string>("callRt");
                        const std::string rlo = em_.dynGone<std::string>("dynField");
                        const std::string predS = em_.curBlock;
                        em_.br(Ljoin);
                        em_.block(Ljoin);
                        const std::string res = em_.fresh();
                        em_.line(res + " = phi i64 [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                        return ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), res);
                    }
                    return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("int-64"));
                }
            }
            std::vector<TVal> av;
            for (const int ai : e.args) av.push_back(ValueEmitter(em_).emitValueT(ai));
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            const auto Adyn = [&](size_t i) -> std::string { return em_.dynGone<std::string>("packToDyn"); };
            const int ai0 = e.args.empty() ? -1 : e.args[0];
            if (last == "str") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Str) return A(0);
                return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
            }
            if (last == "type") return emitBuiltinTypeT(e, av, ai0);
            if (last == "len") return emitBuiltinLenT(e, av, ai0);
            if (last == "number") return em_.dynGone<TVal>("makeDynT");
            if (last == "bytes") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Bytes) return A(0);
                return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("bytes"));
            }
            if (last == "bool") {
                const std::string c = ValueEmitter(em_).truthyT(A(0), ai0);
                if (!c.empty()) return ValueEmitter(em_).makeBoolT(c);
                return em_.dynGone<TVal>("makeDynT");
            }
            if (last == "chr") return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
            if (last == "ord") return emitBuiltinOrdT(e, av, ai0);
            if (last == "hex") return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
            if (last == "bin") return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
            if (last == "frombase") return emitBuiltinFromBaseT(e, av, ai0);
            if (last == "tobase") return emitBuiltinToBaseT(e, av, ai0);
            if (last == "random") return emitBuiltinRandomT(e, av, ai0);
            if (last == "getaddress") return emitBuiltinGetAddressT(e, av, ai0);
            if (last == "address") {
                // 地址值原样返回；绑定穿透在变量绑定层完成（address(getaddress(目标)) 与目标同格）
                if (!av.empty()) return A(0);
                return ValueEmitter(em_).makeNoneT();
            }
            return ValueEmitter(em_).makeNoneT();
        }

        // 用户函数调用：出参指针解析、实参绑定、原生 ABI/别名传参、返回值物化
        TVal CallEmitter::funcPtrConstT(int targetFile, int targetFunc) {
            const FunctionDecl& fn = functionAt(*em_.sys, targetFile, targetFunc);
            CallEmitter(em_).ensureFnDeclare(em_.symOf(targetFile, targetFunc), fn);
            const std::string t0 = em_.fresh(), t1 = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            return em_.dynGone<TVal>("makeDynT");
        }

        TVal CallEmitter::funcArgValueT(const Expr& ae, const FuncParam& pm) {
            if (pm.paramFuncConstFile >= 0) return ValueEmitter(em_).makeNoneT();  // 常量化参数：不进签名、不传操作数（被调体内调用已直达常量目标）
            if (ae.funcRefFile >= 0) return funcPtrConstT(ae.funcRefFile, ae.funcRefFunc);
            if (ae.funcSlotStored) return em_.dynGone<TVal>("makeDynT");  // 来源槽存储形态：地址已在格内
            return funcPtrConstT(ae.funcSlotConstFile, ae.funcSlotConstFunc);
        }

        TVal CallEmitter::emitViaFuncStoredCall(const Expr& e, const CallSite& cs, std::vector<std::string>* outPtrs) {
            // 逐点常量折叠（规范 3.12/3.13）：被调者来源在当前站点解析为唯一已知候选时直发——
            // 函数值形参经内联帧绑定（apply(inc,...) 站点 cb->inc，apply(inc,a↑5) 折叠链）；
            // 或候选集全程序唯一。解析不了的站点落下方存储形态旧路径（已删路径桩）。
            {
                std::pair<int, int> fc9{-1, -1};
                bool have9 = false;
                if (cs.viaFuncParamIdx >= 0) {
                    for (const InlineFrame& fr : em_.inlineStack) {
                        if (fr.enc != cs.viaFuncParamFunc) continue;
                        const auto fit = fr.funcConst.find(cs.viaFuncParamIdx);
                        if (fit != fr.funcConst.end()) { fc9 = fit->second; have9 = true; break; }
                    }
                }
                if (!have9 && cs.viaFuncCands.size() == 1) { fc9 = cs.viaFuncCands[0]; have9 = true; }
                if (have9 && fc9.first >= 0 && fc9.second >= 0) {
                    CallSite cs2 = cs;
                    cs2.viaFuncStored = false;
                    cs2.viaFuncCands.clear();
                    cs2.targetFile = fc9.first;
                    cs2.targetFunc = fc9.second;
                    int eidx9 = -1;
                    if (em_.pf) {
                        for (int xi = 0; xi < (int)em_.pf->exprs.size(); ++xi)
                            if (&em_.pf->exprs[(size_t)xi] == &e) { eidx9 = xi; break; }
                    }
                    return emitDirectUserCall(e, eidx9, outPtrs, cs2);
                }
            }
            em_.dynGone<void>("slowpath-call-indirect-stored");  // 慢路径桩：存储形态间接调用（折叠解析失败），命中即崩溃
            const auto& cand0 = cs.viaFuncCands[0];
            const FunctionDecl& fn = functionAt(*em_.sys, cand0.first, cand0.second);
            const std::string sym = em_.symOf(cand0.first, cand0.second);
            CallEmitter(em_).ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cand0.first << 32) | (unsigned int)cand0.second;
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, &cs, sigKey, false, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            const std::string sig = buildUserCallSig(e, fn, sigKey, false, paramArgT, argExprOfParam, paramPtr);
            // 间接调用：从槽位格读出跳转地址，类型串为候选统一签名（分析器已验形态一致、无缺省、无捕获）
            std::string cellPtr;
            if (cs.viaFuncParamIdx >= 0) {
                cellPtr = em_.ptrOfLocalish(cs.viaFuncParamFunc, cs.viaFuncParamIdx);
            } else {
                const ParsedFile& vpf = em_.sys->file(em_.sys->filePaths()[(size_t)cs.viaFuncVarFile]).parsed;
                const VarStmt& vs = vpf.variables[(size_t)cs.viaFuncVarIdx];
                if (isLocalish(vs.binding)) {
                    cellPtr = em_.ptrOfLocalish(vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, vs.slot);
                } else {
                    const std::string& nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                    const int cf = vs.binding == VarBinding::PrivateGlobal ? cs.viaFuncVarFile : vs.cellFile;
                    cellPtr = LiteralEmitter(em_).cellOf(vs.binding, vs.cellScope, cf, vs.cellBlock, nm,
                                     vs.binding == VarBinding::PrivateGlobal && vs.ownerFunc >= 0 ? vs.ownerFunc
                                                                                                   : vs.enclosingFunc);
                }
            }
            const std::string val = em_.dynGone<std::string>("loadFrom");
            const std::string fp = ValueEmitter(em_).extractField(em_.dynGone<std::string>("extractField-dyn"), val, 4);
            std::string tys;
            for (int i = 0; i < np; ++i) {
                if (i) tys += ", ";
                tys += fn.params[(size_t)i].output ? "ptr" : em_.dynGone<std::string>("sig-types-dyn");
            }
            LiteralSourceEmitter(em_).materializeEligibleGlobals();  // 调用前物化资格全局格（被调方可能读到缓冲）
            em_.line("call void (" + tys + ") " + fp + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, false, paramPtr, outPtrs);
        }

        std::string CallEmitter::emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            TVal t = emitCallT(e, eidx, outPtrs);
            if (t.kind == CellKind::Tuple) return em_.dynGone<std::string>("packToDyn");
            return em_.dynGone<std::string>("packToDyn");
        }

    }  // namespace detail
}  // namespace rp::cli
