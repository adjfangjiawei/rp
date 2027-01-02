#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

// ExprCheckCtx 方法定义：存活函数与文件索引（liveFunctions/buildFuncRanges/locInDeadFunc 与文件/调用索引；自 ExprCheckEvalLen.cpp 拆出）。

namespace rp::modules {
    namespace exprcheck {


        const std::set<std::pair<int, int>>& ExprCheckCtx::liveFunctions() {
            if (liveFuncsBuilt) return liveFuncs;
            liveFuncsBuilt = true;
            std::vector<std::pair<int, int>> stack;
            const auto seed = [&](int f, int fn) {
                if (f < 0 || fn < 0) return;
                if (liveFuncs.insert({f, fn}).second) stack.emplace_back(f, fn);
            };
            std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> edgesByFunc;  // (fid,encFunc) -> 调用目标（一次分组，免 BFS 重扫）
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
                    if (pf.functions[(size_t)fi].exported) seed(fid, fi);
                for (const Expr& ce : pf.exprs) {
                    if (ce.kind != ExprKind::Call || ce.callSite < 0 ||
                        ce.callSite >= (int)pf.calls.size()) continue;
                    const CallSite& cs = pf.calls[(size_t)ce.callSite];
                    if (ce.encFunc >= 0) {  // 函数体内调用点随所在函数存活与否在 BFS 中处理：先按 encFunc 归组
                        auto& tg = edgesByFunc[{fid, ce.encFunc}];
                        tg.emplace_back(cs.targetFile, cs.targetFunc);
                        for (const auto& cand : cs.viaFuncCands) tg.push_back(cand);
                        continue;
                    }
                    seed(cs.targetFile, cs.targetFunc);
                    // 经函数值槽位的候选边（FuncAddrAnalyzer 预收集写入）：目标函数随调用点存活
                    for (const auto& cand : cs.viaFuncCands) seed(cand.first, cand.second);
                }
            }
            while (!stack.empty()) {
                const auto [fid, fi] = stack.back();
                stack.pop_back();
                const auto eit = edgesByFunc.find({fid, fi});
                if (eit == edgesByFunc.end()) continue;
                for (const auto& tg : eit->second) seed(tg.first, tg.second);
            }
            return liveFuncs;
        }

