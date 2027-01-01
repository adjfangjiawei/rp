#include "LiteralSource.h"

#include <set>
#include <utility>

// Emitter 方法定义：字面量来源跟踪（类声明在 LiteralSource.h，状态在 LiteralSourceState.h）。
// 比较读点在 StrCompare.cpp（emitCompare 的来源替代），本类只维护跟踪表与汇合纪律。

namespace rp::cli {
    namespace detail {

        void LiteralSourceEmitter::noteStoreTypedStr(const std::string& ptr, const Emitter::TVal& val, int valExpr) {
            auto& mp = em_.litSourceState.byPtr;
            mp.erase(ptr);  // 本次写入先失效，登记成功才重新入表
            if (!em_.pf || valExpr < 0 || valExpr >= (int)em_.pf->exprs.size()) return;
            std::string text;
            if (em_.constStringOfExpr(valExpr, text)) {
                if (val.kind != CellKind::Str) return;
                const std::string pp = em_.extractField("%rp.Str", val.v, 0);
                LiteralSourceState::Entry en;
                en.ptr = pp;
                en.len = (long long)text.size();
                en.syms.insert(em_.litSymFor(em_.fileId, 't', 0, text, false));  // 池符号登记（指针比较门禁）
                mp.emplace(ptr, en);
                return;
            }
            const Expr& ae = em_.pf->exprs[(size_t)valExpr];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string src = em_.addrOfName(ae);
                const auto it = mp.find(src);
                if (it != mp.end()) mp.emplace(ptr, it->second);  // 同内容拷贝：来源同指针有效
            }
        }

        void LiteralSourceEmitter::erasePtr(const std::string& ptr) { em_.litSourceState.byPtr.erase(ptr); }

        void LiteralSourceEmitter::clearAll() { em_.litSourceState.byPtr.clear(); }

        namespace {
            const LiteralSourceState::Entry* findEntry(const LiteralSourceState& s, const std::string& k) {
                const auto it = s.byPtr.find(k);
                return it == s.byPtr.end() ? nullptr : &it->second;
            }
        }  // namespace

        void LiteralSourceEmitter::mergeIf(const LiteralSourceState& pre, const LiteralSourceState& thenSt,
                                           const LiteralSourceState* elseSt, const std::string& blkThenEnd,
                                           const std::string& blkElseEnd, const std::string& blkPre) {
            const bool hasElse = elseSt != nullptr;
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& kv : thenSt.byPtr) keys.insert(kv.first);
            if (elseSt) for (const auto& kv : elseSt->byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                const LiteralSourceState::Entry* thE = findEntry(thenSt, k);
                if (!thE) thE = preE;
                const LiteralSourceState::Entry* elE = preE;
                if (hasElse) {
                    elE = findEntry(*elseSt, k);
                    if (!elE) elE = preE;
                }
                if (thE && elE && thE->same(*elE)) { out.byPtr.emplace(k, *thE); continue; }
                if (thE && elE && thE->len == elE->len && thE->len >= 0) {
                    const std::string ph = em_.fresh();
                    if (hasElse)
                        em_.line(ph + " = phi ptr [ " + thE->ptr + ", %" + blkThenEnd + " ], [ " + elE->ptr + ", %" + blkElseEnd + " ]");
                    else
                        em_.line(ph + " = phi ptr [ " + preE->ptr + ", %" + blkPre + " ], [ " + thE->ptr + ", %" + blkThenEnd + " ]");
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = thE->len;
                    en.syms = thE->syms;
                    en.syms.insert(elE->syms.begin(), elE->syms.end());
                    out.byPtr.emplace(k, en);
                }
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::mergeSwitch(const LiteralSourceState& pre,
                                               const std::vector<LiteralSourceState>& ends,
                                               const std::vector<std::string>& endBlocks,
                                               const std::string& blkNoMatch) {
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& st : ends) for (const auto& kv : st.byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                bool allSame = preE != nullptr;
                bool allLen = preE != nullptr;
                const LiteralSourceState::Entry* firstE = preE;
                std::vector<const LiteralSourceState::Entry*> vals;
                vals.reserve(ends.size());
                for (const auto& st : ends) {
                    const LiteralSourceState::Entry* e = findEntry(st, k);
                    if (!e) e = preE;
                    vals.push_back(e);
                    if (!e) { allSame = false; allLen = false; continue; }
                    if (!firstE) firstE = e;
                    if (!e->same(*firstE)) allSame = false;
                    if (e->len != firstE->len || e->len < 0) allLen = false;
                }
                if (allSame && firstE) { out.byPtr.emplace(k, *firstE); continue; }
                if (allLen && preE && firstE) {
                    const std::string ph = em_.fresh();
                    std::string inc = "[ " + preE->ptr + ", %" + blkNoMatch + " ]";
                    for (size_t i = 0; i < vals.size(); ++i)
                        inc += ", [ " + vals[i]->ptr + ", %" + endBlocks[i] + " ]";
                    em_.line(ph + " = phi ptr " + inc);
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = firstE->len;
                    for (const LiteralSourceState::Entry* ve : vals) en.syms.insert(ve->syms.begin(), ve->syms.end());
                    out.byPtr.emplace(k, en);
                }
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::restoreDropChanged(const LiteralSourceState& saved) {
            const LiteralSourceState cur = em_.litSourceState;
            em_.litSourceState = saved;
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto cit = cur.byPtr.find(it->first);
                if (cit == cur.byPtr.end() || !cit->second.same(it->second)) it = mp.erase(it);
                else ++it;
            }
        }

        void LiteralSourceEmitter::intersectWith(const LiteralSourceState& o) {
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto oit = o.byPtr.find(it->first);
                if (oit == o.byPtr.end() || !oit->second.same(it->second)) it = mp.erase(it);
                else ++it;
            }
        }


