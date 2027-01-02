#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

// VarResolver 方法定义：函数体变量绑定三件（bindFuncVar/bindFuncImport/bindFuncAddr；类声明在 VariablesResolver.h；自 VariablesResolverFunc.cpp 拆出）。

namespace rp::modules {
    namespace variables {


        // 单条函数内变量记录绑定（右值先读、左值后绑；mode：0 普通 / 1 循环体 / 2 语句内）
        void VarResolver::bindFuncVar(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st, int mode) {
            ParsedFile& pf = *ctx.pf;
                // 右值先读：先读到值后，后面的写是赋值（第 17 篇判据）
                if (stmt.valueKind == VarValueKind::Ref) {
                    if (stmt.valueParts.size() == 1) {
                        const std::string& rname = stmt.valueParts[0];
                        const auto sit = st.find(rname);
                        if (sit != st.end()) {
                            if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                              stmt.valueCellName, stmt.valueImportRec, sit->second.ref, sit->second.rec);
                            else {
                                stmt.valueBinding = sit->second.kind;
                                stmt.valueSlot = sit->second.slot;
                                stmt.valueOwnerFunc = sit->second.ownerFunc >= 0 ? sit->second.ownerFunc : ctx.fi;
                            }
                        } else if ([&, this]{ int es = -1, eo = -1; VarBinding ek2;
                                if (ctx.fi >= 0 && ctx.fi < (int)pf.functions.size() && findEnclosingLocal &&
                                    findEnclosingLocal(ctx.fid, ctx.fi, rname, pf.functions[(size_t)ctx.fi].location, ek2, es, eo)) {
                                    st[rname] = {ek2, -1, {}, -1, es, false, eo};
                                    stmt.valueBinding = ek2; stmt.valueSlot = es; stmt.valueOwnerFunc = eo;
                                    if (ek2 == VarBinding::PrivateGlobal) {
                                        stmt.valueCellName = rname; stmt.valueCellFile = ctx.fid;
                                    }
                                    return true;
                                }
                                return false; }()) {
                            // 捕获命中已回填（右值来源属主见 valueOwnerFunc）
                        } else if (const VisRef vis = visibleBinding(*ctx.snap, rname, false); vis.ref.kind != VarBinding::Unresolved) {
                            st[rname] = {vis.ref.kind, vis.rec, vis.ref};
                            setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                          stmt.valueCellName, stmt.valueImportRec, vis.ref, vis.rec);
                        } else if (const auto fm = sys_.scopeFuncMember(ctx.snap->scope, rname, false); fm.first >= 0) {
                            // 右值是同作用域函数名：函数值赋值（槽位形态由 FuncAddrAnalyzer 判定）
                            stmt.funcValueFile = fm.first;
                            stmt.funcValueFunc = fm.second;
                        } else {
                            const int sl = ctx.nextSlot++;
                            st[rname] = {VarBinding::Local, -1, {}, -1, sl, false, ctx.fi};
                            stmt.valueBinding = VarBinding::Local;
                            stmt.valueSlot = sl;
                            stmt.valueOwnerFunc = ctx.fi;
                        }
                    } else {
                        deferred.emplace_back(&stmt, ctx.fid);
                    }
                } else if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
                    BindCtx c = makeFuncCtx(ctx, st, mode, stmt.segment);
                    bindExpr(pf, stmt.exprIndex, c);
                }
                if (stmt.form == VarForm::ImportBind) {
                    bindFuncImport(ctx, stmt, stmtIdx, st);
                    return;
                }
                if (bindFuncAddr(ctx, stmt, stmtIdx, st)) return;
                if (stmt.lhsParts.size() > 1) {
                    if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                        deferred.emplace_back(&stmt, ctx.fid);
                    return;
                }
                const std::string& name = stmt.name;
                const auto sit = st.find(name);
                switch (stmt.form) {
                    case VarForm::DeclSemi:
                    case VarForm::ColonEq:  // 函数内 := 按局部声明初始化（:= 的 shared 只在段落顶层成真全局）
                        if (stmt.litPoolBind) {
                            stmt.binding = VarBinding::LiteralGlobal;
                            stmt.cellScope = "LIT";
                            stmt.cellFile = ctx.fid;
                            stmt.cellBlock = -1;
                            stmt.cellName = stmt.litPoolCell;
                            stmt.addrAliased = true;
                            st[name] = {VarBinding::LiteralGlobal, -1,
                                      CellRef{VarBinding::LiteralGlobal, ctx.fid, -1, "LIT", stmt.cellName},
                                      -1, -1, false, -1};
                        } else if (sit != st.end() && sit->second.kind == VarBinding::PrivateGlobal) {
                            stmt.binding = VarBinding::PrivateGlobal;
                        } else {
                            stmt.binding = localKindOf(mode);
                            stmt.slot = ctx.nextSlot++;
                            stmt.ownerFunc = ctx.fi;
                            st[name] = {stmt.binding, -1, {}, stmtIdx, stmt.slot, false, ctx.fi};
                        }
                        break;
                    case VarForm::Assign:
                        if (stmt.weak && stmt.valueKind == VarValueKind::Ref && !stmt.valueParts.empty() &&
                            stmt.valueBinding != VarBinding::Unresolved) {
                            // weak 弱引用：绑定层直接别名到目标格（同槽/同全局格），读写穿透、删源后读 none。
                            const std::string& rname = stmt.valueParts[0];
                            const auto rit = st.find(rname);
                            if (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal) {
                                CellRef tref{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock,
                                             stmt.valueScope, stmt.valueCellName};
                                setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                              stmt.cellName, stmt.importRec, tref, stmt.valueImportRec);
                                st[name] = (rit != st.end() && rit->second.kind != VarBinding::Unresolved)
                                    ? rit->second
                                    : NameState{stmt.valueBinding, stmt.valueImportRec, tref, -1, -1, false, -1};
                            } else {
                                stmt.binding = stmt.valueBinding;
                                stmt.slot = stmt.valueSlot;
                                stmt.ownerFunc = stmt.valueOwnerFunc >= 0 ? stmt.valueOwnerFunc : ctx.fi;
                                if (stmt.binding == VarBinding::PrivateGlobal) {
                                    stmt.cellName = !stmt.valueCellName.empty() ? stmt.valueCellName : rname;
                                    stmt.cellFile = ctx.fid;
                                }
                                st[name] = (rit != st.end() && rit->second.kind != VarBinding::Unresolved)
                                    ? rit->second
                                    : NameState{stmt.binding, -1, {}, stmtIdx, stmt.slot, false, stmt.ownerFunc};
                            }
                            break;
                        }
                        if (sit != st.end()) {
                            if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                              stmt.cellName, stmt.importRec, sit->second.ref, sit->second.rec);
                            else {
                                stmt.binding = sit->second.kind;
                                stmt.slot = sit->second.slot;
                                stmt.ownerFunc = sit->second.ownerFunc >= 0 ? sit->second.ownerFunc : ctx.fi;
                                if (stmt.binding == VarBinding::LiteralGlobal) {
                                    // 池绑定格身份须带过来（cellOf 靠 cellName 拼池符号；缺了会生成空指针）
                                    stmt.cellScope = sit->second.ref.scope;
                                    stmt.cellFile = sit->second.ref.fileId;
                                    stmt.cellBlock = sit->second.ref.block;
                                    stmt.cellName = sit->second.ref.cellName;
                                }
                            }
                        } else if (stmt.litPoolBind) {
                            stmt.binding = VarBinding::LiteralGlobal;
                            stmt.cellScope = "LIT";
                            stmt.cellFile = ctx.fid;
                            stmt.cellBlock = -1;
                            stmt.cellName = stmt.litPoolCell;
                            stmt.addrAliased = true;
                            st[name] = {VarBinding::LiteralGlobal, -1,
                                      CellRef{VarBinding::LiteralGlobal, ctx.fid, -1, "LIT", stmt.cellName},
                                      -1, -1, false, -1};
                        } else {
                            VarBinding ek; int es = -1, eo = -1;
                            bool capHit = ctx.fi >= 0 && ctx.fi < (int)pf.functions.size() && findEnclosingLocal &&
                                findEnclosingLocal(ctx.fid, ctx.fi, name, pf.functions[(size_t)ctx.fi].location, ek, es, eo);
                            if (capHit) {  // enclosing 函数同名局部/参数：捕获直绑外层槽（04 篇 4.3）
                                stmt.binding = ek;
                                stmt.slot = es;
                                stmt.ownerFunc = eo;
                                st[name] = {ek, -1, {}, -1, es, false, eo};
                                if (ek == VarBinding::PrivateGlobal) {
                                    stmt.cellName = name; stmt.cellFile = ctx.fid;
                                }
                            } else {  // 先写未读 = 初始化，用本次调用局部变量（外层块格可见也不绑）
                                stmt.binding = localKindOf(mode);
                                stmt.slot = ctx.nextSlot++;
                                stmt.ownerFunc = ctx.fi;
                                st[name] = {stmt.binding, -1, {}, stmtIdx, stmt.slot, false, ctx.fi};
                            }
                        }
                        break;
                    case VarForm::GlobalSemi:
                    case VarForm::GlobalAssign:  // 函数内 global 仍为专有变量（shared 已由 Parser 拒绝）
                        stmt.binding = VarBinding::PrivateGlobal;
                        st[name] = {VarBinding::PrivateGlobal, -1, {}};
                        break;
                    case VarForm::ExternDecl:
                    case VarForm::ExternAssign: {
                        const VisRef vis = visibleBinding(*ctx.snap, name, false);
                        if (vis.ref.kind == VarBinding::Unresolved)
                            throw Error(stmt.location, "extern 的对象不存在：'" + name + "'（外层没有可访问的同名变量）");
                        // extern 目标必须带 global（第 3 篇）：真全局/专有全局恒带 global 语义；块变量须 globalSeq>=0 或 ↑ 导出。
                        // 普通读回退不受此限（visibleBinding 的读口径不变），只有 extern 声明这一形态在此拦截。
                        {
                            bool globalTarget = vis.ref.kind == VarBinding::TrueGlobal ||
                                                vis.ref.kind == VarBinding::PrivateGlobal;
                            if (vis.ref.kind == VarBinding::BlockGlobal) {
                                const auto bit = blockCells.find(blockKey(vis.ref.fileId, vis.ref.block, vis.ref.cellName));
                                globalTarget = bit != blockCells.end() &&
                                               (bit->second.globalSeq >= 0 || bit->second.exported);
                            }
                            if (!globalTarget)
                                throw Error(stmt.location, "extern 的对象没有写 global：'" + name + "'（外层变量须带 global 才能 extern，第 3 篇）");
                        }
                        st[name] = {vis.ref.kind, vis.rec, vis.ref};
                        setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                      stmt.cellName, stmt.importRec, vis.ref, vis.rec);
                        break;
                    }
                    case VarForm::ImportBind:
                        break;  // 已在上方处理
                }
        }

        // 函数内 import 绑定（从该句起在本函数顺序绑定；bindFuncVar 前段）
        void VarResolver::bindFuncImport(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st) {
            // 函数内 import：从该句起在本函数顺序绑定（先整模块加载已由 Resolve 完成）
            ResolvedFile& ownFile = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]);
            const ImpClass cls = classifyImport(ownFile, stmt);
            const std::string effName = stmt.nameImplicit
                ? (cls.kind == 2 ? stmt.lhsParts.back()
                                 : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                : stmt.name;
            stmt.name = effName;
            if (cls.kind == 2) {
                ImportBindRec rec;
                rec.kind = VarBinding::BlockGlobal;
                rec.scope = cls.scope;
                rec.member = stmt.lhsParts.back();
                rec.bindName = effName;
                rec.seq = 0;
                rec.fid = ctx.fid;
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
                st[effName] = {VarBinding::BlockGlobal, ridx, rec.ref};
            } else if (cls.kind == 1) {
                // 模块值占位：点分读写走 funcBindings 定源作用域，本格只承裸名赋值占位
                stmt.binding = VarBinding::Local;
                stmt.cellName = effName;
                stmt.slot = ctx.nextSlot++;
                st[effName] = {VarBinding::Local, -1, {}, stmtIdx, stmt.slot, true};
            } else {
                stmt.binding = VarBinding::Unresolved;  // 单个函数导入：裸名变量不绑
            }
            return;
        }

        // address(getaddress(目标))：LHS 直绑目标格/字面量格（第 8 篇）；已处理返回 true
        bool VarResolver::bindFuncAddr(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st) {
            ParsedFile& pf = *ctx.pf;
            if (!(stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size() &&
                  stmt.lhsParts.size() == 1)) return false;
            const Expr& te = pf.exprs[(size_t)stmt.addrTargetExpr];
            bool addrHandled = false;
            int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
            if ((!stmt.addrDeadInit || addrDirectOverwriteFits(pf, stmt)) && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
            }
            else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                        (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                        te.args[0] < (int)pf.exprs.size()) {
                // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                const Expr& ae = pf.exprs[(size_t)te.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                    litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                }
            }
            if (litText != nullptr) {
                stmt.binding = VarBinding::LiteralGlobal;
                stmt.cellScope = "LIT";
                stmt.cellFile = ctx.fid;
                stmt.cellBlock = -1;
                stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                st[stmt.name] = {VarBinding::LiteralGlobal, -1,
                                  CellRef{VarBinding::LiteralGlobal, ctx.fid, -1, "LIT", stmt.cellName},
                                  -1, -1, false, -1};
                addrHandled = true;
            } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                       te.bindKind != VarBinding::Unresolved) {
                const auto rit = st.find(te.parts[0]);
                const bool ritOk = rit != st.end() && rit->second.kind != VarBinding::Unresolved;
                if (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal) {
                    CellRef tref{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName};
                    setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                  stmt.cellName, stmt.importRec, tref, te.bindRec);
                    st[stmt.name] = ritOk ? rit->second
                        : NameState{te.bindKind, te.bindRec, tref, -1, -1, false, -1};
                    addrHandled = true;
                } else if (te.bindKind == VarBinding::LiteralGlobal) {
                    stmt.binding = VarBinding::LiteralGlobal;
                    stmt.cellScope = te.bindScope;
                    stmt.cellFile = te.bindFile;
                    stmt.cellBlock = -1;
                    stmt.cellName = te.bindCellName;
                    st[stmt.name] = ritOk ? rit->second
                        : NameState{VarBinding::LiteralGlobal, -1,
                                    CellRef{VarBinding::LiteralGlobal, te.bindFile, -1, te.bindScope, te.bindCellName},
                                    -1, -1, false, -1};
                    addrHandled = true;
                } else if (te.bindKind == VarBinding::PrivateGlobal) {
                    stmt.binding = VarBinding::PrivateGlobal;
                    stmt.cellName = te.bindCellName.empty() ? te.parts[0] : te.bindCellName;
                    stmt.cellFile = ctx.fid;
                    st[stmt.name] = ritOk ? rit->second
                        : NameState{VarBinding::PrivateGlobal, -1, {}, -1, -1, false, -1};
                    addrHandled = true;
                } else {
                    stmt.binding = te.bindKind;
                    stmt.slot = te.bindParam;
                    stmt.ownerFunc = te.bindOwnerFunc >= 0 ? te.bindOwnerFunc : ctx.fi;
                    st[stmt.name] = ritOk ? rit->second
                        : NameState{te.bindKind, -1, {}, stmtIdx, te.bindParam, false, stmt.ownerFunc};
                    addrHandled = true;
                }
            }
            if (addrHandled) { stmt.addrAliased = true; return true; }
            return false;
        }


        // ---- address 绑定识别（第 8 篇）----
        // address(getaddress(目标)) / address(p)（p 唯一定义为 getaddress(目标) 且全程无其他写）：
        // 回填 addrBind/addrTargetExpr。直接位置目标（变量/字面量）永不逃逸、直绑该位置
        // （字面量即静态池格，写入穿透进池）；转换等临时目标由绑定层放行普通格（逃逸成自身存储）。

    }  // namespace variables
}  // namespace rp::modules
