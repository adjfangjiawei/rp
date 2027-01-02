#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "LiteralSource.h"

#include <set>
#include <utility>

// Emitter 方法定义：字面量来源跟踪（类声明在 LiteralSource.h，状态在 LiteralSourceState.h）。
// 比较读点在 StrCompare.cpp（emitCompare 的来源替代），本类只维护跟踪表与汇合纪律。
// 跟踪表维护方法在 LiteralSourceTrack.cpp，本文件只剩资格判定。

namespace rp::cli {
    namespace detail {



        namespace {

            struct LitOcc {
                int seq = 0;
                int func = -1;
                int form = 2;         // 0=字面写 1=合格读 2=坏形态
                long long wlen = -1;  // 字面写长度
                int depth = 0;        // 顶层直属语句=0
            };
            struct LitWhileInfo { int thenLo = 1, thenHi = -1, condLo = 1, condHi = -1; int func = -1; bool isRange = false; };
            struct LitIfInfo { int thenLo = 1, thenHi = -1, elseLo = 1, elseHi = -1; bool hasElse = false; int func = -1; int condLo = 1, condHi = -1; };
            struct LitSwInfo { int lo = 1, hi = -1; };

            // 文件级资格扫描：按格 ptr 收集全部出现（写/读/坏形态）与控制区间，再逐格判规则。
            // 规则（任一违反即不合格——跳物化只对合格格生效，其余格走现状全物化）：
            // 全部写为同长字面量整体写；访问函数至多一个（顶层计 -1）；每函数首现为顶层直属字面写；
            // if 内写须双支齐写（单支写须条目确定到达 if 汇合点，见 entryGuaranteed）；switch 内禁写；
            // 函数内写过的格在他处禁读（被调方惰性写后调用方条目整清、缓冲陈旧；反向调用前物化保护）；
            // 写格循环：条件读与体内写前读须条目确定到达环头（头 phi 供数 / 不可行时抑制物化退缓冲），
            // 否则体内读只许首写后、条件禁读；嵌套禁写；非写循环体内读须条目确定到达。环后读禁
            // （出口丢弃条目后缓冲可陈旧）。range-for 走旧整清路径、不享确定到达放行。
            struct LitScan {
                Emitter& em;
                int seq = 0;
                bool unresolved = false;
                std::unordered_map<std::string, std::vector<LitOcc>> occ;
                std::vector<LitWhileInfo> whiles;
                std::vector<LitIfInfo> ifs;
                std::vector<LitSwInfo> sws;
                std::vector<int> callSeqs;  // 调用表达式序点（条目确定到达的杀手判定；len() 除外）

                std::string ptrOf(const Expr& e) {
                    std::string p = ValueEmitter(em).addrOfName(e);
                    // 名字表达无法归属到任何格（函数名/未绑定名）时整文件放弃资格——此处是唯一整文件放弃点，
                    // 来源=该名字本身不可归属；一切可归属的写/读一律按格记账（见 walkVarDecl/walkStmt 各路径）
                    if (p.empty()) { Emitter::dynGone<void>("slowpath-lit-name-unresolved"); unresolved = true; }  // 慢路径桩：名字不可归属到格才整文件放弃资格，命中即崩溃
                    return p;
                }
                void noteExpr(const std::string& ptr, int func, int form, long long wlen, int depth) {
                    if (ptr.empty()) return;
                    LitOcc o;
                    o.seq = seq++; o.func = func; o.form = form; o.wlen = wlen; o.depth = depth;
                    occ[ptr].push_back(o);
                }

                // 条目确定到达证明：同函数深度 0 字面写在 pos 前存在、且其后到 pos 前无杀手——
                // 全局格的调用（finishUserCall 整清；局部格调用保留）与写该格的先行循环（出口 restoreDropChanged 丢弃）。
                // 祖先循环 thenHi > pos 不算杀手。命中则头前/汇合点条目必在（mergeIf/mergeSwitch 对合格格保条目）。
                bool entryGuaranteed(const std::string& ptr, int func, int pos) {
                    const auto oit = occ.find(ptr);
                    if (oit == occ.end()) return false;
                    int best = -1;
                    for (const LitOcc& o : oit->second)
                        if (o.form == 0 && o.depth == 0 && o.func == func && o.seq < pos && o.seq > best) best = o.seq;
                    if (best < 0) return false;
                    if (!ptr.empty() && ptr[0] == '@')
                        for (int cs : callSeqs) if (cs > best && cs < pos) return false;
                    for (const LitWhileInfo& w : whiles)
                        if (w.isRange && pos >= w.thenLo && pos <= w.thenHi) return false;  // range 体入口整清条目，确定到达不跨界
                    for (const LitWhileInfo& w : whiles) {
                        if (w.thenHi <= best || w.thenHi >= pos) continue;
                        for (const LitOcc& o : oit->second)
                            if (o.form == 0 && o.seq > best && o.seq >= w.thenLo && o.seq <= w.thenHi) return false;
                    }
                    return true;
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
                            callSeqs.push_back(seq++);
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
                        // 性能纪律：导入绑定只写源格本身（cellName/cellScope 第二遍已回填）——按普通格路解析并记账，
                        // 不得为一个导入绑定放弃整表资格；源格身份解析不出（binding 未定/cellName 空）是唯一放弃来源
                        if (vs.form == VarForm::ImportBind) {
                            if (vs.binding == VarBinding::Unresolved || vs.cellName.empty()) unresolved = true;
                            else {
                                const std::string nm = vs.cellName;
                                tp = LiteralEmitter(em).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
                                if (tp.empty()) unresolved = true;
                            }
                        }
                        else if (vs.form == VarForm::ExternDecl) { /* 不写 */ }
                        else if (isLocalish(vs.binding)) tp = em.ptrOfLocalish(vs.ownerFunc, vs.slot);
                        else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                 vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                            tp = LiteralEmitter(em).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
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
                            ii.func = func;
                            if (st.initBegin >= 0) walkStmtList(st.initBegin, st.initEnd, depth + 1);
                            ii.condLo = seq;
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            ii.condHi = seq - 1;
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
                            wi.func = func;
                            wi.isRange = st.rangeEnds.size() >= 2 && !st.rangeDirs.empty();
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
                        case StmtKind::BindStmt: {
                            // 性能纪律：delete/bind 只写被指名的那一格——按目标名定位声明格记写形态；
                            // 整文件放弃不是可用做法（定位不到＝目标名字段未回填，才是唯一放弃来源）
                            const std::string& nm = st.kind == StmtKind::DeleteStmt ? st.deleteName : st.bindName;
                            std::string tp;
                            for (const VarStmt& vs : em.pf->variables) {
                                if (vs.name != nm) continue;
                                if (isLocalish(vs.binding)) tp = em.ptrOfLocalish(vs.ownerFunc, vs.slot);
                                else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                         vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                                    const std::string cn = !vs.cellName.empty() ? vs.cellName : vs.name;
                                    tp = LiteralEmitter(em).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, cn, vs.enclosingFunc);
                                }
                                if (!tp.empty()) break;
                            }
                            if (tp.empty()) unresolved = true;
                            else noteExpr(tp, func, 2, -1, depth);
                            return;
                        }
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

