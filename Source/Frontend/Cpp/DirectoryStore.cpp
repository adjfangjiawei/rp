// 目录发现映射的落盘表示：映射文件（根模块名→声明文件）的读写。声明见 ModuleInternal.h；
// 目录条目收集与指纹（文件名+size+mtime 的 FNV 摘要）在 Discovery.cpp 的 directoryFacts 单遍实现。
#include "ModuleInternal.h"

namespace rp::modules {

        std::map<std::filesystem::path, DirectoryMap> readDirectoryMapsFile() {
            std::map<std::filesystem::path, DirectoryMap> result;
            std::string text;
            if (!readTextFile(configCacheDir() / "directory.tsv", text)) return result;
            std::istringstream input(text);
            std::string line;
            while (std::getline(input, line)) {
                if (line.empty()) continue;
                std::vector<std::string> fields;
                size_t begin = 0;
                while (true) {
                    const size_t tab = line.find('\t', begin);
                    fields.push_back(line.substr(begin, tab == std::string::npos ? std::string::npos : tab - begin));
                    if (tab == std::string::npos) break;
                    begin = tab + 1;
                }
                if (fields.size() != 4) continue;
                DirectoryMap& map = result[std::filesystem::path(fields[0])];
                map.fingerprint = fields[1];
                if (fields[3] != "-" && !fields[3].empty()) {
                    std::vector<std::filesystem::path> files;
                    size_t at = 0;
                    while (at <= fields[3].size()) {
                        const size_t comma = fields[3].find(',', at);
                        files.push_back(fields[3].substr(at, comma == std::string::npos ? std::string::npos : comma - at));
                        if (comma == std::string::npos) break;
                        at = comma + 1;
                    }
                    map.roots[fields[2]] = std::move(files);
                }
            }
            return result;
        }

        void writeDirectoryMapsFile(const std::map<std::filesystem::path, DirectoryMap>& maps) {
            const std::filesystem::path path = configCacheDir() / "directory.tsv";
            try {
                FileLock lock(path.string() + ".lock");
                std::map<std::filesystem::path, DirectoryMap> merged = readDirectoryMapsFile();  // 锁内合并其他进程的目录
                for (const auto& [directory, map] : maps) merged[directory] = map;
                std::string text;
                for (const auto& [directory, map] : merged) {
                    for (const auto& [root, files] : map.roots) {
                        std::string joined = "-";
                        if (!files.empty()) {
                            joined.clear();
                            for (size_t i = 0; i < files.size(); ++i) {
                                if (i) joined += ",";
                                joined += files[i].string();
                            }
                        }
                        text += directory.string() + "\t" + map.fingerprint + "\t" + root + "\t" + joined + "\n";
                    }
                }
                writeAtomicUnlocked(path, text);
            } catch (...) {
            }
        }

}  // namespace rp::modules
