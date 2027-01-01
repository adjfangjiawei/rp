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

    }  // namespace variables
}  // namespace rp::modules
