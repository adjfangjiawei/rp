#include "FlatPieces.h"
#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "StoreEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        void CallEmitter::setupPrivSlots(int encFunc, const FunctionDecl* fn) {
            em_.privPtrByBase.clear();
            em_.privInitByBase.clear();
            if (!fn || encFunc < 0 || !em_.pf || !em_.pf->hasExprLayer()) return;
            const AuxIndex& aux = em_.auxIndex();
            const auto nit = aux.privNamesByEnc.find(encFunc);
            std::vector<std::string> names = nit == aux.privNamesByEnc.end() ? std::vector<std::string>{} : nit->second;
            if (names.empty()) return;
            const std::vector<std::vector<std::string>>& keys = CallEmitter(em_).keysFor(em_.fileId, encFunc);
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
                const std::string v = em_.dynGone<std::string>("loadFrom");
                return tnOf.emplace(pos, em_.dynGone<std::string>("callRt")).first->second;
            };
            std::string slot = std::to_string(nk - 1);   // 裸值文本，select 两操作数都须带类型
            for (int k = 0; k < nk - 1; ++k) {
                std::string cond;
                for (int q = 0; q < (int)inputs.size(); ++q) {
                    const std::string& want = keys[(size_t)k][(size_t)q];
                    if (want.empty()) continue;
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, want, false);
                    const std::string lit = em_.dynGone<std::string>("litConst");
                    const std::string eq = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    if (cond.empty()) cond = eq;
                    else {
                        const std::string a2 = em_.fresh();
                        em_.line(a2 + " = and i1 " + cond + ", " + eq);
                        cond = a2;
                    }
                }
                if (cond.empty()) continue;
                const std::string sel = em_.fresh();
                em_.line(sel + " = select i1 " + cond + ", i64 " + std::to_string(k) + ", i64 " + slot);
                slot = sel;
            }
            for (const std::string& nm : names) {
                const std::string base = privateCellSymbol(em_.fileId, encFunc, nm);
                for (int k = 0; k < nk; ++k) {
                    LiteralEmitter(em_).ensureCell(base + "$k" + std::to_string(k), true);
                    LiteralEmitter(em_).ensureCell(base + "$ik" + std::to_string(k), true, true);
                }
                std::string ptr = "@" + base + "$k" + std::to_string(nk - 1);
                std::string iptr = "@" + base + "$ik" + std::to_string(nk - 1);
                for (int k = nk - 2; k >= 0; --k) {
                    const std::string eqk = em_.fresh();
                    em_.line(eqk + " = icmp eq i64 " + slot + ", " + std::to_string(k));
                    const std::string sel = em_.fresh();
                    em_.line(sel + " = select i1 " + eqk + ", ptr @" + base + "$k" + std::to_string(k) + ", ptr " + ptr);
                    ptr = sel;
                    const std::string seli = em_.fresh();
                    em_.line(seli + " = select i1 " + eqk + ", ptr @" + base + "$ik" + std::to_string(k) + ", ptr " + iptr);
                    iptr = seli;
                }
                em_.privPtrByBase[base] = ptr;
                em_.privInitByBase[base] = iptr;
            }
        }

        void StmtEmitter::emitVarStmtByIndex(int vi) {
            const VarStmt& st = em_.pf->variables[(size_t)vi];
            if (st.addrAliased || st.addrDeadInit) {  // 别名绑定不写初值（与目标同格）；死初值从未被观察，不落格
                if (st.addrAliased) FlatPiecesEmitter(em_).snapshotAliasEntry(st);  // F: 补丁后别名拷贝按值快照（源条目复制为目标自有条目）
                return;
            }
            if (st.form == VarForm::ImportBind) { emitVarStmtImportBind(st, vi); return; }
            if (st.form == VarForm::ExternDecl) return;
            if (isLocalish(st.binding)) { storeVarInit(st, vi, em_.ptrOfLocalish(st.ownerFunc, st.slot)); return; }
            if (st.binding == VarBinding::PrivateGlobal) { emitVarStmtPrivate(st, vi); return; }
            if (st.binding == VarBinding::BlockGlobal || st.binding == VarBinding::TrueGlobal) {
                const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                KindsEmitter(em_).computeKinds();
                const std::string sym = cellSymbol(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, em_.fileId, st.enclosingFunc);
                if (!em_.constCellBySym.count(em_.stripCopySuffix(sym)))
                    storeVarInit(st, vi, LiteralEmitter(em_).cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
            }
            if (st.binding == VarBinding::LiteralGlobal) {
                // 字面量绑定变量的整体赋值写入池格（别名声明已在上方 addrAliased 返回，不到此处）；
                // 编译期常量格零存储：不写池格，读点经 constCellTVal 惰性取池指针
                KindsEmitter(em_).computeKinds();
                const std::string sym = cellSymbol(st.binding, st.cellScope, st.cellFile, st.cellBlock, st.cellName, em_.fileId, st.enclosingFunc);
                if (!em_.constCellBySym.count(em_.stripCopySuffix(sym)))
                    storeVarInit(st, vi, LiteralEmitter(em_).cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, st.cellName, st.enclosingFunc));
            }
        }

        std::string StmtEmitter::varStmtValue(const VarStmt& st) {
            if (st.clearValue) return em_.noneVal();
            // 函数值赋值（FuncAddrAnalyzer 定案）：常量化槽不写跳转地址；存储形态写 tag+地址
            if (st.funcValueFile >= 0) {
                if (st.funcSlotConstFile >= 0) return em_.noneVal();
                return CallEmitter(em_).funcPtrConstT(st.funcValueFile, st.funcValueFunc).v;
            }
            switch (st.valueKind) {
                case VarValueKind::Expr: {
                    if (st.exprIndex >= 0 && st.exprIndex < (int)em_.pf->exprs.size()) {
                        const Expr& re = em_.pf->exprs[(size_t)st.exprIndex];
                        if (re.funcValue) {
                            if (st.funcSlotConstFile >= 0) return em_.noneVal();
                            if (re.funcRefFile >= 0) return CallEmitter(em_).funcPtrConstT(re.funcRefFile, re.funcRefFunc).v;
                            if (re.funcSlotStored) return ValueEmitter(em_).emitValue(st.exprIndex);
                            return CallEmitter(em_).funcPtrConstT(re.funcSlotConstFile, re.funcSlotConstFunc).v;
                        }
                    }
                    return st.exprIndex >= 0 ? ValueEmitter(em_).emitValue(st.exprIndex) : std::string(em_.noneVal());
                }
                case VarValueKind::Ref: {
                    if (isLocalish(st.valueBinding)) {
                        return em_.dynGone<std::string>("loadFrom");
                    } else if (st.valueBinding == VarBinding::BlockGlobal ||
                               st.valueBinding == VarBinding::TrueGlobal ||
                               st.valueBinding == VarBinding::PrivateGlobal) {
                        const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                            : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                        const int cf = st.valueBinding == VarBinding::PrivateGlobal ? em_.fileId : st.valueCellFile;
                        return em_.dynGone<std::string>("loadFrom");
                    }
                    return em_.noneVal();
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
                case VarValueKind::TrueLit: return em_.dynGone<std::string>("tagConst");
                case VarValueKind::FalseLit: return em_.dynGone<std::string>("tagConst");
                default: return em_.noneVal();
            }
        }

        bool StmtEmitter::storeVarInitRefRep(const VarStmt& st, int vi, const std::string& ptr) {
            // 虚重复 Ref 赋值（o=a 型）：只拷基底字节并同步快照（规范 A3 边界传播），
            // 目标为输出格 %aI 时按槽形态落格（内联槽拷字节、描述符槽存基底指针描述符）
            if (st.valueKind == VarValueKind::Ref && st.repBase >= 0 && !ptr.empty()) {
                KindsEmitter(em_).computeKinds();
                std::string srcPtr;
                if (isLocalish(st.valueBinding) && st.valueSlot >= 0)
                    srcPtr = em_.ptrOfLocalish(st.valueOwnerFunc >= 0 ? st.valueOwnerFunc : st.enclosingFunc, st.valueSlot);
                else if (st.valueBinding == VarBinding::BlockGlobal || st.valueBinding == VarBinding::TrueGlobal ||
                         st.valueBinding == VarBinding::PrivateGlobal || st.valueBinding == VarBinding::LiteralGlobal) {
                    const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                        : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                    const int cf = st.valueBinding == VarBinding::PrivateGlobal ? em_.fileId : st.valueCellFile;
                    const std::string sym2 = LiteralEmitter(em_).cellSymOf(st.valueBinding, st.valueScope, cf, st.valueCellBlock, nm, st.enclosingFunc);
                    if (!sym2.empty()) srcPtr = LiteralEmitter(em_).cellOf(st.valueBinding, st.valueScope, cf, st.valueCellBlock, nm, st.enclosingFunc);
                }
                CellInfo dstInfo;
                bool haveDst = false;
                if (ptr[0] == '@') { dstInfo = StoreEmitter(em_).infoForPtr(ptr); haveDst = true; }
                else if (isLocalish(st.binding) && st.slot >= 0 && st.slot < (int)em_.curSlotInfo.size()) { dstInfo = em_.curSlotInfo[(size_t)st.slot]; haveDst = true; }
                if (!srcPtr.empty() && haveDst && (dstInfo.kind == CellKind::Str || dstInfo.kind == CellKind::Bytes)) {
                    if (!ptr.empty() && ptr[0] == '@') {
                        // 全局目标格强制声明：零存储分类（SSA直传/常量格/寄存器tag）的格 ensureCell 早返不建声明，
                        // 拦截按裸指针发射引用即未定义值——直接按 dstInfo 登记（已声明则跳过，与 ensureCell 同口径）
                        const std::string s2 = ptr.substr(1);
                        em_.declaredSyms.insert(s2);
                        if (em_.pending.find("@" + s2 + " =") == std::string::npos) {
                            const std::string ty2 = KindsEmitter(em_).tyForInfo(dstInfo);
                            int al2 = 8;
                            if (dstInfo.kind == CellKind::Bool || dstInfo.kind == CellKind::None) al2 = 1;
                            else if (dstInfo.kind == CellKind::I32 || dstInfo.kind == CellKind::F32) al2 = 4;
                            em_.pending += "@" + s2 + " = dso_local global " + ty2 + " " + em_.zeroTextForInfo(dstInfo) +
                                       ", align " + std::to_string(al2) + "\n";
                        }
                    }
                    const CellInfo srcInfo = StoreEmitter(em_).infoForPtr(srcPtr);
                    if (!srcPtr.empty() && srcPtr[0] == '@') {
                        // 全局源格同理强制声明（cellOf 的 ensureCell 对零存储格早返）
                        const std::string s3 = srcPtr.substr(1);
                        em_.declaredSyms.insert(s3);
                        if (em_.pending.find("@" + s3 + " =") == std::string::npos) {
                            const std::string ty3 = KindsEmitter(em_).tyForInfo(srcInfo);
                            int al3 = 8;
                            if (srcInfo.kind == CellKind::Bool || srcInfo.kind == CellKind::None) al3 = 1;
                            else if (srcInfo.kind == CellKind::I32 || srcInfo.kind == CellKind::F32) al3 = 4;
                            em_.pending += "@" + s3 + " = dso_local global " + ty3 + " " + em_.zeroTextForInfo(srcInfo) +
                                       ", align " + std::to_string(al3) + "\n";
                        }
                    }
                    std::string srcBase;
                    // 源格为本帧唯一字面量绑定格（a="hello" 型本地格）：字节直取池格指针——
                    // 本地格返回后即失效，输出描述符绝不能指向本帧格（悬垂读）；其余源（形参/全局格）长寿命稳定
                    {
                        int litCnt9 = 0;
                        const VarStmt* litVs9 = nullptr;
                        // 源格键（按 dstOfVar 键等值匹配：裸 binding+name 会把同名异格误配——顶层变量与
                        // 函数内同名变量 binding 同枚举、name 同字面，扫描误认唯一字面量绑定而走池直取，
                        // 源格从未声明（@rpB 未定义）且跳过 cellOf 登记）。键形态与 resolveName 一致：
                        // 槽键 {false,slotKey}、格键 {true,sym}。
                        std::pair<bool, std::string> srcKey9{false, ""};
                        if (isLocalish(st.valueBinding) && st.valueSlot >= 0)
                            srcKey9 = {false, slotKeyOf(em_.fileId, st.valueOwnerFunc >= 0 ? st.valueOwnerFunc : st.enclosingFunc, st.valueSlot)};
                        else if (st.valueBinding == VarBinding::BlockGlobal || st.valueBinding == VarBinding::TrueGlobal ||
                                 st.valueBinding == VarBinding::PrivateGlobal || st.valueBinding == VarBinding::LiteralGlobal) {
                            const std::string nm9 = !st.valueCellName.empty() ? st.valueCellName
                                : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                            const int cf9 = st.valueBinding == VarBinding::PrivateGlobal ? em_.fileId : st.valueCellFile;
                            srcKey9 = {true, LiteralEmitter(em_).cellSymOf(st.valueBinding, st.valueScope, cf9, st.valueCellBlock, nm9, st.enclosingFunc)};
                        }
                        for (const VarStmt& sv9 : em_.pf->variables) {
                            if (sv9.valueKind != VarValueKind::BasicLit || sv9.enclosingFunc != st.enclosingFunc) continue;
                            if (sv9.basicKind != BasicKind::String && sv9.basicKind != BasicKind::Bytes) continue;
                            if (!srcKey9.second.empty() && dstOfVar(sv9, em_.fileId) == srcKey9) { ++litCnt9; litVs9 = &sv9; }
                        }
                        if (litCnt9 == 1 && litVs9) {
                            const bool isB9 = litVs9->basicKind == BasicKind::Bytes;
                            const std::string sym9 = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, litVs9->textValue, isB9);
                            srcBase = em_.fresh();
                            em_.line(srcBase + " = getelementptr inbounds [" + std::to_string(litVs9->textValue.size()) + " x i8], ptr @" + sym9 + ", i64 0, i64 0");
                        }
                    }
                    if (srcBase.empty() && (srcInfo.kind == CellKind::Str || srcInfo.kind == CellKind::Bytes)) {
                        TVal sv = StoreEmitter(em_).loadNameTyped(srcPtr);
                        if (sv.ty == "%rp.Str") srcBase = ValueEmitter(em_).extractField("%rp.Str", sv.v, 0);
                        else if (sv.ty == "%rp.Bytes") {
                            const std::string bp = ValueEmitter(em_).extractField("%rp.Bytes", sv.v, 0);
                            const std::string bo = ValueEmitter(em_).extractField("%rp.Bytes", sv.v, 1);
                            srcBase = em_.fresh();
                            em_.line(srcBase + " = getelementptr inbounds i8, ptr " + bp + ", i64 " + bo);
                        }
                    }
                    if (!srcBase.empty()) {
                        const long long totLen = st.repRuntime ? st.repBase : st.repBase * std::max(st.repFactor, 0LL);
                        if (dstInfo.inlineLen >= 0) {
                            const std::string dst = em_.fresh();
                            em_.line(dst + " = getelementptr inbounds [" + std::to_string(dstInfo.inlineLen) + " x i8], ptr " + ptr + ", i64 0, i64 0");
                            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + srcBase + ", i64 " + std::to_string(st.repBase) + ")");
                        } else if (dstInfo.kind == CellKind::Str) {
                            TVal dv = ValueEmitter(em_).makeStrFromParts(srcBase, std::to_string(totLen), 2);
                            em_.line("store %rp.Str " + dv.v + ", ptr " + ptr);
                        } else {
                            TVal dv = ValueEmitter(em_).makeBytesFromParts(srcBase, "0", std::to_string(totLen), "0", 0);
                            em_.line("store %rp.Bytes " + dv.v + ", ptr " + ptr);
                        }
                        if (st.repRuntime) ValueEmitter(em_).storeSnapVal(ptr, ValueEmitter(em_).loadSnapVal(srcPtr));
                        else ValueEmitter(em_).storeSnapVal(ptr, std::to_string(std::max(st.repFactor, 0LL)));
                        if (!st.repRuntime) em_.cellLen[ptr] = totLen;
                        return true;
                    }
                }
            }
            return false;
        }

        bool StmtEmitter::storeVarInitSsaForward(const VarStmt& st, int vi, const std::string& skey) {
                if (em_.ssaForwardKeys.count(skey)) {
                    // 环携带格初值必须落格（环头擦直传后重装载读格）：走下方常规落格路径；正确性下界，非保守降级
                    if (em_.fwdLoopWrittenKeys.count(skey)) { em_.dynGone<void>("slowpath-loopcarried-init-cell"); return false; }  // 慢路径桩：环携带格初值退常规落格路径（环头擦直传后重装载读格），命中即崩溃
                    // SSA 直传：初值求值留寄存器并登记，读点直取代入（零格零存储）；准入域由 kindsConstCells 保证
                    TVal tv;
                    if (st.valueKind == VarValueKind::BasicLit) {
                        std::string sym2;
                        if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                            sym2 = LiteralEmitter(em_).litSymFor(em_.fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                        tv = ValueEmitter(em_).makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym2, st.basicType);
                    } else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) tv = ValueEmitter(em_).emitValueT(st.exprIndex);
                    else if (st.valueKind == VarValueKind::TrueLit) tv = ValueEmitter(em_).makeBoolT("true");
                    else if (st.valueKind == VarValueKind::FalseLit) tv = ValueEmitter(em_).makeBoolT("false");
                    else tv = ValueEmitter(em_).makeNoneT();
                    em_.ssaForwardBySym[skey] = tv;
                    return true;
                }
            return false;
        }

        bool StmtEmitter::storeVarInitRegTag(const VarStmt& st, int vi, const std::string& skey) {
                if (em_.regTagKeys.count(skey)) {
                    // 寄存器 tag 变量初值：tag 置初值选项码（选项中无此值（穷举不可达初值）置 0，switch 汇合 phi 覆盖）
                    // 查无选项例外仅限声明初值记录（同键最早记录，穷举时初值不可达由汇合 phi 覆盖）；
                    // 其余写点查无选项即准入扫描不完整，崩溃桩禁静默置 0（曾致输出错值）
                    bool isDeclRec = false;
                    if (em_.pf) {
                        int declIdx = -1;
                        for (int i2 = 0; i2 < (int)em_.pf->variables.size(); ++i2) {
                            const auto dk6 = dstOfVar(em_.pf->variables[(size_t)i2], em_.fileId);
                            if (!dk6.first || em_.stripCopySuffix(dk6.second) != skey) continue;
                            if (declIdx < 0 || em_.pf->variables[(size_t)i2].location.line < em_.pf->variables[(size_t)declIdx].location.line ||
                                (em_.pf->variables[(size_t)i2].location.line == em_.pf->variables[(size_t)declIdx].location.line &&
                                 em_.pf->variables[(size_t)i2].location.col < em_.pf->variables[(size_t)declIdx].location.col)) declIdx = i2;
                        }
                        isDeclRec = (vi == declIdx);
                    }
                    RegTagOption io{0, ""};
                    bool haveIo = true;
                    if (st.valueKind == VarValueKind::BasicLit) {
                        if (st.basicKind == BasicKind::String) io = {1, st.textValue};
                        else if (st.basicKind == BasicKind::Int) io = {2, st.intText};
                        else if (st.basicKind == BasicKind::None) io = {0, ""};
                        else haveIo = false;
                    } else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) {
                        const Expr& ie = em_.pf->exprs[(size_t)st.exprIndex];
                        if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::String) io = {1, ie.textValue};
                        else if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::Int) io = {2, ie.intText};
                        else if (ie.kind == ExprKind::Literal && ie.basicKind == BasicKind::None) io = {0, ""};
                        else haveIo = false;
                    } else if (st.valueKind == VarValueKind::NoneLit) io = {0, ""};
                    else haveIo = false;
                    int code = 0;
                    if (haveIo) {
                        const auto& opts = em_.regTagOptions[skey];
                        bool foundIo = false;
                        for (size_t oi = 0; oi < opts.size(); ++oi)
                            if (opts[oi].kind == io.kind && opts[oi].text == io.text) { code = (int)oi; foundIo = true; break; }
                        if (!foundIo && !isDeclRec) em_.dynGone<void>("regtag-opt-missing");  // 准入保证：写点字面量必有对应选项（声明初值穷举不可达除外）
                    }
                    bool paySet = false;
                    if (!haveIo && st.valueKind == VarValueKind::Expr && st.exprIndex >= 0 &&
                        st.exprIndex < (int)em_.pf->exprs.size()) {
                        // 运行时 int-64 写/初值（分支影子声明 a=random(10)、a=n+0，或 a=random(10) 初值）：
                        // 右值必须真正求值，载荷取其 i64 SSA、tag 置 kind3 选项码（穷举不可达初值时无 kind3 选项、code 留 0 由汇合 phi 覆盖）
                        TVal iv = ValueEmitter(em_).emitValueT(st.exprIndex);
                        if (iv.ty == "i64" && !iv.isDyn() && !iv.v.empty()) {
                            const auto& opts = em_.regTagOptions[skey];
                            bool foundPay = false;
                            for (size_t oi = 0; oi < opts.size(); ++oi)
                                if (opts[oi].kind == 3) { code = (int)oi; foundPay = true; break; }
                            if (!foundPay && !isDeclRec) em_.dynGone<void>("regtag-opt-missing");  // 准入保证：运行时写必有 kind3 选项（声明初值穷举不可达除外）
                            em_.regPayloadBySym[skey] = iv.v;
                            paySet = true;
                        } else em_.dynGone<void>("regtag-payload-dyn");  // 准入按静态单成员 int-64：运行时须原生 i64 SSA 载荷
                    } else if (!haveIo && st.valueKind == VarValueKind::Ref) {
                        // 简单名引用右值（a=n）：按引用绑定字段直构源格指针载入（镜像 addrOfName），载荷取源 i64 SSA
                        std::string sptr;
                        const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                            : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                        if (isLocalish(st.valueBinding)) sptr = em_.ptrOfLocalish(st.valueOwnerFunc, st.valueSlot);
                        else if (st.valueBinding == VarBinding::LiteralGlobal)
                            sptr = LiteralEmitter(em_).cellOf(st.valueBinding, st.valueScope, st.valueCellFile, -1, nm, st.enclosingFunc);
                        else if (st.valueBinding == VarBinding::BlockGlobal || st.valueBinding == VarBinding::TrueGlobal ||
                                 st.valueBinding == VarBinding::PrivateGlobal) {
                            const int cf = st.valueBinding == VarBinding::PrivateGlobal
                                ? (st.valueCellFile >= 0 ? st.valueCellFile : em_.fileId) : st.valueCellFile;
                            sptr = LiteralEmitter(em_).cellOf(st.valueBinding, st.valueScope, cf, st.valueCellBlock, nm,
                                          st.valueBinding == VarBinding::PrivateGlobal && st.valueOwnerFunc >= 0 ? st.valueOwnerFunc : st.enclosingFunc);
                        }
                        if (sptr.empty()) em_.dynGone<void>("regtag-ref-dyn");
                        TVal iv = StoreEmitter(em_).loadNameTyped(sptr);
                        if (iv.ty == "i64" && !iv.isDyn() && !iv.v.empty()) {
                            const auto& opts = em_.regTagOptions[skey];
                            bool foundPay = false;
                            for (size_t oi = 0; oi < opts.size(); ++oi)
                                if (opts[oi].kind == 3) { code = (int)oi; foundPay = true; break; }
                            if (!foundPay && !isDeclRec) em_.dynGone<void>("regtag-opt-missing");  // 准入保证：运行时写必有 kind3 选项（声明初值穷举不可达除外）
                            em_.regPayloadBySym[skey] = iv.v;
                            paySet = true;
                        } else em_.dynGone<void>("regtag-payload-dyn");  // 准入按源格 int-64：运行时须原生 i64 SSA 载荷
                    }
                    em_.regTagBySym[skey] = std::to_string(code);
                    if (!paySet) em_.regPayloadBySym[skey] = "0";  // kind3 载荷缺省：字面量写/初值无运行时载荷（汇合 phi 未写边沿汇合前值）
                    return true;
                }
            return false;
        }

        bool StmtEmitter::storeVarInitAddrBind(const VarStmt& st, const std::string& ptr) {
            if (st.addrBind && st.addrTargetExpr >= 0 && st.addrTargetExpr < (int)em_.pf->exprs.size()) {
                // address(getaddress(已知字面量)) 绑自身格（逃逸/描述符格）：初值按目标字面量本身求值落格；
                // 求值 address() 表达式只得地址值，通用拷贝路径会把文本指针/长度丢成空（描述符格尤甚）
                const Expr& te = em_.pf->exprs[(size_t)st.addrTargetExpr];
                std::string text;
                bool known = false;
                if (te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) { text = te.textValue; known = true; }
                else if (te.kind == ExprKind::Call && te.parts.size() == 1 && (te.parts[0] == "bytes" || te.parts[0] == "str") &&
                         te.args.size() == 1 && te.args[0] >= 0 && te.args[0] < (int)em_.pf->exprs.size()) {
                    const Expr& ae = em_.pf->exprs[(size_t)te.args[0]];
                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) { text = ae.textValue; known = true; }
                }
                if (known) {
                    const CellInfo inf = StoreEmitter(em_).infoForPtr(ptr);
                    if ((inf.kind == CellKind::Str || inf.kind == CellKind::Bytes) && inf.inlineLen > 0 &&
                        (long long)text.size() <= inf.inlineLen) {
                        StoreEmitter(em_).storeInlineText(ptr, inf, text);
                        return true;
                    }
                    TVal tv = ValueEmitter(em_).emitValueT(st.addrTargetExpr);
                    StoreEmitter(em_).storeTyped(ptr, tv, inf, st.addrTargetExpr);
                    return true;
                }
            }
            return false;
        }

        void StmtEmitter::storeVarInit(const VarStmt& st, int vi, const std::string& ptr) {
            // F: Ref 整体拷贝（x=s）按值快照——源带条目时目标建自有条目副本（声明时刻逻辑值），
            // 此后目标读点经条目承载，不走只拷基底字节的旧路（旧路输出基底重复）；无条目无操作。
            (void)FlatPiecesEmitter(em_).snapshotAliasEntry(st);
            if (storeVarInitRefRep(st, vi, ptr)) return;
            if (!ptr.empty() && ptr[0] == '@') {
                KindsEmitter(em_).computeKinds();
                const std::string skey = em_.stripCopySuffix(ptr.substr(1));
                if (storeVarInitSsaForward(st, vi, skey)) { em_.litSourceState.byPtr.erase(ptr); return; }  // SSA 直传不落格缓冲：旧来源条目失效（读点走直传表）
                if (storeVarInitRegTag(st, vi, skey)) { em_.litSourceState.byPtr.erase(ptr); return; }  // 寄存器 tag 初值不写格缓冲：同上
            }
            if (storeVarInitAddrBind(st, ptr)) return;
            {
                const CellInfo inf = StoreEmitter(em_).infoForPtr(ptr);
                // Str/Bytes 内联格：已知文本直写格内并记长度事实（短写补零、事实=实际长度）；
                // 只走 Str 分支会漏 BasicLit bytes 赋值：storeTo 以 valExpr=-1 落格抹掉长度事实，读点按格宽误读
                if ((inf.kind == CellKind::Str || inf.kind == CellKind::Bytes) && inf.inlineLen > 0) {
                    std::string text;
                    bool ok = false;
                    if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0 && ValueEmitter(em_).constStringOfExpr(st.exprIndex, text)) ok = true;
                    else if (st.addrBind && st.addrTargetExpr >= 0 && st.addrTargetExpr < (int)em_.pf->exprs.size()) {
                        // address(getaddress(字面量)) 逃逸绑自身格：初值即目标字面量文本，直写格内
                        // （求值 address() 表达式只能得到地址值，拷贝路径会漏掉文本本体）
                        const Expr& te = em_.pf->exprs[(size_t)st.addrTargetExpr];
                        if (te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) { text = te.textValue; ok = true; }
                        else if (te.kind == ExprKind::Call && te.parts.size() == 1 && (te.parts[0] == "bytes" || te.parts[0] == "str") &&
                                 te.args.size() == 1 && te.args[0] >= 0 && te.args[0] < (int)em_.pf->exprs.size()) {
                            const Expr& ae = em_.pf->exprs[(size_t)te.args[0]];
                            if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) { text = ae.textValue; ok = true; }
                        }
                    }
                    else if (st.valueKind == VarValueKind::BasicLit &&
                             (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)) { text = st.textValue; ok = true; }
                    if (ok && (long long)text.size() <= inf.inlineLen) {
                        StoreEmitter(em_).storeInlineText(ptr, inf, text);
                        return;
                    }
                }
            }
            // 拼接目标直写（tryDestStringInline 运行期量长路径）已删除：Expr 初值落下方 typed 直存
            {
                const CellInfo infU = StoreEmitter(em_).infoForPtr(ptr);
                if (infU.kind == CellKind::UnionCompact) {
                    // 紧凑并集格初值：按字面量/表达式原生形态直存（none 写经 storeUnionCompact 新鲜零格消除零开销）
                    TVal tv;
                    if (st.valueKind == VarValueKind::BasicLit)
                        tv = ValueEmitter(em_).makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue,
                                          (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                                              ? LiteralEmitter(em_).litSymFor(em_.fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes) : std::string(),
                                          st.basicType);
                    else if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) tv = ValueEmitter(em_).emitValueT(st.exprIndex);
                    else if (st.valueKind == VarValueKind::TrueLit) tv = ValueEmitter(em_).makeBoolT("true");
                    else if (st.valueKind == VarValueKind::FalseLit) tv = ValueEmitter(em_).makeBoolT("false");
                    else tv = ValueEmitter(em_).makeNoneT();
                    StoreEmitter(em_).storeTyped(ptr, tv, infU, st.valueKind == VarValueKind::Expr ? st.exprIndex : -1);
                    return;
                }
            }
            if (st.valueKind == VarValueKind::TrueLit || st.valueKind == VarValueKind::FalseLit) {
                // 布尔字面量赋值 typed 直存：与 BasicLit 同路拦截于通用路径之前——原漏拦截，
                // 分支/循环内写（b=false）绕过 SSA 直传与紧凑并集路由后落 stmtValue 通用路径
                // 触发 tagConst 桩（bool_loop 等）。原生格（含 Tagged/Bool）经 makeBoolT 成
                // TVal 后 storeTyped 原生存（打印按值选 true/false 字面量）；非原生格才装箱（已删路径）。
                const CellInfo infB = StoreEmitter(em_).infoForPtr(ptr);
                const bool plainNativeB = infB.kind == CellKind::Tagged || infB.kind == CellKind::Bool || infB.kind == CellKind::I32 || infB.kind == CellKind::I64 || infB.kind == CellKind::I128 || infB.kind == CellKind::F32 || infB.kind == CellKind::F64 || infB.kind == CellKind::Str || infB.kind == CellKind::Bytes;
                TVal tv = ValueEmitter(em_).makeBoolT(st.valueKind == VarValueKind::TrueLit ? "true" : "false");
                if (plainNativeB) {
                    if (tv.isDyn()) {
                        std::fprintf(stderr, "internal error: boxed bool literal for native cell\n");
                        std::abort();
                    }
                    StoreEmitter(em_).storeTyped(ptr, tv, infB, -1);
                    return;
                }
                StoreEmitter(em_).storeTo(ptr, em_.dynGone<std::string>("packToDyn"), false, -1);
                return;
            }
            if (st.valueKind == VarValueKind::BasicLit) {
                // 按字面量类型直写(极其严重bug修复): 原经 varStmtValue(st)->litConst 无条件装进 通用值盒
                // 再由 storeTo 拆回原生格。现字面量经 makeLiteralT 按其类型成 TVal: 原生格直接
                // storeTyped 原生存(装箱往返消除, 发射指令只减不增, 编译后程序无运行期损失);
                // 非原生格(Dyn/Tuple)才 packToDyn 装箱；Tagged 格经 storeTyped 分派 storeTagged 只写 1B 来源下标直引字面量池——装箱只对真动态格合法。
                const CellInfo inf3 = StoreEmitter(em_).infoForPtr(ptr);
                const bool plainNative = inf3.kind == CellKind::Tagged || inf3.kind == CellKind::Bool || inf3.kind == CellKind::I32 || inf3.kind == CellKind::I64 || inf3.kind == CellKind::I128 || inf3.kind == CellKind::F32 || inf3.kind == CellKind::F64 || inf3.kind == CellKind::Str || inf3.kind == CellKind::Bytes;
                std::string sym;
                if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                    sym = LiteralEmitter(em_).litSymFor(em_.fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                TVal tv = ValueEmitter(em_).makeLiteralT(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym, st.basicType);
                if (plainNative) {
                    if (tv.isDyn()) {
                        // 极其严重bug: 原生格字面量仍被装进 通用值盒——立即崩溃, 不得静默发射装箱往返 IR
                        std::fprintf(stderr, "internal error: boxed literal for native cell\n");
                        std::abort();
                    }
                    StoreEmitter(em_).storeTyped(ptr, tv, inf3, -1);
                    return;
                }
                StoreEmitter(em_).storeTo(ptr, em_.dynGone<std::string>("packToDyn"), false, -1);
                return;
            }
            if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0) {
                // 类型化初值直存: 格种类编译期定为原生格时, 表达式值经 emitValueT 原生 SSA 直存,
                // 不经已删通用值盒装箱 (stmtValue/emitValue 桩仅留真动态格); 不记录任何运行期类型。
                const CellInfo infN = StoreEmitter(em_).infoForPtr(ptr);
                const bool plainNativeN = infN.kind == CellKind::Tagged || infN.kind == CellKind::Bool || infN.kind == CellKind::I32 || infN.kind == CellKind::I64 || infN.kind == CellKind::I128 || infN.kind == CellKind::F32 || infN.kind == CellKind::F64 || infN.kind == CellKind::Str || infN.kind == CellKind::Bytes;
                if (plainNativeN) {
                    TVal tv = ValueEmitter(em_).emitValueT(st.exprIndex);
                    StoreEmitter(em_).storeTyped(ptr, tv, infN, st.exprIndex);
                    return;
                }
            }
            StoreEmitter(em_).storeTo(ptr, varStmtValue(st), em_.typeNeedsCopy(st.exprIndex), st.exprIndex);
        }

        void StmtEmitter::emitVarStmtImportBind(const VarStmt& st, int vi) {
            // 导入绑定：成员导入指向源格（带 =值 时在绑定点向源格存初值）；
            // shared 模块导入的真全局格声明即建格（模块值不存格，后续点分读写定源）。
            const bool hasValue = st.valueKind != VarValueKind::NoneLit;
            if (st.binding == VarBinding::TrueGlobal) {
                const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                const std::string ptr = LiteralEmitter(em_).cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc);
                if (hasValue) storeVarInit(st, vi, ptr);
            } else if (hasValue && st.binding == VarBinding::BlockGlobal) {
                const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                storeVarInit(st, vi, LiteralEmitter(em_).cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
            } else if (hasValue && isLocalish(st.binding)) {
                storeVarInit(st, vi, em_.ptrOfLocalish(st.ownerFunc, st.slot));
            }
            return;
        }

        void StmtEmitter::emitVarStmtPrivate(const VarStmt& st, int vi) {
            const std::string cellSym = privateCellSymbol(em_.fileId, st.enclosingFunc, st.name);
            const auto pit2 = em_.privPtrByBase.find(cellSym);
            if (pit2 != em_.privPtrByBase.end()) {
                const std::string& ptr = pit2->second;
                const std::string& iptr = em_.privInitByBase[cellSym];
                if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                    const std::string g = em_.fresh(), c = em_.fresh();
                    const std::string Ldo = em_.freshLabel() + "d", Lskip = em_.freshLabel() + "s", Ljoin = em_.freshLabel() + "j";
                    em_.line(g + " = load i8, ptr " + iptr);
                    em_.line(c + " = icmp eq i8 " + g + ", 0");
                    em_.brIf(c, Ldo, Lskip);
                    em_.block(Ldo);
                    storeVarInit(st, vi, ptr);
                    em_.line("store i8 1, ptr " + iptr);
                    em_.br(Ljoin);
                    em_.block(Lskip);
                    em_.br(Ljoin);
                    em_.block(Ljoin);
                } else {
                    storeVarInit(st, vi, ptr);
                }
                return;
            }
            if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                LiteralEmitter(em_).ensureCell(cellSym, true);
                LiteralEmitter(em_).ensureCell(cellSym + "$init", true, true);
                const std::string g = em_.fresh(), c = em_.fresh();
                const std::string Ldo = em_.freshLabel() + "d", Lskip = em_.freshLabel() + "s", Ljoin = em_.freshLabel() + "j";
                em_.line(g + " = load i8, ptr @" + cellSym + "$init");
                em_.line(c + " = icmp eq i8 " + g + ", 0");
                em_.brIf(c, Ldo, Lskip);
                em_.block(Ldo);
                storeVarInit(st, vi, "@" + cellSym);
                em_.line("store i8 1, ptr @" + cellSym + "$init");
                em_.br(Ljoin);
                em_.block(Lskip);
                em_.br(Ljoin);
                em_.block(Ljoin);
            } else {
                LiteralEmitter(em_).ensureCell(cellSym, true);
                storeVarInit(st, vi, "@" + cellSym);
            }
            return;
        }


    }  // namespace detail
}  // namespace rp::cli
