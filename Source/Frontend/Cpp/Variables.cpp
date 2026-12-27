// 变量声明跨文件面（#20）：按执行处理序（文件 linkOrder、文件内段落 priority 稳定序）
// 逐块绑定每条声明/赋值（块变量/真全局/局部/专有，见第 17 篇），回填 VarStmt 的
// binding 组字段供 Codegen 生成 IR；并做三查：真全局同段重复、导出同名唯一、
// 依赖模块变量的函数禁单独 import。内容哈希混合（hashVariableRecords）供 CacheKey.cpp。
#include "ModuleInternal.h"

#include <climits>
#include <queue>
#include <set>

namespace rp::modules {

    uint64_t hashVariableRecords(uint64_t hash, const ParsedFile& parsed) {
        // 只混源形态字段（解析产物），不混绑定回填组（接口命中恢复后绑定重算，键须与解析路径一致）。
        std::string number;
        for (const VarStmt& stmt : parsed.variables) {
            hash = fnvMix(hash, "variable ");
            hash = fnvMix(hash, stmt.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(stmt.enclosingFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.blockId); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.form); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.valueKind); hash = fnvMix(hash, number);
            hash = fnvMix(hash, stmt.exported ? ":1:" : ":0:");
            hash = fnvMix(hash, stmt.colonEq ? "1:" : "0:");
            hash = fnvMix(hash, joinParts(stmt.lhsParts, stmt.lhsParts.size()));
            hash = fnvMix(hash, ":");
            hash = fnvMix(hash, joinParts(stmt.valueParts, stmt.valueParts.size()));
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)stmt.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }

    void System::resolveVariables() {
        size_t totalVars = 0;
        for (const auto& path : filePaths_) totalVars += resolvedFiles.at(path).parsed.variables.size();
        if (totalVars == 0) return;

        struct TrueCell { int fileId; bool exported = false; long long declSeq = 0; };
        struct BlockCell { std::string scope; bool exported = false; Location exportLoc; bool hasExportLoc = false; long long createSeq = 0; };
        struct CellRef { VarBinding kind = VarBinding::Unresolved; int fileId = -1; int block = -1; };
        // 函数可见性快照：定义点序号（处理序 event 计数）。外层可见性按序号惰性判定
        // （真全局声明序号/块变量创建序号 < 定义序号且取较晚者），免逐函数拷贝可见名表
        // （单段落万级真全局 × 万级函数时拷贝是平方项，实测 varglobal3000 scan 8.3s）。
        struct FuncSnap { std::string scope; int fid = -1; int blockId = -1; long long seq = 0; };
        long long curSeq = 0;  // 处理序 event 序号（主遍每事件递增）

        std::unordered_map<std::string, TrueCell> trueCells;    // scope\x1fname -> 真全局单元
        std::unordered_map<std::string, BlockCell> blockCells;  // fid\x1fblock\x1fname -> 块变量单元
        std::vector<std::pair<VarStmt*, int>> deferred;         // 点分路径语句第二遍处理（出口表齐全后）

        const auto scopeKeyOf = [](int fid, const std::string& segment) {
            return segment.empty() ? "@f" + std::to_string(fid) : segment;
        };
        const auto trueKey = [](const std::string& scope, const std::string& name) { return scope + '\x1f' + name; };
        const auto blockKey = [](int fid, int block, const std::string& name) {
            return std::to_string(fid) + '\x1f' + std::to_string(block) + '\x1f' + name;
        };
        const auto markExported = [&](VarBinding kind, const std::string& scope, int fid, int block,
                                      const std::string& name, const Location& loc) {
            if (kind == VarBinding::TrueGlobal) {
                const auto it = trueCells.find(trueKey(scope, name));
                if (it != trueCells.end()) it->second.exported = true;
            } else if (kind == VarBinding::BlockGlobal) {
                BlockCell& cell = blockCells[blockKey(fid, block, name)];
                cell.scope = scope;
                if (!cell.exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
                cell.exported = true;
            }
        };
        const auto cellRefOf = [&](VarBinding kind, const std::string& scope, int fid, int block,
                                   const std::string& name) -> CellRef {
            if (kind == VarBinding::TrueGlobal) {
                const auto it = trueCells.find(trueKey(scope, name));
                return {kind, it == trueCells.end() ? fid : it->second.fileId, -1};
            }
            return {kind, fid, block};
        };

        // 定义点可见的外层归属：真全局声明与本块块变量创建均在定义序号之前者，更晚成立者胜
        // （块变量先建、真全局后声明时，定义在声明后的函数绑真全局，先于声明的绑块变量）
        const auto visibleBinding = [&](const FuncSnap& snap, const std::string& name) -> VarBinding {
            VarBinding best = VarBinding::Unresolved;
            long long bestSeq = -1;
            const auto tit = trueCells.find(trueKey(snap.scope, name));
            if (tit != trueCells.end() && tit->second.declSeq < snap.seq) { best = VarBinding::TrueGlobal; bestSeq = tit->second.declSeq; }
            const auto bit = blockCells.find(blockKey(snap.fid, snap.blockId, name));
            if (bit != blockCells.end() && bit->second.createSeq < snap.seq && bit->second.createSeq > bestSeq) best = VarBinding::BlockGlobal;
            return best;
        };

        // 函数体递归解析（须在含快照的上下文中调用；定义点快照已由块顶层处理时存入 snaps）
        std::unordered_map<long long, FuncSnap> snaps;
        // 按文件预分桶（变量语句按所在函数、嵌套函数按外层）：逐函数全量扫变量表在万级函数程序上是平方项
        struct FuncBuckets { std::vector<std::vector<int>> varsByFunc; std::vector<std::vector<int>> childrenByParent; };
        std::unordered_map<int, FuncBuckets> bucketsByFile;
        const auto bucketsOf = [&](int fid) -> const FuncBuckets& {
            const auto it = bucketsByFile.find(fid);
            if (it != bucketsByFile.end()) return it->second;
            const ParsedFile& pf0 = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            FuncBuckets buckets;
            buckets.varsByFunc.resize(pf0.functions.size());
            buckets.childrenByParent.resize(pf0.functions.size());
            for (int vi = 0; vi < (int)pf0.variables.size(); ++vi) {
                const int enc = pf0.variables[(size_t)vi].enclosingFunc;
                if (enc >= 0 && enc < (int)pf0.functions.size()) buckets.varsByFunc[(size_t)enc].push_back(vi);
            }
            for (int fi = 0; fi < (int)pf0.functions.size(); ++fi) {
                const int parent = pf0.functions[(size_t)fi].parentFunc;
                if (parent >= 0 && parent < (int)pf0.functions.size()) buckets.childrenByParent[(size_t)parent].push_back(fi);
            }
            return bucketsByFile.emplace(fid, std::move(buckets)).first->second;
        };
        const std::function<void(int, int, const FuncSnap&)> resolveFuncBody =
            [&](int fid, int fi, const FuncSnap& snap) {
                ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                struct Ev { bool isFunc; int idx; int line; int col; };
                std::vector<Ev> events;
                const FuncBuckets& buckets = bucketsOf(fid);
                for (const int vi : buckets.varsByFunc[(size_t)fi])
                    events.push_back({false, vi, pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col});
                for (const int ni : buckets.childrenByParent[(size_t)fi])
                    events.push_back({true, ni, pf.functions[(size_t)ni].location.line, pf.functions[(size_t)ni].location.col});
                std::stable_sort(events.begin(), events.end(), [](const Ev& a, const Ev& b) {
                    return a.line != b.line ? a.line < b.line : a.col < b.col;
                });
                std::unordered_map<std::string, VarBinding> state;  // 本函数内名字 -> 当前归属
                const auto setOuterCells = [&](VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                               VarBinding kind, const std::string& name) {
                    const CellRef ref = cellRefOf(kind, snap.scope, fid, snap.blockId, name);
                    bindOut = kind;
                    scopeOut = snap.scope;
                    fileOut = ref.fileId;
                    blockOut = ref.block;
                };
                for (const Ev& ev : events) {
                    if (ev.isFunc) {  // 嵌套函数继承外层定义点的块快照（外层局部不捕获）
                        resolveFuncBody(fid, ev.idx, snap);
                        continue;
                    }
                    VarStmt& stmt = pf.variables[(size_t)ev.idx];
                    // 右值先读：先读到值后，后面的写是赋值（第 17 篇判据）
                    if (stmt.valueKind == VarValueKind::Ref) {
                        if (stmt.valueParts.size() == 1) {
                            const std::string& rname = stmt.valueParts[0];
                            const auto sit = state.find(rname);
                            if (sit != state.end()) {
                                if (sit->second == VarBinding::BlockGlobal || sit->second == VarBinding::TrueGlobal)
                                    setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock, sit->second, rname);
                                else
                                    stmt.valueBinding = sit->second;
                            } else if (const VarBinding kind = visibleBinding(snap, rname); kind != VarBinding::Unresolved) {
                                state[rname] = kind;
                                setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock, kind, rname);
                            } else {
                                state[rname] = VarBinding::Local;
                                stmt.valueBinding = VarBinding::Local;
                            }
                        } else {
                            deferred.emplace_back(&stmt, fid);
                        }
                    }
                    if (stmt.lhsParts.size() > 1) {
                        if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                            deferred.emplace_back(&stmt, fid);
                        continue;
                    }
                    const std::string& name = stmt.name;
                    const auto sit = state.find(name);
                    switch (stmt.form) {
                        case VarForm::DeclSemi:
                        case VarForm::ColonEq:  // 函数内 := 按局部声明初始化
                            if (sit != state.end() && sit->second == VarBinding::PrivateGlobal) {
                                stmt.binding = VarBinding::PrivateGlobal;
                            } else {
                                stmt.binding = VarBinding::Local;
                                state[name] = VarBinding::Local;
                            }
                            break;
                        case VarForm::Assign:
                            if (sit != state.end()) {
                                if (sit->second == VarBinding::BlockGlobal || sit->second == VarBinding::TrueGlobal)
                                    setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock, sit->second, name);
                                else
                                    stmt.binding = sit->second;
                            } else {  // 先写未读 = 初始化，用本次调用局部变量（外层可见也不绑）
                                stmt.binding = VarBinding::Local;
                                state[name] = VarBinding::Local;
                            }
                            break;
                        case VarForm::GlobalSemi:
                        case VarForm::GlobalAssign:
                            stmt.binding = VarBinding::PrivateGlobal;
                            state[name] = VarBinding::PrivateGlobal;
                            break;
                        case VarForm::ExternDecl:
                        case VarForm::ExternAssign: {
                            const VarBinding kind = visibleBinding(snap, name);
                            if (kind == VarBinding::Unresolved)
                                throw Error(stmt.location, "extern '" + name + "' 找不到外层变量");
                            state[name] = kind;
                            setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock, kind, name);
                            break;
                        }
                    }
                }
            };

        // ---- 主遍：按执行处理序逐文件、逐块处理块顶层语句与函数定义点快照 ----
        for (const std::filesystem::path& path : linkOrder()) {
            ResolvedFile& file = resolvedFiles.at(path);
            ParsedFile& pf = file.parsed;
            const int fid = pf.fileId;
            // 本文件段落 priority（与 Codegen 顶层排序同口径：全名 -> 显式数字）
            std::unordered_map<std::string, int> segPriority;
            {
                std::vector<std::string> fullNames(pf.declared.size());
                for (size_t di = 0; di < pf.declared.size(); ++di) {
                    const DeclaredModule& decl = pf.declared[di];
                    fullNames[di] = decl.parent >= 0 ? fullNames[(size_t)decl.parent] + "." + decl.segment : decl.segment;
                    if (decl.priority >= 0) segPriority.emplace(fullNames[di], decl.priority);
                }
            }
            const auto prioOf = [&](const std::string& segment) {
                const auto it = segPriority.find(segment);
                return it == segPriority.end() ? INT_MAX : it->second;
            };
            struct TopEv { bool isFunc; int idx; int prio; int line; int col; };
            std::vector<TopEv> events;
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& st = pf.variables[(size_t)vi];
                if (st.enclosingFunc < 0) events.push_back({false, vi, prioOf(st.segment), st.location.line, st.location.col});
            }
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.parentFunc < 0) events.push_back({true, fi, prioOf(fn.segment), fn.location.line, fn.location.col});
            }
            std::stable_sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
                if (a.prio != b.prio) return a.prio < b.prio;
                return a.line != b.line ? a.line < b.line : a.col < b.col;
            });
            std::unordered_map<int, std::unordered_map<std::string, VarBinding>> blockBound;  // blockId -> 名 -> 归属
            // 块顶层名字查找：本块已绑 -> 该归属；真全局已声明（先处理块）-> 真全局；否则在本块建块变量。
            const auto topLookup = [&](int blockId, const std::string& scope, const std::string& name, bool exported,
                                       const Location& loc) -> CellRef {
                auto& bb = blockBound[blockId];
                const auto bit = bb.find(name);
                if (bit != bb.end()) {
                    if (exported) markExported(bit->second, scope, fid, blockId, name, loc);
                    return cellRefOf(bit->second, scope, fid, blockId, name);
                }
                const std::string tk = trueKey(scope, name);
                if (trueCells.count(tk)) {
                    if (exported) markExported(VarBinding::TrueGlobal, scope, fid, blockId, name, loc);
                    bb[name] = VarBinding::TrueGlobal;
                    return cellRefOf(VarBinding::TrueGlobal, scope, fid, blockId, name);
                }
                BlockCell& cell = blockCells[blockKey(fid, blockId, name)];
                cell.scope = scope;
                cell.createSeq = curSeq;
                cell.exported = exported;
                if (exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
                bb[name] = VarBinding::BlockGlobal;
                return {VarBinding::BlockGlobal, fid, blockId};
            };
            for (const TopEv& ev : events) {
                ++curSeq;
                if (ev.isFunc) {
                    const FunctionDecl& fn = pf.functions[(size_t)ev.idx];
                    FuncSnap snap{scopeKeyOf(fid, fn.segment), fid, fn.blockId, curSeq};
                    snaps[((long long)fid << 32) | (unsigned int)ev.idx] = snap;
                    resolveFuncBody(fid, ev.idx, snaps[((long long)fid << 32) | (unsigned int)ev.idx]);
                    continue;
                }
                VarStmt& stmt = pf.variables[(size_t)ev.idx];
                const std::string scope = scopeKeyOf(fid, stmt.segment);
                // 右值先读（单名）：与左值同规则在本块查找/建块变量
                if (stmt.valueKind == VarValueKind::Ref) {
                    if (stmt.valueParts.size() == 1) {
                        const CellRef ref = topLookup(stmt.blockId, scope, stmt.valueParts[0], false, stmt.location);
                        stmt.valueBinding = ref.kind;
                        stmt.valueScope = scope;
                        stmt.valueCellFile = ref.fileId;
                        stmt.valueCellBlock = ref.block;
                    } else {
                        deferred.emplace_back(&stmt, fid);
                    }
                }
                if (stmt.lhsParts.size() > 1) {
                    if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                        deferred.emplace_back(&stmt, fid);
                    continue;
                }
                const std::string& name = stmt.name;
                switch (stmt.form) {
                    case VarForm::ColonEq:
                    case VarForm::GlobalSemi:
                    case VarForm::GlobalAssign: {  // 真全局声明：同段同名只许一次
                        const std::string tk = trueKey(scope, name);
                        if (trueCells.count(tk))
                            throw Error(stmt.location, "变量 '" + name + "' 重复声明：真全局变量只能声明一次");
                        trueCells.emplace(tk, TrueCell{fid, stmt.exported, curSeq});
                        stmt.binding = VarBinding::TrueGlobal;
                        stmt.cellScope = scope;
                        stmt.cellFile = fid;
                        stmt.cellBlock = -1;
                        blockBound[stmt.blockId][name] = VarBinding::TrueGlobal;
                        break;
                    }
                    case VarForm::DeclSemi:
                    case VarForm::Assign: {
                        const CellRef ref = topLookup(stmt.blockId, scope, name, stmt.exported, stmt.location);
                        stmt.binding = ref.kind;
                        stmt.cellScope = scope;
                        stmt.cellFile = ref.fileId;
                        stmt.cellBlock = ref.block;
                        break;
                    }
                    case VarForm::ExternDecl:
                    case VarForm::ExternAssign:
                        throw Error(stmt.location, "extern 只能在函数体内声明");
                }
            }
        }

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
        // 导出块变量索引：scope\x1fname -> (fid, blockId)（唯一性已查）
        std::unordered_map<std::string, std::pair<int, int>> exportedBlockIdx;
        for (const auto& [key, cell] : blockCells) {
            if (!cell.exported) continue;
            const size_t p2 = key.rfind('\x1f');
            const size_t p1 = key.find('\x1f');
            const std::string name = key.substr(p2 + 1);
            exportedBlockIdx[trueKey(cell.scope, name)] = {std::stoi(key.substr(0, p1)), std::stoi(key.substr(p1 + 1, p2 - p1 - 1))};
        }

        // ---- 第二遍：点分路径（限定模块的读/写落到导出单元）----
        const auto scopeDisplay = [&](const std::string& scope) {
            if (scope.rfind("@f", 0) == 0) {
                const int tfid = std::stoi(scope.substr(2));
                if (tfid >= 0 && tfid < (int)filePaths_.size()) return filePaths_[(size_t)tfid].stem().string();
            }
            return scope;
        };
        // 由点分路径（末段为变量名）定目标作用域；throwOnError=false 时失败返回空串（供 import 检查试探）
        const auto dottedScope = [&](ResolvedFile& file, const std::string& stmtSegment,
                                     const std::vector<std::string>& parts, const Location& loc, bool throwOnError) -> std::string {
            const std::vector<std::string> modParts(parts.begin(), parts.end() - 1);
            const std::vector<std::string> mid(parts.begin() + 1, parts.end() - 1);
            const Binding* binding = file.bindings.find({stmtSegment, parts[0]});
            const auto failWith = [&](const std::string& msg) -> std::string {
                if (throwOnError) throw Error(loc, msg);
                return {};
            };
            if (binding && binding->isFunction)
                return failWith("'" + parts[0] + "' 是函数，不能接变量路径");
            if (binding && binding->named) {
                std::vector<std::string> globalParts = splitDotted(named_.fullName(binding->nodeIndex));
                globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                if (named_.lookup(globalParts) < 0)
                    return failWith("模块 '" + parts[0] + "' 中没有 '" + (mid.empty() ? std::string{} : mid.back() + ".") + parts.back() + "'");
                if (throwOnError) validatePublicChain(globalParts, loc, stmtSegment);
                return joinParts(globalParts, globalParts.size());
            }
            if (binding) {  // 文件模块：只允许直达该文件顶层变量（段落须整名 import）
                if (!mid.empty())
                    return failWith("模块 '" + parts[0] + "' 中没有公有的 '" + mid.back() + "'");
                return "@f" + std::to_string(binding->fileId);
            }
            if (!stmtSegment.empty()) {
                // 目标模块即本段落或其后代段落（段内子模块）时免 import（与函数限定调用同口径）
                const std::vector<std::string> segParts = splitDotted(stmtSegment);
                bool ownChain = modParts.size() >= segParts.size();
                for (size_t i = 0; ownChain && i < segParts.size(); ++i) ownChain = modParts[i] == segParts[i];
                if (ownChain && named_.lookup(modParts) >= 0) return joinParts(modParts, modParts.size());
            }
            if (!stmtSegment.empty()) {  // 无绑定：段内子模块短路径免 import（与函数限定调用同口径）
                std::vector<std::string> asLocal = splitDotted(stmtSegment);
                asLocal.insert(asLocal.end(), modParts.begin(), modParts.end());
                if (named_.lookup(asLocal) >= 0) return joinParts(asLocal, asLocal.size());
                return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量");
            }
            return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量");
        };
        const auto exportedCell = [&](const std::string& scope, const std::string& name, const Location& loc) -> CellRef {
            const auto tit = trueCells.find(trueKey(scope, name));
            if (tit != trueCells.end() && tit->second.exported)  // 真全局与块变量都导出时认真全局
                return {VarBinding::TrueGlobal, tit->second.fileId, -1};
            const auto bit = exportedBlockIdx.find(trueKey(scope, name));
            if (bit != exportedBlockIdx.end())
                return {VarBinding::BlockGlobal, bit->second.first, bit->second.second};
            throw Error(loc, "模块 '" + scopeDisplay(scope) + "' 中没有导出的变量 '" + name + "'");
        };
        for (auto& [stmt, fid] : deferred) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
            if (stmt->valueKind == VarValueKind::Ref && stmt->valueParts.size() > 1) {
                const std::string scope = dottedScope(file, stmt->segment, stmt->valueParts, stmt->location, true);
                const CellRef ref = exportedCell(scope, stmt->valueParts.back(), stmt->location);
                stmt->valueBinding = ref.kind;
                stmt->valueScope = scope;
                stmt->valueCellFile = ref.fileId;
                stmt->valueCellBlock = ref.block;
            }
            if (stmt->lhsParts.size() > 1) {
                const std::string scope = dottedScope(file, stmt->segment, stmt->lhsParts, stmt->location, true);
                const CellRef ref = exportedCell(scope, stmt->name, stmt->location);
                stmt->binding = ref.kind;
                stmt->cellScope = scope;
                stmt->cellFile = ref.fileId;
                stmt->cellBlock = ref.block;
            }
        }

        // ---- 依赖模块变量的函数禁单独 import（传递依赖沿已解析调用图）----
        {
            const int fileCount = (int)filePaths_.size();
            std::vector<size_t> funcBase((size_t)fileCount + 1, 0);
            for (int fid = 0; fid < fileCount; ++fid)
                funcBase[(size_t)fid + 1] = funcBase[(size_t)fid] + resolvedFiles.at(filePaths_[(size_t)fid]).parsed.functions.size();
            const size_t totalFuncs = funcBase.back();
            std::vector<char> dep(totalFuncs, 0);
            std::vector<std::vector<int>> callers(totalFuncs);
            const auto nodeOf = [&](int fid, int fi) { return (int)(funcBase[(size_t)fid] + (size_t)fi); };
            for (int fid = 0; fid < fileCount; ++fid) {
                const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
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
                ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
                const auto checkBinding = [&](const std::pair<std::string, std::string>& key, const Binding& binding) {
                    if (!binding.isFunction || !dependsOnVars(binding.fileId, binding.funcIndex)) return;
                    // 同文件同段落另有整模块绑定指向同一目标模块时，模块顶层已随整模块导入执行，依赖安全，放行
                    {
                        const ParsedFile& targetPf = resolvedFiles.at(filePaths_[(size_t)binding.fileId]).parsed;
                        const FunctionDecl& targetFn = targetPf.functions[(size_t)binding.funcIndex];
                        const int targetNode = targetFn.segment.empty() ? -1 : named_.lookup(splitDotted(targetFn.segment));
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
                    Location loc{filePaths_[(size_t)fid].string(), 1, 1};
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
            // 变量成员 import 本身：只 import 里面的变量时模块顶层内容不执行，直接拒绝并指向整模块 import
            for (int fid = 0; fid < fileCount; ++fid) {
                ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
                for (const Action& action : file.parsed.actions) {
                    if (!action.isImport || !action.path.empty() || action.parts.size() < 2) continue;
                    if (named_.lookup(action.parts) >= 0) continue;  // 整模块路径 import，正常
                    const std::string scope = dottedScope(file, action.segment, action.parts, action.location, false);
                    if (scope.empty()) continue;
                    const std::string& vname = action.parts.back();
                    const auto tit = trueCells.find(trueKey(scope, vname));
                    const bool hasExported =
                        (tit != trueCells.end() && tit->second.exported) || exportedBlockIdx.count(trueKey(scope, vname)) != 0;
                    if (hasExported) {
                        const std::vector<std::string> prefix(action.parts.begin(), action.parts.end() - 1);
                        throw Error(action.location, "变量 '" + joinParts(action.parts, action.parts.size()) + "' 不能单独 import，请 import 整个模块 '" +
                                                         joinParts(prefix, prefix.size()) + "'");
                    }
                }
            }
        }
    }

}  // namespace rp::modules
