// 死写扫描助手（自 ExprCheckEvalDead.cpp 拆出）：deadTaintedKeys/deadNormKey/
// deadRootKeyOf/deadScanExpr 与累进精化 applyDeadWritesRefine。
#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {

        std::set<std::string> ExprCheckCtx::deadTaintedKeys(ParsedFile& pf, int fid, const std::vector<int>& varStmtIdx, const std::map<std::string, std::string>& aliasT) {
            const int NS = (int)pf.stmts.size(), NV = (int)pf.variables.size();
            std::set<std::string> taintedKeys;
            for (int vi = 0; vi < NV; ++vi) {
                if (varStmtIdx[(size_t)vi] >= 0) continue;
                const VarStmt& vs = pf.variables[(size_t)vi];
                const int vline = vs.location.line, vcol = vs.location.col;
                bool inside = false;
                for (int si = 0; si < NS && !inside; ++si) {
                    const Stmt& s = pf.stmts[(size_t)si];
                    if (s.kind != StmtKind::IfStmt && s.kind != StmtKind::WhileStmt && s.kind != StmtKind::SwitchStmt) continue;
                    if (s.enclosingFunc != vs.enclosingFunc) continue;
                    int mnL = 0x7fffffff, mxL = -1, mnC = 0, mxC = 0;
                    const int spanE = stmtSpanEnd(pf.stmts, si);
                    for (int j = si; j < spanE && j < NS; ++j) {
                        const Location& L = pf.stmts[(size_t)j].location;
                        if (L.line < mnL || (L.line == mnL && L.col < mnC)) { mnL = L.line; mnC = L.col; }
                        if (L.line > mxL || (L.line == mxL && L.col > mxC)) { mxL = L.line; mxC = L.col; }
                    }
                    if ((vline > mnL || (vline == mnL && vcol >= mnC)) && (vline < mxL || (vline == mxL && vcol <= mxC))) inside = true;
                }
                if (inside) {
                    const std::string k = deadNormKey(aliasT, keyOfVarLhs(vs, fid));
                    if (!k.empty()) taintedKeys.insert(k);
                }
            }
            return taintedKeys;
        }

        std::string ExprCheckCtx::deadNormKey(const std::map<std::string, std::string>& aliasT, const std::string& k0) {
            std::string k = k0;
            for (int g = 0; g < 16 && !k.empty(); ++g) {
                auto it = aliasT.find(k);
                if (it == aliasT.end()) break;
                k = it->second;
            }
            return k;
        }

        std::string ExprCheckCtx::deadRootKeyOf(ParsedFile& pf2, int fid2, int idx) {
            int guard = 0, r = idx;
            while (r >= 0 && r < (int)pf2.exprs.size() && ++guard <= 64) {
                const Expr& x = pf2.exprs[(size_t)r];
                if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { r = x.a; continue; }
                break;
            }
            if (r < 0 || r >= (int)pf2.exprs.size()) return std::string{};
            const Expr& x = pf2.exprs[(size_t)r];
            if (x.kind != ExprKind::Name && x.kind != ExprKind::DotIndex) return std::string{};
            return keyOfExpr(x, fid2);
        }

        ExprCheckCtx::DeadScan ExprCheckCtx::deadScanExpr(ParsedFile& pf, int fid, int root, const std::map<std::string, std::string>& aliasT) {
            const int NE = (int)pf.exprs.size();
            DeadScan sc;
            std::vector<int> stack;
            std::set<int> seen;
            if (root >= 0) stack.push_back(root);
            while (!stack.empty()) {
                const int ei = stack.back(); stack.pop_back();
                if (ei < 0 || ei >= NE || seen.count(ei)) continue;
                seen.insert(ei);
                const Expr& e = pf.exprs[(size_t)ei];
                if (e.dead) continue;
                if (e.kind == ExprKind::Name) {
                    const std::string k = deadNormKey(aliasT, keyOfExpr(e, fid));
                    if (!k.empty()) sc.reads.insert(k);
                    continue;
                }
                if (e.kind == ExprKind::DotIndex) {
                    const std::string k = deadNormKey(aliasT, keyOfExpr(e, fid));
                    if (!k.empty()) sc.reads.insert(k);
                    stack.push_back(e.b);
                    continue;
                }
                if (e.kind == ExprKind::Call) {
                    const std::string nm = e.parts.size() == 1 ? e.parts[0] : std::string();
                    if (nm == "getaddress" || nm == "address") continue;  // 取址不读值，不下潜实参
                    static const std::set<std::string> pure = {"random", "len", "type", "str", "bytes"};
                    if (!pure.count(nm)) sc.barrier = true;
                    for (int ai : e.args) stack.push_back(ai);
                    continue;
                }
                if (e.kind == ExprKind::Assign) {
                    if (e.a >= 0 && pf.exprs[(size_t)e.a].kind == ExprKind::Name) {
                        const std::string k = deadNormKey(aliasT, keyOfExpr(pf.exprs[(size_t)e.a], fid));
                        if (!k.empty()) sc.writes.insert(k);
                    } else {
                        sc.barrier = true;
                        stack.push_back(e.a);
                    }
                    stack.push_back(e.b);
                    continue;
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    sc.barrier = true;
                    if (e.a >= 0) {
                        const std::string k = deadNormKey(aliasT, deadRootKeyOf(pf, fid, e.a));
                        if (!k.empty()) sc.reads.insert(k);
                    }
                    stack.push_back(e.b);
                    continue;
                }
                stack.push_back(e.a);
                stack.push_back(e.b);
                for (int ai : e.args) stack.push_back(ai);
            }
            return sc;
        }

        bool ExprCheckCtx::applyDeadWritesRefine(ParsedFile& pf, const std::set<int>& cand, const std::vector<int>& varStmtIdx, std::vector<std::vector<int>>& unitExprsOut, std::map<int, int>& exprUnitOut) {
            const int NS = (int)pf.stmts.size(), NE = (int)pf.exprs.size(), NV = (int)pf.variables.size();
            std::vector<std::vector<int>>& unitExprs = unitExprsOut;
            // 单位 -> 子树表达式（与 stampDeadRange 同根收集口径）
            unitExprsOut.assign((size_t)(NS + NV), {});
            std::map<int, int>& exprUnit = exprUnitOut;
            for (int si = 0; si < NS; ++si) {
                const Stmt& s = pf.stmts[(size_t)si];
                std::vector<int> stack;
                auto addR = [&](int ei) { if (ei >= 0) stack.push_back(ei); };
                addR(s.expr); addR(s.cond); addR(s.rangeVarExpr);
                for (int re : s.rangeEnds) addR(re);
                for (int dn : s.destructureNames) addR(dn);
                for (const SwitchCase& cs : s.cases) for (int ei : cs.exprs) addR(ei);
                if (s.varIndex >= 0 && s.varIndex < NV) {
                    const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                    stack.push_back(vs.exprIndex);
                    stack.push_back(vs.addrTargetExpr);
                }
                std::set<int> seen;
                while (!stack.empty()) {
                    const int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= NE || seen.count(ei)) continue;
                    seen.insert(ei);
                    unitExprs[(size_t)si].push_back(ei);
                    exprUnit[ei] = si;
                    const Expr& e = pf.exprs[(size_t)ei];
                    stack.push_back(e.a); stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
            for (int vi = 0; vi < NV; ++vi) {
                if (varStmtIdx[(size_t)vi] >= 0) continue;  // 已有语句归属，随语句标死
                const VarStmt& vs = pf.variables[(size_t)vi];
                const int unit = NS + vi;
                std::vector<int> stack;
                if (vs.exprIndex >= 0) stack.push_back(vs.exprIndex);
                if (vs.addrTargetExpr >= 0) stack.push_back(vs.addrTargetExpr);
                std::set<int> seen;
                while (!stack.empty()) {
                    const int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= NE || seen.count(ei)) continue;
                    seen.insert(ei);
                    unitExprs[(size_t)unit].push_back(ei);
                    if (!exprUnit.count(ei)) exprUnit[ei] = unit;
                    const Expr& e = pf.exprs[(size_t)ei];
                    stack.push_back(e.a); stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
            const auto callsOf = [&](int unit, std::set<std::string>& names, bool& hasRandom) {
                names.clear(); hasRandom = false;
                for (int ei : unitExprs[(size_t)unit]) {
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind != ExprKind::Call) continue;
                    if (e.parts.size() == 1) {
                        names.insert(e.parts[0]);
                        if (e.parts[0] == "random") hasRandom = true;
                    } else names.insert("");
                }
            };
            static const std::set<std::string> pureCalls = {"random", "len", "type", "str", "bytes", "getaddress", "address"};
            std::function<bool(int, int, const std::set<int>&)> rangeAllDead;
            rangeAllDead = [&](int b, int e2, const std::set<int>& S) -> bool {
                int i2 = b;
                while (i2 < e2 && i2 < NS) {
                    if (pf.stmts[(size_t)i2].dead || S.count(i2)) { ++i2; continue; }
                    const Stmt& s2 = pf.stmts[(size_t)i2];
                    if (s2.kind == StmtKind::IfStmt) {
                        bool ok = true;
                        if (s2.initBegin >= 0 && !rangeAllDead(s2.initBegin, s2.initEnd, S)) ok = false;
                        if (ok && !rangeAllDead(s2.thenBegin, s2.thenEnd, S)) ok = false;
                        if (ok && s2.elseBegin >= 0 && !rangeAllDead(s2.elseBegin, s2.elseEnd, S)) ok = false;
                        if (ok) { i2 = stmtSpanEnd(pf.stmts, i2); continue; }
                    }
                    return false;
                }
                return true;
            };
            const auto wholeIfDead = [&](int si, const std::set<int>& S) {
                const Stmt& s = pf.stmts[(size_t)si];
                if (s.kind != StmtKind::IfStmt) return false;
                if (s.initBegin >= 0 && !rangeAllDead(s.initBegin, s.initEnd, S)) return false;
                if (!rangeAllDead(s.thenBegin, s.thenEnd, S)) return false;
                if (s.elseBegin >= 0 && !rangeAllDead(s.elseBegin, s.elseEnd, S)) return false;
                return true;
            };
            const auto hasLiveRandom = [&](const std::set<int>& deadUnits, const std::set<int>& coveredIfs) {
                for (int ei = 0; ei < NE; ++ei) {
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind != ExprKind::Call || e.parts.size() != 1 || e.parts[0] != "random") continue;
                    if (e.dead) continue;
                    auto it = exprUnit.find(ei);
                    if (it == exprUnit.end()) return true;  // 无归属（参数缺省等）保守视为存活
                    if (!deadUnits.count(it->second) && !coveredIfs.count(it->second)) return true;
                }
                return false;
            };
            std::set<int> deadSet = cand;
            for (int iter = 0; iter < 8; ++iter) {
                std::set<int> coveredIfs;
                for (int si = 0; si < NS; ++si)
                    if (wholeIfDead(si, deadSet)) coveredIfs.insert(si);
                const bool liveRandom = hasLiveRandom(deadSet, coveredIfs);
                std::set<int> next;
                for (int w : deadSet) {
                    std::set<std::string> names; bool hasR = false;
                    callsOf(w, names, hasR);
                    bool ok = true;
                    for (const std::string& n : names) if (!pureCalls.count(n)) ok = false;
                    if (hasR && liveRandom) ok = false;
                    if (ok) next.insert(w);
                }
                if (next == deadSet) break;
                deadSet = next;
                if (deadSet.empty()) break;
            }
            if (deadSet.empty()) return false;
            std::set<int> coveredIfs;
            for (int si = 0; si < NS; ++si)
                if (wholeIfDead(si, deadSet)) coveredIfs.insert(si);
            const bool liveRandom = hasLiveRandom(deadSet, coveredIfs);
            const auto markTreeDead = [&](int si) {
                const int e2 = stmtSpanEnd(pf.stmts, si);
                for (int i2 = si; i2 < e2 && i2 < NS; ++i2) {
                    pf.stmts[(size_t)i2].dead = true;
                    for (int ei : unitExprs[(size_t)i2]) pf.exprs[(size_t)ei].dead = true;
                }
            };
            const auto markUnitDead = [&](int unit) {
                if (unit < NS) { markTreeDead(unit); return; }
                const int vi = unit - NS;
                if (vi < 0 || vi >= NV) return;
                pf.variables[(size_t)vi].addrDeadInit = true;
                for (int ei : unitExprs[(size_t)unit]) pf.exprs[(size_t)ei].dead = true;
            };
            for (int w : deadSet) markUnitDead(w);
            for (int si : coveredIfs) {
                std::set<std::string> names; bool hasR = false;
                callsOf(si, names, hasR);
                bool ok = true;
                for (const std::string& n : names) if (!pureCalls.count(n)) ok = false;
                if (hasR && liveRandom) ok = false;
                if (ok) markTreeDead(si);
            }
            return true;
        }

    }  // namespace exprcheck
}  // namespace rp::modules
