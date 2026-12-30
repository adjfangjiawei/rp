// 表达式层静态检查（第 1、2、4、6 篇）：类型集推断与使用点逐成员对校验。
// 变量的类型集随流跟踪（赋值坍缩、分支汇合叠加、type(a)== 守卫收窄）；
// 函数参数类型由全部调用点实参并集迭代求得（无标注参数的必然结果，见第 4 篇）。
// 未知类型（空集）全程宽容：放行使用点，留待运行期标签分派；
// 已知成员有一不通过即编译期报错（有一成员不通过就报错，第 2 篇）。
#include "ModuleInternal.h"
#include "ExprCheckInternal.h"
#include "ExprCheckCtx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <map>
#include <unordered_set>


namespace rp::modules {

    using namespace exprcheck;

    void System::checkExpressions() {
        bool anyExpr = false;
        for (const auto& path : filePaths_)
            if (resolvedFiles.at(path).parsed.hasExprLayer()) anyExpr = true;
        if (!anyExpr) return;
        // RP_TIMING=1: 本检查分段计时（pre/roots/rounds/warn），热点分析用
        static const bool timing = std::getenv("RP_TIMING") != nullptr;
        using clk = std::chrono::steady_clock;
        const auto tP0 = clk::now();
        auto tP1 = tP0, tP2 = tP0, tP3 = tP0;

        ExprCheckCtx ectx(filePaths_, resolvedFiles);
        // 事实汇合：首见存入，后续不一致即死（dead 后恒死）。任一变化置 ectx.changed 驱动下一轮传播。

        // 把 src 在 stopAt（含）以上的有效值摊平进 dst 本层（dst.base 置 stopAt 的 base）；先在临时表算完再落 dst，



        ectx.refineCallTargets();

        ectx.checkRecursionForm();





        // 顶层/函数体根枚举：未被任何区间覆盖的语句 + 未被语句拥有的变量记录，按位置交错
        tP1 = clk::now();
        // 根事件表单遍分桶预计算：原 collectRoots 每（轮，函数）全文件扫两遍语句一遍变量并标记 covered 再排序，
        // 单文件成本 O(轮数·F·文件语句数）。stmts/variables 在本检查期不增删，故一次算完：
        // coveredBy[i]=覆盖语句 i 的最近父语句所属类（归一后 enclosingFunc，-2=无父覆盖）；
        // 每类内被同类父覆盖的 VarDecl/Unique 的 varIndex 为 owned（其变量不单独成根），
        // 未被同类父覆盖且非 VarDecl/Unique 的语句为根（函数类另过 body 范围过滤，与驱动口径一致）。
        struct Ev { int line; int col; int rank; int idx; };
        std::vector<std::vector<std::vector<Ev>>> rootEvents(filePaths_.size());
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            ParsedFile& pf2 = ectx.pfOf(fid2);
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
                std::vector<Ev> evs;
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
                std::sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.rank != b.rank ? a.rank < b.rank : a.idx < b.idx;
                });
                rootEvents[(size_t)fid2][(size_t)cls] = std::move(evs);
            }
        }
        const auto walkMixed = [&](ParsedFile& pf, int funcIdx, int bodyB, int bodyE, TypeEnv& env, const WalkCtx& ctx) {
            (void)bodyB; (void)bodyE;  // 根表已按驱动口径预计算
            for (const Ev& ev : rootEvents[(size_t)ctx.fid][(size_t)funcIdx + 1]) {
                if (ev.rank == 0) ectx.checkVarStmt(pf, pf.variables[(size_t)ev.idx], env, ctx.fid);
                else ectx.checkStmtOne(pf, ev.idx, env, ctx);
            }
        };

        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            const ParsedFile& pf2 = ectx.pfOf(fid2);
            for (const VarStmt& vs : pf2.variables)
                // weak 赋值声明只是别名到目标格，不给目标格定义堆属性（目标格自身声明说了算）；weak *p; 空声明仍是自己的堆格。
                if (vs.heap && !(vs.weak && vs.form == VarForm::Assign)) {
                    const std::string k = ectx.keyOfVarLhs(vs, fid2);
                    if (!k.empty()) {
                        ectx.heapKeysByFile[(size_t)fid2].insert(k);
                        ectx.allHeapKeys.insert(k);
                    }
                }
        }
        tP2 = clk::now();
        // ---- 驱动：整体迭代到参数类型集不动点（错误在任一迭代触发）----
        // 全局格类型集也参与收敛：函数体后写的格可能在下一轮才被别处读到并报错（02 篇真全局并集）。
        for (int iter = 0; iter < 10; ++iter) {
            ectx.pendingLenErr.reset();
            ectx.changed = false;
            const size_t membersBefore = envMemberTotal(ectx.gEnv);
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = ectx.pfOf(fid);
                {   // 文件顶层
                    TypeEnv env; env.base = &ectx.gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    walkMixed(pf, -1, -1, -1, env, WalkCtx{fid, -1});
                    ectx.mergeEnvInto(ectx.gEnv, env, true);
                }
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    TypeEnv env; env.base = &ectx.gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        env[key] = ectx.parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
                        const ParSeqFact& pfct = ectx.parSeqs[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pfct.seen && !pfct.dead && pfct.v) env.seqs[key] = *pfct.v;
                        const ParIntFact& pict = ectx.parInts[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pict.seen && !pict.dead && pict.v) env.ints[key] = *pict.v;
                        const ParElemFact& pef = ectx.parElems[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pef.seen && !pef.dead && !pef.v.empty()) env.elemSeqs[key] = pef.v;
                    }
                    const WalkCtx ctx{fid, fi};
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const FuncParam& pm = fn.params[(size_t)pi];
                        if (pm.defaultExpr >= 0) {
                            const TypeSet ds = ectx.checkExpr(pf, pm.defaultExpr, env, fid, true);
                            if (setUnionInto(ectx.parTypes[(size_t)fid][(size_t)fi][(size_t)pi], ds)) ectx.changed = true;
                            ectx.joinSeqFact(ectx.parSeqs[(size_t)fid][(size_t)fi][(size_t)pi],
                                        ectx.knownSeqOfExpr(pf, pm.defaultExpr, env, fid));
                            ectx.joinIntFact(ectx.parInts[(size_t)fid][(size_t)fi][(size_t)pi],
                                        ectx.knownIntOfExpr(pf, pm.defaultExpr, env, fid));
                            ectx.joinElemFact(ectx.parElems[(size_t)fid][(size_t)fi][(size_t)pi],
                                         ectx.elemSeqsOfExpr(pf, pm.defaultExpr, env, fid));
                            const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                            env[key] = ectx.parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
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
                            ectx.joinSeqFact(ectx.retSeqs[(size_t)fid][(size_t)fi], chainSeq(env, key));
                            if (oi2 < ectx.retElems[(size_t)fid][(size_t)fi].size())
                                ectx.joinSeqFact(ectx.retElems[(size_t)fid][(size_t)fi][oi2], chainSeq(env, key));
                            ++oi2;
                        }
                    }
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        if (!fn.params[(size_t)pi].output) continue;
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        if (setUnionInto(ectx.parTypes[(size_t)fid][(size_t)fi][(size_t)pi], envGet(env, key))) ectx.changed = true;
                    }
                    ectx.mergeEnvInto(ectx.gEnv, env, true);
                }
            }
            if (envMemberTotal(ectx.gEnv) > membersBefore) ectx.changed = true;
            if (!ectx.changed) break;
        }
        if (ectx.pendingLenErr) throw *ectx.pendingLenErr;

        tP3 = clk::now();
        // ---- unsafe 警告扫描（第 8 / 34 篇）：不动点后只跑一次，警告上 stderr 不中断编译 ----
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            ParsedFile& pf = ectx.pfOf(fid);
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
        if (timing)
            std::cerr << "计时 exprcheck: pre=" << msOf(tP0, tP1) << "ms roots=" << msOf(tP1, tP2)
                      << "ms rounds=" << msOf(tP2, tP3) << "ms warn="
                      << msOf(tP3, clk::now()) << "ms\n";
    }

}  // namespace rp::modules
