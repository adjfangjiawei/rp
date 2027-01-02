#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {


        // 表达式的已知序列（字面量/名字拷贝/bytes·str 转换/元组长度）；其余不可决定
        void ExprCheckCtx::checkVarStmt(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid) {
            const TypeSet vset = varStmtValueSet(pf, vs, env, fid);
            varStmtCheckStackConcat(pf, vs, env, fid, vset);
            if (vs.form == VarForm::ImportBind || vs.form == VarForm::ExternDecl) return;
            const std::string key = keyOfVarLhs(vs, fid);
            if (vs.weak && vs.form == VarForm::Assign) {
                // weak 只能引用已声明的堆变量；普通变量/未声明名都会在这里被拒（字面量已在解析层拒）。
                const std::string vk = vs.valueKind == VarValueKind::Ref ? keyOfVarValue(vs, fid) : std::string{};
                if (vk.empty() || !allHeapKeys.count(vk))
                    throw Error(vs.location, "weak 是弱引用，只能引用已有的堆变量");
            }
            const VarFacts facts = varStmtFacts(pf, vs, env, fid);
            varStmtApplyEnv(pf, vs, env, fid, key, vset, facts);
            varStmtCheckLiteralWidth(pf, vs, key, vset, facts);
            varStmtCheckNativeStrLen(pf, vs, env, fid, key, vset, facts);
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
