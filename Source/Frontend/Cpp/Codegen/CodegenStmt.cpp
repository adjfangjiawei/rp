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
