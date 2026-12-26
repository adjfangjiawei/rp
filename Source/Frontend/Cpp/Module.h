#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// rp 模块语法（文档第 12 节）：真词法/语法解析（不是字符串查找）、导入解析、可见性检查、
// 逆依赖预编译缓存键与接口。只实现模块机制本身（import/unimport/module 与成员声明
// 的名字、种类与导出标志）；函数体、变量初值、结构体/枚举内部、语句、表达式等其它
// 语言特性不在本文件实现，解析时只跳读其边界。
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

    struct MemberInfo {
        std::string kind;  // var / func / struct / enum / module
        bool exported = false;
        Location location;
    };

    // 一个命名模块（可以由多个文件各写一段 module 声明合起来）
    struct NamedModule {
        std::string full;                                        // 如 std.hello
        std::map<std::string, MemberInfo> members;               // 直接成员
        std::map<std::string, std::string> children;             // 子模块名 -> 全名
        std::map<std::string, bool> childExported;               // 子模块是否被 ↑ 导出
        std::set<std::filesystem::path> files;                   // 写了它的文件
    };

    struct ImportRequest {
        bool isString = false;                  // 名字=import "..." 或 import "..."
        std::string pathText;                   // 字符串路径（isString 时）
        std::vector<std::string> parts;         // 点分名字（非字符串时）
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
        std::map<std::string, MemberInfo> members;                          // 文件顶层声明
        std::map<std::string, std::map<std::string, MemberInfo>> contributions;  // 各命名模块在本文件的成员
        std::vector<Action> actions;                                        // import/unimport 按出现顺序
        std::vector<std::filesystem::path> directDeps;                      // 解析出的直接依赖文件
        std::string key;                                                    // 预编译缓存键（resolve 后计算）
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
        // 接口文本：模块及其成员的导出标记，写入预编译缓存
        std::string interfaceText(const std::filesystem::path& canonicalPath) const;

      private:
        std::map<std::filesystem::path, ResolvedFile> resolvedFiles;
        std::map<std::string, NamedModule> named;
        std::vector<std::filesystem::path> argumentFiles;
        std::filesystem::path mainFile;
        std::set<std::filesystem::path> resolving;
        std::set<std::filesystem::path> resolved;
        std::map<std::filesystem::path, std::string> keys;

        std::filesystem::path canonical(const std::filesystem::path& path) const;
        ResolvedFile& loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display);
        void resolveFile(const std::filesystem::path& canonicalPath, const Location& location);
        void processImport(ResolvedFile& file, const ImportRequest& request);
        void processUnimport(ResolvedFile& file, const UnimportRequest& request);
        bool ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location);
        void validatePublicChain(const std::vector<std::string>& parts, const Location& location) const;
        std::vector<std::filesystem::path> collectNamedFiles(const std::string& full) const;
        void attachModuleFile(const std::string& dotted, const std::filesystem::path& file);
    };

    // 模块文件的缓存目录：$RP_MODULE_CACHE，否则 $XDG_CACHE_HOME/rp/modules 或 ~/.cache/rp/modules
    std::filesystem::path cacheDirectory();

}  // namespace rp::modules
