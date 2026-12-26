#pragma once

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
    struct NamedModule {
        std::set<std::string> children;                          // 子模块段名集合（全名 = 父全名 + "." + 段名，不重复存全名值）
        std::map<std::string, bool> childExported;               // 子模块是否被 ↑ 导出
        std::map<std::string, Location> childDeclLocations;      // 子模块首次声明位置（导出冲突与导出链诊断用）
        std::set<std::filesystem::path> files;                   // 写了它的文件
        int declLine = 1;
        int declCol = 1;
    };

    // 把一次子模块声明合并进父模块：同一子模块在多文件以不同导出标志声明时在合并点报错，
    // 不再按“或”静默合并。declaration 为本次声明位置。
    void mergeChildModule(NamedModule& module, const std::string& childName, const std::string& childFull, bool exported,
                          const Location& declaration);

    // 单个文件内的一次子模块声明记录（进接口与内容键，与全局合并结果分离，避免加载顺序污染）
    struct DeclaredChild {
        bool exported = false;  // 全名 = 父模块全名 + "." + 子名，不再重复存（进接口/内容键时按此拼）
        int line = 1;
        int col = 1;
        std::size_t declaredIndex = 0;  // 该子模块记录在 ParsedFile::declared 中的下标（解析期维护，不进接口）
    };

    // 单个文件内对一个命名模块的声明记录：只存本段名与父记录下标，全名需要时沿父链临时拼
    // （深嵌套下存全名副本会叠加成 O(深度^2) 内存）。
    struct DeclaredModule {
        std::string segment;
        int parent = -1;  // 父记录在 declared 中的下标，-1 为顶层
        int line = 1;
        int col = 1;
        std::map<std::string, DeclaredChild> children;
    };

    struct ImportRequest {
        std::vector<std::string> parts;         // 点分模块名
        std::string bindName;                   // 别名或 = 前的名字，空则用默认名
        Location location;
    };

    struct UnimportRequest {
        std::vector<std::string> parts;
        Location location;
    };

    struct Action {
        bool isImport = true;
        ImportRequest import;
        UnimportRequest unimport;
    };

    // 解析一个 .rp 文件得到的模块文件（不写 module 时整个文件就是一个模块）
    struct ParsedFile {
        std::filesystem::path path;
        std::string stem;
        std::string source;
        std::string contentHash;                                                    // 源文本内容哈希（接口缓存定位）
        std::vector<Action> actions;                                        // import/unimport 按出现顺序
        std::vector<DeclaredModule> declared;                               // 本文件 module 声明（进入接口/内容键）
        std::vector<std::filesystem::path> directDeps;                      // 解析出的直接依赖文件（插入序）
        std::unordered_set<std::filesystem::path> directDepsSet;        // directDeps 的去重索引：逐条 import 插入时 O(1) 判重，避免线性查找与集插入的路径比较平方项
        std::string key;                                                    // 预编译缓存键（resolve 后计算）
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
    };

    struct Binding {
        bool named = false;                 // false: 文件模块，true: 命名模块
        std::filesystem::path file;         // 文件模块时
        std::string full;                   // 命名模块时（全名）
        bool operator==(const Binding& o) const { return named == o.named && file == o.file && full == o.full; }
    };

    struct ResolvedFile {
        ParsedFile parsed;
        std::map<std::string, Binding> bindings;  // 本文件里能用的模块名
        std::set<std::string> removed;            // 被 unimport 整体失效的名字
        std::set<std::string> removedPaths;       // 被 unimport 失效的全名
    };

    class System {
      public:
        // 解析并登记一个命令行文件；第一个是主程序（其余的自动成为模块，不必写 import）
        void addArgumentFile(const std::filesystem::path& path);
        // 解析全部 import/unimport（按需加载被导入的文件），做可见性链与互相导入检查
        void resolve();
        // 链接顺序：依赖在前，主程序在其依赖之后
        std::vector<std::filesystem::path> linkOrder() const;
        const ResolvedFile& file(const std::filesystem::path& canonicalPath) const;
        const std::map<std::string, NamedModule>& namedModules() const { return named; }
        // 预编译缓存键：本文件内容 + 全部直接依赖的键，递归计算（resolve 后调用）
        std::string cacheKey(const std::filesystem::path& canonicalPath);

      private:
        std::unordered_map<std::filesystem::path, ResolvedFile> resolvedFiles;  // unordered：路径键查找走哈希，避免同根发现等路径上 O(logN) 次 path 比较（全仓库无序迭代依赖）
        std::map<std::string, NamedModule> named;
        std::vector<std::filesystem::path> argumentFiles;
        std::filesystem::path mainFile;
        std::set<std::filesystem::path> resolving;
        std::set<std::filesystem::path> resolved;
        std::map<std::filesystem::path, std::string> keys;
        std::map<std::string, CacheIndexEntry> interfaceIndex;
        bool interfaceIndexLoaded = false;
        bool interfaceIndexDirty = false;  // 索引条目延迟到 resolve 结束一次落盘（见 persistInterfaceIndex）
        std::map<std::filesystem::path, DirectoryMap> directoryMaps;
        bool directoryMapsLoaded = false;
        std::vector<std::filesystem::path> resolvingStack;   // 互导时的环路径按此报告

        std::filesystem::path canonical(const std::filesystem::path& path) const;
        ResolvedFile& loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display);
        void resolveFile(const std::filesystem::path& canonicalPath, const Location& location);
        // processImport 的可续跑步进版：单段 import 的候选文件须先 resolve 才续走，
        // 迭代解析器（resolveFile 显式栈）把待 resolve 的依赖交给子帧，子帧完成后续跑尾部。
        struct ImportPending {
            bool noop = false;  // 候选“找不到”路径：仅 resolve 后结束本条动作，不记账
            Binding binding;
            std::string bindName;
            std::vector<std::filesystem::path> deps;
        };
        // 返回 true 表示本条 import 已完成；false 表示依赖已 loadParsed、
        // 路径与位置已写入 depCanon/depLocation，待子帧 resolve 完成后续跑。
        bool processImportStep(ResolvedFile& file, const ImportRequest& request, ImportPending& pending,
                               std::filesystem::path& depCanon, Location& depLocation);
        void finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location);
        void processUnimport(ResolvedFile& file, const UnimportRequest& request);
        bool ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location);
        void validatePublicChain(const std::vector<std::string>& parts, const Location& location) const;
        std::vector<std::filesystem::path> collectNamedFiles(const std::string& full) const;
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
        const DirectoryFacts& directoryFacts(const std::filesystem::path& directory);
    };

    // 模块文件的缓存目录：$RP_MODULE_CACHE，否则 $XDG_CACHE_HOME/rp/modules 或 ~/.cache/rp/modules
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
