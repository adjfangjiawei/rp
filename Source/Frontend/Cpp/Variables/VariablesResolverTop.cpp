#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace rp::modules {
    namespace variables {

        void VarResolver::checkFuncVarDeps() {
            const int fileCount = (int)sys_.filePaths_.size();
            std::vector<size_t> funcBase((size_t)fileCount + 1, 0);
            for (int fid = 0; fid < fileCount; ++fid)
                funcBase[(size_t)fid + 1] = funcBase[(size_t)fid] + sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed.functions.size();
            const size_t totalFuncs = funcBase.back();
            std::vector<char> dep(totalFuncs, 0);
            std::vector<std::vector<int>> callers(totalFuncs);
            const auto nodeOf = [&](int fid, int fi) { return (int)(funcBase[(size_t)fid] + (size_t)fi); };
            for (int fid = 0; fid < fileCount; ++fid) {
                const ParsedFile& pf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
                for (const VarStmt& stmt : pf.variables) {
                    if (stmt.enclosingFunc < 0) continue;
                    if (stmt.binding == VarBinding::BlockGlobal || stmt.binding == VarBinding::TrueGlobal ||
                        stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)
                        dep[(size_t)nodeOf(fid, stmt.enclosingFunc)] = 1;
                }
                for (const CallSite& call : pf.calls) {
                    if (call.enclosingFunc < 0 || call.targetFunc < 0) continue;
                    callers[(size_t)nodeOf(call.targetFile, call.targetFunc)].push_back(nodeOf(fid, call.enclosingFunc));
                }
            }
            std::queue<int> work;
            for (size_t i = 0; i < totalFuncs; ++i) if (dep[i]) work.push((int)i);
            while (!work.empty()) {
                const int cur = work.front(); work.pop();
                for (const int caller : callers[(size_t)cur]) {
                    if (!dep[(size_t)caller]) { dep[(size_t)caller] = 1; work.push(caller); }
                }
            }
            const auto dependsOnVars = [&](int fid, int fi) {
                return fi >= 0 && dep[(size_t)nodeOf(fid, fi)] != 0;
            };
            for (int fid = 0; fid < fileCount; ++fid) {
                ResolvedFile& file = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]);
                const auto checkBinding = [&](const std::pair<std::string, std::string>& key, const Binding& binding) {
                    if (!binding.isFunction || !dependsOnVars(binding.fileId, binding.funcIndex)) return;
                    // 同文件同段落另有整模块绑定指向同一目标模块时，模块顶层已随整模块导入执行，依赖安全，放行
                    {
                        const ParsedFile& targetPf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)binding.fileId]).parsed;
                        const FunctionDecl& targetFn = targetPf.functions[(size_t)binding.funcIndex];
                        const int targetNode = targetFn.segment.empty() ? -1 : sys_.named_.lookup(splitDotted(targetFn.segment));
                        const auto hasWhole = [&](const std::pair<std::string, std::string>& k2, const Binding& b2) {
                            if (b2.isFunction || k2.first != key.first) return false;
                            // 整文件绑定导入（fileId 命中）时该文件顶层已执行，段落内函数同样安全
                            return b2.named ? (targetNode >= 0 && b2.nodeIndex == targetNode)
                                            : (b2.fileId == binding.fileId);
                        };
                        bool exempt = false;
                        if (file.bindings.big) {
                            for (const auto& [k2, b2] : *file.bindings.big) if (hasWhole(k2, b2)) { exempt = true; break; }
                        } else {
                            for (const auto& [k2, b2] : file.bindings.small) if (hasWhole(k2, b2)) { exempt = true; break; }
                        }
                        if (exempt) return;
                    }
                    Location loc{sys_.filePaths_[(size_t)fid].string(), 1, 1};
                    for (const Action& action : file.parsed.actions) {
                        if (!action.isImport || action.segment != key.first) continue;
                        const std::string& bound = !action.bindName.empty() ? action.bindName
                                                     : (!action.parts.empty() ? action.parts.back() : action.bindName);
                        if (bound == key.second) { loc = action.location; break; }
                    }
                    throw Error(loc, "函数 '" + key.second + "' 依赖模块变量，不能单独 import，请 import 整个模块");
                };
                if (file.bindings.big) {
                    for (const auto& [key, binding] : *file.bindings.big) checkBinding(key, binding);
                } else {
                    for (const auto& [key, binding] : file.bindings.small) checkBinding(key, binding);
                }
            }
            // 变量成员 import 本身已在第二遍落格时校验（整模块先行导入后绑定并掩盖其余成员），此处不再拒绝。
        }

            // 块顶层名字查找：本块已绑 -> 该归属；真全局已声明（先处理块）-> 真全局；否则在本块建块变量。
            // 导入绑定已在本块登记（rec>=0）时直接沿用源单元（本块不另建影子单元）。
        std::pair<CellRef, int> VarResolver::topLookup(TopFileCtx& tc, int blockId, const std::string& scope, const std::string& name, bool exported, const Location& loc) {
            auto& bb = tc.blockBound[blockId];
            const auto bit = bb.find(name);
            if (bit != bb.end()) {
                if (exported && bit->second.rec < 0)
                    markExported(bit->second.ref.kind, scope, tc.fid, blockId, name, loc);
                return {bit->second.ref, bit->second.rec};
            }
            const std::string tk = trueKey(scope, name);
            if (trueCells.count(tk)) {
                if (exported) markExported(VarBinding::TrueGlobal, scope, tc.fid, blockId, name, loc);
                const CellRef ref = cellRefOf(VarBinding::TrueGlobal, scope, tc.fid, blockId, name);
                bb[name] = {ref, -1};
                return {ref, -1};
            }
            BlockCell& cell = blockCells[blockKey(tc.fid, blockId, name)];
            cell.scope = scope;
            cell.createSeq = curSeq;
            cell.exported = exported;
            if (exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
            const CellRef ref{VarBinding::BlockGlobal, tc.fid, blockId, scope, name};
            bb[name] = {ref, -1};
            return {ref, -1};
        }

            // 真全局声明落格（同段同名只能声明一次）；importFrom 记共享导入来源以便同名导入比对。
        void VarResolver::declareTrueGlobal(TopFileCtx& tc, VarStmt& stmt, const std::string& scope, const std::string& importFrom, bool byGlobalKeyword) {
            const std::string tk = trueKey(scope, stmt.name);
            const auto tit = trueCells.find(tk);
            if (tit != trueCells.end() && (importFrom.empty() || tit->second.importFrom != importFrom))
                throw Error(stmt.location, "变量 '" + stmt.name + "' 重复声明：真全局变量只能声明一次");
            if (tit == trueCells.end())
                trueCells.emplace(tk, TrueCell{tc.fid, stmt.exported, curSeq, importFrom, byGlobalKeyword ? curSeq : -1});
            else if (byGlobalKeyword && tit->second.globalSeq < 0)
                tit->second.globalSeq = curSeq;
            stmt.binding = VarBinding::TrueGlobal;
            stmt.cellScope = scope;
            stmt.cellFile = tc.fid;
            stmt.cellBlock = -1;
            stmt.cellName = stmt.name;
            tc.blockBound[stmt.blockId][stmt.name] = {{VarBinding::TrueGlobal, tc.fid, -1, scope, stmt.name}, -1};
        }

            // ---- 顶层语句行走（段落顶层 if/while/print 等语句根；语句内变量为语句局部）----
        std::function<bool(const std::string&, const Location&, CellRef&, int&, bool&)> VarResolver::makeTopOuter(TopFileCtx& tc, const std::string& seg, int blockId) {
            return std::function<bool(const std::string&, const Location&, CellRef&, int&, bool&)>(
                [&, seg, blockId](const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& modOut) {
                    const std::string scope = scopeKeyOf(tc.fid, seg);
                    const auto [ref, lrec] = topLookup(tc, blockId, scope, name, false, loc);
                    refOut = ref;
                    recOut = lrec;
                    modOut = tc.topModuleNames.count(seg + '\x1f' + name) > 0;
                    if (!modOut) {
                        // 纯 import M 不建 VarStmt（Parser 跳过），整模块名只在 Resolve 绑定表：非函数绑定即模块值
                        const Binding* bnd = tc.file.bindings.find({seg, name});
                        modOut = bnd != nullptr && !bnd->isFunction;
                    }
                    return true;
                });
        }

        BindCtx VarResolver::makeTopCtx(TopFileCtx& tc, NameStateMap& env, const std::string& seg, int blockId, int mode) {
            BindCtx c;
            c.fid = tc.fid;
            c.funcIdx = -1;
            c.blockId = blockId;
            c.seg = seg;
            c.state = &env;
            c.nextSlot = &tc.topNextSlot;
            c.mode = mode;
            c.topLevel = true;
            c.outer = makeTopOuter(tc, seg, blockId);
            c.varExistsHere = [&, seg, blockId](const std::string& n) {
                const std::string sc = scopeKeyOf(tc.fid, seg);
                return tc.blockBound[blockId].count(n) > 0 || trueCells.count(trueKey(sc, n)) > 0;
            };
            return c;
        }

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

        void VarResolver::recordTopShadows(TopFileCtx& tc, Stmt& owner, int b, int e2, const std::string& seg, int blockId, const std::string& prefix) {
            if (b < 0) return;
            const std::string scope = scopeKeyOf(tc.fid, seg);
            for (int i = b; i < e2 && i < (int)tc.pf.stmts.size(); ++i) {
                const Stmt& s2 = tc.pf.stmts[(size_t)i];
                if ((s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) || s2.varIndex < 0) continue;
                const VarStmt& vs = tc.pf.variables[(size_t)s2.varIndex];
                if (vs.binding != VarBinding::InitLocal) continue;
                const auto bit = tc.blockBound[blockId].find(vs.name);
                const auto tit = trueCells.find(trueKey(scope, vs.name));
                if (bit == tc.blockBound[blockId].end() && tit == trueCells.end()) continue;
                InitShadowInfo info;
                info.name = vs.name;
                if (bit != tc.blockBound[blockId].end()) {
                    info.outerKind = bit->second.ref.kind;
                    info.outerScope = bit->second.ref.scope;
                    info.outerFile = bit->second.ref.fileId;
                    info.outerBlock = bit->second.ref.block;
                    info.outerCellName = bit->second.ref.cellName;
                    info.outerRec = bit->second.rec;
                } else {
                    info.outerKind = VarBinding::TrueGlobal;
                    info.outerScope = scope;
                    info.outerFile = tc.fid;
                    info.outerBlock = -1;
                    info.outerCellName = vs.name;
                    info.outerRec = -1;
                }
                info.shadowCellName = prefix + "$" + vs.name;
                info.shadowRec = s2.varIndex;
                owner.initShadows.push_back(std::move(info));
            }
        }

        void VarResolver::walkTopOne(TopFileCtx& tc, int sidx, NameStateMap& env, int mode, bool initCtx) {
            if (sidx < 0 || sidx >= (int)tc.pf.stmts.size()) return;
            Stmt& s = tc.pf.stmts[(size_t)sidx];
            const auto bindE2 = [&](int ei, NameStateMap& m, int md) {
                if (ei < 0) return;
                BindCtx c = makeTopCtx(tc, m, s.segment, s.blockId, md);
                bindExpr(tc.pf, ei, c);
            };
            switch (s.kind) {
                case StmtKind::ExprStmt:
                case StmtKind::PrintStmt:
                case StmtKind::BindStmt:
                    bindE2(s.expr, env, mode);
                    break;
                case StmtKind::DestructureStmt: {
                    bindE2(s.expr, env, mode);
                    for (const int ni : s.destructureNames) {
                        BindCtx c = makeTopCtx(tc, env, s.segment, s.blockId, mode);
                        bindTarget(tc.pf, ni, c);
                    }
                    break;
                }
                case StmtKind::ReturnStmt:
                    break;
                case StmtKind::DeleteStmt:
                    bindE2(s.expr, env, mode);
                    break;
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt:
                    if (s.varIndex >= 0) bindOneTopVar(tc, tc.pf.variables[(size_t)s.varIndex], s.varIndex, env, mode, initCtx);
                    break;
                case StmtKind::IfStmt: {
                    NameStateMap chain;
                    chain.parent = &env;   // 覆盖层链：累积 env 皆子层（原整表拷贝多分支×多局部为平方）
                    int cur = sidx;
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (;;) {
                        Stmt& cs = tc.pf.stmts[(size_t)cur];
                        NameStateMap s2;
                        s2.parent = &chain;
                        if (cs.initBegin >= 0) walkTopList(tc, cs.initBegin, cs.initEnd, s2, 2, true);
                        recordTopShadows(tc, cs, cs.initBegin, cs.initEnd, cs.segment, cs.blockId,
                                         "sh$f" + std::to_string(tc.fid) + "s" + std::to_string(cur));
                        bindE2(cs.cond, s2, 2);
                        { NameStateMap sb; sb.parent = &s2; walkTopList(tc, cs.thenBegin, cs.thenEnd, sb, branchMode, false); }
                        bool chained = false;
                        if (cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                            cs.elseBegin < (int)tc.pf.stmts.size() &&
                            tc.pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt) {
                            chain = std::move(s2);
                            cur = cs.elseBegin;
                            chained = true;
                        }
                        if (chained) continue;
                        if (cs.elseBegin >= 0) { NameStateMap sb; sb.parent = &s2; walkTopList(tc, cs.elseBegin, cs.elseEnd, sb, branchMode, false); }
                        break;
                    }
                    break;
                }
                case StmtKind::WhileStmt: {
                    NameStateMap s2;
                    s2.parent = &env;   // 覆盖层：init/条件写只进本层，体子 env 再子层（原整表拷贝多循环×多局部为平方）
                    if (s.initBegin >= 0) walkTopList(tc, s.initBegin, s.initEnd, s2, 2, true);
                    recordTopShadows(tc, s, s.initBegin, s.initEnd, s.segment, s.blockId,
                                     "sh$f" + std::to_string(tc.fid) + "s" + std::to_string(sidx));
                    if (!s.rangeVar.empty()) {
                        for (const int ei : s.rangeEnds) bindE2(ei, s2, 2);
                        const int slot = tc.topNextSlot++;
                        s2[s.rangeVar] = {VarBinding::LoopLocal, -1, {}, -1, slot, false};
                        if (s.rangeVarExpr >= 0) {
                            Expr& re = tc.pf.exprs[(size_t)s.rangeVarExpr];
                            re.bindKind = VarBinding::LoopLocal;
                            re.bindParam = slot;
                            re.bindScope = "T";
                        }
                    } else {
                        bindE2(s.cond, s2, 2);
                    }
                    { NameStateMap sb; sb.parent = &s2; walkTopList(tc, s.thenBegin, s.thenEnd, sb, 1, false); }
                    break;
                }
                case StmtKind::SwitchStmt: {
                    bindE2(s.expr, env, mode);
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (auto& cs2 : s.cases) {
                        for (const int ei : cs2.exprs) bindE2(ei, env, mode);
                        NameStateMap sb;   // 覆盖层子 env：读回退 env、写只进本层，case 绑定不外泄（原整表拷贝多 case×多局部为平方）
                        sb.parent = &env;
                        walkTopList(tc, cs2.begin, cs2.end, sb, branchMode, false);
                    }
                    break;
                }
            }
        }

        void VarResolver::walkTopList(TopFileCtx& tc, int b, int e2, NameStateMap& env, int mode, bool initCtx) {
                // 直接子节点迭代：区间内的嵌套语句由其父语句行走负责，扁平逐个访问会随深度指数重复
                for (int i = b; i < e2;) {
                    walkTopOne(tc, i, env, mode, initCtx);
                    const int nx = stmtSpanEnd(tc.pf.stmts, i);
                    i = nx > i ? nx : i + 1;
                }
        }

        // enclosing 链上同名声明查找：沿 parentFunc 链逐层——先本层位置序在定义点前的最晚声明（VarStmt），
        // 再参数；命中层即属主。写外层复用的 VarStmt 条目（ownerFunc 指向别层）不作本层声明。
        bool VarResolver::findEnclosingLocalImpl(int fid, int fromFunc, const std::string& name, const Location& defLoc,
                                               VarBinding& kindOut, int& slotOut, int& ownerOut) {
            const ParsedFile& pf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
            if (fromFunc < 0 || fromFunc >= (int)pf.functions.size()) return false;
            const FuncBuckets& bk = bucketsOf(fid);
            const auto locLess = [](const Location& a, const Location& b) {
                return a.line != b.line ? a.line < b.line : a.col < b.col;
            };
            int f = pf.functions[(size_t)fromFunc].parentFunc;
            while (f >= 0 && f < (int)pf.functions.size()) {
                const VarStmt* best = nullptr;
                const VarStmt* bestPriv = nullptr;
                for (const int vi : bk.varsByFunc[(size_t)f]) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (vs.name != name) continue;
                    if (!locLess(vs.location, defLoc)) continue;
                    if (vs.binding == VarBinding::PrivateGlobal) {
                        if (!bestPriv || locLess(bestPriv->location, vs.location)) bestPriv = &vs;
                        continue;
                    }
                    const VarBinding bk2 = vs.binding;
                    if (vs.slot < 0 ||
                        !(bk2 == VarBinding::Local || bk2 == VarBinding::LoopLocal ||
                          bk2 == VarBinding::InitLocal || bk2 == VarBinding::Param)) continue;
                    if (vs.ownerFunc >= 0 && vs.ownerFunc != f) continue;
                    if (!best || locLess(best->location, vs.location)) best = &vs;
                }
                if (best) { kindOut = best->binding; slotOut = best->slot; ownerOut = f; return true; }
                if (bestPriv) { kindOut = VarBinding::PrivateGlobal; slotOut = -1; ownerOut = f; return true; }
                const FunctionDecl& fn = pf.functions[(size_t)f];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    if (fn.params[(size_t)pi].name == name) {
                        kindOut = VarBinding::Param; slotOut = pi; ownerOut = f; return true;
                    }
                f = fn.parentFunc;
            }
            return false;
        }

    }  // namespace variables
}  // namespace rp::modules
