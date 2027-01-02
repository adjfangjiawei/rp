#include "ExprCheckCtx.h"

#include <algorithm>
#include <iostream>
#include <map>

// ExprCheckCtx 方法定义：调用点守卫界预计算（GuardClampCtx 上下文与 collectGuardClamps；自 ExprCheckDrive.cpp 拆出）。

namespace rp::modules {
    namespace exprcheck {

        // collectGuardClamps 单文件上下文：守卫事实提取 lambda 群（原内联段）。
        struct GuardClampCtx {
            ExprCheckCtx& self;
            ParsedFile& pf;
            int fid;
            long long MAG;
            int fileCount;
            using GuardBound = ExprCheckCtx::GuardBound;

            std::optional<std::tuple<int, int, int>> paramKeyOfIdx(int idx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
            const Expr& x = pf.exprs[(size_t)idx];
            if (x.kind != ExprKind::Name || x.bindKind != VarBinding::Param || x.bindParam < 0)
                return std::nullopt;
            const int ow = x.bindOwnerFunc >= 0 ? x.bindOwnerFunc : x.encFunc;
            if (ow < 0) return std::nullopt;
            return std::make_tuple(fid, ow, x.bindParam);
            }

            std::optional<long long> constIntOfIdx(int idx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
            const Expr& x = pf.exprs[(size_t)idx];
            if (x.kind != ExprKind::Literal || x.basicKind != BasicKind::Int) return std::nullopt;
            try {
                const long long v = std::stoll(x.intText);
                if (v > MAG || v < -MAG) return std::nullopt;
                return v;
            } catch (...) { return std::nullopt; }
            }

            void cmpFacts(int lhs, CmpOp cmp, int rhs, bool pol, std::vector<GuardBound>& out) {
                CmpOp op = cmp;
                if (!pol) {
                    switch (op) {
                        case CmpOp::Lt: op = CmpOp::Ge; break;
                        case CmpOp::Le: op = CmpOp::Gt; break;
                        case CmpOp::Gt: op = CmpOp::Le; break;
                        case CmpOp::Ge: op = CmpOp::Lt; break;
                        default: return;  // Eq/Ne 假侧无区间
                    }
                }
                std::optional<std::tuple<int, int, int>> pk;
                std::optional<long long> cv;
                if ((pk = paramKeyOfIdx(lhs)) && (cv = constIntOfIdx(rhs))) {
                    // 参数 op 常量
                } else if ((pk = paramKeyOfIdx(rhs)) && (cv = constIntOfIdx(lhs))) {
                    switch (op) {  // 常量 op 参数：翻转
                        case CmpOp::Lt: op = CmpOp::Gt; break;
                        case CmpOp::Le: op = CmpOp::Ge; break;
                        case CmpOp::Gt: op = CmpOp::Lt; break;
                        case CmpOp::Ge: op = CmpOp::Le; break;
                        default: break;
                    }
                } else return;
                GuardBound gb;
                std::tie(gb.file, gb.func, gb.idx) = *pk;
                switch (op) {
                    case CmpOp::Lt: gb.hasHi = true; gb.hi = *cv - 1; break;
                    case CmpOp::Le: gb.hasHi = true; gb.hi = *cv; break;
                    case CmpOp::Gt: gb.hasLo = true; gb.lo = *cv + 1; break;
                    case CmpOp::Ge: gb.hasLo = true; gb.lo = *cv; break;
                    case CmpOp::Eq: gb.hasLo = gb.hasHi = true; gb.lo = gb.hi = *cv; break;
                    default: return;  // Ne 无界
                }
                out.push_back(gb);
            }

            std::vector<GuardBound> factsOf(int idx, bool pol) {
            std::vector<GuardBound> out;
            if (idx < 0 || idx >= (int)pf.exprs.size()) return out;
            const Expr& x = pf.exprs[(size_t)idx];
            if (x.kind == ExprKind::Unary && (UnOp)x.op == UnOp::Not)
                return factsOf(x.a, !pol);
            if (x.kind == ExprKind::Binary && (BinOp)x.op == BinOp::And) {
                if (pol) {
                    out = factsOf(x.a, true);
                    const std::vector<GuardBound> b2 = factsOf(x.b, true);
                    out.insert(out.end(), b2.begin(), b2.end());
                }
                return out;
            }
            if (x.kind == ExprKind::Binary && (BinOp)x.op == BinOp::Or) {
                if (!pol) {
                    out = factsOf(x.a, false);
                    const std::vector<GuardBound> b2 = factsOf(x.b, false);
                    out.insert(out.end(), b2.begin(), b2.end());
                }
                return out;
            }
            if (x.kind == ExprKind::Compare) {
                const size_t np = x.ops.size();
                if (pol) {
                    for (size_t k = 0; k < np && k + 1 < x.args.size(); ++k)
                        cmpFacts(x.args[k], (CmpOp)x.ops[k], x.args[k + 1], true, out);
                } else if (np == 1 && x.args.size() >= 2) {
                    cmpFacts(x.args[0], (CmpOp)x.ops[0], x.args[1], false, out);
                }
                return out;
            }
            return out;
            }

            std::optional<std::tuple<int, int, int>> rootParamKey(int idx) {
            int guard = 0, r = idx;
            while (r >= 0 && r < (int)pf.exprs.size() && ++guard <= 64) {
                const Expr& x = pf.exprs[(size_t)r];
                if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { r = x.a; continue; }
                break;
            }
            return paramKeyOfIdx(r);
            }

            void markTree(int root, const std::vector<GuardBound>& facts) {
            if (facts.empty() || root < 0 || root >= (int)pf.exprs.size()) return;
            std::vector<int> stack{root};
            std::set<int> seen;
            while (!stack.empty()) {
                const int cur = stack.back(); stack.pop_back();
                if (cur < 0 || cur >= (int)pf.exprs.size() || !seen.insert(cur).second) continue;
                self.guardByExpr[{fid, cur}] = facts;
                const Expr& x = pf.exprs[(size_t)cur];
                if (x.a >= 0) stack.push_back(x.a);
                if (x.b >= 0) stack.push_back(x.b);
                for (const int ai : x.args) stack.push_back(ai);
            }
            }

            void applyWrites(int root, std::vector<GuardBound>& facts) {
            if (root < 0 || root >= (int)pf.exprs.size() || facts.empty()) return;
            std::vector<int> stack{root};
            std::set<int> seen;
            std::set<std::tuple<int, int, int>> dead;
            while (!stack.empty()) {
                const int cur = stack.back(); stack.pop_back();
                if (cur < 0 || cur >= (int)pf.exprs.size() || !seen.insert(cur).second) continue;
                const Expr& x = pf.exprs[(size_t)cur];
                if (x.kind == ExprKind::Assign || x.kind == ExprKind::ArrowSeg) {
                    if (const auto pk = rootParamKey(x.a)) dead.insert(*pk);
                } else if (x.kind == ExprKind::Call && x.callSite >= 0 &&
                           x.callSite < (int)pf.calls.size()) {
                    const CallSite& cs = pf.calls[(size_t)x.callSite];
                    int tf = -1, tn = -1;
                    if (cs.targetFunc >= 0 && cs.targetFile >= 0) { tf = cs.targetFile; tn = cs.targetFunc; }
                    else if (cs.viaFuncStored && !cs.viaFuncCands.empty())
                    { tf = cs.viaFuncCands[0].first; tn = cs.viaFuncCands[0].second; }
                    if (tn >= 0 && tf >= 0 && tf < (int)fileCount) {
                        const FunctionDecl& tfn = self.pfOf(tf).functions[(size_t)tn];
                        for (size_t j = 0; j < x.args.size(); ++j) {
                            const int pj = j < x.callArgParams.size() ? x.callArgParams[(size_t)j] : -1;
                            if (pj < 0 || pj >= (int)tfn.params.size()) continue;
                            if (!tfn.params[(size_t)pj].output) continue;
                            if (const auto pk = rootParamKey(x.args[j])) dead.insert(*pk);
                        }
                    }
                }
                if (x.a >= 0) stack.push_back(x.a);
                if (x.b >= 0) stack.push_back(x.b);
                for (const int ai : x.args) stack.push_back(ai);
            }
            if (!dead.empty())
                facts.erase(std::remove_if(facts.begin(), facts.end(), [&](const GuardBound& gb) {
                                return dead.count({gb.file, gb.func, gb.idx}) > 0;
                            }), facts.end());
            }

