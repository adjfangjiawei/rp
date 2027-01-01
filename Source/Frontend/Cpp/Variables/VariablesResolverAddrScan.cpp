#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace rp::modules {
    namespace variables {


        void VarResolver::addrScanTopEvents(AddrScanCtx& c) {
            ParsedFile& pf = *c.pf;
            const VarStmt& vs = *c.vs;
            const std::string& nm = c.nm;
            const int enc = c.enc;
            const int vi = c.vi;
            std::string& knownLitText = c.knownLitText;
            bool& knownLitValid = c.knownLitValid;
            std::map<std::string, int>& liveConst = c.liveConst;
            bool& started = c.started;
            int& decision = c.decision;
        std::vector<char> stmtCond(pf.stmts.size(), 0);
        std::vector<char> stmtDead(pf.stmts.size(), 0);  // 条件恒定判出的不可达分支
        const auto markRange = [&](int b, int e) {
            for (int i = b; i < e && i >= 0 && i < (int)pf.stmts.size(); ++i) stmtCond[(size_t)i] = 1;
        };
        std::vector<std::pair<std::pair<int, int>, std::pair<int, int>>> deadLocs;
        const auto markDeadRange = [&](int b, int e) {
            for (int i = b; i < e && i >= 0 && i < (int)pf.stmts.size(); ++i) stmtDead[(size_t)i] = 1;
            if (b >= 0 && e > b && b < (int)pf.stmts.size()) {
                const Location& ls = pf.stmts[(size_t)b].location;
                const std::pair<int, int> endP = e < (int)pf.stmts.size()
                    ? std::make_pair(pf.stmts[(size_t)e].location.line, pf.stmts[(size_t)e].location.col)
                    : std::make_pair(1 << 30, 0);
                deadLocs.emplace_back(std::make_pair(ls.line, ls.col), endP);
            }
        };
        const auto inDeadLoc = [&](const Location& l) {
            const std::pair<int, int> p{l.line, l.col};
            for (const auto& iv : deadLocs)
                if (p >= iv.first && p < iv.second) return true;
            return false;
        };
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s = pf.stmts[(size_t)i];
            if (s.enclosingFunc >= 0) continue;
            if (s.kind == StmtKind::IfStmt) {
                if (s.thenBegin >= 0) markRange(s.thenBegin, s.thenEnd);
                if (s.elseBegin >= 0) markRange(s.elseBegin, stmtSpanEnd(pf.stmts, s.elseBegin));
            } else if (s.kind == StmtKind::WhileStmt) {
                if (s.thenBegin >= 0) markRange(s.thenBegin, s.thenEnd);
            } else if (s.kind == StmtKind::SwitchStmt) {
                for (const auto& cs : s.cases) markRange(cs.begin, cs.end);
            }
        }
        std::vector<int> varStmtIdx(pf.variables.size(), -1);
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s = pf.stmts[(size_t)i];
            if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) &&
                s.varIndex >= 0 && s.varIndex < (int)varStmtIdx.size())
                varStmtIdx[(size_t)s.varIndex] = i;
        }
        struct TopEv { int line, col, ord, varIdx, stmtIdx; };
        std::vector<TopEv> evs;
        for (int wi = 0; wi < (int)pf.variables.size(); ++wi) {
            const VarStmt& w = pf.variables[(size_t)wi];
            if (w.enclosingFunc >= 0 || w.blockId != vs.blockId || w.segment != vs.segment) continue;
            evs.push_back({w.location.line, w.location.col, wi, wi, -1});
        }
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s = pf.stmts[(size_t)i];
            if (s.enclosingFunc >= 0 || s.blockId != vs.blockId || s.segment != vs.segment) continue;
            if (s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) continue;
            evs.push_back({s.location.line, s.location.col, 1000000 + i, -1, i});
        }
        std::stable_sort(evs.begin(), evs.end(), [](const TopEv& a, const TopEv& b) {
            if (a.line != b.line) return a.line < b.line;
            if (a.col != b.col) return a.col < b.col;
            return a.ord < b.ord;
        });
        for (const TopEv& ev : evs) {
            if (decision == 2 || decision == 3) break;
            if (ev.varIdx >= 0) {
                const VarStmt& w = pf.variables[(size_t)ev.varIdx];
                const int wst = varStmtIdx[(size_t)ev.varIdx];
                const bool cond = wst >= 0 && stmtCond[(size_t)wst] != 0;
                if (wst >= 0 && stmtDead[(size_t)wst]) continue;
                if (ev.varIdx == vi) { started = true; liveConst.erase(nm); continue; }
                addrNoteVarWriteConst(c, w, cond);
                if (!started) continue;
                bool rhsRead = false;
                int rhsD = 0;
                if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                    { std::set<int> seen; rhsD = addrScanExpr(c, w.exprIndex, cond, seen); }
                    { std::set<int> seen; rhsRead = addrExprReads(c, w.exprIndex, seen); }
                } else if (w.valueKind == VarValueKind::Ref && !w.valueParts.empty() &&
                           w.valueParts[0] == nm) rhsRead = true;
                const auto applyD = [&](int d) {
                    if (decision == 3) return;
                    if (d == 3) decision = 3;
                    else if (decision == 0) decision = d;
                };
                if (rhsD == 3) applyD(3);
                else if (rhsD == 2) applyD(2);
                else if (rhsRead || rhsD == 1) applyD(1);
                if (decision == 3) break;
                if (addrEffName(w) != nm) continue;
                if (w.unique) { applyD(3); break; }
                if (w.lhsParts.size() <= 1) {
                    if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                        w.form == VarForm::ExternAssign)
                        applyD(cond ? 3 : 2);
                    else applyD(1);
                } else applyD(3);
                if (decision == 3) break;
            } else {
                if (!started) continue;
                const Stmt& s = pf.stmts[(size_t)ev.stmtIdx];
                if (stmtDead[(size_t)ev.stmtIdx]) continue;
                const bool cond = stmtCond[(size_t)ev.stmtIdx] != 0;
                switch (s.kind) {
                    case StmtKind::IfStmt: {
                        const int cst = addrConstCondOf(c, s.cond);
                        addrNoteExpr(c, s.cond, cond, false);
                        if (cst == 1 && s.elseBegin >= 0)
                            markDeadRange(s.elseBegin, stmtSpanEnd(pf.stmts, s.elseBegin));
                        else if (cst == 0 && s.thenBegin >= 0)
                            markDeadRange(s.thenBegin, s.thenEnd);
                        break;
                    }
                    case StmtKind::WhileStmt: {
                        const int cst = addrConstCondOf(c, s.cond);
                        addrNoteExpr(c, s.cond, cond, false);
                        if (cst == 0 && s.thenBegin >= 0) markDeadRange(s.thenBegin, s.thenEnd);
                        for (int re : s.rangeEnds) addrNoteExpr(c, re, cond, false);
                        if (decision == 0 && s.rangeVarExpr >= 0 && addrRootNameOf(pf, s.rangeVarExpr) == nm)
                            decision = 1;
                        break;
                    }
                    case StmtKind::SwitchStmt:
                        addrNoteExpr(c, s.expr, cond, false);
                        for (const auto& cs : s.cases)
                            for (int ce : cs.exprs) addrNoteExpr(c, ce, cond, false);
                        break;
                    case StmtKind::DeleteStmt:
                        liveConst.erase(s.deleteName);
                        if (s.deleteName == nm && decision != 2) decision = 3;
                        break;
                    case StmtKind::BindStmt:
                        addrNoteExpr(c, s.expr, cond, false);
                        liveConst.erase(s.bindName);
                        if (decision != 2 && decision != 3 && s.bindName == nm) decision = 3;
                        break;
                    case StmtKind::DestructureStmt:
                        addrNoteExpr(c, s.expr, cond, false);
                        for (int ni : s.destructureNames) {
                            const std::string rn = addrRootNameOf(pf, ni);
                            if (!rn.empty()) liveConst.erase(rn);
                        }
                        if (decision != 2 && decision != 3) {
                            for (int ni : s.destructureNames)
                                if (addrRootNameOf(pf, ni) == nm) { if (decision == 0) decision = cond ? 3 : 2; break; }
                        }
                        break;
                    case StmtKind::ReturnStmt: if (decision != 2) decision = 3; break;
                    default: addrNoteExpr(c, s.expr, cond, false); break;
                }
            }
        }
        }

        // 表达式树检索（mode0 就地改 / mode1 源格重读 / mode2 用户调用）
        bool VarResolver::addrExprTreeHas(ParsedFile& pf, int idx, std::set<int>& seen, int mode,
                                          const std::string& nm, const std::string& litText,
                                          const std::set<std::string>& aliasNames) {
            if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (mode == 0) {
                if (e.kind == ExprKind::Assign && e.a >= 0) {
                    const Expr& t = pf.exprs[(size_t)e.a];
                    const bool plain = t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm;
                    if (!plain && addrRootNameOf(pf, e.a) == nm) return true;
                }
                if (e.kind == ExprKind::ArrowSeg && addrRootNameOf(pf, e.a) == nm) return true;
            } else if (mode == 1) {
                if (e.kind == ExprKind::Literal && (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes) && e.textValue == litText) return true;
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && !e.parts.empty() && aliasNames.count(e.parts[0])) return true;
            } else if (mode == 3) {
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex || e.kind == ExprKind::Index) && addrRootNameOf(pf, idx) == nm) return true;
            } else {
                if (e.kind == ExprKind::Call && e.callSite >= 0) return true;
            }
            if (e.a >= 0 && addrExprTreeHas(pf, e.a, seen, mode, nm, litText, aliasNames)) return true;
            if (e.b >= 0 && addrExprTreeHas(pf, e.b, seen, mode, nm, litText, aliasNames)) return true;
            for (int ai : e.args) if (addrExprTreeHas(pf, ai, seen, mode, nm, litText, aliasNames)) return true;
            return false;
        }

        // 转换临时格实际落栈后验：初值被就地改（decision==3）后，源格从未被重读、且无用户调用/整体覆盖/返回时，
        // 实际不逃逸（直指源格，语义不变）；任一条件不满足保持语义独立格（实际逃逸）
        bool VarResolver::addrConvMutSafeToAlias(ParsedFile& pf, const VarStmt& vs, int vi) {
            if (vs.addrTargetExpr < 0 || vs.addrTargetExpr >= (int)pf.exprs.size()) return false;
            const Expr& te = pf.exprs[(size_t)vs.addrTargetExpr];
            if (te.kind != ExprKind::Call || te.parts.size() != 1 || (te.parts[0] != "bytes" && te.parts[0] != "str") || te.args.size() != 1) return false;
            const int a0 = te.args[0];
            if (a0 < 0 || a0 >= (int)pf.exprs.size()) return false;
            const Expr& ae = pf.exprs[(size_t)a0];
            if (ae.kind != ExprKind::Literal || ae.basicKind != BasicKind::String) return false;
            const std::string srcText = ae.textValue;
            const bool isStr = te.parts[0] == "str";
            const std::string nm = addrEffName(vs);
            std::set<std::string> aliasNames;
            if (isStr) {
                for (const VarStmt& w : pf.variables) {
                    if (addrEffName(w) == nm) continue;
                    bool sameLit = false;
                    if (w.valueKind == VarValueKind::BasicLit && w.basicKind == BasicKind::String && w.textValue == srcText) sameLit = true;
                    else if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0 && w.exprIndex < (int)pf.exprs.size()) {
                        const Expr& we = pf.exprs[(size_t)w.exprIndex];
                        if (we.kind == ExprKind::Literal && we.basicKind == BasicKind::String && we.textValue == srcText) sameLit = true;
                    }
                    if (sameLit) aliasNames.insert(addrEffName(w));
                }
            }
            const int enc = vs.enclosingFunc;
            int lo = 0, hi = (int)pf.stmts.size();
            if (enc >= 0) {
                if (enc >= (int)pf.functions.size()) return false;
                const FunctionDecl& fn = pf.functions[(size_t)enc];
                if (fn.bodyBegin < 0 || fn.bodyEnd <= fn.bodyBegin) return false;
                lo = fn.bodyBegin; hi = fn.bodyEnd;
            }
            std::vector<std::pair<int, int>> loopRanges;
            for (int i = lo; i < hi; ++i) {
                const Stmt& s = pf.stmts[(size_t)i];
                if (s.kind == StmtKind::WhileStmt && s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                    loopRanges.emplace_back(s.thenBegin, s.thenEnd);
                if (s.kind == StmtKind::ReturnStmt || s.kind == StmtKind::DeleteStmt || s.kind == StmtKind::BindStmt) return false;
                if (s.kind == StmtKind::DestructureStmt) {
                    for (int ni : s.destructureNames) if (addrRootNameOf(pf, ni) == nm) return false;
                }
                if (s.cond >= 0) { std::set<int> seen; if (addrExprTreeHas(pf, s.cond, seen, 2, nm, srcText, aliasNames)) return false; }
                if (s.expr >= 0) { std::set<int> seen; if (addrExprTreeHas(pf, s.expr, seen, 2, nm, srcText, aliasNames)) return false; }
                if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size()) {
                    const VarStmt& w = pf.variables[(size_t)s.varIndex];
                    if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                        std::set<int> seen;
                        if (addrExprTreeHas(pf, w.exprIndex, seen, 2, nm, srcText, aliasNames)) return false;
                    }
                    if (s.varIndex != vi && addrEffName(w) == nm && w.lhsParts.size() == 1 &&
                        (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign || w.form == VarForm::ExternAssign)) return false;
                }
            }
            int firstMut = -1;
            for (int i = lo; i < hi && firstMut < 0; ++i) {
                const Stmt& s = pf.stmts[(size_t)i];
                bool mut = false;
                if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size()) {
                    const VarStmt& w = pf.variables[(size_t)s.varIndex];
                    if (w.lhsParts.size() > 1 && !w.lhsParts.empty() && w.lhsParts[0] == nm) mut = true;
                    else if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                        std::set<int> seen;
                        mut = addrExprTreeHas(pf, w.exprIndex, seen, 0, nm, srcText, aliasNames);
                    }
                }
                if (!mut && s.expr >= 0) { std::set<int> seen; mut = addrExprTreeHas(pf, s.expr, seen, 0, nm, srcText, aliasNames); }
                if (!mut && s.cond >= 0) { std::set<int> seen; mut = addrExprTreeHas(pf, s.cond, seen, 0, nm, srcText, aliasNames); }
                if (mut) firstMut = i;
            }
            if (firstMut < 0) return false;
            const auto stmtReadsSource = [&](int i) -> bool {
                const Stmt& s = pf.stmts[(size_t)i];
                if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size()) {
                    const VarStmt& w = pf.variables[(size_t)s.varIndex];
                    if (w.valueKind == VarValueKind::BasicLit &&
                        (w.basicKind == BasicKind::String || w.basicKind == BasicKind::Bytes) && w.textValue == srcText) return true;
                    if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                        std::set<int> seen;
                        if (addrExprTreeHas(pf, w.exprIndex, seen, 1, nm, srcText, aliasNames)) return true;
                    }
                    if (aliasNames.count(addrEffName(w))) return true;
                }
                if (s.cond >= 0) { std::set<int> seen; if (addrExprTreeHas(pf, s.cond, seen, 1, nm, srcText, aliasNames)) return true; }
                if (s.expr >= 0) { std::set<int> seen; if (addrExprTreeHas(pf, s.expr, seen, 1, nm, srcText, aliasNames)) return true; }
                return false;
            };
            for (int i = firstMut + 1; i < hi; ++i) if (stmtReadsSource(i)) return false;
            for (const auto& lr : loopRanges) {
                if (firstMut >= lr.first && firstMut < lr.second) {
                    for (int i = lr.first; i < lr.second && i < hi; ++i) if (stmtReadsSource(i)) return false;
                }
            }
            return true;
        }

    }  // namespace variables
}  // namespace rp::modules
