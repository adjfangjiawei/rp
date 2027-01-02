#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {


        // 阶段三：编译期已知内容求值与参数事实传播（原 computeKinds 内联段）
        void KindsEmitter::kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                        std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                        std::vector<Edge>& edges) {
            // ---- 编译期已知内容求值（任意文件）：字面量/拼接/单 ↑ 重复、自重复，与 constStringOfExpr 同口径 ----
            KnownState ks(&em_.constIntByKey);
            for (int fid = 0; fid < em_.filePathsSize(); ++fid)
                kindsKnownContentFile(ks, cells, slots, paramIn, nameKeys, indexBases, edges, fid);
            // 直调实参长度事实后修复（扫描后统一回填）：
            // 扫描期直调累积对普通名实参 constStrPF 不可解即判 strInlineBad（全局格名、形参名链皆然，
            // 且形参链在扫描序下有时序问题）——扫描完成后按来源 Acc（格/槽/paramIn）逐参数重算：
            // 全部贡献实参长度皆已知（字面量/constStr/虚重复基底/来源 Acc 定长且未判坏）时取最大宽清判坏，
            // 任一未知维持判坏；形参链多轮固定点传播。间接候选站点由下方候选块按来源 paramIn 同口径处理，
            // 本回填在先喂入其来源形参事实（如 apply.v 经普通名实参站点喂入后，inc/dec 候选参数随之定长）
            {
                struct Contrib46 { int fid; int argIdx; };
                std::map<std::string, std::vector<Contrib46>> contribs;
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (const CallSite& cs : pf2.calls) {
                        if (cs.targetFunc < 0 || cs.targetFile < 0 || cs.exprIndex < 0 ||
                            cs.exprIndex >= (int)pf2.exprs.size()) continue;
                        const Expr& ce = pf2.exprs[(size_t)cs.exprIndex];
                        if (ce.dead) continue;
                        const FunctionDecl& fnT = functionAt(*em_.sys, cs.targetFile, cs.targetFunc);
                        for (size_t j = 0; j < ce.args.size(); ++j) {
                            const int pi = j < ce.callArgParams.size() ? ce.callArgParams[(size_t)j] : -1;
                            if (pi < 0 || pi >= (int)fnT.params.size() || fnT.params[(size_t)pi].output) continue;
                            const int ai = ce.args[j];
                            if (ai < 0 || ai >= (int)pf2.exprs.size() || pf2.exprs[(size_t)ai].dead) continue;
                            contribs[slotKeyOf(cs.targetFile, cs.targetFunc, pi)].push_back({fid, ai});
                        }
                    }
                }
                const std::function<bool(int, int, long long&)> argKnownLen =
                    [&](int fid, int ai, long long& out) -> bool {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    const Expr& ae = pf2.exprs[(size_t)ai];
                    if (ae.repBase >= 0) { out = ae.repBase; return true; }
                    { std::string csx;
                      if (ks.constStrPF(pf2, fid, ai, csx)) { out = (long long)csx.size(); return true; } }
                    if (ae.kind == ExprKind::Name && !ae.parts.empty()) {
                        const auto dk = resolveName(ae, fid);
                        if (dk.second.empty()) return false;
                        if (ae.bindKind == VarBinding::Param) {
                            const auto sit = paramIn.find(dk.second);
                            if (sit != paramIn.end() && sit->second.inlineLen >= 0 && !sit->second.strInlineBad) {
                                out = sit->second.inlineLen;
                                return true;
                            }
                            return false;
                        }
                        const std::map<std::string, Acc>& srcMap = dk.first ? cells : slots;
                        const auto sit = srcMap.find(dk.second);
                        if (sit != srcMap.end() && sit->second.inlineLen >= 0 && !sit->second.strInlineBad) {
                            out = sit->second.inlineLen;
                            return true;
                        }
                    }
                    return false;
                };
                for (int round = 0; round < 8; ++round) {
                    bool changed = false;
                    for (const auto& kv : contribs) {
                        const auto pit = paramIn.find(kv.first);
                        if (pit == paramIn.end()) continue;
                        Acc& pa = pit->second;
                        if (!pa.strInlineBad && pa.inlineLen >= 0) continue;  // 已有宽度且未判坏，无需回填
                        bool allKnown = true;
                        long long maxL = -1;
                        for (const Contrib46& c : kv.second) {
                            long long L = -1;
                            if (!argKnownLen(c.fid, c.argIdx, L)) { allKnown = false; break; }
                            if (L > maxL) maxL = L;
                        }
                        if (!allKnown) continue;
                        // 形参带缺省且缺省值长度未知时贡献外仍有未知输入面，保守不清判坏
                        {
                            int tf = -1, tfn = -1, tpi = -1;
                            if (std::sscanf(kv.first.c_str(), "%d:%d:%d", &tf, &tfn, &tpi) == 3 &&
                                tf >= 0 && tf < em_.filePathsSize()) {
                                const FunctionDecl& fnT = functionAt(*em_.sys, tf, tfn);
                                if (tpi >= 0 && tpi < (int)fnT.params.size() && fnT.params[(size_t)tpi].hasDefault &&
                                    fnT.params[(size_t)tpi].defaultExpr >= 0) {
                                    long long dl = -1;
                                    if (!argKnownLen(tf, fnT.params[(size_t)tpi].defaultExpr, dl)) continue;
                                }
                            }
                        }
                        if (pa.inlineLen < maxL) { pa.inlineLen = maxL; changed = true; }
                        if (pa.strInlineBad) { pa.strInlineBad = false; changed = true; }
                    }
                    if (!changed) break;
                }
            }
            // 间接调用候选参数事实（规范 3.12/3.13）：存储形态调用的候选参数经被调者来源传值——
            // 对每个候选按位置累积实参事实，长度事实优先取来源形参的 paramIn（由直调站点喂入，
            // 如 apply 的 v 参数由 apply(inc,a↑5) 两站点喂入基底长 5）；无来源回退实参字面量口径。
            // 逐点折叠发射直达候选后，候选签名/槽宽与普通直调同口径定型（不再 Dyn）。
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (const CallSite& cs : pf2.calls) {
                    if (!cs.viaFuncStored || cs.exprIndex < 0 || cs.exprIndex >= (int)pf2.exprs.size()) continue;
                    const Expr& ce = pf2.exprs[(size_t)cs.exprIndex];
                    if (ce.dead) continue;
                    // 数据实参的长度事实逐实参解析（见下方循环内）；viaFuncParam* 指向被调者来源形参，不作数据来源
                    for (const auto& cand : cs.viaFuncCands) {
                        const FunctionDecl& fnT = functionAt(*em_.sys, cand.first, cand.second);
                        for (size_t j = 0; j < ce.args.size(); ++j) {
                            const int pi = j < ce.callArgParams.size() ? ce.callArgParams[(size_t)j] : -1;
                            if (pi < 0 || pi >= (int)fnT.params.size() || fnT.params[(size_t)pi].output) continue;
                            const int ai = ce.args[j];
                            if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                            Acc& pa = paramIn[slotKeyOf(cand.first, cand.second, pi)];
                            if (!pf2.exprs[(size_t)ai].dead) addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                            addShapeFrom(pa, pf2, ai);
                            // 数据实参为形参名时取该形参 paramIn 的长度事实（直调站点喂入，如 apply.v 基底长 5）
                            const Acc* srcAcc = nullptr;
                            {
                                const Expr& ae2 = pf2.exprs[(size_t)ai];
                                if (ae2.kind == ExprKind::Name && ae2.bindKind == VarBinding::Param) {
                                    const auto dk2 = resolveName(ae2, fid);
                                    if (!dk2.first && !dk2.second.empty()) {
                                        const auto sit2 = paramIn.find(dk2.second);
                                        if (sit2 != paramIn.end()) srcAcc = &sit2->second;
                                    }
                                }
                            }
                            if (srcAcc) {
                                if (srcAcc->inlineLen >= 0) pa.inlineLen = std::max(pa.inlineLen, srcAcc->inlineLen);
                                if (srcAcc->strInlineBad) { em_.dynGone<void>("slowpath-indirect-param-propagate-bad"); pa.strInlineBad = true; }  // 慢路径桩：间接调用候选参数沿来源形参传播判坏
                            } else if (pf2.exprs[(size_t)ai].repBase >= 0) {
                                pa.inlineLen = std::max(pa.inlineLen, pf2.exprs[(size_t)ai].repBase);
                            } else {
                                std::string csx;
                                if (ks.constStrPF(pf2, fid, ai, csx)) pa.inlineLen = std::max(pa.inlineLen, (long long)csx.size());
                                else { em_.dynGone<void>("slowpath-indirect-param-len-unknown"); pa.strInlineBad = true; }  // 慢路径桩：间接候选实参长度/文本不可知才判坏（无来源回退口径）
                            }
                        }
                    }
                }
            }
            // 引用边固定点传播
            for (int iter = 0; iter < 64; ++iter) {
                bool changed = false;
                for (const Edge& ed : edges) {
                    Acc* dst = accFor(cells, slots, ed.dstCell, ed.dst);
                    Acc* src = accFor(cells, slots, ed.srcCell, ed.src);
                    if (!dst || !src || dst == src) continue;
                    for (const std::string& t : src->types)
                        if (dst->types.insert(t).second) changed = true;
                    if (src->hasAssign && !dst->hasAssign) { dst->hasAssign = true; changed = true; }
                    if (src->inlineLen > dst->inlineLen) { dst->inlineLen = src->inlineLen; changed = true; }
                    if (src->bytesInlineLen > dst->bytesInlineLen) { dst->bytesInlineLen = src->bytesInlineLen; changed = true; }
                    if (src->bytesLenVaries && !dst->bytesLenVaries) { dst->bytesLenVaries = true; changed = true; }
                    if (src->bad && !dst->bad) { em_.dynGone<void>("slowpath-edge-propagate-bad"); dst->bad = true; changed = true; }  // 慢路径桩：引用边传播判坏
                    for (const TupleShape& sh : src->shapes) {
                        bool seen = false;
                        for (const TupleShape& ds : dst->shapes) if (em_.shapeSigOf(ds) == em_.shapeSigOf(sh)) seen = true;
                        if (!seen) { dst->shapes.push_back(sh); changed = true; }
                    }
                }
                if (!changed) break;
            }
            for (const auto& bk : indexBases) {
                Acc* a = accFor(cells, slots, bk.first, bk.second);
                if (a && a->types.size() == 1 && *a->types.begin() == "tuple") { em_.dynGone<void>("slowpath-tuple-indexbase-bad"); a->bad = true; }  // 慢路径桩：元组格作索引基整格判坏
            }
            // 输入参数类型并入槽累积（槽内重赋值与实参同格）
            for (const auto& kv : paramIn) {
                Acc& sa = slots[kv.first];
                for (const std::string& t : kv.second.types) sa.types.insert(t);
                sa.hasAssign = sa.hasAssign || kv.second.hasAssign;
                sa.bad = sa.bad || kv.second.bad;
                for (const TupleShape& sh : kv.second.shapes) sa.shapes.push_back(sh);
                if (kv.second.strInlineBad) sa.strInlineBad = true;
                if (kv.second.inlineLen > sa.inlineLen) sa.inlineLen = kv.second.inlineLen;
            }
            for (const auto& kv : paramIn) {
                if (kv.second.strInlineBad || kv.second.inlineLen <= 0) continue;
                Acc& sa = slots[kv.first];
                // 入口按参数定长从实参缓冲拷入：实参长必须与格宽相等（不等回退指针槽+伴随）
                if (sa.inlineLen != kv.second.inlineLen) { em_.dynGone<void>("slowpath-param-inline-len-mismatch"); sa.strInlineBad = true; }  // 慢路径桩：参数定长格与实参长不等才整格标坏
            }
        }

        void KindsEmitter::kindsKnownContentFile(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                            std::map<std::string, Acc>& paramIn,
                                            std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                            std::set<std::pair<bool, std::string>>& indexBases,
                                            std::vector<Edge>& edges, int fid) {
            const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
            kindsKnownVars(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownExprs(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownStmts(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownDefaults(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
        }

    }  // namespace detail
}  // namespace rp::cli
