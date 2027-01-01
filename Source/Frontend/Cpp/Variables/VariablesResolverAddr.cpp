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

    }  // namespace variables
}  // namespace rp::modules
