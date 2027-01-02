#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

// ExprCheckCtx 方法定义：字面量备选集查询（literalAltsOfKey/Expr；自 ExprCheckEvalLen.cpp 拆出）。

namespace rp::modules {
    namespace exprcheck {


        bool ExprCheckCtx::literalAltsOfKey(ParsedFile& pf, const std::string& key, int fid, int depth,
                                            std::vector<std::string>& alts) {
            alts.clear();
            if (key.empty() || depth > 8) return false;
            bool any = false;
            // 并集语义：按首次出现序收集全部可能字面量，tag 下标即该序（全文件同一遍历序确定）。
            const auto merge = [&](const std::vector<std::string>& sub) {
                for (const std::string& a : sub)
                    if (std::find(alts.begin(), alts.end(), a) == alts.end()) alts.push_back(a);
                return true;
            };
            std::vector<char> varDead(pf.variables.size(), 0);
            for (const Stmt& st2 : pf.stmts)
                if (st2.dead && st2.varIndex >= 0 && st2.varIndex < (int)varDead.size()) varDead[(size_t)st2.varIndex] = 1;
            for (const VarStmt& vs : pf.variables) {
                if (vs.addrDeadInit || varDead[(size_t)(&vs - pf.variables.data())]) continue;  // 死写不计入来源集
                if (keyOfVarLhs(vs, fid) != key) continue;
                if (vs.binding == VarBinding::Param || vs.form == VarForm::ExternDecl || vs.clearValue) continue;
                std::vector<std::string> sub;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                    sub = {vs.textValue};
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    if (!literalAltsOfExpr(pf, vs.exprIndex, fid, depth + 1, sub)) return false;
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    if (!literalAltsOfKey(pf, vk, fid, depth + 1, sub)) {
                        // 引用参数：取其参数计划的 tagged 来源集（变量记录直带绑定优先）。
                        bool got = false;
                        if (vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                            const int tfv = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                            if (tfv >= 0) {
                                const PerfDecision plan = paramPlan(fid, tfv, vs.valueSlot);
                                if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            }
                        }
                        for (const Expr& xe : pf.exprs) {
                            if (got) break;
                            if (xe.bindKind != VarBinding::Param || xe.bindParam < 0) continue;
                            if (keyOfExpr(xe, fid) != vk) continue;
                            const int tf = xe.bindOwnerFunc >= 0 ? xe.bindOwnerFunc : xe.encFunc;
                            if (tf < 0) continue;
                            const PerfDecision plan = paramPlan(fid, tf, xe.bindParam);
                            if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            break;
                        }
                        if (!got) return false;
                    }
                } else {
                    continue;
                }
                if (!merge(sub)) return false;
                any = true;
            }
            // 条件/体内赋值表达式（s="abcd" 形态不进 variables 表）：同样纳入来源集，
            // 目标根为本格但目标形态非 plain Name（下标写）即不合格。
            for (const Expr& e : pf.exprs) {
                if (e.dead) continue;  // 死写不计入来源集
                if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name && tgt.kind != ExprKind::DotIndex) continue;
                if (keyOfExpr(tgt, fid) != key) continue;
                if (tgt.bindKind == VarBinding::Param) continue;  // 参数写回不定义本格内容
                std::vector<std::string> sub;
                if (e.b < 0 || !literalAltsOfExpr(pf, e.b, fid, depth + 1, sub)) return false;
                if (!merge(sub)) return false;
                any = true;
            }
            return any;
        }

        bool ExprCheckCtx::literalAltsOfExpr(ParsedFile& pf, int idx, int fid, int depth,
                                             std::vector<std::string>& alts) {
            alts.clear();
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                alts = {e.textValue};
                return true;
            }
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                if (e.bindKind == VarBinding::Param) {
                    const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                    if (tf < 0 || e.bindParam < 0) return false;
                    const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
                    if (plan.kind != ReprKind::Tagged) return false;
                    alts = plan.tagAlts;
                    return true;
                }
                return literalAltsOfKey(pf, keyOfExpr(e, fid), fid, depth + 1, alts);
            }
            return false;
        }

    }  // namespace exprcheck
}  // namespace rp::modules
