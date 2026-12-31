#include "CodegenEmitter.h"
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void Emitter::computeKinds() {
            if (kindsComputed || !sys || !pf) return;
            kindsComputed = true;
            std::map<std::string, Acc> cells, slots, paramIn;
            std::map<std::string, std::vector<std::pair<bool, std::string>>> nameKeys;
            std::set<std::pair<bool, std::string>> indexBases;
            std::vector<Edge> edges;
            kindsConstTable();
            kindsKnownContent(cells, slots, paramIn, nameKeys, indexBases, edges);
            kindsScanAndStamp(cells, slots, paramIn);
        }

        // 阶段二：编译期常量整数表（原 computeKinds 内联段）
        void Emitter::kindsConstTable() {
            // ---- 编译期常量整数表：唯一字面量赋值且全程无写回的格/槽 -> 常量值（内容折叠计数用） ----
            {
                std::unordered_map<std::string, int> assignCnt;
                std::unordered_map<std::string, long long> assignVal;
                std::unordered_set<std::string> written;
                const auto litIntText = [](const std::string& txt, long long& out) -> bool {
                    uint64_t lo = 0, hi = 0;
                    if (!splitI128Text(txt.empty() ? "0" : txt, lo, hi)) return false;
                    const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                    if (hi != se) return false;
                    out = (long long)lo;
                    return true;
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        long long v = 0;
                        bool isLit = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            isLit = litIntText(vs.intText, v);
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                                 vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Int)
                                isLit = litIntText(ve.intText, v);
                        }
                        const auto dk = dstOfVar(vs, fid);
                        if (dk.second.empty()) continue;
                        if (isLit) { assignCnt[dk.second]++; assignVal[dk.second] = v; }
                        else assignCnt[dk.second] += 2;
                    }
                    const auto markWrite = [&](const Expr& te, int fid2) {
                        if (te.kind != ExprKind::Name) return;
                        const auto dk = resolveName(te, fid2);
                        if (!dk.second.empty()) written.insert(dk.second);
                    };
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::Call && e.callSite >= 0) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                                for (size_t j = 0; j < e.args.size(); ++j) {
                                    const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                    if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                        e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                        markWrite(pf2.exprs[(size_t)e.args[j]], fid);
                                }
                            }
                        }
                    }
                }
                for (const auto& kv : assignVal)
                    if (assignCnt[kv.first] == 1 && !written.count(kv.first))
                        constIntByKey[kv.first] = kv.second;
            }
        }

        // 阶段三：编译期已知内容求值与参数事实传播（原 computeKinds 内联段）
        void Emitter::kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                        std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                        std::vector<Edge>& edges) {
            // ---- 编译期已知内容求值（任意文件）：字面量/拼接/单 ↑ 重复、自重复，与 constStringOfExpr 同口径 ----
            KnownState ks(&constIntByKey);
            for (int fid = 0; fid < filePathsSize(); ++fid)
                kindsKnownContentFile(ks, cells, slots, paramIn, nameKeys, indexBases, edges, fid);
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
                    if (src->bad && !dst->bad) { dst->bad = true; changed = true; }
                    for (const TupleShape& sh : src->shapes) {
                        bool seen = false;
                        for (const TupleShape& ds : dst->shapes) if (shapeSigOf(ds) == shapeSigOf(sh)) seen = true;
                        if (!seen) { dst->shapes.push_back(sh); changed = true; }
                    }
                }
                if (!changed) break;
            }
            for (const auto& bk : indexBases) {
                Acc* a = accFor(cells, slots, bk.first, bk.second);
                if (a && a->types.size() == 1 && *a->types.begin() == "tuple") a->bad = true;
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
                if (sa.inlineLen != kv.second.inlineLen) sa.strInlineBad = true;
            }
        }

        void Emitter::kindsKnownContentFile(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                            std::map<std::string, Acc>& paramIn,
                                            std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                            std::set<std::pair<bool, std::string>>& indexBases,
                                            std::vector<Edge>& edges, int fid) {
            const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
            kindsKnownVars(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownExprs(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownStmts(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownDefaults(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
        }

        void Emitter::kindsKnownVars(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 变量记录：声明/赋值的取值类型进目标格 ----
            for (const VarStmt& vs : pf2.variables) {
                const auto dst = dstOfVar(vs, fid);
                Acc* a = accFor(cells, slots, dst.first, dst.second);
                if (!a) continue;
                if (vs.cellTerminator) a->needsTerminator = true;  // ExprCheck 标记：该格需尾随 \0 槽
                if (!vs.name.empty())
                    nameKeys[std::to_string(fid) + "|" + vs.name].push_back(dst);
                if (vs.heap) a->bad = true;  // 是否堆变量只看左侧 *（heap），不看 shared/unique/unsafe
                if (vs.binding == VarBinding::PrivateGlobal && vs.enclosingFunc >= 0 &&
                    keysFor(fid, vs.enclosingFunc).size() > 1)
                    a->bad = true;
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
                        addTypes(*a, ve.typeSet);
                        addShapeFrom(*a, pf2, vs.exprIndex);
                        if (!isInParam) {
                            bool hasStrT = false, hasBytesT = false;
                            for (const std::string& tt : ve.typeSet) {
                                const std::string nt2 = normalizeTypeName(tt);
                                if (nt2 == "string") hasStrT = true;
                                if (nt2 == "bytes") hasBytesT = true;
                            }
                            if (hasStrT) { std::string cs;
                                if (ks.constStrPF(pf2, fid, vs.exprIndex, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dst, (long long)cs.size()); }
                                else { const long long L = ks.lenOfPF(pf2, fid, vs.exprIndex, 0);
                                       if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dst, L); }
                                       else if (vs.strMaxLen > a->inlineLen) { a->inlineLen = vs.strMaxLen; a->needsTerminator = true; }
                                       else if (vs.strMaxLen < 0) a->strInlineBad = true;
                                       else a->needsTerminator = true; } }
                            if (hasBytesT) {
                                if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                    KnownState::noteBytesAssign(*a, true, ve.textValue);
                                else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                    std::string cs;
                                    if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                    else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                }
                                else a->strInlineBad = true;
                            }
                        }
                        if (ve.kind == ExprKind::Name) {
                            const auto src = resolveName(ve, fid);
                            if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                        }
                        break;
                    }
                    case VarValueKind::Ref: {
                        a->strInlineBad = true;
                        if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0)
                            edges.push_back({dst.first, dst.second, false, slotKeyOf(fid, vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, vs.valueSlot)});
                        else if (vs.valueBinding == VarBinding::BlockGlobal || vs.valueBinding == VarBinding::TrueGlobal ||
                                 vs.valueBinding == VarBinding::PrivateGlobal || vs.valueBinding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                            const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? fid : vs.valueCellFile;
                            const std::string sym = cellSymOf(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, vs.enclosingFunc);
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
                        else if (basicTypeOfVar(vs) == "string") a->strInlineBad = true;
                        break;
                }
                if (vs.clearValue) addTypes(*a, {"none"});
            }
        }

        void Emitter::kindsKnownExprs(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 表达式：赋值目标、读取点、调用实参 ----
            for (const Expr& e : pf2.exprs) {
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                    !e.bindModule && !e.bindFuncOnly &&
                    (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                     e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                     e.bindKind == VarBinding::LiteralGlobal)) {
                    const auto rk = resolveName(e, fid);
                    Acc* ra = accFor(cells, slots, rk.first, rk.second);
                    if (ra) {
                        ra->hasRead = true;
                        if (e.typeSet.empty() && e.bindKind != VarBinding::LiteralGlobal) ra->bad = true;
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
                                addTypes(*a, ve.typeSet);
                                addShapeFrom(*a, pf2, e.b);
                                { bool hasStrT = false, hasBytesT = false;
                                  for (const std::string& tt : ve.typeSet) {
                                      const std::string nt2 = normalizeTypeName(tt);
                                      if (nt2 == "string") hasStrT = true;
                                      if (nt2 == "bytes") hasBytesT = true;
                                  }
                                  if (hasStrT) { std::string cs;
                                      if (ks.constStrPF(pf2, fid, e.b, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dk, (long long)cs.size()); }
                                      else { const long long L = ks.lenOfPF(pf2, fid, e.b, 0);
                                             if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dk, L); }
                                             else if (ve.strMaxLen > a->inlineLen) { a->inlineLen = ve.strMaxLen; a->needsTerminator = true; }
                                             else if (ve.strMaxLen < 0) a->strInlineBad = true;
                                             else a->needsTerminator = true; } }
                                  if (hasBytesT) {
                                      if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                          KnownState::noteBytesAssign(*a, true, ve.textValue);
                                      else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                          std::string cs;
                                          if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                          else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                      }
                                      else a->strInlineBad = true;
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
                                    la->strInlineBad = true; la->arrowWrite = true;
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
                            if (a) { a->bad = true; a->arrowSameCell = true; }
                        }
                    }
                }
                if (e.kind == ExprKind::Call && e.callSite >= 0) {
                    const CallSite& cs = pf2.calls[(size_t)e.callSite];
                    if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                    const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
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
                                    if (oa) oa->strInlineBad = true;
                                    edges.push_back({dk.first, dk.second, false,
                                                     slotKeyOf(cs.targetFile, cs.targetFunc, pi)});
                                }
                            }
                        } else {
                            Acc& pa = paramIn[slotKeyOf(cs.targetFile, cs.targetFunc, pi)];
                            addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                            addShapeFrom(pa, pf2, ai);
                            // 参数内联候选：每个调用点实参内容须编译期已知且同长（入口按定长拷贝）
                            { std::string cs;
                              if (ks.constStrPF(pf2, fid, ai, cs)) {
                                  const long long L = (long long)cs.size();
                                  if (pa.inlineLen < 0) pa.inlineLen = L;
                                  else if (pa.inlineLen != L) pa.strInlineBad = true;
                              } else pa.strInlineBad = true; }
                        }
                    }
                }
            }
        }

        void Emitter::kindsKnownStmts(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 语句：解构、删除、范围变量、影子、unique ----
            for (const Stmt& st : pf2.stmts) {
                if (st.kind == StmtKind::DestructureStmt) {
                    for (const int ni : st.destructureNames) {
                        if (ni < 0 || ni >= (int)pf2.exprs.size()) continue;
                        const auto dk = resolveName(pf2.exprs[(size_t)ni], fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) a->bad = true;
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
                    if (a) addTypes(*a, pf2.exprs[(size_t)st.rangeEnds[0]].typeSet);
                }
                if (st.kind == StmtKind::UniqueStmt && st.varIndex >= 0 &&
                    st.varIndex < (int)pf2.variables.size()) {
                    const auto dk = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                    Acc* a = accFor(cells, slots, dk.first, dk.second);
                    if (a) a->bad = true;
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
                        const std::string sym = cellSymOf(info.outerKind, info.outerScope, info.outerFile,
                                                           info.outerBlock, info.outerCellName, st.enclosingFunc);
                        if (!sym.empty()) edges.push_back({dk.first, dk.second, true, sym});
                    } else {
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) addTypes(*a, {"none"});
                    }
                }
            }
        }

        void Emitter::kindsKnownDefaults(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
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
                            else if (a.inlineLen != L) a.strInlineBad = true;
                        } else a.strInlineBad = true;
                    }
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli