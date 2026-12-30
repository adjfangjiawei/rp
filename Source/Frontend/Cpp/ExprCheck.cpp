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




        // ---- 变量记录检查（值类型流进左值格；导入与 extern 声明不更新）----
        const auto checkVarStmt = [&](ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid) {
            TypeSet vset;
            switch (vs.valueKind) {
                case VarValueKind::ImplicitNone:
                case VarValueKind::NoneLit:
                    vset = setOf1("none");
                    break;
                case VarValueKind::TrueLit:
                case VarValueKind::FalseLit:
                    vset = setOf1("bool");
                    break;
                case VarValueKind::BasicLit: {
                    Expr tmp;
                    tmp.basicKind = vs.basicKind;
                    tmp.basicType = vs.basicType;
                    vset = literalTypeOf(tmp);
                    break;
                }
                case VarValueKind::Ref:
                    vset = envGet(env, ectx.keyOfVarValue(vs, fid));
                    break;
                case VarValueKind::Expr:
                    vset = vs.exprIndex >= 0 ? ectx.checkExpr(pf, vs.exprIndex, env, fid, true) : TypeSet{};
                    break;
            }
            if (vs.clearValue) vset = setOf1("none");
            // 第 8 篇通则补形态：把自拼接结果写回同一栈上单名变量（s=s+"x"）与 ↑/←←← 写回同罪，
            // 编译期报错。只读参加拼接（print s+"x"）或写回收别的变量（t=s+"x"）不拦——那是实现
            // 问题，前提是运行期不因此给栈上变量本身带来额外开销（08 篇"对栈上变量做拼接"）。
            if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && !vs.clearValue &&
                vs.lhsParts.size() == 1 &&
                (vs.binding == VarBinding::Local || vs.binding == VarBinding::Param ||
                 vs.binding == VarBinding::LoopLocal || vs.binding == VarBinding::InitLocal ||
                 vs.binding == VarBinding::BlockGlobal)) {
                bool varLen = false;
                for (const std::string& m : vset) {
                    const TKind tk = parseTypeName(m).kind;
                    if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                }
                const std::string tkey = ectx.keyOfVarLhs(vs, fid);
                if (!varLen && !tkey.empty()) {
                    if (const auto tv = chainTypeOf(env, tkey)) {
                        const TKind tk = parseTypeName(*tv).kind;
                        if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                    }
                }
                if (varLen && !tkey.empty()) {
                    bool hit = false;
                    std::vector<std::pair<int, bool>> work;
                    work.emplace_back(vs.exprIndex, false);
                    while (!work.empty() && !hit) {
                        const auto [idx, underAdd] = work.back();
                        work.pop_back();
                        if (idx < 0 || idx >= (int)pf.exprs.size()) continue;
                        const Expr& cur = pf.exprs[(size_t)idx];
                        if (underAdd && cur.kind == ExprKind::Name && ectx.keyOfExpr(cur, fid) == tkey) { hit = true; break; }
                        const bool childAdd = underAdd ||
                            (cur.kind == ExprKind::Binary && (BinOp)cur.op == BinOp::Add);
                        if (cur.a >= 0) work.emplace_back(cur.a, childAdd);
                        if (cur.b >= 0) work.emplace_back(cur.b, childAdd);
                        for (const int ai : cur.args) work.emplace_back(ai, childAdd);
                    }
                    if (hit && !ectx.heapKeysByFile[(size_t)fid].count(tkey))
                        throw Error(pf.exprs[(size_t)vs.exprIndex].location,
                                    "栈上变量不能进行变长操作: '" + vs.name + "'（第 8 篇）");
                }
            }
            if (vs.form == VarForm::ImportBind || vs.form == VarForm::ExternDecl) return;
            const std::string key = ectx.keyOfVarLhs(vs, fid);
            if (vs.weak && vs.form == VarForm::Assign) {
                // weak 只能引用已声明的堆变量；普通变量/未声明名都会在这里被拒（字面量已在解析层拒）。
                const std::string vk = vs.valueKind == VarValueKind::Ref ? ectx.keyOfVarValue(vs, fid) : std::string{};
                if (vk.empty() || !ectx.allHeapKeys.count(vk))
                    throw Error(vs.location, "weak 是弱引用，只能引用已有的堆变量");
            }
            // 取值事实（序列/整数/元素序列）统一计算：真全局一致保留、其余直写覆盖
            std::optional<KnownSeq> ks;
            std::optional<long long> iv;
            std::vector<std::optional<KnownSeq>> elems;
            bool hasElems = false;
            if (!vs.clearValue) {
                if (vs.valueKind == VarValueKind::BasicLit &&
                    (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes) &&
                    vs.textValue.size() <= (size_t)(1 << 20)) {
                    KnownSeq sq;
                    sq.lo = 0;
                    sq.hi = (long long)vs.textValue.size() - 1;
                    sq.hasBytes = true;
                    sq.bytes.assign(vs.textValue.begin(), vs.textValue.end());
                    ks = sq;
                } else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int) {
                    try { iv = std::stoll(vs.intText); } catch (...) { iv = std::nullopt; }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = ectx.keyOfVarValue(vs, fid);
                    if (!vk.empty()) {
                        ks = chainSeq(env, vk);
                        iv = chainInt(env, vk);
                        if (const auto ev = chainElems(env, vk)) { elems = *ev; hasElems = true; }
                    }
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    ks = ectx.knownSeqOfExpr(pf, vs.exprIndex, env, fid);
                    iv = ectx.knownIntOfExpr(pf, vs.exprIndex, env, fid);
                    elems = ectx.elemSeqsOfExpr(pf, vs.exprIndex, env, fid);
                    hasElems = true;
                }
            }
            vs.knownStrLen = ks ? (ks->hi - ks->lo + 1) : -1;
            if (!key.empty() && vs.binding == VarBinding::TrueGlobal) {
                setUnionInto(env[key], vset);
                if (ks) {
                    const auto cur = chainSeq(env, key);
                    if (cur && *cur == *ks) { /* 一致：保留 */ }
                    else if (!cur && !env.deadSeqs.count(key)) env.seqs[key] = *ks;
                    else seqErase(env, key);
                } else seqErase(env, key);
                if (iv) {
                    const auto cur = chainInt(env, key);
                    if (cur && *cur == *iv) { /* 一致：保留 */ }
                    else if (!cur && !env.deadInts.count(key)) env.ints[key] = *iv;
                    else intErase(env, key);
                } else intErase(env, key);
                if (hasElems) {
                    const auto cur = chainElems(env, key);
                    if (cur && *cur == elems) { /* 一致：保留 */ }
                    else if (!cur && !env.deadElemSeqs.count(key)) env.elemSeqs[key] = elems;
                    else elemErase(env, key);
                } else elemErase(env, key);
            }
            if (!key.empty() && vs.binding != VarBinding::TrueGlobal) {
                env[key] = vset;
                // typeOf 出处维护：被赋值的变量若是某 type() 存放的来源，旧出处失效；
                // 本次值是 type(谁)（或另一个 type() 存放变量的拷贝）时才记新出处
                typeOfEraseValue(env, key);
                ectx.typeOfErase(env, key);
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    const Expr& ve = pf.exprs[(size_t)vs.exprIndex];
                    if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "type" &&
                        ve.args.size() == 1) {
                        const std::string sk = ectx.keyOfExpr(pf.exprs[(size_t)ve.args[0]], fid);
                        if (!sk.empty() && sk != key) ectx.typeOfSet(env, key, sk);
                    } else if (ve.kind == ExprKind::Name) {
                        const auto tv = chainTypeOf(env, ectx.keyOfExpr(ve, fid));
                        if (tv) ectx.typeOfSet(env, key, *tv);
                    }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const auto tv = chainTypeOf(env, ectx.keyOfVarValue(vs, fid));
                    if (tv) ectx.typeOfSet(env, key, *tv);
                }
                if (ks) env.seqs[key] = *ks; else seqErase(env, key);
                if (iv) env.ints[key] = *iv; else intErase(env, key);
                if (hasElems) env.elemSeqs[key] = elems; else elemErase(env, key);
            }
            // 字面量绑定格定宽：编译期已知长度超过格宽即报错（写入会越过池格边界，第 8 篇）
            if (!key.empty() && ks && vs.binding == VarBinding::LiteralGlobal &&
                vset.size() == 1 && (vset[0] == "string" || vset[0] == "bytes")) {
                long long width = -1;
                for (const VarStmt& w : pf.variables)
                    if (w.addrAliased && w.binding == VarBinding::LiteralGlobal &&
                        w.cellName == vs.cellName && w.cellFile == vs.cellFile &&
                        w.addrTargetExpr >= 0 && w.addrTargetExpr < (int)pf.exprs.size()) {
                        const Expr& te2 = pf.exprs[(size_t)w.addrTargetExpr];
                        if (te2.kind == ExprKind::Literal) width = (long long)te2.textValue.size();
                    }
                if (width >= 0 && seqLenOf(*ks) > width)
                    ectx.noteLenErr(vs.location,
                               "赋值长度超过字面量格宽度，无法存入变量 '" + vs.name + "'（第 8 篇）");
            }
            // 存入原生字符串格（单 string 型、非堆变量、非专有全局）须编译期已知长度（第 8 篇）
            if (!key.empty() && !ks && !vs.clearValue && !vs.heap && !vs.addrBind &&
                vs.binding != VarBinding::PrivateGlobal &&
                !ectx.heapKeysByFile[(size_t)fid].count(key) &&
                vset.size() == 1 && vset[0] == "string" &&
                (vs.valueKind == VarValueKind::Expr || vs.valueKind == VarValueKind::Ref ||
                 vs.valueKind == VarValueKind::BasicLit))
                ectx.noteLenErr(vs.location,
                           "字符串长度编译期未知，不能存入变量 '" + vs.name + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
        };

        // ---- 类型守卫：type(a)=="T" / type(a)!="T"（第 2 篇）----
        struct Guard {
            bool present = false;
            std::string envKey;   // 被收窄变量的 env 键
            std::string typeName;
            bool eq = true;
        };
        const auto extractGuard = [&](ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) -> Guard {
            Guard g;
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return g;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind != ExprKind::Compare || e.args.size() != 2 || e.ops.size() != 1) return g;
            const CmpOp op = (CmpOp)e.ops[0];
            if (op != CmpOp::Eq && op != CmpOp::Ne) return g;
            // 一侧须能静态确定是 type(谁)：直接的 type() 调用，或存了 type(谁) 的变量（守卫隔一层）
            const auto sideKeyOf = [&](int idx) -> std::string {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
                const Expr& c = pf.exprs[(size_t)idx];
                if (c.kind == ExprKind::Call && c.parts.size() == 1 && c.parts[0] == "type" && c.args.size() == 1)
                    return ectx.keyOfExpr(pf.exprs[(size_t)c.args[0]], fid);
                if (c.kind == ExprKind::Name) {
                    const std::string k = ectx.keyOfExpr(c, fid);
                    const auto tv = k.empty() ? std::nullopt : chainTypeOf(env, k);
                    if (tv) return *tv;
                }
                return {};
            };
            const auto trySide = [&](int callIdx, int litIdx) -> bool {
                const std::string k = sideKeyOf(callIdx);
                if (k.empty()) return false;
                const Expr& l = pf.exprs[(size_t)litIdx];
                if (l.kind != ExprKind::Literal || l.basicKind != BasicKind::String) return false;
                g.present = true;
                g.envKey = k;
                g.typeName = l.textValue;
                g.eq = op == CmpOp::Eq;
                return true;
            };
            const bool guardHit = trySide(e.args[0], e.args[1]) || trySide(e.args[1], e.args[0]);
            (void)guardHit;
            return g;
        };
        const auto applyGuard = [&](ParsedFile& pf, TypeEnv& env, int fid, const Guard& g, bool positive) {
            (void)pf; (void)fid;
            if (!g.present || g.envKey.empty()) return;
            const std::string& key = g.envKey;
            const bool keepOnly = g.eq == positive;   // 正向取等号支：只剩该类型；负向（!= 的 then / == 的 else）：排除该类型
            TypeSet& cur = env[key];
            if (keepOnly) {
                if (!cur.empty() && !setContains(cur, g.typeName)) cur = {};
                else cur = setOf1(g.typeName);
            } else {
                cur.erase(std::remove(cur.begin(), cur.end(), g.typeName), cur.end());
            }
        };
        const auto decidableBool = [&](ParsedFile& pf, int condIdx) -> int {
            // -1 不定 / 0 假 / 1 真（字面量布尔条件，分支不汇合）
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
            return -1;
        };

        struct WCtx { int fid; int funcIdx; int recheck = 0; int wdepth = 0; };  // recheck：已处于外层循环回边第二遍重查的层数；wdepth：while 嵌套层数（回边两遍深度封顶用）
        std::function<void(ParsedFile&, int, int, TypeEnv&, const WCtx&)> checkStmtList;
        const std::function<void(ParsedFile&, int, TypeEnv&, const WCtx&)> checkStmtOne =
            [&](ParsedFile& pf, int sidx, TypeEnv& env, const WCtx& ctx) {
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
                        (void)ectx.checkExpr(pf, s.expr, env, ctx.fid, false);
                        break;
                    }
                    case StmtKind::PrintStmt:
                        (void)ectx.checkExpr(pf, s.expr, env, ctx.fid, true);
                        if (s.expr >= 0) ectx.requireNameStrLen(pf, s.expr, env, ctx.fid, "打印");
                        break;
                    case StmtKind::BindStmt:
                        (void)ectx.checkExpr(pf, s.expr, env, ctx.fid, true);
                        throw Error(s.location, "bind 语句尚未实现");
                    case StmtKind::DestructureStmt: {
                        (void)ectx.checkExpr(pf, s.expr, env, ctx.fid, true);
                        std::vector<TypeSet> elems;
                        if (s.expr >= 0 && s.expr < (int)pf.exprs.size() &&
                            pf.exprs[(size_t)s.expr].kind == ExprKind::Call) {
                            elems = ectx.callOutputSets(pf, pf.exprs[(size_t)s.expr]);
                            if (!elems.empty() && elems.size() != s.destructureNames.size())
                                throw Error(s.location, "解构目标个数与输出个数不一致");
                        } else {
                            elems = ectx.valueElemSets(pf, s.expr);
                        }
                        for (size_t i = 0; i < s.destructureNames.size(); ++i)
                            ectx.checkTarget(pf, s.destructureNames[i], env, ctx.fid,
                                        i < elems.size() ? elems[i] : TypeSet{}, s.expr, (int)i);
                        break;
                    }
                    case StmtKind::ReturnStmt: {
                        // 输出格事实汇合（与函数体尾同口径）：全部返回点一致才保留
                        if (ctx.funcIdx >= 0 && ctx.funcIdx < (int)ectx.retSeqs[(size_t)ctx.fid].size()) {
                            const FunctionDecl& rfn = pf.functions[(size_t)ctx.funcIdx];
                            size_t oi = 0;
                            for (size_t pi = 0; pi < rfn.params.size(); ++pi) {
                                if (!rfn.params[pi].output) continue;
                                const std::string key = "L" + std::to_string(ctx.fid) + ":" +
                                    std::to_string(ctx.funcIdx) + ":" + std::to_string(pi);
                                ectx.joinSeqFact(ectx.retSeqs[(size_t)ctx.fid][(size_t)ctx.funcIdx], chainSeq(env, key));
                                if (oi < ectx.retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx].size())
                                    ectx.joinSeqFact(ectx.retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx][oi], chainSeq(env, key));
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
                    case StmtKind::IfStmt: {
                        // 覆盖层链：chain/s2/分支 env 皆子层（读回退、写只进本层），各支检查完即时合并进 merged；
                        // else-if 切换时把累积 env 摊平进 chain（原整表拷贝+ends 全量合并在多分支×多局部时为平方）
                        TypeEnv merged;
                        merged.base = &env;   // 子层累积各支改动，末尾一次折回 env（原每分支整表拷贝在多局部时为平方）
                        TypeEnv chain;
                        chain.base = &env;
                        int cur = sidx;
                        for (;;) {
                            Stmt& cs = pf.stmts[(size_t)cur];
                            TypeEnv s2;
                            s2.base = &chain;
                            if (cs.initBegin >= 0) checkStmtList(pf, cs.initBegin, cs.initEnd, s2, ctx);
                            const TypeSet condSet = ectx.checkExpr(pf, cs.cond, s2, ctx.fid, true);
                            if (cs.cond >= 0) ectx.requireNameStrLen(pf, cs.cond, s2, ctx.fid, "判断");
                            requireBool(pf, cs.cond, condSet, cs.cond >= 0 && cs.cond < (int)pf.exprs.size()
                                                     ? pf.exprs[(size_t)cs.cond].location : cs.location);
                            const int dec = decidableBool(pf, cs.cond);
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
                                ectx.mergeEnvInto(merged, thenEnv);
                                break;   // 后续分支走不到，不汇合
                            }
                            if (dec == 0) {
                                if (isElseIf) { flattenTypeEnvInto(chain, s2, &env); cur = cs.elseBegin; continue; }
                                if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, s2, ctx);
                                ectx.mergeEnvInto(merged, s2);
                                break;
                            }
                            if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                            ectx.mergeEnvInto(merged, thenEnv);
                            if (isElseIf) { flattenTypeEnvInto(chain, elseBase, &env); cur = cs.elseBegin; continue; }
                            if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, elseBase, ctx);
                            ectx.mergeEnvInto(merged, elseBase);
                            break;
                        }
                        ectx.mergeEnvInto(env, merged);
                        break;
                    }
                    case StmtKind::WhileStmt: {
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
                            ectx.mergeEnvInto(merged, s2);
                            ectx.mergeEnvInto(merged, bodyEnv);
                            ectx.mergeEnvInto(env, merged);
                            break;
                        }
                        if (!s.rangeVar.empty()) {
                            TypeSet endsUnion;
                            for (const int ei : s.rangeEnds)
                                setUnionInto(endsUnion, ectx.checkExpr(pf, ei, s2, ctx.fid, true));
                            if (s.rangeVarExpr >= 0) {
                                const std::string key = ectx.keyOfExpr(pf.exprs[(size_t)s.rangeVarExpr], ctx.fid);
                                if (!key.empty()) { s2[key] = endsUnion; intErase(s2, key); elemErase(s2, key); }
                            }
                        } else {
                            requireBool(pf, s.cond, ectx.checkExpr(pf, s.cond, s2, ctx.fid, true),
                                        s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                            ? pf.exprs[(size_t)s.cond].location : s.location);
                            if (s.cond >= 0) ectx.requireNameStrLen(pf, s.cond, s2, ctx.fid, "判断");
                        }
                        TypeEnv cur;
                        cur.base = &s2;
                        // 回边重查两遍仅限最外三层 while（wdepth<=2）：更深层一遍，使嵌套总成本 O(2^3·深度)=线性，
                        // 而非「第一遍 recheck=0 全深度下钻」的平方；单层/浅层嵌套的两遍类型汇合语义不变
                        const int loopPasses = (ctx.recheck == 0 && ctx.wdepth <= 2) ? 2 : 1;
                        for (int iter = 0; iter < loopPasses; ++iter) {
                            TypeEnv bodyEnv;
                            bodyEnv.base = &cur;
                            if (s.thenBegin >= 0) {
                                WCtx bodyCtx = ctx;
                                ++bodyCtx.wdepth;
                                if (iter == 0) {
                                    checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                                } else {
                                    ++bodyCtx.recheck;
                                    checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                                }
                            }
                            const bool mergedChanged = ectx.mergeEnvInto(cur, bodyEnv);
                            if (s.rangeVar.empty() && iter == 0)
                                requireBool(pf, s.cond, ectx.checkExpr(pf, s.cond, cur, ctx.fid, true),
                                            s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                                ? pf.exprs[(size_t)s.cond].location : s.location);
                            if (!mergedChanged) break;  // 合并未改变 env：第二遍输入与第一遍相同、内层已按两遍查过，重复检查必同结果（嵌套 while 由平方降线性）
                        }
                        TypeEnv merged;
                        merged.base = &env;
                        ectx.mergeEnvInto(merged, s2);
                        ectx.mergeEnvInto(merged, cur);
                        ectx.mergeEnvInto(env, merged);
                        break;
                    }
                    case StmtKind::SwitchStmt: {
                        const TypeSet opSet = ectx.checkExpr(pf, s.expr, env, ctx.fid, true);
                        if (s.expr >= 0) ectx.requireNameStrLen(pf, s.expr, env, ctx.fid, "分支");
                        TypeEnv merged;   // 各 case 以覆盖层子 env 独立检查、只合并子层改动键（原整表拷贝+全量合并在多 case×多局部时为平方）
                        merged.base = &env;
                        for (auto& cs2 : s.cases) {
                            TypeEnv caseEnv;
                            caseEnv.base = &env;
                            for (const int ei : cs2.exprs) {
                                const TypeSet csSet = ectx.checkExpr(pf, ei, caseEnv, ctx.fid, true);
                                // 单个候选且为布尔表达式时看真假（第 6 篇），不做相等成员对校验
                                const bool truthy = cs2.exprs.size() == 1 && !csSet.empty() &&
                                    std::all_of(csSet.begin(), csSet.end(), [](const std::string& m) { return m == "bool"; });
                                if (!truthy) {
                                    const Expr* oe = s.expr >= 0 && s.expr < (int)pf.exprs.size() ? &pf.exprs[(size_t)s.expr] : nullptr;
                                    (void)ectx.checkPairs(BinOpX::Eq, opSet, csSet, oe, &pf.exprs[(size_t)ei],
                                                     pf.exprs[(size_t)ei].location);
                                }
                            }
                            if (cs2.begin >= 0) checkStmtList(pf, cs2.begin, cs2.end, caseEnv, ctx);
                            ectx.mergeEnvInto(merged, caseEnv);
                        }
                        ectx.mergeEnvInto(env, merged);
                        break;
                    }
                }
            };
        checkStmtList = [&](ParsedFile& pf, int b, int e2, TypeEnv& env, const WCtx& ctx) {
            // 直接子节点迭代：嵌套语句由父语句处理负责走其子树，扁平逐个访问随深度指数重复
            for (int i = b; i < e2;) {
                checkStmtOne(pf, i, env, ctx);
                const int nx = stmtSpanEnd(pf.stmts, i);
                i = nx > i ? nx : i + 1;
            }
        };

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
        const auto walkMixed = [&](ParsedFile& pf, int funcIdx, int bodyB, int bodyE, TypeEnv& env, const WCtx& ctx) {
            (void)bodyB; (void)bodyE;  // 根表已按驱动口径预计算
            for (const Ev& ev : rootEvents[(size_t)ctx.fid][(size_t)funcIdx + 1]) {
                if (ev.rank == 0) checkVarStmt(pf, pf.variables[(size_t)ev.idx], env, ctx.fid);
                else checkStmtOne(pf, ev.idx, env, ctx);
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
                    walkMixed(pf, -1, -1, -1, env, WCtx{fid, -1});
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
                    const WCtx ctx{fid, fi};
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
