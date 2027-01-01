#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {



        void ExprCheckCtx::applyDeadWrites() {
            // 死写消除：写入后在任何读取之前被无条件覆写（直写或经 address 别名写）
            // 的写单位整条标死（语句标 dead、顶层变量置 addrDeadInit 并标其表达式 dead）。
            // 别名格先归一到目标格键；调用（白名单纯调用外）、循环、switch 一律保守
            // 设障；条件写、循环体跨迭代的写只按体内自杀标定。候选死写须再过可丢弃
            // 判定（RHS 无非纯调用；random 调用仅当全文件无存活 random 时可丢）才标记。
            // 标死之后再做读穿重绑：某格全部存活写只剩同一字符串字面量一枚、其余写
            // 皆已死且无逃逸/屏障触碰时，组内变量記錄改绑字面量池格（等价单写直绑）。
            const RootEvents rootEventsAll = buildRootEvents();
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                const int NS = (int)pf.stmts.size(), NE = (int)pf.exprs.size(), NV = (int)pf.variables.size();
                if (!NS && !NV) continue;
                // 别名映射：addrBind 绑定名键 -> 目标格键（变量记录的格名通常已统一，
                // 此处仅兜底 addrTargetExpr 未展开到同格键的情形）
                std::map<std::string, std::string> aliasT;
                for (const VarStmt& vs : pf.variables) {
                    if (!vs.addrBind || vs.addrTargetExpr < 0 || vs.addrTargetExpr >= NE) continue;
                    const Expr& te = pf.exprs[(size_t)vs.addrTargetExpr];
                    std::string tk;
                    if (te.kind == ExprKind::Name || te.kind == ExprKind::DotIndex) tk = keyOfExpr(te, fid);
                    else if (te.kind == ExprKind::Call && te.parts.size() == 1 && te.parts[0] == "getaddress" && te.args.size() == 1)
                        tk = deadRootKeyOf(pf, fid, te.args[0]);
                    else continue;
                    const std::string ak = keyOfVarLhs(vs, fid);
                    if (!ak.empty() && !tk.empty() && ak != tk) aliasT[ak] = tk;
                }
                // 写单位编码：语句单位 = 语句下标 si；变量单位 = NS + 变量下标 vi
                //（顶层未拥有变量记录没有语句行，发射侧靠 addrDeadInit 跳过）
                std::vector<int> varStmtIdx((size_t)NV, -1);
                for (int si = 0; si < NS; ++si) {
                    const Stmt& s = pf.stmts[(size_t)si];
                    if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0 && s.varIndex < NV)
                        varStmtIdx[(size_t)s.varIndex] = si;
                }
                std::set<std::string> taintedKeys = deadTaintedKeys(pf, fid, varStmtIdx, aliasT);
                using Pending = std::map<std::string, std::vector<int>>;
                struct BlockRes { std::set<std::string> defWritten; std::set<std::string> readPending; std::set<int> readUnits; };
                std::set<int> cand;
                const auto applyReads = [&](const DeadScan& sc, Pending& pend, BlockRes& res) {
                    for (const std::string& k : sc.reads) {
                        auto it = pend.find(k);
                        if (it != pend.end()) {
                            // 被读过的写单位永不得标死（分支汇合时须从合并 pending 中剔除）
                            for (int w : it->second) res.readUnits.insert(w);
                            res.readPending.insert(k);
                            pend.erase(it);
                        }
                    }
                    if (sc.barrier) {
                        for (const auto& kv : pend) {
                            res.readPending.insert(kv.first);
                            for (int w : kv.second) res.readUnits.insert(w);
                        }
                        pend.clear();
                    }
                };
                const auto applyWrite = [&](const std::string& k, int unit, Pending& pend, BlockRes& res) {
                    if (k.empty()) return;
                    if (taintedKeys.count(k)) {
                        auto it = pend.find(k);
                        if (it != pend.end()) {
                            for (int w : it->second) res.readUnits.insert(w);
                            res.readPending.insert(k);
                            pend.erase(it);
                        }
                        res.defWritten.insert(k);
                        return;
                    }
                    auto it = pend.find(k);
                    if (it != pend.end()) { for (int w : it->second) cand.insert(w); it->second.clear(); }
                    pend[k].push_back(unit);
                    res.defWritten.insert(k);
                };
                const auto processVar = [&](int vi, int unit, Pending& pend, BlockRes& res) {
                    if (vi < 0 || vi >= NV) return;
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    const bool aliasBind = vs.addrBind && vs.addrAliased;
                    DeadScan sc;
                    if (vs.valueKind == VarValueKind::Expr) {
                        sc = deadScanExpr(pf, fid, vs.exprIndex, aliasT);
                    } else if (vs.valueKind == VarValueKind::Ref) {
                        const std::string rk = deadNormKey(aliasT, keyOfVarValue(vs, fid));
                        if (!rk.empty()) sc.reads.insert(rk);
                    }
                    applyReads(sc, pend, res);
                    if (!aliasBind && vs.form != VarForm::ExternDecl && vs.form != VarForm::ImportBind) {
                        applyWrite(deadNormKey(aliasT, keyOfVarLhs(vs, fid)), unit, pend, res);
                    }
                    for (const std::string& k : sc.writes) applyWrite(k, unit, pend, res);
                };
                std::function<void(int, Pending&, BlockRes&)> processStmtTree;
                std::function<void(int, int, Pending&, BlockRes&)> processRange;
                processRange = [&](int b, int e2, Pending& pend, BlockRes& res) {
                    int i = b;
                    while (i >= 0 && i < e2 && i < NS) {
                        processStmtTree(i, pend, res);
                        const int nx = stmtSpanEnd(pf.stmts, i);
                        i = nx > i ? nx : i + 1;
                    }
                };
                processStmtTree = [&](int si, Pending& pend, BlockRes& res) {
                    if (si < 0 || si >= NS) return;
                    const Stmt& s = pf.stmts[(size_t)si];
                    if (s.dead) return;
                    switch (s.kind) {
                        case StmtKind::VarDeclStmt:
                        case StmtKind::UniqueStmt: {
                            processVar(s.varIndex, si, pend, res);
                            return;
                        }
                        case StmtKind::IfStmt: {
                            if (s.initBegin >= 0) processRange(s.initBegin, s.initEnd, pend, res);
                            if (s.cond >= 0) {
                                DeadScan sc = deadScanExpr(pf, fid, s.cond, aliasT);
                                if (!sc.writes.empty()) sc.barrier = true;  // 条件内赋值保守设障
                                applyReads(sc, pend, res);
                            }
                            Pending pendIn = pend;
                            Pending pendThen = pendIn;
                            BlockRes rThen;
                            processRange(s.thenBegin, s.thenEnd, pendThen, rThen);
                            const bool hasElse = s.elseBegin >= 0;
                            Pending pendElse = pendIn;
                            BlockRes rElse;
                            if (hasElse) processRange(s.elseBegin, s.elseEnd, pendElse, rElse);
                            if (hasElse) {
                                for (const std::string& k : rThen.defWritten) {
                                    if (!rElse.defWritten.count(k)) continue;
                                    if (rThen.readPending.count(k) || rElse.readPending.count(k)) continue;
                                    auto it = pendIn.find(k);
                                    if (it != pendIn.end())
                                        for (int w : it->second)
                                            if (!rThen.readUnits.count(w) && !rElse.readUnits.count(w)) cand.insert(w);
                                }
                                for (const std::string& k : rThen.defWritten)
                                    if (rElse.defWritten.count(k)) res.defWritten.insert(k);
                            }
                            res.readPending.insert(rThen.readPending.begin(), rThen.readPending.end());
                            res.readPending.insert(rElse.readPending.begin(), rElse.readPending.end());
                            res.readUnits.insert(rThen.readUnits.begin(), rThen.readUnits.end());
                            res.readUnits.insert(rElse.readUnits.begin(), rElse.readUnits.end());
                            Pending merged;
                            const Pending& pB = hasElse ? pendElse : pendIn;
                            const auto branchReadUnit = [&](int w) {
                                return rThen.readUnits.count(w) || rElse.readUnits.count(w);
                            };
                            for (const auto& kv : pendThen) {
                                std::set<int> uni;
                                for (int w : kv.second) if (!branchReadUnit(w)) uni.insert(w);
                                auto itB = pB.find(kv.first);
                                if (itB != pB.end())
                                    for (int w : itB->second) if (!branchReadUnit(w)) uni.insert(w);
                                if (!uni.empty()) merged[kv.first] = std::vector<int>(uni.begin(), uni.end());
                            }
                            for (const auto& kv : pB) {
                                if (merged.count(kv.first)) continue;
                                std::set<int> uni;
                                for (int w : kv.second) if (!branchReadUnit(w)) uni.insert(w);
                                if (!uni.empty()) merged[kv.first] = std::vector<int>(uni.begin(), uni.end());
                            }
                            pend = merged;
                            return;
                        }
                        case StmtKind::WhileStmt: {
                            if (s.initBegin >= 0) processRange(s.initBegin, s.initEnd, pend, res);
                            DeadScan sc;
                            if (s.cond >= 0) {
                                DeadScan c2 = deadScanExpr(pf, fid, s.cond, aliasT);
                                sc.reads.insert(c2.reads.begin(), c2.reads.end());
                                if (c2.barrier || !c2.writes.empty()) sc.barrier = true;
                            }
                            for (int re : s.rangeEnds) {
                                DeadScan c2 = deadScanExpr(pf, fid, re, aliasT);
                                sc.reads.insert(c2.reads.begin(), c2.reads.end());
                                if (c2.barrier) sc.barrier = true;
                            }
                            if (s.rangeVarExpr >= 0) sc.barrier = true;  // 范围变量每轮迭代写入
                            applyReads(sc, pend, res);
                            for (const auto& kv : pend) {
                                res.readPending.insert(kv.first);
                                for (int w : kv.second) res.readUnits.insert(w);  // 循环体内可能读到，保守记已读
                            }
                            pend.clear();
                            { Pending fresh; BlockRes dummy; processRange(s.thenBegin, s.thenEnd, fresh, dummy); }
                            return;
                        }
                        case StmtKind::SwitchStmt: {
                            DeadScan sc = deadScanExpr(pf, fid, s.expr, aliasT);
                            applyReads(sc, pend, res);
                            for (const auto& kv : pend) {
                                res.readPending.insert(kv.first);
                                for (int w : kv.second) res.readUnits.insert(w);  // 分支体内可能读到，保守记已读
                            }
                            pend.clear();
                            for (const SwitchCase& cs : s.cases) {
                                Pending fresh; BlockRes dummy;
                                processRange(cs.begin, cs.end, fresh, dummy);
                            }
                            return;
                        }
                        default: {
                            DeadScan sc;
                            if (s.expr >= 0) sc = deadScanExpr(pf, fid, s.expr, aliasT);
                            if (s.kind == StmtKind::DestructureStmt || s.kind == StmtKind::DeleteStmt ||
                                s.kind == StmtKind::BindStmt)
                                sc.barrier = true;
                            applyReads(sc, pend, res);
                            for (const std::string& k : sc.writes) applyWrite(k, si, pend, res);
                            return;
                        }
                    }
                };
                // 逐类事件序（顶层类 0、函数类 fi+1 各自独立 pending）
                if (fid < (int)rootEventsAll.size()) {
                    for (const auto& evs : rootEventsAll[(size_t)fid]) {
                        Pending pend;
                        BlockRes res;
                        for (const RootEvent& ev : evs) {
                            if (ev.rank == 0) processVar(ev.idx, NS + ev.idx, pend, res);
                            else processStmtTree(ev.idx, pend, res);
                        }
                    }
                }
                if (cand.empty()) continue;
                std::vector<std::vector<int>> unitExprs;
                std::map<int, int> exprUnit;
                if (!applyDeadWritesRefine(pf, cand, varStmtIdx, unitExprs, exprUnit)) continue;
                applyDeadWritesRebind(pf, fid, aliasT, varStmtIdx, unitExprs, exprUnit, taintedKeys);
            }
        }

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

        void ExprCheckCtx::applyDeadWritesRebind(ParsedFile& pf, int fid, const std::map<std::string, std::string>& aliasT, const std::vector<int>& varStmtIdx, const std::vector<std::vector<int>>& unitExprs, const std::map<int, int>& exprUnit, const std::set<std::string>& taintedKeys) {
            const int NS = (int)pf.stmts.size(), NE = (int)pf.exprs.size(), NV = (int)pf.variables.size();
            const int NU = NS + NV;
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
            // ---- 读穿重绑（死写消除之后）：格的存活写只剩同一字符串字面量一枚 ----
            const auto litTextOfVar = [&](const VarStmt& vs) -> std::string {
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) return vs.textValue;
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < NE) {
                    const Expr& re = pf.exprs[(size_t)vs.exprIndex];
                    if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return re.textValue;
                }
                return std::string();
            };
            const auto unitLive = [&](int unit) -> bool {
                if (unit < NS) return unit >= 0 && !pf.stmts[(size_t)unit].dead;
                const int vi = unit - NS;
                return vi >= 0 && vi < NV && !pf.variables[(size_t)vi].addrDeadInit;
            };
            struct WRec { int unit; std::string key; std::string text; bool fromAssign = false; };
            std::vector<WRec> wrecs;
            for (int si = 0; si < NS; ++si) {
                const Stmt& s = pf.stmts[(size_t)si];
                if (s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) {
                    if (s.varIndex < 0 || s.varIndex >= NV) continue;
                    const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                    if ((vs.addrBind && vs.addrAliased) || vs.form == VarForm::ExternDecl || vs.form == VarForm::ImportBind) continue;
                    wrecs.push_back({si, deadNormKey(aliasT, keyOfVarLhs(vs, fid)), litTextOfVar(vs)});
                } else {
                    for (int ei : unitExprs[(size_t)si]) {
                        const Expr& e = pf.exprs[(size_t)ei];
                        if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= NE) continue;
                        if (pf.exprs[(size_t)e.a].kind != ExprKind::Name) continue;
                        std::string tx;
                        if (e.b >= 0 && e.b < NE && pf.exprs[(size_t)e.b].kind == ExprKind::Literal &&
                            pf.exprs[(size_t)e.b].basicKind == BasicKind::String)
                            tx = pf.exprs[(size_t)e.b].textValue;
                        wrecs.push_back({si, deadNormKey(aliasT, keyOfExpr(pf.exprs[(size_t)e.a], fid)), tx, true});
                    }
                }
            }
            for (int vi = 0; vi < NV; ++vi) {
                if (varStmtIdx[(size_t)vi] >= 0) continue;
                const VarStmt& vs = pf.variables[(size_t)vi];
                if ((vs.addrBind && vs.addrAliased) || vs.form == VarForm::ExternDecl || vs.form == VarForm::ImportBind) continue;
                wrecs.push_back({NS + vi, deadNormKey(aliasT, keyOfVarLhs(vs, fid)), litTextOfVar(vs)});
            }
            const auto unitScan = [&](int unit) {
                DeadScan acc;
                std::vector<int> roots;
                if (unit < NS) {
                    const Stmt& s = pf.stmts[(size_t)unit];
                    if (s.expr >= 0) roots.push_back(s.expr);
                    if (s.cond >= 0) roots.push_back(s.cond);
                    for (int re : s.rangeEnds) roots.push_back(re);
                    if (s.varIndex >= 0 && s.varIndex < NV) {
                        const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                        if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) roots.push_back(vs.exprIndex);
                    }
                } else {
                    const int vi = unit - NS;
                    if (vi >= 0 && vi < NV && pf.variables[(size_t)vi].valueKind == VarValueKind::Expr)
                        roots.push_back(pf.variables[(size_t)vi].exprIndex);
                }
                for (int r : roots) {
                    DeadScan one = deadScanExpr(pf, fid, r, aliasT);
                    acc.reads.insert(one.reads.begin(), one.reads.end());
                    acc.writes.insert(one.writes.begin(), one.writes.end());
                    if (one.barrier) acc.barrier = true;
                }
                return acc;
            };
            const auto unitLoc = [&](int unit) {
                if (unit < NS) return pf.stmts[(size_t)unit].location;
                return pf.variables[(size_t)(unit - NS)].location;
            };
            std::vector<char> coveredStmts((size_t)NS, 0);
            for (const Stmt& s3 : pf.stmts) {
                const auto markCov = [&](int b, int e2) {
                    if (b < 0) return;
                    for (int j = b; j < e2 && j < NS; ++j) coveredStmts[(size_t)j] = 1;
                };
                markCov(s3.initBegin, s3.initEnd);
                markCov(s3.thenBegin, s3.thenEnd);
                markCov(s3.elseBegin, s3.elseEnd);
                for (const SwitchCase& cs3 : s3.cases) markCov(cs3.begin, cs3.end);
            }
            std::map<std::string, std::vector<WRec>> liveByKey, deadByKey;
            for (const WRec& r : wrecs) {
                if (r.key.empty()) continue;
                if (unitLive(r.unit)) liveByKey[r.key].push_back(r);
                else deadByKey[r.key].push_back(r);
            }
            for (const auto& kv : liveByKey) {
                const std::string& k = kv.first;
                if (kv.second.size() != 1) continue;
                const WRec& surv = kv.second[0];
                if (surv.text.empty()) continue;
                if (surv.fromAssign) continue;  // 存活写须为变量记录写（常量格准入按变量事件登记终值）
                if (surv.unit < NS && surv.unit >= 0 && coveredStmts[(size_t)surv.unit]) continue;  // 条件内写不作终值重绑
                if (!deadByKey.count(k) || deadByKey[k].empty()) continue;
                if (taintedKeys.count(k)) continue;
                // 组内变量记录（同格）：形态须干净——单名 LHS、非参数/堆/弱/唯一/共享/导出/外部导入
                std::vector<int> groupVars;
                bool ok = true;
                for (int vi = 0; vi < NV && ok; ++vi) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (deadNormKey(aliasT, keyOfVarLhs(vs, fid)) != k) continue;
                    if (vs.lhsParts.size() != 1 || vs.binding == VarBinding::Param || vs.heap || vs.weak ||
                        vs.unique || vs.shared || vs.exported ||
                        vs.form == VarForm::ExternDecl || vs.form == VarForm::ImportBind) ok = false;
                    else groupVars.push_back(vi);
                }
                if (!ok || groupVars.empty()) continue;
                // 同一 enclosingFunc / segment / blockId（顶层三元组一致，仿 analyzeLitPoolBind）
                for (int vi : groupVars) {
                    const VarStmt& a = pf.variables[(size_t)groupVars[0]];
                    const VarStmt& b = pf.variables[(size_t)vi];
                    if (a.enclosingFunc != b.enclosingFunc || a.segment != b.segment || a.blockId != b.blockId) ok = false;
                }
                if (!ok) continue;
                // 屏障/额外写触碰：任一存活单位扫描命中障碍且触及本格，或在他处写本格
                for (int unit = 0; unit < NU && ok; ++unit) {
                    if (!unitLive(unit)) continue;
                    DeadScan sc = unitScan(unit);
                    if (sc.barrier && (sc.reads.count(k) || sc.writes.count(k))) ok = false;
                    else if (unit != surv.unit && sc.writes.count(k)) ok = false;
                }
                if (!ok) continue;
                // 存活写之前的存活读（位置序）：读穿会把那时的旧值错成字面量
                {
                    const Location sl = unitLoc(surv.unit);
                    for (int unit = 0; unit < NU && ok; ++unit) {
                        if (unit == surv.unit || !unitLive(unit)) continue;
                        const Location L = unitLoc(unit);
                        const bool before = L.line < sl.line || (L.line == sl.line && L.col < sl.col);
                        if (!before) continue;
                        DeadScan sc = unitScan(unit);
                        if (sc.reads.count(k)) ok = false;
                    }
                }
                if (!ok) continue;
                // getaddress 逃逸：存活表达式中对本格取址者只能是组内别名绑定（将被一并杀死）
                for (int ei = 0; ei < NE && ok; ++ei) {
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.dead || e.kind != ExprKind::Call || e.parts.size() != 1 || e.parts[0] != "getaddress" || e.args.size() != 1) continue;
                    if (deadNormKey(aliasT, deadRootKeyOf(pf, fid, e.args[0])) != k) continue;
                    auto it = exprUnit.find(ei);
                    if (it == exprUnit.end()) { ok = false; break; }
                    const int ou = it->second;
                    bool aliasBindUnit = false;
                    if (ou >= NS) {
                        const VarStmt& vs = pf.variables[(size_t)(ou - NS)];
                        aliasBindUnit = vs.addrBind && deadNormKey(aliasT, keyOfVarLhs(vs, fid)) == k;
                    } else if (pf.stmts[(size_t)ou].varIndex >= 0 && pf.stmts[(size_t)ou].varIndex < NV) {
                        const VarStmt& vs = pf.variables[(size_t)pf.stmts[(size_t)ou].varIndex];
                        aliasBindUnit = vs.addrBind && deadNormKey(aliasT, keyOfVarLhs(vs, fid)) == k;
                    }
                    if (!aliasBindUnit) ok = false;
                }
                if (!ok) continue;
                // 跨文件读取：他文件存活 Name/DotIndex 命中本格原始键则放弃
                {
                    std::set<std::string> rawKeys;
                    for (int vi : groupVars) rawKeys.insert(keyOfVarLhs(pf.variables[(size_t)vi], fid));
                    for (int fid2 = 0; fid2 < (int)filePaths_.size() && ok; ++fid2) {
                        if (fid2 == fid) continue;
                        ParsedFile& pf2 = pfOf(fid2);
                        for (const Expr& e : pf2.exprs) {
                            if (e.dead) continue;
                            if (e.kind != ExprKind::Name && e.kind != ExprKind::DotIndex) continue;
                            if (rawKeys.count(keyOfExpr(e, fid2))) { ok = false; break; }
                        }
                    }
                }
                if (!ok) continue;
                // 执行重绑：组内变量改绑池格，存活写与别名绑定一并杀死
                const std::string poolCell = std::string("LITMS") + surv.text;
                // 读点解析按 expr.bindCellName 取格键（resolveName），须与变量侧改绑同步：
                // 先按原格四元组（名/作用域/文件/块）收集，改绑后再同步同格表达式
                struct CellQuad { std::string name, scope; int file, block, enc; bool priv; };
                std::vector<CellQuad> quads;
                for (int vi : groupVars) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    quads.push_back({vs.cellName, vs.cellScope, vs.cellFile, vs.cellBlock, vs.enclosingFunc,
                                     vs.binding == VarBinding::PrivateGlobal});
                }
                for (int vi : groupVars) {
                    VarStmt& vs = pf.variables[(size_t)vi];
                    vs.litPoolBind = true;
                    vs.litPoolCell = poolCell;
                    vs.cellName = poolCell;
                }
                for (Expr& e : pf.exprs) {
                    if (e.kind != ExprKind::Name && e.kind != ExprKind::DotIndex) continue;
                    if (e.bindCellName.empty()) continue;
                    for (const CellQuad& q : quads) {
                        if (e.bindCellName == q.name && e.bindScope == q.scope && e.bindFile == q.file &&
                            e.bindBlock == q.block && (!q.priv || e.encFunc == q.enc)) {
                            e.bindCellName = poolCell;
                            break;
                        }
                    }
                }
                // 存活写保留不杀：由常量格顺序扫描登记终值，发射层对常量格零存储跳过其写
                for (int vi : groupVars) {
                    if (pf.variables[(size_t)vi].addrBind) {
                        const int au = varStmtIdx[(size_t)vi] >= 0 ? varStmtIdx[(size_t)vi] : NS + vi;
                        markUnitDead(au);
                    }
                }
            }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
