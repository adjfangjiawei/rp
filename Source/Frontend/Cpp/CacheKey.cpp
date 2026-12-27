// 缓存键与链接顺序：单文件本地内容哈希、文件图 SCC 凝聚整体算键（cacheKey/computeAllKeys，
// 单例 SCC 沿用旧递归公式、键值不变）、链接逆后序（linkOrder）、直接依赖的路径出口转换，
// 以及配置摘要/缓存目录自由函数。键维度（opt/target）经 configureKeyDimensions 注入。
#include "ModuleInternal.h"

namespace rp::modules {

    uint64_t localContentHash(const ParsedFile& parsed) {
        uint64_t hash = fnvMix(fnvMix(fnvMix(14695981039346656037ULL, "stem="), parsed.stem), "\n");
        std::vector<uint64_t> fullHash(parsed.declared.size(), 14695981039346656037ULL);
        std::string number;  // 数字串复用缓冲，免逐条分配（喂入字节序列不变）
        for (size_t di = 0; di < parsed.declared.size(); ++di) {
            const DeclaredModule& decl = parsed.declared[di];
            uint64_t fh = decl.parent >= 0 && (size_t)decl.parent < di ? fullHash[(size_t)decl.parent] : 14695981039346656037ULL;
            if (decl.parent >= 0) fh = fnvMix(fh, ".");
            fh = fnvMix(fh, decl.segment);
            fullHash[di] = fh;
            uint64_t rec = fnvMix(fh, " ");
            number.clear(); appendUint(number, (uint64_t)decl.line); rec = fnvMix(rec, number);
            rec = fnvMix(rec, ":");
            number.clear(); appendUint(number, (uint64_t)decl.col); rec = fnvMix(rec, number);
            for (const DeclaredChild& child : parsed.childrenOf(decl)) {
                rec = fnvMix(rec, " ");
                rec = fnvMix(rec, child.name);
                rec = fnvMix(rec, child.exported ? ":1:" : ":0:");
                number.clear(); appendUint(number, (uint64_t)child.line); rec = fnvMix(rec, number);
                rec = fnvMix(rec, ":");
                number.clear(); appendUint(number, (uint64_t)child.col); rec = fnvMix(rec, number);
            }
            if (decl.priority >= 0) {  // v10：显式优先级进内容键（无 priority 文件键值与 v9 期逐字一致）
                rec = fnvMix(rec, " priority=");
                number.clear(); appendUint(number, (uint64_t)decl.priority); rec = fnvMix(rec, number);
            }
            hash = fnvMix(hash, fnvHex(rec));
        }
        // 逐片喂哈希（字节序列与旧拼整串一致，键值不变；免每条边一次大字符串分配）
        auto mixParts = [&](uint64_t h, const std::vector<std::string>& parts) {
            for (size_t i = 0; i < parts.size(); ++i) {
                if (i) h = fnvMix(h, ".");
                h = fnvMix(h, parts[i]);
            }
            return h;
        };
        for (const Action& action : parsed.actions) {
            if (action.isImport) {
                hash = fnvMix(hash, "import ");
                hash = fnvMix(hash, action.bindName);
                hash = fnvMix(hash, " ");
                hash = mixParts(hash, action.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.path);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            } else {
                hash = fnvMix(hash, "unimport ");
                hash = mixParts(hash, action.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            }
        }
        // 无参函数/调用记录进本地哈希（#18 F5）：记录变化即键变（源文本之外的接口命中路径同样覆盖）
        for (const FunctionDecl& fn : parsed.functions) {
            hash = fnvMix(hash, "function ");
            hash = fnvMix(hash, fn.name);
            hash = fnvMix(hash, " ");
            hash = fnvMix(hash, fn.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(fn.parentFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, fn.exported ? ":1:" : ":0:");
            number.clear(); appendUint(number, (uint64_t)fn.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)fn.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        for (const CallSite& call : parsed.calls) {
            hash = fnvMix(hash, "call ");
            hash = fnvMix(hash, call.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(call.enclosingFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, call.paren ? ":1:" : ":0:");
            hash = fnvMix(hash, joinParts(call.parts, call.parts.size()));
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)call.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)call.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }


    // ---------------- System ----------------

    std::vector<std::filesystem::path> System::linkOrder() const {
        // 块 priority 的跨文件面：命令行根文件按文件内最小显式优先级稳定重排（数字小者先、
        // 未指定者最后）后再做逆后序遍历；无任何 priority 时相对序与旧版逐项一致。
        std::vector<std::filesystem::path> roots = argumentFiles;
        {
            std::vector<int> keys;
            keys.reserve(roots.size());
            bool anyPriority = false;
            for (const std::filesystem::path& root : roots) {
                int best = INT_MAX;
                const auto it = resolvedFiles.find(root);
                if (it != resolvedFiles.end()) {
                    for (const DeclaredModule& decl : it->second.parsed.declared) {
                        if (decl.priority >= 0 && decl.priority < best) best = decl.priority;
                    }
                }
                if (best != INT_MAX) anyPriority = true;
                keys.push_back(best);
            }
            if (anyPriority) {
                std::vector<size_t> idx(roots.size());
                for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
                std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return keys[a] < keys[b]; });
                std::vector<std::filesystem::path> sorted;
                sorted.reserve(roots.size());
                for (const size_t i : idx) sorted.push_back(roots[i]);
                roots = std::move(sorted);
            }
        }
        std::vector<std::filesystem::path> order;
        std::unordered_set<std::filesystem::path> visited;
        // 显式栈迭代 DFS: 帧存路径与已遍历依赖下标, 进入时标记 visited(同递归版),
        // 依赖按 directDeps 原序逐个下钻, 帧耗尽后才输出路径 —— 逆后序与递归版逐项一致,
        // 但不再受调用栈深度限制(导入链十万层)。
        struct Frame {
            std::filesystem::path path;
            size_t next = 0;
        };
        std::vector<Frame> stack;
        for (const std::filesystem::path& argument : roots) {
            if (!visited.insert(argument).second) continue;
            stack.push_back(Frame{argument, 0});
            while (!stack.empty()) {
                Frame& frame = stack.back();
                const auto it = resolvedFiles.find(frame.path);
                const size_t depCount = it == resolvedFiles.end() ? 0 : it->second.parsed.directDeps.size();
                if (frame.next < depCount) {
                    const std::filesystem::path& dep = filePaths_[(size_t)it->second.parsed.directDeps[frame.next++]];
                    if (visited.insert(dep).second) stack.push_back(Frame{dep, 0});
                    continue;
                }
                order.push_back(frame.path);
                stack.pop_back();
            }
        }
        return order;
    }

    const ResolvedFile& System::file(const std::filesystem::path& canonicalPath) const { return resolvedFiles.at(canonicalPath); }

    std::vector<std::filesystem::path> System::directDepPaths(const std::filesystem::path& canonicalPath) const {
        const std::vector<int>& ids = resolvedFiles.at(canonicalPath).parsed.directDeps;
        std::vector<std::filesystem::path> deps;
        deps.reserve(ids.size());
        for (const int id : ids) deps.push_back(filePaths_[(size_t)id]);
        return deps;
    }

    std::vector<std::filesystem::path> System::sortedDirectDepPaths(const std::filesystem::path& canonicalPath) const {
        std::vector<std::filesystem::path> deps = directDepPaths(canonicalPath);
        std::sort(deps.begin(), deps.end());  // path 比较即原生字符串序, 与旧 a.string()<b.string() 同序(键值不变)
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        return deps;
    }

    void System::configureKeyDimensions(int optLevel, const std::string& target) {
        keyOptLevel() = optLevel < 0 ? 0 : optLevel > 3 ? 3 : optLevel;
        keyTarget() = target;
    }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto it = keys.find(canonicalPath);
        if (it != keys.end()) return it->second;
        computeAllKeys();
        return keys.at(canonicalPath);
    }

