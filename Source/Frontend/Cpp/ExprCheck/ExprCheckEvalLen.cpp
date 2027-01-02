#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {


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
                            // 终止槽通路已整链删除（kinds 侧 termadd 桩为既有口径）：打印类读点不再标记不中止，
                            // 虚拟重复/已知长度走各自事实流式消费（F 修复：运行期下标写后打印不误杀编译器）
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

    }  // namespace exprcheck
}  // namespace rp::modules
