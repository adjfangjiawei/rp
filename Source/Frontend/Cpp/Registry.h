#pragma once

#include <cstring>
#include <memory>

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Diag.h"

// 命名模块登记表与单文件声明记录：
// - NamedRegistry（驻留 interning）是全局登记表：节点以 (父下标, 段名视图) 身份存放，
//   子边平表 + 段名竞技场池，总占用 O(总段长)（见类内注释）；只登记模块名层级、
//   导出标志与声明文件——函数记录按文件存于 ParsedFile（#18），不在本表登记成员。
// - DeclaredModule/DeclaredChild 是单文件内 module 声明的记录（进接口与内容键）。
namespace rp::modules {

    // 一个命名模块（可以由多个文件各写一段 module 声明合起来）
    struct NamedChild {
        bool exported = false;
        Location declaration;             // 首次声明位置（冲突/私有诊断用）；未声明时 file 为空
        int childIndex = -1;              // 全局登记节点下标；-1 表示仅声明过导出标志尚无节点
    };

    struct NamedModule {
        // 子边统一存于 NamedRegistry.edges 平表（(父,段名) -> NamedChild），本结构只留声明文件列表
        std::vector<std::filesystem::path> files;  // 在哪些文件里声明了本（命名）模块（插入序, addFile 去重追加）
                                                                                            // 旧 std::set 每登记一对(节点,文件)分配一个红黑节点且使 collectNamedFiles
                                                                                            // 每次按迭代器逐节点遍历; 向量追加便宜且收集可按游标增量进行
        int declLine = 1;
        int declCol = 1;
    };

    // 命名模块登记表（驻留 interning）：节点以"(父下标, 段名)"身份存放，深嵌套时
    // 总占用 O(总段长)，不再以全名为键存 O(深度^2) 字节；全名只在确实需要输出/诊断
    // 时由父链现拼（深度 d 拼一次 O(d)，确有输出处才付）。
    struct NamedRegistry {
        std::vector<NamedModule> nodes;          // 下标即节点身份；0 号为空根（段名空、files 空）
        std::vector<std::string_view> segments;  // 每节点段名视图（指向竞技场池，根为空视图）
        std::vector<int> parents;                // 每节点父下标（根为 -1）
        // 子边唯一存于 edges 平表：(父下标, 段名视图) -> NamedChild（存在/导出/位置/子节点下标三合一）。
        // 旧实现每节点一棵 std::map（每边一红黑节点 + 一份键拷贝），深嵌套/宽模块下内存与分配
        // 成倍于节点本身；平表后每边只剩一哈希项 + NamedChild，段名视图指向竞技场池。
        struct ChildKey {
            int parent;
            std::string_view name;
            bool operator==(const ChildKey&) const = default;
        };
        struct ChildKeyHash {
            size_t operator()(const ChildKey& k) const {
                const size_t h = std::hash<std::string_view>{}(k.name);
                return h ^ (std::hash<int>{}(k.parent) + 0x9e3779b9u + (h << 6) + (h >> 2));
            }
        };
        std::unordered_map<ChildKey, NamedChild, ChildKeyHash> edges;
        // 段名池：分块竞技场，块堆地址稳定故视图永不失效（旧 deque 每名一节点分配）；
        // 单名超块时整块按名长开。不再全局去重：占用以全部边段名总长为界（不超过输入量级），
        // 而去重表的查表/插入成本在每名一入时高于竞技场追加本身。
        static constexpr size_t kNameChunkSize = 1 << 16;
        std::vector<std::unique_ptr<char[]>> nameChunks;
        size_t nameChunkUsed = 0;
        size_t nameChunkCap = 0;
        // 本次加载期间新建/补全的边键轨迹（loadParsed 起始清空）：注册回滚按此精确摘边（见 System::loadParsed）
        std::vector<ChildKey> loadTrail;
        size_t generation = 0;  // 登记表变更计数（建节点/加文件/回滚递增）：点分重复导入短路缓存的失效判据
        // 占位条目(childIndex>=0 但 declaration 尚未落盘)表示"节点已建、导出标志未合并",
        // 合并冲突判断以 declaration 是否已落盘为准(见 mergeChildModule), 与旧 try_emplace 语义等价。

