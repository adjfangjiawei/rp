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

    bool System::processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        pending.segment = request.segment;
        pending.enclosingFunc = request.enclosingFunc;
        pending.aliasExplicit = !request.bindName.empty();
        pending.reexport = request.reexported;
        if (request.path.empty() && !request.parts.empty()) {
            // 禁令校验（仅声明层）：模块不能导入自己；子模块不能导入祖先模块——沿父链上溯的
            // 父、祖父、曾祖父等任何一级都不许导入（不只是紧挨着的那一层）。兄弟、父的兄弟、
            // 兄弟的子模块等不在祖先链上的模块可全名导入。本校验在导出链校验之前，禁令优先。
            // 所在段落全名：命名段落为段落路径，文件顶层段为本文件 stem（未具名模块名），顶层段无祖先。
            const std::string target = joinParts(request.parts, request.parts.size());
            const std::string containing = request.segment.empty() ? file.parsed.stem : request.segment;
            if (target == containing) {
                throw Error(request.location, "模块不能导入自己（" + target + "）");
            }
            if (!request.segment.empty() && target.size() < request.segment.size() &&
                request.segment.compare(0, target.size(), target) == 0 && request.segment[target.size()] == '.') {
                throw Error(request.location, "子模块不能导入祖先模块（" + target + "）");
            }
        }
        const std::filesystem::path directory = file.parsed.path.parent_path();
        if (!request.path.empty()) {
            // 引号路径导入: 相对本文件所在目录(写有 import 的文件)解析, .rp 可省略时补齐;
            // 绑定名取 = 前的名字/as 别名, 否则目标文件 stem。走子帧 resolve: 环检测与依赖登记与普通文件导入一致。
            std::filesystem::path candidate = directory / std::filesystem::path(request.path);
            if (candidate.extension() != ".rp") candidate += ".rp";
            depCanon = canonical(candidate);
            loadParsed(depCanon, request.location, candidate.lexically_normal().string());
            depLocation = request.location;
            pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
            pending.targetFile = pending.binding.fileId;
            pending.deps = {depCanon};
            pending.bindName = request.bindName.empty() ? candidate.stem().string() : request.bindName;
            return false;
        }
        if (request.parts.size() == 1) {
            // 先按模块名查已加载文件(一起编译的/已导入过的, 见 loadedByStem): 与命令行顺序、
            // 是否同目录无关(文档次序: 已声明过的在按路径查找之前); 未加载才按路径在同目录找文件。
            const auto stemIt = loadedByStem.find(request.parts[0]);
            if (stemIt != loadedByStem.end()) {
                depCanon = stemIt->second;
                loadParsed(depCanon, request.location, depCanon.lexically_normal().string());
                depLocation = request.location;
                pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
                pending.targetFile = pending.binding.fileId;
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            const std::string leafName = request.parts[0] + ".rp";
            const std::filesystem::path candidate = directory / leafName;
            if (directoryFileNames(directory).count(leafName)) {
                depCanon = canonical(candidate);
                loadParsed(depCanon, request.location, candidate.lexically_normal().string());
                depLocation = request.location;
                pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
                pending.targetFile = pending.binding.fileId;
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            int nodeIdx = -1;
            if (ensureNamedParts(request.parts, file.parsed.path, request.location, &nodeIdx)) {
                pending.binding = {true, false, -1, nodeIdx};
                pending.targetNode = nodeIdx;
                pending.targetName = request.parts[0];
                pending.deps = collectNamedFiles(nodeIdx, file);
                pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                if (pending.deps.empty()) {
                    finishImport(file, pending, request.location);
                    return true;
                }
                depCanon = pending.deps.front();
                depLocation = request.location;
                return false;
            }
            // 给出原来的“找不到”报错：loadParsed 对不存在的文件抛错；文件存在则 resolve 后结束本条
            depCanon = canonical(candidate);
            loadParsed(depCanon, request.location, candidate.lexically_normal().string());
            depLocation = request.location;
            pending.deps = {depCanon};
            recordImportEdges(file.parsed.path, pending, request.location);
            pending.noop = true;
            return false;
        }
        const std::string dotted = joinParts(request.parts, request.parts.size());
        // 重复导入短路（仅点分命名导入）：本文件内同一 (段落,绑定名,目标) 已完成、且登记表代际
        // 自首次完成以来未变时，首次的绑定结果与全路径重走逐项一致（依赖均已解析并在
        // directDeps 中、模块图边已在首条登记去重），只须复刻 finishImport 的绑定段
        //（冲突照常检出、unimport 后的重新导入照常生效）；代际变化即整条失效重走全路径。
        {
            const std::string& effBind = request.bindName.empty() ? request.parts[0] : request.bindName;
            std::string cacheKey = file.parsed.path.string();
            cacheKey += '\0'; cacheKey += request.segment;
            cacheKey += '\0'; cacheKey += effBind;
            cacheKey += '\0'; cacheKey += dotted;
            const auto cached = dottedImportCache.find(cacheKey);
            if (cached != dottedImportCache.end() && cached->second.second == named_.generation &&
                request.enclosingFunc < 0 && !request.reexported) {
                const ImportPending& done = cached->second.first;
                const std::pair<std::string, std::string> bkey{done.segment, done.bindName};
                const Binding* existing = file.bindings.find(bkey);
                if (existing && !(*existing == done.binding)) {
                    throw Error(request.location, "'" + done.bindName + "' 已定义");
                }
                file.bindings.insertOrAssign(bkey, done.binding);
                file.removed.erase(bkey);
                return true;
            }
        }
        int targetNode = -1;
        if (!ensureNamedParts(request.parts, file.parsed.path, request.location, &targetNode)) {
            // 按模块导入找不到，再按函数导入试（#18 F3）：prefix 为模块路径、末段为函数名
            std::vector<std::string> prefix(request.parts.begin(), request.parts.end() - 1);
            const std::string& fname = request.parts.back();
            const std::string prefixDotted = joinParts(prefix, prefix.size());
            const std::string containing = request.segment.empty() ? file.parsed.stem : request.segment;
            if (prefixDotted == containing) {
                throw Error(request.location, "模块不能导入自己（" + prefixDotted + "）");
            }
            if (!request.segment.empty() && prefixDotted.size() < request.segment.size() &&
                request.segment.compare(0, prefixDotted.size(), prefixDotted) == 0 && request.segment[prefixDotted.size()] == '.') {
                throw Error(request.location, "子模块不能导入祖先模块（" + prefixDotted + "）");
            }
            int prefixNode = -1;
            const bool namedPrefix = ensureNamedParts(prefix, file.parsed.path, request.location, &prefixNode);
            if (namedPrefix) {
                validatePublicChain(prefix, request.location, request.segment);
                // 同段多文件时把声明了该根模块的候选文件全部加载（ensure 定位成功即停，
                // 定义函数的那份文件可能尚未加载）；加载失败的候选跳过，最终找不到仍报错
                const auto& roots = directoryRoots(directory);
                const auto rit = roots.find(prefix[0]);
                if (rit != roots.end()) {
                    for (const std::filesystem::path& cand : rit->second) {
                        if (cand == file.parsed.path || resolvedFiles.count(cand)) continue;
                        try {
                            loadParsed(canonical(cand), request.location, cand.lexically_normal().string());
                        } catch (const Error&) {
                        }
                    }
                }
                pending.deps = collectNamedFiles(prefixNode, file);
            } else if (prefix.size() == 1) {
                // 文件模块：已加载同名文件优先，否则同目录 <stem>.rp
                const auto stemIt = loadedByStem.find(prefix[0]);
                if (stemIt != loadedByStem.end()) {
                    pending.deps = {stemIt->second};
                } else if (directoryFileNames(directory).count(prefix[0] + ".rp")) {
                    const std::filesystem::path cand = canonical(directory / (prefix[0] + ".rp"));
                    loadParsed(cand, request.location, cand.lexically_normal().string());
                    pending.deps = {cand};
                }
            }
            // 变量成员优先（新口径）：源模块已有同名导出变量记号时按变量导入——整模块先行加载，
            // 绑定名到导出单元由 Variables 的 ImportBind 语句落（此处不进 bindings）。
            const int prefixFileId = (!namedPrefix && prefix.size() == 1 && !pending.deps.empty())
                                         ? resolvedFiles.at(pending.deps.front()).parsed.fileId : -1;
            const std::string prefixScope = namedPrefix ? prefixDotted
                                                        : (prefixFileId >= 0 ? "@f" + std::to_string(prefixFileId) : std::string{});
            bool hasOwnVarNow = false;
            if (!prefixScope.empty()) {
                for (const std::filesystem::path& depPath : pending.deps) {
                    const auto dit = resolvedFiles.find(depPath);
                    if (dit == resolvedFiles.end()) continue;
                    const int tfid = dit->second.parsed.fileId;
                    if (prefixScope[0] == '@' && tfid != prefixFileId) continue;
                    if (varMemberExists(tfid, prefixScope, fname)) { hasOwnVarNow = true; break; }
                }
            }
            if (hasOwnVarNow) {
                pending.noBind = true;
                // 变量成员导入登记（段落级）：限定名读变量（print p.a）时 dottedScope 直达源作用域
                if (pending.enclosingFunc < 0)
                    file.memberVarScopes[{pending.segment, prefixDotted + "." + fname}] = prefixScope;
                pending.targetName = prefixDotted;
                pending.bindName = request.bindName.empty() ? fname : request.bindName;
                pending.reexportMember = fname;
                pending.targetNode = namedPrefix ? prefixNode : -1;
                pending.targetFile = namedPrefix ? -1 : prefixFileId;
                pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
                if (pending.deps.empty()) {
                    finishImport(file, pending, request.location);
                    return true;
                }
                depCanon = pending.deps.front();
                depLocation = request.location;
                return false;
            }
            // 找定义：段落函数优先于同名文件顶层函数（文件模块）。增量索引与旧双重
            // 线性扫描逐项一致（加载序首次命中优先，段落遍在文件顶层遍之前）。
            indexNewFuncFiles();
            int foundFile = -1, foundFunc = -1;
            if (namedPrefix) {
                const auto it = funcImportSegIndex.find(prefixDotted + '\x1f' + fname);
                if (it != funcImportSegIndex.end()) { foundFile = it->second.first; foundFunc = it->second.second; }
            }
            if (foundFile < 0 && prefix.size() == 1) {
                const auto it = funcImportTopIndex.find(prefix[0] + '\x1f' + fname);
                if (it != funcImportTopIndex.end()) { foundFile = it->second.first; foundFunc = it->second.second; }
            }
            if (foundFile < 0) {
                // 虚作用域前缀（如 ↑别名再导出的 big.h）：不在登记树中，根节点先行求值后沿再导出登记定性
                const int virtualRoot = (prefixScope.empty() && prefix.size() > 1)
                                            ? named_.lookup({prefix[0]}) : -1;
                if (virtualRoot >= 0) pending.deps = collectNamedFiles(virtualRoot, file);
                if (!prefixScope.empty() || virtualRoot >= 0) {
                    // 直接定义找不到：成员可能由源模块 ↑ 再导出摊入——先把整模块求值完，
                    // finishImport 时再定性（变量/函数/仍无则报错）。
                    pending.deferredMember = true;
                    pending.deferredPrefix = prefixDotted;
                    pending.deferredMemberName = fname;
                    pending.deferredNamed = namedPrefix || virtualRoot >= 0;
                    pending.deferredNode = namedPrefix ? prefixNode : -1;
                    pending.deferredFile = namedPrefix ? -1 : prefixFileId;
                    pending.targetName = prefixDotted;
                    pending.bindName = request.bindName.empty() ? fname : request.bindName;
                    pending.reexportMember = fname;
                    pending.targetNode = pending.deferredNode;
                    pending.targetFile = pending.deferredFile;
                    pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
                    if (pending.deps.empty()) {
                        finishImport(file, pending, request.location);
                        return true;
                    }
                    depCanon = pending.deps.front();
                    depLocation = request.location;
                    return false;
                }
                throw Error(request.location, "找不到模块 " + dotted);
            }
            const FunctionDecl& fn = resolvedFiles.at(filePaths_[(size_t)foundFile]).parsed.functions[(size_t)foundFunc];
            if (!fn.exported) {
                throw Error(request.location, "模块 '" + prefixDotted + "' 中没有公有的函数 '" + fname + "'，不能导入（声明在 " +
                                                  describeLocation(fn.location) + "）");
            }
            const std::filesystem::path& foundPath = filePaths_[(size_t)foundFile];
            if (std::find(pending.deps.begin(), pending.deps.end(), foundPath) == pending.deps.end()) {
                pending.deps.push_back(foundPath);
            }
            pending.targetName = prefixDotted;
            pending.reexportMember = fname;
            pending.targetNode = namedPrefix ? prefixNode : -1;
            pending.targetFile = namedPrefix ? -1 : foundFile;
            pending.binding = {false, true, foundFile, -1, foundFunc};
            pending.bindName = request.bindName.empty() ? fname : request.bindName;
            pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
            if (pending.deps.empty()) {
                finishImport(file, pending, request.location);
                return true;
            }
            depCanon = pending.deps.front();
            depLocation = request.location;
            return false;
        }
        validatePublicChain(request.parts, request.location, request.segment);
        pending.targetNode = targetNode;
        pending.targetName = dotted;
        pending.deps = collectNamedFiles(targetNode, file);
        if (request.bindName.empty()) {
            pending.bindName = request.parts[0];
            // 无别名点分导入绑定根名到根节点(旧语义 full=parts[0]): 多条 std.x 导入共用
            // 同一 'std' 绑定不冲突, unimport std.x 的行走也从根节点起步。
            pending.binding = {true, false, -1, named_.lookup({request.parts[0]})};
        } else {
            pending.bindName = request.bindName;
            pending.binding = {true, false, -1, targetNode};
        }
        pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
        if (pending.deps.empty()) {
            finishImport(file, pending, request.location);
            return true;
        }
        depCanon = pending.deps.front();
        depLocation = request.location;
        return false;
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
