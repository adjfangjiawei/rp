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
        facts.entries = directoryRpEntries(directory);
        facts.fingerprint = directoryFingerprint(facts.entries);
        facts.key = canonical(directory);
        return directoryFactsCache.emplace(key, std::move(facts)).first->second;
    }

    const std::map<std::string, std::vector<std::filesystem::path>>& System::directoryRoots(const std::filesystem::path& directory) {
        const std::string key = directory.empty() ? std::string(".") : directory.lexically_normal().string();
        const auto found = directoryRootsCache.find(key);
        if (found != directoryRootsCache.end()) return found->second;
        const DirectoryFacts& facts = directoryFacts(directory);
        return directoryRootsCache.emplace(key, scanDirectoryRoots(facts.entries, interfaceIndex)).first->second;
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
        std::map<std::string, std::vector<std::filesystem::path>> roots;
        for (const std::filesystem::path& entry : entries) {
            const std::filesystem::path key = canonical(entry);
            std::set<std::string> names;
            std::string source;
            if (readTextFile(entry, source)) {
                names = peekTopLevelRoots(source);
            } else {
                // 源码不可读时用已索引接口的模块段作提示，实际加载由 loadParsed 校验
                const auto idx = interfaceIndex.find(key.string());
                if (idx != interfaceIndex.end()) {
                    InterfaceData data;
                    if (readInterface(configCacheDir() / interfaceFileName(idx->second.content, key.stem().string()), data, true) && data.stem == key.stem().string()) {
                        for (const NamedDecl& decl : data.modules) {
                            if (decl.parent < 0 && !decl.segment.empty()) names.insert(decl.segment);
                        }
                    }
                }
            }
            for (const std::string& name : names) roots[name].push_back(key);
        }
        return roots;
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
        std::error_code error;
        const std::filesystem::path directory = fromFile.parent_path();
        std::filesystem::path leaf;
        bool haveLeaf = false;
        for (size_t count = parts.size(); count > 0; --count) {
            std::filesystem::path candidate = directory;
            for (size_t i = 0; i < count; ++i) candidate /= parts[i];
            candidate += ".rp";
            if (!std::filesystem::is_regular_file(candidate, error)) continue;
            const std::filesystem::path canon = canonical(candidate);
            loadParsed(canon, location, candidate.lexically_normal().string());
            const int foundAtCandidate = named_.lookup(parts);
            if (foundAtCandidate >= 0) { if (nodeOut) *nodeOut = foundAtCandidate; return true; }
            if (candidate.stem().string() == parts.back()) { leaf = canon; haveLeaf = true; }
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
            persistDirectoryMaps();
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
        return false;
    }

}  // namespace rp::modules