        bool LiteralEmitter::litEligible(const std::string& ptr) {
            if (!em_.pf || ptr.empty()) return false;
            if (em_.litEligByPf.find(em_.pf) == em_.litEligByPf.end()) litComputeEligible();
            const auto it = em_.litEligByPf.find(em_.pf);
            return it != em_.litEligByPf.end() && it->second.count(ptr) > 0;
        }

        void LiteralEmitter::litComputeEligible() {
            std::unordered_set<std::string> result;
            em_.litEligByPf[em_.pf] = result;  // 先占位防重入（扫描中 addrOfName/infoForPtr 不发射，仅作保险）
            if (!em_.pf) return;
            KindsEmitter(em_).computeKinds();
            LitScan sc{em_};
            const int n = (int)em_.pf->stmts.size();
            {   // 文件级变量初值不在 stmts 表（rpInit 按变量表逐条发射）：未与语句登记关联的变量先行补记一次写形态
                std::unordered_set<int> linked;
                for (const Stmt& st2 : em_.pf->stmts)
                    if ((st2.kind == StmtKind::VarDeclStmt || st2.kind == StmtKind::UniqueStmt) && st2.varIndex >= 0)
                        linked.insert(st2.varIndex);
                for (int vi2 = 0; vi2 < (int)em_.pf->variables.size(); ++vi2)
                    if (!linked.count(vi2))
                        sc.walkVarDecl(vi2, em_.pf->variables[(size_t)vi2].enclosingFunc, 0, false);
            }
            for (int si = 0; si < n;) {
                sc.walkStmt(si, 0);
                const int ne = stmtSpanEnd(em_.pf->stmts, si);
                si = ne > si ? ne : si + 1;
            }
            if (sc.unresolved) return;
            for (const auto& kv : sc.occ) {
                const std::string& ptr = kv.first;
                const std::vector<LitOcc>& v = kv.second;
                const CellInfo ci = StoreEmitter(em_).infoForPtr(ptr);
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
                {   // 函数内写 → 他处（顶层/别的函数）禁合格读点：被调方惰性直写不落缓冲，调用方条目被整清后读缓冲必陈旧
                    int writeFunc = -2;
                    for (const LitOcc& o : v) if (o.form == 0 && o.func >= 0) writeFunc = o.func;
                    if (writeFunc >= 0) {
                        for (const LitOcc& o : v)
                            if (o.form == 1 && o.func != writeFunc) { ok = false; break; }
                        if (!ok) continue;
                    }
                }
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
                    if (wThen && !wElse) {
                        // 单支写放行：条目确定到达 then 入口（汇合时 mergeIf 以头前条目为 else 侧建 phi）；
                        // 全局格另须条件无调用（条件调用在 then 前整清全局条目、汇合侧条目缺位）
                        bool condCall = false;
                        for (int cs : sc.callSeqs)
                            if (cs >= ii.condLo && cs <= ii.condHi) { condCall = true; break; }
                        if (!sc.entryGuaranteed(ptr, ii.func, ii.thenLo) || (!ptr.empty() && ptr[0] == '@' && condCall)) { ok = false; break; }
                    }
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
                    const bool g = !w.isRange && sc.entryGuaranteed(ptr, w.func, w.condLo);  // 条目确定到达环头
                    for (const LitOcc& o : v)
                        if (!g && o.seq >= w.condLo && o.seq <= w.condHi) { ok = false; break; }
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
                            const bool inCondG = g && o.seq >= w.condLo && o.seq <= w.condHi;  // 条件读已由 g 门放行，不算环外读
                            if (!inThen && !inCondG && o.form == 1) { ok = false; break; }
                            if (inThen && (!firstIn || o.seq < firstIn->seq)) firstIn = &o;
                        }
                        if (!ok || (!g && (!firstIn || firstIn->form != 0))) ok = false;
                    } else if (!g) {
                        for (const LitOcc& o : v)
                            if (o.form == 1 && o.seq >= w.thenLo && o.seq <= w.thenHi) { ok = false; break; }
                    }
                }
                if (!ok) continue;
                result.insert(ptr);
            }
            em_.litEligByPf[em_.pf] = result;
        }

    }  // namespace detail
}  // namespace rp::cli
