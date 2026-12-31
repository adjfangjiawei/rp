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

        void VarResolver::analyzeAddrBind(ParsedFile& pf) {
            for (VarStmt& vs : pf.variables) {
                if (vs.lhsParts.size() > 1 || vs.valueKind != VarValueKind::Expr || vs.exprIndex < 0) continue;
                const int t = addrTargetOf(pf, vs.exprIndex);
                if (t >= 0) { vs.addrBind = true; vs.addrTargetExpr = t; }
            }

            // ---- 初值死活（第 8 篇逃逸口径，逐变量扫描见 analyzeAddrVar）----
            std::vector<std::pair<int, int>> funcBodies;
            for (const FunctionDecl& fn : pf.functions)
                if (fn.bodyBegin >= 0 && fn.bodyEnd > fn.bodyBegin) funcBodies.emplace_back(fn.bodyBegin, fn.bodyEnd);
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                VarStmt& vs = pf.variables[(size_t)vi];
                if (!vs.addrBind || vs.lhsParts.size() != 1) continue;
                AddrScanCtx c;
                c.pf = &pf;
                c.vs = &vs;
                c.vi = vi;
                c.nm = addrEffName(vs);
                c.enc = vs.enclosingFunc;
                c.funcBodies = funcBodies;
                if (c.nm.empty()) continue;
                analyzeAddrVar(c);
            }
            analyzeLitPoolBind(pf);
        }

        std::string VarResolver::addrRootNameOf(ParsedFile& pf, int idx) {
int guard = 0;
while (idx >= 0 && idx < (int)pf.exprs.size() && ++guard <= 64) {
    const Expr& e = pf.exprs[(size_t)idx];
    if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) { idx = e.a; continue; }
    if (e.kind == ExprKind::Name && !e.parts.empty()) return e.parts[0];
    return {};
}
return {};
        }

        std::string VarResolver::addrEffName(const VarStmt& vs) {
            return vs.lhsParts.empty() ? vs.name : vs.lhsParts[0];
        }

        int VarResolver::addrTargetOf(ParsedFile& pf, int exprIdx) {
if (exprIdx < 0 || exprIdx >= (int)pf.exprs.size()) return -1;
const Expr& e = pf.exprs[(size_t)exprIdx];
if (e.kind != ExprKind::Call || e.parts.size() != 1 || e.parts[0] != "address" || e.args.size() != 1) return -1;
const int a0 = e.args[0];
if (a0 < 0 || a0 >= (int)pf.exprs.size()) return -1;
const Expr& a = pf.exprs[(size_t)a0];
if (a.kind == ExprKind::Call && a.parts.size() == 1 && a.parts[0] == "getaddress" && a.args.size() == 1)
    return a.args[0];
if (a.kind == ExprKind::Name && a.parts.size() == 1) {
    int found = -1, defIdx = -1;
    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
        const VarStmt& vs = pf.variables[(size_t)vi];
        if (vs.lhsParts.size() > 1 || addrEffName(vs) != a.parts[0] || vs.enclosingFunc != a.encFunc) continue;
        if (vs.valueKind != VarValueKind::Expr || vs.exprIndex < 0 || vs.exprIndex >= (int)pf.exprs.size()) continue;
        const Expr& ve = pf.exprs[(size_t)vs.exprIndex];
        if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "getaddress" && ve.args.size() == 1) {
            if (defIdx >= 0) return -1;
            defIdx = vi; found = ve.args[0];
        }
    }
    if (defIdx < 0) return -1;
    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
        if (vi == defIdx) continue;
        const VarStmt& vs = pf.variables[(size_t)vi];
        if (vs.lhsParts.size() <= 1 && addrEffName(vs) == a.parts[0] && vs.enclosingFunc == a.encFunc) return -1;
    }
    for (const Expr& x : pf.exprs) {
        if (x.kind == ExprKind::Assign && addrRootNameOf(pf, x.a) == a.parts[0]) return -1;
        if (x.kind == ExprKind::ArrowSeg && addrRootNameOf(pf, x.a) == a.parts[0]) return -1;
    }
    return found;
}
return -1;
        }

        int VarResolver::addrLitBoolOfExpr(ParsedFile& pf, int eidx) {
        if (eidx < 0 || eidx >= (int)pf.exprs.size()) return -1;
        const Expr& e = pf.exprs[(size_t)eidx];
        if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
        return -1;
        }

        int VarResolver::addrLitBoolOfVar(ParsedFile& pf, const VarStmt& w) {
        if (w.valueKind == VarValueKind::TrueLit) return 1;
        if (w.valueKind == VarValueKind::FalseLit) return 0;
        if (w.valueKind == VarValueKind::BasicLit && w.basicKind == BasicKind::Bool)
            return w.boolValue ? 1 : 0;
        if (w.valueKind == VarValueKind::Expr) return addrLitBoolOfExpr(pf, w.exprIndex);
        return -1;
        }

        bool VarResolver::addrExprReads(AddrScanCtx& c, int idx, std::set<int>& seen) {
            ParsedFile& pf = *c.pf;
            const VarStmt& vs = *c.vs;
            const std::string& nm = c.nm;
        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return false;
        const Expr& e = pf.exprs[(size_t)idx];
        if (e.kind == ExprKind::Assign) {
            if (e.b >= 0 && addrExprReads(c, e.b, seen)) return true;
            if (e.a >= 0) {
                const Expr& t = pf.exprs[(size_t)e.a];
                if (t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm) return false;
                if (addrRootNameOf(pf, e.a) == nm) return true;
                return addrExprReads(c, e.a, seen);
            }
            return false;
        }
        if (e.kind == ExprKind::ArrowSeg && addrRootNameOf(pf, e.a) == nm) return true;
        if (e.kind == ExprKind::Call && e.callSite >= 0) return true;
        if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrRootNameOf(pf, idx) == nm) return true;
        if (e.a >= 0 && addrExprReads(c, e.a, seen)) return true;
        if (e.b >= 0 && addrExprReads(c, e.b, seen)) return true;
        for (int ai : e.args) if (addrExprReads(c, ai, seen)) return true;
        return false;
        }

        int VarResolver::addrScanExpr(AddrScanCtx& c, int idx, bool cond, std::set<int>& seen) {
            ParsedFile& pf = *c.pf;
            const VarStmt& vs = *c.vs;
            const std::string& nm = c.nm;
            std::string& knownLitText = c.knownLitText;
            bool& knownLitValid = c.knownLitValid;
        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return 0;
        const Expr& e = pf.exprs[(size_t)idx];
        if (e.kind == ExprKind::Assign) {
            if (e.a >= 0) {
                const Expr& t = pf.exprs[(size_t)e.a];
                const bool plainNm = t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm;
                if (!plainNm && addrRootNameOf(pf, e.a) == nm) {
                    // 已知同字节下标写 = 无效写（死代码），不构成修改
                    if (knownLitValid && t.kind == ExprKind::Index && t.a >= 0 && t.b >= 0) {
                        const Expr& bt = pf.exprs[(size_t)t.b];
                        const Expr& bs2 = pf.exprs[(size_t)t.a];
                        long long iv = -1; int vb = -1;
                        if (bs2.kind == ExprKind::Name && bs2.parts.size() == 1 && bs2.parts[0] == nm &&
                            bt.kind == ExprKind::Literal && bt.basicKind == BasicKind::Int) {
                            try { iv = std::stoll(bt.intText); } catch (...) { iv = -1; }
                        }
                        if (iv >= 0 && e.b >= 0 && (size_t)iv < knownLitText.size()) {
                            const Expr& ve2 = pf.exprs[(size_t)e.b];
                            if ((ve2.kind == ExprKind::Literal &&
                                 (ve2.basicKind == BasicKind::String || ve2.basicKind == BasicKind::Bytes) &&
                                 ve2.textValue.size() == 1))
                                vb = (unsigned char)ve2.textValue[0];
                            else if (ve2.kind == ExprKind::Literal && ve2.basicKind == BasicKind::Int) {
                                try { const long long vv = std::stoll(ve2.intText); if (vv >= 0 && vv <= 255) vb = (int)vv; } catch (...) {}
                            }
                        }
                        if (vb >= 0 && vb == (unsigned char)knownLitText[(size_t)iv]) {
                            if (e.b >= 0) { const int d = addrScanExpr(c, e.b, cond, seen); if (d) return d; }
                            return 0;
                        }
                    }
                    return 3;  // 就地改（下标/成员写）：判逃逸
                }
                if (plainNm) {
                    if (e.b >= 0) { const int d = addrScanExpr(c, e.b, cond, seen); if (d == 3) return 3; if (d == 1) return 1; }
                    return cond ? 3 : 2;  // 条件整体覆盖：长度不确定，判逃逸走回退口径
                }
                if (e.b >= 0) { const int d = addrScanExpr(c, e.b, cond, seen); if (d) return d; }
                return addrScanExpr(c, e.a, cond, seen);
            }
            if (e.b >= 0) return addrScanExpr(c, e.b, cond, seen);
            return 0;
        }
        // ↑ 语义是写回：字面量目标写回在代码生成作死写消除（用后由检查器报错、结果不可观察），可不逃逸；
        // 名称目标写回照常落目标格，仍判逃逸
        if (e.kind == ExprKind::ArrowSeg && addrRootNameOf(pf, e.a) == nm) return knownLitValid ? 1 : 3;
        if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrRootNameOf(pf, idx) == nm) return 1;
        if (e.a >= 0) { const int d = addrScanExpr(c, e.a, cond, seen); if (d) return d; }
        if (e.b >= 0) { const int d = addrScanExpr(c, e.b, cond, seen); if (d) return d; }
        for (int ai : e.args) { const int d = addrScanExpr(c, ai, cond, seen); if (d) return d; }
        if (e.kind == ExprKind::Call && e.callSite >= 0) return 3;
        return 0;
        }

        void VarResolver::addrCollectWrites(ParsedFile& pf, int idx, std::set<int>& seen, std::vector<std::string>& out) {
        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return;
        const Expr& e = pf.exprs[(size_t)idx];
        if (e.kind == ExprKind::Assign && e.a >= 0) {
            const std::string rn = addrRootNameOf(pf, e.a);
            if (!rn.empty()) out.push_back(rn);
        }
        if (e.kind == ExprKind::ArrowSeg) {
            const std::string rn = addrRootNameOf(pf, e.a);
            if (!rn.empty()) out.push_back(rn);
        }
        if (e.a >= 0) addrCollectWrites(pf, e.a, seen, out);
        if (e.b >= 0) addrCollectWrites(pf, e.b, seen, out);
        for (int ai : e.args) addrCollectWrites(pf, ai, seen, out);
        }

        void VarResolver::addrInvalidateExprWrites(AddrScanCtx& c, int eidx) {
            ParsedFile& pf = *c.pf;
            std::map<std::string, int>& liveConst = c.liveConst;
        if (eidx < 0) return;
        std::set<int> seen;
        std::vector<std::string> ws;
        addrCollectWrites(pf, eidx, seen, ws);
        for (const std::string& n : ws) liveConst.erase(n);
        }

        int VarResolver::addrConstCondOf(AddrScanCtx& c, int eidx) {
            ParsedFile& pf = *c.pf;
            std::map<std::string, int>& liveConst = c.liveConst;
        if (eidx < 0 || eidx >= (int)pf.exprs.size()) return -1;
        const Expr& e = pf.exprs[(size_t)eidx];
        const int lit = addrLitBoolOfExpr(pf, eidx);
        if (lit >= 0) return lit;
        if (e.kind == ExprKind::Name && e.parts.size() == 1) {
            const auto it = liveConst.find(e.parts[0]);
            if (it != liveConst.end()) return it->second;
        }
        if (e.kind == ExprKind::Unary && e.op == (uint8_t)UnOp::Not && e.a >= 0) {
            const int d = addrConstCondOf(c, e.a);
            if (d >= 0) return d ^ 1;
        }
        return -1;
        }

        void VarResolver::addrNoteVarWriteConst(AddrScanCtx& c, const VarStmt& w, bool cond) {
            ParsedFile& pf = *c.pf;
            std::map<std::string, int>& liveConst = c.liveConst;
        const int lb = w.lhsParts.size() <= 1 ? addrLitBoolOfVar(pf, w) : -1;
        const std::string wn = addrEffName(w);
        if (!cond && lb >= 0 && !wn.empty()) {
            const auto it = liveConst.find(wn);
            if (it == liveConst.end()) liveConst[wn] = lb;
            else if (it->second != lb) liveConst.erase(it);
        } else if (!wn.empty()) liveConst.erase(wn);
        if (w.lhsParts.size() > 1 && !w.lhsParts.empty()) liveConst.erase(w.lhsParts[0]);
        }

        void VarResolver::addrNoteExpr(AddrScanCtx& c, int eidx, bool cond, bool requireStarted) {
                if ((requireStarted && !c.started) || c.decision == 2 || c.decision == 3 || eidx < 0) return;
                std::set<int> seen;
                const int d = addrScanExpr(c, eidx, cond, seen);
                if (d == 3) c.decision = 3;
                else if (d == 2) c.decision = 2;
                else if (d == 1 && c.decision == 0) c.decision = 1;
                addrInvalidateExprWrites(c, eidx);
        }

        void VarResolver::addrWalkRange(AddrScanCtx& c, int begin, int end, bool cond) {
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
            const std::vector<std::pair<int, int>>& funcBodies = c.funcBodies;
        int i = begin;
        while (i < end && decision != 2 && decision != 3 && i >= 0 && i < (int)pf.stmts.size()) {
            bool jumped = false;
            for (const auto& fb : funcBodies) {
                if (enc >= 0 && pf.functions[(size_t)enc].bodyBegin == fb.first) continue;
                if (i >= fb.first && i < fb.second) { i = fb.second; jumped = true; break; }
            }
            if (jumped) continue;
            const Stmt& s = pf.stmts[(size_t)i];
            if (s.enclosingFunc != enc) { ++i; continue; }
            const bool sameScope = enc >= 0 || (s.blockId == vs.blockId && s.segment == vs.segment);
            switch (s.kind) {
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt: {
                    if (sameScope && s.varIndex == vi) {
                        started = true;
                        liveConst.erase(nm);
                    } else if (sameScope && s.varIndex >= 0 &&
                               s.varIndex < (int)pf.variables.size()) {
                        addrNoteVarWriteConst(c, pf.variables[(size_t)s.varIndex], cond);
                        if (started && s.varIndex >= 0 &&
                               s.varIndex < (int)pf.variables.size()) {
                        const VarStmt& w = pf.variables[(size_t)s.varIndex];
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
                        else if (s.kind == StmtKind::UniqueStmt && addrEffName(w) == nm) applyD(3);
                        else if (addrEffName(w) == nm && w.lhsParts.size() <= 1) {
                            if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                                w.form == VarForm::ExternAssign)
                                applyD(cond ? 3 : 2);
                            else applyD(1);
                        } else if (w.lhsParts.size() > 1 && w.lhsParts[0] == nm) applyD(3);
                    }
                    }
                    ++i;
                    break;
                }
                case StmtKind::IfStmt: {
                    const int cst = sameScope ? addrConstCondOf(c, s.cond) : -1;
                    if (sameScope) addrNoteExpr(c, s.cond, cond, true);
                    if (decision != 2 && decision != 3 && started) {
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin) addrWalkRange(c, s.initBegin, s.initEnd, cond);
                        if (cst != 0 && decision != 2 && decision != 3 && s.thenBegin >= 0 && s.thenEnd > s.thenBegin) addrWalkRange(c, s.thenBegin, s.thenEnd, true);
                        if (cst != 1 && decision != 2 && decision != 3 && s.elseBegin >= 0 && s.elseEnd > s.elseBegin) addrWalkRange(c, s.elseBegin, s.elseEnd, true);
                    }
                    i = stmtSpanEnd(pf.stmts, i);
                    break;
                }
                case StmtKind::WhileStmt: {
                    const int cst = sameScope ? addrConstCondOf(c, s.cond) : -1;
                    if (sameScope) {
                        addrNoteExpr(c, s.cond, cond, true);
                        for (int re : s.rangeEnds) addrNoteExpr(c, re, cond, true);
                        if (started && decision == 0 && s.rangeVarExpr >= 0 &&
                            addrRootNameOf(pf, s.rangeVarExpr) == nm) decision = 1;
                    }
                    if (decision != 2 && decision != 3 && started) {
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin) addrWalkRange(c, s.initBegin, s.initEnd, cond);
                        if (cst != 0 && decision != 2 && decision != 3 && s.thenBegin >= 0 && s.thenEnd > s.thenBegin) addrWalkRange(c, s.thenBegin, s.thenEnd, true);
                    }
                    i = stmtSpanEnd(pf.stmts, i);
                    break;
                }
                case StmtKind::SwitchStmt: {
                    if (sameScope) {
                        addrNoteExpr(c, s.expr, cond, true);
                        for (const auto& cs : s.cases) for (int ce : cs.exprs) addrNoteExpr(c, ce, cond, true);
                    }
                    if (decision != 2 && decision != 3 && started) {
                        for (const auto& cs : s.cases) {
                            if (cs.begin >= 0 && cs.end > cs.begin) addrWalkRange(c, cs.begin, cs.end, true);
                            if (decision == 2 || decision == 3) break;
                        }
                    }
                    i = stmtSpanEnd(pf.stmts, i);
                    break;
                }
                case StmtKind::DeleteStmt: {
                    if (sameScope) liveConst.erase(s.deleteName);
                    if (started && sameScope && s.deleteName == nm && decision != 2) decision = 3;
                    ++i;
                    break;
                }
                case StmtKind::BindStmt: {
                    if (sameScope) addrNoteExpr(c, s.expr, cond, true);
                    if (sameScope) { liveConst.erase(s.bindName); addrInvalidateExprWrites(c, s.expr); }
                    if (started && sameScope && s.bindName == nm && decision != 2) decision = 3;
                    ++i;
                    break;
                }
                case StmtKind::DestructureStmt: {
                    if (sameScope) addrNoteExpr(c, s.expr, cond, true);
                    if (sameScope) {
                        for (int ni : s.destructureNames) {
                            const std::string rn = addrRootNameOf(pf, ni);
                            if (!rn.empty()) liveConst.erase(rn);
                        }
                    }
                    if (started && sameScope && decision != 2 && decision != 3) {
                        for (int ni : s.destructureNames) {
                            if (addrRootNameOf(pf, ni) == nm) { if (decision == 0) decision = cond ? 3 : 2; break; }
                        }
                    }
                    ++i;
                    break;
                }
                default: {
                    if (sameScope) addrNoteExpr(c, s.expr, cond, true);
                    ++i;
                    break;
                }
            }
        }
        }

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

        // 普通字符串字面量变量同池格后验：全部赋值同字面量、赋值语句非条件执行、修改无可见效果（死写）
        // 且从未被用户调用/取址/捕获/删除触及——未被修改直接读静态池格，不另拷一份（与逃逸同一优化逻辑）
        void VarResolver::analyzeLitPoolBind(ParsedFile& pf) {
            std::vector<int> callIdx;
            for (int i = 0; i < (int)pf.exprs.size(); ++i)
                if (pf.exprs[(size_t)i].kind == ExprKind::Call && pf.exprs[(size_t)i].callSite >= 0) callIdx.push_back(i);
            std::vector<char> condStmt(pf.stmts.size(), 0);
            const auto markRange = [&](int b, int e) {
                if (b < 0) return;
                for (int k = b; k < e && k < (int)condStmt.size(); ++k) condStmt[(size_t)k] = 1;
            };
            for (const Stmt& s : pf.stmts) {
                markRange(s.initBegin, s.initEnd);
                markRange(s.thenBegin, s.thenEnd);
                markRange(s.elseBegin, s.elseEnd);
                for (const SwitchCase& c : s.cases) markRange(c.begin, c.end);
            }
            std::vector<std::pair<int, int>> loopRanges;
            for (const Stmt& s : pf.stmts)
                if (s.kind == StmtKind::WhileStmt && s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                    loopRanges.emplace_back(s.thenBegin, s.thenEnd);
            const auto litOfVar = [&](const VarStmt& w, int& litB, std::string& litText) -> bool {
                if (w.valueKind == VarValueKind::BasicLit && (w.basicKind == BasicKind::String || w.basicKind == BasicKind::Bytes)) {
                    litB = w.basicKind == BasicKind::Bytes ? 1 : 0; litText = w.textValue; return true;
                }
                if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0 && w.exprIndex < (int)pf.exprs.size()) {
                    const Expr& we = pf.exprs[(size_t)w.exprIndex];
                    if (we.kind == ExprKind::Literal && (we.basicKind == BasicKind::String || we.basicKind == BasicKind::Bytes)) {
                        litB = we.basicKind == BasicKind::Bytes ? 1 : 0; litText = we.textValue; return true;
                    }
                }
                return false;
            };
            const auto stmtIdxOfVar = [&](int v) -> int {
                for (int i = 0; i < (int)pf.stmts.size(); ++i)
                    if (pf.stmts[(size_t)i].varIndex == v) return i;
                // 块顶层变量声明是事件表条目、不在语句表：按语句位置回退定位同一条语句
                const Location& vl = pf.variables[(size_t)v].location;
                for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                    const Location& sl = pf.stmts[(size_t)i].location;
                    if (sl.line == vl.line && sl.col == vl.col) return i;
                }
                return -1;
            };
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                VarStmt& w = pf.variables[(size_t)vi];
                if (w.addrBind || w.lhsParts.size() != 1 || w.heap || w.weak || w.unique || w.shared || w.exported) continue;
                if (w.form != VarForm::Assign && w.form != VarForm::ColonEq) continue;
                int litB = -1; std::string litText;
                if (!litOfVar(w, litB, litText) || litB != 0) { continue; }
                const std::string nm = addrEffName(w);
                const int candStmt = stmtIdxOfVar(vi);
                if (candStmt >= 0 && condStmt[(size_t)candStmt]) { continue; }
                bool ok = true;
                std::set<int> writeStmts;
                for (int vj = 0; vj < (int)pf.variables.size() && ok; ++vj) {
                    if (vj == vi) continue;
                    const VarStmt& o = pf.variables[(size_t)vj];
                    if (addrEffName(o) != nm) continue;
                    if (o.enclosingFunc != w.enclosingFunc) ok = false;
                    else if (w.enclosingFunc < 0 && (o.blockId != w.blockId || o.segment != w.segment)) ok = false;
                    else if (o.heap || o.weak || o.unique || o.exported) ok = false;
                    else if (o.lhsParts.size() > 1) {
                        const int si = stmtIdxOfVar(vj);
                        if (si >= 0) writeStmts.insert(si);
                    }
                    else if (o.form == VarForm::Assign || o.form == VarForm::ColonEq ||
                             o.form == VarForm::GlobalAssign || o.form == VarForm::ExternAssign) {
                        int ob = -1; std::string ot;
                        if (!litOfVar(o, ob, ot) || ob != litB || ot != litText) ok = false;
                    } else ok = false;
                }
                if (!ok) { continue; }
                for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                    const Stmt& s = pf.stmts[(size_t)i];
                    bool mut = false;
                    if (s.expr >= 0) { std::set<int> seen; mut = addrExprTreeHas(pf, s.expr, seen, 0, nm, litText, {}); }
                    if (!mut && s.cond >= 0) { std::set<int> seen; mut = addrExprTreeHas(pf, s.cond, seen, 0, nm, litText, {}); }
                    if (!mut && s.varIndex >= 0 && s.varIndex < (int)pf.variables.size() && s.varIndex != vi &&
                        addrEffName(pf.variables[(size_t)s.varIndex]) == nm) {
                        const VarStmt& o = pf.variables[(size_t)s.varIndex];
                        if (o.valueKind == VarValueKind::Expr && o.exprIndex >= 0) {
                            std::set<int> seen;
                            mut = addrExprTreeHas(pf, o.exprIndex, seen, 0, nm, litText, {});
                        }
                    }
                    if (mut) writeStmts.insert(i);
                }
                std::set<std::string> aliasNames;
                for (int vj = 0; vj < (int)pf.variables.size(); ++vj) {
                    if (vj == vi) continue;
                    const VarStmt& o = pf.variables[(size_t)vj];
                    if (addrEffName(o) == nm) continue;
                    int ob = -1; std::string ot;
                    if (litOfVar(o, ob, ot) && ob == 0 && ot == litText) aliasNames.insert(addrEffName(o));
                }
                for (int wi : writeStmts) {
                    if (!ok) break;
                    for (const auto& lr : loopRanges) if (wi >= lr.first && wi < lr.second) { ok = false; break; }
                    if (!ok) break;
                    for (int i = wi + 1; i < (int)pf.stmts.size() && ok; ++i) {
                        const Stmt& s = pf.stmts[(size_t)i];
                        if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size()) {
                            const VarStmt& o = pf.variables[(size_t)s.varIndex];
                            const std::string on = addrEffName(o);
                            if ((on == nm || aliasNames.count(on)) && o.lhsParts.size() == 1 &&
                                (o.form == VarForm::Assign || o.form == VarForm::ColonEq)) ok = false;
                            else if (o.valueKind == VarValueKind::Ref && !o.valueParts.empty() &&
                                     (o.valueParts[0] == nm || aliasNames.count(o.valueParts[0]))) ok = false;
                            else if (o.valueKind == VarValueKind::Expr && o.exprIndex >= 0) {
                                std::set<int> seen1, seen3;
                                if (addrExprTreeHas(pf, o.exprIndex, seen3, 3, nm, litText, aliasNames) ||
                                    addrExprTreeHas(pf, o.exprIndex, seen1, 1, nm, litText, aliasNames)) ok = false;
                            }
                        }
                        if (!ok) break;
                        if (s.cond >= 0) {
                            std::set<int> seen1, seen3;
                            if (addrExprTreeHas(pf, s.cond, seen3, 3, nm, litText, aliasNames) ||
                                addrExprTreeHas(pf, s.cond, seen1, 1, nm, litText, aliasNames)) ok = false;
                        }
                        if (!ok) break;
                        if (s.expr >= 0) {
                            std::set<int> seen1, seen3;
                            if (addrExprTreeHas(pf, s.expr, seen3, 3, nm, litText, aliasNames) ||
                                addrExprTreeHas(pf, s.expr, seen1, 1, nm, litText, aliasNames)) ok = false;
                        }
                    }
                }
                if (!ok) { continue; }
                for (const VarStmt& o : pf.variables) {
                    if (!ok) break;
                    if (!o.addrBind || o.addrTargetExpr < 0 || o.addrTargetExpr >= (int)pf.exprs.size()) continue;
                    const Expr& te = pf.exprs[(size_t)o.addrTargetExpr];
                    if (te.kind == ExprKind::Name && !te.parts.empty() && te.parts[0] == nm) ok = false;
                }
                if (!ok) { continue; }
                for (int i = 0; i < (int)pf.exprs.size() && ok; ++i) {
                    const Expr& e = pf.exprs[(size_t)i];
                    if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && addrRootNameOf(pf, e.a) == nm) ok = false;
                    else if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && !e.parts.empty() &&
                             e.parts[0] == nm && e.encFunc != w.enclosingFunc) ok = false;
                }
                if (!ok) { continue; }
                for (int ci : callIdx) {
                    std::set<int> seen;
                    if (addrExprTreeHas(pf, ci, seen, 3, nm, "", {})) { ok = false; break; }
                }
                if (!ok) { continue; }
                for (const Stmt& s : pf.stmts) {
                    if (s.deleteName == nm || s.bindName == nm) { ok = false; break; }
                    if (s.kind == StmtKind::DestructureStmt) {
                        bool hit = false;
                        for (int ni : s.destructureNames) if (addrRootNameOf(pf, ni) == nm) hit = true;
                        if (hit) { ok = false; break; }
                    }
                }
                if (!ok) { continue; }
                w.litPoolBind = true;
                w.litPoolCell = std::string(litB ? "LITMB" : "LITMS") + litText;
            }
        }

        // 直接字面量绑定死初值整体覆盖放行：全部整体赋值内容长度皆已知且不超过字面量长、无就地写/用户调用/捕获/解构触及时，覆盖写同一池格不越界
        bool VarResolver::addrDirectOverwriteFits(ParsedFile& pf, const VarStmt& vs) {
            if (vs.addrTargetExpr < 0 || vs.addrTargetExpr >= (int)pf.exprs.size()) return false;
            const Expr& te = pf.exprs[(size_t)vs.addrTargetExpr];
            if (te.kind != ExprKind::Literal || (te.basicKind != BasicKind::String && te.basicKind != BasicKind::Bytes)) return false;
            const long long litLen = (long long)te.textValue.size();
            const std::string nm = addrEffName(vs);
            const int vi = (int)(&vs - pf.variables.data());
            const auto contentLenOfExpr = [&](int eidx) -> long long {
                if (eidx < 0 || eidx >= (int)pf.exprs.size()) return -1;
                const Expr& we = pf.exprs[(size_t)eidx];
                if (we.kind == ExprKind::Literal && (we.basicKind == BasicKind::String || we.basicKind == BasicKind::Bytes))
                    return (long long)we.textValue.size();
                if (we.kind == ExprKind::Call && we.parts.size() == 1 &&
                    (we.parts[0] == "bytes" || we.parts[0] == "str") && we.args.size() == 1 &&
                    we.args[0] >= 0 && we.args[0] < (int)pf.exprs.size()) {
                    const Expr& ae = pf.exprs[(size_t)we.args[0]];
                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String)
                        return (long long)ae.textValue.size();
                }
                return -1;
            };
            const auto contentLenOfVar = [&](const VarStmt& w) -> long long {
                if (w.valueKind == VarValueKind::BasicLit && (w.basicKind == BasicKind::String || w.basicKind == BasicKind::Bytes))
                    return (long long)w.textValue.size();
                if (w.valueKind == VarValueKind::Expr) return contentLenOfExpr(w.exprIndex);
                return -1;
            };
            for (int vj = 0; vj < (int)pf.variables.size(); ++vj) {
                if (vj == vi) continue;
                const VarStmt& o = pf.variables[(size_t)vj];
                if (addrEffName(o) != nm) continue;
                if (o.enclosingFunc != vs.enclosingFunc) return false;
                if (o.lhsParts.size() > 1 || o.heap || o.weak || o.unique) return false;
                if (o.form == VarForm::Assign || o.form == VarForm::ColonEq ||
                    o.form == VarForm::GlobalAssign || o.form == VarForm::ExternAssign) {
                    const long long len = contentLenOfVar(o);
                    if (len < 0 || len > litLen) return false;
                } else return false;
            }
            for (int i = 0; i < (int)pf.exprs.size(); ++i) {
                const Expr& e = pf.exprs[(size_t)i];
                if (e.kind == ExprKind::Assign && e.a >= 0) {
                    const Expr& t = pf.exprs[(size_t)e.a];
                    if (t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm) {
                        const long long len = contentLenOfExpr(e.b);
                        if (len < 0 || len > litLen) return false;
                    }
                }
                if (e.kind == ExprKind::Call && e.callSite >= 0) {
                    std::set<int> seen;
                    if (addrExprTreeHas(pf, i, seen, 3, nm, "", {})) return false;
                }
            }
            for (const Stmt& s : pf.stmts) {
                if (s.deleteName == nm || s.bindName == nm) return false;
                if (s.kind == StmtKind::DestructureStmt) {
                    for (int ni : s.destructureNames) if (addrRootNameOf(pf, ni) == nm) return false;
                }
            }
            return true;
        }

        void VarResolver::analyzeAddrVar(AddrScanCtx& c) {
            ParsedFile& pf = *c.pf;
            const VarStmt& vs = *c.vs;
            const std::string& nm = c.nm;
            const int enc = c.enc;
            const int vi = c.vi;
    if (enc < 0) {
        bool crossTouch = false;
        for (int vj = 0; vj < (int)pf.variables.size() && !crossTouch; ++vj) {
            if (vj == vi) continue;
            const VarStmt& w = pf.variables[(size_t)vj];
            if (addrEffName(w) != nm) continue;
            if (w.enclosingFunc >= 0) {
                if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                    w.form == VarForm::ExternAssign) crossTouch = true;
            } else if (w.blockId != vs.blockId || w.segment != vs.segment) crossTouch = true;
        }
        if (crossTouch) return;
    }
    // 绑定目标的已知字面量文本（同字节下标写判定用）：直接字面量或字面量包装
    if (vs.addrTargetExpr >= 0 && vs.addrTargetExpr < (int)pf.exprs.size()) {
        const Expr& te0 = pf.exprs[(size_t)vs.addrTargetExpr];
        const Expr* srcE = nullptr;
        if (te0.kind == ExprKind::Literal && (te0.basicKind == BasicKind::String || te0.basicKind == BasicKind::Bytes))
            srcE = &te0;
        else if (te0.kind == ExprKind::Call && te0.parts.size() == 1 &&
                 (te0.parts[0] == "bytes" || te0.parts[0] == "str") && te0.args.size() == 1 &&
                 te0.args[0] >= 0 && te0.args[0] < (int)pf.exprs.size()) {
            const Expr& ae0 = pf.exprs[(size_t)te0.args[0]];
            if (ae0.kind == ExprKind::Literal && ae0.basicKind == BasicKind::String) srcE = &ae0;
        }
        if (srcE) { c.knownLitText = srcE->textValue; c.knownLitValid = true; }
    }
            if (enc >= 0) {
                const FunctionDecl& fn = pf.functions[(size_t)enc];
                if (fn.bodyBegin >= 0 && fn.bodyEnd > fn.bodyBegin)
                    addrWalkRange(c, fn.bodyBegin, fn.bodyEnd, false);
            } else {
                addrScanTopEvents(c);
            }
            c.vs->addrDeadInit = (c.decision == 2);
            c.vs->addrPoolBind = (c.decision == 1);
            c.vs->addrEscaped = (c.decision == 3);
            if (c.vs->addrEscaped && addrConvMutSafeToAlias(pf, *c.vs, vi)) {
                c.vs->addrEscaped = false;
                c.vs->addrPoolBind = true;
            }
        }

    }  // namespace variables
}  // namespace rp::modules