        void ExprCheckCtx::buildFuncRanges() {
            // locInDeadFunc 查询缓存：逐函数行区间与每文件基名一次算尽
            // （旧实现每次查询对每函数重扫全文件 exprs，O(F×E) 每次，逐变量调用下成平方级热点）。
            if (funcRangesBuilt) return;
            funcRangesBuilt = true;
            fileBaseNames.assign(filePaths_.size(), {});
            for (size_t i = 0; i < filePaths_.size(); ++i)
                fileBaseNames[i] = filePaths_[i].filename().string();
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                auto& ranges = funcLineRanges[fid];
                ranges.assign(pf.functions.size(), {0x7fffffff, -1});
                std::vector<char> valid(pf.functions.size(), 0);
                const auto grow = [&](int fi, int ln) {
                    auto& r = ranges[(size_t)fi];
                    if (ln < r.first) r.first = ln;
                    if (ln > r.second) r.second = ln;
                };
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.bodyBegin < 0 || fn.bodyEnd < fn.bodyBegin) continue;
                    valid[(size_t)fi] = 1;
                    for (int si = fn.bodyBegin; si <= fn.bodyEnd && si < (int)pf.stmts.size(); ++si)
                        grow(fi, pf.stmts[(size_t)si].location.line);
                }
                // 变量记录（s=…）不在语句池区间内：函数体内全部表达式行一并计入范围（无体函数不计，与旧口径一致）
                for (const Expr& e : pf.exprs)
                    if (e.encFunc >= 0 && e.encFunc < (int)ranges.size() && valid[(size_t)e.encFunc])
                        grow(e.encFunc, e.location.line);
            }
        }

        bool ExprCheckCtx::locInDeadFunc(const Location& loc) {
            const auto& live = liveFunctions();
            buildFuncRanges();
            const auto cit = locBaseCache.find(loc.file);
            const std::string locBase = cit != locBaseCache.end()
                ? cit->second
                : locBaseCache.emplace(loc.file, std::filesystem::path(loc.file).filename().string()).first->second;
            bool any = false, bestLive = true;
            int bestSpan = 0x7fffffff;
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                if (loc.file != filePaths_[(size_t)fid].string() &&
                    loc.file != pf.path.string() &&
                    locBase != fileBaseNames[(size_t)fid]) continue;
                const auto rit = funcLineRanges.find(fid);
                if (rit == funcLineRanges.end()) break;
                const auto& ranges = rit->second;
                for (int fi = 0; fi < (int)ranges.size(); ++fi) {
                    const int lo = ranges[(size_t)fi].first, hi = ranges[(size_t)fi].second;
                    if (loc.line < lo || loc.line > hi) continue;
                    const int span = hi - lo;  // 嵌套函数取最内层范围判定
                    if (span < bestSpan) {
                        bestSpan = span;
                        bestLive = live.count({fid, fi}) > 0;
                        any = true;
                    }
                }
                break;
            }
            return any && !bestLive;
        }

        const ExprCheckCtx::FileIndex& ExprCheckCtx::fileIndexOf(int fid) {
            if (!fileIndexBuilt) buildFileIndex();
            return fileIndex[(size_t)fid];
        }

        void ExprCheckCtx::buildFileIndex() {
            // collectParamFacts 扫描索引：逐函数表达式/变量分组、子函数表、变量键索引、循环深度一次算尽
            // （旧实现逐参数全文件扫描 exprs 多遍 + 逐 Name 实参全表变量扫描）。
            fileIndexBuilt = true;
            fileIndex.assign(filePaths_.size(), {});
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                FileIndex& ix = fileIndex[(size_t)fid];
                const int nf = (int)pf.functions.size();
                ix.exprsByFunc.assign((size_t)std::max(nf, 0), {});
                ix.varsByFunc.assign((size_t)std::max(nf, 0), {});
                ix.funcChildren.assign((size_t)std::max(nf, 0), {});
                ix.funcLoopDepth.assign((size_t)std::max(nf, 0), 0);
                for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                    const int ef = pf.exprs[(size_t)ei].encFunc;
                    if (ef >= 0 && ef < nf) ix.exprsByFunc[(size_t)ef].push_back(ei);
                }
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (vs.enclosingFunc >= 0 && vs.enclosingFunc < nf) ix.varsByFunc[(size_t)vs.enclosingFunc].push_back(vi);
                    ix.varIdxByKey[keyOfVarLhs(vs, fid)].push_back(vi);
                }
                for (int fi = 0; fi < nf; ++fi) {
                    const int par = pf.functions[(size_t)fi].parentFunc;
                    if (par >= 0 && par < nf && par != fi) ix.funcChildren[(size_t)par].push_back(fi);
                    // 体内 While 最大嵌套重数（与旧 collectParamFacts 内联扫描逐字同口径）
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    std::vector<std::pair<int, int>> whiles;
                    for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                        const Stmt& s = pf.stmts[(size_t)si];
                        if (s.kind == StmtKind::WhileStmt && s.thenBegin >= 0)
                            whiles.emplace_back(s.thenBegin, s.thenEnd);
                    }
                    int depth = 0;
                    for (const auto& w : whiles) {
                        int d = 1;
                        for (const auto& w2 : whiles)
                            if (w2.first <= w.first && w.first < w2.second && &w2 != &w) ++d;
                        depth = std::max(depth, d);
                    }
                    ix.funcLoopDepth[(size_t)fi] = depth;
                }
            }
        }

        const std::map<std::pair<int, int>, std::vector<std::pair<int, int>>>& ExprCheckCtx::callsByTargetOf() {
            // 调用点按目标函数一次分组（直调与函数值候选边；同目标去重与旧逐次判定一致）。
            // FuncAddrAnalyzer 预收集先于全部检查迭代完成，此后 viaFuncCands 不再变。
            if (callsByTargetBuilt) return callsByTarget;
            callsByTargetBuilt = true;
            for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                ParsedFile& pf2 = pfOf(fid2);
                for (int cei = 0; cei < (int)pf2.exprs.size(); ++cei) {
                    const Expr& ce = pf2.exprs[(size_t)cei];
                    if (ce.kind != ExprKind::Call || ce.callSite < 0 || ce.callSite >= (int)pf2.calls.size()) continue;
                    const CallSite& cs = pf2.calls[(size_t)ce.callSite];
                    const bool hasDirect = cs.targetFile >= 0 && cs.targetFunc >= 0;
                    if (hasDirect) callsByTarget[{cs.targetFile, cs.targetFunc}].emplace_back(fid2, cei);
                    if (cs.viaFuncStored)
                        for (const auto& cand : cs.viaFuncCands) {
                            if (hasDirect && cand.first == cs.targetFile && cand.second == cs.targetFunc) continue;
                            callsByTarget[cand].emplace_back(fid2, cei);
                        }
                }
            }
            return callsByTarget;
        }

    }  // namespace exprcheck
}  // namespace rp::modules
