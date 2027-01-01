#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {


        void ExprCheckCtx::checkStmtOne(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
                if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
                Stmt& s = pf.stmts[(size_t)sidx];
                switch (s.kind) {
                    case StmtKind::ExprStmt: {
                        if (s.expr < 0) break;
                        Expr& root = pf.exprs[(size_t)s.expr];
                        if (root.kind == ExprKind::Name && root.callSite >= 0) {
                            const CallSite& cs = pf.calls[(size_t)root.callSite];
                            const bool localVar = root.bindKind == VarBinding::Param || root.bindKind == VarBinding::Local ||
                                                  root.bindKind == VarBinding::LoopLocal || root.bindKind == VarBinding::InitLocal ||
                                                  root.bindKind == VarBinding::PrivateGlobal;
                            if (!localVar && cs.targetFunc >= 0) {
                                root.typeSet = setOf1("none");
                                break;
                            }
                        }
                        (void)checkExpr(pf, s.expr, env, ctx.fid, false);
                        break;
                    }
                    case StmtKind::PrintStmt: {
                        const bool savedInPrint = inPrint;
                        inPrint = true;
                        try {
                            (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        } catch (...) {
                            inPrint = savedInPrint;
                            throw;
                        }
                        inPrint = savedInPrint;
                        if (s.expr >= 0) requireNameStrLen(pf, s.expr, env, ctx.fid, "打印");
                        if (s.expr >= 0 && s.expr < (int)pf.exprs.size()) {
                            // 地址值打印读点（规范 §5，用户裁定）：变量当前持有 getaddress 结果时
                            // 直接打印报错「栈字符串不可变长」；已被字面量/拷贝覆写者标记已清除、照常打印
                            const Expr& pe9 = pf.exprs[(size_t)s.expr];
                            if (pe9.kind == ExprKind::Name) {
                                const std::string pk9 = keyOfExpr(pe9, ctx.fid);
                                if (!pk9.empty() && chainAddrVal(env, pk9))
                                    throw Error(s.location, "栈字符串不可变长: '" +
                                        (pe9.parts.empty() ? std::string() : pe9.parts[0]) +
                                        "'（getaddress 的地址值不能直接打印）");
                            }
                        }
                        break;
                    }
                    case StmtKind::BindStmt:
                        (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        throw Error(s.location, "bind 语句尚未实现");
                    case StmtKind::DestructureStmt: {
                        (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        std::vector<TypeSet> elems;
                        if (s.expr >= 0 && s.expr < (int)pf.exprs.size() &&
                            pf.exprs[(size_t)s.expr].kind == ExprKind::Call) {
                            elems = callOutputSets(pf, pf.exprs[(size_t)s.expr]);
                            if (!elems.empty() && elems.size() != s.destructureNames.size())
                                throw Error(s.location, "解构目标个数与输出个数不一致");
                        } else {
                            elems = valueElemSets(pf, s.expr);
                        }
                        for (size_t i = 0; i < s.destructureNames.size(); ++i)
                            checkTarget(pf, s.destructureNames[i], env, ctx.fid,
                                        i < elems.size() ? elems[i] : TypeSet{}, s.expr, (int)i);
                        break;
                    }
                    case StmtKind::ReturnStmt: {
                        // 输出格事实汇合（与函数体尾同口径）：全部返回点一致才保留
                        if (ctx.funcIdx >= 0 && ctx.funcIdx < (int)retSeqs[(size_t)ctx.fid].size()) {
                            const FunctionDecl& rfn = pf.functions[(size_t)ctx.funcIdx];
                            size_t oi = 0;
                            for (size_t pi = 0; pi < rfn.params.size(); ++pi) {
                                if (!rfn.params[pi].output) continue;
                                const std::string key = "L" + std::to_string(ctx.fid) + ":" +
                                    std::to_string(ctx.funcIdx) + ":" + std::to_string(pi);
                                joinSeqFact(retSeqs[(size_t)ctx.fid][(size_t)ctx.funcIdx], chainSeq(env, key));
                                if (oi < retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx].size())
                                    joinSeqFact(retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx][oi], chainSeq(env, key));
                                ++oi;
                            }
                        }
                        break;   // 单独 ↑ 返回：无表达式可查，输出格已由赋值语句写好
                    }
                    case StmtKind::DeleteStmt:
                        break;   // delete 名：释放与警告在收尾扫描中处理
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt:
                        if (s.varIndex >= 0) checkVarStmt(pf, pf.variables[(size_t)s.varIndex], env, ctx.fid);
                        break;
                    case StmtKind::IfStmt:
                        checkIfStmt(pf, sidx, env, ctx);
                        break;

                    case StmtKind::WhileStmt:
                        checkWhileStmt(pf, sidx, env, ctx);
                        break;

                    case StmtKind::SwitchStmt:
                        checkSwitchStmt(pf, sidx, env, ctx);
                        break;
                }
        }

        void ExprCheckCtx::checkIfStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            // 死分支表达式盖章：decidable 未走的一侧不被检查（typeSet 空），盖 dead 标记供
            // CodegenKinds 累积时跳过空 typeSet 的判坏（否则死分支里的读写会把活格误判 Dyn）。
            const auto stampDeadRange = [&](int b, int e2) {
                std::vector<int> stack;
                const auto pushE = [&](int ei) { if (ei >= 0 && ei < (int)pf.exprs.size()) stack.push_back(ei); };
                for (int i = b; i < e2 && i >= 0 && i < (int)pf.stmts.size(); ++i) {
                    const Stmt& stw = pf.stmts[(size_t)i];
                    pf.stmts[(size_t)i].dead = true;  // 语句级死标记：发射跳过整条语句
                    pushE(stw.cond); pushE(stw.expr); pushE(stw.rangeVarExpr);
                    for (int ri : stw.rangeEnds) pushE(ri);
                    for (int dn : stw.destructureNames) pushE(dn);
                    for (const SwitchCase& cs3 : stw.cases) for (int ei : cs3.exprs) pushE(ei);
                    if (stw.varIndex >= 0 && stw.varIndex < (int)pf.variables.size()) {
                        const VarStmt& vs2 = pf.variables[(size_t)stw.varIndex];
                        pushE(vs2.exprIndex); pushE(vs2.addrTargetExpr);
                    }
                }
                while (!stack.empty()) {
                    const int ei = stack.back(); stack.pop_back();
                    Expr& ex = pf.exprs[(size_t)ei];
                    if (ex.dead) continue;
                    ex.dead = true;
                    pushE(ex.a); pushE(ex.b);
                    for (int ai : ex.args) pushE(ai);
                }
            };
            // 覆盖层链：chain/s2/分支 env 皆子层（读回退、写只进本层），各支检查完即时合并进 merged；
            // else-if 切换时把累积 env 摊平进 chain（原整表拷贝+ends 全量合并在多分支×多局部时为平方）
            TypeEnv merged;
            bool branchResolved = false;   // 可决定分支已覆盖语义直落 env，末尾不再 join 汇合
            merged.base = &env;   // 子层累积各支改动，末尾一次折回 env（原每分支整表拷贝在多局部时为平方）
            TypeEnv chain;
            chain.base = &env;
            int cur = sidx;
            for (;;) {
                Stmt& cs = pf.stmts[(size_t)cur];
                TypeEnv s2;
                s2.base = &chain;
                if (cs.initBegin >= 0) checkStmtList(pf, cs.initBegin, cs.initEnd, s2, ctx);
                const TypeSet condSet = checkExpr(pf, cs.cond, s2, ctx.fid, true);
                if (cs.cond >= 0) requireNameStrLen(pf, cs.cond, s2, ctx.fid, "判断");
                requireBool(pf, cs.cond, condSet, cs.cond >= 0 && cs.cond < (int)pf.exprs.size()
                                         ? pf.exprs[(size_t)cs.cond].location : cs.location);
                const int dec = decidableBoolEnv(pf, cs.cond, s2, ctx.fid);
                const Guard g = extractGuard(pf, cs.cond, env, ctx.fid);
                TypeEnv thenEnv;
                thenEnv.base = &s2;
                applyGuard(pf, thenEnv, ctx.fid, g, true);
                TypeEnv elseBase;
                elseBase.base = &s2;   // 累积链：前链 init 已在 s2 里
                applyGuard(pf, elseBase, ctx.fid, g, false);
                const bool isElseIf = cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                                      cs.elseBegin < (int)pf.stmts.size() &&
                                      pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt;
                if (dec == 1) {
                    if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                    // 分支消解（第 8 篇 \0 条）：条件编译期可决定时只走一支，以覆盖语义落 env，跳过末尾汇合
                    if (cs.elseBegin >= 0) stampDeadRange(cs.elseBegin, stmtSpanEnd(pf.stmts, cur));  // 未走的 else 链（else-if 余部一并）盖章
                    overwriteEnvFrom(env, thenEnv);
                    branchResolved = true;
                    break;   // 后续分支走不到，不汇合
                }
                if (dec == 0) {
                    if (cs.thenBegin >= 0) stampDeadRange(cs.thenBegin, cs.thenEnd);  // 未走的 then 分支盖章（else-if 时同样不走）
                    if (isElseIf) { flattenTypeEnvInto(chain, s2, &env); cur = cs.elseBegin; continue; }
                    if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, s2, ctx);
                    overwriteEnvFrom(env, s2);
                    branchResolved = true;
                    break;
                }
                if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                mergeEnvInto(merged, thenEnv);
                if (isElseIf) { flattenTypeEnvInto(chain, elseBase, &env); cur = cs.elseBegin; continue; }
                if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, elseBase, ctx);
                mergeEnvInto(merged, elseBase);
                break;
            }
            if (!branchResolved) mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkWhileStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            TypeEnv s2;   // 覆盖层子 env：init/条件写只进本层，体 env 皆其子层（原整表拷贝在多循环×多局部时为平方）
            s2.base = &env;
            if (s.initBegin >= 0) checkStmtList(pf, s.initBegin, s.initEnd, s2, ctx);
            if (stmtIsOnce(s)) {
                // while{} 只跑一遍：初始化后体内顺序检查一遍并汇合（无条件、无回边）
                TypeEnv bodyEnv;
                bodyEnv.base = &s2;
                if (s.thenBegin >= 0) checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, ctx);
                TypeEnv merged;
                merged.base = &env;
                mergeEnvInto(merged, s2);
                mergeEnvInto(merged, bodyEnv);
                mergeEnvInto(env, merged);
                return;
            }
            if (!s.rangeVar.empty()) {
                TypeSet endsUnion;
                for (const int ei : s.rangeEnds)
                    setUnionInto(endsUnion, checkExpr(pf, ei, s2, ctx.fid, true));
                if (s.rangeVarExpr >= 0) {
                    const std::string key = keyOfExpr(pf.exprs[(size_t)s.rangeVarExpr], ctx.fid);
                    if (!key.empty()) { s2[key] = endsUnion; intErase(s2, key); elemErase(s2, key); }
                }
            } else {
                requireBool(pf, s.cond, checkExpr(pf, s.cond, s2, ctx.fid, true),
                            s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                ? pf.exprs[(size_t)s.cond].location : s.location);
                if (s.cond >= 0) requireNameStrLen(pf, s.cond, s2, ctx.fid, "判断");
            }
            TypeEnv cur;
            cur.base = &s2;
            // 回边确定性：循环体内被赋值的键在回边处编译期不可确定（迭代次数由运行期决定），
            // 精确整数值先行失效（死标记挡 s2 回退链）；体内先赋值后使用仍可由该赋值重新建立精确值。
            {
                int blo = 0x7fffffff, bhi = -1;
                for (int si = s.thenBegin; si >= 0 && si < s.thenEnd && si < (int)pf.stmts.size(); ++si) {
                    const int ln = pf.stmts[(size_t)si].location.line;
                    if (ln < blo) blo = ln;
                    if (ln > bhi) bhi = ln;
                }
                if (bhi >= blo) {
                    std::set<std::string> assigned;
                    for (const VarStmt& vs : pf.variables) {
                        if (vs.enclosingFunc != ctx.funcIdx) continue;
                        if (vs.location.line < blo || vs.location.line > bhi) continue;
                        const std::string k = keyOfVarLhs(vs, ctx.fid);
                        if (!k.empty()) assigned.insert(k);
                    }
                    for (const Expr& e : pf.exprs) {
                        if (e.encFunc != ctx.funcIdx || e.kind != ExprKind::ArrowSeg || e.a < 0 ||
                            e.a >= (int)pf.exprs.size()) continue;
                        if (e.location.line < blo || e.location.line > bhi) continue;
                        const Expr& ae = pf.exprs[(size_t)e.a];
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                            const std::string k = keyOfExpr(ae, ctx.fid);
                            if (!k.empty()) assigned.insert(k);
                        }
                    }
                    for (const std::string& k : assigned) intErase(cur, k);
                }
            }
            // 回边重查两遍仅限最外三层 while（wdepth<=2）：更深层一遍，使嵌套总成本 O(2^3·深度)=线性，
            // 而非「第一遍 recheck=0 全深度下钻」的平方；单层/浅层嵌套的两遍类型汇合语义不变
            const int loopPasses = (ctx.recheck == 0 && ctx.wdepth <= 2) ? 2 : 1;
            for (int iter = 0; iter < loopPasses; ++iter) {
                TypeEnv bodyEnv;
                bodyEnv.base = &cur;
                if (s.thenBegin >= 0) {
                    WalkCtx bodyCtx = ctx;
                    ++bodyCtx.wdepth;
                    if (iter == 0) {
                        checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                    } else {
                        ++bodyCtx.recheck;
                        checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                    }
                }
                const bool mergedChanged = mergeEnvInto(cur, bodyEnv);
                if (s.rangeVar.empty() && iter == 0)
                    requireBool(pf, s.cond, checkExpr(pf, s.cond, cur, ctx.fid, true),
                                s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                    ? pf.exprs[(size_t)s.cond].location : s.location);
                if (!mergedChanged) break;  // 合并未改变 env：第二遍输入与第一遍相同、内层已按两遍查过，重复检查必同结果（嵌套 while 由平方降线性）
            }
            TypeEnv merged;
            merged.base = &env;
            mergeEnvInto(merged, s2);
            mergeEnvInto(merged, cur);
            mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkSwitchStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            const TypeSet opSet = checkExpr(pf, s.expr, env, ctx.fid, true);
            if (s.expr >= 0) requireNameStrLen(pf, s.expr, env, ctx.fid, "分支");
            TypeEnv merged;   // 各 case 以覆盖层子 env 独立检查、只合并子层改动键（原整表拷贝+全量合并在多 case×多局部时为平方）
            merged.base = &env;
            for (auto& cs2 : s.cases) {
                TypeEnv caseEnv;
                caseEnv.base = &env;
                for (const int ei : cs2.exprs) {
                    const TypeSet csSet = checkExpr(pf, ei, caseEnv, ctx.fid, true);
                    // 单个候选且为布尔表达式时看真假（第 6 篇），不做相等成员对校验
                    const bool truthy = cs2.exprs.size() == 1 && !csSet.empty() &&
                        std::all_of(csSet.begin(), csSet.end(), [](const std::string& m) { return m == "bool"; });
                    if (!truthy) {
                        const Expr* oe = s.expr >= 0 && s.expr < (int)pf.exprs.size() ? &pf.exprs[(size_t)s.expr] : nullptr;
                        (void)checkPairs(BinOpX::Eq, opSet, csSet, oe, &pf.exprs[(size_t)ei],
                                         pf.exprs[(size_t)ei].location);
                    }
                }
                if (cs2.begin >= 0) checkStmtList(pf, cs2.begin, cs2.end, caseEnv, ctx);
                mergeEnvInto(merged, caseEnv);
            }
            mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkStmtList(ParsedFile& pf, int b, int e2, TypeEnv& env, const WalkCtx& ctx) {
            // 直接子节点迭代：嵌套语句由父语句处理负责走其子树，扁平逐个访问随深度指数重复
            for (int i = b; i < e2;) {
                checkStmtOne(pf, i, env, ctx);
                const int nx = stmtSpanEnd(pf.stmts, i);
                i = nx > i ? nx : i + 1;
            }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
