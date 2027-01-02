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
