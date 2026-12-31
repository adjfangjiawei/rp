// 模块图（环检测专用）：节点/边整型建图（recordImportEdges 在 finishImport 时记边）、
// resolve 末尾按模块图检环并报告全名路径（checkImportCycles）。节点文本只在节点表存一份。
#include "ModuleInternal.h"

namespace rp::modules {

    int System::graphModuleNode(const std::string& full) {
        const auto it = graphModuleIds.find(full);
        if (it != graphModuleIds.end()) return it->second;
        const int id = (int)graphNodes.size();
        graphModuleIds.emplace(full, id);
        graphNodes.push_back({true, full});
        return id;
    }

    int System::graphFileNode(const std::filesystem::path& path) {
        const auto it = graphFileIds.find(path);
        if (it != graphFileIds.end()) return it->second;
        const int id = (int)graphNodes.size();
        graphFileIds.emplace(path, id);
        graphNodes.push_back({false, path.string()});
        return id;
    }

    int System::graphFileNodeMemo(const std::filesystem::path& path) {
        if (graphMemoFromNode >= 0 && graphMemoFromPath == path) return graphMemoFromNode;
        graphMemoFromNode = graphFileNode(path);
        graphMemoFromPath = path;
        return graphMemoFromNode;
    }

    int System::graphFileNodeMemoAt(const std::filesystem::path& path) {
        if (graphMemoAtNode >= 0 && graphMemoAtPath == path) return graphMemoAtNode;
        graphMemoAtNode = graphFileNode(path);
        graphMemoAtPath = path;
        return graphMemoAtNode;
    }

    int System::graphModuleNodeMemo(const std::string& full) {
        if (graphMemoSegmentNode >= 0 && graphMemoSegment == full) return graphMemoSegmentNode;
        graphMemoSegmentNode = graphModuleNode(full);
        graphMemoSegment = full;
        return graphMemoSegmentNode;
    }

    void System::recordImportEdges(const std::filesystem::path& importerPath, const ImportPending& pending, const Location& location) {
        // 节点键与绑定键同一粒度：段落内导入的导入者是段落全名，文件顶层导入的导入者是文件节点；
        // 文件被导入即整文件求值（其全部段落动作都会执行），故另有 文件->根模块 的包含边，
        // 子段落的进出则由各段落自身的导入语句边连接。环的判定见 checkImportCycles。
        const int from = pending.segment.empty() ? graphFileNodeMemo(importerPath) : graphModuleNodeMemo(pending.segment);
        const int atFile = graphFileNodeMemoAt(std::filesystem::path(location.file));
        if (!pending.targetName.empty()) {
            // 目标全名单条备忘：同文件连续导入同一目标免长全名哈希（节点只增不删，备忘恒有效）
            int targetNode;
            if (graphMemoTargetNode >= 0 && graphMemoTargetName == pending.targetName) {
                targetNode = graphMemoTargetNode;
            } else {
                targetNode = graphModuleNode(pending.targetName);
                graphMemoTargetName = pending.targetName;
                graphMemoTargetNode = targetNode;
            }
            importEdges.push_back({from, targetNode, atFile, location.line, location.col});
        }
        for (const std::filesystem::path& dep : pending.deps) {
            // 依赖文件单条备忘：同文件连续导入同一依赖免长路径哈希
            int depNode;
            if (graphMemoDepNode >= 0 && graphMemoDepPath == dep) {
                depNode = graphMemoDepNode;
            } else {
                depNode = graphFileNode(dep);
                graphMemoDepPath = dep;
                graphMemoDepNode = depNode;
            }
            importEdges.push_back({from, depNode, atFile, location.line, location.col});
            const auto it = resolvedFiles.find(dep);
            if (it == resolvedFiles.end()) continue;
            for (const DeclaredModule& decl : it->second.parsed.declared) {
                if (decl.parent >= 0) continue;  // 只记根模块（其全名即段名）；子段落节点由段落导入边连接
                const int rootNode = graphModuleNodeMemo(decl.segment);
                importEdges.push_back({from, rootNode, atFile, location.line, location.col});
                importEdges.push_back({depNode, rootNode, depNode, decl.line, decl.col});
            }
        }
    }

