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

        std::string CallEmitter::emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            TVal t = emitCallT(e, eidx, outPtrs);
            if (t.kind == CellKind::Tuple) return em_.dynGone<std::string>("packToDyn");
            return em_.dynGone<std::string>("packToDyn");
        }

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
