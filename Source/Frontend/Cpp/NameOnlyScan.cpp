// 只问名扫描实现（#17 第 3 节第 6 项）：根名探测核心自 Discovery 的 scanDirectoryRoots
// 原样迁入（行为逐项不变），上层 scanModuleNames 只按所问名过滤回答，不加载动作/
// 不求值绑定/不建模块图。Discovery 的 scanDirectoryRoots 改为委托本单元。
#include "ModuleInternal.h"

#include "Lexer.h"
#include "NameOnlyScan.h"

#include <algorithm>

namespace rp::modules {

    std::map<std::string, std::vector<std::filesystem::path>> scanDirectoryRootNames(
        const std::vector<std::filesystem::path>& entries,
        const std::map<std::string, CacheIndexEntry>& interfaceIndex) {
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

    std::map<std::string, std::vector<std::filesystem::path>> scanModuleNames(
        const std::vector<std::string>& names,
        const std::vector<std::filesystem::path>& directories,
        const std::map<std::string, CacheIndexEntry>& interfaceIndex) {
        std::map<std::string, std::vector<std::filesystem::path>> out;
        if (names.empty()) return out;
        for (const std::filesystem::path& directory : directories) {
            std::vector<std::filesystem::path> entries;
            std::error_code ec;
            const std::filesystem::path dir = directory.empty() ? std::filesystem::path(".") : directory;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, ec)) {
                std::error_code ignored;
                if (entry.path().extension() == ".rp" && entry.is_regular_file(ignored)) entries.push_back(entry.path());
            }
            std::sort(entries.begin(), entries.end());
            const auto roots = scanDirectoryRootNames(entries, interfaceIndex);
            for (const std::string& name : names) {
                const auto it = roots.find(name);
                if (it == roots.end()) continue;
                std::vector<std::filesystem::path>& slot = out[name];
                slot.insert(slot.end(), it->second.begin(), it->second.end());
            }
        }
        for (auto& [name, paths] : out) {
            (void)name;
            std::sort(paths.begin(), paths.end());
            paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
        }
        return out;
    }

}  // namespace rp::modules