    void System::computeAllKeys() {
        if (keysReady) return;
        keysReady = true;
        // 文件级依赖图的键：模块图无环时文件图仍可环（同一文件的多个模块段落经第三方文件互指），
        // 旧递归在文件环上无定义。按 SCC 凝聚算键：单例 SCC（无自环）逐字沿用旧递归公式
        // （本地哈希顺次混入排序去重依赖的键），既有键值不变；多节点/自环 SCC 用凝聚键——
        // 成员本地哈希按路径序、外部依赖 SCC 键按序混入，结果与计算入口无关；
        // 成员文件键再混入自身本地哈希，同 SCC 内各文件互不相同。
        // 节点按路径排序序编号，下标序即路径序；邻接与归属全用整型下标（与旧路径版逐项对应）。
        const size_t n = resolvedFiles.size();
        std::vector<std::filesystem::path> nodes;
        nodes.reserve(n);
        for (const auto& entry : resolvedFiles) nodes.push_back(entry.first);
        std::sort(nodes.begin(), nodes.end());
        // 文件号 -> 路径序排位（nodes 按路径排序，下标即路径序）：边存文件号，排位直查数组，
        // 免旧 path->rank 哈希表（每文件一份 path 键副本 + 每边一次路径哈希）
        std::vector<int> rankOfFileId(filePaths_.size(), -1);
        for (size_t i = 0; i < n; ++i) rankOfFileId[(size_t)resolvedFiles.at(nodes[i]).parsed.fileId] = (int)i;
        std::vector<std::vector<int>> depsOf(n);
        std::vector<std::vector<int>> radj(n);
        std::vector<uint64_t> locals(n);
        for (size_t i = 0; i < n; ++i) {
            const ParsedFile& parsed = resolvedFiles.at(nodes[i]).parsed;
            locals[i] = localContentHash(parsed);
            // 先转路径序排位再排普通 int（免比较器逐次间接寻址，行为与旧 fileId 排序逐项一致）
            std::vector<int> depRanks;
            depRanks.reserve(parsed.directDeps.size());
            for (const int depId : parsed.directDeps) {
                const int rank = rankOfFileId[(size_t)depId];
                if (rank < 0) continue;  // 依赖必在已加载集中，旧实现此处必然命中
                depRanks.push_back(rank);
            }
            std::sort(depRanks.begin(), depRanks.end());
            depRanks.erase(std::unique(depRanks.begin(), depRanks.end()), depRanks.end());
            for (const int rank : depRanks) {
                depsOf[i].push_back(rank);
                radj[(size_t)rank].push_back((int)i);
            }
        }
        // Kosaraju 第一遍：迭代 DFS 算完成序（起点与邻接均按路径序，结果确定）
        std::vector<int> finishOrder;
        finishOrder.reserve(n);
        std::vector<char> visited(n, 0);
        struct DfsFrame {
            int node;
            size_t next;
        };
        for (size_t start = 0; start < n; ++start) {
            if (visited[start]) continue;
            visited[start] = 1;
            std::vector<DfsFrame> stack;
            stack.push_back({(int)start, 0});
            while (!stack.empty()) {
                DfsFrame& fr = stack.back();
                const std::vector<int>& deps = depsOf[(size_t)fr.node];
                if (fr.next < deps.size()) {
                    const int dep = deps[fr.next++];
                    if (!visited[(size_t)dep]) {
                        visited[(size_t)dep] = 1;
                        stack.push_back({dep, 0});
                    }
                    continue;
                }
                finishOrder.push_back(fr.node);
                stack.pop_back();
            }
        }
        // Kosaraju 第二遍：逆图按完成序逆序遍历得各 SCC（成员按路径序即下标序）
        std::vector<int> compOf(n, -1);
        std::vector<std::vector<int>> comps;
        for (size_t oi = finishOrder.size(); oi-- > 0;) {
            const int start = finishOrder[oi];
            if (compOf[(size_t)start] >= 0) continue;
            const int cid = (int)comps.size();
            std::vector<int> members;
            std::vector<int> stack{start};
            compOf[(size_t)start] = cid;
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                members.push_back(cur);
                for (const int pre : radj[(size_t)cur]) {
                    if (compOf[(size_t)pre] < 0) {
                        compOf[(size_t)pre] = cid;
                        stack.push_back(pre);
                    }
                }
            }
            std::sort(members.begin(), members.end());
            comps.push_back(std::move(members));
        }
        // 凝聚图邻接：每个 SCC 的外部依赖 SCC（去重，按最小成员路径排序保证遍历确定）
        std::vector<std::vector<int>> compDeps(comps.size());
        for (size_t c = 0; c < comps.size(); ++c) {
            std::vector<int> deps;
            for (const int member : comps[c]) {
                for (const int dep : depsOf[(size_t)member]) {
                    const int dc = compOf[(size_t)dep];
                    if (dc != (int)c) deps.push_back(dc);
                }
            }
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            std::sort(deps.begin(), deps.end(), [&](int a, int b) {
                return nodes[(size_t)comps[(size_t)a].front()] < nodes[(size_t)comps[(size_t)b].front()];
            });
            compDeps[c] = std::move(deps);
        }
        // 凝聚图后序算键：依赖 SCC 先于本 SCC（配置哈希只算一次，值与旧实现逐次调用一致）
        const std::string cfg = configHashHexImpl();
        std::vector<std::string> compKey(comps.size());
        std::vector<char> compDone(comps.size(), 0);
        const auto finishComp = [&](int c) {
            const std::vector<int>& members = comps[(size_t)c];
            bool cyclic = members.size() > 1;
            if (!cyclic) {
                const int self = members[0];
                for (const int dep : depsOf[(size_t)self]) {
                    if (dep == self) cyclic = true;  // 自环
                }
            }
            if (!cyclic) {
                // 旧递归公式逐字复刻：本地哈希顺次混入排序去重依赖的键（成员以文件为单位时键即 SCC 键）
                const int f = members[0];
                uint64_t hash = locals[(size_t)f];
                for (const int dep : depsOf[(size_t)f]) hash = fnvMix(hash, keys.at(nodes[(size_t)dep]));
                const std::string key = fnvHex(fnvMix(14695981039346656037ULL, cfg + ":" + fnvHex(hash)));
                keys[nodes[(size_t)f]] = key;
                compKey[(size_t)c] = key;
                return;
            }
            uint64_t h = fnvMix(14695981039346656037ULL, "rp-file-scc-cycle");
            for (const int member : members) h = fnvMix(h, fnvHex(locals[(size_t)member]));
            std::vector<std::string> depKeys;
            for (const int dc : compDeps[(size_t)c]) depKeys.push_back(compKey[(size_t)dc]);
            std::sort(depKeys.begin(), depKeys.end());
            for (const std::string& k : depKeys) h = fnvMix(h, k);
            const std::string ck = fnvHex(fnvMix(14695981039346656037ULL, cfg + ":" + fnvHex(h)));
            compKey[(size_t)c] = ck;
            for (const int member : members) {
                keys[nodes[(size_t)member]] = fnvHex(fnvMix(14695981039346656037ULL, ck + ":" + fnvHex(locals[(size_t)member])));
            }
        };
        struct CompFrame {
            int c;
            size_t next;
        };
        for (size_t start = 0; start < comps.size(); ++start) {
            if (compDone[start]) continue;
            std::vector<CompFrame> stack;
            stack.push_back({(int)start, 0});
            while (!stack.empty()) {
                CompFrame& fr = stack.back();
                if (fr.next < compDeps[(size_t)fr.c].size()) {
                    const int dc = compDeps[(size_t)fr.c][fr.next++];
                    if (!compDone[(size_t)dc]) stack.push_back({dc, 0});
                    continue;
                }
                finishComp(fr.c);
                compDone[(size_t)fr.c] = 1;
                stack.pop_back();
            }
        }
    }

    std::string configHashHex() { return configHashHexImpl(); }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
