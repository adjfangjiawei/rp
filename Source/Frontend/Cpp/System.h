#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ModuleIndex.h"
#include "ModuleModel.h"

// 模块系统驱动 System：按需加载文件（接口命中或解析）、发现候选、处理 import/unimport、
// 逆依赖求值、模块图环检测、直接依赖边与缓存键计算。类的方法按职责分布于
// ModuleSystem.cpp（加载/求值驱动）、Discovery.cpp（发现）、Resolve.cpp（import 处理与
// 无参函数跨文件校验）、
// ModuleGraph.cpp（模块图）、CacheKey.cpp（内容哈希与 SCC 键）。无参函数按 #18 入界
//（登记/导入/校验在声明层，IR 生成在 Codegen）；变量声明/赋值按 #20 入界（扫描在 Parser，
// 绑定判定在 Variables.cpp，IR 生成在 Codegen）；结构体/枚举等仍不处理（顶层出现即拒绝）。
namespace rp::modules {

    namespace variables {
        class VarResolver;
    }

    namespace functions {
        class FuncResolver;
    }

    class System {
      public:
        friend void mergeChildModule(System&, int, const std::string&, bool, const Location&);
        friend class variables::VarResolver;
        friend class functions::FuncResolver;
        // M6 键维度：由 Main 在解析前注入优化级与目标三元组，进配置哈希（接口缓存目录与校验、cacheKey
        // 派生的对象名都由它决定）。真实代码生成接入前目标只影响键、不改变对象字节；未注入时为 -O0 与空目标。
        void configureKeyDimensions(int optLevel, const std::string& target);
        // 解析并登记一个命令行文件；第一个是主程序（入口），其余的与主程序一起编译；
        // 全部文件按模块名登记供任何文件 import 引用，与命令行顺序无关，不产生任何隐含绑定
        void addArgumentFile(const std::filesystem::path& path);
        // 解析全部 import/unimport（按需加载被导入的文件），做可见性链与互相导入检查
        void resolve();
        // 链接顺序：依赖在前，主程序在其依赖之后
        std::vector<std::filesystem::path> linkOrder() const;
        // 入口文件（第一个命令行文件，规范路径；未添加文件时为空）
        std::filesystem::path entryFile() const { return argumentFiles.empty() ? std::filesystem::path{} : argumentFiles.front(); }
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
        bool directoryMapsDirty_ = false;  // 目录重扫建图后置脏，resolve 收尾统一落盘一次（见 persistInterfaceIndex）：
                                           // 每次重扫即整份重读+合并+重写 directory.tsv 在慢盘多目录冷跑下为平方级写放大
        // 本次运行已对目录重扫建图并落盘的目录键(canonical 路径串)：ensureNamedParts 的持久映射
        // 未命中时每目录只允许作废重扫一次，之后映射即权威全集——否则每个新根名（成员路径
        // import mX.成员 末段本就不是模块节点）都触发一次整目录 peek + 整表落盘，成平方项。
        std::unordered_set<std::string> directoryRebuilt_;
        // ensureNamedParts 负结果备忘（键=导入方目录串\0点分 parts）：完整探过且未发起加载尝试、
        // 无加载失败时记账，其后同目录同 parts（典型为成员导入的末段成员名，本就不是模块节点）
        // 直接返回 false，免每条重复 stat 候选路径 + 全局索引查询 + 目录映射扫描。登记只增、
        // 目录事实运行内快照不变，备忘恒有效；命中仍先行 lookup(parts)，节点一旦出现即不再用备忘。
        std::unordered_set<std::string> namedMissMemo_;
        // ensureNamedParts 候选路径 stat 负备忘（键=候选原生串/父目录原生串）：成员导入逐条重复
        // 探测同一缺失候选（目录/M.rp）与同一缺失父目录（目录/M/）时，慢盘上每条一次往返。
        // 运行期目录条目快照不变（与 directoryFactsCache 同一模型），负结果不重试。
        std::unordered_set<std::string> candidateMissMemo_;
        std::unordered_set<std::string> candidateParentMissMemo_;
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
        std::string graphMemoTargetName;
        int graphMemoTargetNode = -1;
        std::filesystem::path graphMemoDepPath;
        int graphMemoDepNode = -1;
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
            bool noBind = false;                // 变量成员 import：只加载整模块并记边，不进 bindings（绑定由 Variables 的 ImportBind 落单元）
            int enclosingFunc = -1;             // 函数体内 import：完成后绑入 funcBindings 而非段落 bindings
            bool reexport = false;              // ↑import：完成时登记一条 ReexportRec
            bool aliasExplicit = false;         // bindName 是否显式写出（= 前缀名/as 别名）
            int targetNode = -1;                // 再导出目标命名节点（无则 -1）
            int targetFile = -1;                // 再导出目标文件号（命名目标时 -1）
            std::string reexportMember;         // 单成员再导出的成员名（成员路径 import 时）
            bool deferredMember = false;        // 成员路径先整模块加载、finishImport 时再定变量/函数归属
            std::string deferredPrefix;         // deferredMember 时的源模块全名（文件模块为其 stem）
            std::string deferredMemberName;     // deferredMember 时的末段成员名
            bool deferredNamed = false;
            int deferredNode = -1;
            int deferredFile = -1;
        };
        // 点分命名导入完成缓存（键=文件路径\0段落\0绑定名\0目标全名，值=完成时的 pending 与登记表代际）：
        // 重复导入在代际未变时直接复用首次绑定完成（见 finishImport 存储、processImportStep 命中），
        // 代际一变（期间有新文件加载/登记）即整条失效重走全路径，保证收集/绑定结果不变。
        std::unordered_map<std::string, std::pair<ImportPending, size_t>> dottedImportCache;
        // 返回 true 表示本条 import 已完成；false 表示依赖已 loadParsed、
        // 路径与位置已写入 depCanon/depLocation，待子帧 resolve 完成后续跑。
        bool processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                               std::filesystem::path& depCanon, Location& depLocation);
        void importBanCheck(const ResolvedFile& file, const Action& request, const std::string& target);
        void processImportQuoted(ResolvedFile& file, const Action& request, ImportPending& pending, std::filesystem::path& depCanon, Location& depLocation, const std::filesystem::path& directory);
        bool processImportSingle(ResolvedFile& file, const Action& request, ImportPending& pending, std::filesystem::path& depCanon, Location& depLocation, const std::filesystem::path& directory);
        bool importDuplicateHit(ResolvedFile& file, const Action& request, const std::string& dotted);
        bool processImportFuncFallback(ResolvedFile& file, const Action& request, ImportPending& pending, std::filesystem::path& depCanon, Location& depLocation, const std::filesystem::path& directory, const std::string& dotted);
        void finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location);
        // 记模块图边：导入者（段落或文件节点）-> 命名目标/各依赖文件/其根模块，及文件->根模块的包含边
        void recordImportEdges(const std::filesystem::path& importerPath, const ImportPending& pending, const Location& location);
        // resolve 末尾按模块图检环：迭代 DFS 找首个环，报告模块全名（文件节点以 stem 显示）
        void checkImportCycles();
        // 文件图 SCC 凝聚整体算键（cacheKey 首次调用触发）：单例 SCC 沿用旧递归公式，文件环走凝聚键
        void computeAllKeys();
        void processUnimport(ResolvedFile& file, const Action& request);
        // 无参函数跨文件校验（#18）：同作用域重复定义、调用目标解析（作用域链/导入绑定/限定路径）
        // 与省括号已定义前提；resolve 末尾统一执行（全部文件已加载、绑定已落实）
        void resolveFunctions();
        // 变量声明跨文件校验（#20）：resolveFunctions 之后统一执行（Variables.cpp）
        void resolveVariables();
        // 表达式层静态检查（第 1、2、4、6 篇）：resolveVariables 之后统一执行（ExprCheck.cpp）
        void checkExpressions();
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
        // 目录根名表进程内缓存（键同 directoryFactsCache）：函数导入回退曾每条都全目录重扫
        // peekTopLevelRoots（读全部候选文件），千级函数导入即平方级文件读。
        std::map<std::string, std::map<std::string, std::vector<std::filesystem::path>>> directoryRootsCache;
        // directoryRoots 单条备忘（同文件连续成员导入反复命中同一目录，免每条拼键串+map 查找）；
        // 指向 map 节点内对象，节点终生不删（本表只增），指针稳定。
        std::filesystem::path directoryRootsMemoDir;
        const std::map<std::string, std::vector<std::filesystem::path>>* directoryRootsMemoPtr = nullptr;
        GlobalModuleIndex globalModuleIndex_;  // 跨运行按名索引（#17 §3.5）：登记在 loadParsed、落盘在 persistInterfaceIndex、查询在 ensureNamedParts
        const std::map<std::string, std::vector<std::filesystem::path>>& directoryRoots(const std::filesystem::path& directory);
        // 函数导入定义索引（增量）：段落顶层 (段落全名\x1f名) 与文件顶层 (stem\x1f名) -> (fileId,funcIdx)，
        // 首次命中优先，与旧双重线性扫描逐项一致；filePaths_ 只增，indexedFiles 之后的增量补入。
        std::unordered_map<std::string, std::pair<int, int>> funcImportSegIndex;
        std::unordered_map<std::string, std::pair<int, int>> funcImportTopIndex;
        size_t funcImportIndexedFiles = 0;
        void indexNewFuncFiles();
        // 导出成员存在性索引（逐文件懒建）：键 (段落全名\x1f名，文件顶层段为空段) -> 首个命中下标。
        // 变量侧限 exported/顶层(enclosingFunc<0)/单段名；函数侧分任意/仅导出两表。
        // 成员导入分类探针（finishImport/viaReexports、processImportStep、Variables.classifyImport）
        // 旧实现逐条线性扫源文件全部变量/函数语句，成员数万级即平方项；源成员字段解析后不变，懒建安全。
        std::vector<std::unordered_map<std::string, int>> varMemberIndex_;
        std::vector<std::unordered_map<std::string, int>> funcMemberIndexAny_;
        std::vector<std::unordered_map<std::string, int>> funcMemberIndexExported_;
        std::vector<char> memberIndexBuilt_;
        void ensureMemberIndexes(int fid);
        // 再导出登记按 dest 作用域索引（finishImport 落 rec 时增量登记，(fileId,recIdx) 键）：
        // deferred 成员 import 的 viaReexports 沿登记找成员，旧实现每条全表扫全部文件登记。
        std::unordered_map<std::string, std::vector<std::pair<int, int>>> reexportsByDest_;
        // 经 ↑ 再导出链查成员的正结果备忘（finishImport 的 viaReexports 与 Variables 的
        // viaReexportExists 共用）：键=作用域\0成员名\0种类(v 变量/f 函数)，值=(源文件号, 函数序号)，
        // 变量以 (-1,-1) 示存在。登记只增不改、源文件解析后不变，正结果恒有效，负结果不记
        //（链尚未注册完整时可能假阴性）。成员再导出链上每条 import 都沿链回溯到源头即平方项，
        // 备忘后整链只走一次、其后每条 O(1) 命中（回溯路径上每个作用域都记）。
        std::unordered_map<std::string, std::pair<int, int>> reexportMemberMemo_;
        bool reexportMemberMemoHit(const std::string& scope, const std::string& member, bool wantFunc,
                                   std::pair<int, int>& out) const {
            const auto it = reexportMemberMemo_.find(scope + '\0' + member + '\0' + (wantFunc ? 'f' : 'v'));
            if (it == reexportMemberMemo_.end()) return false;
            out = it->second;
            return true;
        }
        void reexportMemberMemoPut(const std::string& scope, const std::string& member, bool wantFunc,
                                   const std::pair<int, int>& val) {
            reexportMemberMemo_.emplace(scope + '\0' + member + '\0' + (wantFunc ? 'f' : 'v'), val);
        }
        // deferred 成员导入定性记账（键=作用域\0成员名，值='v' 变量成员 / 'f' 函数成员）：
        // finishImport 在目标整棵可达链求值完毕后定性，此后分类不变。另一类别的探针
        //（函数名查变量链）恒阴性、无正结果可备忘，逐条整链回溯即平方项——记账后
        // 相反类别探针在该作用域直接剪枝，同类别探针（Variables 分类）可直接采信。
        std::unordered_map<std::string, char> deferredMemberClass_;
        bool varMemberExists(int fid, const std::string& scopeKey, const std::string& name);
        int funcMemberFind(int fid, const std::string& scopeKey, const std::string& name, bool exportedOnly);
        // 作用域级成员索引：作用域跨多文件（同段多文件）时，逐文件轮询探针在每条成员 import 上
        // 重复 O(该作用域文件数×路径哈希)。首次探针时按作用域文件表（命名节点 files 顺序）把各文件
        // 成员索引并入一张作用域表（首命中优先，与逐文件轮询逐项一致）；文件表只增，覆盖数落后时
        // 只并入新增尾部。键=成员名，值=源文件号（函数另带函数序号）。
        struct ScopeMemberIndex {
            int nodeIdx = -1;
            size_t filesCovered = 0;
            std::unordered_map<std::string, int> vars;
            std::unordered_map<std::string, std::pair<int, int>> funcsAny;
            std::unordered_map<std::string, std::pair<int, int>> funcsExported;
        };
        std::unordered_map<std::string, ScopeMemberIndex> scopeMemberIndex_;
        void ensureScopeMemberIndex(const std::string& scopeKey);
        bool scopeVarMemberExists(const std::string& scopeKey, const std::string& name);
        std::pair<int, int> scopeFuncMember(const std::string& scopeKey, const std::string& name, bool exportedOnly);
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
