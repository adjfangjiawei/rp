#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {


        // 表达式的已知序列（字面量/名字拷贝/bytes·str 转换/元组长度）；其余不可决定
        void ExprCheckCtx::checkVarStmt(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid) {
            TypeSet vset;
            switch (vs.valueKind) {
                case VarValueKind::ImplicitNone:
                case VarValueKind::NoneLit:
                    vset = setOf1("none");
                    break;
                case VarValueKind::TrueLit:
                case VarValueKind::FalseLit:
                    vset = setOf1("bool");
                    break;
                case VarValueKind::BasicLit: {
                    Expr tmp;
                    tmp.basicKind = vs.basicKind;
                    tmp.basicType = vs.basicType;
                    vset = literalTypeOf(tmp);
                    break;
                }
                case VarValueKind::Ref:
                    // 右值直指函数名：函数值赋值（槽位形态已由 FuncAddrAnalyzer 定案）
                    vset = vs.funcValueFile >= 0 ? setOf1("func") : envGet(env, keyOfVarValue(vs, fid));
                    break;
                case VarValueKind::Expr:
                    vset = vs.exprIndex >= 0 ? checkExpr(pf, vs.exprIndex, env, fid, true) : TypeSet{};
                    break;
            }
            if (vs.clearValue) vset = setOf1("none");
            // 第 8 篇通则补形态：把自拼接结果写回同一栈上单名变量（s=s+"x"）与 ↑/←←← 写回同罪，
            // 编译期报错。只读参加拼接（print s+"x"）或写回收别的变量（t=s+"x"）不拦——那是实现
            // 问题，前提是运行期不因此给栈上变量本身带来额外开销（08 篇"对栈上变量做拼接"）。
            if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && !vs.clearValue &&
                vs.lhsParts.size() == 1 &&
                (vs.binding == VarBinding::Local || vs.binding == VarBinding::Param ||
                 vs.binding == VarBinding::LoopLocal || vs.binding == VarBinding::InitLocal ||
                 vs.binding == VarBinding::BlockGlobal)) {
                bool varLen = false;
                for (const std::string& m : vset) {
                    const TKind tk = parseTypeName(m).kind;
                    if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                }
                const std::string tkey = keyOfVarLhs(vs, fid);
                if (!varLen && !tkey.empty()) {
                    if (const auto tv = chainTypeOf(env, tkey)) {
                        const TKind tk = parseTypeName(*tv).kind;
                        if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                    }
                }
                if (varLen && !tkey.empty()) {
                    bool hit = false;
                    std::vector<std::pair<int, bool>> work;
                    work.emplace_back(vs.exprIndex, false);
                    while (!work.empty() && !hit) {
                        const auto [idx, underAdd] = work.back();
                        work.pop_back();
                        if (idx < 0 || idx >= (int)pf.exprs.size()) continue;
                        const Expr& cur = pf.exprs[(size_t)idx];
                        if (underAdd && cur.kind == ExprKind::Name && keyOfExpr(cur, fid) == tkey) { hit = true; break; }
                        const bool childAdd = underAdd ||
                            (cur.kind == ExprKind::Binary && (BinOp)cur.op == BinOp::Add);
                        if (cur.a >= 0) work.emplace_back(cur.a, childAdd);
                        if (cur.b >= 0) work.emplace_back(cur.b, childAdd);
                        for (const int ai : cur.args) work.emplace_back(ai, childAdd);
                    }
                    if (hit && !heapKeysByFile[(size_t)fid].count(tkey))
                        throw Error(pf.exprs[(size_t)vs.exprIndex].location,
                                    "栈上变量不能进行变长操作: '" + vs.name + "'（第 8 篇）");
                }
            }
            if (vs.form == VarForm::ImportBind || vs.form == VarForm::ExternDecl) return;
            const std::string key = keyOfVarLhs(vs, fid);
            if (vs.weak && vs.form == VarForm::Assign) {
                // weak 只能引用已声明的堆变量；普通变量/未声明名都会在这里被拒（字面量已在解析层拒）。
                const std::string vk = vs.valueKind == VarValueKind::Ref ? keyOfVarValue(vs, fid) : std::string{};
                if (vk.empty() || !allHeapKeys.count(vk))
                    throw Error(vs.location, "weak 是弱引用，只能引用已有的堆变量");
            }
            // 取值事实（序列/整数/元素序列）统一计算：真全局一致保留、其余直写覆盖
            std::optional<KnownSeq> ks;
            std::optional<long long> iv;
            std::vector<std::optional<KnownSeq>> elems;
            bool hasElems = false;
            if (!vs.clearValue) {
                if (vs.valueKind == VarValueKind::BasicLit &&
                    (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes) &&
                    vs.textValue.size() <= (size_t)(1 << 20)) {
                    KnownSeq sq;
                    sq.lo = 0;
                    sq.hi = (long long)vs.textValue.size() - 1;
                    sq.hasBytes = true;
                    sq.bytes.assign(vs.textValue.begin(), vs.textValue.end());
                    ks = sq;
                } else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int) {
                    try { iv = std::stoll(vs.intText); } catch (...) { iv = std::nullopt; }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    if (!vk.empty()) {
                        ks = chainSeq(env, vk);
                        // 单份拷贝溯源规范化（基底长=内容长、总份数 1）：Ref 变量无自身格，
                        // 打印读点须走 rep 直取别名格路径（通用打印不可达会落已删动态路径桩）；
                        // 多份拷贝在拷贝点已带 repBase，不受影响
                        if (ks && ks->repBase < 0 && ks->hasBytes) {
                            ks->repBase = (long long)ks->bytes.size();
                            ks->repFactor = 1;
                            ks->repRuntime = false;
                        }
                        iv = chainInt(env, vk);
                        if (const auto ev = chainElems(env, vk)) { elems = *ev; hasElems = true; }
                    }
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    ks = knownSeqOfExpr(pf, vs.exprIndex, env, fid);
                    iv = knownIntOfExpr(pf, vs.exprIndex, env, fid);
                    elems = elemSeqsOfExpr(pf, vs.exprIndex, env, fid);
                    hasElems = true;
                }
            }
            vs.knownStrLen = ks ? (ks->hi - ks->lo + 1) : -1;
            if (ks && ks->repBase >= 0) {
                vs.repBase = ks->repBase;
                vs.repFactor = ks->repRuntime ? -1 : ks->repFactor;
                vs.repRuntime = ks->repRuntime;
            }
            if (vs.knownStrLen >= 0) {
                vs.strMaxLen = vs.knownStrLen;
            } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                vs.strMaxLen = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, 0, &env);
            } else if (vs.valueKind == VarValueKind::Ref) {
                const std::string vk2 = keyOfVarValue(vs, fid);
                vs.strMaxLen = vk2.empty() ? -1 : maxKnownStrLenOfKey(pf, vk2, fid, 0);
                if (vs.strMaxLen < 0 && vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                    const int tf2 = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                    if (tf2 >= 0) {
                        const PerfDecision plan2 = paramPlan(fid, tf2, vs.valueSlot);
                        if (plan2.kind != ReprKind::Infeasible) vs.strMaxLen = plan2.maxLen;
                    }
                }
            } else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                vs.strMaxLen = (long long)vs.textValue.size();
            }
            if (!key.empty()) {
                // 地址值持有标记（规范 §5 打印读点，用户裁定）：本次写入为 getaddress(...) 调用则登记，
                // 其余一切写入（含字面量覆写、拷贝）清除；清除须挡 base 已有登记（addrValDead）
                bool addrVal9 = false;
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < (int)pf.exprs.size()) {
                    const Expr& ve9 = pf.exprs[(size_t)vs.exprIndex];
                    if (ve9.kind == ExprKind::Call && ve9.parts.size() == 1 && ve9.parts[0] == "getaddress")
                        addrVal9 = true;
                }
                if (addrVal9) { env.addrValKeys.insert(key); env.addrValDead.erase(key); }
                else { env.addrValKeys.erase(key); if (env.base) env.addrValDead.insert(key); }
            }
            if (!key.empty() && vs.binding == VarBinding::TrueGlobal) {
                setUnionInto(env[key], vset);
                if (ks) {
                    const auto cur = chainSeq(env, key);
                    if (cur && *cur == *ks) { /* 一致：保留 */ }
                    else if (!cur && !env.deadSeqs.count(key)) env.seqs[key] = *ks;
                    else seqErase(env, key);
                } else seqErase(env, key);
                if (iv) {
                    const auto cur = chainInt(env, key);
                    if (cur && *cur == *iv) { /* 一致：保留 */ }
                    else if (!cur && !env.deadInts.count(key)) env.ints[key] = *iv;
                    else intErase(env, key);
                } else intErase(env, key);
                if (hasElems) {
                    const auto cur = chainElems(env, key);
                    if (cur && *cur == elems) { /* 一致：保留 */ }
                    else if (!cur && !env.deadElemSeqs.count(key)) env.elemSeqs[key] = elems;
                    else elemErase(env, key);
                } else elemErase(env, key);
            }
            if (!key.empty() && vs.binding != VarBinding::TrueGlobal) {
                env[key] = vset;
                // typeOf 出处维护：被赋值的变量若是某 type() 存放的来源，旧出处失效；
                // 本次值是 type(谁)（或另一个 type() 存放变量的拷贝）时才记新出处
                typeOfEraseValue(env, key);
                typeOfErase(env, key);
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    const Expr& ve = pf.exprs[(size_t)vs.exprIndex];
                    if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "type" &&
                        ve.args.size() == 1) {
                        const std::string sk = keyOfExpr(pf.exprs[(size_t)ve.args[0]], fid);
                        if (!sk.empty() && sk != key) typeOfSet(env, key, sk);
                    } else if (ve.kind == ExprKind::Name) {
                        const auto tv = chainTypeOf(env, keyOfExpr(ve, fid));
                        if (tv) typeOfSet(env, key, *tv);
                    }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const auto tv = chainTypeOf(env, keyOfVarValue(vs, fid));
                    if (tv) typeOfSet(env, key, *tv);
                }
                if (ks) env.seqs[key] = *ks; else seqErase(env, key);
                if (iv) env.ints[key] = *iv; else intErase(env, key);
                if (hasElems) env.elemSeqs[key] = elems; else elemErase(env, key);
            }
            // 字面量绑定格定宽：编译期已知长度超过格宽即报错（写入会越过池格边界，第 8 篇）
            if (!key.empty() && ks && vs.binding == VarBinding::LiteralGlobal &&
                vset.size() == 1 && (vset[0] == "string" || vset[0] == "bytes")) {
                long long width = -1;
                for (const VarStmt& w : pf.variables)
                    if (w.addrAliased && w.binding == VarBinding::LiteralGlobal &&
                        w.cellName == vs.cellName && w.cellFile == vs.cellFile &&
                        w.addrTargetExpr >= 0 && w.addrTargetExpr < (int)pf.exprs.size()) {
                        const Expr& te2 = pf.exprs[(size_t)w.addrTargetExpr];
                        if (te2.kind == ExprKind::Literal) width = (long long)te2.textValue.size();
                    }
                if (width >= 0 && seqLenOf(*ks) > width)
                    noteLenErr(vs.location,
                               "赋值长度超过字面量格宽度，无法存入变量 '" + vs.name + "'（第 8 篇）");
            }
            // 存入原生字符串格（单 string 型、非堆变量、非专有全局）须编译期已知最大长度
            // （第 8 篇）：唯一长度未知但最大长度可知时按最大宽定格——参数借入值（计划
            // 最大长度）、重复计数有已知上界（random(2) 型）均属此类，不再误拒。
            if (!key.empty() && !ks && !vs.clearValue && !vs.heap && !vs.addrBind &&
                vs.binding != VarBinding::PrivateGlobal &&
                !heapKeysByFile[(size_t)fid].count(key) &&
                vset.size() == 1 && vset[0] == "string" &&
                (vs.valueKind == VarValueKind::Expr || vs.valueKind == VarValueKind::Ref ||
                 vs.valueKind == VarValueKind::BasicLit)) {
                bool lenKnown = false;
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0)
                    lenKnown = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, 0, &env) >= 0;
                else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    lenKnown = !vk.empty() && maxKnownStrLenOfKey(pf, vk, fid, 0) >= 0;
                    if (!lenKnown && vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                        // u=t 形态：右值参数在变量记录上直带绑定（无 Name 表达式可搜）。
                        const int tf = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                        if (tf >= 0) {
                            const PerfDecision plan = paramPlan(fid, tf, vs.valueSlot);
                            if (plan.kind != ReprKind::Infeasible && plan.maxLen >= 0) lenKnown = true;
                        }
                    }
                    if (!lenKnown && !vk.empty()) {
                        for (const Expr& xe : pf.exprs) {
                            if (xe.bindKind != VarBinding::Param || xe.bindParam < 0) continue;
                            if (keyOfExpr(xe, fid) != vk) continue;
                            const int tf = xe.bindOwnerFunc >= 0 ? xe.bindOwnerFunc : xe.encFunc;
                            if (tf < 0) continue;
                            const PerfDecision plan = paramPlan(fid, tf, xe.bindParam);
                            if (plan.kind != ReprKind::Infeasible && plan.maxLen >= 0) lenKnown = true;
                            break;
                        }
                    }
                }
                if (!lenKnown)
                    noteLenErr(vs.location,
                               "字符串长度编译期未知，不能存入变量 '" + vs.name + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
            }
        }

        Guard ExprCheckCtx::extractGuard(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) {
            Guard g;
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return g;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind != ExprKind::Compare || e.args.size() != 2 || e.ops.size() != 1) return g;
            const CmpOp op = (CmpOp)e.ops[0];
            if (op != CmpOp::Eq && op != CmpOp::Ne) return g;
            // 一侧须能静态确定是 type(谁)：直接的 type() 调用，或存了 type(谁) 的变量（守卫隔一层）
            const auto sideKeyOf = [&](int idx) -> std::string {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
                const Expr& c = pf.exprs[(size_t)idx];
                if (c.kind == ExprKind::Call && c.parts.size() == 1 && c.parts[0] == "type" && c.args.size() == 1)
                    return keyOfExpr(pf.exprs[(size_t)c.args[0]], fid);
                if (c.kind == ExprKind::Name) {
                    const std::string k = keyOfExpr(c, fid);
                    const auto tv = k.empty() ? std::nullopt : chainTypeOf(env, k);
                    if (tv) return *tv;
                }
                return {};
            };
            const auto trySide = [&](int callIdx, int litIdx) -> bool {
                const std::string k = sideKeyOf(callIdx);
                if (k.empty()) return false;
                const Expr& l = pf.exprs[(size_t)litIdx];
                if (l.kind != ExprKind::Literal || l.basicKind != BasicKind::String) return false;
                g.present = true;
                g.envKey = k;
                g.typeName = l.textValue;
                g.eq = op == CmpOp::Eq;
                return true;
            };
            const bool guardHit = trySide(e.args[0], e.args[1]) || trySide(e.args[1], e.args[0]);
            (void)guardHit;
            return g;
        }

        void ExprCheckCtx::applyGuard(ParsedFile& pf, TypeEnv& env, int fid, const Guard& g, bool positive) {
            (void)pf; (void)fid;
            if (!g.present || g.envKey.empty()) return;
            const std::string& key = g.envKey;
            const bool keepOnly = g.eq == positive;   // 正向取等号支：只剩该类型；负向（!= 的 then / == 的 else）：排除该类型
            TypeSet& cur = env[key];
            if (keepOnly) {
                if (!cur.empty() && !setContains(cur, g.typeName)) cur = {};
                else cur = setOf1(g.typeName);
            } else {
                cur.erase(std::remove(cur.begin(), cur.end(), g.typeName), cur.end());
            }
        }

        int ExprCheckCtx::decidableBool(ParsedFile& pf, int condIdx) {
            // -1 不定 / 0 假 / 1 真（字面量布尔条件，分支不汇合）
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
            return -1;
        }

        // 环境感知的可决定判定（第 8 篇 \0 条：先分支消解再判长度）：字面量布尔、已知整数单比较、
        // 已知内容单比较（Eq/Ne 且长度不同或字节皆已知）、取反、布尔 And/Or（双侧皆可决定时）；
        // 其余（random/输入/调用结果等运行期值）一律不定，返回 -1
        int ExprCheckCtx::decidableBoolEnv(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) {
            const int lit = decidableBool(pf, condIdx);
            if (lit >= 0) return lit;
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Unary && (UnOp)e.op == UnOp::Not && e.a >= 0) {
                const int v = decidableBoolEnv(pf, e.a, env, fid);
                return v < 0 ? -1 : (v ? 0 : 1);
            }
            if (e.kind == ExprKind::Binary && ((BinOp)e.op == BinOp::And || (BinOp)e.op == BinOp::Or) &&
                e.a >= 0 && e.b >= 0) {
                const int a = decidableBoolEnv(pf, e.a, env, fid);
                const int b = decidableBoolEnv(pf, e.b, env, fid);
                if (a < 0 || b < 0) return -1;
                return ((BinOp)e.op == BinOp::And ? (a && b) : (a || b)) ? 1 : 0;
            }
            if (e.kind != ExprKind::Compare || e.args.size() != 2 || e.ops.size() != 1 ||
                e.args[0] < 0 || e.args[1] < 0)
                return -1;
            const CmpOp op = (CmpOp)e.ops[0];
            const auto evalCmp = [&](auto lhs, auto rhs) -> int {
                bool r = false;
                switch (op) {
                    case CmpOp::Eq: r = lhs == rhs; break;
                    case CmpOp::Ne: r = lhs != rhs; break;
                    case CmpOp::Lt: r = lhs < rhs; break;
                    case CmpOp::Gt: r = lhs > rhs; break;
                    case CmpOp::Le: r = lhs <= rhs; break;
                    case CmpOp::Ge: r = lhs >= rhs; break;
                }
                return r ? 1 : 0;
            };
            const std::optional<long long> ia = knownIntOfExpr(pf, e.args[0], env, fid);
            const std::optional<long long> ib = knownIntOfExpr(pf, e.args[1], env, fid);
            if (ia && ib) return evalCmp(*ia, *ib);
            const std::optional<KnownSeq> sa = knownSeqOfExpr(pf, e.args[0], env, fid);
            const std::optional<KnownSeq> sb = knownSeqOfExpr(pf, e.args[1], env, fid);
            if (!sa || !sb) return -1;
            const long long la = sa->hi - sa->lo + 1;
            const long long lb = sb->hi - sb->lo + 1;
            if (op != CmpOp::Eq && op != CmpOp::Ne) return -1;
            if (la != lb) return (op == CmpOp::Eq) ? 0 : 1;
            if (!sa->hasBytes || !sb->hasBytes ||
                (long long)sa->bytes.size() != la || (long long)sb->bytes.size() != lb)
                return -1;
            const bool eq = sa->bytes == sb->bytes;
            return ((op == CmpOp::Eq) == eq) ? 1 : 0;
        }

        // 可决定分支的覆盖合并（第 8 篇：分支消解后只走一支）：把 src 覆盖层中触及 dst 之上各层的键
        // 以 src 有效值直接写入 dst 本层（序列/整数/元素/类型/出处），与 join 语义（不一致擦除）不同；
        // 未触及的键不动。src 链须经过 dst（checkIfStmt 的 thenEnv/else 层）。
        void ExprCheckCtx::overwriteEnvFrom(TypeEnv& dst, const TypeEnv& src) {
            std::vector<const TypeEnv*> layers;
            bool reached = false;
            for (const TypeEnv* e = &src; e; e = e->base) {
                if (e == &dst) { reached = true; break; }
                layers.push_back(e);
            }
            if (!reached) return;
            std::unordered_set<std::string> keys;
            for (const TypeEnv* l : layers) {
                for (const auto& kv : l->types) keys.insert(kv.first);
                for (const auto& kv : l->seqs) keys.insert(kv.first);
                for (const auto& kv : l->ints) keys.insert(kv.first);
                for (const auto& kv : l->elemSeqs) keys.insert(kv.first);
                for (const auto& kv : l->typeOf) keys.insert(kv.first);
                for (const std::string& k : l->deadSeqs) keys.insert(k);
                for (const std::string& k : l->deadInts) keys.insert(k);
                for (const std::string& k : l->deadElemSeqs) keys.insert(k);
                for (const std::string& k : l->deadTypeOf) keys.insert(k);
            }
            for (const std::string& k : keys) {
                if (const auto eff = chainSeq(src, k)) {
                    dst.seqs[k] = *eff;
                    dst.deadSeqs.erase(k);
                } else {
                    dst.seqs.erase(k);
                    if (dst.base) dst.deadSeqs.insert(k);
                }
                if (const auto eff = chainInt(src, k)) {
                    dst.ints[k] = *eff;
                    dst.deadInts.erase(k);
                } else {
                    dst.ints.erase(k);
                    if (dst.base) dst.deadInts.insert(k);
                }
                if (const auto eff = chainElems(src, k)) {
                    dst.elemSeqs[k] = *eff;
                    dst.deadElemSeqs.erase(k);
                } else {
                    dst.elemSeqs.erase(k);
                    if (dst.base) dst.deadElemSeqs.insert(k);
                }
                const TypeSet effT = envGet(src, k);
                if (!effT.empty()) dst.types[k] = effT;
                if (const auto eff = chainTypeOf(src, k)) typeOfSet(dst, k, *eff);
                else typeOfErase(dst, k);
            }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
