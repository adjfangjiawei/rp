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

        void VarResolver::run() {
        size_t totalVars = 0;
        bool anyExprLayer = false;
        for (const auto& path : sys_.filePaths_) {
            const ParsedFile& pf0 = sys_.resolvedFiles.at(path).parsed;
            totalVars += pf0.variables.size();
            if (pf0.hasExprLayer()) anyExprLayer = true;
        }
        if (totalVars == 0 && !anyExprLayer) return;






        // if/while 初始化影子清单：init 里新建的 InitLocal 若外层同名已绑，记拷贝入来源（第 6 篇）

        findEnclosingLocal = [this](int fid, int fromFunc, const std::string& name, const Location& defLoc,
                                 VarBinding& kindOut, int& slotOut, int& ownerOut) -> bool {
            return findEnclosingLocalImpl(fid, fromFunc, name, defLoc, kindOut, slotOut, ownerOut);
        };
        // enclosing 链上同名声明查找：沿 parentFunc 链逐层——先本层位置序在定义点前的最晚声明（VarStmt），




        // ---- 主遍：按执行处理序逐文件、逐块处理块顶层语句与函数定义点快照 ----
        std::unordered_map<int, int> topNextSlotByFile;   // 文件顶层初始化函数的槽位计数（语句内局部跨块续号）
        for (const std::filesystem::path& path : sys_.linkOrder())
            resolveTopFileMainPass(path, topNextSlotByFile);

        checkExportedBlockUniqueness();
        buildExportedBlockIndex();
        expandVarReexports();
        fillImportBinds();
        backfillImportRecs();
        resolveDeferredDottedVars();
        resolveDeferredDottedExprs();

        checkFuncVarDeps();
        }

        void VarResolver::resolveTopFileMainPass(const std::filesystem::path& pathToFile,
                                               std::unordered_map<int, int>& topNextSlotByFile) {
            ResolvedFile& file = sys_.resolvedFiles.at(pathToFile);
            ParsedFile& pf = file.parsed;
            const int fid = pf.fileId;
            analyzeAddrBind(pf);
            int& topNextSlot = topNextSlotByFile[fid];
            std::unordered_set<int> ownedTopVars;
            std::vector<int> topStmtRoots;
            collectTopStmtRoots(pf, ownedTopVars, topStmtRoots);
            std::vector<TopEv> events = buildTopEvents(pf, ownedTopVars, topStmtRoots);
            std::unordered_map<int, std::unordered_map<std::string, BlockBoundEntry>> blockBound;  // blockId -> 名 -> 归属/导入记录
            std::unordered_set<std::string> topModuleNames;   // seg\x1fname：已处理到的整模块导入名（顶层语句行走判模块值用）
            TopFileCtx tc{pf, file, fid, blockBound, topModuleNames, topNextSlot};
            for (const TopEv& ev : events) {
                ++curSeq;
                if (ev.rank == 1) {   // 顶层语句根：语句内绑定（块变量同口径经 topLookup）
                    NameStateMap env;
                    walkTopOne(tc, ev.idx, env, 0, false);
                    continue;
                }
                if (ev.rank == 2) {
                    const FunctionDecl& fn = pf.functions[(size_t)ev.idx];
                    FuncSnap snap{scopeKeyOf(fid, fn.segment), fid, fn.blockId, curSeq};
                    snaps[((long long)fid << 32) | (unsigned int)ev.idx] = snap;
                    resolveFuncBody(fid, ev.idx, snaps[((long long)fid << 32) | (unsigned int)ev.idx]);
                    continue;
                }
                handleTopVarEvent(tc, file, pf.variables[(size_t)ev.idx], blockBound, topModuleNames);
            }
        }

        void VarResolver::collectTopStmtRoots(ParsedFile& pf, std::unordered_set<int>& ownedTopVars,
                                              std::vector<int>& topStmtRoots) {
    {
        std::vector<char> covered(pf.stmts.size(), 0);
        const auto markRange = [&](int b2, int e2) {
            if (b2 < 0) return;
            for (int i = b2; i < e2 && i < (int)pf.stmts.size(); ++i) covered[(size_t)i] = 1;
        };
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s2 = pf.stmts[(size_t)i];
            if (s2.enclosingFunc >= 0) continue;
            markRange(s2.initBegin, s2.initEnd);
            markRange(s2.thenBegin, s2.thenEnd);
            markRange(s2.elseBegin, s2.elseEnd);
            for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
        }
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s2 = pf.stmts[(size_t)i];
            if (s2.enclosingFunc >= 0) continue;
            if (covered[(size_t)i]) {
                if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                    ownedTopVars.insert(s2.varIndex);
            } else if (s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) {
                topStmtRoots.push_back(i);   // 根级 VarDeclStmt 由块顶层变量事件处理
            }
        }
    }
        }

        std::vector<VarResolver::TopEv> VarResolver::buildTopEvents(
        ParsedFile& pf, const std::unordered_set<int>& ownedTopVars, const std::vector<int>& topStmtRoots) {
    const auto prioKeyOf = [&](int blockId) {
        const auto it = pf.blockPrios.find(blockId);
        return it == pf.blockPrios.end() ? std::pair<int, double>{1, 0.0} : std::pair<int, double>{0, it->second};
    };
    std::vector<TopEv> events;
    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
        const VarStmt& st = pf.variables[(size_t)vi];
        if (st.enclosingFunc < 0 && !ownedTopVars.count(vi)) {
            const auto pk = prioKeyOf(st.blockId);
            events.push_back({0, vi, pk.first, pk.second, st.location.line, st.location.col});
        }
    }
    for (const int si : topStmtRoots) {
        const Stmt& s2 = pf.stmts[(size_t)si];
        const auto pk = prioKeyOf(s2.blockId);
        events.push_back({1, si, pk.first, pk.second, s2.location.line, s2.location.col});
    }
    for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
        const FunctionDecl& fn = pf.functions[(size_t)fi];
        if (fn.parentFunc < 0) {
            const auto pk = prioKeyOf(fn.blockId);
            events.push_back({2, fi, pk.first, pk.second, fn.location.line, fn.location.col});
        }
    }
    // 同上：输入序为变量、函数各按下标记升序，平局键 (isFunc,idx) 复刻稳定序，免临时缓冲
    std::sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
        if (a.prioPhase != b.prioPhase) return a.prioPhase < b.prioPhase;
        if (a.prio != b.prio) return a.prio < b.prio;
        if (a.line != b.line) return a.line < b.line;
        if (a.col != b.col) return a.col < b.col;
        if (a.rank != b.rank) return a.rank < b.rank;
        return a.idx < b.idx;
    });
            return events;
        }

        void VarResolver::handleTopVarEvent(TopFileCtx& tc, ResolvedFile& file, VarStmt& stmt,
                                          BlockBoundMap& blockBound, std::unordered_set<std::string>& topModuleNames) {
            ParsedFile& pf = tc.pf;
            const std::string scope = scopeKeyOf(tc.fid, stmt.segment);
        // 右值先读（单名）：与左值同规则在本块查找/建块变量
        if (stmt.valueKind == VarValueKind::Ref) {
            if (stmt.valueParts.size() == 1) {
                const std::string& rname = stmt.valueParts[0];
                const Binding* mb = file.bindings.find({stmt.segment, rname});
                const auto fm = sys_.scopeFuncMember(scope, rname, false);
                bool funcOnlyRhs = false;
                if (!(mb != nullptr && !mb->isFunction) &&
                    blockBound[stmt.blockId].count(rname) == 0 &&
                    trueCells.count(trueKey(scope, rname)) == 0 &&
                    fm.first >= 0)
                    funcOnlyRhs = true;  // 右值是同作用域函数名：函数值赋值（合法形态由 FuncAddrAnalyzer 判定槽位形态）
                if (funcOnlyRhs) {
                    stmt.funcValueFile = fm.first;
                    stmt.funcValueFunc = fm.second;
                } else {
                    const auto [ref, vrec] = topLookup(tc, stmt.blockId, scope, rname, false, stmt.location);
                    stmt.valueBinding = ref.kind;
                    stmt.valueScope = ref.scope;
                    stmt.valueCellFile = ref.fileId;
                    stmt.valueCellBlock = ref.block;
                    stmt.valueCellName = ref.cellName;
                    stmt.valueImportRec = vrec;
                }
            } else {
                deferred.emplace_back(&stmt, tc.fid);
            }
        }
        if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
            NameStateMap emptyEnv;
            BindCtx c = makeTopCtx(tc, emptyEnv, stmt.segment, stmt.blockId, 0);
            bindExpr(pf, stmt.exprIndex, c);
        }
        if (stmt.form == VarForm::ImportBind) {
            // 段落顶层 import：整模块已先行导入（Resolve），此处按分类绑入本块/真全局。
            const ImpClass cls = classifyImport(file, stmt);
            const std::string effName = stmt.nameImplicit
                ? (cls.kind == 2 ? stmt.lhsParts.back()
                                 : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                : stmt.name;
            stmt.name = effName;
            if (cls.kind == 2) {
                // 变量成员：本块绑定指向源单元（掩盖其余成员），存储归源模块
                ImportBindRec rec;
                rec.kind = VarBinding::BlockGlobal;
                rec.scope = cls.scope;
                rec.member = stmt.lhsParts.back();
                rec.bindName = effName;
                rec.seq = curSeq;
                rec.fid = tc.fid;
                rec.blockId = stmt.blockId;
                rec.loc = stmt.location;
                rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                const int ridx = (int)importBinds.size();
                importBinds.push_back(rec);
                impByBlock[blockKey(tc.fid, stmt.blockId, "")].push_back(ridx);
                blockBound[stmt.blockId][effName] = {{VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member}, ridx};
                stmt.binding = VarBinding::BlockGlobal;
                stmt.cellScope = cls.scope;
                stmt.cellFile = -1;
                stmt.cellBlock = -1;
                stmt.cellName = rec.member;
                stmt.importRec = ridx;
            } else if (cls.kind == 1 && stmt.shared) {
                // ↑([global] shared) import 的模块值：本模块真全局单元，全模块唯一
                declareTrueGlobal(tc, stmt, scope, cls.identity, true);
                topModuleNames.insert(stmt.segment + '\x1f' + effName);
            } else if (cls.kind == 1) {
                // 普通/global 模块值导入：本块变量占位（点分读写走段落 bindings 定源）；shared 不在此
                topModuleNames.insert(stmt.segment + '\x1f' + effName);
                const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, effName, stmt.exported, stmt.location);
                stmt.binding = ref.kind;
                stmt.cellScope = ref.scope;
                stmt.cellFile = ref.fileId;
                stmt.cellBlock = ref.block;
                stmt.cellName = ref.cellName;
                stmt.importRec = lrec;
            } else {
                stmt.binding = VarBinding::Unresolved;  // 单个函数导入
            }
            return;
        }
        if (stmt.lhsParts.size() > 1) {
            if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                deferred.emplace_back(&stmt, tc.fid);
            return;
        }
        const std::string& name = stmt.name;
        if (stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size()) {
            // address(getaddress(目标))：段落顶层绑定直指目标格，不另建块格（第 8 篇）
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
                stmt.cellFile = tc.fid;
                stmt.cellBlock = -1;
                stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                stmt.importRec = -1;
                blockBound[stmt.blockId][name] =
                    {{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName}, -1};
                addrHandled = true;
            } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                       te.bindKind != VarBinding::Unresolved &&
                       (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal ||
                        te.bindKind == VarBinding::LiteralGlobal)) {
                stmt.binding = te.bindKind;
                stmt.cellScope = te.bindScope;
                stmt.cellFile = te.bindFile;
                stmt.cellBlock = te.bindBlock;
                stmt.cellName = te.bindCellName;
                stmt.importRec = te.bindRec;
                blockBound[stmt.blockId][name] =
                    {{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName}, te.bindRec};
                addrHandled = true;
            }
            if (addrHandled) { stmt.addrAliased = true; return; }
        }
        switch (stmt.form) {
            case VarForm::ColonEq:  // := 只提供 shared：段落顶层无 global 时仍是真全局声明（无 global 关键字，函数内无访问权限）
                declareTrueGlobal(tc, stmt, scope, "", false);
                break;
            case VarForm::GlobalSemi:
            case VarForm::GlobalAssign:
                // 带 shared（global shared a=v）或带 :=（global a:=v）时真全局；
                // 只写普通 global（无 shared、无 :=）只是本块变量的显式声明。
                if (stmt.shared || stmt.colonEq) {
                    declareTrueGlobal(tc, stmt, scope, "", true);
                } else {
                    const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, stmt.exported, stmt.location);
                    stmt.binding = ref.kind;
                    stmt.cellScope = ref.scope;
                    stmt.cellFile = ref.fileId;
                    stmt.cellBlock = ref.block;
                    stmt.cellName = ref.cellName;
                    stmt.importRec = lrec;
                    // 纯 global 声明：本块变量自此对函数有访问权限（真全局同理，topLookup 已命中其格时）
                    if (stmt.binding == VarBinding::TrueGlobal) {
                        TrueCell& tc = trueCells[trueKey(scope, name)];
                        if (tc.globalSeq < 0) tc.globalSeq = curSeq;
                    } else if (stmt.binding == VarBinding::BlockGlobal) {
                        BlockCell& bc = blockCells[blockKey(tc.fid, stmt.blockId, name)];
                        if (bc.globalSeq < 0) bc.globalSeq = curSeq;
                    }
                }
                break;
            case VarForm::DeclSemi:
            case VarForm::Assign: {
                if (stmt.weak && stmt.form == VarForm::Assign && stmt.valueKind == VarValueKind::Ref &&
                    (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)) {
                    // 弱名不建自己的块格：blockBound 中直接指向目标格，后续读写与目标同格。
                    stmt.binding = stmt.valueBinding;
                    stmt.cellScope = stmt.valueScope;
                    stmt.cellFile = stmt.valueCellFile;
                    stmt.cellBlock = stmt.valueCellBlock;
                    stmt.cellName = stmt.valueCellName;
                    stmt.importRec = stmt.valueImportRec;
                    blockBound[stmt.blockId][name] =
                        {{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock, stmt.valueScope, stmt.valueCellName},
                         stmt.valueImportRec};
                    break;
                }
                if (stmt.litPoolBind) {
                    stmt.binding = VarBinding::LiteralGlobal;
                    stmt.cellScope = "LIT";
                    stmt.cellFile = tc.fid;
                    stmt.cellBlock = -1;
                    stmt.cellName = stmt.litPoolCell;
                    stmt.importRec = -1;
                    stmt.addrAliased = true;
                    blockBound[stmt.blockId][name] =
                        {{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName}, -1};
                    break;
                }
                const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, stmt.exported, stmt.location);
                stmt.binding = ref.kind;
                stmt.cellScope = ref.scope;
                stmt.cellFile = ref.fileId;
                stmt.cellBlock = ref.block;
                stmt.cellName = ref.cellName;
                stmt.importRec = lrec;
                break;
            }
            case VarForm::ExternDecl:
            case VarForm::ExternAssign:
                throw Error(stmt.location, "extern 只能在函数体内声明");
            case VarForm::ImportBind:
                break;  // 已在上方预处理
        }
        }

        void VarResolver::checkExportedBlockUniqueness() {
// ---- 导出同名唯一（第二遍前）：同作用域两个导出的块变量报错 ----
std::map<std::string, std::vector<std::pair<Location, std::string>>> exportedBlocks;  // scope\1fname -> [(导出位置, 名)]
{
    for (const auto& [key, cell] : blockCells) {
        if (!cell.exported) continue;
        const size_t p2 = key.rfind('\x1f');
        const std::string name = key.substr(p2 + 1);
        exportedBlocks[trueKey(cell.scope, name)].push_back({cell.exportLoc, name});
    }
    for (auto& [key, locs] : exportedBlocks) {
        if (locs.size() < 2) continue;
        std::sort(locs.begin(), locs.end(), [](const auto& a, const auto& b) {
            if (a.first.file != b.first.file) return a.first.file < b.first.file;
            if (a.first.line != b.first.line) return a.first.line < b.first.line;
            return a.first.col < b.first.col;
        });
        throw Error(locs[1].first, "变量 '" + locs[1].second + "' 有两个导出的模块代码块全局变量");
    }
}
        }

        void VarResolver::buildExportedBlockIndex() {
// 导出块变量索引：scope\x1fname -> (fid, blockId)（唯一性已查）
for (const auto& [key, cell] : blockCells) {
    if (!cell.exported) continue;
    const size_t p2 = key.rfind('\x1f');
    const size_t p1 = key.find('\x1f');
    const std::string name = key.substr(p2 + 1);
    exportedBlockIdx[trueKey(cell.scope, name)] = {std::stoi(key.substr(0, p1)), std::stoi(key.substr(p1 + 1, p2 - p1 - 1))};
}
        }

        void VarResolver::expandVarReexports() {
// ---- ↑ 再导出变量面展开：目标模块导出变量扁平进登记段落（alias 走 <段落>.<别名> 前缀作用域）----
{
    bool anyRec = false;
    for (const std::filesystem::path& fp : sys_.filePaths_)
        if (!sys_.resolvedFiles.at(fp).reexports.empty()) { anyRec = true; break; }
    if (anyRec) {
        // 各作用域自有导出变量（真全局优先于块变量在 exportedCell 判定，此处只枚举）
        for (const auto& [key, cell] : trueCells) {
            if (!cell.exported) continue;
            const size_t sep = key.find('\x1f');
            ownVarsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1),
                CellRef{VarBinding::TrueGlobal, cell.fileId, -1, key.substr(0, sep), key.substr(sep + 1)});
        }
        for (const auto& [key, pr] : exportedBlockIdx) {
            const size_t sep = key.find('\x1f');
            ownVarsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1),
                CellRef{VarBinding::BlockGlobal, pr.first, pr.second, key.substr(0, sep), key.substr(sep + 1)});
        }
        // 再导出登记的作用域串预计算一次（展开逐边重算命名全名在深链上为平方级重复）。
        for (const std::filesystem::path& fp : sys_.filePaths_) {
            for (const ReexportRec& rec : sys_.resolvedFiles.at(fp).reexports) {
                allRecs.push_back(&rec);
                const std::string destScope = reexportDestScope(rec);
                recDestScopeOf.emplace(&rec, destScope);
                recTargetScopeOf.emplace(&rec, reexportTargetScope(rec, sys_.named_));
                recsByDest[destScope].push_back(&rec);
            }
        }
        // 直接子段落表：父段 -> (子段名, 子段全名)。
        childrenOf.reserve(ownVarsByScope.size() * 2 + 1);
        for (const auto& kv : ownVarsByScope) {
            const std::string& scope = kv.first;
            const size_t dot = scope.rfind('.');
            if (dot == std::string::npos) continue;
            childrenOf[scope.substr(0, dot)].emplace_back(scope.substr(dot + 1), scope);
        }
        faceCache.reserve(allRecs.size() * 2 + 16);
        faceFilteredCache.reserve(allRecs.size() * 2 + 16);
        for (const auto& [scope, vars] : ownVarsByScope)
            for (const auto& [nm, ref] : vars)
                ownEntryIndex.emplace(scope + '\x1f' + nm, FaceEntry{nm, ref, -1, true});
        for (const ReexportRec* rec : allRecs) {
            const std::string& target = recTargetScopeOf.at(rec);
            if (target.empty()) continue;
            bool tainted = false;
            Face face = rec->member.empty() ? faceFullCached(target, tainted)
                                            : faceFiltered(target, rec->member, tainted);
            const bool found = !face.empty();  // 单成员面非空 ⇔ 旧 expandVars found（见上方注）
            applyFace(recDestScopeOf.at(rec), face, rec->location);
            if (faceCacheTotal > 2000000) {  // 面备忘超限整表淘汰（miss 重算，语义不变）
                faceCache.clear();
                faceFilteredCache.clear();
                faceCacheTotal = 0;
            }
            if (!rec->member.empty() && !found) {
                // 单成员再导出既无导出变量也无同作用域导出函数 -> 报错；传递层函数成员
                // （目标经其自身 ↑import 再导出该函数、自身文件无声明）由 Resolve 定性时
                // 已沿链查实并记入备忘（reexportMemberMemo_ 函数类），命中同样放行——
                // 此前面仅查自身文件，函数成员再导出链第二跳即被误杀（变量链无此问题，
                // 因变量面 faceFiltered 本身沿链求值）。
                bool funcFound = sys_.scopeFuncMember(target, rec->member, true).first >= 0;
                if (!funcFound) {
                    std::pair<int, int> memoOut;
                    funcFound = sys_.reexportMemberMemoHit(target, rec->member, true, memoOut);
                }
                if (!funcFound) {
                    throw Error(rec->location, "模块 '" + scopeDisplay(target) + "' 中没有公有的 '" + rec->member + "'，不能导入");
                }
            }
        }
    }
}
        }

        void VarResolver::fillImportBinds() {
for (auto& rec : importBinds) {
    rec.ref = exportedCell(rec.scope, rec.member, rec.loc);
    rec.filled = true;
}
        }

        void VarResolver::backfillImportRecs() {
for (const std::filesystem::path& fp : sys_.filePaths_) {
    ParsedFile& pf = sys_.resolvedFiles.at(fp).parsed;
    for (VarStmt& stmt : pf.variables) {
        if (stmt.importRec >= 0 && stmt.importRec < (int)importBinds.size()) {
            const CellRef& ref = importBinds[(size_t)stmt.importRec].ref;
            stmt.binding = ref.kind;
            stmt.cellScope = ref.scope;
            stmt.cellFile = ref.fileId;
            stmt.cellBlock = ref.block;
            stmt.cellName = ref.cellName;
        }
        if (stmt.valueImportRec >= 0 && stmt.valueImportRec < (int)importBinds.size()) {
            const CellRef& ref = importBinds[(size_t)stmt.valueImportRec].ref;
            stmt.valueBinding = ref.kind;
            stmt.valueScope = ref.scope;
            stmt.valueCellFile = ref.fileId;
            stmt.valueCellBlock = ref.block;
            stmt.valueCellName = ref.cellName;
        }
    }
}
// 表达式层导入绑定回填（bindRec>=0 者：源单元文件/块在第二遍落格后方知）
for (const std::filesystem::path& fp : sys_.filePaths_) {
    ParsedFile& pf = sys_.resolvedFiles.at(fp).parsed;
    for (Expr& e : pf.exprs) {
        if (e.bindRec >= 0 && e.bindRec < (int)importBinds.size()) {
            const CellRef& ref = importBinds[(size_t)e.bindRec].ref;
            e.bindKind = ref.kind;
            e.bindScope = ref.scope;
            e.bindFile = ref.fileId;
            e.bindBlock = ref.block;
            e.bindCellName = ref.cellName;
        }
    }
}
// init 影子来源回填（导入记录落格后补 outerFile/Block）
for (const std::filesystem::path& fp : sys_.filePaths_) {
    ParsedFile& pf = sys_.resolvedFiles.at(fp).parsed;
    for (Stmt& st2 : pf.stmts)
        for (InitShadowInfo& info : st2.initShadows)
            if (info.outerRec >= 0 && info.outerRec < (int)importBinds.size() &&
                (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)) {
                const CellRef& ref = importBinds[(size_t)info.outerRec].ref;
                info.outerScope = ref.scope;
                info.outerFile = ref.fileId;
                info.outerBlock = ref.block;
                info.outerCellName = ref.cellName;
            }
}
        }

        void VarResolver::resolveDeferredDottedVars() {
for (auto& [stmt, fid] : deferred) {
    ResolvedFile& file = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]);
    if (stmt->valueKind == VarValueKind::Ref && stmt->valueParts.size() > 1) {
        const std::string scope = dottedScope(file, stmt->segment, stmt->valueParts, stmt->location, true, stmt->enclosingFunc);
        const CellRef ref = exportedCell(scope, stmt->valueParts.back(), stmt->location);
        stmt->valueBinding = ref.kind;
        stmt->valueScope = ref.scope;  // 单元作用域（再导出时为源作用域，符号据此）
        stmt->valueCellFile = ref.fileId;
        stmt->valueCellBlock = ref.block;
        stmt->valueCellName = ref.cellName;
    }
    if (stmt->lhsParts.size() > 1 && stmt->form != VarForm::ImportBind) {
        const std::string scope = dottedScope(file, stmt->segment, stmt->lhsParts, stmt->location, true, stmt->enclosingFunc);
        const CellRef ref = exportedCell(scope, stmt->name, stmt->location);
        stmt->binding = ref.kind;
        stmt->cellScope = ref.scope;
        stmt->cellFile = ref.fileId;
        stmt->cellBlock = ref.block;
        stmt->cellName = ref.cellName;
    }
}
        }

        void VarResolver::resolveDeferredDottedExprs() {
// ---- 表达式层点分路径第二遍落格（与 deferred 变量语句同口径）----
for (const auto& dd : deferredDotted) {
    ResolvedFile& file = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)dd.fid]);
    ParsedFile& pf = file.parsed;
    if (dd.exprIdx < 0 || dd.exprIdx >= (int)pf.exprs.size() || dd.parts.empty()) continue;
    Expr& e = pf.exprs[(size_t)dd.exprIdx];
    const std::string scope = dottedScope(file, e.seg, dd.parts, e.location, true, dd.encFunc);
    const CellRef ref = exportedCell(scope, dd.parts.back(), e.location);
    e.bindKind = ref.kind;
    e.bindScope = ref.scope;
    e.bindFile = ref.fileId;
    e.bindBlock = ref.block;
    e.bindCellName = ref.cellName;
}
        }


        void VarResolver::resolveFuncBody(int fid, int fi, const FuncSnap& snap) {
                ParsedFile& pf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                NameStateMap state;
                int nextSlot = (int)fn.params.size();
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    state[fn.params[(size_t)pi].name] = {VarBinding::Param, -1, {}, -1, pi, false};
                FuncBodyCtx ctx{fid, fi, &pf, &snap, nextSlot};
                struct Ev { int rank; int idx; int line; int col; };   // 0 独立变量记录 / 1 语句根 / 2 嵌套函数
                std::vector<Ev> events;
                const FuncBuckets& buckets = bucketsOf(fid);
                std::unordered_set<int> ownedVars;
                if (fn.bodyBegin >= 0) {
                    const int bb = fn.bodyBegin;
                    const int be = fn.bodyEnd;
                    std::vector<char> covered((size_t)std::max(0, be - bb), 0);
                    const auto markRange = [&](int b2, int e2) {
                        if (b2 < 0) return;
                        for (int i = std::max(b2, bb); i < std::min(e2, be); ++i) covered[(size_t)(i - bb)] = 1;
                    };
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        markRange(s2.initBegin, s2.initEnd);
                        markRange(s2.thenBegin, s2.thenEnd);
                        markRange(s2.elseBegin, s2.elseEnd);
                        for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            ownedVars.insert(s2.varIndex);
                    }
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        if (covered[(size_t)(i - bb)]) continue;
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        if (s2.enclosingFunc != fi) continue;   // 嵌套函数体语句不是本函数根
                        events.push_back({1, i, s2.location.line, s2.location.col});
                    }
                }
                for (const int vi : buckets.varsByFunc[(size_t)fi])
                    if (!ownedVars.count(vi))
                        events.push_back({0, vi, pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col});
                for (const int ni : buckets.childrenByParent[(size_t)fi])
                    events.push_back({2, ni, pf.functions[(size_t)ni].location.line, pf.functions[(size_t)ni].location.col});
                // 输入序与旧稳定序一致：同位置变量在前、其后语句、其后函数；下标升序平局
                std::sort(events.begin(), events.end(), [](const Ev& a, const Ev& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    if (a.rank != b.rank) return a.rank < b.rank;
                    return a.idx < b.idx;
                });
                for (const Ev& ev : events) {
                    if (ev.rank == 2) {   // 嵌套函数继承外层定义点的块快照（外层局部不捕获）
                        resolveFuncBody(fid, ev.idx, snap);
                        continue;
                    }
                    if (ev.rank == 1) {
                        walkFuncOne(ctx, ev.idx, state, 0);
                        continue;
                    }
                    bindFuncVar(ctx, pf.variables[(size_t)ev.idx], ev.idx, state, 0);
                }
        }

        bool VarResolver::funcOuter(FuncBodyCtx& ctx, const std::string& name, const Location& loc,
                                    CellRef& refOut, int& recOut, bool& modOut) {
            (void)loc;
            const FunctionDecl& fn = ctx.pf->functions[(size_t)ctx.fi];
                const VisRef vis = visibleBinding(*ctx.snap, name, false);
                // 纯 import M 不建 VarStmt、快照里看不见：回退 Resolve 绑定表（非函数绑定即整模块名）
                const Binding* bnd = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).bindings.find({fn.segment, name});
                const bool isMod = bnd != nullptr && !bnd->isFunction;
                if (vis.ref.kind == VarBinding::Unresolved) {
                    if (!isMod) return false;
                    refOut = {VarBinding::BlockGlobal, ctx.fid, fn.blockId, scopeKeyOf(ctx.fid, fn.segment), name};
                    recOut = -1;
                    modOut = true;
                    return true;
                }
                refOut = vis.ref;
                recOut = vis.rec;
                modOut = isMod;
                return true;
        }

        void VarResolver::setOuterCells(VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                        std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
            bindOut = ref.kind;
            scopeOut = ref.scope;
            fileOut = ref.fileId;
            blockOut = ref.block;
            cellNameOut = ref.cellName;
            recOut = rec;
        }

        BindCtx VarResolver::makeFuncCtx(FuncBodyCtx& ctx, NameStateMap& st, int mode, const std::string& seg) {
            BindCtx c;
            c.fid = ctx.fid;
            c.funcIdx = ctx.fi;
            c.snap = ctx.snap;
            c.state = &st;
            c.nextSlot = &ctx.nextSlot;
            c.mode = mode;
            c.seg = seg;
            c.outer = [this, &ctx](const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& modOut) {
                return funcOuter(ctx, name, loc, refOut, recOut, modOut);
            };
            return c;
        }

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

        void VarResolver::walkFuncList(FuncBodyCtx& ctx, int b, int e2, NameStateMap& st, int mode) {
            ParsedFile& pf = *ctx.pf;
                // 直接子节点迭代：区间内的嵌套语句由其父语句行走负责，扁平逐个访问会随深度指数重复
                for (int i = b; i < e2;) {
                    walkFuncOne(ctx, i, st, mode);
                    const int nx = stmtSpanEnd(pf.stmts, i);
                    i = nx > i ? nx : i + 1;
                }
        }

        // 语句行走（函数体语句树；分支/循环体用状态副本，声明种类随 mode）
        void VarResolver::walkFuncOne(FuncBodyCtx& ctx, int sidx, NameStateMap& st, int mode) {
            ParsedFile& pf = *ctx.pf;
            if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
            Stmt& s = pf.stmts[(size_t)sidx];
            const auto bindE2 = [&, this](int ei, NameStateMap& m, int md) {
                if (ei < 0) return;
                BindCtx c = makeFuncCtx(ctx, m, md, s.segment);
                bindExpr(pf, ei, c);
            };
            switch (s.kind) {
                case StmtKind::ExprStmt:
                case StmtKind::PrintStmt:
                case StmtKind::BindStmt:
                    bindE2(s.expr, st, mode);
                    break;
                case StmtKind::DestructureStmt: {
                    bindE2(s.expr, st, mode);
                    for (const int ni : s.destructureNames) {
                        BindCtx c = makeFuncCtx(ctx, st, mode, s.segment);
                        bindTarget(pf, ni, c);
                    }
                    break;
                }
                case StmtKind::ReturnStmt:
                    break;
                case StmtKind::DeleteStmt:
                    bindE2(s.expr, st, mode);
                    break;
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt:
                    if (s.varIndex >= 0) bindFuncVar(ctx, pf.variables[(size_t)s.varIndex], s.varIndex, st, mode);
                    break;
                case StmtKind::IfStmt: {
                    // else-if 链：前链 init 累积进后续 else 条件的状态（第 6 篇）
                    NameStateMap chain;
                    chain.parent = &st;   // 覆盖层链：本语句内行走的累积 env 皆子层（原整表拷贝多分支×多局部为平方）
                    int cur = sidx;
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (;;) {
                        Stmt& cs = pf.stmts[(size_t)cur];
                        NameStateMap s2;
                        s2.parent = &chain;
                        if (cs.initBegin >= 0) walkFuncList(ctx, cs.initBegin, cs.initEnd, s2, 2);
                        recordInitShadows(pf, cs, cs.initBegin, cs.initEnd, chain,
                                          "sh$f" + std::to_string(ctx.fid) + "v" + std::to_string(ctx.fi) + "s" + std::to_string(cur));
                        bindE2(cs.cond, s2, 2);
                        { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, cs.thenBegin, cs.thenEnd, sb, branchMode); }
                        bool chained = false;
                        if (cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                            cs.elseBegin < (int)pf.stmts.size() &&
                            pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt) {
                            chain = std::move(s2);
                            cur = cs.elseBegin;
                            chained = true;
                        }
                        if (chained) continue;
                        if (cs.elseBegin >= 0) { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, cs.elseBegin, cs.elseEnd, sb, branchMode); }
                        break;
                    }
                    break;
                }
                case StmtKind::WhileStmt: {
                    NameStateMap s2;
                    s2.parent = &st;   // 覆盖层：init/条件写只进本层，体子 env 再子层（原整表拷贝多循环×多局部为平方）
                    if (s.initBegin >= 0) walkFuncList(ctx, s.initBegin, s.initEnd, s2, 2);
                    recordInitShadows(pf, s, s.initBegin, s.initEnd, st,
                                      "sh$f" + std::to_string(ctx.fid) + "v" + std::to_string(ctx.fi) + "s" + std::to_string(sidx));
                    if (!s.rangeVar.empty()) {
                        for (const int ei : s.rangeEnds) bindE2(ei, s2, 2);
                        const int slot = ctx.nextSlot++;
                        s2[s.rangeVar] = {VarBinding::LoopLocal, -1, {}, -1, slot, false};
                        if (s.rangeVarExpr >= 0) {
                            Expr& re = pf.exprs[(size_t)s.rangeVarExpr];
                            re.bindKind = VarBinding::LoopLocal;
                            re.bindParam = slot;
                            re.bindOwnerFunc = ctx.fi;
                            re.bindScope = "F";
                        }
                    } else {
                        bindE2(s.cond, s2, 2);
                    }
                    { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, s.thenBegin, s.thenEnd, sb, 1); }
                    for (int i = s.thenBegin; i < s.thenEnd && i >= 0 && i < (int)pf.stmts.size(); ++i) {
                        const Stmt& bs = pf.stmts[(size_t)i];
                        if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0) {
                            const VarStmt& vs = pf.variables[(size_t)bs.varIndex];
                            if (vs.binding == VarBinding::LoopLocal && vs.enclosingFunc == ctx.fi)
                                s.introLocals.push_back(vs.name);
                        }
                    }
                    break;
                }
                case StmtKind::SwitchStmt: {
                    bindE2(s.expr, st, mode);
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (auto& cs2 : s.cases) {
                        for (const int ei : cs2.exprs) bindE2(ei, st, mode);
                        NameStateMap sb;   // 覆盖层子 env：读回退 st、写只进本层，case 绑定不外泄（原整表拷贝多 case×多局部为平方）
                        sb.parent = &st;
                        walkFuncList(ctx, cs2.begin, cs2.end, sb, branchMode);
                    }
                    break;
                }
            }
        }


        // ---- address 绑定识别（第 8 篇）----
        // address(getaddress(目标)) / address(p)（p 唯一定义为 getaddress(目标) 且全程无其他写）：
        // 回填 addrBind/addrTargetExpr。直接位置目标（变量/字面量）永不逃逸、直绑该位置
        // （字面量即静态池格，写入穿透进池）；转换等临时目标由绑定层放行普通格（逃逸成自身存储）。
    }  // namespace variables
}  // namespace rp::modules
