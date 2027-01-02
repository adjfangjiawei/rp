// import/unimport 求值：单段/点分/引号路径三形态的步进处理（processImportStep，含函数导入
// 回退绑定）、命名文件收集（collectNamedFiles 增量游标）、绑定落实（finishImport）、
// 可见性链校验（validatePublicChain）与 unimport（processUnimport）。
// 无参函数跨文件校验与函数导入增量索引在 Functions.cpp。
#include "ModuleInternal.h"

#include <set>

namespace rp::modules {

    void System::validatePublicChain(const std::vector<std::string>& parts, const Location& location, const std::string& segment) const {
        // 所在段落是否为本次导入全名的前缀（循环外算一次，避免逐层重切段落串造成 O(深度^2)）
        const std::vector<std::string> segParts = segment.empty() ? std::vector<std::string>{} : splitDotted(segment);
        bool segIsPrefix = !segParts.empty() && segParts.size() <= parts.size();
        if (segIsPrefix) {
            for (size_t k = 0; k < segParts.size(); ++k) {
                if (parts[k] != segParts[k]) { segIsPrefix = false; break; }
            }
        }
        int cur = named_.lookup({parts[0]});
        if (cur < 0) throw Error(location, "找不到模块 " + parts[0]);
        // 错误信息里的前缀名只在抛错时现拼（成功路径不再逐层拼接全名串，与旧逐层 prefix 字节一致）
        const auto prefixUpTo = [&](size_t count) {
            std::string prefix;
            for (size_t k = 0; k < count; ++k) {
                if (k) prefix += '.';
                prefix += parts[k];
            }
            return prefix;
        };
        for (size_t i = 1; i < parts.size(); ++i) {
            const NamedChild* child = named_.childEdge(cur, parts[i]);
            if (!child) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            // 段落内部穿透：导入者段落是该层父前缀时不查导出标志（父模块内未导出子模块亦可达，
            // 导出只决定上一级能不能用）；其余层仍逐层要求导出。
            const bool insideContaining = segIsPrefix && segParts.size() <= i;
            if (!insideContaining && !child->exported) {
                if (!child->declaration.file.empty()) {
                    throw Error(child->declaration, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入（声明在 " +
                                                              describeLocation(child->declaration) + "，导入在 " + describeLocation(location) + "）");
                }
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            const int childNode = child->childIndex;
            if (childNode < 0) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            cur = childNode;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(int targetNode, ResolvedFile& importer) {
        // 按收集方在每个前缀节点的已收集计数(游标)增量返回新文件: 同根数万文件、每文件一个子模块时,
        // 旧实现每条 import 重新枚举根节点全部文件并逐个哈希探查已加载表 + 向量拷贝, 总量
        // O(导入数 x 根文件数) 平方膨胀(same_root 20000 实测逾 300s); 增量后每对(节点,文件)的
        // 收集方拷贝只发生一次。每块按路径排序后拼接: 与旧"全量排序集逐条去重"首现顺序一致
        // (新文件在当日排序全集中的相对序即块内排序序)，directDeps/cacheKey/linkOrder 输出不变。
        // 跨前缀交叠去重仍由 finishImport 的 addDirectDep（文件号）完成。
        // 节点行走：沿 parents 链上溯按根→目标序收集（与旧逐段行走块序一致，调用方保证目标链
        // 完整存在），全程数组读不做哈希探查（深路径下旧行走每步一 (父,段名) 哈希）。
        std::vector<std::filesystem::path> result;
        if (targetNode <= 0) return result;
        // 父链先上溯存入栈缓冲（常见深度 ≤64 免每条 import 一次堆分配；超深回退堆向量，序一致）
        int chainArr[64];
        std::vector<int> chainHeap;
        size_t chainLen = 0;
        for (int cur = targetNode; cur > 0; cur = named_.parents[(size_t)cur]) {
            if (chainHeap.empty() && chainLen < 64) {
                chainArr[chainLen++] = cur;
            } else {
                if (chainHeap.empty()) chainHeap.assign(chainArr, chainArr + chainLen);
                chainHeap.push_back(cur);
                ++chainLen;
            }
        }
        const auto chainAt = [&](size_t i) { return chainHeap.empty() ? chainArr[i] : chainHeap[i]; };
        for (size_t ci = chainLen; ci-- > 0;) {
            const int cur = chainAt(ci);
            const NamedModule& node = named_[cur];
            size_t& attached = importer.attachedCounts[cur];
            if (attached < node.files.size()) {
                std::vector<std::filesystem::path> chunk;
                chunk.reserve(node.files.size() - attached);
                for (size_t i = attached; i < node.files.size(); ++i) {
                    // 双重防御: 只带已加载文件(回滚后理论上不含失败文件)
                    if (resolvedFiles.count(node.files[i])) chunk.push_back(node.files[i]);
                }
                attached = node.files.size();
                std::sort(chunk.begin(), chunk.end());
                result.insert(result.end(), chunk.begin(), chunk.end());
            }
        }
        return result;
    }

    void System::finishImport(ResolvedFile& file, const ImportPending& pendingIn, const Location& location) {
        ImportPending pending = pendingIn;
        for (const std::filesystem::path& dep : pending.deps) {
            // deps 必为已加载文件（collectNamedFiles 已过滤 / processImportStep 已 loadParsed），
            // 按路径在已加载表取其文件号存边；未命中理论不可达（旧实现此处必命中）
            const auto depIt = resolvedFiles.find(dep);
            if (depIt != resolvedFiles.end()) file.parsed.addDirectDep(depIt->second.parsed.fileId);
        }
        if (pending.deferredMember) {
            // 成员路径整模块已加载/求值完毕：此刻定性为变量成员（不进 bindings）或单个函数绑定；
            // 目标可能是源模块 ↑ 再导出的成员——沿再导出登记递归找（环以 visited 防护）。
            indexNewFuncFiles();
            const std::string scopeKey = pending.deferredNamed ? pending.deferredPrefix
                                                               : "@f" + std::to_string(pending.deferredFile);
            // 作用域级成员索引探针（首命中优先与旧逐文件轮询逐项一致，见 System.scopeFuncMember）
            const auto ownFunc = [&](const std::string& key, const std::string& name, bool exportedOnly) {
                return scopeFuncMember(key, name, exportedOnly);
            };
            const auto ownVar = [&](const std::string& key, const std::string& name) {
                return scopeVarMemberExists(key, name);
            };
            // 沿 key 的再导出登记（dest==key，即 key 的 ↑import）找源头成员：
            // 旧实现按 target==key 全表扫描匹配（方向反了，恒假）——经再导出的成员导入恒报找不到模块。
            // 显式栈迭代（深链上递归深度即链深，默认栈下万级深度溢出）；语义与旧递归版逐项一致：
            // 正结果备忘命中即达、相反类别整链剪枝、visited 全局去重、逐 rec「先查自身再下钻」、
            // 成功回溯沿栈逐级记账（成员再导出链整链只走一次、其后每条 O(1)）。
            const auto viaReexports = [&](const std::string& key, const std::string& name, bool wantFunc,
                                          std::set<std::string>& visited, std::pair<int, int>& out) -> bool {
                std::pair<int, int> memoOut;
                if (reexportMemberMemoHit(key, name, wantFunc, memoOut)) { out = memoOut; return true; }
                const auto oppClass = [&](const std::string& k) {
                    const auto dcit = deferredMemberClass_.find(k + '\0' + name);
                    return dcit != deferredMemberClass_.end() && dcit->second != (wantFunc ? 'f' : 'v');
                };
                if (oppClass(key)) return false;
                if (!visited.insert(key).second) return false;
                struct Frame { std::string key; size_t idx = 0; };
                std::vector<Frame> stack{{key, 0}};
                bool ok = false;
                while (!ok && !stack.empty()) {
                    Frame& fr = stack.back();
                    const auto dit = reexportsByDest_.find(fr.key);
                    if (dit == reexportsByDest_.end() || fr.idx >= dit->second.size()) {
                        stack.pop_back();
                        continue;
                    }
                    const auto [rfid, ridx] = dit->second[fr.idx++];
                    const ReexportRec& rec = resolvedFiles.at(filePaths_[(size_t)rfid]).reexports[(size_t)ridx];
                    if (!rec.member.empty() && rec.member != name) continue;
                    const std::string target = reexportTargetScope(rec, named_);
                    if (target.empty()) continue;
                    if (wantFunc) {
                        const auto foundPair = ownFunc(target, name, true);
                        if (foundPair.first >= 0) { out = foundPair; ok = true; break; }
                    } else if (ownVar(target, name)) {
                        ok = true; break;
                    }
                    if (reexportMemberMemoHit(target, name, wantFunc, memoOut)) { out = memoOut; ok = true; break; }
                    if (oppClass(target)) continue;
                    if (!visited.insert(target).second) continue;
                    stack.push_back({target, 0});
                }
                if (!ok) return false;
                const std::pair<int, int> val = wantFunc ? out : std::pair<int, int>{-1, -1};
                for (const Frame& f : stack) reexportMemberMemoPut(f.key, name, wantFunc, val);
                return true;
            };
            const std::string& mname = pending.deferredMemberName;
            std::set<std::string> visited;
            std::pair<int, int> found{-1, -1};
            if (ownVar(scopeKey, mname) || viaReexports(scopeKey, mname, false, visited, found)) {
                pending.noBind = true;  // 变量成员：单元绑定由 Variables 的 ImportBind 语句落
                // 段落级变量成员导入登记：限定名读变量（print p.a）时 dottedScope 直达源作用域
                if (pending.enclosingFunc < 0)
                    file.memberVarScopes[{pending.segment, pending.deferredPrefix + "." + mname}] = scopeKey;
            } else {
                found = ownFunc(scopeKey, mname, true);
                if (found.first < 0) found = ownFunc(scopeKey, mname, false);
                const bool directAny = found.first >= 0;
                if (directAny) {
                    const FunctionDecl& fn = resolvedFiles.at(filePaths_[(size_t)found.first]).parsed.functions[(size_t)found.second];
                    if (!fn.exported) {
                        throw Error(location, "模块 '" + pending.deferredPrefix + "' 中没有公有的函数 '" + mname +
                                                  "'，不能导入（声明在 " + describeLocation(fn.location) + "）");
                    }
                } else {
                    visited.clear();
                    if (!viaReexports(scopeKey, mname, true, visited, found)) {
                        throw Error(location, "找不到模块 " + pending.deferredPrefix + "." + mname);
                    }
                }
                pending.binding = {false, true, found.first, -1, found.second};
            }
            // 定性记账供后续探针剪枝/采信（见 System.h deferredMemberClass_）
            deferredMemberClass_[scopeKey + '\0' + mname] = pending.noBind ? 'v' : 'f';
            pending.deferredMember = false;
        }
        if (pending.enclosingFunc >= 0) {
            // 函数内 import：绑定只进本函数表（同名后写覆盖即顺序换绑），不建段落级绑定
            if (!pending.noBind) file.funcBindings[{pending.enclosingFunc, pending.bindName}] = pending.binding;
        } else if (!pending.noBind) {
            const std::pair<std::string, std::string> key{pending.segment, pending.bindName};
            const Binding* existing = file.bindings.find(key);
            if (existing && !(*existing == pending.binding)) {
                throw Error(location, "'" + pending.bindName + "' 已定义");
            }
            file.bindings.insertOrAssign(key, pending.binding);
            file.removed.erase(key);
        }
        recordImportEdges(file.parsed.path, pending, location);
        if (pending.reexport) {
            ReexportRec rec;
            rec.segment = pending.segment;
            rec.bindName = pending.bindName;
            rec.aliasExplicit = pending.aliasExplicit;
            rec.nodeIndex = pending.targetNode;
            rec.fileId = pending.targetFile;
            if (rec.nodeIndex < 0 && rec.fileId < 0) {
                if (pending.binding.named) rec.nodeIndex = pending.binding.nodeIndex;
                else if (!pending.binding.isFunction) rec.fileId = pending.binding.fileId;
            }
            rec.member = pending.reexportMember;
            rec.location = location;
            rec.ownerFile = file.parsed.fileId;
            const std::string recDest = reexportDestScope(rec);
            file.reexports.push_back(std::move(rec));
            reexportsByDest_[recDest].emplace_back(file.parsed.fileId, (int)file.reexports.size() - 1);
        }
        // 点分命名导入（目标全名含至少两段）完成登记：登记表代际未变时的重复导入可直接复用
        //（重复的边已在首条登记、依赖已在 directDeps 中，过程等价见 processImportStep）。
        // 函数内/再导出/变量成员导入不入缓存：缓存复用不建 funcBindings 与再导出登记。
        if (!pending.noBind && pending.enclosingFunc < 0 && !pending.reexport &&
            pending.targetName.find('.') != std::string::npos) {
            std::string cacheKey = file.parsed.path.string();
            cacheKey += '\0'; cacheKey += pending.segment;
            cacheKey += '\0'; cacheKey += pending.bindName;
            cacheKey += '\0'; cacheKey += pending.targetName;
            dottedImportCache[cacheKey] = {pending, named_.generation};
        }
    }

    void System::processUnimport(ResolvedFile& file, const Action& request) {
        const std::vector<std::string>& parts = request.parts;
        const std::pair<std::string, std::string> key{request.segment, parts[0]};
        if (parts.size() == 1) {
            const Binding* it = file.bindings.find(key);
            if (!it) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(key);
            file.removed.insert(key);
            return;
        }
        const Binding* root = file.bindings.find(key);
        if (!root) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->named) {
            int cur = root->nodeIndex;
            for (size_t i = 1; i < parts.size(); ++i) {
                const NamedChild* edge = cur < 0 ? nullptr : named_.childEdge(cur, parts[i]);
                if (!edge || edge->childIndex < 0) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                cur = edge->childIndex;
                prefix += "." + parts[i];
            }
        } else {
            throw Error(request.location, "'" + parts[0] + "' 中没有 '" + parts[1] + "'，不能 unimport");
        }
        file.removedPaths.insert({request.segment, joinParts(parts, parts.size())});
    }

}  // namespace rp::modules
