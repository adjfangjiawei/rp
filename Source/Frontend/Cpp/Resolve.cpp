// import/unimport 求值：单段/点分/引号路径三形态的步进处理（processImportStep）、
// 命名文件收集（collectNamedFiles 增量游标）、绑定落实（finishImport）、
// 可见性链校验（validatePublicChain）与 unimport（processUnimport）。
#include "ModuleInternal.h"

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
        std::vector<int> chain;
        for (int cur = targetNode; cur > 0; cur = named_.parents[(size_t)cur]) chain.push_back(cur);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const int cur = *it;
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

    void System::finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location) {
        for (const std::filesystem::path& dep : pending.deps) {
            // deps 必为已加载文件（collectNamedFiles 已过滤 / processImportStep 已 loadParsed），
            // 按路径在已加载表取其文件号存边；未命中理论不可达（旧实现此处必命中）
            const auto depIt = resolvedFiles.find(dep);
            if (depIt != resolvedFiles.end()) file.parsed.addDirectDep(depIt->second.parsed.fileId);
        }
        const std::pair<std::string, std::string> key{pending.segment, pending.bindName};
        const Binding* existing = file.bindings.find(key);
        if (existing && !(*existing == pending.binding)) {
            throw Error(location, "'" + pending.bindName + "' 已定义");
        }
        file.bindings.insertOrAssign(key, pending.binding);
        file.removed.erase(key);
        recordImportEdges(file.parsed.path, pending, location);
        // 点分命名导入（目标全名含至少两段）完成登记：登记表代际未变时的重复导入可直接复用
        //（重复的边已在首条登记、依赖已在 directDeps 中，过程等价见 processImportStep）。
        if (pending.targetName.find('.') != std::string::npos) {
            std::string cacheKey = file.parsed.path.string();
            cacheKey += '\0'; cacheKey += pending.segment;
            cacheKey += '\0'; cacheKey += pending.bindName;
            cacheKey += '\0'; cacheKey += pending.targetName;
            dottedImportCache[cacheKey] = {pending, named_.generation};
        }
    }

    void System::indexNewFuncFiles() {
        while (funcImportIndexedFiles < filePaths_.size()) {
            const int fid = (int)funcImportIndexedFiles++;
            const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.parentFunc >= 0) continue;
                if (fn.segment.empty()) {
                    funcImportTopIndex.emplace(pf.stem + '\x1f' + fn.name, std::make_pair(fid, fi));
                } else {
                    funcImportSegIndex.emplace(fn.segment + '\x1f' + fn.name, std::make_pair(fid, fi));
                }
            }
        }
    }

    bool System::processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        pending.segment = request.segment;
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
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            int nodeIdx = -1;
            if (ensureNamedParts(request.parts, file.parsed.path, request.location, &nodeIdx)) {
                pending.binding = {true, false, -1, nodeIdx};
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
            if (cached != dottedImportCache.end() && cached->second.second == named_.generation) {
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


    // ---------------- 无参函数跨文件校验（#18 F1/F2） ----------------
    // Parser 只登记了本文件的定义与调用形态；跨文件作用域（同名模块段落合并）、
    // 调用查找链、省括号已定义前提与限定路径导出链须在全部文件加载后判（本函数）。
    // 判定结果写回 CallSite.targetFile/targetFunc；函数体内未解析到的裸名不判定。
    void System::resolveFunctions() {
        size_t totalFuncs = 0, totalCalls = 0;
        for (const auto& path : filePaths_) {
            const ParsedFile& parsed = resolvedFiles.at(path).parsed;
            totalFuncs += parsed.functions.size();
            totalCalls += parsed.calls.size();
        }
        // priority 跨文件一致性（同段跨文件合并，与导出标志冲突同口径）：同段全名显式数字
        // 必须唯一，不一致在后声明处报错。单文件内冲突已由 Parser 拒绝，这里管跨文件与接口恢复。
        {
            struct PrioPrev { int priority; Location location; };
            std::unordered_map<std::string, PrioPrev> seenPrio;
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (size_t di = 0; di < parsed.declared.size(); ++di) {
                    const DeclaredModule& decl = parsed.declared[di];
                    if (decl.priority < 0) continue;
                    std::string full = decl.segment;
                    for (int par = decl.parent; par >= 0; par = parsed.declared[(size_t)par].parent) {
                        full = parsed.declared[(size_t)par].segment + "." + full;
                    }
                    const Location here{filePaths_[(size_t)fid].string(), decl.line, decl.col};
                    const auto [it, inserted] = seenPrio.emplace(full, PrioPrev{decl.priority, here});
                    if (!inserted && it->second.priority != decl.priority) {
                        throw Error(here, "模块 '" + full + "' priority 冲突：此前为 " + std::to_string(it->second.priority) +
                                              "，在 " + describeLocation(it->second.location) + "；此处为 " +
                                              std::to_string(decl.priority) + "，不能合并");
                    }
                }
            }
        }
        if (totalFuncs == 0 && totalCalls == 0) return;

        // 同作用域同名重复定义（跨文件，段落顶层按段落全名合并判定；文件顶层按文件隔离；
        // 函数体内嵌套作用域只在本文件内，已由 Parser 在登记时拒绝）。第二定义处报错并给出两处位置。
        {
            std::unordered_map<std::string, std::pair<int, int>> seen;  // scopeKey+名 -> (fileId, funcIdx)
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                    const FunctionDecl& fn = parsed.functions[(size_t)fi];
                    if (fn.parentFunc >= 0) continue;
                    std::string key = fn.segment.empty() ? ("T\x1f" + std::to_string(fid)) : ("S\x1f" + fn.segment);
                    key += '\x1f';
                    key += fn.name;
                    const auto [it, inserted] = seen.emplace(key, std::make_pair(fid, fi));
                    if (!inserted) {
                        const FunctionDecl& prev = resolvedFiles.at(filePaths_[(size_t)it->second.first]).parsed.functions[(size_t)it->second.second];
                        throw Error(fn.location, "函数 '" + fn.name + "' 已定义（此前在 " + describeLocation(prev.location) + "）");
                    }
                }
            }
        }

        // 具名段落作用域索引：段落全名+名 -> (fileId, funcIdx)（重复已在上一步拒绝）
        std::unordered_map<std::string, std::pair<int, int>> segmentScope;
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                const FunctionDecl& fn = parsed.functions[(size_t)fi];
                if (fn.parentFunc >= 0 || fn.segment.empty()) continue;
                segmentScope.emplace(fn.segment + '\x1f' + fn.name, std::make_pair(fid, fi));
            }
        }

        // 每文件懒建索引：文件顶层名 -> 下标、(外层函数,名) -> 下标。旧实现每条裸名/
        // 文件模块限定调用都线性扫调用方（或目标方）全部函数，万级定义即平方项。
        // 键内嵌套名与顶层名首命中与线性扫描一致（同作用域重名已由 Parser/上一步拒绝）。
        struct FileFuncIndex {
            std::unordered_map<std::string, int> topByName;
            std::unordered_map<std::string, int> nestedByParentName;
        };
        std::vector<std::unique_ptr<FileFuncIndex>> fileIndexes(filePaths_.size());
        const auto fileIndex = [&](int fid) -> const FileFuncIndex& {
            std::unique_ptr<FileFuncIndex>& slot = fileIndexes[(size_t)fid];
            if (!slot) {
                slot = std::make_unique<FileFuncIndex>();
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                    const FunctionDecl& fn = parsed.functions[(size_t)fi];
                    if (fn.parentFunc >= 0) {
                        slot->nestedByParentName.emplace(std::to_string(fn.parentFunc) + '\x1f' + fn.name, fi);
                    } else if (fn.segment.empty()) {
                        slot->topByName.emplace(fn.name, fi);
                    }
                }
            }
            return *slot;
        };
        const auto findInModule = [&](const std::string& segmentKey, bool fileModule, int fileId, const std::string& name,
                                      int& outFile, int& outFunc) -> bool {
            if (!fileModule) {
                const auto it = segmentScope.find(segmentKey + '\x1f' + name);
                if (it == segmentScope.end()) return false;
                outFile = it->second.first;
                outFunc = it->second.second;
                return true;
            }
            const FileFuncIndex& idx = fileIndex(fileId);
            const auto it = idx.topByName.find(name);
            if (it == idx.topByName.end()) return false;
            outFile = fileId;
            outFunc = it->second;
            return true;
        };

        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
            const ParsedFile& callerParsed = file.parsed;
            for (CallSite& call : file.parsed.calls) {
                const std::string& fname = call.parts.back();
                int outFile = -1, outFunc = -1;
                bool viaLocal = false;
                if (call.parts.size() > 1) {
                    // ---- 限定路径调用：模块.函数()（导出链按 09.4/12 篇校验） ----
                    std::vector<std::string> mid(call.parts.begin() + 1, call.parts.end() - 1);
                    const Binding* binding = file.bindings.find({call.segment, call.parts[0]});
                    std::vector<std::string> globalParts;
                    bool isFileModule = false;
                    int fileModuleId = -1;
                    bool insideChain = false;  // 调用段落在目标模块内（同模块或其祖先段落用子模块）：免导出链
                    if (binding && binding->isFunction) {
                        throw Error(call.location, "'" + call.parts[0] + "' 是函数，不能接路径调用");
                    }
                    if (binding && binding->named) {
                        globalParts = splitDotted(named_.fullName(binding->nodeIndex));
                        globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                        if (named_.lookup(globalParts) < 0) {
                            throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + (mid.empty() ? fname : mid.back()) + "'，不能导入");
                        }
                        validatePublicChain(globalParts, call.location, call.segment);
                    } else if (binding) {
                        if (!mid.empty()) {
                            throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + mid.back() + "'，不能导入");
                        }
                        isFileModule = true;
                        fileModuleId = binding->fileId;
                    } else if (!call.segment.empty()) {
                        // 无绑定：父模块内用子模块（短路径或全名）免 import；其余须先 import
                        std::vector<std::string> asGlobal(call.parts.begin(), call.parts.end() - 1);
                        std::vector<std::string> asLocal = splitDotted(call.segment);
                        asLocal.insert(asLocal.end(), asGlobal.begin(), asGlobal.end());
                        if (named_.lookup(asLocal) >= 0) {
                            globalParts = std::move(asLocal);
                            insideChain = true;
                        } else if (named_.lookup(asGlobal) >= 0 &&
                                   (call.segment == joinParts(asGlobal, asGlobal.size()) ||
                                    (asGlobal.size() > splitDotted(call.segment).size() &&
                                     joinParts(asGlobal, splitDotted(call.segment).size()) == call.segment))) {
                            globalParts = std::move(asGlobal);
                            insideChain = true;
                        } else {
                            throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员");
                        }
                    } else {
                        throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员");
                    }
                    const std::string moduleKey = isFileModule ? std::string{} : joinParts(globalParts, globalParts.size());
                    if (!findInModule(moduleKey, isFileModule, fileModuleId, fname, outFile, outFunc)) {
                        throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有函数 '" + fname + "'");
                    }
                    const FunctionDecl& target = resolvedFiles.at(filePaths_[(size_t)outFile]).parsed.functions[(size_t)outFunc];
                    const bool sameOrAncestorModule =
                        !call.segment.empty() && !isFileModule &&
                        (moduleKey == call.segment || (moduleKey.size() > call.segment.size() &&
                                                       moduleKey.compare(0, call.segment.size(), call.segment) == 0 &&
                                                       moduleKey[call.segment.size()] == '.'));
                    if (!target.exported && !insideChain && !sameOrAncestorModule) {
                        throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有公有的函数 '" + fname +
                                                       "'（声明在 " + describeLocation(target.location) + "），不能调用");
                    }
                } else {
                    // ---- 裸名调用：内层函数作用域 -> 段落作用域 -> 本文件顶层 -> 函数导入绑定 ----
                    bool found = false;
                    const FileFuncIndex& callerIndex = fileIndex(fid);
                    for (int anc = call.enclosingFunc; anc >= 0 && !found;) {
                        const auto nit = callerIndex.nestedByParentName.find(std::to_string(anc) + '\x1f' + fname);
                        if (nit != callerIndex.nestedByParentName.end()) {
                            outFile = fid; outFunc = nit->second; found = true; viaLocal = true;
                        }
                        if (!found) anc = callerParsed.functions[(size_t)anc].parentFunc;
                    }
                    if (!found && !call.segment.empty()) {
                        const auto it = segmentScope.find(call.segment + '\x1f' + fname);
                        if (it != segmentScope.end()) {
                            outFile = it->second.first; outFunc = it->second.second; found = true; viaLocal = true;
                        }
                    }
                    if (!found) {
                        const auto tit = callerIndex.topByName.find(fname);
                        if (tit != callerIndex.topByName.end()) {
                            outFile = fid; outFunc = tit->second; found = true; viaLocal = true;
                        }
                    }
                    if (!found) {
                        if (const Binding* b = file.bindings.find({call.segment, fname}); b && b->isFunction) {
                            outFile = b->fileId; outFunc = b->funcIndex; found = true;
                        }
                    }
                    if (!found) {
                        if (call.enclosingFunc < 0) {
                            // 顶层/段落顶层只认得出的形态：无登记函数的裸名仍按骨架口径拒绝
                            throw Error(call.location, "文件里只能有 import、unimport、module、函数定义和无参函数调用");
                        }
                        continue;  // 函数体内未登记裸名不判定（第 3 条）
                    }
                    if (!call.paren && viaLocal && outFile == fid) {
                        const Location& defLoc = callerParsed.functions[(size_t)outFunc].location;
                        if (defLoc.line > call.location.line ||
                            (defLoc.line == call.location.line && defLoc.col > call.location.col)) {
                            throw Error(call.location, "函数 '" + fname + "' 还没有定义，不能省括号调用（须已在此前定义）");
                        }
                    }
                }
                call.targetFile = outFile;
                call.targetFunc = outFunc;
            }
        }
    }

}  // namespace rp::modules
