#include "CodegenEmitter.h"
#include <cstdlib>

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
                const std::string v = dynGone<std::string>("loadFrom");
                return tnOf.emplace(pos, dynGone<std::string>("callRt")).first->second;
            };
            std::string slot = std::to_string(nk - 1);   // 裸值文本，select 两操作数都须带类型
            for (int k = 0; k < nk - 1; ++k) {
                std::string cond;
                for (int q = 0; q < (int)inputs.size(); ++q) {
                    const std::string& want = keys[(size_t)k][(size_t)q];
                    if (want.empty()) continue;
                    const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, want, false);
                    const std::string lit = dynGone<std::string>("litConst");
                    const std::string eq = fresh();
                    dynGone<void>("dyn-line-emit");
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
                            return dynGone<std::string>("loadFrom");
                        } else if (st.valueBinding == VarBinding::BlockGlobal ||
                                   st.valueBinding == VarBinding::TrueGlobal ||
                                   st.valueBinding == VarBinding::PrivateGlobal) {
                            const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                                : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                            const int cf = st.valueBinding == VarBinding::PrivateGlobal ? fileId : st.valueCellFile;
                            return dynGone<std::string>("loadFrom");
                        }
                        return noneVal();
                    }
                    case VarValueKind::BasicLit: {
                        // 极其严重bug(错误路径已彻底删除): 原此处无条件 litConst 把字面量装进 通用值盒
                        // 聚合文本, 再由 storeTo 原生格分支拆箱往返——已证明为原生格的变量(如 int-64 格的
                        // n=5000000)被强行塞进通用值盒子, 且字面量发射与 通用值盒 定义耦合(删定义即整份
                        // IR 解析失败)。该路径已删除: BasicLit 初值一律在 storeInit 按字面量类型走
                        // makeLiteralT——原生格原生存、非原生格才 packToDyn 装箱。本分支不可达, 到达即
                        // 编译器内部错误, 立即崩溃, 不得静默发射装箱往返 IR。
                        std::fprintf(stderr, "internal error: deleted BasicLit boxing path reached\n");
                        std::abort();
                    }
                    case VarValueKind::TrueLit: return dynGone<std::string>("tagConst");
                    case VarValueKind::FalseLit: return dynGone<std::string>("tagConst");
                    default: return noneVal();
                }
            };
            const auto storeInit = [&](const std::string& ptr) {
                if (!ptr.empty() && ptr[0] == '@') {
                    computeKinds();
                    const std::string skey = stripCopySuffix(ptr.substr(1));
                    if (ssaForwardKeys.count(skey)) {
                        // SSA 直传：初值求值留寄存器并登记，读点直取代入（零格零存储）；准入域由 kindsConstCells 保证
                        TVal tv;
                        if (st.valueKind == VarValueKind::BasicLit) {
                            std::string sym2;
                            if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                                sym2 = litSymFor(fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                            tv = makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym2, st.basicType);
                        } else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) tv = emitValueT(st.exprIndex);
                        else if (st.valueKind == VarValueKind::TrueLit) tv = makeBoolT("true");
                        else if (st.valueKind == VarValueKind::FalseLit) tv = makeBoolT("false");
                        else tv = makeNoneT();
                        ssaForwardBySym[skey] = tv;
                        return;
                    }
                    if (regTagKeys.count(skey)) {
                        // 寄存器 tag 变量初值：tag 置初值选项码（选项中无此值（穷举不可达初值）置 0，switch 汇合 phi 覆盖）
                        RegTagOption io{0, ""};
                        bool haveIo = true;
                        if (st.valueKind == VarValueKind::BasicLit) {
                            if (st.basicKind == BasicKind::String) io = {1, st.textValue};
                            else if (st.basicKind == BasicKind::Int) io = {2, st.intText};
                            else if (st.basicKind == BasicKind::None) io = {0, ""};
                            else haveIo = false;
                        } else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) {
                            const Expr& ie = pf->exprs[(size_t)st.exprIndex];
                            if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::String) io = {1, ie.textValue};
                            else if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::Int) io = {2, ie.intText};
                            else if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::None) io = {0, ""};
                            else haveIo = false;
                        } else if (st.valueKind == VarValueKind::NoneLit) io = {0, ""};
                        else haveIo = false;
                        int code = 0;
                        if (haveIo) {
                            const auto& opts = regTagOptions[skey];
                            for (size_t oi = 0; oi < opts.size(); ++oi)
                                if (opts[oi].kind == io.kind && opts[oi].text == io.text) { code = (int)oi; break; }
                        }
                        regTagBySym[skey] = std::to_string(code);
                        return;
                    }
                }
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
                {
                    const CellInfo infU = infoForPtr(ptr);
                    if (infU.kind == CellKind::UnionCompact) {
                        // 紧凑并集格初值：按字面量/表达式原生形态直存（none 写经 storeUnionCompact 新鲜零格消除零开销）
                        TVal tv;
                        if (st.valueKind == VarValueKind::BasicLit)
                            tv = makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue,
                                              (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                                                  ? litSymFor(fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes) : std::string(),
                                              st.basicType);
                        else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) tv = emitValueT(st.exprIndex);
                        else if (st.valueKind == VarValueKind::TrueLit) tv = makeBoolT("true");
                        else if (st.valueKind == VarValueKind::FalseLit) tv = makeBoolT("false");
                        else tv = makeNoneT();
                        storeTyped(ptr, tv, infU, st.valueKind == VarValueKind::Expr ? st.exprIndex : -1);
                        return;
                    }
                }
                if (st.valueKind == VarValueKind::BasicLit) {
                    // 按字面量类型直写(极其严重bug修复): 原经 stmtValue()->litConst 无条件装进 通用值盒
                    // 再由 storeTo 拆回原生格。现字面量经 makeLiteralT 按其类型成 TVal: 原生格直接
                    // storeTyped 原生存(装箱往返消除, 发射指令只减不增, 编译后程序无运行期损失);
                    // 非原生格(Dyn/Tagged/UnionCompact/Tuple)才 packToDyn 装箱——装箱只对真动态格合法。
                    const CellInfo inf3 = infoForPtr(ptr);
                    const bool plainNative = inf3.kind == CellKind::Bool || inf3.kind == CellKind::I32 || inf3.kind == CellKind::I64 || inf3.kind == CellKind::I128 || inf3.kind == CellKind::F32 || inf3.kind == CellKind::F64 || inf3.kind == CellKind::Str || inf3.kind == CellKind::Bytes;
                    std::string sym;
                    if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                        sym = litSymFor(fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                    TVal tv = makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym, st.basicType);
                    if (plainNative) {
                        if (tv.isDyn()) {
                            // 极其严重bug: 原生格字面量仍被装进 通用值盒——立即崩溃, 不得静默发射装箱往返 IR
                            std::fprintf(stderr, "internal error: boxed literal for native cell\n");
                            std::abort();
                        }
                        storeTyped(ptr, tv, inf3, -1);
                        return;
                    }
                    storeTo(ptr, dynGone<std::string>("packToDyn"), false, -1);
                    return;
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
                computeKinds();
                const std::string sym = cellSymbol(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, fileId, st.enclosingFunc);
                if (!constCellBySym.count(stripCopySuffix(sym)))
                    storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
            }
            if (st.binding == VarBinding::LiteralGlobal) {
                // 字面量绑定变量的整体赋值写入池格（别名声明已在上方 addrAliased 返回，不到此处）；
                // 编译期常量格零存储：不写池格，读点经 constCellTVal 惰性取池指针
                computeKinds();
                const std::string sym = cellSymbol(st.binding, st.cellScope, st.cellFile, st.cellBlock, st.cellName, fileId, st.enclosingFunc);
                if (!constCellBySym.count(stripCopySuffix(sym)))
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
                            const std::string v = dynGone<std::string>("loadFrom");
                            const std::string tg = fresh(), c6 = fresh(), c7 = fresh(), cor = fresh();
                            const std::string Lok = freshLabel(), Ldone = freshLabel();
                            dynGone<void>("dyn-line-emit");
                            line(c6 + " = icmp eq i64 " + tg + ", 6");
                            line(c7 + " = icmp eq i64 " + tg + ", 7");
                            line(cor + " = or i1 " + c6 + ", " + c7);
                            brIf(cor, Lok, Ldone);
                            block(Lok);
                            const std::string dp = fresh();
                            dynGone<void>("dyn-line-emit");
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
                    // typed print(P12 直写追加目标): 内容已在运行时循环内逐位直写输出缓冲区、目标串不物化；
                    // 此处仅补标准换行与保序 fflush（零新增存储）
                    if (s.expr >= 0 && s.expr < (int)pf->exprs.size()) {
                        const Expr& spe = pf->exprs[(size_t)s.expr];
                        if (spe.kind == ExprKind::Name) {
                            const std::string sptr = addrOfName(spe);
                            if (!sptr.empty() && sptr[0] == '@' &&
                                streamedAppendSyms.count(stripCopySuffix(sptr.substr(1)))) {
                                line(fresh() + " = call i32 @putchar(i32 10)");
                                line(fresh() + " = call i32 @fflush(ptr null)");
                                return;
                            }
                        }
                    }
                    // typed print(常量字符串 ↑ 整数字面量重复): 基文本编译期已知时，同一池指针
                    // 连写 count+1 份直达输出（↑n 为原文 1 份 + 重复 n 次，共 n+1 份），随后标准换行；
                    // 零堆/栈/静态、无运行时重复循环与中间拷贝（P11）
                    if (s.expr >= 0) {
                        const Expr& rpe = pf->exprs[(size_t)s.expr];
                        if (rpe.kind == ExprKind::ArrowSeg && rpe.arrowRun == "\xE2\x86\x91" &&
                            rpe.a >= 0 && rpe.b >= 0 && rpe.b < (int)pf->exprs.size()) {
                            const Expr& rce = pf->exprs[(size_t)rpe.b];
                            if (rce.kind == ExprKind::Literal && rce.basicKind == BasicKind::Int) {
                                long long cnt = -1;
                                try { cnt = std::stoll(rce.intText); } catch (...) { cnt = -1; }
                                std::string text;
                                const Expr& rbe = pf->exprs[(size_t)rpe.a];
                                if (rbe.kind == ExprKind::Literal && rbe.basicKind == BasicKind::String) text = rbe.textValue;
                                else if (rbe.kind == ExprKind::Name) {
                                    const std::string rptr = addrOfName(rbe);
                                    if (!rptr.empty() && rptr[0] == '@') {
                                        computeKinds();
                                        const auto cit = constCellBySym.find(stripCopySuffix(rptr.substr(1)));
                                        if (cit != constCellBySym.end() && cit->second.bk == BasicKind::String) text = cit->second.text;
                                    }
                                }
                                if (cnt >= 0 && cnt <= 4096 && !text.empty()) {
                                    const std::string sym = litSymFor(fileId, 't', 0, text, false);
                                    const std::string gp = fresh();
                                    line(gp + " = getelementptr inbounds [" + std::to_string(text.size()) +
                                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                                    for (long long ri = 0; ri <= cnt; ++ri)
                                        line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " +
                                             std::to_string(text.size()) + ")");
                                    line(fresh() + " = call i32 @putchar(i32 10)");
                                    line(fresh() + " = call i32 @fflush(ptr null)");  // 与后续可能的 write/putchar 路径保序（零存储）
                                    return;
                                }
                            }
                        }
                    }
                    // typed print(type(寄存器 tag 变量)): tag 寄存器(选项码)直入 switch 分派打印类型名——
                    // 类型名直用系统常量(零新增池字节)，值内容不物化：字符串选项不建池、整数选项不存立即数，全程无拷贝
                    if (s.expr >= 0) {
                        const Expr& tpe = pf->exprs[(size_t)s.expr];
                        if (tpe.kind == ExprKind::Call && tpe.parts.size() == 1 && tpe.parts[0] == "type" &&
                            tpe.args.size() == 1 && tpe.args[0] >= 0 && tpe.args[0] < (int)pf->exprs.size()) {
                            const Expr& tae = pf->exprs[(size_t)tpe.args[0]];
                            if (tae.kind == ExprKind::Name) {
                                const std::string tptr = addrOfName(tae);
                                if (!tptr.empty() && tptr[0] == '@') {
                                    computeKinds();
                                    const std::string tkey = stripCopySuffix(tptr.substr(1));
                                    const auto toit = regTagOptions.find(tkey);
                                    if (toit != regTagOptions.end() && regTagBySym.count(tkey)) {
                                        const auto& opts = toit->second;
                                        const std::string tagv = regTagBySym[tkey];
                                        const std::string Ljoin = freshLabel(), Ldef = freshLabel();
                                        std::vector<std::string> optL(opts.size());
                                        for (auto& x : optL) x = freshLabel();
                                        line("switch i64 " + tagv + ", label %" + Ldef + " [");
                                        for (size_t oi = 0; oi < opts.size(); ++oi)
                                            line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
                                        line("]");
                                        for (size_t oi = 0; oi < opts.size(); ++oi) {
                                            block(optL[oi]);
                                            const auto& op = opts[oi];
                                            const char* tsym = ".rp.s.none";
                                            long long tlen = 4;
                                            if (op.kind == 1) { tsym = ".rp.s.tn.string"; tlen = 6; }
                                            else if (op.kind == 2) { tsym = ".rp.s.tn.int"; tlen = 6; }
                                            const std::string gp = fresh();
                                            line(gp + " = getelementptr inbounds [" + std::to_string(tlen) +
                                                 " x i8], ptr @" + tsym + ", i64 0, i64 0");
                                            line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " +
                                                 std::to_string(tlen) + ")");
                                            br(Ljoin);
                                        }
                                        block(Ldef);
                                        { const std::string gp = fresh();
                                          line(gp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                          line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 4)"); }
                                        br(Ljoin);
                                        block(Ljoin);
                                        line(fresh() + " = call i32 @putchar(i32 10)");
                                        line(fresh() + " = call i32 @fflush(ptr null)");  // write 直发与 putchar 缓冲保序（零存储）
                                        return;
                                    }
                                }
                            }
                        }
                    }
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
                            dynGone<void>("dyn-line-emit");
                        }
                        { const std::string nls = litSymFor(fileId, 't', litGlobalCtr++, "\n", false);
                          const std::string nlp = fresh();
                          line(nlp + " = getelementptr inbounds [1 x i8], ptr @" + nls + ", i64 0, i64 0");
                          const std::string nw = fresh();
                          line(nw + " = call i64 @write(i32 1, ptr " + nlp + ", i64 1)"); }
                        return;
                    }
                    if (s.expr >= 0 && singleTypeOf(s.expr) == "string") {
                        // typed print(单静态 string): 指针取 %rp.Str 字段 0, 长度编译期已知直发（无栈无堆无其它存储）;
                        // 换行以立即数 10 调 putchar, 不物化换行常量与临时格。
                        const TVal tv = emitValueT(s.expr);
                        if (!tv.lenVal.empty()) {
                            const std::string pp = extractField("%rp.Str", tv.v, 0);
                            line(fresh() + " = call i64 @write(i32 1, ptr " + pp + ", i64 " + tv.lenVal + ")");
                            line(fresh() + " = call i32 @putchar(i32 10)");
                            return;
                        }
                    }
                    if (s.expr >= 0) {
                        // typed print(编译期已知整数): 整数字面量或常量格名 → 十进制文本逐字符 putchar 立即数直发（零存储, 等价 print <字面量>）;
                        // 运行时整数值（非常量）不在此列，仍走下方崩溃桩待后续逐例重写。
                        std::string dec;
                        const Expr& pe = pf->exprs[(size_t)s.expr];
                        if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::Int) dec = pe.intText;
                        else if (pe.kind == ExprKind::Name) {
                            const std::string ptr = addrOfName(pe);
                            if (!ptr.empty() && ptr[0] == '@') {
                                computeKinds();
                                const auto cit = constCellBySym.find(stripCopySuffix(ptr.substr(1)));
                                if (cit != constCellBySym.end() && cit->second.bk == BasicKind::Int) dec = cit->second.intText;
                                if (dec.empty()) {
                                    const auto fit = ssaForwardBySym.find(stripCopySuffix(ptr.substr(1)));
                                    if (fit != ssaForwardBySym.end() && fit->second.ty == "i64" &&
                                        fit->second.modBound >= 1 && fit->second.modBound <= 10) {
                                        // 运行期小整数直写：值已界归约 <10，截 i32 加 '0' 经 putchar 直写输出缓冲（零中间拷贝）
                                        const std::string t32 = fresh();
                                        line(t32 + " = trunc i64 " + fit->second.v + " to i32");
                                        const std::string dc = fresh();
                                        line(dc + " = add nsw i32 " + t32 + ", 48");
                                        line(fresh() + " = call i32 @putchar(i32 " + dc + ")");
                                        line(fresh() + " = call i32 @putchar(i32 10)");
                                        return;
                                    }
                                }
                            }
                        }
                        if (!dec.empty()) {
                            for (const char ch : dec)
                                line(fresh() + " = call i32 @putchar(i32 " + std::to_string((unsigned char)ch) + ")");
                            line(fresh() + " = call i32 @putchar(i32 10)");
                            return;
                        }
                    }
                    if (s.expr >= 0) {
                        // typed print(寄存器 tag 变量): tag 寄存器(值选项码, ≤2bit)直入 LLVM switch 分派——
                        // 字符串选项直打字面量池(池文本即值, 无载荷寄存器)、整数选项立即数逐字符直打、none 打系统常量; 零静态存储
                        const Expr& pe3 = pf->exprs[(size_t)s.expr];
                        if (pe3.kind == ExprKind::Name) {
                            const std::string tptr = addrOfName(pe3);
                            if (!tptr.empty() && tptr[0] == '@') {
                                computeKinds();
                                const std::string tkey = stripCopySuffix(tptr.substr(1));
                                const auto toit = regTagOptions.find(tkey);
                                if (toit != regTagOptions.end() && regTagBySym.count(tkey)) {
                                    const auto& opts = toit->second;
                                    const std::string tagv = regTagBySym[tkey];
                                    const std::string Ljoin = freshLabel(), Ldef = freshLabel();
                                    std::vector<std::string> optL(opts.size());
                                    for (auto& x : optL) x = freshLabel();
                                    line("switch i64 " + tagv + ", label %" + Ldef + " [");
                                    for (size_t oi = 0; oi < opts.size(); ++oi)
                                        line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
                                    line("]");
                                    for (size_t oi = 0; oi < opts.size(); ++oi) {
                                        block(optL[oi]);
                                        const auto& op = opts[oi];
                                        if (op.kind == 1) {
                                            const std::string sym = litSymFor(fileId, 't', 0, op.text, false);
                                            const std::string gp = fresh();
                                            line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                                                 " x i8], ptr @" + sym + ", i64 0, i64 0");
                                            line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " +
                                                 std::to_string(op.text.size()) + ")");
                                        } else if (op.kind == 2) {
                                            for (const char ch : op.text)
                                                line(fresh() + " = call i32 @putchar(i32 " +
                                                     std::to_string((unsigned char)ch) + ")");
                                        } else {
                                            const std::string ngp = fresh();
                                            line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                            line(fresh() + " = call i64 @write(i32 1, ptr " + ngp + ", i64 4)");
                                        }
                                        br(Ljoin);
                                    }
                                    block(Ldef);
                                    { const std::string ngp = fresh();
                                      line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                      line(fresh() + " = call i64 @write(i32 1, ptr " + ngp + ", i64 4)"); }
                                    br(Ljoin);
                                    block(Ljoin);
                                    line(fresh() + " = call i32 @putchar(i32 10)");
                                    line(fresh() + " = call i32 @fflush(ptr null)");  // write 直发与 putchar 缓冲保序（零存储）
                                    return;
                                }
                            }
                        }
                    }
                    if (s.expr >= 0) {
                        // typed print(紧凑并集格 none/string/int-64): 读尾随 1B tag 分派——成员码 5(string) 直打 payload(零填充扫描定长)、3(int) 载 payload i64 十进制直打、其余(none)打系统常量 "none"; 直打无堆无拷贝
                        const Expr& pe2 = pf->exprs[(size_t)s.expr];
                        if (pe2.kind == ExprKind::Name) {
                            const std::string uptr = addrOfName(pe2);
                            if (!uptr.empty() && uptr[0] == '@') {
                                computeKinds();
                                const std::string ukey = stripCopySuffix(uptr.substr(1));
                                const auto uit = cellInfoBySym.find(ukey);
                                if (uit != cellInfoBySym.end() && uit->second.kind == CellKind::UnionCompact &&
                                    !constCellBySym.count(ukey) && !ssaForwardBySym.count(ukey)) {
                                    bool onlyNS = true, hasS = false, hasN = false, hasI = false;
                                    { std::string rest = uit->second.unionTypes;
                                      while (!rest.empty()) {
                                          const size_t cp = rest.find(',');
                                          const std::string m = cp == std::string::npos ? rest : rest.substr(0, cp);
                                          if (m == "string") hasS = true;
                                          else if (m == "none") hasN = true;
                                          else if (m == "int-64") hasI = true;  // payload 8B i64 成员: tag 码 3
                                          else onlyNS = false;
                                          if (cp == std::string::npos) break;
                                          rest = rest.substr(cp + 1);
                                      } }
                                    if (onlyNS && hasS && hasN) {
                                        const long long payload = uit->second.inlineLen;
                                        const std::string tagp = fresh();
                                        line(tagp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 " + std::to_string(payload));
                                        const std::string tagb = fresh();
                                        line(tagb + " = load i8, ptr " + tagp);
                                        const std::string isStr = fresh();
                                        line(isStr + " = icmp eq i8 " + tagb + ", 5");
                                        const std::string Lstr = freshLabel(), Lnone = freshLabel(), Ljoin = freshLabel();
                                        const std::string Ltest = freshLabel(), Lint = freshLabel();
                                        if (hasI) {
                                            brIf(isStr, Lstr, Ltest);
                                            block(Ltest);
                                            const std::string isInt = fresh();
                                            line(isInt + " = icmp eq i8 " + tagb + ", 3");
                                            brIf(isInt, Lint, Lnone);
                                        } else brIf(isStr, Lstr, Lnone);
                                        block(Lstr);
                                        const std::string gp = fresh();
                                        line(gp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 0");
                                        const auto cl = cellLen.find(uptr);
                                        const std::string slen = cl != cellLen.end() ? std::to_string(cl->second) : inlineScanLen(gp, payload);
                                        line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " + slen + ")");
                                        br(Ljoin);
                                        if (hasI) {
                                            block(Lint);
                                            // 整数成员(tag 3): payload i64 十进制直打——寄存器除数循环(先定最高位十进制倍数再逐位取商), 无栈、无缓冲、无堆; 负数先打 '-'
                                            const std::string iv = fresh();
                                            line(iv + " = load i64, ptr " + uptr);
                                            const std::string nv0 = fresh();
                                            line(nv0 + " = sub nsw i64 0, " + iv);
                                            const std::string isNeg = fresh();
                                            line(isNeg + " = icmp slt i64 " + iv + ", 0");
                                            const std::string uv = fresh();
                                            line(uv + " = select i1 " + isNeg + ", i64 " + nv0 + ", i64 " + iv);
                                            const std::string Lminus = freshLabel(), Lpos = freshLabel();
                                            brIf(isNeg, Lminus, Lpos);
                                            block(Lminus);
                                            line(fresh() + " = call i32 @putchar(i32 45)");
                                            br(Lpos);
                                            block(Lpos);
                                            const std::string Lgrow = freshLabel(), LgrowB = freshLabel(), Ldig0 = freshLabel();
                                            const std::string Ldig = freshLabel(), LdigB = freshLabel();
                                            br(Lgrow);
                                            block(Lgrow);
                                            const std::string dd = fresh(), dn = fresh(), dle = fresh();
                                            line(dd + " = phi i64 [ 1, %" + Lpos + " ], [ " + dn + ", %" + LgrowB + " ]");
                                            line(dn + " = mul nsw i64 " + dd + ", 10");
                                            line(dle + " = icmp ule i64 " + dn + ", " + uv);
                                            brIf(dle, LgrowB, Ldig0);
                                            block(LgrowB);
                                            br(Lgrow);
                                            block(Ldig0);
                                            const std::string d0 = fresh();
                                            line(d0 + " = phi i64 [ " + dd + ", %" + Lgrow + " ]");
                                            br(Ldig);
                                            const std::string remN = fresh(), dnextN = fresh();
                                            block(Ldig);
                                            const std::string duv = fresh(), dcur = fresh();
                                            line(duv + " = phi i64 [ " + uv + ", %" + Ldig0 + " ], [ " + remN + ", %" + LdigB + " ]");
                                            line(dcur + " = phi i64 [ " + d0 + ", %" + Ldig0 + " ], [ " + dnextN + ", %" + LdigB + " ]");
                                            const std::string qq = fresh(), ch = fresh(), ch32 = fresh();
                                            line(qq + " = udiv i64 " + duv + ", " + dcur);
                                            line(ch + " = add nsw i64 " + qq + ", 48");
                                            line(ch32 + " = trunc i64 " + ch + " to i32");
                                            line(fresh() + " = call i32 @putchar(i32 " + ch32 + ")");
                                            line(remN + " = urem i64 " + duv + ", " + dcur);
                                            line(dnextN + " = udiv i64 " + dcur + ", 10");
                                            const std::string nz = fresh();
                                            line(nz + " = icmp ne i64 " + dnextN + ", 0");
                                            brIf(nz, LdigB, Ljoin);
                                            block(LdigB);
                                            br(Ldig);
                                        }
                                        block(Lnone);
                                        const std::string ngp = fresh();
                                        line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                        line(fresh() + " = call i64 @write(i32 1, ptr " + ngp + ", i64 4)");
                                        br(Ljoin);
                                        block(Ljoin);
                                        line(fresh() + " = call i32 @putchar(i32 10)");
                                        return;
                                    }
                                }
                            }
                        }
                    }
                    dynGone<void>("print-dyn");  // 极严重(已删路径): 其余静态类型打印原走通用值盒, 已删, 待 typed 重写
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
                                dv = dynGone<std::string>("packToDyn");
                            else dv = dynGone<std::string>("loadFrom");
                            storeToExpr(s.destructureNames[oi], dv);
                        }
                        ++oi;
                    }
                }
                return;
            }
            const std::string v = emitValue(s.expr);
            for (size_t i = 0; i < s.destructureNames.size(); ++i) {
                const std::string ev = dynGone<std::string>("callRt");
                storeToExpr(s.destructureNames[i], ev);
            }
        }

        void Emitter::emitIf(const Stmt& s) {
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            std::string c = "true";
            if (s.cond >= 0) { TVal cvT = emitValueT(s.cond); c = truthyT(cvT, s.cond); }
            const CellFacts snapPre = snapFacts();
            const auto savedTagPre = regTagBySym;
            const std::string LpreBlock = curBlock;
            const std::string Lt = freshLabel(), Le = freshLabel(), Lend = freshLabel();
            const bool hasElse = s.elseBegin >= 0 && s.elseEnd > s.elseBegin;
            brIf(c, Lt, hasElse ? Le : Lend);
            block(Lt);
            emitStmtRange(s.thenBegin, s.thenEnd);
            const CellFacts snapT = snapFacts();
            const auto thenTag = regTagBySym;
            const std::string LtEndBlock = curBlock;
            br(Lend);
            CellFacts merged;
            std::unordered_map<std::string, std::string> elseTag;
            std::string LeEndBlock;
            if (hasElse) {
                restoreFacts(snapPre);
                regTagBySym = savedTagPre;
                block(Le);
                emitStmtRange(s.elseBegin, s.elseEnd);
                const CellFacts snapE = snapFacts();
                elseTag = regTagBySym;
                LeEndBlock = curBlock;
                br(Lend);
                merged = mergeFacts(snapT, snapE);
            } else {
                merged = mergeFacts(snapT, snapPre);
            }
            block(Lend);
            {
                // 寄存器 tag 汇合：tag 码全程活在寄存器，汇合块 phi（前驱 = 条件前块/then 末块[/else 末块]），无静态格、无拷贝
                std::set<std::string> allKeys;
                for (const auto& kv : savedTagPre) allKeys.insert(kv.first);
                for (const auto& kv : thenTag) allKeys.insert(kv.first);
                for (const auto& kv : elseTag) allKeys.insert(kv.first);
                for (const std::string& k : allKeys) {
                    const std::string preV = savedTagPre.count(k) ? savedTagPre.at(k) : "0";
                    const std::string thenV = thenTag.count(k) ? thenTag.at(k) : preV;
                    const std::string elseV = elseTag.count(k) ? elseTag.at(k) : preV;
                    if (thenV == preV && (!hasElse || elseV == preV)) { regTagBySym[k] = preV; continue; }
                    const std::string ph = fresh();
                    std::string inc;
                    if (hasElse) inc = "[ " + thenV + ", %" + LtEndBlock + " ], [ " + elseV + ", %" + LeEndBlock + " ]";
                    else inc = "[ " + preV + ", %" + LpreBlock + " ], [ " + thenV + ", %" + LtEndBlock + " ]";
                    line(ph + " = phi i64 " + inc);
                    regTagBySym[k] = ph;
                }
            }
            restoreFacts(merged);
        }

        // 循环体入口事实失效：只失效体内被写格（回边携带），写集外格的 cellLen/cellProv 跨轮保留；
        // 体内出现调用/解构等不可判形态时整批清空（保守旧口径）。
        void Emitter::clearLoopCarriedFacts(int begin, int end) {
            if (!pf || begin < 0 || end <= begin) { cellProv.clear(); cellLen.clear(); unionFreshZero.clear(); return; }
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
            if (blanket) { cellProv.clear(); cellLen.clear(); unionFreshZero.clear(); return; }
            for (const auto& ptr : written) { cellProv.erase(ptr); cellLen.erase(ptr); unionFreshZero.erase(ptr); }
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
                // P12 静态分析门：计数器字面量初值 + 每轮恰减 1 + 条件前置 >0 → 趟数编译期可算；
                // 每轮向目标追加恰 1 位数字 → 编译期按不可变拼接执行的拷贝量 ≈ 趟数²/2。超过模拟执行
                // 预算即静态判定"该循环根本不可能被编译器执行完"：不在编译期展开/模拟，改发运行时循环
                // （计数器在格内递减、每轮数字直写输出缓冲区、目标串不物化），循环后唯一 print 只补换行。
                // 任一形态不合或未超预算一律走下方原路径（不顺带改动其它循环）。
                {
                    int wi = -1;
                    for (int si2 = 0; si2 < (int)pf->stmts.size(); ++si2)
                        if (&pf->stmts[(size_t)si2] == &s) { wi = si2; break; }
                    const Expr* condE = (s.cond >= 0 && s.cond < (int)pf->exprs.size()) ? &pf->exprs[(size_t)s.cond] : nullptr;
                    if (wi >= 0 && condE && condE->kind == ExprKind::Compare && condE->args.size() == 2 &&
                        condE->ops.size() == 1 && condE->ops[0] == (uint8_t)CmpOp::Gt &&
                        s.thenBegin >= 0 && (s.thenEnd - s.thenBegin == 1 || s.thenEnd - s.thenBegin == 2)) {
                        const Expr& nNameE = pf->exprs[(size_t)condE->args[0]];
                        const Expr& zeroE = pf->exprs[(size_t)condE->args[1]];
                        // 体内恰两动作：或两条 ExprStmt，或解析合并的一条 ArrowChain 语句（args 即两段）
                        const Expr* decE = nullptr;
                        const Expr* appE = nullptr;
                        if (s.thenEnd - s.thenBegin == 2) {
                            const Stmt& b0 = pf->stmts[(size_t)s.thenBegin];
                            const Stmt& b1 = pf->stmts[(size_t)s.thenBegin + 1];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)pf->exprs.size())
                                decE = &pf->exprs[(size_t)b0.expr];
                            if (b1.kind == StmtKind::ExprStmt && b1.expr >= 0 && b1.expr < (int)pf->exprs.size())
                                appE = &pf->exprs[(size_t)b1.expr];
                        } else {
                            const Stmt& b0 = pf->stmts[(size_t)s.thenBegin];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)pf->exprs.size()) {
                                const Expr& be0 = pf->exprs[(size_t)b0.expr];
                                if (be0.kind == ExprKind::ArrowChain && be0.args.size() == 2 &&
                                    be0.args[0] >= 0 && be0.args[1] >= 0 &&
                                    be0.args[0] < (int)pf->exprs.size() && be0.args[1] < (int)pf->exprs.size()) {
                                    decE = &pf->exprs[(size_t)be0.args[0]];
                                    appE = &pf->exprs[(size_t)be0.args[1]];
                                }
                            }
                        }
                        bool shapeOk = nNameE.kind == ExprKind::Name && !nNameE.parts.empty() &&
                            zeroE.kind == ExprKind::Literal && zeroE.basicKind == BasicKind::Int && zeroE.intText == "0" &&
                            decE && decE->kind == ExprKind::ArrowSeg && decE->arrowRun == "\xE2\x86\x93" && decE->a >= 0 &&
                            (decE->b < 0 || (decE->b < (int)pf->exprs.size() &&
                                             pf->exprs[(size_t)decE->b].kind == ExprKind::Literal &&
                                             pf->exprs[(size_t)decE->b].basicKind == BasicKind::Int &&
                                             pf->exprs[(size_t)decE->b].intText == "1")) &&
                            appE && appE->kind == ExprKind::ArrowSeg && appE->arrowRun == "\xE2\x86\x91" && appE->a >= 0 && appE->b >= 0 &&
                            appE->b < (int)pf->exprs.size();
                        const Expr* modE = nullptr;
                        const Expr* sNameE = nullptr;
                        long long modLit = -1;
                        if (shapeOk) {
                            modE = &pf->exprs[(size_t)appE->b];
                            sNameE = &pf->exprs[(size_t)appE->a];
                            const Expr& mLet = pf->exprs[(size_t)modE->b];
                            const Expr& mLan = pf->exprs[(size_t)modE->a];
                            if (modE->kind == ExprKind::Binary && (BinOp)modE->op == BinOp::Mod &&
                                modE->a >= 0 && modE->b >= 0 && sNameE->kind == ExprKind::Name && !sNameE->parts.empty() &&
                                mLet.kind == ExprKind::Literal && mLet.basicKind == BasicKind::Int &&
                                mLan.kind == ExprKind::Name) {
                                try { modLit = std::stoll(mLet.intText); } catch (...) { modLit = -1; }
                            }
                            shapeOk = modLit >= 1 && modLit <= 10;
                        }
                        if (shapeOk) {
                            const auto sameVar = [](const Expr& x, const Expr& y) {
                                return x.kind == ExprKind::Name && y.kind == ExprKind::Name &&
                                    x.bindKind == y.bindKind && x.bindParam == y.bindParam &&
                                    x.bindOwnerFunc == y.bindOwnerFunc && x.bindCellName == y.bindCellName;
                            };
                            // n 只许出现在条件/递减/取模三处；s 只许出现在追加目标/末尾 print 两处
                            int nOcc = 0, sOcc = 0;
                            for (const Expr& ex : pf->exprs) {
                                if (sameVar(ex, nNameE)) ++nOcc;
                                if (sameVar(ex, *sNameE)) ++sOcc;
                            }
                            shapeOk = sameVar(pf->exprs[(size_t)decE->a], nNameE) &&
                                sameVar(pf->exprs[(size_t)modE->a], nNameE) &&
                                !sameVar(*sNameE, nNameE) && nOcc == 3 && sOcc == 2;
                            if (shapeOk) {
                                // 紧随循环之后须恰为 print s（直写内容只在此处收尾）
                                const int afterIdx = rp::modules::stmtSpanEnd(pf->stmts, wi);
                                if (afterIdx >= (int)pf->stmts.size()) shapeOk = false;
                                else {
                                    const Stmt& pst = pf->stmts[(size_t)afterIdx];
                                    shapeOk = pst.kind == StmtKind::PrintStmt && pst.expr >= 0 &&
                                        pst.expr < (int)pf->exprs.size() &&
                                        sameVar(pf->exprs[(size_t)pst.expr], *sNameE);
                                }
                            }
                        }
                        __int128 tripCount = -1;
                        if (shapeOk) {
                            // 初值字面量：循环前唯一的基本整数 VarDeclStmt 赋值（n>0 为趟数下界来源，s 初值须 0=空串）
                            // 初值字面量在变量登记表（顶层初始化不进 stmts 表）；唯一基本整数登记才算数
                            const auto findInit = [&](const std::string& nm, std::string& txt) {
                                int found = 0;
                                for (const VarStmt& vr : pf->variables) {
                                    if (vr.valueKind == VarValueKind::BasicLit && vr.basicKind == BasicKind::Int && vr.name == nm) { ++found; txt = vr.intText; }
                                }
                                return found == 1;
                            };
                            std::string nTxt, sTxt;
                            const auto parse128 = [](const std::string& t, __int128& out) {
                                out = 0; bool neg = false; size_t i0 = 0;
                                if (!t.empty() && t[0] == '-') { neg = true; i0 = 1; }
                                if (i0 >= t.size()) return false;
                                for (size_t qi = i0; qi < t.size(); ++qi) {
                                    if (t[qi] < '0' || t[qi] > '9') return false;
                                    out = out * 10 + (t[qi] - '0');
                                    if (out > (__int128)4000000000000000000LL) return false;
                                }
                                if (neg) out = -out;
                                return true;
                            };
                            __int128 n0 = -1, s0v = -1;
                            shapeOk = findInit(nNameE.parts[0], nTxt) && findInit(sNameE->parts[0], sTxt) &&
                                parse128(nTxt, n0) && parse128(sTxt, s0v) && s0v == 0 && n0 > 0;
                            if (shapeOk) tripCount = n0;
                        }
                        if (shapeOk) {
                            // 编译期执行量估算：每轮追加 1 字符、不可变拼接每轮须整串拷贝前缀，
                            // 总拷贝 = 1+2+…+L = L(L+1)/2（L=终串长=趟数）。超编译期执行预算 →
                            // 静态判定该循环不可能在编译期执行完，发射运行时循环直写输出
                            const __int128 copyEst = tripCount * (tripCount + 1) / 2;
                            const __int128 kExecBudget = 10000000;  // 编译期执行预算（字符拷贝步数）
                            if (copyEst > kExecBudget) {
                                const std::string nPtr = addrOfName(nNameE);
                                const std::string sPtr = addrOfName(*sNameE);
                                if (!nPtr.empty() && nPtr[0] == '@' && !sPtr.empty() && sPtr[0] == '@') {
                                    streamedAppendSyms.insert(stripCopySuffix(sPtr.substr(1)));
                                    const CellFacts snapPre = snapFacts();
                                    clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                                    const std::string Lhead = freshLabel(), Lbody = freshLabel(), Lexit = freshLabel();
                                    br(Lhead);
                                    block(Lhead);
                                    const std::string nv0 = fresh();
                                    line(nv0 + " = load i64, ptr " + nPtr);
                                    const std::string cv0 = fresh();
                                    line(cv0 + " = icmp sgt i64 " + nv0 + ", 0");
                                    brIf(cv0, Lbody, Lexit);
                                    block(Lbody);
                                    const std::string nv1 = fresh();
                                    line(nv1 + " = load i64, ptr " + nPtr);
                                    const std::string nv2 = fresh();
                                    line(nv2 + " = sub nsw i64 " + nv1 + ", 1");
                                    line("store i64 " + nv2 + ", ptr " + nPtr);
                                    const std::string rem = fresh();
                                    line(rem + " = srem i64 " + nv2 + ", " + std::to_string(modLit));
                                    const std::string chr = fresh();
                                    line(chr + " = add nsw i64 " + rem + ", 48");
                                    const std::string ch32 = fresh();
                                    line(ch32 + " = trunc i64 " + chr + " to i32");
                                    line(fresh() + " = call i32 @putchar(i32 " + ch32 + ")");
                                    br(Lhead);
                                    block(Lexit);
                                    restoreFacts(snapPre);
                                    return;
                                }
                            }
                        }
                    }
                }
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
                dynGone<void>("dyn-line-emit");
                storeTo(varPtr, noneVal());
            }
            const std::string rcur = fresh(), rstart = fresh(), rend = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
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
                const std::string cur = dynGone<std::string>("loadFrom");
                const std::string st0 = dynGone<std::string>("loadFrom");
                const std::string en0 = dynGone<std::string>("loadFrom");
                const std::string up = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string dn = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string cl = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string cg = fresh();
                dynGone<void>("dyn-line-emit");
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
                storeTo(rcur, binopCall(0, cur, dynGone<std::string>("intConstText")), true, -1, true);
                br(Lhead);
                block(Ldec);
                storeTo(rcur, binopCall(1, cur, dynGone<std::string>("intConstText")), true, -1, true);
                br(Lhead);
                block(Lnext);
            }
            br(Lexit);
            block(Lexit);
        }

        void Emitter::emitSwitch(const Stmt& s) {
            const int nc = (int)s.cases.size();
            if (nc == 0) return;
            {   // typed switch(整型操作数寄存器直发): 操作数与各 case 字面量均为单类型 int-64 时,
                // 操作数 SSA 寄存器直入 LLVM switch 分派(操作数变量零存储: SSA 直传读点代入寄存器值),
                // case 体与事实汇合纪律同旧路径; 重复常量回退 typed icmp 测试链。
                bool elig = s.expr >= 0 && singleTypeOf(s.expr) == "int-64";
                if (elig) {
                    for (const auto& sc : s.cases) {
                        if (sc.exprs.size() != 1 || sc.exprs[0] < 0 || sc.exprs[0] >= (int)pf->exprs.size()) { elig = false; break; }
                        const Expr& ce = pf->exprs[(size_t)sc.exprs[0]];
                        if (ce.kind != ExprKind::Literal || ce.basicKind != BasicKind::Int ||
                            singleTypeOf(sc.exprs[0]) != "int-64") { elig = false; break; }
                    }
                }
                if (elig) {
                    const TVal ovT = emitValueT(s.expr);
                    std::vector<std::string> cvText;
                    bool cstOk = ovT.ty == "i64" && !ovT.isDyn();
                    if (cstOk) {
                        for (const auto& sc : s.cases) {
                            const TVal cv = emitValueT(sc.exprs[0]);
                            if (cv.ty != "i64" || cv.isDyn() || cv.v.empty() || cv.v[0] == '%' ||
                                cv.v.find(' ') != std::string::npos) { cstOk = false; break; }
                            cvText.push_back(cv.v);
                        }
                    }
                    if (cstOk) {
                        std::vector<std::string> bodyL((size_t)nc);
                        for (auto& x : bodyL) x = freshLabel();
                        const std::string Lend = freshLabel();
                        const CellFacts snapPre = snapFacts();
                        CellFacts mergedFacts = snapPre;
                        const std::string Lpre = curBlock;  // 分派指令所在块（无匹配边的 phi 前驱）
                        const auto savedTag = regTagBySym;
                        std::vector<std::unordered_map<std::string, std::string>> bodyEndTags;
                        bool hasFall = false;
                        for (const auto& sc : s.cases) if (sc.fallthrough) hasFall = true;
                        std::string Lnomatch = Lpre;
                        std::set<std::string> seenC;
                        bool uniq = true;
                        for (const auto& v : cvText) if (!seenC.insert(v).second) uniq = false;
                        if (uniq) {
                            line("switch i64 " + ovT.v + ", label %" + Lend + " [");
                            for (int ci = 0; ci < nc; ++ci)
                                line("i64 " + cvText[(size_t)ci] + ", label %" + bodyL[(size_t)ci]);
                            line("]");
                        } else {
                            std::vector<std::string> testL((size_t)nc + 1);
                            for (auto& x : testL) x = freshLabel();
                            br(testL[0]);
                            for (int ci = 0; ci < nc; ++ci) {
                                block(testL[(size_t)ci]);
                                const std::string cm = fresh();
                                line(cm + " = icmp eq i64 " + ovT.v + ", " + cvText[(size_t)ci]);
                                brIf(cm, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
                            }
                            block(testL[(size_t)nc]);
                            Lnomatch = testL[(size_t)nc];
                            br(Lend);
                        }
                        for (int ci = 0; ci < nc; ++ci) {
                            block(bodyL[(size_t)ci]);
                            restoreFacts(snapPre);
                            regTagBySym = savedTag;
                            emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end);
                            bodyEndTags.push_back(regTagBySym);
                            mergedFacts = mergeFacts(mergedFacts, snapFacts());
                            if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) br(bodyL[(size_t)ci + 1]);
                            else br(Lend);
                        }
                        block(Lend);
                        if (!hasFall) {
                            // 寄存器 tag 汇合：tag 寄存器在汇合块 phi（前驱 = 无匹配边 + 各 case 体；同值常量天然折叠）
                            std::set<std::string> allKeys;
                            for (const auto& kv : savedTag) allKeys.insert(kv.first);
                            for (const auto& bm : bodyEndTags) for (const auto& kv : bm) allKeys.insert(kv.first);
                            for (const std::string& k : allKeys) {
                                const std::string preV = savedTag.count(k) ? savedTag.at(k) : "0";
                                bool diff = false;
                                for (const auto& bm : bodyEndTags) {
                                    const std::string bv = bm.count(k) ? bm.at(k) : preV;
                                    if (bv != preV) diff = true;
                                }
                                if (!diff) { regTagBySym[k] = preV; continue; }
                                const std::string ph = fresh();
                                std::string inc = "[ " + preV + ", %" + Lnomatch + " ]";
                                for (size_t ci2 = 0; ci2 < bodyEndTags.size(); ++ci2) {
                                    const std::string bv = bodyEndTags[ci2].count(k) ? bodyEndTags[ci2].at(k) : preV;
                                    inc += ", [ " + bv + ", %" + bodyL[ci2] + " ]";
                                }
                                line(ph + " = phi i64 " + inc);
                                regTagBySym[k] = ph;
                            }
                        } else regTagBySym = savedTag;
                        restoreFacts(mergedFacts);
                        return;
                    }
                }
            }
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
                        dynGone<void>("dyn-line-emit");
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

        int Emitter::regTagPrintRun(int i, int e, std::string& keyOut) {
            const auto keyOfPrint = [&](int si) -> std::string {
                const Stmt& st = pf->stmts[(size_t)si];
                if (st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)pf->exprs.size()) return "";
                const Expr& pe = pf->exprs[(size_t)st.expr];
                if (pe.kind != ExprKind::Name) return "";
                const std::string ptr = addrOfName(pe);
                if (ptr.empty() || ptr[0] != '@') return "";
                const std::string key = stripCopySuffix(ptr.substr(1));
                if (!regTagOptions.count(key) || !regTagBySym.count(key)) return "";
                return key;
            };
            const std::string k0 = keyOfPrint(i);
            if (k0.empty()) return 0;
            int run = 1;
            for (int j = i + 1; j < e && j < (int)pf->stmts.size(); ++j) {
                if (rp::modules::stmtSpanEnd(pf->stmts, j) != j + 1) break;  // 仅单语句跨度的直属 PrintStmt 可连折
                if (keyOfPrint(j) != k0) break;
                ++run;
            }
            if (run < 2) return 0;
            keyOut = k0;
            return run;
        }

        void Emitter::emitPrintRegTagRun(const std::string& key, int count) {
            // 寄存器 tag 连打分派（与 PrintStmt 单次分派同形）：tag 只判一次，各选项块内值连打 count 遍（每遍带换行）
            const auto& opts = regTagOptions[key];
            const std::string tagv = regTagBySym[key];
            const std::string Ljoin = freshLabel(), Ldef = freshLabel();
            std::vector<std::string> optL(opts.size());
            for (auto& x : optL) x = freshLabel();
            line("switch i64 " + tagv + ", label %" + Ldef + " [");
            for (size_t oi = 0; oi < opts.size(); ++oi)
                line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
            line("]");
            const auto emitOnce = [&](const RegTagOption& op) {
                if (op.kind == 1) {
                    const std::string sym = litSymFor(fileId, 't', 0, op.text, false);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " +
                         std::to_string(op.text.size()) + ")");
                } else if (op.kind == 2) {
                    for (const char ch : op.text)
                        line(fresh() + " = call i32 @putchar(i32 " +
                             std::to_string((unsigned char)ch) + ")");
                } else {
                    const std::string ngp = fresh();
                    line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                    line(fresh() + " = call i64 @write(i32 1, ptr " + ngp + ", i64 4)");
                }
                line(fresh() + " = call i32 @putchar(i32 10)");
                line(fresh() + " = call i32 @fflush(ptr null)");  // 每遍换行后刷新：write 与 putchar 交错保序
            };
            for (size_t oi = 0; oi < opts.size(); ++oi) {
                block(optL[oi]);
                for (int k = 0; k < count; ++k) emitOnce(opts[oi]);
                br(Ljoin);
            }
            block(Ldef);
            { const RegTagOption noneOpt{0, ""};
              for (int k = 0; k < count; ++k) emitOnce(noneOpt); }
            br(Ljoin);
            block(Ljoin);
        }

    }  // namespace detail
}  // namespace rp::cli
