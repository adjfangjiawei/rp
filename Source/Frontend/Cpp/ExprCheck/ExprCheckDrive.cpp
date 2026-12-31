#include "ExprCheckCtx.h"

#include <algorithm>
#include <iostream>
#include <map>

namespace rp::modules {
    namespace exprcheck {

        // 顶层/函数体根枚举：未被任何区间覆盖的语句 + 未被语句拥有的变量记录，按位置交错（原 checkExpressions 内联段）。
        ExprCheckCtx::RootEvents ExprCheckCtx::buildRootEvents() {
        RootEvents rootEvents(filePaths_.size());
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            ParsedFile& pf2 = pfOf(fid2);
            const int nf2 = (int)pf2.functions.size();
            rootEvents[(size_t)fid2].resize((size_t)nf2 + 1);  // 下标 0=顶层，fi+1=函数 fi
            const int ns2 = (int)pf2.stmts.size();
            std::vector<int> coveredBy((size_t)ns2, -2);
            const auto markRange2 = [&](int enc, int b, int e2) {
                if (b < 0) return;
                for (int i = b; i < e2 && i < ns2; ++i) coveredBy[(size_t)i] = enc;
            };
            for (int i = 0; i < ns2; ++i) {
                const Stmt& s2 = pf2.stmts[(size_t)i];
                const int enc = clsOf(s2.enclosingFunc);
                markRange2(enc, s2.initBegin, s2.initEnd);
                markRange2(enc, s2.thenBegin, s2.thenEnd);
                markRange2(enc, s2.elseBegin, s2.elseEnd);
                for (const auto& c : s2.cases) markRange2(enc, c.begin, c.end);
            }
            std::vector<std::vector<int>> stmtsByClass((size_t)nf2 + 1), varsByClass((size_t)nf2 + 1);
            for (int i = 0; i < ns2; ++i) {
                const int enc = clsOf(pf2.stmts[(size_t)i].enclosingFunc);
                if (enc + 1 <= nf2) stmtsByClass[(size_t)enc + 1].push_back(i);
            }
            for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                const int enc = clsOf(pf2.variables[(size_t)vi].enclosingFunc);
                if (enc + 1 <= nf2) varsByClass[(size_t)enc + 1].push_back(vi);
            }
            for (int cls = 0; cls <= nf2; ++cls) {
                const int funcIdx = cls - 1;
                int bodyB = -1, bodyE = -1;
                if (funcIdx >= 0) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)funcIdx];
                    if (fn2.bodyBegin >= 0) { bodyB = fn2.bodyBegin; bodyE = fn2.bodyEnd; }
                }
                std::unordered_set<int> owned;
                std::vector<RootEvent> evs;
                for (const int i : stmtsByClass[(size_t)cls]) {
                    const Stmt& s2 = pf2.stmts[(size_t)i];
                    if (funcIdx >= 0 && (i < bodyB || i >= bodyE)) continue;
                    if (coveredBy[(size_t)i] == funcIdx) {
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            owned.insert(s2.varIndex);
                    } else if (s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) {
                        evs.push_back({s2.location.line, s2.location.col, 1, i});
                    }
                }
                for (const int vi : varsByClass[(size_t)cls])
                    if (!owned.count(vi)) {
                        const VarStmt& vs = pf2.variables[(size_t)vi];
                        evs.push_back({vs.location.line, vs.location.col, 0, vi});
                    }
                std::sort(evs.begin(), evs.end(), [](const RootEvent& a, const RootEvent& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.rank != b.rank ? a.rank < b.rank : a.idx < b.idx;
                });
                rootEvents[(size_t)fid2][(size_t)cls] = std::move(evs);
            }
        }
            return rootEvents;
        }

        void ExprCheckCtx::collectHeapKeys() {
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            const ParsedFile& pf2 = pfOf(fid2);
            for (const VarStmt& vs : pf2.variables)
                // weak 赋值声明只是别名到目标格，不给目标格定义堆属性（目标格自身声明说了算）；weak *p; 空声明仍是自己的堆格。
                if (vs.heap && !(vs.weak && vs.form == VarForm::Assign)) {
                    const std::string k = keyOfVarLhs(vs, fid2);
                    if (!k.empty()) {
                        heapKeysByFile[(size_t)fid2].insert(k);
                        allHeapKeys.insert(k);
                    }
                }
        }
        }

        void ExprCheckCtx::buildParamIntOrder() {
            // 参数键按调用图遍历序排列（入口先行、被调跟随）：链式值流一扫传播到底，
            // 与函数定义书写序无关；环上照常多扫。未达函数缀于其后（事实恒空，无所谓）。
            paramIntOrder.clear();
            paramIntOrderBuilt = true;
            std::set<std::pair<int, int>> visited;
            const auto emitFunc = [&](int fid, int fi) {
                if (fid < 0 || fid >= (int)filePaths_.size()) return;
                const ParsedFile& pf = pfOf(fid);
                if (fi < 0 || fi >= (int)pf.functions.size()) return;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    if (!fn.params[(size_t)pi].output)
                        paramIntOrder.emplace_back(fid, fi, pi);
            };
            const std::function<void(int, int)> visit = [&](int fid, int fi) {
                if (!visited.insert({fid, fi}).second) return;
                emitFunc(fid, fi);
                if (fid < 0 || fid >= (int)filePaths_.size()) return;
                const ParsedFile& pf = pfOf(fid);
                for (const Expr& ce : pf.exprs) {
                    if (ce.kind != ExprKind::Call || ce.encFunc != fi || ce.callSite < 0 ||
                        ce.callSite >= (int)pf.calls.size()) continue;
                    const CallSite& cs = pf.calls[(size_t)ce.callSite];
                    if (cs.targetFunc >= 0 && cs.targetFile >= 0) visit(cs.targetFile, cs.targetFunc);
                    for (const auto& cand : cs.viaFuncCands) visit(cand.first, cand.second);
                }
            };
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& pf = pfOf(fid);
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
                    if (pf.functions[(size_t)fi].exported) visit(fid, fi);
                for (const Expr& ce : pf.exprs) {
                    if (ce.kind != ExprKind::Call || ce.encFunc >= 0 || ce.callSite < 0 ||
                        ce.callSite >= (int)pf.calls.size()) continue;
                    const CallSite& cs = pf.calls[(size_t)ce.callSite];
                    if (cs.targetFunc >= 0 && cs.targetFile >= 0) visit(cs.targetFile, cs.targetFunc);
                    for (const auto& cand : cs.viaFuncCands) visit(cand.first, cand.second);
                }
            }
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& pf = pfOf(fid);
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
                    if (!visited.count({fid, fi})) emitFunc(fid, fi);
            }
        }

        bool ExprCheckCtx::updateParamIntFacts(bool lastRound) {
            // 整型参数上界跨轮不动点：每轮按拓扑序多扫重算全部参数候选（存活调用点口径），
            // 部分最大值单调上升、全已知后稳定；如递归字面量 q(3)→q(n-1) 数轮内收敛到值域上界，
            // 长链 f0→…→f99 一轮内传完全程。扫数有界（64）：无守卫发散链（q(n+1) 自传）扫满不稳，
            // 末轮（lastRound）冻结为不可知（⊤），不以部分最大值放行——预算封顶拒绝无界分析。
            if (!paramIntOrderBuilt) buildParamIntOrder();
            bool anyChanged = false;
            std::set<std::tuple<int, int, int>> divergent;
            for (int sweep = 0; sweep < 64; ++sweep) {
                bool sweepChanged = false;
                divergent.clear();
                for (const auto& key : paramIntOrder) {
                    const int fid = std::get<0>(key), fi = std::get<1>(key), pi = std::get<2>(key);
                    const PerfParamFacts f = collectParamFacts(fid, fi, pi);
                    ParamIntFact cand{f.argIntMaxPart, f.argIntAllKnown};
                    const auto it = paramIntCache.find(key);
                    if (it != paramIntCache.end() && it->second.maxPart == cand.maxPart &&
                        it->second.allKnown == cand.allKnown) continue;
                    paramIntCache[key] = cand;
                    sweepChanged = true;
                    anyChanged = true;
                    divergent.insert(key);
                }
                if (!sweepChanged) { divergent.clear(); break; }
            }
            if (lastRound)
                for (const auto& key : divergent) {
                    const auto it = paramIntCache.find(key);
                    if (it != paramIntCache.end()) it->second.allKnown = false;
                }
            return anyChanged;
        }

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
                const auto paramKeyOfIdx = [&](int idx) -> std::optional<std::tuple<int, int, int>> {
                    if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
                    const Expr& x = pf.exprs[(size_t)idx];
                    if (x.kind != ExprKind::Name || x.bindKind != VarBinding::Param || x.bindParam < 0)
                        return std::nullopt;
                    const int ow = x.bindOwnerFunc >= 0 ? x.bindOwnerFunc : x.encFunc;
                    if (ow < 0) return std::nullopt;
                    return std::make_tuple(fid, ow, x.bindParam);
                };
                const auto constIntOfIdx = [&](int idx) -> std::optional<long long> {
                    if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
                    const Expr& x = pf.exprs[(size_t)idx];
                    if (x.kind != ExprKind::Literal || x.basicKind != BasicKind::Int) return std::nullopt;
                    try {
                        const long long v = std::stoll(x.intText);
                        if (v > MAG || v < -MAG) return std::nullopt;
                        return v;
                    } catch (...) { return std::nullopt; }
                };
                const std::function<void(int, CmpOp, int, bool, std::vector<GuardBound>&)> cmpFacts =
                    [&](int lhs, CmpOp cmp, int rhs, bool pol, std::vector<GuardBound>& out) {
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
                    };
                const std::function<std::vector<GuardBound>(int, bool)> factsOf =
                    [&](int idx, bool pol) -> std::vector<GuardBound> {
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
                };
                // 参数写失效：从表达式树收集被写的参数键并抹除其守卫界
                const auto rootParamKey = [&](int idx) -> std::optional<std::tuple<int, int, int>> {
                    int guard = 0, r = idx;
                    while (r >= 0 && r < (int)pf.exprs.size() && ++guard <= 64) {
                        const Expr& x = pf.exprs[(size_t)r];
                        if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { r = x.a; continue; }
                        break;
                    }
                    return paramKeyOfIdx(r);
                };
                // 表达式树标记（按当前界）与写收集（本语句生效后失效）
                const auto markTree = [&](int root, const std::vector<GuardBound>& facts) {
                    if (facts.empty() || root < 0 || root >= (int)pf.exprs.size()) return;
                    std::vector<int> stack{root};
                    std::set<int> seen;
                    while (!stack.empty()) {
                        const int cur = stack.back(); stack.pop_back();
                        if (cur < 0 || cur >= (int)pf.exprs.size() || !seen.insert(cur).second) continue;
                        guardByExpr[{fid, cur}] = facts;
                        const Expr& x = pf.exprs[(size_t)cur];
                        if (x.a >= 0) stack.push_back(x.a);
                        if (x.b >= 0) stack.push_back(x.b);
                        for (const int ai : x.args) stack.push_back(ai);
                    }
                };
                const auto applyWrites = [&](int root, std::vector<GuardBound>& facts) {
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
                            if (tn >= 0 && tf >= 0 && tf < (int)filePaths_.size()) {
                                const FunctionDecl& tfn = pfOf(tf).functions[(size_t)tn];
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
                };
                const std::function<void(int, int, int, std::vector<GuardBound>&)> walkRange =
                    [&](int begin, int end, int encFunc, std::vector<GuardBound>& facts) {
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
                    };
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.bodyBegin < 0) continue;
                    std::vector<GuardBound> facts;
                    walkRange(fn.bodyBegin, fn.bodyEnd, fi, facts);
                }
            }
        }

        void ExprCheckCtx::runCheckIterations(const RootEvents& rootEvents) {
            collectGuardClamps();  // 调用点守卫界（值集截断）：迭代开始前预计算一次（纯语法结构）
            const auto walkMixed = [&](ParsedFile& pf, int funcIdx, int bodyB, int bodyE, TypeEnv& env, const WalkCtx& ctx) {
                (void)bodyB; (void)bodyE;  // 根表已按驱动口径预计算
                for (const RootEvent& ev : rootEvents[(size_t)ctx.fid][(size_t)funcIdx + 1]) {
                    if (ev.rank == 0) checkVarStmt(pf, pf.variables[(size_t)ev.idx], env, ctx.fid);
                    else checkStmtOne(pf, ev.idx, env, ctx);
                }
            };
        // ---- 驱动：整体迭代到参数类型集不动点（错误在任一迭代触发）----
        // 全局格类型集也参与收敛：函数体后写的格可能在下一轮才被别处读到并报错（02 篇真全局并集）。
        const auto walkAll = [&]() {
            const size_t membersBefore = envMemberTotal(gEnv);
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                {   // 文件顶层
                    TypeEnv env; env.base = &gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    walkMixed(pf, -1, -1, -1, env, WalkCtx{fid, -1});
                    mergeEnvInto(gEnv, env, true);
                }
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    TypeEnv env; env.base = &gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        env[key] = parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
                        const ParSeqFact& pfct = parSeqs[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pfct.seen && !pfct.dead && pfct.v) env.seqs[key] = *pfct.v;
                        const ParIntFact& pict = parInts[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pict.seen && !pict.dead && pict.v) env.ints[key] = *pict.v;
                        const ParElemFact& pef = parElems[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pef.seen && !pef.dead && !pef.v.empty()) env.elemSeqs[key] = pef.v;
                    }
                    const WalkCtx ctx{fid, fi};
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const FuncParam& pm = fn.params[(size_t)pi];
                        if (pm.defaultExpr >= 0) {
                            const TypeSet ds = checkExpr(pf, pm.defaultExpr, env, fid, true);
                            if (setUnionInto(parTypes[(size_t)fid][(size_t)fi][(size_t)pi], ds)) changed = true;
                            joinSeqFact(parSeqs[(size_t)fid][(size_t)fi][(size_t)pi],
                                        knownSeqOfExpr(pf, pm.defaultExpr, env, fid));
                            joinIntFact(parInts[(size_t)fid][(size_t)fi][(size_t)pi],
                                        knownIntOfExpr(pf, pm.defaultExpr, env, fid));
                            joinElemFact(parElems[(size_t)fid][(size_t)fi][(size_t)pi],
                                         elemSeqsOfExpr(pf, pm.defaultExpr, env, fid));
                            const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                            env[key] = parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
                        }
                    }
                    if (fn.bodyBegin >= 0)
                        walkMixed(pf, fi, fn.bodyBegin, fn.bodyEnd, env, ctx);
                    else
                        walkMixed(pf, fi, -1, -1, env, ctx);
                    {
                        size_t oi2 = 0;
                        for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                            if (!fn.params[pi].output) continue;
                            const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                            // 返回事实是派生量：参数事实未就绪轮的空序列不是观测（记下会使
                            // 后续真值 join 判死，顺序相关的假死）——事实未见时只收确定序列；
                            // 已见后空观测仍按常规模判死（种子死亡防陈旧）。
                            {
                                ParSeqFact& rf = retSeqs[(size_t)fid][(size_t)fi];
                                const std::optional<KnownSeq> rsk = chainSeq(env, key);
                                if (rf.seen || rsk) joinSeqFact(rf, rsk);
                            }
                            if (oi2 < retElems[(size_t)fid][(size_t)fi].size()) {
                                ParSeqFact& rf = retElems[(size_t)fid][(size_t)fi][(size_t)oi2];
                                const std::optional<KnownSeq> rsk = chainSeq(env, key);
                                if (rf.seen || rsk) joinSeqFact(rf, rsk);
                            }
                            ++oi2;
                        }
                    }
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        if (!fn.params[(size_t)pi].output) continue;
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        if (setUnionInto(parTypes[(size_t)fid][(size_t)fi][(size_t)pi], envGet(env, key))) changed = true;
                    }
                    mergeEnvInto(gEnv, env, true);
                }
            }
            if (envMemberTotal(gEnv) > membersBefore) changed = true;
        };
        for (int iter = 0; iter < 10; ++iter) {
            pendingLenErr.reset();
            paramPlanCache.clear();
            paramPlanBusy.clear();
            changed = false;
            walkAll();
            if (updateParamIntFacts(iter == 9)) changed = true;
            if (!changed) break;
        }
        // 整型参数上界冻结：未全部已知的参数回不可知，再走一轮使长度错误按冻结事实判定
        paramIntFrozen = true;
        pendingLenErr.reset();
        paramPlanCache.clear();
        paramPlanBusy.clear();
        walkAll();
        }

        void ExprCheckCtx::scanUnsafeWarnings() {
        // ---- unsafe 警告扫描（第 8 / 34 篇）：不动点后只跑一次，警告上 stderr 不中断编译 ----
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            ParsedFile& pf = pfOf(fid);
            auto warnAt = [&](const Location& loc, const std::string& msg) {
                const std::string f = !loc.file.empty() ? loc.file : pf.path.string();
                std::cerr << f << ':' << loc.line << ':' << loc.col << ": 警告: " << msg << '\n';
            };
            const int nf = (int)pf.functions.size();
            // 每函数被 delete 的参数下标集（按参数总序），供跨函数释放判定
            std::vector<std::unordered_set<int>> fnDeletedParamIdx((size_t)nf);
            std::map<std::string, std::vector<int>> fnIdxByName;
            for (int fi = 0; fi < nf; ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                fnIdxByName[fn.name].push_back(fi);
                std::unordered_map<std::string, int> paramIdx;
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) paramIdx[fn.params[(size_t)pi].name] = pi;
                if (fn.bodyBegin < 0) continue;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                    const Stmt& st = pf.stmts[(size_t)si];
                    if (st.kind != StmtKind::DeleteStmt) continue;
                    const auto it = paramIdx.find(st.deleteName);
                    if (it != paramIdx.end()) fnDeletedParamIdx[(size_t)fi].insert(it->second);
                }
            }
            // unsafe 名单与逐类变量索引预计算一次（原 unsafeNamesOf 与泄漏扫描每函数全变量表扫一遍，O(F·V)）
            std::vector<std::unordered_set<std::string>> unsafeByEnc((size_t)nf + 1);
            std::vector<std::vector<int>> varIdxsByEnc((size_t)nf + 1);
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& v = pf.variables[(size_t)vi];
                if (v.enclosingFunc < -1 || v.enclosingFunc >= nf) continue;
                varIdxsByEnc[(size_t)v.enclosingFunc + 1].push_back(vi);
                if (v.unsafe) unsafeByEnc[(size_t)v.enclosingFunc + 1].insert(v.name);
            }
            // 顺序扫描：释放后使用 / 重复释放 / 跨函数释放后在本层续用
            const auto& unsafeNamesOf = [&](int enc) -> const std::unordered_set<std::string>& {
                return unsafeByEnc[(size_t)enc + 1];
            };
            auto scanStmts = [&](int enc, const std::vector<int>& stmtIdxs) {
                std::unordered_set<std::string> dead, warned, everDeleted;
                const std::unordered_set<std::string>& unsafeNames = unsafeNamesOf(enc);
                std::function<void(int)> walkExpr = [&](int ei) {
                    if (ei < 0 || ei >= (int)pf.exprs.size()) return;
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind == ExprKind::Assign) {
                        walkExpr(e.b);
                        if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                            const Expr& t = pf.exprs[(size_t)e.a];
                            if (t.kind == ExprKind::Name && !t.parts.empty()) dead.erase(t.parts[0]);
                        }
                        return;
                    }
                    if (e.kind == ExprKind::Name && !e.parts.empty()) {
                        const std::string& nm = e.parts[0];
                        if (dead.count(nm) && !warned.count(nm)) {
                            warned.insert(nm);
                            warnAt(e.location, "变量「" + nm + "」已 delete 后又被使用：旧指针已释放，读到的是 none，继续使用可能访问失效内存");
                        }
                        return;
                    }
                    if (e.kind == ExprKind::Call && !e.parts.empty()) {
                        const auto fit = fnIdxByName.find(e.parts.back());
                        if (fit != fnIdxByName.end()) {
                            for (int cfi : fit->second) {
                                if (fnDeletedParamIdx[(size_t)cfi].empty()) continue;
                                const FunctionDecl& cfn = pf.functions[(size_t)cfi];
                                int ordinal = -1;
                                for (int pi = 0; pi < (int)cfn.params.size(); ++pi) {
                                    if (cfn.params[(size_t)pi].output) continue;
                                    ++ordinal;
                                    if (!fnDeletedParamIdx[(size_t)cfi].count(pi)) continue;
                                    if (ordinal >= (int)e.args.size()) continue;
                                    const int ai = e.args[(size_t)ordinal];
                                    if (ai < 0 || ai >= (int)pf.exprs.size()) continue;
                                    const Expr& ae = pf.exprs[(size_t)ai];
                                    if (ae.kind == ExprKind::Name && !ae.parts.empty() && unsafeNames.count(ae.parts[0])) {
                                        warnAt(ae.location, "unsafe 变量「" + ae.parts[0] + "」传入「" + cfn.name + "」后在函数内被 delete，调用后不可再使用");
                                        dead.insert(ae.parts[0]);
                                        everDeleted.insert(ae.parts[0]);
                                    }
                                }
                            }
                        }
                    }
                    walkExpr(e.a);
                    walkExpr(e.b);
                    for (int c : e.args) walkExpr(c);
                };
                // 顶层变量记录不在 stmts 中：按位置合并进扫描序（再赋值清除 dead 集）
                std::vector<const VarStmt*> topVars;
                if (enc < 0)
                    for (const VarStmt& v : pf.variables)
                        if (v.enclosingFunc < 0) topVars.push_back(&v);
                size_t varPtr = 0;
                auto flushVars = [&](const Location* upto) {
                    while (varPtr < topVars.size() &&
                           (!upto || std::tie(topVars[varPtr]->location.line, topVars[varPtr]->location.col) <
                                     std::tie(upto->line, upto->col))) {
                        const VarStmt& v = *topVars[varPtr++];
                        if (v.exprIndex >= 0) walkExpr(v.exprIndex);
                        dead.erase(v.name);
                    }
                };
                for (int si : stmtIdxs) {
                    const Stmt& st = pf.stmts[(size_t)si];
                    flushVars(&st.location);
                    if (st.kind == StmtKind::DeleteStmt) {
                        if (dead.count(st.deleteName))
                            warnAt(st.location, "重复 delete「" + st.deleteName + "」：指针已释放，再次释放是未定义行为");
                        dead.insert(st.deleteName);
                        everDeleted.insert(st.deleteName);
                        continue;
                    }
                    if (st.varIndex >= 0 && st.varIndex < (int)pf.variables.size()) {
                        const VarStmt& v = pf.variables[(size_t)st.varIndex];
                        if (v.exprIndex >= 0) walkExpr(v.exprIndex);
                        dead.erase(v.name);
                        continue;
                    }
                    if (st.expr >= 0) walkExpr(st.expr);
                    if (st.cond >= 0) walkExpr(st.cond);
                }
                flushVars(nullptr);
                // 泄漏：从未被 delete 的 unsafe 变量（直删与被调函数释放都算已释放；
                // delete 后再赋值不清除账目，按名字近似）
                for (const int vi : varIdxsByEnc[(size_t)enc + 1]) {
                    const VarStmt& v = pf.variables[(size_t)vi];
                    if (v.unsafe && !everDeleted.count(v.name))
                        warnAt(v.location, "unsafe 变量「" + v.name + "」没有被 delete，作用域结束时泄漏（建议加 delete " + v.name + "，或去掉 unsafe）");
                }
            };
            {
                std::vector<int> topIdxs;
                for (int si = 0; si < (int)pf.stmts.size(); ++si)
                    if (pf.stmts[(size_t)si].enclosingFunc < 0) topIdxs.push_back(si);
                scanStmts(-1, topIdxs);
            }
            for (int fi = 0; fi < nf; ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.bodyBegin < 0) continue;
                std::vector<int> idxs;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) idxs.push_back(si);
                scanStmts(fi, idxs);
            }
        }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
