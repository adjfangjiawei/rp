#include "CodegenEmitter.h"
#include "CallEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {


        void KindsEmitter::kindsKnownVars(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            std::vector<char> varStmtDead(pf2.variables.size(), 0);
            for (const Stmt& st2 : pf2.stmts)
                if (st2.dead && st2.varIndex >= 0 && st2.varIndex < (int)varStmtDead.size()) varStmtDead[(size_t)st2.varIndex] = 1;
            // ---- 变量记录：声明/赋值的取值类型进目标格 ----
            for (const VarStmt& vs : pf2.variables) {
                const auto dst = dstOfVar(vs, fid);
                Acc* a = accFor(cells, slots, dst.first, dst.second);
                if (!a) continue;
                if (!vs.name.empty())
                    nameKeys[std::to_string(fid) + "|" + vs.name].push_back(dst);
                if (vs.addrDeadInit || varStmtDead[(size_t)(&vs - pf2.variables.data())]) continue;  // 死写（ExprCheck 死写消除）：不计入类型/长度/终止符累积
                if (vs.cellTerminator) { a->needsTerminator = true; em_.termGone("termadd:kinds1232-cellTerminator"); }  // ExprCheck 标记：该格需尾随 \0 槽
                if (vs.heap) { em_.dynGone<void>("slowpath-heap-var-cell"); a->bad = true; }  // 慢路径桩：堆变量格整格判坏  // 是否堆变量只看左侧 *（heap），不看 shared/unique/unsafe 非 * 开头变量永远不能持有堆存储。
                if (vs.binding == VarBinding::PrivateGlobal && vs.enclosingFunc >= 0 &&
                    CallEmitter(em_).keysFor(fid, vs.enclosingFunc).size() > 1)
                    { em_.dynGone<void>("slowpath-privateglobal-multikey"); a->bad = true; }  // 慢路径桩：私有全局多键影子整格判坏
                if (vs.form == VarForm::ImportBind && vs.valueKind == VarValueKind::NoneLit) continue;
                if (vs.form == VarForm::ExternDecl) continue;
                // 输入参数的声明记录不携带取值（实参/缺省另行汇总），隐式 none 不计入
                const bool isInParam = vs.binding == VarBinding::Param && vs.enclosingFunc >= 0 &&
                    vs.slot >= 0 && vs.slot < (int)pf2.functions[(size_t)vs.enclosingFunc].params.size() &&
                    !pf2.functions[(size_t)vs.enclosingFunc].params[(size_t)vs.slot].output;
                switch (vs.valueKind) {
                    case VarValueKind::Expr: {
                        if (vs.clearValue || vs.exprIndex < 0) { addTypes(*a, {"none"}); break; }
                        const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                        if (vs.addrBind && vs.addrTargetExpr >= 0 && vs.addrTargetExpr < (int)pf2.exprs.size()) {
                            // address(getaddress(目标))：直接字面量/变量名目标时格即目标格（RHS 地址记号不进格）；
                            // 字面量包装的临时目标（bytes("…")/str("…")）逃逸成普通格但内容编译期已知，事实照记；
                            // 其余临时目标（bytes(s) 等）不拦截，按常规取值类型处理
                            const Expr& te = pf2.exprs[(size_t)vs.addrTargetExpr];
                            int litB = -1; std::string litT;
                            if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::String) { litB = 0; litT = te.textValue; }
                            else if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::Bytes) { litB = 1; litT = te.textValue; }
                            else if (te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                     (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 &&
                                     te.args[0] >= 0 && te.args[0] < (int)pf2.exprs.size()) {
                                const Expr& ae = pf2.exprs[(size_t)te.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                    litB = te.parts[0] == "bytes" ? 1 : 0; litT = ae.textValue;
                                }
                            }
                            // 初值已死（包装/临时目标）：不记格、不计格宽，只看其后活下来的赋值；
                            // 直接字面量/变量目标仍按原口径登记（池格/源格事实）
                            if (vs.addrDeadInit && te.kind != ExprKind::Literal) break;
                            if (litB < 0 && !vs.addrAliased && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1) {
                                // 包装临时目标的实参长度编译期已知（bytes(s)/str(s)）：逃逸成自身格，格宽按已知长度定型
                                const long long L = ks.lenOfPF(pf2, fid, te.args[0], 0);
                                if (L >= 0) {
                                    if (te.parts[0] == "bytes") {
                                        addTypes(*a, {"bytes"});
                                        KnownState::noteBytesAssignLen(*a, true, L);
                                    } else {
                                        addTypes(*a, {"string"});
                                        if (L > a->inlineLen) a->inlineLen = L;
                                        ks.noteExactStrLen(dst, L);
                                    }
                                    break;
                                }
                            }
                            if (vs.addrAliased || litB >= 0) {
                                if (litB == 0) {
                                    addTypes(*a, {"string"});
                                    KnownState::noteStrAssign(*a, true, litT);
                                    ks.noteExactStrLen(dst, (long long)litT.size());
                                } else if (litB == 1) {
                                    addTypes(*a, {"bytes"});
                                    KnownState::noteBytesAssign(*a, true, litT);
                                } else if (te.kind == ExprKind::Name) {
                                    const auto src = resolveName(te, fid);
                                    if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                                    else addTypes(*a, {"none"});
                                } else addTypes(*a, {"none"});
                                break;
                            }
                        }
                        if (isInParam && vs.valueKind == VarValueKind::ImplicitNone) break;
                        if (!ve.dead) addTypes(*a, ve.typeSet);  // 死分支初值未被检查（typeSet 空），不记账
                        addShapeFrom(*a, pf2, vs.exprIndex);
                        if (!isInParam) {
                            bool hasStrT = false, hasBytesT = false;
                            for (const std::string& tt : ve.typeSet) {
                                const std::string nt2 = normalizeTypeName(tt);
                                if (nt2 == "string") hasStrT = true;
                                if (nt2 == "bytes") hasBytesT = true;
                            }
                            if (hasStrT) { std::string cs;
                                if (ve.repBase >= 0) { ks.noteRepAssign(*a, dst, ve); } else if (ks.constStrPF(pf2, fid, vs.exprIndex, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dst, (long long)cs.size()); }
                                else { const long long L = ks.lenOfPF(pf2, fid, vs.exprIndex, 0);
                                       if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dst, L); }
                                       else if (vs.strMaxLen > a->inlineLen) { a->inlineLen = vs.strMaxLen; }  // 最大长已知：槽宽已足，逻辑长走读点事实，不加尾槽
                                       else if (vs.strMaxLen < 0) { em_.dynGone<void>("slowpath-string-var-len-unknown"); a->strInlineBad = true; }  // 慢路径桩：字符串变量长度不可知整格取消内联
                                       else { /* 最大长已知且不超槽宽：不加尾槽 */ } } }
                            if (hasBytesT) {
                                if (ve.repBase >= 0) KnownState::noteRepAssignBytes(*a, ve); else if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                    KnownState::noteBytesAssign(*a, true, ve.textValue);
                                else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                    std::string cs;
                                    if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                    else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                }
                                else { em_.dynGone<void>("slowpath-bytes-var-unknown-form"); a->strInlineBad = true; }  // 慢路径桩：bytes 变量赋值形态不可知整格取消内联
                            }
                        }
                        if (ve.kind == ExprKind::Name) {
                            const auto src = resolveName(ve, fid);
                            if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                        }
                        break;
                    }
                    case VarValueKind::Ref: {
                        // 格宽/内联资格经引用边从源格传播（边固定点），此处不预置判坏
                        if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0)
                            edges.push_back({dst.first, dst.second, false, slotKeyOf(fid, vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, vs.valueSlot)});
                        else if (vs.valueBinding == VarBinding::BlockGlobal || vs.valueBinding == VarBinding::TrueGlobal ||
                                 vs.valueBinding == VarBinding::PrivateGlobal || vs.valueBinding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                            const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? fid : vs.valueCellFile;
                            const std::string sym = LiteralEmitter(em_).cellSymOf(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, vs.enclosingFunc);
                            if (!sym.empty()) edges.push_back({dst.first, dst.second, true, sym});
                        } else addTypes(*a, {"none"});
                        break;
                    }
                    case VarValueKind::ImplicitNone:
                        if (!isInParam) addTypes(*a, {"none"});
                        break;
                    default:
                        addTypes(*a, {basicTypeOfVar(vs)});
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Bytes)
                            KnownState::noteBytesAssign(*a, true, vs.textValue);
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                            KnownState::noteStrAssign(*a, true, vs.textValue);
                            ks.noteExactStrLen(dst, (long long)vs.textValue.size());
                        }
                        else if (basicTypeOfVar(vs) == "string") { em_.dynGone<void>("slowpath-string-var-nonlit"); a->strInlineBad = true; }  // 慢路径桩：字符串变量声明无字面量值整格取消内联
                        break;
                }
                if (vs.clearValue) addTypes(*a, {"none"});
            }
        }

        void KindsEmitter::kindsKnownExprs(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 表达式：赋值目标、读取点、调用实参 ----
            for (const Expr& e : pf2.exprs) {
                if (e.dead) continue;  // 死表达式（死分支/死写）不计入累积
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                    !e.bindModule && !e.bindFuncOnly &&
                    (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                     e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                     e.bindKind == VarBinding::LiteralGlobal)) {
                    const auto rk = resolveName(e, fid);
                    Acc* ra = accFor(cells, slots, rk.first, rk.second);
                    if (ra) {
                        ra->hasRead = true;
                        if (!e.dead && e.typeSet.empty() && e.bindKind != VarBinding::LiteralGlobal) { em_.dynGone<void>("slowpath-read-unchecked"); ra->bad = true; }  // 慢路径桩：未检查表达式读点整格判坏（死分支内不判坏除外）
                        for (const std::string& t : e.typeSet) ra->readTypes.insert(t);
                        if (e.movedFrom) addTypes(*ra, {"none"});
                    }
                }
                if (e.kind == ExprKind::Assign && e.a >= 0) {
                    const Expr& tgt = pf2.exprs[(size_t)e.a];
                    if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                        const auto dk = resolveName(tgt, fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) {
                            if (e.b < 0) addTypes(*a, {"none"});
                            else {
                                const Expr& ve = pf2.exprs[(size_t)e.b];
                                if (!ve.dead) addTypes(*a, ve.typeSet);
                                addShapeFrom(*a, pf2, e.b);
                                { bool hasStrT = false, hasBytesT = false;
                                  for (const std::string& tt : ve.typeSet) {
                                      const std::string nt2 = normalizeTypeName(tt);
                                      if (nt2 == "string") hasStrT = true;
                                      if (nt2 == "bytes") hasBytesT = true;
                                  }
                                  if (hasStrT) { std::string cs;
                                      if (ve.repBase >= 0) { ks.noteRepAssign(*a, dk, ve); } else if (ks.constStrPF(pf2, fid, e.b, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dk, (long long)cs.size()); }
                                      else { const long long L = ks.lenOfPF(pf2, fid, e.b, 0);
                                             if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dk, L); }
                                             else if (ve.strMaxLen > a->inlineLen) { a->inlineLen = ve.strMaxLen; }  // 最大长已知：槽宽已足，逻辑长走读点事实，不加尾槽
                                             else if (ve.strMaxLen < 0) { em_.dynGone<void>("slowpath-string-assign-len-unknown"); a->strInlineBad = true; }  // 慢路径桩：字符串赋值长度不可知整格取消内联
                                             else { /* 最大长已知且不超槽宽：不加尾槽 */ } } }
                                  if (hasBytesT) {
                                      if (ve.repBase >= 0) KnownState::noteRepAssignBytes(*a, ve); else if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                          KnownState::noteBytesAssign(*a, true, ve.textValue);
                                      else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                          std::string cs;
                                          if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                          else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                      }
                                      else { em_.dynGone<void>("slowpath-bytes-assign-unknown-form"); a->strInlineBad = true; }  // 慢路径桩：bytes 赋值形态不可知整格取消内联
                                  } }
                                if (ve.kind == ExprKind::Name) {
                                    const auto src = resolveName(ve, fid);
                                    if (!src.second.empty()) edges.push_back({dk.first, dk.second, src.first, src.second});
                                }
                            }
                        }
                    } else if (tgt.kind == ExprKind::Index && tgt.a >= 0) {
                        const Expr& base = pf2.exprs[(size_t)tgt.a];
                        if (base.kind == ExprKind::Name) indexBases.insert(resolveName(base, fid));
                    }
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    // 右操作数名字不再无条件判坏：并集只是静态分析的类型集合（02 篇），
                    // 右操作数按其静态类型原生存放。仅当左操作数写回且与右操作数同格时，
                    // 旧路径「逐步重读右边」需要动态格；左写回本身同时取消该格内容内联资格。
                    bool leftWriteback = false;
                    std::pair<bool, std::string> leftKey{false, ""};
                    if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        const Expr& le = pf2.exprs[(size_t)e.a];
                        if (le.kind == ExprKind::Name) {
                            leftKey = resolveName(le, fid);
                            leftWriteback = !leftKey.second.empty();
                            if (leftWriteback) {
                                Acc* la = accFor(cells, slots, leftKey.first, leftKey.second);
                                // 池格写回已跳过（死写消除）：不取消池格内容内联资格、不按写回记账
                                if (la && le.bindKind != VarBinding::LiteralGlobal) {
                                    // 假变长重复写回（单 ↑ 接整型，含运行期次数）：只记基底来源，不取消内容内联资格、不按写回毒化；
                                    // 总份数快照在发射期落快照槽，前端溯源字段（repBase）为此处唯一准入。一般箭头写回仍照常毒化。
                                    const bool repeatVirtual = e.arrowRun == "\xE2\x86\x91" && e.repBase >= 0;
                                    if (!repeatVirtual) { for (const std::string& tt9 : e.typeSet) if (normalizeTypeName(tt9) == "string" || normalizeTypeName(tt9) == "bytes") { em_.dynGone<void>("slowpath-arrow-writeback-poison"); break; } la->strInlineBad = true; la->arrowWrite = true; }  // 慢路径桩：字符串/bytes 箭头写回取消内容内联资格（整型箭头不涉字符串内联，不在此列）
                                    if (!e.typeSet.empty()) addTypes(*la, e.typeSet);
                                    if (!le.typeSet.empty()) addTypes(*la, le.typeSet);
                                    if (e.b < 0 && (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93"))
                                        la->arrowBareInt = true;
                                }
                            }
                        }
                    }
                    if (leftWriteback && e.b >= 0 && e.b < (int)pf2.exprs.size() &&
                        pf2.exprs[(size_t)e.b].kind == ExprKind::Name) {
                        const auto dk = resolveName(pf2.exprs[(size_t)e.b], fid);
                        if (dk == leftKey) {
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a && !e.dead) { em_.dynGone<void>("slowpath-arrow-samecell-reread"); a->bad = true; a->arrowSameCell = true; }  // 慢路径桩：左写回与右操作数同格，旧路径逐步重读需动态格
                        }
                    }
                }
                if (e.kind == ExprKind::Call && e.callSite >= 0) {
                    const CallSite& cs = pf2.calls[(size_t)e.callSite];
                    if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                    const FunctionDecl& fnT = functionAt(*em_.sys, cs.targetFile, cs.targetFunc);
                    for (size_t j = 0; j < e.args.size(); ++j) {
                        const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                        if (pi < 0 || pi >= (int)fnT.params.size()) continue;
                        const int ai = e.args[j];
                        if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                        if (fnT.params[(size_t)pi].output) {
                            const Expr& ae = pf2.exprs[(size_t)ai];
                            if (ae.kind == ExprKind::Name) {
                                const auto dk = resolveName(ae, fid);
                                if (!dk.second.empty()) {
                                    Acc* oa = accFor(cells, slots, dk.first, dk.second);
                                    if (oa) { em_.dynGone<void>("slowpath-outparam-arg-poison"); oa->strInlineBad = true; }  // 慢路径桩：输出实参格取消内容内联资格
                                    edges.push_back({dk.first, dk.second, false,
                                                     slotKeyOf(cs.targetFile, cs.targetFunc, pi)});
                                }
                            }
                        } else {
                            Acc& pa = paramIn[slotKeyOf(cs.targetFile, cs.targetFunc, pi)];
                            if (!pf2.exprs[(size_t)ai].dead) addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                            addShapeFrom(pa, pf2, ai);
                            // 参数内联候选：调用点实参内容须编译期已知；长度可各异（多已知），槽宽取最大已知长，
                            // 逻辑长度由各读点逐调用点事实给出（虚重复槽存基底字节），不因长度不一判坏；未知实参才判坏
                            { std::string cs;
                              if (pf2.exprs[(size_t)ai].repBase >= 0) { const long long L = pf2.exprs[(size_t)ai].repBase; pa.inlineLen = std::max(pa.inlineLen, L); } else if (ks.constStrPF(pf2, fid, ai, cs)) {
                                  const long long L = (long long)cs.size();
                                  pa.inlineLen = std::max(pa.inlineLen, L);
                              } else { for (const std::string& tt9 : pa.types) if (normalizeTypeName(tt9) == "string" || normalizeTypeName(tt9) == "bytes") { em_.dynGone<void>("slowpath-param-arg-unknown"); break; } pa.strInlineBad = true; } }  // 慢路径桩：字符串类实参内容未知才判坏形参格（整型实参不涉内联资格）
                        }
                    }
                }
            }
        }

        void KindsEmitter::kindsKnownStmts(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 语句：解构、删除、范围变量、影子、unique ----
            for (const Stmt& st : pf2.stmts) {
                if (st.dead) continue;  // 死语句不计入累积
                if (st.kind == StmtKind::DestructureStmt) {
                    for (const int ni : st.destructureNames) {
                        if (ni < 0 || ni >= (int)pf2.exprs.size()) continue;
                        const auto dk = resolveName(pf2.exprs[(size_t)ni], fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a && !pf2.exprs[(size_t)ni].dead) { em_.dynGone<void>("slowpath-destructure-target-bad"); a->bad = true; }  // 慢路径桩：解构目标整格判坏
                    }
                }
                if (st.kind == StmtKind::DeleteStmt && !st.deleteName.empty()) {
                    const auto it = nameKeys.find(std::to_string(fid) + "|" + st.deleteName);
                    if (it != nameKeys.end())
                        for (const auto& dk : it->second) {
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a) addTypes(*a, {"none"});
                        }
                }
                if (st.kind == StmtKind::WhileStmt && st.rangeVarExpr >= 0 &&
                    !st.rangeEnds.empty() && st.rangeEnds[0] >= 0 &&
                    st.rangeEnds[0] < (int)pf2.exprs.size()) {
                    const auto dk = resolveName(pf2.exprs[(size_t)st.rangeVarExpr], fid);
                    Acc* a = accFor(cells, slots, dk.first, dk.second);
                    if (a && !pf2.exprs[(size_t)st.rangeEnds[0]].dead) addTypes(*a, pf2.exprs[(size_t)st.rangeEnds[0]].typeSet);
                }
                if (st.kind == StmtKind::UniqueStmt && st.varIndex >= 0 &&
                    st.varIndex < (int)pf2.variables.size()) {
                    const auto dk = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                    Acc* a = accFor(cells, slots, dk.first, dk.second);
                    if (a) { em_.dynGone<void>("slowpath-unique-target-bad"); a->bad = true; }  // 慢路径桩：unique 目标整格判坏
                }
                for (const InitShadowInfo& info : st.initShadows) {
                    if (info.shadowRec < 0 || info.shadowRec >= (int)pf2.variables.size()) continue;
                    const VarStmt& sv = pf2.variables[(size_t)info.shadowRec];
                    const auto dk = dstOfVar(sv, fid);
                    if (dk.second.empty()) continue;
                    if (isLocalish(info.outerKind) && info.outerRec >= 0 &&
                        info.outerRec < (int)pf2.variables.size()) {
                        const VarStmt& ov = pf2.variables[(size_t)info.outerRec];
                        if (ov.slot >= 0)
                            edges.push_back({dk.first, dk.second, false, slotKeyOf(fid, ov.enclosingFunc, ov.slot)});
                    } else if (info.outerKind == VarBinding::BlockGlobal ||
                               info.outerKind == VarBinding::TrueGlobal) {
                        const std::string sym = LiteralEmitter(em_).cellSymOf(info.outerKind, info.outerScope, info.outerFile,
                                                           info.outerBlock, info.outerCellName, st.enclosingFunc);
                        if (!sym.empty()) edges.push_back({dk.first, dk.second, true, sym});
                    } else {
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) addTypes(*a, {"none"});
                    }
                }
            }
        }

        void KindsEmitter::kindsKnownDefaults(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 参数缺省值 ----
            for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                const FunctionDecl& fn = pf2.functions[(size_t)fi];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                    const FuncParam& pm = fn.params[(size_t)pi];
                    if (!pm.hasDefault || pm.defaultExpr < 0) continue;
                    Acc& a = pm.output ? slots[slotKeyOf(fid, fi, pi)] : paramIn[slotKeyOf(fid, fi, pi)];
                    addTypes(a, pf2.exprs[(size_t)pm.defaultExpr].typeSet);
                    addShapeFrom(a, pf2, pm.defaultExpr);
                    if (!pm.output) {
                        std::string cs;
                        if (ks.constStrPF(pf2, fid, pm.defaultExpr, cs)) {
                            const long long L = (long long)cs.size();
                            if (a.inlineLen < 0) a.inlineLen = L;
                            else if (a.inlineLen != L) { for (const std::string& tt9 : pf2.exprs[(size_t)pm.defaultExpr].typeSet) if (normalizeTypeName(tt9) == "string" || normalizeTypeName(tt9) == "bytes") { em_.dynGone<void>("slowpath-param-default-len"); break; } a.strInlineBad = true; }  // 慢路径桩：字符串形参缺省长与槽宽不等才判坏
                        } else { for (const std::string& tt9 : pf2.exprs[(size_t)pm.defaultExpr].typeSet) if (normalizeTypeName(tt9) == "string" || normalizeTypeName(tt9) == "bytes") { em_.dynGone<void>("slowpath-param-default-nonconst"); break; } a.strInlineBad = true; }  // 慢路径桩：字符串形参缺省非编译期常量才判坏
                    }
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli
