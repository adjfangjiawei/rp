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


        // ---- 变量记录检查（值类型流进左值格；导入与 extern 声明不更新）----

    }  // namespace exprcheck
}  // namespace rp::modules
