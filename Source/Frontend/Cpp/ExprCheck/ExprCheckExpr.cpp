#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {

        TypeSet ExprCheckCtx::checkExpr(ParsedFile& pf, int idx, TypeEnv& env, int fid, bool valuePos) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
            Expr& e = pf.exprs[(size_t)idx];
            TypeSet result;
            switch (e.kind) {
                case ExprKind::Literal:
                    result = literalTypeOf(e);
                    break;
                case ExprKind::Name: {
                    // 函数值作普通值读：print 语境文案定为「函数不能被print打印」，其余语境保留「不能作值」
                    const std::string funcReadErr = inPrint
                        ? std::string{"函数不能被print打印"}
                        : "函数 '" + (e.parts.empty() ? std::string{} : e.parts[0]) + "' 不能作值";
                    if (e.bindFuncOnly) {
                        if (!e.funcValue)
                            throw Error(e.location, funcReadErr);
                        result = setOf1("func");
                        break;
                    }
                    if (e.funcValue) { result = setOf1("func"); break; }
                    if (e.bindModule) { e.typeSet = {}; return {}; }
                    result = envGet(env, keyOfExpr(e, fid));
                    // 函数值槽位的普通值读不合法（只能作调用头或在合法位置转发；合法位置已置 funcValue）
                    for (const std::string& mt : result)
                        if (mt == "func")
                            throw Error(e.location, funcReadErr);
                    break;
                }
                case ExprKind::DotIndex: {
                    if (e.bindKind != VarBinding::Unresolved) {
                        result = envGet(env, keyOfExpr(e, fid));
                        break;
                    }
                    (void)(e.a >= 0 ? checkExpr(pf, e.a, env, fid, true) : TypeSet{});
                    if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        const Expr& base = pf.exprs[(size_t)e.a];
                        if (base.kind == ExprKind::Name && base.parts.size() == 1 && !base.bindModule &&
                            (base.bindKind == VarBinding::Param || base.bindKind == VarBinding::Local ||
                             base.bindKind == VarBinding::LoopLocal || base.bindKind == VarBinding::InitLocal ||
                             base.bindKind == VarBinding::PrivateGlobal))
                            throw Error(e.location, "'" + base.parts[0] + "' 不是模块");
                    }
                    break;
                }
                case ExprKind::Index:
                    result = checkExprIndex(pf, e, env, fid);
                    break;
                case ExprKind::Unary:
                    result = checkExprUnary(pf, e, env, fid);
                    break;
                case ExprKind::Binary:
                    result = checkExprBinary(pf, e, env, fid);
                    break;
                case ExprKind::Compare:
                    result = checkExprCompare(pf, e, env, fid);
                    break;
                case ExprKind::ArrowSeg:
                    result = checkExprArrowSeg(pf, e, idx, env, fid, valuePos);
                    break;
                case ExprKind::ArrowChain:
                    for (const int ai : e.args) result = checkExpr(pf, ai, env, fid, true);
                    break;
                case ExprKind::Assign:
                    result = checkExprAssign(pf, e, env, fid);
                    break;
                case ExprKind::Tuple:
                    result = checkExprTuple(pf, e, env, fid);
                    break;
                case ExprKind::Call:
                    result = checkExprCall(pf, e, idx, env, fid, valuePos);
                    break;
            }
            e.typeSet = result;
            e.strLen = seqLenOfExpr(pf, idx, env, fid);
            {
                const std::optional<KnownSeq> rks = knownSeqOfExpr(pf, idx, env, fid);
                if (e.repBase < 0 && rks && rks->repBase >= 0) {
                    e.repBase = rks->repBase;
                    e.repFactor = rks->repRuntime ? -1 : rks->repFactor;
                    e.repRuntime = rks->repRuntime;
                    e.repCountParam = rks->repCountParam;
                }
            }
            e.strMaxLen = e.strLen >= 0 ? e.strLen : maxKnownStrLenOfExpr(pf, idx, fid, 0, &env);
            {
                const std::vector<std::optional<KnownSeq>> es = elemSeqsOfExpr(pf, idx, env, fid);
                e.strElemLens.assign(es.size(), -1);
                for (size_t i2 = 0; i2 < es.size(); ++i2)
                    if (es[i2]) e.strElemLens[i2] = es[i2]->hi - es[i2]->lo + 1;
            }
            return result;
        }

        TypeSet ExprCheckCtx::checkExprIndex(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        const TypeSet bs = checkExpr(pf, e.a, env, fid, true);
        const TypeSet is = checkExpr(pf, e.b, env, fid, true);
        for (const std::string& m : is)
            if (!isIntType(m)) throw Error(e.location, "类型不同");
        {
            // 编译期越界检查（尽力而为）：字面量直判，其余用 intRangeOfExpr 范围判定——
            // 范围全在界外才报错；范围与界重叠判定不了即放行（运行期未定义行为，不做运行期检查）。
            const std::optional<KnownSeq> ks = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
            if (ks && e.b >= 0 && e.b < (int)pf.exprs.size()) {
                long long lit = 0;
                bool oob = false;
                if (parseLitInt(pf.exprs[(size_t)e.b], lit)) {
                    oob = lit < ks->lo || lit > ks->hi;
                } else {
                    const auto ir = intRangeOfExpr(pf, e.b, env, fid);
                    oob = ir && (ir->second < ks->lo || ir->first > ks->hi);
                }
                if (oob) throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
            }
        }
        if (e.a >= 0 && isNativeBoundName(pf, e.a, fid) && e.b >= 0) {
            const std::optional<long long> ci = knownIntOfExpr(pf, e.b, env, fid);
            if (ci && *ci < 0) {
                const Expr& be = pf.exprs[(size_t)e.a];
                noteLenErr(pf.exprs[(size_t)e.b].location,
                           "栈字符串不能使用负索引: '" + (be.parts.empty() ? std::string{} : be.parts.back()) + "'（第 8 篇）");
            }
        }
        const Expr& base = e.a >= 0 && e.a < (int)pf.exprs.size() ? pf.exprs[(size_t)e.a] : e;
        for (const std::string& m : bs) {
            const TKind k = parseTypeName(m).kind;
            if (k == TKind::Bytes) result.push_back("int-64");
            else if (k == TKind::String) result.push_back("string");
            else if (k == TKind::Tuple) {
                if (base.kind == ExprKind::Tuple) {
                    const Expr& ix = e.b >= 0 && e.b < (int)pf.exprs.size() ? pf.exprs[(size_t)e.b] : e;
                    long long lit = -1;
                    bool isLit = false;
                    if (ix.kind == ExprKind::Literal && ix.basicKind == BasicKind::Int) {
                        isLit = true;
                        lit = 0;
                        for (const char c : ix.intText) {
                            if (c < '0' || c > '9') { isLit = ix.intText[0] == '-' && c == ix.intText[1]; break; }
                            lit = lit * 10 + (c - '0');
                            if (lit > 1000000) break;
                        }
                        if (!ix.intText.empty() && ix.intText[0] == '-') lit = -lit;
                    }
                    if (isLit && !ix.intText.empty() && ix.intText.find_first_not_of("-0123456789") == std::string::npos &&
                        lit >= 0 && lit < (long long)base.args.size()) {
                        const TypeSet& es = pf.exprs[(size_t)base.args[(size_t)lit]].typeSet;
                        result.insert(result.end(), es.begin(), es.end());
                    } else {
                        for (const int ai : base.args) {
                            const TypeSet& es = pf.exprs[(size_t)ai].typeSet;
                            result.insert(result.end(), es.begin(), es.end());
                        }
                    }
                }
            } else {
                throw Error(e.location, "类型不同");
            }
        }
        setNormalize(result);
            return result;
        }

        TypeSet ExprCheckCtx::checkExprUnary(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        const TypeSet os = checkExpr(pf, e.a, env, fid, true);
        const Expr* oe = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
        for (const std::string& m : os) {
            const TKind k = parseTypeName(m).kind;
            if (e.op == (uint8_t)UnOp::Neg) {
                if (k == TKind::Int || k == TKind::Float) result.push_back(m);
                else if (k == TKind::None) result.push_back("int-64");
                else if (k == TKind::Bool) failPair(PairFail::BoolArith, oe, nullptr, m, m, os.size(), os.size(), e.location);
                else failPair(PairFail::Generic, oe, nullptr, m, m, os.size(), os.size(), e.location);
            } else {
                if (k == TKind::Bool) result.push_back("bool");
                else throw Error(e.location, "! 的操作数必须是布尔值");
            }
        }
        setNormalize(result);
            return result;
        }

        TypeSet ExprCheckCtx::checkExprBinary(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        const TypeSet la = checkExpr(pf, e.a, env, fid, true);
        const Expr* le = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
        const Expr* re = e.b >= 0 && e.b < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.b] : nullptr;
        BinOpX op;
        switch ((BinOp)e.op) {
            case BinOp::Add: op = BinOpX::Add; break;
            case BinOp::Sub: op = BinOpX::Sub; break;
            case BinOp::Mul: op = BinOpX::Mul; break;
            case BinOp::DivReal: op = BinOpX::DivR; break;
            case BinOp::DivInt: op = BinOpX::DivI; break;
            case BinOp::Mod: op = BinOpX::Mod; break;
            case BinOp::Pow: op = BinOpX::Pow; break;
            case BinOp::ShiftL: op = BinOpX::ShL; break;
            case BinOp::ShiftR: op = BinOpX::ShR; break;
            case BinOp::Append: op = BinOpX::Append; break;
            case BinOp::RemoveFirst: op = BinOpX::Remove; break;
            case BinOp::And: op = BinOpX::And; break;
            default: op = BinOpX::Or; break;
        }
        if (e.b < 0) { result = la; checkLitOverflow(e, op, le, nullptr, result); return result; }   // 无右操作数：移位/移除末尾，结果类型即左类型
        const TypeSet rb = checkExpr(pf, e.b, env, fid, true);
        if (op == BinOpX::Append && le && isStackNameVar(*le) &&
            nameUsedAfterLoc(pf, *le, e.location) &&
            !heapKeysByFile[(size_t)fid].count(keyOfExpr(*le, fid))) {
            for (const std::string& m : la) {
                const TKind tk = parseTypeName(m).kind;
                if (tk == TKind::String || tk == TKind::Bytes || tk == TKind::Tuple)
                    throw Error(e.location, "栈上变量不能进行变长操作: '" + le->parts[0] + "'（第 8 篇）");
            }
        }
        if ((op == BinOpX::DivR || op == BinOpX::DivI || op == BinOpX::Mod) && re && isLiteralZero(*re))
            throw Error(re->location, "除数为 0");
        if ((op == BinOpX::ShL || op == BinOpX::ShR) && re && re->kind == ExprKind::Literal &&
            re->basicKind == BasicKind::Int && !re->intText.empty() && re->intText[0] == '-')
            throw Error(re->location, "位数必须是非负整数");
        result = checkPairs(op, la, rb, le, re, e.location);
        checkLitOverflow(e, op, le, re, result);
        if (op == BinOpX::Add || op == BinOpX::Append) {
            requireNameStrLen(pf, e.a, env, fid, "拼接");
            if (e.b >= 0) requireNameStrLen(pf, e.b, env, fid, "拼接");
        }
            return result;
        }

        TypeSet ExprCheckCtx::checkExprCompare(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        std::vector<TypeSet> sets;
        for (const int ai : e.args) sets.push_back(checkExpr(pf, ai, env, fid, true));
        bool allKnown = !sets.empty();
        for (size_t i = 0; i + 1 < sets.size() && i < e.ops.size(); ++i) {
            if (sets[i].empty() || sets[i + 1].empty()) { allKnown = false; continue; }
            BinOpX op;
            switch ((CmpOp)e.ops[i]) {
                case CmpOp::Eq: op = BinOpX::Eq; break;
                case CmpOp::Ne: op = BinOpX::Ne; break;
                case CmpOp::Lt: op = BinOpX::Lt; break;
                case CmpOp::Le: op = BinOpX::Le; break;
                case CmpOp::Gt: op = BinOpX::Gt; break;
                default: op = BinOpX::Ge; break;
            }
            const Expr* le = &pf.exprs[(size_t)e.args[i]];
            const Expr* re = &pf.exprs[(size_t)e.args[i + 1]];
            (void)checkPairs(op, sets[i], sets[i + 1], le, re, e.location);
            requireNameStrLen(pf, e.args[i], env, fid, "比较");
            requireNameStrLen(pf, e.args[i + 1], env, fid, "比较");
        }
        if (allKnown) result = setOf1("bool");
            return result;
        }

        TypeSet ExprCheckCtx::checkExprArrowSeg(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos) {
            TypeSet result;
        // 单段（链内由 ArrowChain 分段调用时走同一逻辑）
        const TypeSet cur = checkExpr(pf, e.a, env, fid, true);
        const bool hasRight = e.b >= 0;
        const TypeSet right = hasRight ? checkExpr(pf, e.b, env, fid, true) : TypeSet{};
        const Expr* leftE = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
        const Expr* rightE = e.b >= 0 && e.b < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.b] : nullptr;
        TypeSet now = cur;
        // 箭头串按 UTF-8 三字节逐字分组（↑=E2 86 91，↓=E2 86 93）
        std::vector<std::pair<char, int>> groups;
        for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
            const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
            const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
            const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
            if (!groups.empty() && groups.back().first == ch) groups.back().second++;
            else groups.emplace_back(ch, 1);
        }
        // 第 8 篇通则：栈上变量不能进行变长操作。↑ 段恒写回左操作数（与语句/表达式位置
        // 无关）：单名栈上变量被 ↑ 段写回、且变量类型含字符串/bytes 时编译期报错。
        // 字面量/临时值左操作数、定长数值变量、重赋值覆盖均不受影响。
        bool isRepeatForm = hasRight && groups.size() == 1 && groups[0].first == 'u' && groups[0].second == 1;  // 裸 ↑（无次数）不豁免
        if (isRepeatForm && hasRight) {
            for (const std::string& m : right) if (parseTypeName(m).kind != TKind::Int) isRepeatForm = false;
        }
        if (leftE && isStackNameVar(*leftE) &&
            nameUsedAfterLoc(pf, *leftE, e.location) &&
            !heapKeysByFile[(size_t)fid].count(keyOfExpr(*leftE, fid))) {
            bool grow = false;
            for (const auto& g : groups) if (g.first == 'u') grow = true;
            bool varLen = false;
            for (const std::string& m : cur) {
                const TKind tk = parseTypeName(m).kind;
                if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
            }
            if (grow && varLen && !isRepeatForm)
                throw Error(e.location, "栈上变量不能进行变长操作: '" + leftE->parts[0] + "'（第 8 篇）");
        }
        for (const auto& [ch, k] : groups) {
            if (now.empty()) break;
            if (!hasRight) {
                if (k == 1) {
                    TypeSet out;
                    for (const std::string& m : now) {
                        const TKind tk = parseTypeName(m).kind;
                        if (ch == 'u') {
                            if (tk == TKind::Int || tk == TKind::Float || tk == TKind::String || tk == TKind::Bytes) out.push_back(m);
                            else if (tk == TKind::None) out.push_back("int-64");
                            else if (tk == TKind::Bool) failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                            else failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                        } else {
                            if (tk == TKind::Int || tk == TKind::Float) out.push_back(m);
                            else if (tk == TKind::None) out.push_back("int-64");
                            else if (tk == TKind::Bool) failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                            else if (tk == TKind::String) failPair(PairFail::StringDown, leftE, nullptr, m, m, now.size(), 1, e.location);
                            else failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                        }
                    }
                    setNormalize(out);
                    now = std::move(out);
                } else {
                    for (const std::string& m : now) {
                        const TKind tk = parseTypeName(m).kind;
                        if (tk == TKind::String && ch == 'u')
                            throw Error(e.location, "字符串不支持连续的 ↑");
                        if (tk == TKind::String)
                            failPair(PairFail::StringDown, leftE, nullptr, m, m, now.size(), 1, e.location);
                        if (tk == TKind::Bool)
                            failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                        if (tk == TKind::Bytes)
                            failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                    }
                    // 数值多个箭头无右操作数：不变
                }
                continue;
            }
            if (ch == 'u' && k >= 2)
                for (const std::string& m : now)
                    if (parseTypeName(m).kind == TKind::String)
                        throw Error(e.location, "字符串不支持连续的 ↑");
            if (ch == 'd')
                for (const std::string& m : now)
                    if (parseTypeName(m).kind == TKind::String)
                        throw Error(e.location, "字符串没有 ↓ 运算");
            BinOpX op;
            if (ch == 'u') op = k == 1 ? BinOpX::Add : k == 2 ? BinOpX::Mul : k == 3 ? BinOpX::Pow : BinOpX::Tetr;
            else op = k == 1 ? BinOpX::Sub : k == 2 ? BinOpX::DivF : k == 3 ? BinOpX::LogT : BinOpX::InvTetr;
            if (op == BinOpX::DivF && rightE && isLiteralZero(*rightE))
                throw Error(rightE->location, "除数为 0");
            if (op == BinOpX::Add) {
                // ↑ 整体是重复：字符串/字节 ↑ 整数 = 重复（裁定 9）；其余同 +
                TypeSet out;
                for (const std::string& ta : now)
                    for (const std::string& tb : right) {
                        const TKind ka = parseTypeName(ta).kind;
                        if ((ka == TKind::String || ka == TKind::Bytes) && parseTypeName(tb).kind == TKind::Int) {
                            out.push_back(ta);
                            continue;
                        }
                        const PairRes pr = validatePair(op, ta, tb);
                        if (!pr.ok) failPair(pr.fail, leftE, rightE, ta, tb, now.size(), right.size(), e.location);
                        out.push_back(pr.result);
                    }
                setNormalize(out);
                now = std::move(out);
            } else {
                now = checkPairs(op, now, right, leftE, rightE, e.location);
            }
        }
        {
            const std::optional<KnownSeq> rkArrow = knownSeqArrow(pf, idx, env, fid);
            if (e.repBase < 0 && rkArrow && rkArrow->repBase >= 0) {  // 仅首次检查回填（二次检查时 env 已含写回序列，复算会二次复合）
                e.repBase = rkArrow->repBase;
                e.repFactor = rkArrow->repRuntime ? -1 : rkArrow->repFactor;
                e.repRuntime = rkArrow->repRuntime;
                e.repCountParam = rkArrow->repCountParam;
            }
        }
        result = now;
        if (e.a >= 0) requireNameStrLen(pf, e.a, env, fid, "重复/拼接");
        if (e.b >= 0) requireNameStrLen(pf, e.b, env, fid, "重复/拼接");
        // 左操作数是左值时写回环境（箭头改变量）；值位置的单 ↑ 重复若左操作数是下标读，
        // 按读重复处理（(a[0])↑2 在 print 里即读 (a[0]) 重复 3 份），不进下标写回校验。
        if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
            const Expr& le = pf.exprs[(size_t)e.a];
            if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index) {
                if (!(valuePos && isRepeatForm && le.kind == ExprKind::Index))
                    checkTarget(pf, e.a, env, fid, result, idx, -1);
            }
        }
            return result;
        }

        TypeSet ExprCheckCtx::checkExprAssign(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        const TypeSet vset = e.b >= 0 ? checkExpr(pf, e.b, env, fid, true) : setOf1("none");
        distributeTarget(pf, e.a, env, fid, vset, e.b);
        if (e.a >= 0 && e.a < (int)pf.exprs.size() && pf.exprs[(size_t)e.a].kind == ExprKind::Name) {
            const std::string key = keyOfExpr(pf.exprs[(size_t)e.a], fid);
            if (!key.empty()) {
                // 与 checkVarStmt 同口径维护 typeOf 出处（须在 distribute 后、且来源键先取）
                std::string srcKey;
                if (e.b >= 0 && e.b < (int)pf.exprs.size()) {
                    const Expr& ve = pf.exprs[(size_t)e.b];
                    if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "type" &&
                        ve.args.size() == 1)
                        srcKey = keyOfExpr(pf.exprs[(size_t)ve.args[0]], fid);
                    else if (ve.kind == ExprKind::Name) {
                        const auto tv = chainTypeOf(env, keyOfExpr(ve, fid));
                        if (tv) srcKey = *tv;
                    }
                }
                typeOfEraseValue(env, key);
                typeOfErase(env, key);
                if (!srcKey.empty() && srcKey != key) typeOfSet(env, key, srcKey);
            }
        }
        result = vset;
            return result;
        }

        TypeSet ExprCheckCtx::checkExprTuple(ParsedFile& pf, Expr& e, TypeEnv& env, int fid) {
            TypeSet result;
        for (const int ai : e.args) {
            (void)checkExpr(pf, ai, env, fid, true);
            requireNameStrLen(pf, ai, env, fid, "存入元组");
        }
        result = setOf1("tuple");
            return result;
        }



        // ---- 变量记录检查（值类型流进左值格；导入与 extern 声明不更新）----

    }  // namespace exprcheck
}  // namespace rp::modules
