#include "CodegenEmitter.h"

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void Emitter::setupPrivSlots(int encFunc, const FunctionDecl* fn) {
            privPtrByBase.clear();
            privInitByBase.clear();
            if (!fn || encFunc < 0 || !pf || !pf->hasExprLayer()) return;
            const AuxIndex& aux = auxIndex();
            const auto nit = aux.privNamesByEnc.find(encFunc);
            std::vector<std::string> names = nit == aux.privNamesByEnc.end() ? std::vector<std::string>{} : nit->second;
            if (names.empty()) return;
            const std::vector<std::vector<std::string>>& keys = keysFor(fileId, encFunc);
            const int nk = (int)keys.size();
            if (nk <= 1) return;
            std::vector<int> inputs;
            for (int i = 0; i < (int)fn->params.size(); ++i)
                if (!fn->params[(size_t)i].output) inputs.push_back(i);
            // 各输入参数实际 typename（按需，只算被份键用到的）
            std::unordered_map<int, std::string> tnOf;
            const auto tnFor = [&](int pos) -> const std::string& {
                const auto it = tnOf.find(pos);
                if (it != tnOf.end()) return it->second;
                const std::string v = loadFrom(slotAt(inputs[(size_t)pos]));
                return tnOf.emplace(pos, callRt("typename", "%rp.Value " + v)).first->second;
            };
            std::string slot = std::to_string(nk - 1);   // 裸值文本，select 两操作数都须带类型
            for (int k = 0; k < nk - 1; ++k) {
                std::string cond;
                for (int q = 0; q < (int)inputs.size(); ++q) {
                    const std::string& want = keys[(size_t)k][(size_t)q];
                    if (want.empty()) continue;
                    const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, want, false);
                    const std::string lit = litConst(BasicKind::String, "", 0.0, false, want, sym);
                    const std::string eq = fresh();
                    line(eq + " = call i1 @rp.rt.cmp(i64 0, %rp.Value " + tnFor(q) + ", %rp.Value " + lit + ")");
                    if (cond.empty()) cond = eq;
                    else {
                        const std::string a2 = fresh();
                        line(a2 + " = and i1 " + cond + ", " + eq);
                        cond = a2;
                    }
                }
                if (cond.empty()) continue;
                const std::string sel = fresh();
                line(sel + " = select i1 " + cond + ", i64 " + std::to_string(k) + ", i64 " + slot);
                slot = sel;
            }
            for (const std::string& nm : names) {
                const std::string base = privateCellSymbol(fileId, encFunc, nm);
                for (int k = 0; k < nk; ++k) {
                    ensureCell(base + "$k" + std::to_string(k), true);
                    ensureCell(base + "$ik" + std::to_string(k), true, true);
                }
                std::string ptr = "@" + base + "$k" + std::to_string(nk - 1);
                std::string iptr = "@" + base + "$ik" + std::to_string(nk - 1);
                for (int k = nk - 2; k >= 0; --k) {
                    const std::string eqk = fresh();
                    line(eqk + " = icmp eq i64 " + slot + ", " + std::to_string(k));
                    const std::string sel = fresh();
                    line(sel + " = select i1 " + eqk + ", ptr @" + base + "$k" + std::to_string(k) + ", ptr " + ptr);
                    ptr = sel;
                    const std::string seli = fresh();
                    line(seli + " = select i1 " + eqk + ", ptr @" + base + "$ik" + std::to_string(k) + ", ptr " + iptr);
                    iptr = seli;
                }
                privPtrByBase[base] = ptr;
                privInitByBase[base] = iptr;
            }
        }

        void Emitter::emitVarStmtByIndex(int vi) {
            const VarStmt& st = pf->variables[(size_t)vi];
            if (st.addrAliased || st.addrDeadInit) return;  // 别名绑定不写初值（与目标同格）；死初值从未被观察，不落格
            const auto stmtValue = [&]() -> std::string {
                if (st.clearValue) return noneVal();
                // 函数值赋值（FuncAddrAnalyzer 定案）：常量化槽不写跳转地址；存储形态写 tag+地址
                if (st.funcValueFile >= 0) {
                    if (st.funcSlotConstFile >= 0) return noneVal();
                    return funcPtrConstT(st.funcValueFile, st.funcValueFunc).v;
                }
                switch (st.valueKind) {
                    case VarValueKind::Expr: {
                        if (st.exprIndex >= 0 && st.exprIndex < (int)pf->exprs.size()) {
                            const Expr& re = pf->exprs[(size_t)st.exprIndex];
                            if (re.funcValue) {
                                if (st.funcSlotConstFile >= 0) return noneVal();
                                if (re.funcRefFile >= 0) return funcPtrConstT(re.funcRefFile, re.funcRefFunc).v;
                                if (re.funcSlotStored) return emitValue(st.exprIndex);
                                return funcPtrConstT(re.funcSlotConstFile, re.funcSlotConstFunc).v;
                            }
                        }
                        return st.exprIndex >= 0 ? emitValue(st.exprIndex) : std::string(noneVal());
                    }
                    case VarValueKind::Ref: {
                        if (isLocalish(st.valueBinding)) {
                            return loadFrom(ptrOfLocalish(st.valueOwnerFunc, st.valueSlot));
                        } else if (st.valueBinding == VarBinding::BlockGlobal ||
                                   st.valueBinding == VarBinding::TrueGlobal ||
                                   st.valueBinding == VarBinding::PrivateGlobal) {
                            const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                                : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                            const int cf = st.valueBinding == VarBinding::PrivateGlobal ? fileId : st.valueCellFile;
                            return loadFrom(cellOf(st.valueBinding, st.valueScope, cf, st.valueCellBlock, nm,
                                                  st.valueBinding == VarBinding::PrivateGlobal && st.valueOwnerFunc >= 0 ? st.valueOwnerFunc : st.enclosingFunc));
                        }
                        return noneVal();
                    }
                    case VarValueKind::BasicLit: {
                        std::string sym;
                        if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                            sym = litSymFor(fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                        return litConst(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym, st.basicType);
                    }
                    case VarValueKind::TrueLit: return tagConst(2);
                    case VarValueKind::FalseLit: return tagConst(1);
                    default: return noneVal();
                }
            };
            const auto storeInit = [&](const std::string& ptr) {
                if (st.addrBind && st.addrTargetExpr >= 0 && st.addrTargetExpr < (int)pf->exprs.size()) {
                    // address(getaddress(已知字面量)) 绑自身格（逃逸/描述符格）：初值按目标字面量本身求值落格；
                    // 求值 address() 表达式只得地址值，通用拷贝路径会把文本指针/长度丢成空（描述符格尤甚）
                    const Expr& te = pf->exprs[(size_t)st.addrTargetExpr];
                    std::string text;
                    bool known = false;
                    if (te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) { text = te.textValue; known = true; }
                    else if (te.kind == ExprKind::Call && te.parts.size() == 1 && (te.parts[0] == "bytes" || te.parts[0] == "str") &&
                             te.args.size() == 1 && te.args[0] >= 0 && te.args[0] < (int)pf->exprs.size()) {
                        const Expr& ae = pf->exprs[(size_t)te.args[0]];
                        if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) { text = ae.textValue; known = true; }
                    }
                    if (known) {
                        const CellInfo inf = infoForPtr(ptr);
                        if ((inf.kind == CellKind::Str || inf.kind == CellKind::Bytes) && inf.inlineLen > 0 &&
                            (long long)text.size() <= inf.inlineLen) {
                            storeInlineText(ptr, inf, text);
                            return;
                        }
                        TVal tv = emitValueT(st.addrTargetExpr);
                        storeTyped(ptr, tv, inf, st.addrTargetExpr);
                        return;
                    }
                }
                {
                    const CellInfo inf = infoForPtr(ptr);
                    // Str/Bytes 内联格：已知文本直写格内并记长度事实（短写补零、事实=实际长度）；
                    // 只走 Str 分支会漏 BasicLit bytes 赋值：storeTo 以 valExpr=-1 落格抹掉长度事实，读点按格宽误读
                    if ((inf.kind == CellKind::Str || inf.kind == CellKind::Bytes) && inf.inlineLen > 0) {
                        std::string text;
                        bool ok = false;
                        if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0 && constStringOfExpr(st.exprIndex, text)) ok = true;
                        else if (st.addrBind && st.addrTargetExpr >= 0 && st.addrTargetExpr < (int)pf->exprs.size()) {
                            // address(getaddress(字面量)) 逃逸绑自身格：初值即目标字面量文本，直写格内
                            // （求值 address() 表达式只能得到地址值，拷贝路径会漏掉文本本体）
                            const Expr& te = pf->exprs[(size_t)st.addrTargetExpr];
                            if (te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) { text = te.textValue; ok = true; }
                            else if (te.kind == ExprKind::Call && te.parts.size() == 1 && (te.parts[0] == "bytes" || te.parts[0] == "str") &&
                                     te.args.size() == 1 && te.args[0] >= 0 && te.args[0] < (int)pf->exprs.size()) {
                                const Expr& ae = pf->exprs[(size_t)te.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) { text = ae.textValue; ok = true; }
                            }
                        }
                        else if (st.valueKind == VarValueKind::BasicLit &&
                                 (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)) { text = st.textValue; ok = true; }
                        if (ok && (long long)text.size() <= inf.inlineLen) {
                            storeInlineText(ptr, inf, text);
                            return;
                        }
                    }
                }
                if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) {
                    const CellInfo inf2 = infoForPtr(ptr);
                    if (inf2.kind == CellKind::Str && inf2.inlineLen > 0 && tryDestStringInline(st.exprIndex, ptr, inf2)) return;
                }
                storeTo(ptr, stmtValue(), typeNeedsCopy(st.exprIndex), st.exprIndex);
            };
            if (st.form == VarForm::ImportBind) {
                // 导入绑定：成员导入指向源格（带 =值 时在绑定点向源格存初值）；
                // shared 模块导入的真全局格声明即建格（模块值不存格，后续点分读写定源）。
                const bool hasValue = st.valueKind != VarValueKind::NoneLit;
                if (st.binding == VarBinding::TrueGlobal) {
                    const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                    const std::string ptr = cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc);
                    if (hasValue) storeInit(ptr);
                } else if (hasValue && st.binding == VarBinding::BlockGlobal) {
                    const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                    storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
                } else if (hasValue && isLocalish(st.binding)) {
                    storeInit(ptrOfLocalish(st.ownerFunc, st.slot));
                }
                return;
            }
            if (st.form == VarForm::ExternDecl) return;
            if (isLocalish(st.binding)) { storeInit(ptrOfLocalish(st.ownerFunc, st.slot)); return; }
            if (st.binding == VarBinding::PrivateGlobal) {
                const std::string cellSym = privateCellSymbol(fileId, st.enclosingFunc, st.name);
                const auto pit2 = privPtrByBase.find(cellSym);
                if (pit2 != privPtrByBase.end()) {
                    const std::string& ptr = pit2->second;
                    const std::string& iptr = privInitByBase[cellSym];
                    if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                        const std::string g = fresh(), c = fresh();
                        const std::string Ldo = freshLabel() + "d", Lskip = freshLabel() + "s", Ljoin = freshLabel() + "j";
                        line(g + " = load i8, ptr " + iptr);
                        line(c + " = icmp eq i8 " + g + ", 0");
                        brIf(c, Ldo, Lskip);
                        block(Ldo);
                        storeInit(ptr);
                        line("store i8 1, ptr " + iptr);
                        br(Ljoin);
                        block(Lskip);
                        br(Ljoin);
                        block(Ljoin);
                    } else {
                        storeInit(ptr);
                    }
                    return;
                }
                if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                    ensureCell(cellSym, true);
                    ensureCell(cellSym + "$init", true, true);
                    const std::string g = fresh(), c = fresh();
                    const std::string Ldo = freshLabel() + "d", Lskip = freshLabel() + "s", Ljoin = freshLabel() + "j";
                    line(g + " = load i8, ptr @" + cellSym + "$init");
                    line(c + " = icmp eq i8 " + g + ", 0");
                    brIf(c, Ldo, Lskip);
                    block(Ldo);
                    storeInit("@" + cellSym);
                    line("store i8 1, ptr @" + cellSym + "$init");
                    br(Ljoin);
                    block(Lskip);
                    br(Ljoin);
                    block(Ljoin);
                } else {
                    ensureCell(cellSym, true);
                    storeInit("@" + cellSym);
                }
                return;
            }
            if (st.binding == VarBinding::BlockGlobal || st.binding == VarBinding::TrueGlobal) {
                const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
            }
            if (st.binding == VarBinding::LiteralGlobal) {
                // 字面量绑定变量的整体赋值写入池格（别名声明已在上方 addrAliased 返回，不到此处）
                storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, st.cellName, st.enclosingFunc));
            }
        }

        void Emitter::emitStmt(const Stmt& s) {
            switch (s.kind) {
                case StmtKind::ReturnStmt:
                    if (!retLabel.empty()) {
                        line("br label %" + retLabel);
                        block(freshLabel());   // 返回后的不可达续块，承接其后语句
                    }
                    return;
                case StmtKind::DeleteStmt: {
                    // 释放变量堆指针并置 none（登记保留，再赋值重新分配；未绑定则无事发生）
                    if (s.expr >= 0 && s.expr < (int)pf->exprs.size()) {
                        const std::string ptr = addrOfName(pf->exprs[(size_t)s.expr]);
                        if (!ptr.empty()) {
                            // 只释放自有拷贝缓冲：bytes(6)/tuple(7) 经 deepcopy 必为新缓冲；
                            // 字符串(5)仅自有（field2==1）时递减引用归零释放，字面量与共享别名不动
                            const std::string v = loadFrom(ptr);
                            const std::string tg = fresh(), c6 = fresh(), c7 = fresh(), cor = fresh();
                            const std::string Lok = freshLabel(), Ldone = freshLabel();
                            line(tg + " = extractvalue %rp.Value " + v + ", 0");
                            line(c6 + " = icmp eq i64 " + tg + ", 6");
                            line(c7 + " = icmp eq i64 " + tg + ", 7");
                            line(cor + " = or i1 " + c6 + ", " + c7);
                            brIf(cor, Lok, Ldone);
                            block(Lok);
                            const std::string dp = fresh();
                            line(dp + " = extractvalue %rp.Value " + v + ", 4");
                            line("call void @free(ptr " + dp + ")");
                            br(Ldone);
                            block(Ldone);
                            emitStrDecrefVal(v);
                            storeTo(ptr, noneVal(), true, -1, true);
                        }
                    }
                    return;
                }
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt:
                    if (s.varIndex >= 0) emitVarStmtByIndex(s.varIndex);
                    return;
                case StmtKind::ExprStmt:
                case StmtKind::BindStmt:
                    if (s.expr >= 0) (void)emitValueT(s.expr);
                    return;
                case StmtKind::PrintStmt: {
                    // 字符串拼接打印分段直打：不物化拼接结果、不占额外存储（段序即求值序）
                    std::vector<int> segs;
                    const std::function<bool(int)> collect = [&](int ei) -> bool {
                        if (ei < 0 || ei >= (int)pf->exprs.size()) return false;
                        const Expr& e = pf->exprs[(size_t)ei];
                        if (singleTypeOf(ei) != "string") return false;
                        if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add)
                            return collect(e.a) && collect(e.b);
                        if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.b >= 0 &&
                            singleTypeOf(e.b) == "string")
                            return collect(e.a) && collect(e.b);
                        segs.push_back(ei);
                        return true;
                    };
                    if (s.expr >= 0 && collect(s.expr) && segs.size() >= 2) {
                        for (const int ei : segs) {
                            const std::string v = emitValue(ei);
                            line("call void @rp.rt.writeval(%rp.Value " + v + ")");
                        }
                        { const std::string nls = litSymFor(fileId, 't', litGlobalCtr++, "\n", false);
                          const std::string nlp = fresh();
                          line(nlp + " = getelementptr inbounds [1 x i8], ptr @" + nls + ", i64 0, i64 0");
                          const std::string nw = fresh();
                          line(nw + " = call i64 @write(i32 1, ptr " + nlp + ", i64 1)"); }
                        return;
                    }
                    const std::string v = s.expr >= 0 ? emitValue(s.expr) : std::string(noneVal());
                    line("call void @rp.rt.print(%rp.Value " + v + ")");
                    return;
                }
                case StmtKind::DestructureStmt: emitDestructure(s); return;
                case StmtKind::IfStmt: emitIf(s); return;
                case StmtKind::WhileStmt: emitWhile(s); return;
                case StmtKind::SwitchStmt: emitSwitch(s); return;
            }
        }

        void Emitter::emitDestructure(const Stmt& s) {
            if (s.expr < 0 || s.expr >= (int)pf->exprs.size()) return;
            const Expr& root = pf->exprs[(size_t)s.expr];
            if (root.kind == ExprKind::Call) {
                std::vector<std::string> ptrs;
                (void)emitCall(root, s.expr, &ptrs);
                const CallSite* cs = (root.callSite >= 0 && root.callSite < (int)pf->calls.size())
                    ? &pf->calls[(size_t)root.callSite] : nullptr;
                if (cs && cs->targetFunc >= 0 && cs->targetFile >= 0) {
                    const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
                    size_t oi = 0;
                    for (size_t i = 0; i < fn.params.size(); ++i) {
                        if (!fn.params[i].output) continue;
                        if (oi < s.destructureNames.size() && i < ptrs.size() && !ptrs[i].empty()) {
                            std::string dv;
                            if (oi < lastCallOutInfos.size() && lastCallOutInfos[oi].native())
                                dv = packToDyn(loadTyped(ptrs[i], lastCallOutInfos[oi]), false);
                            else dv = loadFrom(ptrs[i]);
                            storeToExpr(s.destructureNames[oi], dv);
                        }
                        ++oi;
                    }
                }
                return;
            }
            const std::string v = emitValue(s.expr);
            for (size_t i = 0; i < s.destructureNames.size(); ++i) {
                const std::string ev = callRt("index", "%rp.Value " + v + ", %rp.Value " +
                    intConstText(std::to_string(i)));
                storeToExpr(s.destructureNames[i], ev);
            }
        }

        void Emitter::emitIf(const Stmt& s) {
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            std::string c = "true";
            if (s.cond >= 0) { TVal cvT = emitValueT(s.cond); c = truthyT(cvT, s.cond); }
            const CellFacts snapPre = snapFacts();
            const std::string Lt = freshLabel(), Le = freshLabel(), Lend = freshLabel();
            const bool hasElse = s.elseBegin >= 0 && s.elseEnd > s.elseBegin;
            brIf(c, Lt, hasElse ? Le : Lend);
            block(Lt);
            emitStmtRange(s.thenBegin, s.thenEnd);
            const CellFacts snapT = snapFacts();
            br(Lend);
            CellFacts merged;
            if (hasElse) {
                restoreFacts(snapPre);
                block(Le);
                emitStmtRange(s.elseBegin, s.elseEnd);
                const CellFacts snapE = snapFacts();
                br(Lend);
                merged = mergeFacts(snapT, snapE);
            } else {
                merged = mergeFacts(snapT, snapPre);
            }
            block(Lend);
            restoreFacts(merged);
        }

        // 循环体入口事实失效：只失效体内被写格（回边携带），写集外格的 cellLen/cellProv 跨轮保留；
        // 体内出现调用/解构等不可判形态时整批清空（保守旧口径）。
        void Emitter::clearLoopCarriedFacts(int begin, int end) {
            if (!pf || begin < 0 || end <= begin) { cellProv.clear(); cellLen.clear(); return; }
            std::unordered_set<std::string> written;
            bool blanket = false;
            std::unordered_set<int> seen;
            std::vector<int> stack;
            for (int si = begin; si < end && si < (int)pf->stmts.size() && !blanket; ++si) {
                const Stmt& st = pf->stmts[(size_t)si];
                if (st.kind == StmtKind::DestructureStmt) { blanket = true; break; }
                if (st.expr >= 0) stack.push_back(st.expr);
                if (st.cond >= 0) stack.push_back(st.cond);
                while (!stack.empty() && !blanket) {
                    int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= (int)pf->exprs.size() || !seen.insert(ei).second) continue;
                    const Expr& e = pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Call) { blanket = true; break; }
                    auto noteTarget = [&](int tIdx) {
                        if (tIdx < 0 || tIdx >= (int)pf->exprs.size()) { blanket = true; return; }
                        const Expr& t = pf->exprs[(size_t)tIdx];
                        if (t.kind == ExprKind::Name || t.kind == ExprKind::DotIndex) {
                            const std::string ptr = addrOfName(t);
                            if (!ptr.empty()) written.insert(ptr); else blanket = true;
                        } else blanket = true;
                    };
                    if (e.kind == ExprKind::Assign) noteTarget(e.a);
                    else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteTarget(e.a);
                    else if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Append && e.a >= 0) noteTarget(e.a);
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
            if (blanket) { cellProv.clear(); cellLen.clear(); return; }
            for (const auto& ptr : written) { cellProv.erase(ptr); cellLen.erase(ptr); }
        }

        void Emitter::emitWhile(const Stmt& s) {
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            {
                const AuxIndex& aux = auxIndex();
                for (const std::string& nm : s.introLocals) {
                    const auto iit = aux.introLocalByKey.find(std::make_pair(s.enclosingFunc, nm));
                    if (iit != aux.introLocalByKey.end())
                        storeTo(slotAt(pf->variables[(size_t)iit->second].slot), noneVal());
                }
            }
            const bool isRange = s.rangeEnds.size() >= 2 && !s.rangeDirs.empty();
            if (!isRange) {
                if (rp::modules::stmtIsOnce(s)) { emitStmtRange(s.thenBegin, s.thenEnd); return; }  // while{} 只跑一遍：introLocals 已建格，体内直走一遍
                if (s.cond < 0) return;
                const CellFacts snapPre = snapFacts();
                const std::string Lhead = freshLabel(), Lbody = freshLabel(), Lexit = freshLabel();
                br(Lhead);
                block(Lhead);
                TVal cvT = emitValueT(s.cond);
                const std::string c = truthyT(cvT, s.cond);
                brIf(c, Lbody, Lexit);
                block(Lbody);
                // 回边事实只失效循环内被写格（写集外格跨轮不变、长度事实保留）；不可判形态整批清空见 helper
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                emitStmtRange(s.thenBegin, s.thenEnd);
                const CellFacts snapBody = snapFacts();
                br(Lhead);
                block(Lexit);
                restoreFacts(mergeFacts(snapPre, snapBody));
                return;
            }
            std::vector<std::string> ends;
            for (const int ei : s.rangeEnds) ends.push_back(ei >= 0 ? emitValue(ei) : std::string(noneVal()));
            std::string varPtr;
            if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf->exprs.size()) {
                const Expr& re = pf->exprs[(size_t)s.rangeVarExpr];
                if (isLocalish(re.bindKind)) varPtr = slotAt(re.bindParam);
            }
            if (varPtr.empty()) {
                varPtr = fresh();
                line(varPtr + " = alloca %rp.Value");
                storeTo(varPtr, noneVal());
            }
            const std::string rcur = fresh(), rstart = fresh(), rend = fresh();
            line(rcur + " = alloca %rp.Value");
            line(rstart + " = alloca %rp.Value");
            line(rend + " = alloca %rp.Value");
            const std::string Lexit = freshLabel();
            const int nseg = (int)std::min(s.rangeDirs.size(), ends.size() > 0 ? ends.size() - 1 : 0);
            for (int si = 0; si < nseg; ++si) {
                const CellFacts snapSeg = snapFacts();
                const bool toRight = s.rangeDirs[(size_t)si] == 'R';
                const std::string& segStart = toRight ? ends[(size_t)si] : ends[(size_t)si + 1];
                const std::string& segEnd = toRight ? ends[(size_t)si + 1] : ends[(size_t)si];
                const std::string Linit = freshLabel(), Lhead = freshLabel(), Lbody = freshLabel();
                const std::string Lnext = freshLabel(), Linc = freshLabel(), Ldec = freshLabel();
                br(Linit);
                block(Linit);
                storeTo(rcur, segStart, true, -1, true);
                storeTo(rstart, segStart, true, -1, true);
                storeTo(rend, segEnd, true, -1, true);
                br(Lhead);
                block(Lhead);
                const std::string cur = loadFrom(rcur);
                const std::string st0 = loadFrom(rstart);
                const std::string en0 = loadFrom(rend);
                const std::string up = fresh();
                line(up + " = call i1 @rp.rt.cmp(i64 2, %rp.Value " + st0 + ", %rp.Value " + en0 + ")");
                const std::string dn = fresh();
                line(dn + " = call i1 @rp.rt.cmp(i64 3, %rp.Value " + st0 + ", %rp.Value " + en0 + ")");
                const std::string cl = fresh();
                line(cl + " = call i1 @rp.rt.cmp(i64 2, %rp.Value " + cur + ", %rp.Value " + en0 + ")");
                const std::string cg = fresh();
                line(cg + " = call i1 @rp.rt.cmp(i64 3, %rp.Value " + cur + ", %rp.Value " + en0 + ")");
                const std::string t1 = fresh();
                line(t1 + " = and i1 " + up + ", " + cl);
                const std::string t2 = fresh();
                line(t2 + " = and i1 " + dn + ", " + cg);
                const std::string cont = fresh();
                line(cont + " = or i1 " + t1 + ", " + t2);
                brIf(cont, Lbody, Lnext);
                block(Lbody);
                storeTo(varPtr, cur, true, -1, true);
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                emitStmtRange(s.thenBegin, s.thenEnd);
                {
                    const CellFacts snapSegBody = snapFacts();
                    restoreFacts(mergeFacts(snapSeg, snapSegBody));
                }
                brIf(up, Linc, Ldec);
                block(Linc);
                storeTo(rcur, binopCall(0, cur, intConstText("1")), true, -1, true);
                br(Lhead);
                block(Ldec);
                storeTo(rcur, binopCall(1, cur, intConstText("1")), true, -1, true);
                br(Lhead);
                block(Lnext);
            }
            br(Lexit);
            block(Lexit);
        }

        void Emitter::emitSwitch(const Stmt& s) {
            const int nc = (int)s.cases.size();
            if (nc == 0) return;
            const std::string ov = s.expr >= 0 ? emitValue(s.expr) : std::string(noneVal());
            std::vector<std::string> bodyL((size_t)nc), testL((size_t)nc + 1);
            for (auto& x : bodyL) x = freshLabel();
            for (auto& x : testL) x = freshLabel();
            const std::string Lend = freshLabel();
            const CellFacts snapPre = snapFacts();
            CellFacts mergedFacts = snapPre;
            br(testL[0]);
            for (int ci = 0; ci < nc; ++ci) {
                const SwitchCase& sc = s.cases[(size_t)ci];
                block(testL[(size_t)ci]);
                bool truthyMode = false;
                if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)pf->exprs.size()) {
                    const Expr& ce = pf->exprs[(size_t)sc.exprs[0]];
                    truthyMode = !ce.typeSet.empty() &&
                        std::all_of(ce.typeSet.begin(), ce.typeSet.end(),
                                    [](const std::string& t) { return t == "bool"; });
                }
                std::string match;
                if (truthyMode) {
                    match = truthy(emitValue(sc.exprs[0]));
                } else {
                    for (const int ei : sc.exprs) {
                        const std::string cv = emitValue(ei);
                        const std::string t = fresh();
                        line(t + " = call i1 @rp.rt.cmp(i64 0, %rp.Value " + ov + ", %rp.Value " + cv + ")");
                        if (match.empty()) match = t;
                        else {
                            const std::string na = fresh();
                            line(na + " = or i1 " + match + ", " + t);
                            match = na;
                        }
                    }
                }
                if (match.empty()) br(testL[(size_t)ci + 1]);
                else brIf(match, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
            }
            block(testL[(size_t)nc]);
            br(Lend);
            for (int ci = 0; ci < nc; ++ci) {
                block(bodyL[(size_t)ci]);
                restoreFacts(snapPre);
                emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end);
                mergedFacts = mergeFacts(mergedFacts, snapFacts());
                if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) br(bodyL[(size_t)ci + 1]);
                else br(Lend);
            }
            block(Lend);
            restoreFacts(mergedFacts);
        }

    }  // namespace detail
}  // namespace rp::cli