        NamedRegistry() { reset(); }
        void reset() {
            nodes.clear(); segments.clear(); parents.clear();
            edges.clear(); nameChunks.clear(); nameChunkUsed = 0; nameChunkCap = 0; loadTrail.clear(); generation = 0;
            nodes.emplace_back(); segments.emplace_back(); parents.push_back(-1);
        }
        // 段名入池：竞技场顺序追加，返回稳定视图
        std::string_view internName(const std::string& segment) {
            if (nameChunks.empty() || segment.size() > nameChunkCap - nameChunkUsed) {
                const size_t cap = segment.size() > kNameChunkSize ? segment.size() : kNameChunkSize;
                nameChunks.push_back(std::make_unique<char[]>(cap));
                nameChunkCap = cap;
                nameChunkUsed = 0;
            }
            char* dst = nameChunks.back().get() + nameChunkUsed;
            std::memcpy(dst, segment.data(), segment.size());
            nameChunkUsed += segment.size();
            return {dst, segment.size()};
        }
        // 取/建（父, 段名）节点；created 非空时回填是否新建，edgeOut 非空时回带边记录
        // （调用方免对同键二次查找；unordered_map 元素引用跨扩容稳定）。已有占位边则原地补下标保其余字段。
        int intern(int parent, const std::string& segment, bool* created = nullptr, NamedChild** edgeOut = nullptr) {
            // 先入池拿稳定视图再单次 try_emplace（旧 find+emplace 对同键哈希两遍）；
            // 命中完成边时池中多落一份未被引用过的名字节（以总调用名长为界），换一次哈希探查。
            const std::string_view pooled = internName(segment);
            auto [it, inserted] = edges.try_emplace(ChildKey{parent, pooled}, NamedChild{});
            if (!inserted && it->second.childIndex >= 0) {
                if (edgeOut) *edgeOut = &it->second;
                if (created) *created = false;
                return it->second.childIndex;
            }
            const int idx = (int)segments.size();
            segments.push_back(pooled);
            parents.push_back(parent);
            nodes.emplace_back();
            ++generation;
            loadTrail.push_back(it->first);
            it->second.childIndex = idx;
            if (edgeOut) *edgeOut = &it->second;
            if (created) *created = true;
            return idx;
        }
        // 取/建（父, 段名）边记录（旧 children[name] 语义：缺则建默认记录）
        NamedChild& childSlot(int parent, const std::string& segment) {
            const std::string_view pooled = internName(segment);
            auto [it, inserted] = edges.try_emplace(ChildKey{parent, pooled}, NamedChild{});
            if (inserted) loadTrail.push_back(it->first);
            return it->second;
        }
        // 只查边，缺失返回 nullptr（校验/收集/回滚用）
        const NamedChild* childEdge(int parent, std::string_view segment) const {
            const auto it = edges.find(ChildKey{parent, segment});
            return it == edges.end() ? nullptr : &it->second;
        }
        bool eraseChild(int parent, std::string_view segment) { return edges.erase(ChildKey{parent, segment}) > 0; }
        // 一次加载开始：轨迹清空（注册只发生在 loadParsed 同步窗口内，无嵌套）
        void beginLoad() { loadTrail.clear(); }
        const std::vector<ChildKey>& loadEdges() const { return loadTrail; }
        // 按段序列从根行走；任一层缺失(或仅有导出标志尚无节点)返回 -1
        int lookup(const std::vector<std::string>& parts) const {
            int cur = 0;
            for (const std::string& part : parts) {
                const NamedChild* edge = childEdge(cur, part);
                if (!edge || edge->childIndex < 0) return -1;
                cur = edge->childIndex;
            }
            return cur;
        }
        // 沿父链现拼全名（单次 O(全长)：诊断/输出/表键处）
        std::string fullName(int index) const {
            // 先收段链再正向拼接：单次 O(总段长)（旧实现逐段前置插入为 O(深度×全长)，深链时为三次方字节搬运）。
            // 预留总长：免逐段 append 的几何扩容拷贝（扫描输出对每节点各拼一次全名时为可见常数）。
            std::vector<std::string_view> chain;
            size_t total = 0;
            for (int cur = index; cur > 0; cur = parents[(size_t)cur]) {
                chain.push_back(segments[(size_t)cur]);
                total += segments[(size_t)cur].size() + 1;
            }
            std::string name;
            name.reserve(total);
            for (size_t i = chain.size(); i-- > 0; ) {
                if (i + 1 < chain.size()) name += '.';
                name += chain[i];
            }
            return name;
        }
        // 登记声明文件: 同文件在一次加载中可重复登记同一节点(module 可在本文件内重开),
        // 加载是单线程连续事件(同一文件的登记集不会与其他文件交错), 故重复登记必落在
        // 向量尾部, 只需比尾元素即去重, 免线性扫描(同根数万文件时全表扫描为 O(N^2) 比较)。
        // 跨加载重复登记不可能: 文件成功加载后 resolvedFiles 守卫不再进入, 失败回滚已摘除。
        void addFile(int index, const std::filesystem::path& file) {
            std::vector<std::filesystem::path>& files = nodes[(size_t)index].files;
            if (!files.empty() && files.back() == file) return;
            files.push_back(file);
            ++generation;
        }
        size_t size() const { return nodes.size(); }
        // 解析前按 token 量级预留节点/边容量：免向量倍增拷贝整表与哈希表反复扩桶
        //（容量对输出不可见；多次调用按增量追加的语义，总预留以实际声明量级为界）
        void reserveForAdditional(size_t count) {
            nodes.reserve(nodes.size() + count);
            segments.reserve(segments.size() + count);
            parents.reserve(parents.size() + count);
            edges.reserve(edges.size() + count);
        }
        bool emptyNode(int index) const { return nodes[(size_t)index].files.empty(); }
        bool count(int index) const { return index >= 0 && (size_t)index < nodes.size(); }
        NamedModule& operator[](int index) { return nodes[(size_t)index]; }
        const NamedModule& operator[](int index) const { return nodes[(size_t)index]; }
        // 兼容旧接口：按全名取节点指针（仅当确需全名时）；找不到返回 nullptr
        const NamedModule* findByFull(const std::string& full, int* index = nullptr) const {
            const std::vector<std::string> parts = splitDottedText(full);
            const int idx = lookup(parts);
            if (idx < 0) return nullptr;
            if (index) *index = idx;
            return &nodes[(size_t)idx];
        }
        static std::vector<std::string> splitDottedText(const std::string& dotted) {
            std::vector<std::string> out;
            size_t start = 0;
            while (start <= dotted.size()) {
                const size_t dot = dotted.find('.', start);
                if (dot == std::string::npos) { out.push_back(dotted.substr(start)); break; }
                out.push_back(dotted.substr(start, dot - start));
                start = dot + 1;
            }
            return out;
        }
    };

