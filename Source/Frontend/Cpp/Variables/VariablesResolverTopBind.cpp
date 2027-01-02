#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

// VarResolver 方法定义：顶层变量绑定三件（bindOneTopVar/bindTopImport/bindTopAddr；类声明在 VariablesResolver.h；自 VariablesResolverTop.cpp 拆出）。

namespace rp::modules {
    namespace variables {

            // 单条顶层语句内变量记录绑定（env 为当前语句作用域；mode 1 循环体 / 2 语句内）
        void VarResolver::bindOneTopVar(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env, int mode, bool initCtx) {
                const std::string& seg = stmt.segment;
                const std::string scope = scopeKeyOf(tc.fid, seg);
                if (stmt.valueKind == VarValueKind::Ref) {
                    if (stmt.valueParts.size() == 1) {
                        const std::string& rname = stmt.valueParts[0];
                        const auto eit = env.find(rname);
                        if (eit != env.end() && eit->second.kind != VarBinding::Unresolved) {
                            if (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)
                                setOuterCellsTop(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                 stmt.valueCellName, stmt.valueImportRec, eit->second.ref, eit->second.rec);
                            else {
                                stmt.valueBinding = eit->second.kind;
                                stmt.valueSlot = eit->second.slot;
                            }
                        } else {
                            const Binding* mb = tc.file.bindings.find({seg, rname});
                            const auto fm = sys_.scopeFuncMember(scope, rname, false);
                            if (!(mb != nullptr && !mb->isFunction) &&
                                tc.blockBound[stmt.blockId].count(rname) == 0 &&
                                trueCells.count(trueKey(scope, rname)) == 0 &&
                                fm.first >= 0) {
                                // 右值是同作用域函数名：函数值赋值（槽位形态由 FuncAddrAnalyzer 判定）
                                stmt.funcValueFile = fm.first;
                                stmt.funcValueFunc = fm.second;
                            } else {
                                const auto [ref, vrec] = topLookup(tc, stmt.blockId, scope, rname, false, stmt.location);
                                setOuterCellsTop(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                 stmt.valueCellName, stmt.valueImportRec, ref, vrec);
                            }
                        }
                    } else {
                        deferred.emplace_back(&stmt, tc.fid);
                    }
                } else if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
                    BindCtx c = makeTopCtx(tc, env, seg, stmt.blockId, mode);
                    bindExpr(tc.pf, stmt.exprIndex, c);
                }
                if (stmt.form == VarForm::ImportBind) {
                    bindTopImport(tc, stmt, stmtIdx, env, mode);
                    return;
                }
                if (bindTopAddr(tc, stmt, stmtIdx, env)) return;
                if (stmt.lhsParts.size() > 1) {
                    if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                        deferred.emplace_back(&stmt, tc.fid);
                    return;
                }
                const std::string& name = stmt.name;
                const auto eit = env.find(name);
                const VarBinding localKind = mode == 1 ? VarBinding::LoopLocal : VarBinding::InitLocal;
                switch (stmt.form) {
                    case VarForm::DeclSemi:   // 语句内单独声明：本语句块新建局部
                        stmt.binding = localKind;
                        stmt.slot = tc.topNextSlot++;
                        env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                        break;
                    case VarForm::ColonEq:   // 语句内 := 重声明：非 init 时已有格（env 外层格/块已绑/真全局）与 = 同绑该格，无绑定才在本块新建局部（真全局只在块顶层 := 成，见主遍；init 区间保持影子新建）
                        if (!initCtx && eit != env.end() && eit->second.kind != VarBinding::Unresolved &&
                            (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)) {
                            setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                             stmt.cellName, stmt.importRec, eit->second.ref, eit->second.rec);
                        } else if (!initCtx && (tc.blockBound[stmt.blockId].count(name) || trueCells.count(trueKey(scope, name)))) {
                            const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, false, stmt.location);
                            setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                             stmt.cellName, stmt.importRec, ref, lrec);
                        } else if (stmt.litPoolBind) {
                            stmt.binding = VarBinding::LiteralGlobal;
                            stmt.cellScope = "LIT";
                            stmt.cellFile = tc.fid;
                            stmt.cellBlock = -1;
                            stmt.cellName = stmt.litPoolCell;
                            stmt.addrAliased = true;
                            env[name] = {VarBinding::LiteralGlobal, -1,
                                       CellRef{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName},
                                       -1, -1, false, -1};
                        } else {
                            stmt.binding = localKind;
                            stmt.slot = tc.topNextSlot++;
                            env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                        }
                        break;
                    case VarForm::Assign:
                        if (stmt.weak && stmt.valueKind == VarValueKind::Ref && !stmt.valueParts.empty() &&
                            stmt.valueBinding != VarBinding::Unresolved) {
                            const std::string& rname = stmt.valueParts[0];
                            const auto rit = env.find(rname);
                            if (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal) {
                                CellRef tref{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock,
                                             stmt.valueScope, stmt.valueCellName};
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, tref, stmt.valueImportRec);
                                env[name] = (rit != env.end() && rit->second.kind != VarBinding::Unresolved)
                                    ? rit->second
                                    : NameState{stmt.valueBinding, stmt.valueImportRec, tref, -1, -1, false, -1};
                            } else {
                                stmt.binding = stmt.valueBinding;
                                stmt.slot = stmt.valueSlot;
                                env[name] = (rit != env.end() && rit->second.kind != VarBinding::Unresolved)
                                    ? rit->second
                                    : NameState{stmt.binding, -1, {}, stmtIdx, stmt.slot, false, -1};
                            }
                        } else if (eit != env.end() && eit->second.kind != VarBinding::Unresolved) {
                            if (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, eit->second.ref, eit->second.rec);
                            else {
                                stmt.binding = eit->second.kind;
                                stmt.slot = eit->second.slot;
                            }
                        } else if (tc.blockBound[stmt.blockId].count(name) || trueCells.count(trueKey(scope, name))) {
                            const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, false, stmt.location);
                            setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                             stmt.cellName, stmt.importRec, ref, lrec);
                        } else if (stmt.litPoolBind) {
                            stmt.binding = VarBinding::LiteralGlobal;
                            stmt.cellScope = "LIT";
                            stmt.cellFile = tc.fid;
                            stmt.cellBlock = -1;
                            stmt.cellName = stmt.litPoolCell;
                            stmt.addrAliased = true;
                            env[name] = {VarBinding::LiteralGlobal, -1,
                                       CellRef{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName},
                                       -1, -1, false, -1};
                        } else {
                            stmt.binding = localKind;
                            stmt.slot = tc.topNextSlot++;
                            env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                        }
                        break;
                    case VarForm::GlobalSemi:
                    case VarForm::GlobalAssign:   // 顶层语句内 global：语句局部、只执行一次（Codegen 按形态加守卫）
                        stmt.binding = localKind;
                        stmt.slot = tc.topNextSlot++;
                        env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                        break;
                    case VarForm::ExternDecl:
                    case VarForm::ExternAssign:
                        throw Error(stmt.location, "extern 只能在函数体内声明");
                    case VarForm::ImportBind:
                        break;   // 已在上方处理
                }
        }

            // 顶层 init 影子：新建 InitLocal 若本块/真全局同名已绑，记拷贝入来源（test 同 topLookup 口径）
        // 顶层语句内 import 绑定（同函数内口径，只在本作用域顺序绑定；bindOneTopVar 前段）
        void VarResolver::bindTopImport(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env, int mode) {
            const std::string& seg = stmt.segment;
            // 语句内 import：同函数内口径，只在本作用域顺序绑定
            const ImpClass cls = classifyImport(tc.file, stmt);
            const std::string effName = stmt.nameImplicit
                ? (cls.kind == 2 ? stmt.lhsParts.back()
                                 : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                : stmt.name;
            stmt.name = effName;
            const VarBinding localKind = mode == 1 ? VarBinding::LoopLocal : VarBinding::InitLocal;
            if (cls.kind == 2) {
                ImportBindRec rec;
                rec.kind = VarBinding::BlockGlobal;
                rec.scope = cls.scope;
                rec.member = stmt.lhsParts.back();
                rec.bindName = effName;
                rec.seq = 0;
                rec.fid = tc.fid;
                rec.blockId = stmt.blockId;
                rec.loc = stmt.location;
                rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                const int ridx = (int)importBinds.size();
                importBinds.push_back(rec);
                stmt.binding = VarBinding::BlockGlobal;
                stmt.cellScope = cls.scope;
                stmt.cellFile = -1;
                stmt.cellBlock = -1;
                stmt.cellName = rec.member;
                stmt.importRec = ridx;
                env[effName] = {VarBinding::BlockGlobal, ridx, rec.ref};
            } else if (cls.kind == 1) {
                stmt.binding = localKind;
                stmt.cellName = effName;
                stmt.slot = tc.topNextSlot++;
                env[effName] = {localKind, -1, {}, stmtIdx, stmt.slot, true};
                tc.topModuleNames.insert(seg + '\x1f' + effName);
            } else {
                stmt.binding = VarBinding::Unresolved;   // 单个函数导入：裸名变量不绑
            }
            return;
        }

        // address(getaddress(目标))：LHS 直绑目标格/字面量格（第 8 篇，顶层语句内口径）；已处理返回 true
        bool VarResolver::bindTopAddr(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env) {
            if (!(stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)tc.pf.exprs.size() &&
                  stmt.lhsParts.size() == 1)) return false;
            const Expr& te = tc.pf.exprs[(size_t)stmt.addrTargetExpr];
            bool addrHandled = false;
            int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
            if ((!stmt.addrDeadInit || addrDirectOverwriteFits(tc.pf, stmt)) && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
            }
            else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                        (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                        te.args[0] < (int)tc.pf.exprs.size()) {
                // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                const Expr& ae = tc.pf.exprs[(size_t)te.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                    litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                }
            }
            if (litText != nullptr) {
                stmt.binding = VarBinding::LiteralGlobal;
                stmt.cellScope = "LIT";
                stmt.cellFile = tc.fid;
                stmt.cellBlock = -1;
                stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                env[stmt.name] = {VarBinding::LiteralGlobal, -1,
                                   CellRef{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName},
                                   -1, -1, false, -1};
                addrHandled = true;
            } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                       te.bindKind != VarBinding::Unresolved) {
                const auto rit = env.find(te.parts[0]);
                const bool ritOk = rit != env.end() && rit->second.kind != VarBinding::Unresolved;
                if (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal) {
                    CellRef tref{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName};
                    setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                     stmt.cellName, stmt.importRec, tref, te.bindRec);
                    env[stmt.name] = ritOk ? rit->second
                        : NameState{te.bindKind, te.bindRec, tref, -1, -1, false, -1};
                    addrHandled = true;
                } else if (te.bindKind == VarBinding::LiteralGlobal) {
                    stmt.binding = VarBinding::LiteralGlobal;
                    stmt.cellScope = te.bindScope;
                    stmt.cellFile = te.bindFile;
                    stmt.cellBlock = -1;
                    stmt.cellName = te.bindCellName;
                    env[stmt.name] = ritOk ? rit->second
                        : NameState{VarBinding::LiteralGlobal, -1,
                                    CellRef{VarBinding::LiteralGlobal, te.bindFile, -1, te.bindScope, te.bindCellName},
                                    -1, -1, false, -1};
                    addrHandled = true;
                } else {
                    stmt.binding = te.bindKind;
                    stmt.slot = te.bindParam;
                    env[stmt.name] = ritOk ? rit->second
                        : NameState{te.bindKind, -1, {}, stmtIdx, te.bindParam, false, -1};
                    addrHandled = true;
                }
            }
            if (addrHandled) { stmt.addrAliased = true; return true; }
            return false;
        }

    }  // namespace variables
}  // namespace rp::modules