        void LiteralSourceEmitter::clearLoopCarried(int begin, int end) {
            auto& mp = em_.litSourceState.byPtr;
            if (!em_.pf || begin < 0 || end <= begin) { mp.clear(); return; }
            std::unordered_set<std::string> written;
            bool blanket = false;
            std::unordered_set<int> seen;
            std::vector<int> stack;
            for (int si = begin; si < end && si < (int)em_.pf->stmts.size() && !blanket; ++si) {
                const Stmt& st = em_.pf->stmts[(size_t)si];
                if (st.kind == StmtKind::DestructureStmt) { blanket = true; break; }
                if (st.expr >= 0) stack.push_back(st.expr);
                if (st.cond >= 0) stack.push_back(st.cond);
                while (!stack.empty() && !blanket) {
                    int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= (int)em_.pf->exprs.size() || !seen.insert(ei).second) continue;
                    const Expr& e = em_.pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Call) { blanket = true; break; }
                    auto noteTarget = [&](int tIdx) {
                        if (tIdx < 0 || tIdx >= (int)em_.pf->exprs.size()) { blanket = true; return; }
                        const Expr& tg = em_.pf->exprs[(size_t)tIdx];
                        if (tg.kind == ExprKind::Name || tg.kind == ExprKind::DotIndex) {
                            const std::string ptr = em_.addrOfName(tg);
                            if (!ptr.empty()) written.insert(ptr); else blanket = true;
                        } else blanket = true;
                    };
                    if (e.kind == ExprKind::Assign) noteTarget(e.a);
                    else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteTarget(e.a);
                    else if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Append && e.a >= 0) noteTarget(e.a);
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
            if (blanket) { mp.clear(); return; }
            for (const auto& ptr : written) mp.erase(ptr);
        }

        bool LiteralSourceEmitter::isEligible(const std::string& ptr) { return em_.litEligible(ptr); }

        void LiteralSourceEmitter::materializeEntry(const std::string& ptr, const LiteralSourceState::Entry& en) {
            const Emitter::CellInfo ci = em_.infoForPtr(ptr);
            if (ci.inlineLen < 0 || en.ptr.empty() || en.len < 0) return;
            if (en.len > 0) {
                const std::string mc = em_.fresh();
                em_.line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + en.ptr + ", i64 " + std::to_string(en.len) + ")");
            }
            if (en.len < ci.inlineLen) {
                const std::string gp0 = em_.fresh();
                em_.line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + std::to_string(en.len));
                const std::string ms = em_.fresh();
                em_.line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " + std::to_string(ci.inlineLen - en.len) + ")");
            }
        }

        void LiteralSourceEmitter::materializeEligible() {
            const auto snap = em_.litSourceState.byPtr;
            for (const auto& kv : snap)
                if (em_.litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

        void LiteralSourceEmitter::materializeEligibleGlobals() {
            const auto snap = em_.litSourceState.byPtr;
            for (const auto& kv : snap)
                if (!kv.first.empty() && kv.first[0] == '@' && em_.litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

        bool Emitter::litEligible(const std::string& ptr) {
            if (!pf || ptr.empty()) return false;
            if (litEligByPf.find(pf) == litEligByPf.end()) litComputeEligible();
            const auto it = litEligByPf.find(pf);
            return it != litEligByPf.end() && it->second.count(ptr) > 0;
        }

        namespace {

            struct LitOcc {
                int seq = 0;
                int func = -1;
                int form = 2;         // 0=字面写 1=合格读 2=坏形态
                long long wlen = -1;  // 字面写长度
                int depth = 0;        // 顶层直属语句=0
            };
            struct LitWhileInfo { int thenLo = 1, thenHi = -1, condLo = 1, condHi = -1; };
            struct LitIfInfo { int thenLo = 1, thenHi = -1, elseLo = 1, elseHi = -1; bool hasElse = false; };
            struct LitSwInfo { int lo = 1, hi = -1; };

            // 文件级资格扫描：按格 ptr 收集全部出现（写/读/坏形态）与控制区间，再逐格判规则。
            // 规则（任一违反即不合格——跳物化只对合格格生效，其余格走现状全物化）：
            // 全部写为同长字面量整体写；访问函数至多一个（顶层计 -1）；每函数首现为顶层直属字面写；
            // if 内写须双支齐写（单支写汇合会丢条目）；switch 内禁写；写格循环内读只许体内首写后、
            // 条件禁读、嵌套禁写；非写循环体内禁读（回边不清的条目体内读点不存在，条目被体内入口整清）。
            struct LitScan {
                Emitter& em;
                int seq = 0;
                bool unresolved = false;
                std::unordered_map<std::string, std::vector<LitOcc>> occ;
                std::vector<LitWhileInfo> whiles;
                std::vector<LitIfInfo> ifs;
                std::vector<LitSwInfo> sws;

                std::string ptrOf(const Expr& e) {
                    std::string p = em.addrOfName(e);
                    if (p.empty()) unresolved = true;
                    return p;
                }
                void noteExpr(const std::string& ptr, int func, int form, long long wlen, int depth) {
                    if (ptr.empty()) return;
                    LitOcc o;
                    o.seq = seq++; o.func = func; o.form = form; o.wlen = wlen; o.depth = depth;
                    occ[ptr].push_back(o);
                }

                // ctx: 0=Other 1=CompareOperand 2=LenArg 3=CopyRead 4=ReturnRead（仅 direct 子节点合格）
                void walkExpr(int idx, int func, int depth, int ctx, bool direct) {
                    if (idx < 0 || idx >= (int)em.pf->exprs.size()) return;
                    const Expr& e = em.pf->exprs[(size_t)idx];
                    switch (e.kind) {
                        case ExprKind::Name:
                        case ExprKind::DotIndex: {
                            noteExpr(ptrOf(e), func, (ctx != 0 && direct) ? 1 : 2, -1, depth);
                            if (e.kind == ExprKind::DotIndex && e.a >= 0) walkExpr(e.a, func, depth, 0, false);
                            return;
                        }
                        case ExprKind::Index:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::Compare:
                            for (int ai : e.args) walkExpr(ai, func, depth, 1, true);
                            return;
                        case ExprKind::Call: {
                            if (e.parts.size() == 1 && e.parts[0] == "len" && e.args.size() == 1) {
                                walkExpr(e.args[0], func, depth, 2, true);
                                return;
                            }
                            for (int ai : e.args) walkExpr(ai, func, depth, 0, false);
                            return;
                        }
                        case ExprKind::Binary:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::Unary:
                            walkExpr(e.a, func, depth, 0, false);
                            return;
                        case ExprKind::Assign:
                        case ExprKind::ArrowSeg:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::ArrowChain:
                        case ExprKind::Tuple:
                            for (int ai : e.args) walkExpr(ai, func, depth, 0, false);
                            return;
                        default:
                            return;  // Literal
                    }
                }

                void walkRoot(int idx, int func, int depth) {
                    if (idx < 0 || idx >= (int)em.pf->exprs.size()) return;
                    const Expr& e = em.pf->exprs[(size_t)idx];
                    if (e.kind != ExprKind::Assign) { walkExpr(idx, func, depth, 0, false); return; }
                    const bool tgtName = e.a >= 0 && e.a < (int)em.pf->exprs.size() &&
                        (em.pf->exprs[(size_t)e.a].kind == ExprKind::Name || em.pf->exprs[(size_t)e.a].kind == ExprKind::DotIndex);
                    if (!tgtName) {
                        walkExpr(e.a, func, depth, 0, false);  // 下标写：基出现坏形态
                        walkExpr(e.b, func, depth, 0, false);
                        return;
                    }
                    const std::string tp = ptrOf(em.pf->exprs[(size_t)e.a]);
                    bool litWrite = false;
                    long long wl = -1;
                    if (e.b >= 0 && e.b < (int)em.pf->exprs.size()) {
                        const Expr& v = em.pf->exprs[(size_t)e.b];
                        if (v.kind == ExprKind::Literal && v.basicKind == BasicKind::String) { litWrite = true; wl = (long long)v.textValue.size(); }
                    }
                    noteExpr(tp, func, litWrite ? 0 : 2, wl, depth);
                    if (e.b >= 0) {
                        const Expr& v = em.pf->exprs[(size_t)e.b];
                        if (v.kind == ExprKind::Name || v.kind == ExprKind::DotIndex)
                            walkExpr(e.b, func, depth, 3, true);
                        else
                            walkExpr(e.b, func, depth, 0, false);
                    }
                }

                void walkVarDecl(int vi, int func, int depth, bool uniqStmt) {
                    if (vi < 0 || vi >= (int)em.pf->variables.size()) { unresolved = true; return; }
                    const VarStmt& vs = em.pf->variables[(size_t)vi];
                    const bool isUnique = uniqStmt || vs.unique || vs.heap;
                    std::string tp;
                    const bool aliased = vs.addrAliased;  // 别名绑定与源同格、声明本身不写；死初值（addrDeadInit）仍是流概念上的首次字面写，须记账
                    if (!aliased) {
                        if (vs.form == VarForm::ImportBind) unresolved = true;  // 导入绑定目标走源格，保守放弃整表
                        else if (vs.form == VarForm::ExternDecl) { /* 不写 */ }
                        else if (isLocalish(vs.binding)) tp = em.ptrOfLocalish(vs.ownerFunc, vs.slot);
                        else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                 vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                            tp = em.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
                        } else unresolved = true;
                    }
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0)
                        walkExpr(vs.exprIndex, func, depth, 0, false);
                    if (vs.addrTargetExpr >= 0)
                        walkExpr(vs.addrTargetExpr, func, depth, 0, false);
                    if (aliased || vs.form == VarForm::ExternDecl || tp.empty()) return;
                    if (isUnique || vs.addrBind) { noteExpr(tp, func, 2, -1, depth); return; }
                    if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                        noteExpr(tp, func, 0, (long long)vs.textValue.size(), depth);
                        return;
                    }
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < (int)em.pf->exprs.size()) {
                        const Expr& re = em.pf->exprs[(size_t)vs.exprIndex];
                        if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) {
                            noteExpr(tp, func, 0, (long long)re.textValue.size(), depth);
                            return;
                        }
                    }
                    noteExpr(tp, func, 2, -1, depth);
                }

                void walkStmt(int si, int depth) {
                    const Stmt& st = em.pf->stmts[(size_t)si];
                    const int func = st.enclosingFunc;
                    switch (st.kind) {
                        case StmtKind::ExprStmt:
                            walkRoot(st.expr, func, depth);
                            return;
                        case StmtKind::PrintStmt:
                            walkExpr(st.expr, func, depth, 0, false);
                            return;
                        case StmtKind::VarDeclStmt:
                        case StmtKind::UniqueStmt:
                            walkVarDecl(st.varIndex, func, depth, st.kind == StmtKind::UniqueStmt);
                            return;
                        case StmtKind::IfStmt: {
                            LitIfInfo ii;
                            ii.hasElse = st.elseBegin >= 0;
                            if (st.initBegin >= 0) walkStmtList(st.initBegin, st.initEnd, depth + 1);
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            ii.thenLo = seq;
                            if (st.thenBegin >= 0) walkStmtList(st.thenBegin, st.thenEnd, depth + 1);
                            ii.thenHi = seq - 1;
                            ii.elseLo = seq;
                            if (st.elseBegin >= 0) walkStmtList(st.elseBegin, st.elseEnd, depth + 1);
                            ii.elseHi = seq - 1;
                            ifs.push_back(ii);
                            return;
                        }
                        case StmtKind::WhileStmt: {
                            LitWhileInfo wi;
                            if (st.initBegin >= 0) walkStmtList(st.initBegin, st.initEnd, depth + 1);
                            wi.condLo = seq;
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            wi.condHi = seq - 1;
                            for (int ri : st.rangeEnds) walkExpr(ri, func, depth, 0, false);
                            if (st.rangeVarExpr >= 0) {
                                const Expr& re = em.pf->exprs[(size_t)st.rangeVarExpr];
                                if (re.kind == ExprKind::Name || re.kind == ExprKind::DotIndex)
                                    noteExpr(ptrOf(re), func, 2, -1, depth);
                            }
                            wi.thenLo = seq;
                            if (st.thenBegin >= 0) walkStmtList(st.thenBegin, st.thenEnd, depth + 1);
                            wi.thenHi = seq - 1;
                            whiles.push_back(wi);
                            return;
                        }
                        case StmtKind::SwitchStmt: {
                            LitSwInfo sw;
                            sw.lo = seq;
                            walkExpr(st.expr, func, depth, 0, false);
                            for (const auto& cs : st.cases) {
                                for (int ci : cs.exprs) walkExpr(ci, func, depth, 0, false);
                                if (cs.begin >= 0) walkStmtList(cs.begin, cs.end, depth + 1);
                            }
                            sw.hi = seq - 1;
                            sws.push_back(sw);
                            return;
                        }
                        case StmtKind::ReturnStmt: {
                            if (st.expr >= 0 && st.expr < (int)em.pf->exprs.size()) {
                                const Expr& e = em.pf->exprs[(size_t)st.expr];
                                if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex)
                                    walkExpr(st.expr, func, depth, 4, true);
                                else
                                    walkExpr(st.expr, func, depth, 0, false);
                            }
                            return;
                        }
                        case StmtKind::DestructureStmt: {
                            walkExpr(st.expr, func, depth, 0, false);
                            for (int ni : st.destructureNames) {
                                if (ni >= 0 && ni < (int)em.pf->exprs.size()) {
                                    const Expr& e = em.pf->exprs[(size_t)ni];
                                    if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex)
                                        noteExpr(ptrOf(e), func, 2, -1, depth);
                                    else
                                        walkExpr(ni, func, depth, 0, false);
                                }
                            }
                            return;
                        }
                        case StmtKind::DeleteStmt:
                        case StmtKind::BindStmt:
                            unresolved = true;  // 名字形态目标解析成本不值：整文件放弃资格（保守）
                            return;
                        default:
                            if (st.expr >= 0) walkExpr(st.expr, func, depth, 0, false);
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            return;
                    }
                }

                void walkStmtList(int b, int e, int depth) {
                    for (int si = b; si < e && si >= 0 && si < (int)em.pf->stmts.size();) {
                        walkStmt(si, depth);
                        const int ne = stmtSpanEnd(em.pf->stmts, si);
                        si = ne > si ? ne : si + 1;
                    }
                }
            };

        }  // namespace

        void Emitter::litComputeEligible() {
            std::unordered_set<std::string> result;
            litEligByPf[pf] = result;  // 先占位防重入（扫描中 addrOfName/infoForPtr 不发射，仅作保险）
            if (!pf) return;
            computeKinds();
            LitScan sc{*this};
            const int n = (int)pf->stmts.size();
            {   // 文件级变量初值不在 stmts 表（rpInit 按变量表逐条发射）：未与语句登记关联的变量先行补记一次写形态
                std::unordered_set<int> linked;
                for (const Stmt& st2 : pf->stmts)
                    if ((st2.kind == StmtKind::VarDeclStmt || st2.kind == StmtKind::UniqueStmt) && st2.varIndex >= 0)
                        linked.insert(st2.varIndex);
                for (int vi2 = 0; vi2 < (int)pf->variables.size(); ++vi2)
                    if (!linked.count(vi2))
                        sc.walkVarDecl(vi2, pf->variables[(size_t)vi2].enclosingFunc, 0, false);
            }
            for (int si = 0; si < n;) {
                sc.walkStmt(si, 0);
                const int ne = stmtSpanEnd(pf->stmts, si);
                si = ne > si ? ne : si + 1;
            }
            if (sc.unresolved) return;
            for (const auto& kv : sc.occ) {
                const std::string& ptr = kv.first;
                const std::vector<LitOcc>& v = kv.second;
                const CellInfo ci = infoForPtr(ptr);
                if (ci.kind != CellKind::Str || ci.inlineLen < 0) continue;
                bool ok = true;
                std::set<long long> lens;
                std::set<int> funcs;
                for (const LitOcc& o : v) {
                    if (o.form == 2) { ok = false; break; }
                    funcs.insert(o.func);
                    if (o.form == 0) lens.insert(o.wlen);
                }
                if (!ok || lens.size() != 1) continue;
                int nonTop = 0;
                for (int f : funcs) if (f >= 0) ++nonTop;
                if (nonTop > 1) continue;
                for (int f : funcs) {
                    const LitOcc* first = nullptr;
                    for (const LitOcc& o : v) if (o.func == f && (!first || o.seq < first->seq)) first = &o;
                    if (!first || first->form != 0 || first->depth != 0) { ok = false; break; }
                }
                if (!ok) continue;
                for (const LitIfInfo& ii : sc.ifs) {
                    bool wThen = false, wElse = false;
                    for (const LitOcc& o : v) {
                        if (o.form != 0) continue;
                        if (o.seq >= ii.thenLo && o.seq <= ii.thenHi) wThen = true;
                        if (ii.hasElse && o.seq >= ii.elseLo && o.seq <= ii.elseHi) wElse = true;
                    }
                    if (wThen && !wElse) { ok = false; break; }
                }
                if (!ok) continue;
                for (const LitSwInfo& sw : sc.sws) {
                    for (const LitOcc& o : v)
                        if (o.form == 0 && o.seq >= sw.lo && o.seq <= sw.hi) { ok = false; break; }
                    if (!ok) break;
                }
                if (!ok) continue;
                for (size_t wi2 = 0; wi2 < sc.whiles.size() && ok; ++wi2) {
                    const LitWhileInfo& w = sc.whiles[wi2];
                    for (const LitOcc& o : v)
                        if (o.seq >= w.condLo && o.seq <= w.condHi) { ok = false; break; }
                    if (!ok) break;
                    bool writeK = false;
                    for (const LitOcc& o : v)
                        if (o.form == 0 && o.seq >= w.thenLo && o.seq <= w.thenHi) { writeK = true; break; }
                    if (writeK) {
                        for (size_t wj = 0; wj < sc.whiles.size() && ok; ++wj) {
                            if (wj == wi2) continue;
                            const LitWhileInfo& w2 = sc.whiles[wj];
                            if (w2.thenLo < w.thenLo || w2.thenHi > w.thenHi) continue;
                            for (const LitOcc& o : v)
                                if (o.form == 0 && o.seq >= w2.thenLo && o.seq <= w2.thenHi) { ok = false; break; }
                        }
                        if (!ok) break;
                        const LitOcc* firstIn = nullptr;
                        for (const LitOcc& o : v) {
                            const bool inThen = o.seq >= w.thenLo && o.seq <= w.thenHi;
                            if (!inThen && o.form == 1) { ok = false; break; }
                            if (inThen && (!firstIn || o.seq < firstIn->seq)) firstIn = &o;
                        }
                        if (!ok || !firstIn || firstIn->form != 0) ok = false;
                    } else {
                        for (const LitOcc& o : v)
                            if (o.form == 1 && o.seq >= w.thenLo && o.seq <= w.thenHi) { ok = false; break; }
                    }
                }
                if (!ok) continue;
                result.insert(ptr);
            }
            litEligByPf[pf] = result;
        }

    }  // namespace detail
}  // namespace rp::cli
