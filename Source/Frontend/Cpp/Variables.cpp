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
            number.clear(); appendUint(number, (uint64_t)((stmt.colonEq ? 1u : 0u) | (stmt.shared ? 2u : 0u) | (stmt.importGlobal ? 4u : 0u) | (stmt.nameImplicit ? 8u : 0u))); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.lhsParts.size(); ++pi) {  // 逐段混合与 joinParts 整串混合字节流逐字一致，免每语句两次拼串分配
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.lhsParts[pi]);
            }
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.valueParts.size(); ++pi) {
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.valueParts[pi]);
            }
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

        struct TrueCell { int fileId; bool exported = false; long long declSeq = 0; std::string importFrom; };
        struct BlockCell { std::string scope; bool exported = false; Location exportLoc; bool hasExportLoc = false; long long createSeq = 0; };
        struct CellRef { VarBinding kind = VarBinding::Unresolved; int fileId = -1; int block = -1; std::string scope; std::string cellName; };
        struct VisRef { CellRef ref; int rec = -1; };  // rec>=0：导入绑定，ref 为预置值（file/block/cellName 第二遍回填）
        struct BlockBoundEntry { CellRef ref; int rec = -1; };
        // import 变量成员绑定记录：主遍登记（顺序与快照序号在此确定），第二遍出口表齐全后落到源单元。
        struct ImportBindRec {
            VarBinding kind = VarBinding::BlockGlobal;
            std::string scope;     // 源模块作用域键
            std::string member;    // 源导出成员名
            std::string bindName;  // 本地绑定名
            long long seq = 0;
            int fid = -1;
            int blockId = -1;
            Location loc;
            CellRef ref;
            bool filled = false;
        };
        std::vector<ImportBindRec> importBinds;
        std::unordered_map<std::string, std::vector<int>> impByBlock;  // blockKey(fid,block,"") -> 记录下标（快照可见性）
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
                return {kind, it == trueCells.end() ? fid : it->second.fileId, -1, scope, name};
            }
            return {kind, fid, block, scope, name};
        };

        // 定义点可见的外层归属：真全局声明、本块块变量创建与本块 import 绑入均在定义序号之前者，
        // 更晚成立者胜（块变量先建、真全局后声明时，定义在声明后的函数绑真全局，先于声明的绑块变量）
        const auto visibleBinding = [&](const FuncSnap& snap, const std::string& name) -> VisRef {
            VisRef best;
            long long bestSeq = -1;
            const auto tit = trueCells.find(trueKey(snap.scope, name));
            if (tit != trueCells.end() && tit->second.declSeq < snap.seq) {
                best.ref = cellRefOf(VarBinding::TrueGlobal, snap.scope, snap.fid, -1, name);
                bestSeq = tit->second.declSeq;
            }
            const auto bit = blockCells.find(blockKey(snap.fid, snap.blockId, name));
            if (bit != blockCells.end() && bit->second.createSeq < snap.seq && bit->second.createSeq > bestSeq) {
                best.ref = {VarBinding::BlockGlobal, snap.fid, snap.blockId, snap.scope, name};
                best.rec = -1;
                bestSeq = bit->second.createSeq;
            }
            const auto iit = impByBlock.find(blockKey(snap.fid, snap.blockId, ""));
            if (iit != impByBlock.end()) {
                for (const int ridx : iit->second) {
                    const ImportBindRec& rec = importBinds[(size_t)ridx];
                    if (rec.bindName == name && rec.seq < snap.seq && rec.seq > bestSeq) {
                        best.ref = rec.ref;
                        best.rec = ridx;
                        bestSeq = rec.seq;
                    }
                }
            }
            return best;
        };

        // ImportBind 源分类：整模块（module）/ 变量成员（member+scope）/ 未知（函数导入，归 Resolve 绑定）。
        // 变量成员存在性先按解析级导出记号试探（区分同名函数导入），再导出成员留第二遍权威判定。
        struct ImpClass { int kind = 0; std::string scope; std::string identity; };  // 0 未知 1 模块 2 变量成员
        const auto classifyImport = [&](ResolvedFile& file, const VarStmt& stmt) -> ImpClass {
            const auto scopeFileIds = [&](const std::string& scope) {
                std::vector<int> fids;
                if (scope.rfind("@f", 0) == 0) {
                    const int tfid = std::stoi(scope.substr(2));
                    if (tfid >= 0 && tfid < (int)filePaths_.size()) fids.push_back(tfid);
                    return fids;
                }
                const int node = named_.lookup(splitDotted(scope));
                if (node < 0) return fids;
                for (const std::filesystem::path& fp : named_[(size_t)node].files) {
                    const auto it = resolvedFiles.find(fp);
                    if (it != resolvedFiles.end()) fids.push_back(it->second.parsed.fileId);
                }
                return fids;
            };
            const auto parseVarExists = [&](const std::string& scope, const std::string& member) {
                for (const int tfid : scopeFileIds(scope)) {
                    const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)tfid]).parsed;
                    for (const VarStmt& vst : pf.variables) {
                        if (vst.enclosingFunc >= 0 || !vst.exported || vst.lhsParts.size() != 1 || vst.name != member) continue;
                        if (scope[0] == '@' ? !vst.segment.empty() : vst.segment != scope) continue;
                        return true;
                    }
                }
                return false;
            };
            const auto parseFuncExists = [&](const std::string& scope, const std::string& member) {
                for (const int tfid : scopeFileIds(scope)) {
                    const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)tfid]).parsed;
                    for (const FunctionDecl& fn : pf.functions) {
                        if (fn.parentFunc >= 0 || !fn.exported || fn.name != member) continue;
                        if (scope[0] == '@' ? !fn.segment.empty() : fn.segment != scope) continue;
                        return true;
                    }
                }
                return false;
            };
            const auto memberOrFunction = [&](const std::string& scope, const std::string& member) -> ImpClass {
                if (parseVarExists(scope, member)) return ImpClass{2, scope, {}};
                if (parseFuncExists(scope, member)) return ImpClass{};
                return ImpClass{2, scope, {}};  // 再导出成员或确无导出：第二遍判定/报错
            };
            if (stmt.lhsParts.empty()) {  // 引号路径整文件模块：身份取 Resolve 已落的绑定
                const Binding* b = nullptr;
                if (stmt.enclosingFunc >= 0) {
                    const auto it = file.funcBindings.find({stmt.enclosingFunc, stmt.name});
                    if (it != file.funcBindings.end()) b = &it->second;
                } else {
                    b = file.bindings.find({stmt.segment, stmt.name});
                }
                if (b && !b->isFunction)
                    return ImpClass{1, {}, b->named ? named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                return ImpClass{1, {}, stmt.name};
            }
            if (named_.lookup(stmt.lhsParts) >= 0)
                return ImpClass{1, {}, joinParts(stmt.lhsParts, stmt.lhsParts.size())};
            if (stmt.lhsParts.size() >= 2) {
                const std::string& member = stmt.lhsParts.back();
                // 候选源作用域依次试探：已导入别名根 / 命名前缀 / 同名文件顶层（文件模块与命名模块可能同名并存，
                // 以解析级导出记号为准：有导出变量记号 -> 成员，有导出函数记号且无变量 -> 函数导入）
                std::vector<std::string> candidates;
                const Binding* root = file.bindings.find({stmt.segment, stmt.lhsParts[0]});
                if (root && !root->isFunction) {
                    if (root->named) {
                        std::vector<std::string> gp = splitDotted(named_.fullName(root->nodeIndex));
                        gp.insert(gp.end(), stmt.lhsParts.begin() + 1, stmt.lhsParts.end() - 1);
                        if (named_.lookup(gp) >= 0) return ImpClass{1, {}, joinParts(gp, gp.size())};
                        candidates.push_back(joinParts(gp, gp.size()));
                    } else if (stmt.lhsParts.size() == 2) {
                        candidates.push_back("@f" + std::to_string(root->fileId));
                    }
                }
                std::vector<std::string> prefix(stmt.lhsParts.begin(), stmt.lhsParts.end() - 1);
                if (named_.lookup(prefix) >= 0) candidates.push_back(joinParts(prefix, prefix.size()));
                if (stmt.lhsParts.size() == 2) {
                    const auto stemIt = loadedByStem.find(stmt.lhsParts[0]);
                    if (stemIt != loadedByStem.end())
                        candidates.push_back("@f" + std::to_string(resolvedFiles.at(stemIt->second).parsed.fileId));
                }
                for (const std::string& cand : candidates) {
                    if (parseVarExists(cand, member)) return ImpClass{2, cand, {}};
                    if (parseFuncExists(cand, member)) return ImpClass{};
                }
                if (!candidates.empty()) return ImpClass{2, candidates.front(), {}};  // 再导出成员/确无导出：第二遍判定
                return ImpClass{};
            }
            // 单段模块值：绑定表（本条 import 的整文件/命名绑定）或同名文件
            {
                const std::string eff = stmt.nameImplicit ? stmt.lhsParts[0] : stmt.name;
                const Binding* b = nullptr;
                if (stmt.enclosingFunc >= 0) {
                    const auto it = file.funcBindings.find({stmt.enclosingFunc, eff});
                    if (it != file.funcBindings.end()) b = &it->second;
                } else {
                    b = file.bindings.find({stmt.segment, eff});
                }
                if (b && !b->isFunction)
                    return ImpClass{1, {}, b->named ? named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                const auto stemIt = loadedByStem.find(stmt.lhsParts[0]);
                if (stemIt != loadedByStem.end())
                    return ImpClass{1, {}, "@f" + std::to_string(resolvedFiles.at(stemIt->second).parsed.fileId)};
                return ImpClass{};
            }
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
                struct NameState { VarBinding kind = VarBinding::Unresolved; int rec = -1; CellRef ref; };
                std::unordered_map<std::string, NameState> state;  // 本函数内名字 -> 当前归属（rec 记导入记录）
                const auto setOuterCells = [&](VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                               std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
                    bindOut = ref.kind;
                    scopeOut = ref.scope;
                    fileOut = ref.fileId;
                    blockOut = ref.block;
                    cellNameOut = ref.cellName;
                    recOut = rec;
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
                                if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                    setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                  stmt.valueCellName, stmt.valueImportRec, sit->second.ref, sit->second.rec);
                                else
                                    stmt.valueBinding = sit->second.kind;
                            } else if (const VisRef vis = visibleBinding(snap, rname); vis.ref.kind != VarBinding::Unresolved) {
                                state[rname] = {vis.ref.kind, vis.rec, vis.ref};
                                setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                              stmt.valueCellName, stmt.valueImportRec, vis.ref, vis.rec);
                            } else {
                                state[rname] = {VarBinding::Local, -1, {}};
                                stmt.valueBinding = VarBinding::Local;
                            }
                        } else {
                            deferred.emplace_back(&stmt, fid);
                        }
                    }
                    if (stmt.form == VarForm::ImportBind) {
                        // 函数内 import：从该句起在本函数顺序绑定（先整模块加载已由 Resolve 完成）
                        ResolvedFile& ownFile = resolvedFiles.at(filePaths_[(size_t)fid]);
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
                            rec.fid = fid;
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
                            state[effName] = {VarBinding::BlockGlobal, ridx, rec.ref};
                        } else if (cls.kind == 1) {
                            // 模块值占位：点分读写走 funcBindings 定源作用域，本格只承裸名赋值占位
                            stmt.binding = VarBinding::Local;
                            stmt.cellName = effName;
                            state[effName] = {VarBinding::Local, -1, {}};
                        } else {
                            stmt.binding = VarBinding::Unresolved;  // 单个函数导入：裸名变量不绑
                        }
                        continue;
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
                        case VarForm::ColonEq:  // 函数内 := 按局部声明初始化（:= 的 shared 只在段落顶层成真全局）
                            if (sit != state.end() && sit->second.kind == VarBinding::PrivateGlobal) {
                                stmt.binding = VarBinding::PrivateGlobal;
                            } else {
                                stmt.binding = VarBinding::Local;
                                state[name] = {VarBinding::Local, -1, {}};
                            }
                            break;
                        case VarForm::Assign:
                            if (sit != state.end()) {
                                if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                    setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                  stmt.cellName, stmt.importRec, sit->second.ref, sit->second.rec);
                                else
                                    stmt.binding = sit->second.kind;
                            } else {  // 先写未读 = 初始化，用本次调用局部变量（外层可见也不绑）
                                stmt.binding = VarBinding::Local;
                                state[name] = {VarBinding::Local, -1, {}};
                            }
                            break;
                        case VarForm::GlobalSemi:
                        case VarForm::GlobalAssign:  // 函数内 global 仍为专有变量（shared 已由 Parser 拒绝）
                            stmt.binding = VarBinding::PrivateGlobal;
                            state[name] = {VarBinding::PrivateGlobal, -1, {}};
                            break;
                        case VarForm::ExternDecl:
                        case VarForm::ExternAssign: {
                            const VisRef vis = visibleBinding(snap, name);
                            if (vis.ref.kind == VarBinding::Unresolved)
                                throw Error(stmt.location, "extern '" + name + "' 找不到外层变量");
                            state[name] = {vis.ref.kind, vis.rec, vis.ref};
                            setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                          stmt.cellName, stmt.importRec, vis.ref, vis.rec);
                            break;
                        }
                        case VarForm::ImportBind:
                            break;  // 已在上方 lhsParts>1 预处理中处理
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
            // 只对带 priority 的声明拼全名（沿父链 O(全长)）：全量备忘拼所有声明全名在深链
            // 单文件下为 O(总名长)=O(深度^2) 字节，无 priority 时零成本。
            for (size_t di = 0; di < pf.declared.size(); ++di) {
                const DeclaredModule& decl = pf.declared[di];
                if (decl.priority >= 0) segPriority.emplace(declaredFullName(pf, di), decl.priority);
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
            std::unordered_map<int, std::unordered_map<std::string, BlockBoundEntry>> blockBound;  // blockId -> 名 -> 归属/导入记录
            // 块顶层名字查找：本块已绑 -> 该归属；真全局已声明（先处理块）-> 真全局；否则在本块建块变量。
            // 导入绑定已在本块登记（rec>=0）时直接沿用源单元（本块不另建影子单元）。
            const auto topLookup = [&](int blockId, const std::string& scope, const std::string& name, bool exported,
                                       const Location& loc) -> std::pair<CellRef, int> {
                auto& bb = blockBound[blockId];
                const auto bit = bb.find(name);
                if (bit != bb.end()) {
                    if (exported && bit->second.rec < 0)
                        markExported(bit->second.ref.kind, scope, fid, blockId, name, loc);
                    return {bit->second.ref, bit->second.rec};
                }
                const std::string tk = trueKey(scope, name);
                if (trueCells.count(tk)) {
                    if (exported) markExported(VarBinding::TrueGlobal, scope, fid, blockId, name, loc);
                    const CellRef ref = cellRefOf(VarBinding::TrueGlobal, scope, fid, blockId, name);
                    bb[name] = {ref, -1};
                    return {ref, -1};
                }
                BlockCell& cell = blockCells[blockKey(fid, blockId, name)];
                cell.scope = scope;
                cell.createSeq = curSeq;
                cell.exported = exported;
                if (exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
                const CellRef ref{VarBinding::BlockGlobal, fid, blockId, scope, name};
                bb[name] = {ref, -1};
                return {ref, -1};
            };
            // 真全局声明落格（同段同名只能声明一次）；importFrom 记共享导入来源以便同名导入比对。
            const auto declareTrueGlobal = [&](VarStmt& stmt, const std::string& scope, const std::string& importFrom) {
                const std::string tk = trueKey(scope, stmt.name);
                const auto tit = trueCells.find(tk);
                if (tit != trueCells.end() && (importFrom.empty() || tit->second.importFrom != importFrom))
                    throw Error(stmt.location, "变量 '" + stmt.name + "' 重复声明：真全局变量只能声明一次");
                if (tit == trueCells.end())
                    trueCells.emplace(tk, TrueCell{fid, stmt.exported, curSeq, importFrom});
                stmt.binding = VarBinding::TrueGlobal;
                stmt.cellScope = scope;
                stmt.cellFile = fid;
                stmt.cellBlock = -1;
                stmt.cellName = stmt.name;
                blockBound[stmt.blockId][stmt.name] = {{VarBinding::TrueGlobal, fid, -1, scope, stmt.name}, -1};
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
                        const auto [ref, vrec] = topLookup(stmt.blockId, scope, stmt.valueParts[0], false, stmt.location);
                        stmt.valueBinding = ref.kind;
                        stmt.valueScope = ref.scope;
                        stmt.valueCellFile = ref.fileId;
                        stmt.valueCellBlock = ref.block;
                        stmt.valueCellName = ref.cellName;
                        stmt.valueImportRec = vrec;
                    } else {
                        deferred.emplace_back(&stmt, fid);
                    }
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
                        rec.fid = fid;
                        rec.blockId = stmt.blockId;
                        rec.loc = stmt.location;
                        rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                        const int ridx = (int)importBinds.size();
                        importBinds.push_back(rec);
                        impByBlock[blockKey(fid, stmt.blockId, "")].push_back(ridx);
                        blockBound[stmt.blockId][effName] = {{VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member}, ridx};
                        stmt.binding = VarBinding::BlockGlobal;
                        stmt.cellScope = cls.scope;
                        stmt.cellFile = -1;
                        stmt.cellBlock = -1;
                        stmt.cellName = rec.member;
                        stmt.importRec = ridx;
                    } else if (cls.kind == 1 && stmt.shared) {
                        // ↑([global] shared) import 的模块值：本模块真全局单元，全模块唯一
                        declareTrueGlobal(stmt, scope, cls.identity);
                    } else if (cls.kind == 1) {
                        // 普通/global 模块值导入：本块变量占位（点分读写走段落 bindings 定源）；shared 不在此
                        const auto [ref, lrec] = topLookup(stmt.blockId, scope, effName, stmt.exported, stmt.location);
                        stmt.binding = ref.kind;
                        stmt.cellScope = ref.scope;
                        stmt.cellFile = ref.fileId;
                        stmt.cellBlock = ref.block;
                        stmt.cellName = ref.cellName;
                        stmt.importRec = lrec;
                    } else {
                        stmt.binding = VarBinding::Unresolved;  // 单个函数导入
                    }
                    continue;
                }
                if (stmt.lhsParts.size() > 1) {
                    if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                        deferred.emplace_back(&stmt, fid);
                    continue;
                }
                const std::string& name = stmt.name;
                switch (stmt.form) {
                    case VarForm::ColonEq:  // := 只提供 shared：段落顶层无 global 时仍是真全局声明
                        declareTrueGlobal(stmt, scope, "");
                        break;
                    case VarForm::GlobalSemi:
                    case VarForm::GlobalAssign:
                        // 带 shared（global shared a=v）或带 :=（global a:=v）时真全局；
                        // 只写普通 global（无 shared、无 :=）只是本块变量的显式声明。
                        if (stmt.shared || stmt.colonEq) {
                            declareTrueGlobal(stmt, scope, "");
                        } else {
                            const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, stmt.exported, stmt.location);
                            stmt.binding = ref.kind;
                            stmt.cellScope = ref.scope;
                            stmt.cellFile = ref.fileId;
                            stmt.cellBlock = ref.block;
                            stmt.cellName = ref.cellName;
                            stmt.importRec = lrec;
                        }
                        break;
                    case VarForm::DeclSemi:
                    case VarForm::Assign: {
                        const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, stmt.exported, stmt.location);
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
        struct ExpVarInfo { CellRef ref; Location loc; };
        std::unordered_map<std::string, ExpVarInfo> reexportedVarIdx;  // scope\x1fname -> 源单元（↑ 再导出摊入）
        // 由点分路径（末段为变量名）定目标作用域；throwOnError=false 时失败返回空串（供 import 检查试探）
        const auto dottedScope = [&](ResolvedFile& file, const std::string& stmtSegment,
                                     const std::vector<std::string>& parts, const Location& loc, bool throwOnError,
                                     int enclosingFunc = -1) -> std::string {
            const std::vector<std::string> modParts(parts.begin(), parts.end() - 1);
            const std::vector<std::string> mid(parts.begin() + 1, parts.end() - 1);
            const Binding* binding = file.bindings.find({stmtSegment, parts[0]});
            Binding funcBind;
            bool hasFuncBind = false;
            if (!binding && enclosingFunc >= 0) {
                // 函数体内 import 的模块绑定只在所在函数（含其嵌套后代）有效：沿外层链查 funcBindings
                for (int anc = enclosingFunc; anc >= 0 && anc < (int)file.parsed.functions.size();) {
                    const auto fit = file.funcBindings.find({anc, parts[0]});
                    if (fit != file.funcBindings.end()) { funcBind = fit->second; hasFuncBind = true; break; }
                    anc = file.parsed.functions[(size_t)anc].parentFunc;
                }
                if (hasFuncBind) binding = &funcBind;
            }
            const auto failWith = [&](const std::string& msg) -> std::string {
                if (throwOnError) throw Error(loc, msg);
                return {};
            };
            if (binding && binding->isFunction)
                return failWith("'" + parts[0] + "' 是函数，不能接变量路径");
            if (binding && binding->named) {
                std::vector<std::string> globalParts = splitDotted(named_.fullName(binding->nodeIndex));
                globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                if (named_.lookup(globalParts) < 0) {
                    // ↑别名再导出的虚作用域（<段落>.<别名>[.子段]）不在登记树中：面上已有该变量时放行
                    const std::string joined = joinParts(globalParts, globalParts.size());
                    if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                    return failWith("模块 '" + parts[0] + "' 中没有 '" + (mid.empty() ? std::string{} : mid.back() + ".") + parts.back() + "'");
                }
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
                const std::string joined = joinParts(asLocal, asLocal.size());
                if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量");
            }
            return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量");
        };
        // ---- ↑ 再导出变量面展开：目标模块导出变量扁平进登记段落（alias 走 <段落>.<别名> 前缀作用域）----
        {
            bool anyRec = false;
            for (const std::filesystem::path& fp : filePaths_)
                if (!resolvedFiles.at(fp).reexports.empty()) { anyRec = true; break; }
            if (anyRec) {
                // 各作用域自有导出变量（真全局优先于块变量在 exportedCell 判定，此处只枚举）
                std::unordered_map<std::string, std::vector<std::pair<std::string, CellRef>>> ownVarsByScope;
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
                std::unordered_map<std::string, std::vector<const ReexportRec*>> recsByDest;
                std::vector<const ReexportRec*> allRecs;
                for (const std::filesystem::path& fp : filePaths_) {
                    for (const ReexportRec& rec : resolvedFiles.at(fp).reexports) {
                        allRecs.push_back(&rec);
                        recsByDest[reexportDestScope(rec)].push_back(&rec);
                    }
                }
                const std::function<bool(const std::string&, const std::string&, const std::string&, const Location&,
                                         std::set<std::string>&)> expandVars =
                    [&](const std::string& dest, const std::string& src, const std::string& onlyMember,
                        const Location& viaLoc, std::set<std::string>& visited) -> bool {
                    if (!visited.insert(dest + '\x1f' + src + '\x1f' + onlyMember).second) return false;
                    bool found = false;
                    const auto oit = ownVarsByScope.find(src);
                    if (oit != ownVarsByScope.end()) {
                        for (const auto& [vname, ref] : oit->second) {
                            if (!onlyMember.empty() && vname != onlyMember) continue;
                            found = true;
                            const std::string key = trueKey(dest, vname);
                            const auto tit = trueCells.find(key);
                            if (tit != trueCells.end() && tit->second.exported) continue;  // 自有真全局优先
                            const auto bit = exportedBlockIdx.find(key);
                            if (bit != exportedBlockIdx.end()) {
                                if (ref.kind == VarBinding::BlockGlobal && ref.fileId == bit->second.first &&
                                    ref.block == bit->second.second) continue;  // 同格已在面内（跨文件同段合并）
                                throw Error(viaLoc, "变量 '" + vname + "' 在模块 '" + scopeDisplay(dest) +
                                                        "' 中有冲突的导出（再导出与本模块导出的块变量同名）");
                            }
                            const auto rit = reexportedVarIdx.find(key);
                            if (rit != reexportedVarIdx.end()) {
                                const CellRef& e = rit->second.ref;
                                if (e.kind == ref.kind && e.fileId == ref.fileId && e.block == ref.block &&
                                    e.cellName == ref.cellName) continue;  // 菱形同源只一份
                                throw Error(viaLoc, "变量 '" + vname + "' 在模块 '" + scopeDisplay(dest) +
                                                        "' 中有冲突的再导出（此前在 " + describeLocation(rit->second.loc) + "）");
                            }
                            reexportedVarIdx.emplace(key, ExpVarInfo{ref, viaLoc});
                        }
                    }
                    // 子模块摊平：源模块已导出的直接子段落一并带到 dest.<子段名>（递归含更深层）
                    if (onlyMember.empty() && !src.empty() && src[0] != '@') {
                        const int srcNode = named_.lookup(splitDotted(src));
                        if (srcNode >= 0) {
                            for (const auto& [childScope, childVars] : ownVarsByScope) {
                                (void)childVars;
                                if (childScope.size() <= src.size() + 1 || childScope.compare(0, src.size(), src) != 0 ||
                                    childScope[src.size()] != '.') continue;
                                const std::string childName = childScope.substr(src.size() + 1);
                                if (childName.find('.') != std::string::npos) continue;
                                const NamedChild* edge = named_.childEdge(srcNode, childName);
                                if (!edge || !edge->exported) continue;
                                if (expandVars(dest + "." + childName, childScope, "", viaLoc, visited)) found = true;
                            }
                        }
                    }
                    const auto dit = recsByDest.find(src);
                    if (dit != recsByDest.end()) {
                        for (const ReexportRec* r2 : dit->second) {
                            const std::string d2 = reexportDestScope(*r2);
                            const std::string suffix = (d2.size() >= src.size() && d2.compare(0, src.size(), src) == 0)
                                                           ? d2.substr(src.size()) : std::string{};
                            const std::string target2 = reexportTargetScope(*r2, named_);
                            if (target2.empty()) continue;
                            if (expandVars(dest + suffix, target2, r2->member, r2->location, visited)) found = true;
                        }
                    }
                    return found;
                };
                std::set<std::string> expandVisited;
                for (const ReexportRec* rec : allRecs) {
                    const std::string target = reexportTargetScope(*rec, named_);
                    if (target.empty()) continue;
                    const bool found = expandVars(reexportDestScope(*rec), target, rec->member, rec->location, expandVisited);
                    if (!rec->member.empty() && !found) {
                        // 单成员再导出既无导出变量也无同作用域导出函数 -> 报错（传递层函数成员由 Functions 面同规则）
                        bool funcFound = false;
                        const auto fnScopeFiles = [&]() {
                            std::vector<int> fids;
                            if (target.rfind("@f", 0) == 0) {
                                const int tfid = std::stoi(target.substr(2));
                                if (tfid >= 0 && tfid < (int)filePaths_.size()) fids.push_back(tfid);
                                return fids;
                            }
                            const int node = named_.lookup(splitDotted(target));
                            if (node >= 0) {
                                for (const std::filesystem::path& fp : named_[(size_t)node].files) {
                                    const auto it = resolvedFiles.find(fp);
                                    if (it != resolvedFiles.end()) fids.push_back(it->second.parsed.fileId);
                                }
                            }
                            return fids;
                        }();
                        for (const int tfid : fnScopeFiles) {
                            const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)tfid]).parsed;
                            for (const FunctionDecl& fn : pf.functions) {
                                if (fn.parentFunc >= 0 || !fn.exported || fn.name != rec->member) continue;
                                if (target[0] == '@' ? !fn.segment.empty() : fn.segment != target) continue;
                                funcFound = true;
                                break;
                            }
                            if (funcFound) break;
                        }
                        if (!funcFound) {
                            throw Error(rec->location, "模块 '" + scopeDisplay(target) + "' 中没有公有的 '" + rec->member + "'，不能导入");
                        }
                    }
                }
            }
        }
        const auto exportedCell = [&](const std::string& scope, const std::string& name, const Location& loc) -> CellRef {
            const auto tit = trueCells.find(trueKey(scope, name));
            if (tit != trueCells.end() && tit->second.exported)  // 真全局与块变量都导出时认真全局
                return {VarBinding::TrueGlobal, tit->second.fileId, -1, scope, name};
            const auto rit = reexportedVarIdx.find(trueKey(scope, name));
            if (rit != reexportedVarIdx.end())  // ↑ 再导出摊入的变量：存储归源模块
                return rit->second.ref;
            const auto bit = exportedBlockIdx.find(trueKey(scope, name));
            if (bit != exportedBlockIdx.end())
                return {VarBinding::BlockGlobal, bit->second.first, bit->second.second, scope, name};
            throw Error(loc, "模块 '" + scopeDisplay(scope) + "' 中没有导出的变量 '" + name + "'");
        };
        // import 变量成员第二遍落格：先整模块导入已完成，此处把登记的绑定指向源导出单元并回填各语句
        for (auto& rec : importBinds) {
            rec.ref = exportedCell(rec.scope, rec.member, rec.loc);
            rec.filled = true;
        }
        for (const std::filesystem::path& fp : filePaths_) {
            ParsedFile& pf = resolvedFiles.at(fp).parsed;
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
        for (auto& [stmt, fid] : deferred) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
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
            // 变量成员 import 本身已在第二遍落格时校验（整模块先行导入后绑定并掩盖其余成员），此处不再拒绝。
        }
    }

}  // namespace rp::modules