    // 把一次子模块声明合并进父模块：同一子模块在多文件以不同导出标志声明时在合并点报错，
    // 不再按“或”静默合并。declaration 为本次声明位置。（System 的 friend，见 System.h 类内声明；
    // 定义在 Registry.cpp，加载路径（loadParsed）调用。）
    class System;
    void mergeChildModule(System& system, int parentNode, const std::string& childName, bool exported, const Location& declaration);

    // 单个文件内的一次子模块声明记录（进接口与内容键，与全局合并结果分离，避免加载顺序污染）
    struct DeclaredChild {
        std::string name;       // 子段名（旧 map 键；解析收尾后同父的子项按段名排序，与旧 map 迭代序一致）
        bool exported = false;  // 全名 = 父模块全名 + "." + 子名，不再重复存（进接口/内容键时按此拼）
        int line = 1;
        int col = 1;
        std::size_t declaredIndex = 0;  // 该子模块记录在 ParsedFile::declared 中的下标（解析期维护，不进接口）
        int nextSibling = -1;           // 同父子项在 ParsedFile::childArena 中的下一兄弟下标（-1=链尾；解析期挂链、收尾排序后按段名序）
    };

    // 单个文件内对一个命名模块的声明记录：只存本段名与父记录下标，全名需要时沿父链临时拼
    // （深嵌套下存全名副本会叠加成 O(深度^2) 内存）。
    struct DeclaredModule {
        std::string segment;
        int parent = -1;  // 父记录在 declared 中的下标，-1 为顶层
        int line = 1;
        int col = 1;
        // 子项存 ParsedFile::childArena 竞技场（头/尾/计数挂链），不再每模块一个 vector：
        // 深嵌套下每模块至多一两个子项、每向量一次堆分配（百万级模块时分配次数与碎片显著），
        // 竞技场单次增长、解析期按插入序挂链、收尾按段名排序重挂链，迭代序与旧向量逐字一致。
        int childHead = -1;
        int childTail = -1;
        int childCount = 0;
        // priority 是每块实例的属性（第 4 篇 §4.6：同段不同块可带不同 priority），
        // 不存这里——存 ParsedFile::blockPrios（块实例号 -> 浮点值）。
    };

    // 声明子项链视图：沿 nextSibling 迭代（收尾排序后段名升序，与旧向量序一致）
    struct DeclaredChildren {
        const DeclaredChild* arena = nullptr;
        int head = -1;
        struct Iterator {
            const DeclaredChild* arena;
            int idx;
            const DeclaredChild& operator*() const { return arena[idx]; }
            Iterator& operator++() { idx = arena[idx].nextSibling; return *this; }
            bool operator!=(const Iterator& other) const { return idx != other.idx; }
        };
        Iterator begin() const { return {arena, head}; }
        Iterator end() const { return {arena, -1}; }
        bool empty() const { return head < 0; }
    };

}  // namespace rp::modules
