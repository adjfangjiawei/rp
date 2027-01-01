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
