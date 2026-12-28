// 按名发现：目录条目/指纹与文件名的进程内缓存、目录级候选扫描（scanDirectoryRoots）、
// 点分段名定位与加载（ensureNamedParts）。与 ModuleSystem 的区别：本文件只决定"候选文件是谁"，
// 不做可见性校验（validatePublicChain 在 Resolve.cpp）。
#include "ModuleInternal.h"

#include "Lexer.h"

namespace rp::modules {

    const System::DirectoryFacts& System::directoryFacts(const std::filesystem::path& directory) {
        const std::string key = directory.empty() ? std::string(".") : directory.lexically_normal().string();
        const auto found = directoryFactsCache.find(key);
        if (found != directoryFactsCache.end()) return found->second;
        DirectoryFacts facts;
        {
            // 条目收集与指纹单遍完成：旧路径 directoryRpEntries 的 is_regular_file 与指纹的
            // statMtimeTicks 对每条目各 stat 一次（慢盘大目录双倍元数据往返）；现先按扩展名
            // 过滤、全路径排序，再经 statFileInfo（会话备忘）一次取 size/mtime/是否常规文件，
            // 条目序与指纹喂入序（文件名\t size\t mtime\n 逐条）与旧口径逐项一致。stat 失败
            // 或非常规文件（名为 *.rp 的目录等）剔除，与旧 is_regular_file 过滤同果。
            const std::filesystem::path dir = directory.empty() ? std::filesystem::path(".") : directory;
            std::vector<std::filesystem::path> candidates;
            std::error_code error;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, error)) {
                if (entry.path().extension() == ".rp") candidates.push_back(entry.path());
            }
            // 条目均为该目录直属文件: 全路径原生串序与(文件名, 全路径)序一致, 且免每比较分配
            std::sort(candidates.begin(), candidates.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
                return a.native() < b.native();
            });
            uint64_t hash = 14695981039346656037ULL;
            std::string number;
            for (const std::filesystem::path& entry : candidates) {
                uint64_t size = 0;
                unsigned long long mtime = 0;
                bool regular = false;
                if (!statFileInfo(entry, &size, &mtime, &regular) || !regular) continue;
                facts.entries.push_back(entry);
                const std::string& native = entry.native();
                const size_t slash = native.rfind('/');
                const std::string_view name = slash == std::string::npos ? std::string_view(native)
                                                                         : std::string_view(native).substr(slash + 1);
                hash = fnvMix(hash, name);
                hash = fnvMix(hash, "\t");
                number.clear(); appendUint(number, size); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\t");
                number.clear(); appendUint(number, mtime); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            }
            facts.fingerprint = fnvHex(hash);
        }
        facts.key = canonical(directory);
        return directoryFactsCache.emplace(key, std::move(facts)).first->second;
    }

    const std::map<std::string, std::vector<std::filesystem::path>>& System::directoryRoots(const std::filesystem::path& directory) {
        if (directoryRootsMemoPtr && directory == directoryRootsMemoDir) return *directoryRootsMemoPtr;
        const std::string key = directory.empty() ? std::string(".") : directory.lexically_normal().string();
        const auto found = directoryRootsCache.find(key);
        if (found != directoryRootsCache.end()) {
            directoryRootsMemoDir = directory;
            directoryRootsMemoPtr = &found->second;
            return found->second;
        }
        const DirectoryFacts& facts = directoryFacts(directory);
        const auto& inserted = directoryRootsCache.emplace(key, scanDirectoryRoots(facts.entries, interfaceIndex)).first->second;
        directoryRootsMemoDir = directory;
        directoryRootsMemoPtr = &inserted;
        return inserted;
    }

    const std::unordered_set<std::string>& System::directoryFileNames(const std::filesystem::path& directory) {
        const std::string key = directory.empty() ? std::string(".") : directory.lexically_normal().string();
        const auto found = directoryFileNamesCache.find(key);
        if (found != directoryFileNamesCache.end()) return found->second;
        std::unordered_set<std::string> names;
        std::error_code error;
        const std::filesystem::path dir = directory.empty() ? std::filesystem::path(".") : directory;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, error)) {
            std::error_code ignored;
            if (entry.path().extension() == ".rp" && entry.is_regular_file(ignored)) {
                names.insert(entry.path().filename().string());
            }
        }
        return directoryFileNamesCache.emplace(key, std::move(names)).first->second;
    }

    std::map<std::string, std::vector<std::filesystem::path>> System::scanDirectoryRoots(
        const std::vector<std::filesystem::path>& entries, const std::map<std::string, CacheIndexEntry>& interfaceIndex) {
        return scanDirectoryRootNames(entries, interfaceIndex);  // 只问名核心在 NameOnlyScan.cpp（#17 §3.6），行为逐项不变
    }

    void System::attachModuleFile(const std::string& dotted, const std::filesystem::path& file) {
        const std::vector<std::string> parts = splitDotted(dotted);
        if (named_.lookup(parts) >= 0) return;
        int cur = 0;
        for (size_t i = 0; i < parts.size(); ++i) {
            cur = named_.intern(cur, parts[i]);
            mergeChildModule(*this, named_.parents[(size_t)cur], parts[i], true, {file.string(), 1, 1});
        }
        named_.addFile(cur, file);
    }

    bool System::ensureNamedParts(const std::vector<std::string>& parts, const std::filesystem::path& fromFile, const Location& location, int* nodeOut) {
        // 命令行文件已在 addArgumentFile 时全部加载并按名登记, 首行 lookup 未命中即不在其中;
        // 以下按路径与同目录发现查找, 一律按模块名, 与命令行顺序无关。
        const int found = named_.lookup(parts);
        if (found >= 0) { if (nodeOut) *nodeOut = found; return true; }
        // 负结果备忘命中（见 System.h namedMissMemo_）：同目录同 parts 已完整探过且无加载尝试/失败，
        // 每条成员导入（如 import M.x 的末段 x 本就不是模块节点）不再重复 stat+全局索引+目录扫描。
        std::string missKey = fromFile.parent_path().string();
        missKey += '\0';
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i) missKey += '.';
            missKey += parts[i];
        }
        if (namedMissMemo_.count(missKey)) return false;
        const std::filesystem::path directory = fromFile.parent_path();
        std::filesystem::path leaf;
        bool haveLeaf = false;
        for (size_t count = parts.size(); count > 0; --count) {
            std::filesystem::path candidate = directory;
            for (size_t i = 0; i < count; ++i) candidate /= parts[i];
            candidate += ".rp";
            // 候选 stat 负备忘：同缺失候选/缺失父目录只 stat 一次（成员导入逐条重探时慢盘往返主导）
            const std::string& candKey = candidate.native();
            if (candidateMissMemo_.count(candKey)) continue;
            std::filesystem::path parentPath;
            std::string parentKey;
            if (count >= 2) {
                parentPath = candidate.parent_path();
                parentKey = parentPath.native();
                if (candidateParentMissMemo_.count(parentKey)) continue;
            }
            uint64_t candSize = 0;
            unsigned long long candTicks = 0;
            bool candRegular = false;
            if (!statFileInfo(candidate, &candSize, &candTicks, &candRegular) || !candRegular) {
                candidateMissMemo_.insert(candKey);
                if (count >= 2 && !candidateParentMissMemo_.count(parentKey)) {
                    uint64_t pSize = 0;
                    unsigned long long pTicks = 0;
                    bool pRegular = false;
                    if (!statFileInfo(parentPath, &pSize, &pTicks, &pRegular))
                        candidateParentMissMemo_.insert(parentKey);  // 父目录不存在：整前缀候选免 stat
                }
                continue;
            }
            const std::filesystem::path canon = canonical(candidate);
            loadParsed(canon, location, candidate.lexically_normal().string());
            const int foundAtCandidate = named_.lookup(parts);
            if (foundAtCandidate >= 0) { if (nodeOut) *nodeOut = foundAtCandidate; return true; }
            if (candidate.stem().string() == parts.back()) { leaf = canon; haveLeaf = true; }
        }
        // 全局按名索引（#17 §3.5）：此前运行登记过的声明文件经账本三元组校验后直达试加载；
        // 命中即与旧发现路径同果，未命中/校验不过时旧路径不变。不做跨目录递归发现。
        {
            ensureInterfaceIndexLoaded();
            std::vector<std::filesystem::path> hits;
            if (globalModuleIndex_.lookup(joinParts(parts, parts.size()), interfaceIndex, hits)) {
                for (const std::filesystem::path& hit : hits) {
                    if (hit == fromFile || resolvedFiles.count(hit)) continue;
                    try {
                        loadParsed(hit, location, hit.lexically_normal().string());
                    } catch (const Error&) {
                    }
                    if (named_.lookup(parts) >= 0) { if (nodeOut) *nodeOut = named_.lookup(parts); return true; }
                }
            }
        }
        std::optional<Error> failure;
        // 同目录发现：先算指纹。持久映射指纹命中时只按映射加载声明了该根名的文件
        // （走接口账本，不 peek 无关文件、不用 stat 外的手段读源码）；不符或无映射才重扫，
        // 重扫只 peek 顶层 module 声明并把“根名→文件”持久化，供下次指纹命中时复用。
        ensureInterfaceIndexLoaded();
        ensureDirectoryMapsLoaded();
        const DirectoryFacts& facts = directoryFacts(directory);
        const std::filesystem::path& dirKey = facts.key;
        const std::vector<std::filesystem::path>& dirEntries = facts.entries;
        const std::string& fingerprint = facts.fingerprint;
        // tryFiles 按根名游标续扫：游标之前条目已确认加载（成功 loadParsed 过或已在表内），
        // 跳过它们不再逐个 resolvedFiles.count（同根万文件 x 万条 import 的平方探查）。
        // 加载失败的条目不越过游标：下次仍会重试该文件（与旧每次重扫重试语义一致），
        // 其后已加载的条目由 count 跳过——失败文件存在时多次 import 本就要反复重试解析，
        // 不在优化范围内。游标只在本次 tryFiles 扫过连续已加载前缀后推进。
        bool loadAttempted = false;  // 本轮 tryFiles 是否真正发起过 loadParsed（区分映射不准与 parts 非模块）
        auto tryFiles = [&](const std::vector<std::filesystem::path>& files, size_t& cursor) {
            size_t pending = cursor;
            const auto finish = [&](bool ok) {
                cursor = pending;
                return ok;
            };
            for (size_t idx = cursor; idx < files.size(); ++idx) {
                const std::filesystem::path& file = files[idx];
                if (file == fromFile || resolvedFiles.count(file)) {
                    if (idx == pending) ++pending;
                } else {
                    loadAttempted = true;
                    try {
                        loadParsed(file, location, file.lexically_normal().string());
                        if (idx == pending) ++pending;
                    } catch (const Error& caught) {
                        if (!failure) failure = caught;
                    }
                }
                if (named_.lookup(parts) >= 0) return finish(true);
            }
            return finish(named_.lookup(parts) >= 0);
        };
        bool rebuilt = false;
        const auto mapped = directoryMaps.find(dirKey);
        if (mapped != directoryMaps.end() && mapped->second.fingerprint == fingerprint) {
            const auto rit = mapped->second.roots.find(parts[0]);
            if (rit == mapped->second.roots.end()) {
                if (haveLeaf) {
                    attachModuleFile(joinParts(parts, parts.size()), leaf);
                    if (nodeOut) *nodeOut = named_.lookup(parts);
                    return true;
                }
                namedMissMemo_.insert(missKey);  // 指纹命中的权威映射无此根名：负结果记账
                return false;
            }
            if (tryFiles(rit->second, mapped->second.rootCursors[parts[0]])) { if (nodeOut) *nodeOut = named_.lookup(parts); return true; }
            if (!loadAttempted && !failure) {
                // 候选文件全已加载且无加载失败：映射对该根名准确，parts 只是不是模块
                // （如函数导入探路的末段函数名）——直接返回，不作废映射、不重扫整目录。
                if (haveLeaf) {
                    attachModuleFile(joinParts(parts, parts.size()), leaf);
                    if (nodeOut) *nodeOut = named_.lookup(parts);
                    return true;
                }
                namedMissMemo_.insert(missKey);  // 候选全已加载确认非模块：负结果记账，后续同探免重扫
                return false;
            }
            if (directoryRebuilt_.count(dirKey.string())) {
                // 本次运行已为该目录重扫建图：tryFiles 读的候选即权威全集，parts 未命中只可能
                // 是末段为成员名（变量/函数导入，整模块已定位后走成员定性）或非模块路径——
                // 不再作废映射重扫（否则每个新根名都全目录 peek + 整表落盘，文件数×根名数成平方）。
                if (haveLeaf) {
                    attachModuleFile(joinParts(parts, parts.size()), leaf);
                    if (nodeOut) *nodeOut = named_.lookup(parts);
                    return true;
                }
                namedMissMemo_.insert(missKey);  // 本次运行已重扫建图为权威全集：负结果记账
                return false;
            }
            directoryMaps.erase(mapped);  // 映射与实际不符（如 stat 未变的内容替换）：作废后重扫一次
        }
        if (!rebuilt) {
            rebuilt = true;
            DirectoryMap fresh;
            fresh.fingerprint = fingerprint;
            fresh.roots = scanDirectoryRoots(dirEntries, interfaceIndex);
            directoryMaps[dirKey] = fresh;
            directoryRebuilt_.insert(dirKey.string());
            directoryMapsDirty_ = true;  // 落盘推迟到 resolve 收尾统一写一次（persistInterfaceIndex）：此前每目录
                                         // 重扫即整份重读合并重写 directory.tsv，慢盘多目录冷跑下为平方级写放大
            const auto rit = directoryMaps[dirKey].roots.find(parts[0]);
            if (rit != directoryMaps[dirKey].roots.end()) {
                if (tryFiles(rit->second, directoryMaps[dirKey].rootCursors[parts[0]])) { if (nodeOut) *nodeOut = named_.lookup(parts); return true; }
            }
        }
        const int foundAfterDiscovery = named_.lookup(parts);
        if (foundAfterDiscovery >= 0) { if (nodeOut) *nodeOut = foundAfterDiscovery; return true; }
        if (haveLeaf) {
            attachModuleFile(joinParts(parts, parts.size()), leaf);
            if (nodeOut) *nodeOut = named_.lookup(parts);
            return true;
        }
        if (failure) throw *failure;
        if (!loadAttempted) namedMissMemo_.insert(missKey);  // 全程未发起加载尝试（候选全已加载/无候选）：负结果记账
        return false;
    }

}  // namespace rp::modules
