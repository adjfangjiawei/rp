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

        // 嵌套函数名查找（函数值绑定回退）：沿 encFunc 祖先链找 parentFunc 命中的嵌套定义，
        // 与检查期 refineCallTargets 的 gatherCands 嵌套口径一致。scopeFuncMember 只覆盖
        // 文件/模块作用域的顶层函数，嵌套函数不在其中——函数内读未见名时须另行在此命中，
        // 否则嵌套函数名被误建为隐式局部变量。
        std::pair<int, int> nestedFuncMember(const ParsedFile& pf, int fid, int encFunc,
                                             const std::string& name) {
            for (int anc = encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.parentFunc == anc && fn.name == name)
                        return {fid, fi};
                }
                anc = pf.functions[(size_t)anc].parentFunc;
            }
            return {-1, -1};
        }

        void VarResolver::markExported(VarBinding kind, const std::string& scope, int fid, int block,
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
        }

        CellRef VarResolver::cellRefOf(VarBinding kind, const std::string& scope, int fid, int block,
                              const std::string& name) {
            if (kind == VarBinding::TrueGlobal) {
                const auto it = trueCells.find(trueKey(scope, name));
                return {kind, it == trueCells.end() ? fid : it->second.fileId, -1, scope, name};
            }
            return {kind, fid, block, scope, name};
        }

        // 定义点可见的外层归属：真全局声明、本块块变量创建与本块 import 绑入均在定义序号之前者，
        // 更晚成立者胜（块变量先建、真全局后声明时，定义在声明后的函数绑真全局，先于声明的绑块变量）。
        // 普通读/extern 按创建序号可见（先读后写状态随读绑定外层）；箭头左目标（arrowStrict）按写解析：
        // 块变量须带 global 标记（globalSeq）或 ↑ 导出才直绑外层，否则在函数内新建局部（04 篇 4.1）。
        VarResolver::VisRef VarResolver::visibleBinding(const FuncSnap& snap, const std::string& name, bool arrowStrict) {
            VisRef best;
            long long bestSeq = -1;
            const auto tit = trueCells.find(trueKey(snap.scope, name));
            if (tit != trueCells.end() && tit->second.declSeq < snap.seq) {
                best.ref = cellRefOf(VarBinding::TrueGlobal, snap.scope, snap.fid, -1, name);
                bestSeq = tit->second.declSeq;
            }
            const auto bit = blockCells.find(blockKey(snap.fid, snap.blockId, name));
            const long long visSeq = bit != blockCells.end()
                ? (arrowStrict ? (bit->second.globalSeq >= 0 ? bit->second.globalSeq
                                                              : (bit->second.exported ? bit->second.createSeq : -1))
                               : bit->second.createSeq) : -1;
            if (bit != blockCells.end() && visSeq >= 0 && visSeq < snap.seq && visSeq > bestSeq) {
                best.ref = {VarBinding::BlockGlobal, snap.fid, snap.blockId, snap.scope, name};
                best.rec = -1;
                bestSeq = visSeq;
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
        }

        // ImportBind 源分类：整模块（module）/ 变量成员（member+scope）/ 未知（函数导入，归 Resolve 绑定）。
        // 变量成员存在性先按解析级导出记号试探（区分同名函数导入），再导出成员留第二遍权威判定。
        VarResolver::ImpClass VarResolver::classifyImport(ResolvedFile& file, const VarStmt& stmt) {
            const auto parseVarExists = [&](const std::string& scope, const std::string& member) {
                return sys_.scopeVarMemberExists(scope, member);
            };
            const auto parseFuncExists = [&](const std::string& scope, const std::string& member) {
                return sys_.scopeFuncMember(scope, member, true).first >= 0;
            };
            // 再导出穿透探针：沿 reexportsByDest_（dest==当前作用域）跟到源头作用域查导出记号；
            // 成员经再导出层到达时 parse 级探针看不见源头，分类须与 Resolve 的 deferred 定性同口径。
            const auto viaReexportExists = [&](const std::string& scope, const std::string& member, bool wantFunc) {
                // 正结果备忘与 Resolve.viaReexports 共用（reexportMemberMemo_）：命中即达；
                // 找到源头时把回溯链（cur 沿 parent 到 scope）每个作用域都记下，整链只走一次。
                std::pair<int, int> memoOut;
                if (sys_.reexportMemberMemoHit(scope, member, wantFunc, memoOut)) return true;
                // 已定性为相反类别的作用域整链剪枝（finishImport 记账，见 System.h）
                const auto oppClass = [&](const std::string& sc) {
                    const auto dcit = sys_.deferredMemberClass_.find(sc + '\0' + member);
                    return dcit != sys_.deferredMemberClass_.end() && dcit->second != (wantFunc ? 'f' : 'v');
                };
                if (oppClass(scope)) return false;
                std::vector<std::string> work{scope};
                std::unordered_set<std::string> seen{scope};
                std::unordered_map<std::string, std::string> parent;  // target -> 发现它的作用域
                const auto putChain = [&](const std::string& from, const std::pair<int, int>& val) {
                    for (std::string p = from;;) {
                        sys_.reexportMemberMemoPut(p, member, wantFunc, val);
                        const auto pit = parent.find(p);
                        if (pit == parent.end()) break;
                        p = pit->second;
                    }
                };
                while (!work.empty()) {
                    const std::string cur = work.back(); work.pop_back();
                    if (sys_.reexportMemberMemoHit(cur, member, wantFunc, memoOut)) { putChain(cur, memoOut); return true; }
                    if (oppClass(cur)) continue;  // 相反类别已定性：此支链无所求
                    const auto dit = sys_.reexportsByDest_.find(cur);
                    if (dit == sys_.reexportsByDest_.end()) continue;
                    for (const auto& [rfid, ridx] : dit->second) {
                        const ReexportRec& rec = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)rfid]).reexports[(size_t)ridx];
                        if (!rec.member.empty() && rec.member != member) continue;
                        const std::string target = reexportTargetScope(rec, sys_.named_);
                        if (target.empty()) continue;
                        if (wantFunc) {
                            const auto foundPair = sys_.scopeFuncMember(target, member, true);
                            if (foundPair.first >= 0) { putChain(cur, foundPair); return true; }
                        } else if (sys_.scopeVarMemberExists(target, member)) {
                            putChain(cur, {-1, -1});
                            return true;
                        }
                        if (seen.insert(target).second) { work.push_back(target); parent[target] = cur; }
                    }
                }
                return false;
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
                    return ImpClass{1, {}, b->named ? sys_.named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                return ImpClass{1, {}, stmt.name};
            }
            if (sys_.named_.lookup(stmt.lhsParts) >= 0)
                return ImpClass{1, {}, joinParts(stmt.lhsParts, stmt.lhsParts.size())};
            if (stmt.lhsParts.size() >= 2) {
                const std::string& member = stmt.lhsParts.back();
                // 候选源作用域依次试探：已导入别名根 / 命名前缀 / 同名文件顶层（文件模块与命名模块可能同名并存，
                // 以解析级导出记号为准：有导出变量记号 -> 成员，有导出函数记号且无变量 -> 函数导入）
                std::vector<std::string> candidates;
                const Binding* root = file.bindings.find({stmt.segment, stmt.lhsParts[0]});
                if (root && !root->isFunction) {
                    if (root->named) {
                        std::vector<std::string> gp = splitDotted(sys_.named_.fullName(root->nodeIndex));
                        gp.insert(gp.end(), stmt.lhsParts.begin() + 1, stmt.lhsParts.end() - 1);
                        if (sys_.named_.lookup(gp) >= 0) {
                            // 前缀是命名作用域：仅当展开全路径（含末段）也是命名节点时才是整模块导入；
                            // 末段为该作用域的变量/函数成员时落入候选判定（整模块 import 在前会误判占位）
                            std::vector<std::string> full = gp;
                            full.push_back(stmt.lhsParts.back());
                            if (sys_.named_.lookup(full) >= 0) return ImpClass{1, {}, joinParts(gp, gp.size())};
                        }
                        candidates.push_back(joinParts(gp, gp.size()));
                    } else if (stmt.lhsParts.size() == 2) {
                        candidates.push_back("@f" + std::to_string(root->fileId));
                    }
                }
                std::vector<std::string> prefix(stmt.lhsParts.begin(), stmt.lhsParts.end() - 1);
                if (sys_.named_.lookup(prefix) >= 0) candidates.push_back(joinParts(prefix, prefix.size()));
                else if (sys_.named_.lookup({stmt.lhsParts[0]}) >= 0)
                    candidates.push_back(joinParts(prefix, prefix.size()));  // ↑别名虚作用域前缀：面在展开表里，第二遍认领
                if (stmt.lhsParts.size() == 2) {
                    const auto stemIt = sys_.loadedByStem.find(stmt.lhsParts[0]);
                    if (stemIt != sys_.loadedByStem.end())
                        candidates.push_back("@f" + std::to_string(sys_.resolvedFiles.at(stemIt->second).parsed.fileId));
                }
                for (const std::string& cand : candidates) {
                    // Resolve 已定性者直接采信（finishImport 记账）：跳过该候选的两类整链探针
                    const auto dcit = sys_.deferredMemberClass_.find(cand + '\0' + member);
                    if (dcit != sys_.deferredMemberClass_.end())
                        return dcit->second == 'v' ? ImpClass{2, cand, {}} : ImpClass{};
                    if (parseVarExists(cand, member) || viaReexportExists(cand, member, false)) return ImpClass{2, cand, {}};
                    if (parseFuncExists(cand, member) || viaReexportExists(cand, member, true)) return ImpClass{};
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
                    return ImpClass{1, {}, b->named ? sys_.named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                const auto stemIt = sys_.loadedByStem.find(stmt.lhsParts[0]);
                if (stemIt != sys_.loadedByStem.end())
                    return ImpClass{1, {}, "@f" + std::to_string(sys_.resolvedFiles.at(stemIt->second).parsed.fileId)};
                return ImpClass{};
            }
        }

        void VarResolver::bindEnclosingHit(const std::string& name, Expr& e, BindCtx& ctx, VarBinding k, int slot, int owner) {
            e.bindKind = k;
            e.bindParam = slot;
            e.bindOwnerFunc = owner;
            if (k == VarBinding::PrivateGlobal) {
                e.bindFile = ctx.fid;
                e.bindCellName = name;
            }
            e.bindScope = "F";
            if (ctx.state) (*ctx.state)[name] = {k, -1, {}, -1, slot, false, owner};
        }

        const VarResolver::FuncBuckets& VarResolver::bucketsOf(int fid) {
            const auto it = bucketsByFile.find(fid);
            if (it != bucketsByFile.end()) return it->second;
            const ParsedFile& pf0 = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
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
        }

    }  // namespace variables
}  // namespace rp::modules
