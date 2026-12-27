#pragma once

#include <cstring>
#include <memory>

#include <filesystem>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// rp 模块语法（文档第 12 节）：导入解析、可见性检查、逆依赖预编译缓存键与接口；
// 词法见 Lexer.h、语法分析见 Parser.h。本文件只实现模块系统，不处理变量、函数、
// 结构体、枚举等非 import/module 声明。
namespace rp::modules {

    struct Location {
        std::string file;
        int line = 1;
        int col = 1;
    };

    struct Error : std::runtime_error {
        Location location;
        Error(Location location, const std::string& message) : std::runtime_error(message), location(std::move(location)) {}
    };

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
            // 先收段链再正向拼接：单次 O(总段长)（旧实现逐段前置插入为 O(深度×全长)，深链时为三次方字节搬运）
            std::vector<std::string_view> chain;
            for (int cur = index; cur > 0; cur = parents[(size_t)cur]) chain.push_back(segments[(size_t)cur]);
            std::string name;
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
    // 不再按“或”静默合并。declaration 为本次声明位置。（System 的 friend，见类内声明）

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

    // 一条 import/unimport 动作：两类请求字段大半重合，合并为单份结构（旧版
    // Action 内嵌 ImportRequest+UnimportRequest 两份、每条恒定多驻一份未用请求，
    // 动作数十万级时白占数十 MB）。unimport 时 path/bindName 恒空。
    struct Action {
        bool isImport = true;
        std::vector<std::string> parts;         // 点分模块名（引号路径导入时为空）
        std::string path;                       // 引号路径（名字=import "..." / import "..."）：非空时按路径导入（相对导入者所在文件，.rp 可省略），parts 不用
        std::string bindName;                   // 别名或 = 前的名字，空则用默认名（unimport 恒空）
        std::string segment;                    // 所在模块段落路径（点分，空=文件顶层段）
        Location location;
    };

    // 解析一个 .rp 文件得到的模块文件（不写 module 时整个文件就是一个模块）
    struct ParsedFile {
        std::filesystem::path path;
        std::string stem;
        std::string source;
        std::string contentHash;                                                    // 源文本内容哈希（接口缓存定位）
        std::vector<Action> actions;                                        // import/unimport 按出现顺序
        std::vector<DeclaredModule> declared;                               // 本文件 module 声明（进入接口/内容键）
        std::vector<DeclaredChild> childArena;                              // 本文件全部声明子项竞技场（下标即链节点身份）
        int fileId = -1;                                                  // System 文件号（filePaths 下标，加载序，emplace 时赋）
        // 直接依赖存文件号而非 path 副本：每条边免一份 path 堆分配（导入边数可达十万级，
        // 每边一份 _List+长路径串分配是全流程峰值 RSS 的主要构成之一）；路径文本只在
        // System::filePaths_/resolvedFiles 键各存一份。插入序、已去重（见 addDirectDep）。
        std::vector<int> directDeps;
        // 去重索引仅大扇出时才建（int 键哈希集）；小扇出线性扫 int 向量足够且零分配。
        // collectNamedFiles 每次返回全部前缀文件, 同一文件可被同一文件的多条 import
        // 重复带入; 不去重时 directDeps 膨胀为 O(导入数*前缀文件数)
        // 并放大 cacheKey/linkOrder 的后续处理(同根 2000 实测超时)
        std::unique_ptr<std::unordered_set<int>> directDepsIndex;
        void addDirectDep(int depId) {
            static constexpr size_t kIndexThreshold = 512;
            if (directDepsIndex) {
                if (directDepsIndex->insert(depId).second) directDeps.push_back(depId);
                return;
            }
            for (const int seen : directDeps) {
                if (seen == depId) return;
            }
            directDeps.push_back(depId);
            if (directDeps.size() == kIndexThreshold) {
                directDepsIndex = std::make_unique<std::unordered_set<int>>(directDeps.begin(), directDeps.end());
            }
        }
        std::string key;                                                    // 预编译缓存键（resolve 后计算）
        DeclaredChildren childrenOf(const DeclaredModule& decl) const { return {childArena.data(), decl.childHead}; }
    };

    struct CacheIndexEntry {
        std::string content;          // 源码内容哈希（接口定位键）
        unsigned long long size = 0;
        unsigned long long mtime = 0;
    };

    // 一个目录的持久发现映射：指纹（全部 .rp 的文件名+size+mtime）与 根模块名->声明文件 列表。
    // 指纹不变时直接用映射定位候选文件，不重扫目录、不 peek 源码；指纹变化才重扫且只 peek 模块声明。
    struct DirectoryMap {
        std::string fingerprint;
        std::map<std::string, std::vector<std::filesystem::path>> roots;
        std::map<std::string, size_t> rootCursors;  // 运行时字段（不落盘）：每根名候选表中已确认加载的前缀长度，
                                                    // tryFiles 从游标续扫，免每条 import 从头 count 已加载文件（同根万文件平方项）
    };

    struct Binding {
        bool named = false;                 // false: 文件模块，true: 命名模块
        int fileId = -1;                    // 文件模块时：System 文件号（filePaths 下标）；path 全程只参与相等冲突判定，存号与存路径等价且免每绑定一份 path 堆分配
        int nodeIndex = -1;                 // 命名模块：登记表节点下标（全名仅诊断时现拼）
        bool operator==(const Binding& o) const { return named == o.named && fileId == o.fileId && nodeIndex == o.nodeIndex; }
    };

    struct BindingKeyHash {
        size_t operator()(const std::pair<std::string, std::string>& key) const {
            const size_t h1 = std::hash<std::string>{}(key.first);
            const size_t h2 = std::hash<std::string>{}(key.second);
            return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };

    // 绑定表：小规模线性向量（免每文件一 unordered_map 的桶数组与逐条节点分配——
    // 完全图下每文件数百条时节点分配与碎片是可见开销），超阈值整体迁移哈希表；
    // 绑定从不被迭代导出，两种表示对输出无差别
    struct BindingMap {
        using Key = std::pair<std::string, std::string>;
        using Map = std::unordered_map<Key, Binding, BindingKeyHash>;
        static constexpr size_t kBigThreshold = 32;
        std::vector<std::pair<Key, Binding>> small;
        std::unique_ptr<Map> big;
        const Binding* find(const Key& key) const {
            if (big) {
                const auto it = big->find(key);
                return it == big->end() ? nullptr : &it->second;
            }
            for (const auto& e : small) {
                if (e.first == key) return &e.second;
            }
            return nullptr;
        }
        void insertOrAssign(const Key& key, const Binding& value) {
            if (big) {
                (*big)[key] = value;
                return;
            }
            for (auto& e : small) {
                if (e.first == key) {
                    e.second = value;
                    return;
                }
            }
            small.emplace_back(key, value);
            if (small.size() > kBigThreshold) {
                big = std::make_unique<Map>();
                big->reserve(small.size() * 2);
                for (auto& e : small) big->emplace(std::move(e.first), std::move(e.second));
                small.clear();
                small.shrink_to_fit();
            }
        }
        void erase(const Key& key) {
            if (big) {
                big->erase(key);
                return;
            }
            for (size_t i = 0; i < small.size(); ++i) {
                if (small[i].first == key) {
                    small[i] = std::move(small.back());
                    small.pop_back();
                    return;
                }
            }
        }
        void clear() {
            small.clear();
            if (big) big->clear();
        }
    };

    // collectNamedFiles 增量游标（命名节点下标 -> 本文件已收集进 directDeps 的文件数）：
    // 条目数通常不多，线性向量免每文件一哈希表
    struct AttachedCounts {
        std::vector<std::pair<int, size_t>> entries;
        size_t& operator[](int key) {
            for (auto& e : entries) {
                if (e.first == key) return e.second;
            }
            entries.emplace_back(key, size_t{0});
            return entries.back().second;
        }
    };

    struct ResolvedFile {
        ParsedFile parsed;
        AttachedCounts attachedCounts;
        // 绑定按 (段落, 名字) 键控只在本文件有效（见 BindingMap）
        BindingMap bindings;
        std::unordered_set<std::pair<std::string, std::string>, BindingKeyHash> removed;       // 被 unimport 整体失效的 (段落, 名字)
        std::unordered_set<std::pair<std::string, std::string>, BindingKeyHash> removedPaths;  // 被 unimport 失效的 (段落, 全名)
    };

    class System {
      public:
        friend void mergeChildModule(System&, int, const std::string&, bool, const Location&);
        // M6 键维度：由 Main 在解析前注入优化级与目标三元组，进配置哈希（接口缓存目录与校验、cacheKey
        // 派生的对象名都由它决定）。真实代码生成接入前目标只影响键、不改变对象字节；未注入时为 -O1 与空目标。
        void configureKeyDimensions(int optLevel, const std::string& target);
        // 解析并登记一个命令行文件；第一个是主程序（入口），其余的与主程序一起编译；
        // 全部文件按模块名登记供任何文件 import 引用，与命令行顺序无关，不产生任何隐含绑定
        void addArgumentFile(const std::filesystem::path& path);
        // 解析全部 import/unimport（按需加载被导入的文件），做可见性链与互相导入检查
        void resolve();
        // 链接顺序：依赖在前，主程序在其依赖之后
        std::vector<std::filesystem::path> linkOrder() const;
        const ResolvedFile& file(const std::filesystem::path& canonicalPath) const;
        // fileId -> 规范路径（加载序）；directDeps 存号，出口处统一转路径
        const std::vector<std::filesystem::path>& filePaths() const { return filePaths_; }
        std::vector<std::filesystem::path> directDepPaths(const std::filesystem::path& canonicalPath) const;
        std::vector<std::filesystem::path> sortedDirectDepPaths(const std::filesystem::path& canonicalPath) const;
        const NamedRegistry& registry() const { return named_; }
        // 预编译缓存键：本文件内容 + 全部直接依赖的键，递归计算（resolve 后调用）
        std::string cacheKey(const std::filesystem::path& canonicalPath);

      private:
        std::unordered_map<std::filesystem::path, ResolvedFile> resolvedFiles;  // unordered：路径键查找走哈希，避免同根发现等路径上 O(logN) 次 path 比较（全仓库无序迭代依赖）
        std::vector<std::filesystem::path> filePaths_;  // fileId -> 规范路径（与 resolvedFiles 键同源各一份，仅每文件一份）
        NamedRegistry named_;
        std::vector<std::filesystem::path> argumentFiles;
        std::unordered_map<std::string, std::filesystem::path> loadedByStem;  // 文件名 stem -> 首次加载的文件(规范路径):
                                                                                  // 单段 import 按模块名先查已加载文件(共同编译/已导入过的), 与目录/顺序无关
        std::unordered_set<std::filesystem::path> resolving;
        std::unordered_set<std::filesystem::path> resolved;
        std::unordered_map<std::filesystem::path, std::string> keys;
        bool keysReady = false;  // cacheKey 已整体算完（computeAllKeys）
        std::map<std::string, CacheIndexEntry> interfaceIndex;
        bool interfaceIndexLoaded = false;
        bool interfaceIndexDirty = false;  // 索引条目延迟到 resolve 结束一次落盘（见 persistInterfaceIndex）
        std::map<std::filesystem::path, DirectoryMap> directoryMaps;
        bool directoryMapsLoaded = false;
        // 模块图节点与边（checkImportCycles 用）：边一律整型存（节点下标），文本只在节点表存一份——
        // 每边两份长路径字符串拷贝与排序比较在完全图下是主要开销。resolve 期处理帧只防重入，
        // 环检测与报告在 resolve 末尾按此图统一做，不再按文件帧判环。
        struct GraphNode {
            bool module;          // true: text 为模块全名；false: text 为文件路径字符串
            std::string text;
        };
        struct ImportEdge {
            int from;
            int to;
            int atFile;  // 导入语句位置的文件节点下标（仅定位用，报告时现拼 Location）
            int line;
            int col;
        };
        std::vector<GraphNode> graphNodes;
        std::unordered_map<std::string, int> graphModuleIds;
        std::unordered_map<std::filesystem::path, int> graphFileIds;
        std::vector<ImportEdge> importEdges;
        int graphModuleNode(const std::string& full);
        int graphFileNode(const std::filesystem::path& path);
        // recordImportEdges 单条缓存：同文件连续导入的来源/落点/段落节点反复命中，免长路径/长全名哈希
        std::filesystem::path graphMemoFromPath;
        int graphMemoFromNode = -1;
        std::filesystem::path graphMemoAtPath;
        int graphMemoAtNode = -1;
        std::string graphMemoSegment;
        int graphMemoSegmentNode = -1;
        int graphFileNodeMemo(const std::filesystem::path& path);
        int graphFileNodeMemoAt(const std::filesystem::path& path);
        int graphModuleNodeMemo(const std::string& full);

        std::filesystem::path canonical(const std::filesystem::path& path) const;
        ResolvedFile& loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display);
        void resolveFile(const std::filesystem::path& canonicalPath, const Location& location);
        // processImport 的可续跑步进版：单段 import 的候选文件须先 resolve 才续走，
        // 迭代解析器（resolveFile 显式栈）把待 resolve 的依赖交给子帧，子帧完成后续跑尾部。
        struct ImportPending {
            bool noop = false;  // 候选“找不到”路径：仅 resolve 后结束本条动作，不记账
            Binding binding;
            std::string bindName;
            std::string segment;                // 所在模块段落路径（点分，空=文件顶层段）
            std::string targetName;             // 命名导入的目标全名（纯文件导入为空，模块图边用）
            std::vector<std::filesystem::path> deps;
            size_t depIndex = 0;                // 续跑时下一个待 resolve 的依赖下标
        };
        // 点分命名导入完成缓存（键=文件路径\0段落\0绑定名\0目标全名，值=完成时的 pending 与登记表代际）：
        // 重复导入在代际未变时直接复用首次绑定完成（见 finishImport 存储、processImportStep 命中），
        // 代际一变（期间有新文件加载/登记）即整条失效重走全路径，保证收集/绑定结果不变。
        std::unordered_map<std::string, std::pair<ImportPending, size_t>> dottedImportCache;
        // 返回 true 表示本条 import 已完成；false 表示依赖已 loadParsed、
        // 路径与位置已写入 depCanon/depLocation，待子帧 resolve 完成后续跑。
        bool processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                               std::filesystem::path& depCanon, Location& depLocation);
        void finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location);
        // 记模块图边：导入者（段落或文件节点）-> 命名目标/各依赖文件/其根模块，及文件->根模块的包含边
        void recordImportEdges(const std::filesystem::path& importerPath, const ImportPending& pending, const Location& location);
        // resolve 末尾按模块图检环：迭代 DFS 找首个环，报告模块全名（文件节点以 stem 显示）
        void checkImportCycles();
        // 文件图 SCC 凝聚整体算键（cacheKey 首次调用触发）：单例 SCC 沿用旧递归公式，文件环走凝聚键
        void computeAllKeys();
        void processUnimport(ResolvedFile& file, const Action& request);
        // 按已切分的段名向量定位/加载命名模块（免全名字符串拆分往返）；nodeOut 非空时回带节点下标
        bool ensureNamedParts(const std::vector<std::string>& parts, const std::filesystem::path& fromFile, const Location& location, int* nodeOut = nullptr);
        void validatePublicChain(const std::vector<std::string>& parts, const Location& location, const std::string& segment) const;
        std::vector<std::filesystem::path> collectNamedFiles(int targetNode, ResolvedFile& importer);
        void attachModuleFile(const std::string& dotted, const std::filesystem::path& file);
        void ensureInterfaceIndexLoaded();
        void persistInterfaceIndex();
        void ensureDirectoryMapsLoaded();
        void persistDirectoryMaps();
        // 目录条目/指纹/规范键的进程内缓存：rpc 运行期间不修改源码目录，
        // 跨进程仍逐次重算指纹校验持久映射，故缓存不改变发现语义，
        // 只消除“每条 import 重算整目录指纹”的 O(导入数×文件数) 平方项。
        struct DirectoryFacts {
            std::vector<std::filesystem::path> entries;
            std::string fingerprint;
            std::filesystem::path key;
        };
        std::map<std::string, DirectoryFacts> directoryFactsCache;
        mutable std::unordered_map<std::filesystem::path, std::filesystem::path> canonicalCache;  // 路径规范化结果缓存：完全图等场景每条边都重复 canonical 同一目标，未缓存时 syscall 主导
        const DirectoryFacts& directoryFacts(const std::filesystem::path& directory);
        // 目录内 .rp 文件名集合的进程内缓存(只 readdir 取名, 不做指纹 stat):
        // 单段 import 存在性判断由"每边一次 is_regular_file stat"改为"每目录一次 readdir",
        // 完全图等场景边数远多于文件数时省去绝大多数 stat; 不存在时仍走 ensureNamed 原路径。
        std::map<std::string, std::unordered_set<std::string>> directoryFileNamesCache;
        const std::unordered_set<std::string>& directoryFileNames(const std::filesystem::path& directory);
        std::map<std::string, std::vector<std::filesystem::path>> scanDirectoryRoots(
            const std::vector<std::filesystem::path>& entries, const std::map<std::string, CacheIndexEntry>& interfaceIndex);
    };

    // 模块文件的缓存目录：$RP_MODULE_CACHE，否则 $XDG_CACHE_HOME/rp/modules 或 ~/.cache/rp/modules
    std::string configHashHex();  // 当前编译参数配置键摘要（--scan 的 compile-manifest 行与 --from-scan 校验共用）
    std::filesystem::path cacheDirectory();

    // 缓存输出的咨询锁（flock）：持有期间同输出的写入串行化，进程退出自动释放。锁文件为 <输出>.lock。
    class FileLock {
      public:
        explicit FileLock(const std::filesystem::path& lockPath);
        ~FileLock();
        FileLock(const FileLock&) = delete;
        FileLock& operator=(const FileLock&) = delete;

      private:
        int fd = -1;
    };

}  // namespace rp::modules
