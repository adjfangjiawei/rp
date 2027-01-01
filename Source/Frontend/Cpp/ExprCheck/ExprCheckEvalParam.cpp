#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {


        // collectParamFacts 单参数上下文：调用点事实 + 函数体使用分类（原内联段）。
        struct ParamFactsCtx {
            using FileIndex = ExprCheckCtx::FileIndex;
            using GuardBound = ExprCheckCtx::GuardBound;
            ExprCheckCtx& self;
            ParsedFile& pf;
            const FunctionDecl& fn;
            int targetFile, targetFunc, pi;
            const FileIndex& fix;
            std::unordered_set<int> targetRoots;

            bool isParamName(int idx) {
        if (idx < 0 || idx >= (int)pf.exprs.size()) return false;
        const Expr& x = pf.exprs[(size_t)idx];
        return x.bindKind == VarBinding::Param && x.bindParam == pi &&
               (x.bindOwnerFunc == targetFunc || (x.bindOwnerFunc < 0 && x.encFunc == targetFunc));
            }

            int rootOf(int idx) {
        int guard = 0;
        while (idx >= 0 && idx < (int)pf.exprs.size() && ++guard <= 64) {
            const Expr& x = pf.exprs[(size_t)idx];
            if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { idx = x.a; continue; }
            break;
        }
        return idx;
            }

            bool subtreeHasParam(int idx) {
        std::vector<int> stack{idx};
        int guard = 0;
        while (!stack.empty()) {
            const int cur = stack.back();
            stack.pop_back();
            if (cur < 0 || cur >= (int)pf.exprs.size() || ++guard > 4096) continue;
            if (isParamName(cur)) return true;
            const Expr& x = pf.exprs[(size_t)cur];
            if (x.a >= 0) stack.push_back(x.a);
            if (x.b >= 0) stack.push_back(x.b);
            for (const int a2 : x.args) stack.push_back(a2);
        }
        return false;
            }

            void collectCallSites(PerfParamFacts& f) {
    // 调用点：实参最大已知长度、个数、调用方格是否已带终止符。
    f.callerTerminated = true;
    f.argTaggedAll = true;
    bool haveTagAlts = false;
    bool argBad = false;
    bool argIntBad = false;
    const auto& byTarget = self.callsByTargetOf();
    const auto tit = byTarget.find({targetFile, targetFunc});
    if (tit != byTarget.end()) { for (const auto& pr : tit->second) {
            const int fid2 = pr.first, cei = pr.second;
            ParsedFile& pf2 = self.pfOf(fid2);
            const Expr& ce = pf2.exprs[(size_t)cei];
            const CallSite& cs = pf2.calls[(size_t)ce.callSite];
            int found = -1;
            for (size_t j = 0; j < ce.args.size(); ++j) {
                const int pj = j < ce.callArgParams.size() ? ce.callArgParams[j] : -1;
                if (pj == pi) { found = (int)j; break; }
            }
            if (found < 0) continue;
            // 未被实例化的泛型函数体内的调用点不参与事实（模板语义：该实例化从未发生）
            if (ce.encFunc >= 0 && !self.liveFunctions().count({fid2, ce.encFunc})) continue;
            ++f.callSites;
            const int ai = ce.args[(size_t)found];
            // 调用点守卫界装入 clamp 后评估实参（守卫内递归贡献在界处截断）；
            // 界只对这一次求值有效，评估完恢复（外层无临时界，保存仅防嵌套调用重入）。
            const auto clampSaved = self.intClamp;
            {
                const auto git = self.guardByExpr.find({fid2, cei});
                if (git != self.guardByExpr.end()) {
                    self.intClamp.clear();
                    for (const GuardBound& gb : git->second) {
                        const auto kk = std::make_tuple(gb.file, gb.func, gb.idx);
                        const auto itc = self.intClamp.find(kk);
                        if (itc == self.intClamp.end()) self.intClamp[kk] = {gb.lo, gb.hi};
                        else {
                            if (gb.hasLo) itc->second.first = std::max(itc->second.first, gb.lo);
                            if (gb.hasHi) itc->second.second = std::min(itc->second.second, gb.hi);
                        }
                    }
                }
            }
            const long long am = self.maxKnownStrLenOfExpr(pf2, ai, fid2, 0);
            if (am < 0) argBad = true;
            else f.argMaxLen = std::max(f.argMaxLen, am);
            const long long iv = self.maxKnownIntOfExpr(pf2, ai, fid2, 0);
            self.intClamp = clampSaved;
            if (iv < 0) argIntBad = true;
            else {
                f.argIntMax = std::max(f.argIntMax, iv);
                f.argIntMaxPart = std::max(f.argIntMaxPart, iv);  // 不动点候选：不随 argIntBad 清零
            }
            {
                std::vector<std::string> argAlts;
                const bool argTagged = self.literalAltsOfExpr(pf2, ai, fid2, 0, argAlts) && argAlts.size() >= 2;
                if (!argTagged) f.argTaggedAll = false;
                else if (!haveTagAlts) { f.tagAlts = argAlts; haveTagAlts = true; }
                else if (argAlts != f.tagAlts) f.argTaggedAll = false;
            }
            if (ai >= 0 && ai < (int)pf2.exprs.size()) {
                const Expr& ae = pf2.exprs[(size_t)ai];
                if (ae.kind == ExprKind::Name && ae.bindKind != VarBinding::Param) {
                    const std::string key = self.keyOfExpr(ae, fid2);
                    bool any = false, term = false;
                    const auto& ix2 = self.fileIndexOf(fid2);
                    const auto kit = ix2.varIdxByKey.find(key);
                    if (kit != ix2.varIdxByKey.end())
                        for (const int vi2 : kit->second) {
                            any = true;
                            if (pf2.variables[(size_t)vi2].cellTerminator) term = true;
                        }
                    if (!any || !term) f.callerTerminated = false;
                } else {
                    f.callerTerminated = false;
                }
            }
        }
    }
    if (argBad) f.argMaxLen = -1;
    if (argIntBad) f.argIntMax = -1;
    f.argIntAllKnown = !argIntBad && f.callSites > 0;
    if (f.callSites == 0) f.callerTerminated = false;
            }

            void collectBodyIndexes(std::vector<int>& bodyExprIdx, std::vector<int>& bodyVarIdx) {
    {
        std::vector<int> stack{targetFunc};
        std::vector<char> seenF(fix.exprsByFunc.size(), 0);
        while (!stack.empty()) {
            const int cf = stack.back(); stack.pop_back();
            if (cf < 0 || cf >= (int)fix.exprsByFunc.size() || seenF[(size_t)cf]) continue;
            seenF[(size_t)cf] = 1;
            for (const int ei2 : fix.exprsByFunc[(size_t)cf]) bodyExprIdx.push_back(ei2);
            for (const int vi2 : fix.varsByFunc[(size_t)cf]) bodyVarIdx.push_back(vi2);
            for (const int ch : fix.funcChildren[(size_t)cf]) stack.push_back(ch);
        }
    }
            }

            void checkEntryDead(PerfParamFacts& f, const std::vector<int>& bodyExprIdx) {
    // 入口死参数：顶层语句顺序中首次无条件写参之前没有任何读（嵌套捕获读亦算读），
    // 入口实参值不被观察，传参长度无关（写参本身仍计 written，走物化路径）。
    {
        bool readBefore = false;
        for (const int ei : bodyExprIdx)
            if (isParamName(ei) && pf.exprs[(size_t)ei].encFunc != targetFunc) readBefore = true;
        const int bodyLen = std::max(0, fn.bodyEnd - fn.bodyBegin);
        std::vector<char> nestedStmt((size_t)bodyLen, 0);
        const auto markRange = [&](int b, int e2) {
            if (b < 0) return;
            for (int i = std::max(b, fn.bodyBegin); i < std::min(e2, fn.bodyEnd) && i < (int)pf.stmts.size(); ++i)
                nestedStmt[(size_t)(i - fn.bodyBegin)] = 1;
        };
        for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
            const Stmt& s = pf.stmts[(size_t)si];
            if (s.kind == StmtKind::IfStmt) {
                markRange(s.initBegin, s.initEnd);
                markRange(s.thenBegin, s.thenEnd);
                markRange(s.elseBegin, s.elseEnd);
            } else if (s.kind == StmtKind::WhileStmt) {
                markRange(s.initBegin, s.initEnd);
                markRange(s.thenBegin, s.thenEnd);
            } else if (s.kind == StmtKind::SwitchStmt) {
                for (const SwitchCase& c : s.cases) markRange(c.begin, c.end);
            }
        }
        for (const int ch : fix.funcChildren[(size_t)targetFunc]) {
            const FunctionDecl& fn2 = pf.functions[(size_t)ch];
            markRange(fn2.bodyBegin, fn2.bodyEnd);
        }
        for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
            if (nestedStmt[(size_t)(si - fn.bodyBegin)]) continue;
            const Stmt& s = pf.stmts[(size_t)si];
            bool isWrite = false, valueReads = false;
            if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) {
                const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                if (vs.binding == VarBinding::Param && vs.slot == pi && vs.form == VarForm::Assign) {
                    isWrite = true;
                    valueReads = vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex);
                }
            }
            if (!isWrite && s.expr >= 0) {
                const Expr& x = pf.exprs[(size_t)s.expr];
                if (x.kind == ExprKind::Assign && x.a >= 0 && isParamName(rootOf(x.a))) {
                    isWrite = true;
                    valueReads = x.b >= 0 && subtreeHasParam(x.b);
                } else if (x.kind == ExprKind::ArrowSeg && x.a >= 0 && isParamName(rootOf(x.a))) {
                    isWrite = true;
                    valueReads = x.b >= 0 && subtreeHasParam(x.b);
                }
            }
            if (s.kind == StmtKind::DeleteStmt && s.deleteName == fn.params[(size_t)pi].name)
                isWrite = true;
            if (isWrite) {
                f.deadOnEntry = !readBefore && !valueReads;
                break;
            }
            bool reads = false;
            if (s.expr >= 0 && subtreeHasParam(s.expr)) reads = true;
            if (s.cond >= 0 && subtreeHasParam(s.cond)) reads = true;
            if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) {
                const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                if (vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex)) reads = true;
            }
            if (reads) { readBefore = true; break; }
        }
    }
            }

            void classifyUses(PerfParamFacts& f, const std::vector<int>& bodyExprIdx, const std::vector<int>& bodyVarIdx) {
    // targetRoots 为 ctx 字段（见 classifyStmts 后的终扫）
    for (const int ei : bodyExprIdx) {
        const Expr& x = pf.exprs[(size_t)ei];
        if (x.kind == ExprKind::Assign && x.a >= 0) {
            const int r = rootOf(x.a);
            if (r >= 0) targetRoots.insert(r);
            if (isParamName(r)) f.written = true;
            if (x.a != r && isParamName(r)) f.demanding = true;  // 下标写经参数基
            if (!isParamName(r) && x.b >= 0 && subtreeHasParam(x.b)) f.demanding = true;  // 存入他格
        } else if (x.kind == ExprKind::ArrowSeg) {
            if (x.a >= 0 && isParamName(rootOf(x.a))) f.written = true;
            else if (subtreeHasParam(ei)) f.demanding = true;
        } else if (x.kind == ExprKind::Call) {
            // 索引读（x.kind == Index 且基底为参数）不列需求读点：借终止符格
            // 按扫描得到的运行期长度取数，与顶层变量索引同规；索引写经
            // Assign 根判定计入 written。
            // 再传：传给用户函数输入参数的转发不是需求读点（指针/tag 沿链传递，
            // 内层调用点门禁再验目标计划）；内建调用（len 等）与输出实参仍计需求。
            const CallSite* csx = (x.callSite >= 0 && x.callSite < (int)pf.calls.size())
                                    ? &pf.calls[(size_t)x.callSite] : nullptr;
            const FunctionDecl* tgtFn = nullptr;
            if (csx && csx->targetFunc >= 0 && csx->targetFile >= 0 &&
                csx->targetFile < (int)self.fileCount()) {
                const ParsedFile& tpf = self.pfOf(csx->targetFile);
                if (csx->targetFunc < (int)tpf.functions.size())
                    tgtFn = &tpf.functions[(size_t)csx->targetFunc];
            }
            for (size_t j = 0; j < x.args.size(); ++j) {
                if (!subtreeHasParam(x.args[j])) continue;
                const int pj = j < x.callArgParams.size() ? x.callArgParams[j] : -1;
                const bool onward = tgtFn && pj >= 0 && pj < (int)tgtFn->params.size() &&
                                    !tgtFn->params[(size_t)pj].output;
                if (!onward) { f.demanding = true; break; }
            }
        } else if (x.kind == ExprKind::Tuple) {
            if (subtreeHasParam(ei)) f.demanding = true;
        }
    }
    for (const int vi2 : bodyVarIdx) {
        const VarStmt& vs = pf.variables[(size_t)vi2];
        if (vs.binding == VarBinding::Param && vs.slot == pi) {
            if (vs.form == VarForm::Assign) f.written = true;  // 体内赋值记录（声明记录不算写）
            continue;
        }
        if (vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex))
            f.demanding = true;  // 存入变量（逃逸出借用视图）
    }
            }

            void classifyStmts(PerfParamFacts& f) {
    for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
        const Stmt& s = pf.stmts[(size_t)si];
        if (s.kind == StmtKind::ReturnStmt) {
            if (s.expr >= 0 && subtreeHasParam(s.expr)) f.demanding = true;
        } else if (s.kind == StmtKind::DeleteStmt) {
            if (s.deleteName == fn.params[(size_t)pi].name) f.written = true;
        } else if (s.kind == StmtKind::BindStmt || s.kind == StmtKind::DestructureStmt) {
            if (s.expr >= 0 && subtreeHasParam(s.expr)) f.demanding = true;
        }
    }
            }
        };

        PerfParamFacts ExprCheckCtx::collectParamFacts(int targetFile, int targetFunc, int pi) {
            PerfParamFacts f;
            if (targetFile < 0 || targetFile >= (int)filePaths_.size()) return f;
            ParsedFile& pf = pfOf(targetFile);
            if (targetFunc < 0 || targetFunc >= (int)pf.functions.size()) return f;
            const FunctionDecl& fn = pf.functions[(size_t)targetFunc];
            if (pi < 0 || pi >= (int)fn.params.size() || fn.params[(size_t)pi].output) return f;
            // 循环深度（粗略量级）：体内 While 区间最大嵌套重数（预计算缓存，口径同旧内联扫描）
            f.loopDepth = fileIndexOf(targetFile).funcLoopDepth[(size_t)targetFunc];
            const FileIndex& fix = fileIndexOf(targetFile);
            ParamFactsCtx ctx{*this, pf, fn, targetFile, targetFunc, pi, fix};
            ctx.collectCallSites(f);
            std::vector<int> bodyExprIdx, bodyVarIdx;
            ctx.collectBodyIndexes(bodyExprIdx, bodyVarIdx);
            ctx.checkEntryDead(f, bodyExprIdx);
            ctx.classifyUses(f, bodyExprIdx, bodyVarIdx);
            ctx.classifyStmts(f);
            for (const int ei : bodyExprIdx) {
                if (!ctx.isParamName(ei)) continue;
                f.anyRead = true;
                if (!ctx.targetRoots.count(ei)) ++f.scanReads;
            }
            if (f.scanReads == 0 && !f.written && !f.demanding) f.scanReads = f.anyRead ? 1 : 0;
            return f;
        }


        PerfDecision ExprCheckCtx::paramPlan(int targetFile, int targetFunc, int pi) {
            const auto key = std::make_tuple(targetFile, targetFunc, pi);
            const auto it = paramPlanCache.find(key);
            if (it != paramPlanCache.end()) return it->second;
            if (paramPlanBusy.count(key)) return PerfDecision{};
            paramPlanBusy.insert(key);
            const PerfParamFacts facts = collectParamFacts(targetFile, targetFunc, pi);
            const PerfDecision dec = perfEval.decideParam(facts);
            paramPlanBusy.erase(key);
            paramPlanCache[key] = dec;
            if (dec.kind == ReprKind::BorrowTerminated) {
                noteParamBorrowHint(targetFile, targetFunc, pi, dec.maxLen);
            } else if (dec.kind == ReprKind::Tagged) {
                ParsedFile& pf = pfOf(targetFile);
                FunctionDecl& fn = pf.functions[(size_t)targetFunc];
                FuncParam& pm = fn.params[(size_t)pi];
                pm.paramTagged = true;
                pm.paramTagAlts = dec.tagAlts;
                pm.paramBorrowMaxLen = dec.maxLen;
            } else if (dec.kind == ReprKind::Materialized && dec.maxLen >= 0 && !dec.deadOnEntry) {
                // 写参（含条件写）/存入等物化参数：自有格按实参最大宽直接构造（内联格
                // +终止符槽），不要求实参唯一长度；条件写后读、读后写由格内容自然成立。
                ParsedFile& pf = pfOf(targetFile);
                FunctionDecl& fn = pf.functions[(size_t)targetFunc];
                FuncParam& pm = fn.params[(size_t)pi];
                pm.paramOwnMaxLen = std::max(pm.paramOwnMaxLen, dec.maxLen);
            }
            return dec;
        }

        bool ExprCheckCtx::paramBorrowFeasible(ParsedFile& pf, const Expr& e, int fid) {
            (void)pf;
            if (e.bindKind != VarBinding::Param || e.bindParam < 0) return false;
            const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
            if (tf < 0) return false;
            const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
            // 借格/tagged 扫读，或物化自有格（最大宽定格、带终止符槽）扫读均可。
            return plan.kind == ReprKind::BorrowTerminated || plan.kind == ReprKind::Tagged ||
                   (plan.kind == ReprKind::Materialized && plan.maxLen >= 0 && !plan.deadOnEntry);
        }

        void ExprCheckCtx::requirePassStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid,
                                             int targetFile, int targetFunc, int pi) {
            if (!isNativeBoundName(pf, idx, fid)) return;
            if (seqLenOfExpr(pf, idx, env, fid) >= 0) return;
            const Expr& e = pf.exprs[(size_t)idx];
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            const auto fail = [&]() {
                noteLenErr(e.location, std::string("传参") + "需要编译期已知长度: '" + nm +
                           "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
            };
            if (pi < 0) { fail(); return; }
            const PerfDecision plan = paramPlan(targetFile, targetFunc, pi);
            if (plan.deadOnEntry) return;  // 入口值不被读（先写后读）：实参长度不参与判定
            const long long amax = maxKnownStrLenOfExpr(pf, idx, fid, 0, &env);
            if (!((plan.kind == ReprKind::BorrowTerminated || plan.kind == ReprKind::Tagged ||
                   plan.kind == ReprKind::Materialized) &&
                  amax >= 0 && amax <= plan.maxLen)) {
                // 最大长度不可知（或无参数计划）才维持报错；物化参数按最大宽在被调帧
                // 直接构造自有格（内联+终止符槽、入口按当轮长度填入），条件写参后读
                // 与存入变量同理，不要求实参唯一长度。len 等需求读点在函数内另行判定。
                fail();
                return;
            }
            if (e.kind == ExprKind::Name && e.bindKind != VarBinding::Param) {
                const std::string key = keyOfExpr(e, fid);
                if (!key.empty()) {
                    std::fprintf(stderr, "internal error: string terminator slot requested: termadd:ec1390-pass\n"); std::abort();
                    for (VarStmt& vs : pf.variables)
                        if (keyOfVarLhs(vs, fid) == key) vs.cellTerminator = true;
                }
            }
            if (plan.kind == ReprKind::BorrowTerminated)
                noteParamBorrowHint(targetFile, targetFunc, pi, plan.maxLen);
        }

    }  // namespace exprcheck
}  // namespace rp::modules
