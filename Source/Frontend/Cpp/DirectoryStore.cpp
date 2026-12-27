// 目录发现映射的落盘表示：目录 .rp 条目收集、指纹（文件名+size+mtime 的 FNV 摘要）
// 与映射文件（根模块名→声明文件）的读写。声明见 ModuleInternal.h；进程内缓存与发现逻辑在 Discovery.cpp。
#include "ModuleInternal.h"

namespace rp::modules {

        std::vector<std::filesystem::path> directoryRpEntries(const std::filesystem::path& directory) {
            std::vector<std::filesystem::path> entries;
            std::error_code error;
            const std::filesystem::path dir = directory.empty() ? std::filesystem::path(".") : directory;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, error)) {
                std::error_code ignored;
                if (entry.path().extension() == ".rp" && entry.is_regular_file(ignored)) entries.push_back(entry.path());
            }
            // 条目均为该目录直属文件: 全路径原生串序与(文件名, 全路径)序一致, 且免每比较分配
            std::sort(entries.begin(), entries.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
                return a.native() < b.native();
            });
            return entries;
        }

        std::string directoryFingerprint(const std::vector<std::filesystem::path>& entries) {
            // 与旧拼接整串逐字节等价地流式喂哈希: 文件名 \t size \t mtime \n 逐条追加
            uint64_t hash = 14695981039346656037ULL;
            std::string number;
            for (const std::filesystem::path& entry : entries) {
                uint64_t size = 0;
                const unsigned long long mtime = statMtimeTicks(entry, &size);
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
            return fnvHex(hash);
        }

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