    void System::checkImportCycles() {
        if (importEdges.empty()) return;
        // 节点定序：文件节点在前、模块节点在后，各按文本升序（与旧字符串键序一致，首个环报告确定）；
        // 边去重走 (rankFrom,rankTo,边序) 整数键排序，每对只留首边（位置取最早记录）。
        const size_t n = graphNodes.size();
        std::vector<int> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const GraphNode& ga = graphNodes[(size_t)a];
            const GraphNode& gb = graphNodes[(size_t)b];
            return ga.module != gb.module ? !ga.module : ga.text < gb.text;
        });
        std::vector<int> rankv(n);
        for (size_t i = 0; i < n; ++i) rankv[(size_t)order[i]] = (int)i;
        struct EdgeOrder {
            uint64_t key;
            uint32_t idx;
        };
        std::vector<EdgeOrder> eo;
        eo.reserve(importEdges.size());
        for (size_t i = 0; i < importEdges.size(); ++i) {
            const ImportEdge& e = importEdges[i];
            eo.push_back({((uint64_t)(uint32_t)rankv[(size_t)e.from] << 32) | (uint32_t)rankv[(size_t)e.to], (uint32_t)i});
        }
        std::sort(eo.begin(), eo.end(), [](const EdgeOrder& a, const EdgeOrder& b) {
            return a.key != b.key ? a.key < b.key : a.idx < b.idx;
        });
        std::vector<std::vector<size_t>> adj(n);  // 按 rank 的邻接：去重后边下标，目标 rank 天然有序
        for (size_t i = 0; i < eo.size(); ++i) {
            if (i && eo[i].key == eo[i - 1].key) continue;
            adj[(size_t)(eo[i].key >> 32)].push_back(eo[i].idx);
        }
        const auto display = [&](int rank) {
            const GraphNode& g = graphNodes[(size_t)order[(size_t)rank]];
            return g.module ? g.text : std::filesystem::path(g.text).stem().string();
        };
        std::vector<char> color(n, 0);  // 0 白 1 灰 2 黑
        struct DfsFrame {
            int node;
            size_t next;
        };
        std::vector<DfsFrame> stack;
        std::vector<int> path;  // 灰节点路径，与 stack 同步
        for (size_t start = 0; start < n; ++start) {
            if (color[start]) continue;
            color[start] = 1;
            stack.push_back({(int)start, 0});
            path.push_back((int)start);
            while (!stack.empty()) {
                DfsFrame& fr = stack.back();
                if (fr.next >= adj[(size_t)fr.node].size()) {
                    color[(size_t)fr.node] = 2;
                    stack.pop_back();
                    path.pop_back();
                    continue;
                }
                const size_t edgeIdx = adj[(size_t)fr.node][fr.next++];
                const int targetRank = rankv[(size_t)importEdges[edgeIdx].to];
                if (color[(size_t)targetRank] == 1) {
                    std::string cycle;
                    const auto begin = std::find(path.begin(), path.end(), targetRank);
                    for (auto it = begin; it != path.end(); ++it) {
                        if (it != begin) cycle += " -> ";
                        cycle += display(*it);
                    }
                    cycle += " -> " + display(targetRank);
                    const ImportEdge& e = importEdges[edgeIdx];
                    throw Error(Location{graphNodes[(size_t)e.atFile].text, e.line, e.col},
                                "模块互相导入，循环路径: " + cycle);
                }
                if (!color[(size_t)targetRank]) {
                    color[(size_t)targetRank] = 1;
                    stack.push_back({targetRank, 0});
                    path.push_back(targetRank);
                }
            }
        }
    }

}  // namespace rp::modules
