// 调用表达式检查（自 ExprCheckExpr.cpp 拆出）：checkExprCall 分派与内置/用户/经函数值
// 三路调用的签名、实参顺序与箭头写回校核。值表达式检查在 ExprCheckExpr.cpp。
#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {

        TypeSet ExprCheckCtx::checkExprCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos) {
        const std::string last = e.parts.empty() ? std::string{} : e.parts.back();
        const bool single = e.parts.size() == 1;
        std::string canon;
        const bool isConv = single && isConversionCallName(last, canon);
        if (e.foldedBasic) {
            for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
            return literalTypeOf(e);
        }
        if (isConv) {
            if (e.args.size() != 1)
                throw Error(e.location, "没有这个函数 '" + last + "'");
            const TypeSet as = checkExpr(pf, e.args[0], env, fid, true);
            const TInfo tt = parseTypeName(canon);
            for (const std::string& m : as) {
                const TKind k = parseTypeName(m).kind;
                // bool/none 输入放行到发射层: 编译期可确定时直接折叠, 非编译期唯一类型按类型转, 不唯一按 tag 转(运行时 conv_int other 支按 int64 取 0/1)
                const bool okm = k == TKind::Int || k == TKind::Float || k == TKind::String || k == TKind::Bool || k == TKind::None;
                if (!okm) throw Error(e.location, "类型不同");
            }
            {
                __int128 mn = 0, mx = 0;
                if (intRangeOf(tt, mn, mx) && !e.args.empty()) {
                    const Expr& ae = pf.exprs[(size_t)e.args[0]];
                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Int) {
                        __int128 v = 0;
                        if (parseLitI128(ae, v) && (v < mn || v > mx))
                            throw Error(e.location, "整数超出 " + canon + " 范围");
                    } else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Float) {
                        double mxD = 1.0;
                        for (int i = 1; i < tt.bits; ++i) mxD *= 2.0;
                        const double v = ae.floatValue;
                        if (v < -mxD - 1.0 || v >= mxD)
                            throw Error(e.location, "整数超出 " + canon + " 范围");
                    }
                }
            }
            return as.empty() ? TypeSet{} : setOf1(canon);
        }
            if (single && isExprBuiltinName(last))
                return checkBuiltinCall(pf, e, idx, env, fid, last);
            if (!single && (isExprBuiltinName(last) || isConversionCallName(last, canon))) {
                for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                return {};
            }
            // 经函数值槽位的存储形态调用（FuncAddrAnalyzer 定案）：目标在运行期由格内地址决定，
            // 实参事实对每个候选目标汇合，输出类型取并集；常量化形态已改写为直达调用走 checkUserCall。
            if (single && e.callSite >= 0 && e.callSite < (int)pf.calls.size() && pf.calls[(size_t)e.callSite].viaFuncStored)
                return checkViaFuncCall(pf, e, idx, env, fid, valuePos);
            return checkUserCall(pf, e, idx, env, fid, valuePos);
        }

        TypeSet ExprCheckCtx::checkBuiltinCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, const std::string& last) {
            (void)idx;
            if (last != "str" && last != "type" && last != "len" && last != "getaddress" && last != "address")
                for (const int ai : e.args) {
                    if (ai >= 0 && ai < (int)pf.exprs.size() &&
                        (pf.exprs[(size_t)ai].kind == ExprKind::Name ||
                         pf.exprs[(size_t)ai].kind == ExprKind::DotIndex))
                        (void)checkExpr(pf, ai, env, fid, true);
                    requireNameStrLen(pf, ai, env, fid, "使用");
                }
            const auto argSet = [&](size_t i) -> TypeSet {
                return i < e.args.size() ? checkExpr(pf, e.args[i], env, fid, true) : TypeSet{};
            };
            const auto needArgs = [&](size_t n) {
                if (e.args.size() != n) {
                    for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                    throw Error(e.location, "没有这个函数 '" + last + "'");
                }
            };
            if (last == "len") {
                needArgs(1);
                const TypeSet as = argSet(0);
                // 取 len 只认编译期长度：栈上变量与静态存储区变量完全同规、不作区分。
                // 长度可编译期算出时合法（编译期折叠为常量，len 本身没有任何运行期
                // 计算，格内也绝无长度元数据）；算不出由 requireNameStrLen 统一判错
                // （第 8 篇长度元数据不得绑定）。
                if (!e.args.empty()) requireNameStrLen(pf, e.args[0], env, fid, "取 len");
                // 非名表达式（运行期次数的 return 调用结果等）长度不可编译期决定：len 读点报错（规范 3.16/B1）
                if (!e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf.exprs.size() &&
                    pf.exprs[(size_t)e.args[0]].kind == ExprKind::Call) {
                    const std::optional<KnownSeq> lks9 = knownSeqOfExpr(pf, e.args[0], env, fid);
                    if (lks9 && lks9->repRuntime)
                        noteLenErr(e.location, "取 len需要编译期已知长度: 栈字符串长度不可编译期决定（运行期次数的假变长值）");
                }
                for (const std::string& m : as)
                    if (parseTypeName(m).kind != TKind::String && parseTypeName(m).kind != TKind::Bytes)
                        throw Error(e.location, "类型不同");
                return as.empty() ? TypeSet{} : setOf1("int-64");
            }
            if (last == "str") {
                needArgs(1);
                const TypeSet as = argSet(0);
                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Bytes && !validUtf8(ae.textValue))
                    throw Error(e.location, "不是 UTF-8");
                {
                    const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.args[0], env, fid);
                    if (ks && ks->hasBytes && !as.empty() &&
                        std::find(as.begin(), as.end(), "bytes") != as.end() &&
                        !validUtf8(std::string(ks->bytes.begin(), ks->bytes.end())))
                        throw Error(e.location, "不是 UTF-8");
                }
                return setOf1("string");
            }
            if (last == "type") {
                needArgs(1);
                (void)argSet(0);
                return setOf1("string");
            }
            if (last == "getaddress") {
                needArgs(1);
                const TypeSet as = checkExpr(pf, e.args[0], env, fid, true);
                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex ||
                    ae.kind == ExprKind::Literal)
                    return setOf1("int-64");  // 单元地址只是普通值（第 8 篇）
                return as;  // 临时操作数（转换结果等）：取操作数的值本身（绑定层逃逸成普通格）
            }
            if (last == "address") {
                needArgs(1);
                (void)checkExpr(pf, e.args[0], env, fid, true);
                // 绑定声明（Variables 已回填 addrBind）：表达式类型即目标类型，
                // 绑定变量与目标同格读写（第 8 篇）
                for (const VarStmt& vs : pf.variables)
                    if (vs.addrBind && vs.exprIndex == idx && vs.addrTargetExpr >= 0 &&
                        vs.addrTargetExpr < (int)pf.exprs.size())
                        return checkExpr(pf, vs.addrTargetExpr, env, fid, true);
                return setOf1("int-64");
            }
            if (last == "number") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as)
                    if (parseTypeName(m).kind != TKind::String)
                        throw Error(e.location, "类型不同");
                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                    const std::string& t = ae.textValue;
                    bool isInt = !t.empty();
                    for (char c : t) if (c < '0' || c > '9') isInt = false;
                    if (isInt) return setOf1("int-64");
                    return setOf1("float-64");
                }
                return as.empty() ? TypeSet{} : TypeSet{"float-64", "int-64", "none"};
            }
            if (last == "bytes") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as) {
                    const TKind k = parseTypeName(m).kind;
                    if (k == TKind::String) continue;
                    if (m == "int-64") continue;
                    throw Error(e.location, "类型不同");
                }
                return as.empty() ? TypeSet{} : setOf1("bytes");
            }
            if (last == "bool") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as) {
                    const TKind k = parseTypeName(m).kind;
                    if (k == TKind::String || k == TKind::Bytes)
                        throw Error(e.location, "无法将字符串转化为bool");
                    if (k == TKind::Tuple || k == TKind::Other)
                        throw Error(e.location, "类型不同");
                }
                return as.empty() ? TypeSet{} : setOf1("bool");
            }
            if (last == "hex" || last == "bin") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as)
                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                return as.empty() ? TypeSet{} : setOf1("string");
            }
            if (last == "chr") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as)
                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                return as.empty() ? TypeSet{} : setOf1("string");
            }
            if (last == "ord") {
                needArgs(1);
                const TypeSet as = argSet(0);
                for (const std::string& m : as) {
                    const TKind k = parseTypeName(m).kind;
                    if (k != TKind::String && k != TKind::Bytes) throw Error(e.location, "类型不同");
                }
                return as.empty() ? TypeSet{} : setOf1("int-64");
            }
            if (last == "frombase") {
                needArgs(2);
                const TypeSet as = argSet(0);
                const TypeSet bs = argSet(1);
                for (const std::string& m : as)
                    if (parseTypeName(m).kind != TKind::String) throw Error(e.location, "类型不同");
                for (const std::string& m : bs)
                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                return (as.empty() || bs.empty()) ? TypeSet{} : setOf1("int-64");
            }
            if (last == "tobase") {
                needArgs(2);
                const TypeSet as = argSet(0);
                const TypeSet bs = argSet(1);
                for (const std::string& m : as)
                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                for (const std::string& m : bs)
                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                return (as.empty() || bs.empty()) ? TypeSet{} : setOf1("string");
            }
            if (last == "random") {
                if (e.args.size() != 1 && e.args.size() != 2) {
                    for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                    throw Error(e.location, "没有这个函数 '" + last + "'");
                }
                for (size_t ai2 = 0; ai2 < e.args.size(); ++ai2) {
                    const TypeSet as = argSet((int)ai2);
                    for (const std::string& m : as)
                        if (!isIntType(m)) throw Error(e.location, "类型不同");
                }
                return e.args.empty() ? TypeSet{} : setOf1("int-64");
            }
            // double 在 isConversionCallName 已覆盖；其余未达内置回落到宽容
            for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
            return {};
            return {};
        }

        TypeSet ExprCheckCtx::checkUserCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos) {
        // 用户函数调用
        const CallSite* cs = e.callSite >= 0 && e.callSite < (int)pf.calls.size()
                             ? &pf.calls[(size_t)e.callSite] : nullptr;
        std::vector<TypeSet> argSets;
        for (const int ai : e.args) argSets.push_back(checkExpr(pf, ai, env, fid, true));
        if (!cs || cs->targetFunc < 0) return {};
        const FunctionDecl& fn = funcOf(cs->targetFile, cs->targetFunc);
        for (size_t ai = 0; ai < argSets.size(); ++ai) {
            const int pi = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
            if (pi >= 0 && setUnionInto(parTypes[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi], argSets[ai]))
                changed = true;
            requirePassStrLen(pf, e.args[ai], env, fid, cs->targetFile, cs->targetFunc, pi);
            if (pi >= 0 && cs->targetFile >= 0 && cs->targetFile < (int)parSeqs.size() &&
                cs->targetFunc >= 0 && cs->targetFunc < (int)parSeqs[(size_t)cs->targetFile].size() &&
                pi < (int)parSeqs[(size_t)cs->targetFile][(size_t)cs->targetFunc].size()) {
                const std::optional<KnownSeq> aks9 = knownSeqOfExpr(pf, e.args[ai], env, fid);
                joinSeqFact(parSeqs[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi], aks9);
                if (aks9 && aks9->repRuntime && aks9->repBase >= 0 && !fn.params[(size_t)pi].output) {
                    // 运行期虚重复实参：标记形参走描述符长度字段快照穿透（被调帧入口还原，规范 3.2）
                    FuncParam& tpm9 = pfOf(cs->targetFile).functions[(size_t)cs->targetFunc].params[(size_t)pi];
                    tpm9.paramRepSnap = true;
                    tpm9.paramRepBase = (tpm9.paramRepBase < 0 || tpm9.paramRepBase == aks9->repBase) ? aks9->repBase : -2;
                }
                joinIntFact(parInts[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi],
                            knownIntOfExpr(pf, e.args[ai], env, fid));
                joinElemFact(parElems[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi],
                             elemSeqsOfExpr(pf, e.args[ai], env, fid));
            }
            // unique 实参：移动后源格为 none
            Expr& ae = pf.exprs[(size_t)e.args[ai]];
            if (ae.kind == ExprKind::Name && ae.parts.size() == 1 &&
                (ae.bindKind == VarBinding::Local || ae.bindKind == VarBinding::LoopLocal ||
                 ae.bindKind == VarBinding::InitLocal || ae.bindKind == VarBinding::Param ||
                 ae.bindKind == VarBinding::BlockGlobal || ae.bindKind == VarBinding::TrueGlobal ||
                 ae.bindKind == VarBinding::PrivateGlobal)) {
                for (const int vi : uniqVarsOf(fid, e.encFunc)) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    const bool localMatch = vs.slot == ae.bindParam &&
                        (vs.binding == VarBinding::Local || vs.binding == VarBinding::LoopLocal ||
                         vs.binding == VarBinding::InitLocal);
                    const bool globalMatch = vs.binding == ae.bindKind &&
                        (vs.name == ae.parts[0] || vs.cellName == ae.bindCellName) &&
                        (ae.bindKind == VarBinding::PrivateGlobal ||
                         (vs.cellBlock == ae.bindBlock && vs.cellScope == ae.bindScope));
                    if (localMatch || globalMatch) {
                        ae.movedFrom = true;
                        env[keyOfExpr(ae, fid)] = setOf1("none");
                        seqErase(env, keyOfExpr(ae, fid));
                        intErase(env, keyOfExpr(ae, fid));
                        elemErase(env, keyOfExpr(ae, fid));
                        break;
                    }
                }
            }
        }
        const std::vector<TypeSet> outs = callOutputSets(pf, e);
        {
            int oi3 = 0;
            for (size_t pi2 = 0; pi2 < fn.params.size(); ++pi2) {
                if (!fn.params[pi2].output) continue;
                for (size_t ai = 0; ai < e.args.size(); ++ai) {
                    const int pj = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
                    if (pj != (int)pi2) continue;
                    const Expr& ae2 = pf.exprs[(size_t)e.args[ai]];
                    if (ae2.kind == ExprKind::Name || ae2.kind == ExprKind::DotIndex)
                        checkTarget(pf, e.args[ai], env, fid,
                                    oi3 < (int)outs.size() ? outs[(size_t)oi3] : TypeSet{}, idx, oi3);
                }
                ++oi3;
            }
        }
        if (outs.empty()) {
            if (valuePos) throw Error(e.location, "没有输出参数的函数不能作为值");
            return setOf1("none");
        }
        if (outs.size() == 1) return outs[0];
        return setOf1("tuple");
        }


        // 经函数值槽位的存储形态调用：运行期目标由格内跳转地址决定，编译期对每个候选汇合事实
        // （与直达调用同一口径），输出类型取候选并集；签名一致性已由 FuncAddrAnalyzer 定案时校验。
        TypeSet ExprCheckCtx::checkViaFuncCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos) {
        (void)idx;
        const CallSite& cs = pf.calls[(size_t)e.callSite];
        std::vector<TypeSet> argSets;
        for (const int ai : e.args) argSets.push_back(checkExpr(pf, ai, env, fid, true));
        for (const auto& cand : cs.viaFuncCands) {
            const FunctionDecl& fn = funcOf(cand.first, cand.second);
            std::vector<int> mp;
            if (!matchSignature(fn, e.argNames, (int)e.args.size(), mp))
                throw Error(e.location, "没有这个函数 '" + (e.parts.empty() ? std::string{} : e.parts[0]) + "'");
            for (size_t ai = 0; ai < argSets.size(); ++ai) {
                const int pi = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
                if (pi < 0 || pi >= (int)fn.params.size()) continue;
                if (setUnionInto(parTypes[(size_t)cand.first][(size_t)cand.second][(size_t)pi], argSets[ai]))
                    changed = true;
                requirePassStrLen(pf, e.args[ai], env, fid, cand.first, cand.second, pi);
                if (cand.first >= 0 && cand.first < (int)parSeqs.size() &&
                    cand.second >= 0 && cand.second < (int)parSeqs[(size_t)cand.first].size() &&
                    pi < (int)parSeqs[(size_t)cand.first][(size_t)cand.second].size()) {
                    const std::optional<KnownSeq> aks9 = knownSeqOfExpr(pf, e.args[ai], env, fid);
                    joinSeqFact(parSeqs[(size_t)cand.first][(size_t)cand.second][(size_t)pi], aks9);
                    if (aks9 && aks9->repRuntime && aks9->repBase >= 0 && !fn.params[(size_t)pi].output) {
                        // 运行期虚重复实参：标记形参走描述符长度字段快照穿透（被调帧入口还原，规范 3.2）
                        FuncParam& tpm9 = pfOf(cand.first).functions[(size_t)cand.second].params[(size_t)pi];
                        tpm9.paramRepSnap = true;
                        tpm9.paramRepBase = (tpm9.paramRepBase < 0 || tpm9.paramRepBase == aks9->repBase) ? aks9->repBase : -2;
                    }
                    joinIntFact(parInts[(size_t)cand.first][(size_t)cand.second][(size_t)pi],
                                knownIntOfExpr(pf, e.args[ai], env, fid));
                    joinElemFact(parElems[(size_t)cand.first][(size_t)cand.second][(size_t)pi],
                                 elemSeqsOfExpr(pf, e.args[ai], env, fid));
                }
            }
        }
        std::vector<TypeSet> outs;
        for (const auto& cand : cs.viaFuncCands) {
            const FunctionDecl& fn = funcOf(cand.first, cand.second);
            size_t oi = 0;
            for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                if (!fn.params[(size_t)pi].output) continue;
                if (oi >= outs.size()) outs.emplace_back();
                setUnionInto(outs[oi], parTypes[(size_t)cand.first][(size_t)cand.second][(size_t)pi]);
                ++oi;
            }
        }
        if (!cs.viaFuncCands.empty()) {
            const FunctionDecl& refFn = funcOf(cs.viaFuncCands[0].first, cs.viaFuncCands[0].second);
            int oi3 = 0;
            for (size_t pi2 = 0; pi2 < refFn.params.size(); ++pi2) {
                if (!refFn.params[pi2].output) continue;
                for (size_t ai = 0; ai < e.args.size(); ++ai) {
                    const int pj = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
                    if (pj != (int)pi2) continue;
                    const Expr& ae2 = pf.exprs[(size_t)e.args[ai]];
                    if (ae2.kind == ExprKind::Name || ae2.kind == ExprKind::DotIndex)
                        checkTarget(pf, e.args[ai], env, fid,
                                    oi3 < (int)outs.size() ? outs[(size_t)oi3] : TypeSet{}, idx, oi3);
                }
                ++oi3;
            }
        }
        if (outs.empty()) {
            if (valuePos) throw Error(e.location, "没有输出参数的函数不能作为值");
            return setOf1("none");
        }
        if (outs.size() == 1) return outs[0];
        return setOf1("tuple");
        }

    }  // namespace exprcheck
}  // namespace rp::modules