            void walkRange(int begin, int end, int encFunc, std::vector<GuardBound>& facts) {
                int i = begin;
                const int lim = std::min(end, (int)pf.stmts.size());
                while (i >= 0 && i < lim) {
                    const Stmt& s = pf.stmts[(size_t)i];
                    if (s.enclosingFunc != encFunc) { ++i; continue; }  // 嵌套函数体按其属主另走
                    const int spanEnd = stmtSpanEnd(pf.stmts, i);
                    switch (s.kind) {
                        case StmtKind::IfStmt: {
                            if (s.initBegin >= 0) walkRange(s.initBegin, s.initEnd, encFunc, facts);
                            markTree(s.cond, facts);
                            applyWrites(s.cond, facts);
                            if (s.thenBegin >= 0) {
                                std::vector<GuardBound> tf2 = facts;
                                const std::vector<GuardBound> cf = factsOf(s.cond, true);
                                tf2.insert(tf2.end(), cf.begin(), cf.end());
                                walkRange(s.thenBegin, s.thenEnd, encFunc, tf2);
                            }
                            if (s.elseBegin >= 0) {
                                std::vector<GuardBound> ef = facts;
                                const std::vector<GuardBound> cf = factsOf(s.cond, false);
                                ef.insert(ef.end(), cf.begin(), cf.end());
                                walkRange(s.elseBegin, s.elseEnd, encFunc, ef);
                            }
                            break;
                        }
                        case StmtKind::WhileStmt: {
                            if (s.initBegin >= 0) walkRange(s.initBegin, s.initEnd, encFunc, facts);
                            markTree(s.cond, facts);
                            for (const int rei : s.rangeEnds) markTree(rei, facts);
                            applyWrites(s.cond, facts);
                            if (s.thenBegin >= 0) {
                                std::vector<GuardBound> bf = facts;
                                if (s.cond >= 0) {
                                    const std::vector<GuardBound> cf = factsOf(s.cond, true);
                                    bf.insert(bf.end(), cf.begin(), cf.end());
                                }
                                walkRange(s.thenBegin, s.thenEnd, encFunc, bf);
                            }
                            break;
                        }
                        case StmtKind::SwitchStmt: {
                            markTree(s.expr, facts);
                            applyWrites(s.expr, facts);
                            for (const SwitchCase& sc : s.cases) {
                                for (const int cei : sc.exprs) markTree(cei, facts);
                                if (sc.begin >= 0) {
                                    std::vector<GuardBound> bf = facts;
                                    walkRange(sc.begin, sc.end, encFunc, bf);
                                }
                            }
                            break;
                        }
                        default: {
                            markTree(s.expr, facts);
                            if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) &&
                                s.varIndex >= 0 && s.varIndex < (int)pf.variables.size()) {
                                const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                                if (vs.exprIndex >= 0) markTree(vs.exprIndex, facts);
                                applyWrites(vs.exprIndex, facts);
                                if (vs.binding == VarBinding::Param && vs.slot >= 0) {
                                    const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                                    facts.erase(std::remove_if(facts.begin(), facts.end(),
                                                [&](const GuardBound& gb) {
                                                    return gb.file == fid && gb.func == ow && gb.idx == vs.slot;
                                                }), facts.end());
                                }
                            }
                            for (const int dni : s.destructureNames) markTree(dni, facts);
                            applyWrites(s.expr, facts);
                            if (s.kind == StmtKind::DeleteStmt && !s.deleteName.empty()) {
                                const FunctionDecl& efn = pf.functions[(size_t)encFunc];
                                for (int pi = 0; pi < (int)efn.params.size(); ++pi)
                                    if (efn.params[(size_t)pi].name == s.deleteName)
                                        facts.erase(std::remove_if(facts.begin(), facts.end(),
                                                    [&](const GuardBound& gb) {
                                                        return gb.file == fid && gb.func == encFunc && gb.idx == pi;
                                                    }), facts.end());
                            }
                            break;
                        }
                    }
                    i = std::max(i + 1, spanEnd);
                }
            }

        };

        void ExprCheckCtx::collectGuardClamps() {
            // 调用点守卫界预计算（值集截断）：逐函数走查语句树，维护当前支配区间界；
            // if 两支取条件真/假侧事实、while 体取条件真侧事实、init 区间无附加事实；
            // 块内写参（赋值/箭头/输出实参/解构/删除）使该参数界失效（后续语句不再带界）。
            // 只提取合取可达的简单事实：参数与整型常量的比较（链式比较真侧逐对、假侧仅单对）、
            // && 真侧、|| 假侧、! 极性翻转——其余保守无界。界只喂 collectParamFacts 的上界求值。
            guardByExpr.clear();
            const long long MAG = (1LL << 60);
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                GuardClampCtx ctx{*this, pf, fid, MAG, (int)filePaths_.size()};
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.bodyBegin < 0) continue;
                    std::vector<GuardBound> facts;
                    ctx.walkRange(fn.bodyBegin, fn.bodyEnd, fi, facts);
                }
            }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
