#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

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

        long long ExprCheckCtx::seqLenOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            if (idx < 0) return -1;
            const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, idx, env, fid);
            if (!ks) return -1;
            const long long L = seqLenOf(*ks);
            return L < 0 ? -1 : L;
        }

        bool ExprCheckCtx::isNativeBoundName(ParsedFile& pf, int idx, int fid) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind != ExprKind::Name && e.kind != ExprKind::DotIndex) return false;
            if (e.bindModule || e.bindRec >= 0 || e.bindKind == VarBinding::PrivateGlobal ||
                e.bindKind == VarBinding::Unresolved) return false;
            if (e.typeSet.size() != 1 || e.typeSet[0] != "string") return false;
            const std::string key = keyOfExpr(e, fid);
            if (key.empty() || heapKeysByFile[(size_t)fid].count(key)) return false;
            return true;
        }

        void ExprCheckCtx::requireNameStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid, const char* what) {
            if (!isNativeBoundName(pf, idx, fid)) return;
            if (seqLenOfExpr(pf, idx, env, fid) >= 0) return;
            {
                const std::optional<KnownSeq> ks0 = knownSeqOfExpr(pf, idx, env, fid);
                if (ks0 && ks0->repBase >= 0) {
                    const std::string w0(what);
                    if (w0 == "打印" || w0 == "重复/拼接") return;  // 假变长：流式打印/再重复只消费基底+快照，不需要 |V|
                }
                if (ks0 && ks0->multiKnown) return;  // 全部调用点长度编译期已知（可各异）：直接调用逐点折叠（§3.7）
            }
            const Expr& e = pf.exprs[(size_t)idx];
            // 第 8 篇逐例判定：打印类读点长度不唯一但各赋值长度皆编译期已知时不报错，
            // 标记该格末尾带 \0（格宽 = 最大内容 + 1B），读时扫 \0；len/存入等取法不适用扫读，仍报错。
            // 参数本身：只读打印类参数可借调用方终止符格（PerfEval 前端决策，见 requirePassStrLen），
            // 由全部调用点实参的最大长度定宽；写参/len/索引/再传/逃逸读点仍报错。
            {
                const std::string w(what);
                if ((w == "打印" || w == "拼接" || w == "比较" || w == "判断" || w == "分支") &&
                    e.kind == ExprKind::Name) {
                    if (e.bindKind == VarBinding::Param) {
                        if (paramBorrowFeasible(pf, e, fid)) return;
                    } else {
                        const std::string key = keyOfExpr(e, fid);
                        if (!key.empty()) {
                            std::fprintf(stderr, "internal error: string terminator slot requested: termadd:ec592-printclass\n"); std::abort();
                            for (VarStmt& vs : pf.variables)
                                if (keyOfVarLhs(vs, fid) == key) vs.cellTerminator = true;
                            return;
                        }
                    }
                }
            }
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            noteLenErr(e.location, std::string(what) + "需要编译期已知长度: '" + nm +
                       "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
        }

        // ---- PerfEval 参数计划（前端事实收集 + 形态代价决策）----

        void ExprCheckCtx::noteParamBorrowHint(int targetFile, int targetFunc, int pi, long long maxLen) {
            if (targetFile < 0 || targetFile >= (int)filePaths_.size() || pi < 0) return;
            ParsedFile& pf = pfOf(targetFile);
            if (targetFunc < 0 || targetFunc >= (int)pf.functions.size()) return;
            FunctionDecl& fn = pf.functions[(size_t)targetFunc];
            if (pi >= (int)fn.params.size()) return;
            FuncParam& pm = fn.params[(size_t)pi];
            pm.paramBorrowTerminated = true;
            pm.paramBorrowMaxLen = std::max(pm.paramBorrowMaxLen, maxLen);
        }

        long long ExprCheckCtx::maxKnownStrLenOfKey(ParsedFile& pf, const std::string& key, int fid, int depth) {
            if (key.empty() || depth > 8) return -1;
            bool any = false;
            long long mx = -1;
            for (const VarStmt& vs : pf.variables) {
                if (keyOfVarLhs(vs, fid) != key) continue;
                if (vs.binding == VarBinding::Param) continue;  // 参数声明不定义内容，单列处理
                if (vs.form == VarForm::ExternDecl) continue;
                if (vs.clearValue) continue;  // none 清空不定义字符串内容
                long long L = -1;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                    L = (long long)vs.textValue.size();
                } else if (vs.valueKind == VarValueKind::Ref) {
                    L = maxKnownStrLenOfKey(pf, keyOfVarValue(vs, fid), fid, depth + 1);
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    L = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, depth + 1);
                } else {
                    continue;  // 无内容记录（隐式 none 等）不算赋值
                }
                if (L < 0) return -1;  // 任一赋值长度不可知，最大长度定不了
                any = true;
                mx = std::max(mx, L);
            }
            // 体内/条件赋值表达式同样定义格内容（s="abcd" 不进 variables 表）。
            for (const Expr& e : pf.exprs) {
                if (e.dead) continue;  // 死写不计入来源集（taggedAlts）
                if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name && tgt.kind != ExprKind::DotIndex) continue;
                if (keyOfExpr(tgt, fid) != key) continue;
                if (tgt.bindKind == VarBinding::Param) continue;
                if (e.b < 0) continue;  // 清空（none）不定义字符串内容
                const long long L = maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1);
                if (L < 0) return -1;
                any = true;
                mx = std::max(mx, L);
            }
            return any ? mx : -1;
        }

        long long ExprCheckCtx::maxKnownStrLenOfExpr(ParsedFile& pf, int idx, int fid, int depth, const TypeEnv* env) {
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return -1;
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    return e.basicKind == BasicKind::String ? (long long)e.textValue.size() : -1;
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    if (e.bindKind == VarBinding::Param) {
                        const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                        if (tf < 0 || e.bindParam < 0) return -1;
                        const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
                        // 最大长度上界：借/tagged/物化三形态共用（存入变量按此定宽；
                        // 是否允许借读仍由 paramBorrowFeasible 按 kind 判，len 例不受影响）。
                        return plan.kind == ReprKind::Infeasible ? -1 : plan.maxLen;
                    }
                    if (env) {
                        const long long sl = seqLenOfExpr(pf, idx, *env, fid);
                        if (sl >= 0) return sl;
                    }
                    return maxKnownStrLenOfKey(pf, keyOfExpr(e, fid), fid, depth + 1);
                }
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add && (BinOp)e.op != BinOp::Append) return -1;
                    const long long a = maxKnownStrLenOfExpr(pf, e.a, fid, depth + 1);
                    const long long b = e.b >= 0 ? maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1) : 0;
                    return (a >= 0 && b >= 0) ? a + b : -1;
                }
                case ExprKind::ArrowSeg: {
                    if (e.arrowRun != "\xE2\x86\x91") return -1;  // 仅单 ↑ 的重复/拼接上界
                    const long long base = maxKnownStrLenOfExpr(pf, e.a, fid, depth + 1, env);
                    if (base < 0) return -1;
                    if (e.b < 0) return std::max(1LL, 2 * base);
                    // 重复计数：精确值优先，否则用已知范围上限（random(2) 的上界即定格宽）。
                    long long cntMax = -1;
                    if (env) {
                        if (const auto iv = knownIntOfExpr(pf, e.b, *env, fid)) cntMax = *iv;
                        else if (const auto rg = intRangeOfExpr(pf, e.b, *env, fid)) cntMax = rg->second;
                    }
                    if (cntMax < 0) cntMax = maxKnownIntOfExpr(pf, e.b, fid, depth + 1);
                    if (cntMax >= 0) return cntMax < 0 ? 0 : (cntMax + 1) * base;
                    const long long rv = maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1, env);
                    return rv >= 0 ? base + rv : -1;
                }
                case ExprKind::Call: {
                    if (e.parts.size() == 1 && e.parts[0] == "str" && e.args.size() == 1) {
                        // str(整数)：十进制位数由整数值域上界定（精确值优先，否则取上界位数当最大长度）；
                        // 整数上界不可知时回退旧口径（`str(字符串)` 恒等取实参长度）。
                        long long v = -1;
                        if (env) {
                            if (const auto kv = knownIntOfExpr(pf, e.args[0], *env, fid)) v = *kv;
                        }
                        if (v < 0) v = maxKnownIntOfExpr(pf, e.args[0], fid, depth + 1);
                        if (v >= 0) {
                            long long digits = 1;
                            for (long long t = v; t >= 10; t /= 10) ++digits;
                            return digits;
                        }
                        return maxKnownStrLenOfExpr(pf, e.args[0], fid, depth + 1);
                    }
                    // 经函数值存储调用：结果最大长度 = 各候选目标返回事实长度的最大值（全已知时；
                    // 与 viaCallResultSeq 的同形序列口径分离——长度各异时只给最大长，不冒充唯一长）
                    if (e.callSite >= 0 && e.callSite < (int)pf.calls.size()) {
                        const CallSite& cs = pf.calls[(size_t)e.callSite];
                        if (cs.viaFuncStored && !cs.viaFuncCands.empty()) {
                            long long mx = -1;
                            bool okAll = true;
                            for (const auto& cand : cs.viaFuncCands) {
                                if (cand.first < 0 || cand.first >= (int)retSeqs.size() ||
                                    cand.second < 0 || cand.second >= (int)retSeqs[(size_t)cand.first].size()) { okAll = false; break; }
                                const FunctionDecl& tfn = funcOf(cand.first, cand.second);
                                size_t nout = 0;
                                for (const auto& pm : tfn.params) if (pm.output) ++nout;
                                if (nout != 1) { okAll = false; break; }
                                const ParSeqFact& f = retSeqs[(size_t)cand.first][(size_t)cand.second];
                                if (!f.seen || f.dead || !f.v) { okAll = false; break; }
                                mx = std::max(mx, seqLenOf(*f.v));
                            }
                            if (okAll) return mx;
                        }
                    }
                    return -1;
                }
                default:
                    return -1;
            }
        }

        long long ExprCheckCtx::maxKnownIntOfExpr(ParsedFile& pf, int idx, int fid, int depth) {
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return -1;
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal: {
                    if (e.basicKind != BasicKind::Int) return -1;
                    try { return std::stoll(e.intText); } catch (...) { return -1; }
                }
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    if (e.bindKind == VarBinding::Param) {
                        // 整型参数上界查跨轮不动点缓存（driver 每轮末按存活调用点更新，见 updateParamIntFacts）：
                        // 迭代中用部分最大值作候选（使递归字面量 q(3)→q(n-1) 逐轮算出），冻结后仅全已知者可用。
                        // 调用点守卫界（intClamp，collectParamFacts 评估期装入）：与缓存上界取交，
                        // 使守卫内递归贡献在界处截断收敛；缓存尚不可知而守卫界已知时上界即守卫界。
                        const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                        if (tf < 0 || e.bindParam < 0) return -1;
                        const auto ckey = std::make_tuple(fid, tf, e.bindParam);
                        const auto cit = intClamp.find(ckey);
                        const auto it = paramIntCache.find(ckey);
                        if (paramIntFrozen) {
                            if (it != paramIntCache.end() && !it->second.allKnown && cit == intClamp.end())
                                return -1;
                            if (it == paramIntCache.end() && cit == intClamp.end()) return -1;
                        } else if (it == paramIntCache.end() && cit == intClamp.end()) return -1;
                        long long base = it != paramIntCache.end() ? it->second.maxPart : -1;
                        if (cit != intClamp.end())
                            base = base < 0 ? cit->second.second : std::min(base, cit->second.second);
                        return base;
                    }
                    const std::string key = keyOfExpr(e, fid);
                    if (key.empty()) return -1;
                    // 赋值事件按源码序：变量记录（`=`）重置上界，箭头自改（n↑/n↓，语句不在变量记录内）
                    // 在当前上界上推进；循环体内的自改使值域随运行期迭代次数不可确定（编译期不可确定 → -1）。
                    struct IntEvent { int line; int col; int exprIdx; long long assignHi; };
                    std::vector<IntEvent> events;
                    for (const VarStmt& vs : pf.variables) {
                        if (keyOfVarLhs(vs, fid) != key) continue;
                        if (vs.binding == VarBinding::Param || vs.form == VarForm::ExternDecl || vs.clearValue) continue;
                        if (vs.funcValueFile >= 0) return -1;  // 函数值赋值不定义整数内容
                        long long v = -1;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int) {
                            try { v = std::stoll(vs.intText); } catch (...) { return -1; }
                        } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                            v = maxKnownIntOfExpr(pf, vs.exprIndex, fid, depth + 1);
                        } else if (vs.valueKind == VarValueKind::Ref) {
                            const std::string vk = keyOfVarValue(vs, fid);
                            // 经引用格取上界：找该格任一参数/变量名表达式递归（深度受限）。
                            bool found = false;
                            for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                                const Expr& xe = pf.exprs[(size_t)ei];
                                if ((xe.kind == ExprKind::Name || xe.kind == ExprKind::DotIndex) &&
                                    xe.bindKind != VarBinding::Param && keyOfExpr(xe, fid) == vk) {
                                    v = maxKnownIntOfExpr(pf, ei, fid, depth + 1);
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) return -1;
                        } else {
                            continue;
                        }
                        if (v < 0) return -1;
                        events.push_back({vs.location.line, vs.location.col, -1, v});
                    }
                    // 本文件非一次性 while 体行区间（自改落入其中 → 编译期不可确定）
                    std::vector<std::pair<int, int>> loopRanges;
                    for (const Stmt& st : pf.stmts) {
                        if (st.kind != StmtKind::WhileStmt || st.thenBegin < 0 || stmtIsOnce(st)) continue;
                        int lo = 0x7fffffff, hi = -1;
                        for (int si = st.thenBegin; si < st.thenEnd && si < (int)pf.stmts.size(); ++si) {
                            lo = std::min(lo, pf.stmts[(size_t)si].location.line);
                            hi = std::max(hi, pf.stmts[(size_t)si].location.line);
                        }
                        if (hi >= lo) loopRanges.emplace_back(lo, hi);
                    }
                    for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                        const Expr& xe = pf.exprs[(size_t)ei];
                        if (xe.kind != ExprKind::ArrowSeg || xe.a < 0 || xe.a >= (int)pf.exprs.size()) continue;
                        const Expr& ae = pf.exprs[(size_t)xe.a];
                        if (ae.kind != ExprKind::Name && ae.kind != ExprKind::DotIndex) continue;
                        if (keyOfExpr(ae, fid) != key) continue;
                        for (const auto& rg : loopRanges)
                            if (xe.location.line >= rg.first && xe.location.line <= rg.second)
                                return -1;  // 循环体内自改：值域编译期不可确定
                        events.push_back({xe.location.line, xe.location.col, ei, 0});
                    }
                    std::sort(events.begin(), events.end(), [](const IntEvent& a, const IntEvent& b) {
                        return std::tie(a.line, a.col, a.exprIdx) < std::tie(b.line, b.col, b.exprIdx);
                    });
                    bool any = false;
                    long long mx = 0, curUB = -1;
                    for (const IntEvent& ev : events) {
                        if (ev.exprIdx < 0) {
                            curUB = ev.assignHi;
                        } else {
                            if (curUB < 0) return -1;
                            const Expr& xe = pf.exprs[(size_t)ev.exprIdx];
                            __int128 cur = curUB;
                            long long cntVal = 1;
                            if (xe.b >= 0) {
                                cntVal = maxKnownIntOfExpr(pf, xe.b, fid, depth + 1);
                                if (cntVal < 0) return -1;
                            }
                            std::vector<std::pair<char, int>> groups;
                            for (size_t i2 = 0; i2 + 3 <= xe.arrowRun.size(); i2 += 3) {
                                const unsigned char b2 = (unsigned char)xe.arrowRun[i2 + 1];
                                const unsigned char b3 = (unsigned char)xe.arrowRun[i2 + 2];
                                const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                                if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                                else groups.emplace_back(ch, 1);
                            }
                            for (const auto& [ch, k] : groups) {
                                if (ch == 'u' && k == 1) cur += cntVal;
                                else if (ch == 'u' && k == 2) cur *= cntVal;
                                else if (ch == 'd' && k == 1) cur -= cntVal;
                                else return -1;
                                if (cur > (__int128)4000000000000000000ULL || cur < -(__int128)4000000000000000000ULL)
                                    return -1;
                            }
                            curUB = (long long)cur;
                        }
                        if (!any || curUB > mx) mx = curUB;
                        any = true;
                    }
                    return any ? mx : -1;
                }
                case ExprKind::Call: {
                    if (e.parts.size() == 1 && e.parts[0] == "random" && e.args.size() == 1) {
                        const long long hi = maxKnownIntOfExpr(pf, e.args[0], fid, depth + 1);
                        return hi >= 1 ? hi - 1 : -1;
                    }
                    if (e.parts.size() == 1 && e.parts[0] == "random" && e.args.size() == 2) {
                        const long long hi = maxKnownIntOfExpr(pf, e.args[1], fid, depth + 1);
                        return hi >= 1 ? hi - 1 : -1;
                    }
                    return -1;
                }
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add && (BinOp)e.op != BinOp::Sub) return -1;
                    const long long a = maxKnownIntOfExpr(pf, e.a, fid, depth + 1);
                    const long long b = maxKnownIntOfExpr(pf, e.b, fid, depth + 1);
                    if (a < 0 || b < 0) return -1;
                    return (BinOp)e.op == BinOp::Add ? a + b : a;
                }
                default:
                    return -1;
            }
        }

        bool ExprCheckCtx::literalAltsOfKey(ParsedFile& pf, const std::string& key, int fid, int depth,
                                            std::vector<std::string>& alts) {
            alts.clear();
            if (key.empty() || depth > 8) return false;
            bool any = false;
            // 并集语义：按首次出现序收集全部可能字面量，tag 下标即该序（全文件同一遍历序确定）。
            const auto merge = [&](const std::vector<std::string>& sub) {
                for (const std::string& a : sub)
                    if (std::find(alts.begin(), alts.end(), a) == alts.end()) alts.push_back(a);
                return true;
            };
            std::vector<char> varDead(pf.variables.size(), 0);
            for (const Stmt& st2 : pf.stmts)
                if (st2.dead && st2.varIndex >= 0 && st2.varIndex < (int)varDead.size()) varDead[(size_t)st2.varIndex] = 1;
            for (const VarStmt& vs : pf.variables) {
                if (vs.addrDeadInit || varDead[(size_t)(&vs - pf.variables.data())]) continue;  // 死写不计入来源集
                if (keyOfVarLhs(vs, fid) != key) continue;
                if (vs.binding == VarBinding::Param || vs.form == VarForm::ExternDecl || vs.clearValue) continue;
                std::vector<std::string> sub;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                    sub = {vs.textValue};
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    if (!literalAltsOfExpr(pf, vs.exprIndex, fid, depth + 1, sub)) return false;
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    if (!literalAltsOfKey(pf, vk, fid, depth + 1, sub)) {
                        // 引用参数：取其参数计划的 tagged 来源集（变量记录直带绑定优先）。
                        bool got = false;
                        if (vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                            const int tfv = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                            if (tfv >= 0) {
                                const PerfDecision plan = paramPlan(fid, tfv, vs.valueSlot);
                                if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            }
                        }
                        for (const Expr& xe : pf.exprs) {
                            if (got) break;
                            if (xe.bindKind != VarBinding::Param || xe.bindParam < 0) continue;
                            if (keyOfExpr(xe, fid) != vk) continue;
                            const int tf = xe.bindOwnerFunc >= 0 ? xe.bindOwnerFunc : xe.encFunc;
                            if (tf < 0) continue;
                            const PerfDecision plan = paramPlan(fid, tf, xe.bindParam);
                            if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            break;
                        }
                        if (!got) return false;
                    }
                } else {
                    continue;
                }
                if (!merge(sub)) return false;
                any = true;
            }
            // 条件/体内赋值表达式（s="abcd" 形态不进 variables 表）：同样纳入来源集，
            // 目标根为本格但目标形态非 plain Name（下标写）即不合格。
            for (const Expr& e : pf.exprs) {
                if (e.dead) continue;  // 死写不计入来源集
                if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name && tgt.kind != ExprKind::DotIndex) continue;
                if (keyOfExpr(tgt, fid) != key) continue;
                if (tgt.bindKind == VarBinding::Param) continue;  // 参数写回不定义本格内容
                std::vector<std::string> sub;
                if (e.b < 0 || !literalAltsOfExpr(pf, e.b, fid, depth + 1, sub)) return false;
                if (!merge(sub)) return false;
                any = true;
            }
            return any;
        }

        bool ExprCheckCtx::literalAltsOfExpr(ParsedFile& pf, int idx, int fid, int depth,
                                             std::vector<std::string>& alts) {
            alts.clear();
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                alts = {e.textValue};
                return true;
            }
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                if (e.bindKind == VarBinding::Param) {
                    const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                    if (tf < 0 || e.bindParam < 0) return false;
                    const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
                    if (plan.kind != ReprKind::Tagged) return false;
                    alts = plan.tagAlts;
                    return true;
                }
                return literalAltsOfKey(pf, keyOfExpr(e, fid), fid, depth + 1, alts);
            }
            return false;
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
