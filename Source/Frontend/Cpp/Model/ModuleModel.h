#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Diag.h"
#include "Registry.h"
#include "ExprModel.h"
#include "FunctionModel.h"
#include "VariableModel.h"

// 已加载文件的内存模型（声明层）：解析产物（ParsedFile：动作/声明/直接依赖边）、
// 段落绑定（Binding/BindingMap）、增量收集游标（AttachedCounts）与解析后状态（ResolvedFile）。
// 全部文件单进程驻留至代码生成，边与绑定均以文件号/节点下标紧凑存储（见各结构注释）。
namespace rp::modules {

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
        bool reexported = false;                // ↑ 前缀：import 的成员扁平摊进本段落导出面（仅段落顶层）
        bool globalImport = false;              // global 前缀（段落块绑定）
        bool sharedImport = false;              // global shared 前缀（全模块唯一真全局绑定）
        int enclosingFunc = -1;                 // 函数体内 import 的直接所在函数（-1 = 段落顶层）
    };

    // 无参函数定义/调用记录（FunctionDecl/CallSite）见 FunctionModel.h（#18）。
    // 变量声明/赋值记录（VarStmt）见 VariableModel.h（#20）。

    // 解析一个 .rp 文件得到的模块文件（不写 module 时整个文件就是一个模块）
    struct ParsedFile {
        std::filesystem::path path;
        std::string stem;
        std::string source;
        std::string contentHash;                                                    // 源文本内容哈希（接口缓存定位）
        std::vector<Action> actions;                                        // import/unimport 按出现顺序
        std::vector<FunctionDecl> functions;                                // 无参函数定义（解析顺序）
        std::vector<CallSite> calls;                                        // 无参调用（扫描顺序）
        std::vector<VarStmt> variables;                                     // 变量声明/赋值（出现顺序，#20）
        std::map<int, double> blockPrios;                                   // 块实例号 -> priority 值（第 4 篇 §4.6 每块属性；未指定者不在表内，排序排最后）
        std::vector<Expr> exprs;                                            // 表达式池（第 2 篇表达式层，节点以下标引用）
        std::vector<Stmt> stmts;                                            // 语句池（print/if/裸表达式/分支内声明/参数化定义体）
        bool hasExprLayer() const { return !exprs.empty() || !stmts.empty(); }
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
            // 阈值 64：线性扫在 512 以内时大扇出文件仍付出平方扫描（maxdag600 实测占扫描约 3%）；
            // 超过 64 的文件才建哈希集，小扇出文件零分配不变。
            static constexpr size_t kIndexThreshold = 64;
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
        bool isFunction = false;            // true: 单个函数绑定（#18，fileId/funcIndex 定位目标函数）
        int fileId = -1;                    // 文件模块时：System 文件号（filePaths 下标）；path 全程只参与相等冲突判定，存号与存路径等价且免每绑定一份 path 堆分配
        int nodeIndex = -1;                 // 命名模块：登记表节点下标（全名仅诊断时现拼）
        int funcIndex = -1;                 // isFunction 时：目标在其文件 functions 中的下标
        bool operator==(const Binding& o) const { return named == o.named && isFunction == o.isFunction && fileId == o.fileId && nodeIndex == o.nodeIndex && funcIndex == o.funcIndex; }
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

    // 一条 ↑ 再导出登记（Resolve 处理 ↑import 时在 finishImport 落下）：目标模块（命名节点
    // nodeIndex 或文件 fileId）的导出成员扁平进 ownerFile 的 segment 导出面；aliasExplicit
    // 时改走 <本段落>.<bindName> 前缀；member 非空时只再导出该单个成员（变量或函数按名摊）。
    struct ReexportRec {
        std::string segment;      // 所在段落全名（空 = 文件顶层段）
        std::string bindName;     // 有效绑定名（无别名时为默认名，仅 aliasExplicit 时用于前缀）
        bool aliasExplicit = false;
        int nodeIndex = -1;       // 命名目标节点（-1 = 文件目标）
        int fileId = -1;          // 文件目标的 System 文件号
        std::string member;       // 单成员再导出时的成员名（空 = 整模块）
        Location location;
        int ownerFile = -1;       // 登记所在文件的 System 文件号
    };

    inline std::string reexportOwnScope(const ReexportRec& rec) {
        return rec.segment.empty() ? "@f" + std::to_string(rec.ownerFile) : rec.segment;
    }
    inline std::string reexportTargetScope(const ReexportRec& rec, const NamedRegistry& named) {
        if (rec.nodeIndex >= 0) return named.fullName(rec.nodeIndex);
        if (rec.fileId >= 0) return "@f" + std::to_string(rec.fileId);
        return {};
    }
    inline std::string reexportDestScope(const ReexportRec& rec) {
        if (!rec.member.empty() || !rec.aliasExplicit) return reexportOwnScope(rec);
        if (rec.segment.empty()) return "@f" + std::to_string(rec.ownerFile) + "." + rec.bindName;
        return rec.segment + "." + rec.bindName;
    }

    struct ResolvedFile {
        ParsedFile parsed;
        AttachedCounts attachedCounts;
        // 绑定按 (段落, 名字) 键控只在本文件有效（见 BindingMap）
        BindingMap bindings;
        std::unordered_set<std::pair<std::string, std::string>, BindingKeyHash> removed;       // 被 unimport 整体失效的 (段落, 名字)
        std::unordered_set<std::pair<std::string, std::string>, BindingKeyHash> removedPaths;  // 被 unimport 失效的 (段落, 全名)
        std::vector<ReexportRec> reexports;  // ↑ 再导出登记（源形态在 actions，展开判定在 Functions/Variables）
        // 函数体内 import 的绑定：(直接所在函数, 绑定名) -> 目标（模块值或单个函数）；只在本函数有效，
        // 函数内顺序换绑直接覆盖（Variables 的 ImportBind 语句为变量成员另行绑定单元）。
        std::map<std::pair<int, std::string>, Binding> funcBindings;
        // 变量成员导入登记：(导入所在段落, 目标点分路径) -> 源作用域键。成员导入不建模块绑定，
        // import p.a 后限定名 p.a 读变量时 dottedScope 据此直达（旧口径恒报“还没有导入”）。
        std::map<std::pair<std::string, std::string>, std::string> memberVarScopes;
    };

}  // namespace rp::modules
