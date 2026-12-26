#include "Module.h"

#include "Lexer.h"
#include "Parser.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace rp::modules {

    namespace {

        std::string joinParts(const std::vector<std::string>& parts, size_t count) {
            std::string result;
            for (size_t i = 0; i < count; ++i) {
                if (i) result += ".";
                result += parts[i];
            }
            return result;
        }

        std::vector<std::string> splitDotted(const std::string& dotted) {
            std::vector<std::string> parts;
            size_t begin = 0;
            while (begin <= dotted.size()) {
                const size_t dot = dotted.find('.', begin);
                parts.push_back(dotted.substr(begin, dot == std::string::npos ? std::string::npos : dot - begin));
                if (dot == std::string::npos) break;
                begin = dot + 1;
            }
            return parts;
        }

        uint64_t fnvMix(uint64_t hash, std::string_view text) {
            for (const unsigned char c : text) {
                hash ^= c;
                hash *= 1099511628211ULL;
            }
            return hash;
        }

        std::string fnvHex(uint64_t hash) {
            char buffer[17];
            std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);
            return buffer;
        }

        std::string configHashHex() { return fnvHex(fnvMix(14695981039346656037ULL, "rp-module-interface-v5|rpc-2")); }

        std::filesystem::path configCacheDir() { return cacheDirectory() / configHashHex(); }

        std::string describeLocation(const Location& location) {
            return location.file + ":" + std::to_string(location.line) + ":" + std::to_string(location.col);
        }

        unsigned long long statMtimeTicks(const std::filesystem::path& path, uint64_t* sizeOut = nullptr) {
            std::error_code error;
            if (sizeOut) {
                const auto size = std::filesystem::file_size(path, error);
                *sizeOut = error ? 0 : (uint64_t)size;
            }
            const auto written = std::filesystem::last_write_time(path, error);
            return error ? 0ULL : (unsigned long long)written.time_since_epoch().count();
        }

        bool readTextFile(const std::filesystem::path& path, std::string& out) {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input) return false;
            const std::streampos end = input.tellg();
            if (end < 0) return false;
            out.resize(static_cast<size_t>(end));
            input.seekg(0);
            if (end > 0 && !input.read(out.data(), static_cast<std::streamsize>(end))) return false;
            return true;
        }

        // 调用方须已持 FileLock(path + ".lock")；临时文件带 pid+计数，rename 原子替换
        bool writeAtomicUnlocked(const std::filesystem::path& path, const std::string& content) {
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            static std::atomic<unsigned long long> counter{0};
            const std::filesystem::path temp(path.string() + ".tmp." + std::to_string(::getpid()) + "." +
                                             std::to_string(counter.fetch_add(1)));
            {
                std::ofstream output(temp, std::ios::binary | std::ios::trunc);
                if (!output) return false;
                output << content;
                output.flush();
                if (!output) {
                    std::error_code ignored;
                    std::filesystem::remove(temp, ignored);
                    return false;
                }
            }
            std::filesystem::rename(temp, path, error);
            if (error) {
                std::error_code ignored;
                std::filesystem::remove(temp, ignored);
                return false;
            }
            return true;
        }

        bool writeAtomic(const std::filesystem::path& path, const std::string& content) {
            try {
                FileLock lock(path.string() + ".lock");  // 每输出咨询锁：并发写同输出时串行化
                return writeAtomicUnlocked(path, content);
            } catch (...) {
                return false;
            }
        }

        struct NamedDecl {
            std::string segment;
            int parent = -1;
            int line = 1;
            int col = 1;
            std::map<std::string, DeclaredChild> children;
        };

        struct InterfaceData {
            std::string stem;
            std::string content;
            uint64_t size = 0;
            unsigned long long mtime = 0;
            std::vector<NamedDecl> modules;
            std::vector<Action> actions;
        };

        // 接口 v3 分段格式：头段（版本/配置/内容/账本/索引条数）→索引段（每条记录的
        //  kind/key/偏移/长度/校验，索引段整体校验）→记录段（module/action 各一行）。
        // 读取走三阶段：头校验→索引校验→按索引偏移逐条读记录，不再整文件切行解析。
        std::string serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            std::vector<std::string> records;
            for (const DeclaredModule& decl : parsed.declared) {
                std::string children;
                for (const auto& [childName, child] : decl.children) {
                    if (!children.empty()) children += ",";
                    children += childName + ":" + (child.exported ? "1" : "0") + ":" + std::to_string(child.line) + ":" +
                                std::to_string(child.col);
                }
                if (children.empty()) children = "-";
                records.push_back("module " + std::to_string(decl.parent) + " " + decl.segment + " " + std::to_string(decl.line) + " " +
                                  std::to_string(decl.col) + " " + children);
            }
            for (const Action& action : parsed.actions) {
                if (action.isImport) {
                    records.push_back("action import " + std::to_string(action.import.location.line) + " " +
                                      std::to_string(action.import.location.col) + " " +
                                      (action.import.bindName.empty() ? "-" : action.import.bindName) + " " +
                                      joinParts(action.import.parts, action.import.parts.size()));
                } else {
                    records.push_back("action unimport " + std::to_string(action.unimport.location.line) + " " +
                                      std::to_string(action.unimport.location.col) + " " +
                                      joinParts(action.unimport.parts, action.unimport.parts.size()));
                }
            }
            std::vector<std::string> checksums;
            for (const std::string& record : records) checksums.push_back(fnvHex(fnvMix(14695981039346656037ULL, record + "\n")));

            std::string header;
            header += "rp-module-interface 5\nconfig " + configHashHex() + "\ncontent " + contentHash + "\nstem " + parsed.stem +
                      "\nledger " + std::to_string(size) + " " + std::to_string(mtime) + " " + contentHash + "\nindex " +
                      std::to_string(records.size()) + "\n";
            const std::string checksumLine = "index-checksum 0000000000000000\n";
            const std::string recordsLine = "records\n";
            const size_t moduleCount = parsed.declared.size();
            auto indexLine = [&](size_t i, uint64_t offset) {
                if (i < moduleCount) {
                    return "module " + std::to_string(i) + " " + std::to_string(offset) + " " +
                           std::to_string(records[i].size() + 1) + " " + checksums[i] + "\n";
                }
                return "action " + std::to_string(i - moduleCount) + " " + std::to_string(offset) + " " +
                       std::to_string(records[i].size() + 1) + " " + checksums[i] + "\n";
            };
            std::vector<uint64_t> offsets(records.size(), 0);
            for (int iteration = 0; iteration < 32; ++iteration) {
                uint64_t position = header.size() + checksumLine.size() + recordsLine.size();
                for (size_t i = 0; i < records.size(); ++i) position += indexLine(i, offsets[i]).size();
                std::vector<uint64_t> next(records.size(), 0);
                uint64_t current = position;
                for (size_t i = 0; i < records.size(); ++i) {
                    next[i] = current;
                    current += records[i].size() + 1;
                }
                if (next == offsets) break;
                offsets = next;
            }
            std::string indexSection;
            for (size_t i = 0; i < records.size(); ++i) indexSection += indexLine(i, offsets[i]);
            const std::string consumed = header + indexSection;
            std::string text = consumed + "index-checksum " + fnvHex(fnvMix(14695981039346656037ULL, consumed)) + "\n" + recordsLine;
            for (const std::string& record : records) text += record + "\n";
            return text;
        }

        // 接口读取（mmap）：文件映射后按头→索引→记录三阶段在视图上前进，
        // 记录只按索引偏移取其字节范围并逐条校验；未被索引的字节不触碰（由 OS 按页换入）。
        bool readInterface(const std::filesystem::path& path, InterfaceData& data) {
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return false;
            struct stat info {};
            if (::fstat(fd, &info) != 0 || info.st_size <= 0) {
                ::close(fd);
                return false;
            }
            const size_t size = (size_t)info.st_size;
            void* mapped = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (mapped == MAP_FAILED) {
                ::close(fd);
                return false;
            }
            struct MappingGuard {
                void* address;
                size_t length;
                int fd;
                ~MappingGuard() {
                    ::munmap(address, length);
                    ::close(fd);
                }
            } guard{mapped, size, fd};
            const std::string_view whole(static_cast<const char*>(mapped), size);
            data = InterfaceData{};
            const auto splitTokens = [](std::string_view text) {
                std::vector<std::string_view> parts;
                size_t i = 0;
                while (i < text.size()) {
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) ++i;
                    if (i >= text.size()) break;
                    const size_t begin = i;
                    while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') ++i;
                    parts.push_back(text.substr(begin, i - begin));
                }
                return parts;
            };
            const auto parseULL = [](std::string_view text) { return std::stoull(std::string(text)); };
            const auto parseInt = [](std::string_view text) { return std::stoi(std::string(text)); };
            size_t cursor = 0;
            auto nextLine = [&]() -> std::string_view {
                if (cursor >= whole.size()) return {};
                const size_t newline = whole.find('\n', cursor);
                if (newline == std::string_view::npos) return {};
                std::string_view line = whole.substr(cursor, newline - cursor);
                cursor = newline + 1;
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                return line;
            };
            struct IndexEntry {
                bool module = false;
                std::string key;
                uint64_t offset = 0;
                uint64_t length = 0;
                std::string checksum;
            };
            std::vector<IndexEntry> entries;
            try {
                std::string_view line = nextLine();  // 阶段一：头（只读视图头部若干行）
                if (line != "rp-module-interface 5") return false;
                line = nextLine();
                const auto config = splitTokens(line);
                if (config.size() != 2 || config[0] != "config" || config[1] != configHashHex()) return false;
                line = nextLine();
                const auto content = splitTokens(line);
                if (content.size() != 2 || content[0] != "content") return false;
                data.content = std::string(content[1]);
                line = nextLine();
                const auto stemLine = splitTokens(line);
                if (stemLine.size() != 2 || stemLine[0] != "stem") return false;
                data.stem = std::string(stemLine[1]);
                line = nextLine();
                const auto ledger = splitTokens(line);
                if (ledger.size() != 4 || ledger[0] != "ledger" || ledger[3] != data.content) return false;
                data.size = parseULL(ledger[1]);
                data.mtime = parseULL(ledger[2]);
                line = nextLine();
                const auto index = splitTokens(line);
                if (index.size() != 2 || index[0] != "index") return false;
                const unsigned long long count = parseULL(index[1]);
                for (unsigned long long i = 0; i < count; ++i) {  // 阶段二：索引（整体校验在下方）
                    line = nextLine();
                    const auto t = splitTokens(line);
                    if (t.size() != 5 || (t[0] != "module" && t[0] != "action")) return false;
                    IndexEntry entry;
                    entry.module = t[0] == "module";
                    entry.key = std::string(t[1]);
                    entry.offset = parseULL(t[2]);
                    entry.length = parseULL(t[3]);
                    entry.checksum = std::string(t[4]);
                    entries.push_back(std::move(entry));
                }
                const size_t beforeChecksum = cursor;
                line = nextLine();
                const auto checksum = splitTokens(line);
                if (checksum.size() != 2 || checksum[0] != "index-checksum" ||
                    checksum[1] != fnvHex(fnvMix(14695981039346656037ULL, whole.substr(0, beforeChecksum))))
                    return false;
                line = nextLine();
                if (line != "records") return false;
                for (const IndexEntry& entry : entries) {  // 阶段三：按索引偏移读记录字节并验每条校验
                    if (entry.offset > size || entry.length > size - (size_t)entry.offset) return false;
                    const std::string_view record = whole.substr((size_t)entry.offset, (size_t)entry.length);
                    if (fnvHex(fnvMix(14695981039346656037ULL, record)) != entry.checksum) return false;
                    const auto t = splitTokens(record);
                    if (entry.module) {
                        if (t.size() != 6 || t[0] != "module") return false;
                        if (parseULL(std::string_view(entry.key)) != data.modules.size()) return false;
                        NamedDecl decl;
                        decl.parent = parseInt(t[1]);
                        if (decl.parent < -1 || decl.parent >= (int)data.modules.size()) return false;
                        decl.segment = std::string(t[2]);
                        decl.line = parseInt(t[3]);
                        decl.col = parseInt(t[4]);
                        if (t[5] != "-") {
                            const std::string_view spec = t[5];
                            size_t begin = 0;
                            while (begin < spec.size()) {
                                const size_t comma = spec.find(',', begin);
                                const std::string_view item =
                                    spec.substr(begin, comma == std::string_view::npos ? std::string_view::npos : comma - begin);
                                const size_t c1 = item.find(':');
                                const size_t c2 = c1 == std::string_view::npos ? std::string_view::npos : item.find(':', c1 + 1);
                                const size_t c3 = c2 == std::string_view::npos ? std::string_view::npos : item.find(':', c2 + 1);
                                if (c1 == std::string_view::npos || c2 == std::string_view::npos || c3 == std::string_view::npos)
                                    return false;
                                const std::string_view flag = item.substr(c1 + 1, c2 - c1 - 1);
                                if (flag != "0" && flag != "1") return false;
                                DeclaredChild child;
                                child.exported = flag == "1";
                                child.line = parseInt(item.substr(c2 + 1, c3 - c2 - 1));
                                child.col = parseInt(item.substr(c3 + 1));
                                decl.children[std::string(item.substr(0, c1))] = child;
                                if (comma == std::string_view::npos) break;
                                begin = comma + 1;
                            }
                        }
                        data.modules.push_back(std::move(decl));
                    } else if (t.size() >= 2 && t[0] == "action" && t[1] == "import") {
                        if (t.size() != 6) return false;
                        Action action;
                        action.isImport = true;
                        action.import.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.import.bindName = t[4] == "-" ? "" : std::string(t[4]);
                        action.import.parts = splitDotted(std::string(t[5]));
                        data.actions.push_back(std::move(action));
                    } else if (t.size() >= 2 && t[0] == "action" && t[1] == "unimport") {
                        if (t.size() != 5) return false;
                        Action action;
                        action.isImport = false;
                        action.unimport.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.unimport.parts = splitDotted(std::string(t[4]));
                        data.actions.push_back(std::move(action));
                    } else {
                        return false;
                    }
                }
            } catch (...) {
                return false;
            }
            return true;
        }

        std::map<std::string, CacheIndexEntry> readIndex(const std::filesystem::path& path) {
            std::map<std::string, CacheIndexEntry> result;
            std::string text;
            if (!readTextFile(path, text)) return result;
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
                try {
                    result[fields[0]] = {fields[1], std::stoull(fields[2]), std::stoull(fields[3])};
                } catch (...) {
                }
            }
            return result;
        }

        void writeIndex(const std::filesystem::path& path, const std::map<std::string, CacheIndexEntry>& index) {
            try {
                FileLock lock(path.string() + ".lock");
                std::map<std::string, CacheIndexEntry> merged = readIndex(path);  // 锁内合并，避免并发进程丢条目
                for (const auto& [key, entry] : index) merged[key] = entry;
                std::string text;
                for (const auto& [key, entry] : merged) {
                    text += key + "\t" + entry.content + "\t" + std::to_string(entry.size) + "\t" + std::to_string(entry.mtime) + "\n";
                }
                writeAtomicUnlocked(path, text);
            } catch (...) {
            }
        }

        // ---- 目录指纹与持久发现映射 ----
        // 指纹只用 stat（文件名+size+mtime），不读文件内容。指纹不变时直接用持久映射
        // （根名->声明文件）定位候选，不重扫目录、不 peek；指纹变化才重扫，且只 peek 模块声明行。

        std::vector<std::filesystem::path> directoryRpEntries(const std::filesystem::path& directory) {
            std::vector<std::filesystem::path> entries;
            std::error_code error;
            const std::filesystem::path dir = directory.empty() ? std::filesystem::path(".") : directory;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, error)) {
                std::error_code ignored;
                if (entry.path().extension() == ".rp" && entry.is_regular_file(ignored)) entries.push_back(entry.path());
            }
            std::sort(entries.begin(), entries.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
                return a.filename().string() != b.filename().string() ? a.filename().string() < b.filename().string()
                                                                       : a.string() < b.string();
            });
            return entries;
        }

        std::string directoryFingerprint(const std::vector<std::filesystem::path>& entries) {
            std::string facts;
            for (const std::filesystem::path& entry : entries) {
                uint64_t size = 0;
                const unsigned long long mtime = statMtimeTicks(entry, &size);
                facts += entry.filename().string() + "\t" + std::to_string(size) + "\t" + std::to_string(mtime) + "\n";
            }
            return fnvHex(fnvMix(14695981039346656037ULL, facts));
        }

        // 只 peek 顶层 module 声明的名字（嵌套 module 的根名取最外层），不做语法解析
        std::set<std::string> peekTopLevelRoots(const std::string& source, const std::string& display) {
            std::set<std::string> roots;
            const std::vector<Token> tokens = tokenize(source, display);
            int depth = 0;
            for (size_t i = 0; i < tokens.size(); ++i) {
                const Token& token = tokens[i];
                if (token.kind == Token::Word && token.text == "module" && depth == 0 && i + 2 < tokens.size() &&
                    tokens[i + 1].kind == Token::Word && tokens[i + 2].kind == Token::Symbol && tokens[i + 2].text == "{") {
                    roots.insert(tokens[i + 1].text);
                }
                if (token.kind == Token::Symbol && token.text == "{") ++depth;
                if (token.kind == Token::Symbol && token.text == "}" && depth > 0) --depth;
            }
            return roots;
        }

        std::map<std::string, std::vector<std::filesystem::path>> scanDirectoryRoots(
            const std::vector<std::filesystem::path>& entries, const std::map<std::string, CacheIndexEntry>& interfaceIndex) {
            std::map<std::string, std::vector<std::filesystem::path>> roots;
            for (const std::filesystem::path& entry : entries) {
                std::error_code error;
                const std::filesystem::path canon = std::filesystem::canonical(entry, error);
                const std::filesystem::path key = error ? entry : canon;
                std::set<std::string> names;
                std::string source;
                if (readTextFile(entry, source)) {
                    names = peekTopLevelRoots(source, entry.lexically_normal().string());
                } else {
                    // 源码不可读时用已索引接口的模块段作提示，实际加载由 loadParsed 校验
                    const auto idx = interfaceIndex.find(key.string());
                    if (idx != interfaceIndex.end()) {
                        InterfaceData data;
                        if (readInterface(configCacheDir() / (idx->second.content + ".rpmod"), data) && data.stem == key.stem().string()) {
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

    }  // namespace

    void mergeChildModule(NamedModule& module, const std::string& childName, const std::string& childFull, bool exported,
                          const Location& declaration) {
        const auto existing = module.childExported.find(childName);
        if (existing != module.childExported.end() && existing->second != exported) {
            const auto loc = module.childDeclLocations.find(childName);
            const std::string previous = loc == module.childDeclLocations.end()
                                             ? "声明位置未知"
                                             : "在 " + describeLocation(loc->second) + " 声明";
            const size_t dot = childFull.rfind('.');
            const std::string parentFull = dot == std::string::npos ? childFull : childFull.substr(0, dot);
            throw Error(declaration, "子模块 '" + parentFull + "." + childName + "' 导出标志冲突：此前" + previous + "为" +
                                         (existing->second ? "导出" : "私有") + "，此处声明为" + (exported ? "导出" : "私有") +
                                         "，不能合并");
        }
        module.children.insert(childName);
        module.childExported[childName] = exported;
        if (!module.childDeclLocations.count(childName)) module.childDeclLocations[childName] = declaration;
    }

    FileLock::FileLock(const std::filesystem::path& lockPath) {
        std::error_code error;
        if (lockPath.has_parent_path()) std::filesystem::create_directories(lockPath.parent_path(), error);
        fd = ::open(lockPath.c_str(), O_CREAT | O_RDWR, 0644);
        if (fd < 0 || ::flock(fd, LOCK_EX) != 0) {
            const int saved = errno;
            if (fd >= 0) ::close(fd);
            fd = -1;
            throw std::runtime_error("不能建立缓存锁 " + lockPath.string() + "：" + std::strerror(saved));
        }
    }

    FileLock::~FileLock() {
        if (fd >= 0) {
            ::flock(fd, LOCK_UN);
            ::close(fd);
        }
    }

    // ---------------- System ----------------

    std::filesystem::path System::canonical(const std::filesystem::path& path) const {
        std::error_code error;
        std::filesystem::path result = std::filesystem::canonical(path, error);
        if (error) result = std::filesystem::absolute(path, error).lexically_normal();
        return result;
    }

    void System::ensureInterfaceIndexLoaded() {
        if (interfaceIndexLoaded) return;
        interfaceIndex = readIndex(configCacheDir() / "index.tsv");
        interfaceIndexLoaded = true;
    }

    void System::ensureDirectoryMapsLoaded() {
        if (directoryMapsLoaded) return;
        directoryMaps = readDirectoryMapsFile();
        directoryMapsLoaded = true;
    }

    void System::persistDirectoryMaps() { writeDirectoryMapsFile(directoryMaps); }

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

    ResolvedFile& System::loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display) {
        const auto existing = resolvedFiles.find(canonicalPath);
        if (existing != resolvedFiles.end()) return existing->second;
        const std::string stem = canonicalPath.stem().string();
        std::error_code ec;
        const auto status = std::filesystem::status(canonicalPath, ec);
        uint64_t fileSize = 0;
        unsigned long long mtime = 0;
        if (!ec && status.type() == std::filesystem::file_type::regular) {
            const auto sz = std::filesystem::file_size(canonicalPath, ec);
            if (!ec) fileSize = (uint64_t)sz;
            const auto wt = std::filesystem::last_write_time(canonicalPath, ec);
            if (!ec) mtime = (unsigned long long)wt.time_since_epoch().count();
        }
        const std::filesystem::path cfgDir = configCacheDir();
        ensureInterfaceIndexLoaded();
        InterfaceData data;
        bool hit = false;
        std::string hitHash;
        std::string source;
        const auto idx = interfaceIndex.find(canonicalPath.string());
        if (idx != interfaceIndex.end()) {  // 先按 stat 账本命中：不读源码、不词法、不解析
            if (readInterface(cfgDir / (idx->second.content + ".rpmod"), data) && data.stem == stem &&
                data.size == fileSize && idx->second.size == fileSize && idx->second.mtime == mtime && data.content == idx->second.content) {
                hit = true;
                hitHash = idx->second.content;
            }
        }
        std::string contentHash;
        if (!hit) {
            std::ifstream input(canonicalPath, std::ios::binary);
            if (!input) throw Error(location, "找不到模块 " + display);
            source.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            contentHash = fnvHex(fnvMix(14695981039346656037ULL, source));
            if (readInterface(cfgDir / (contentHash + ".rpmod"), data) && data.stem == stem &&
                data.size == source.size() && data.content == contentHash) {  // 内容哈希命中（mtime 变了也认）
                hit = true;
                hitHash = contentHash;
            }
        }
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = stem;
        if (hit) {
            loaded.parsed.source = source;
            loaded.parsed.contentHash = hitHash;
            loaded.parsed.actions = data.actions;
            for (auto& action : loaded.parsed.actions) {
                Location& loc = action.isImport ? action.import.location : action.unimport.location;
                loc.file = display;
            }
            std::vector<std::string> fulls;
            fulls.reserve(data.modules.size());
            for (const auto& decl : data.modules) {
                std::string full;
                if (decl.parent >= 0) {
                    full = fulls[(size_t)decl.parent];
                    full += '.';
                }
                full += decl.segment;
                fulls.push_back(std::move(full));
                const std::string& fullRef = fulls.back();
                DeclaredModule record;
                record.segment = decl.segment;
                record.parent = decl.parent;
                record.line = decl.line;
                record.col = decl.col;
                record.children = decl.children;
                loaded.parsed.declared.push_back(record);
                NamedModule& module = named[fullRef];
                module.declLine = decl.line;
                module.declCol = decl.col;
                module.files.insert(canonicalPath);
                for (const auto& [childName, child] : decl.children) {
                    mergeChildModule(module, childName, fullRef + "." + childName, child.exported, {display, child.line, child.col});
                }
            }
            if (idx == interfaceIndex.end() || idx->second.mtime != mtime || idx->second.content != hitHash) {
                interfaceIndex[canonicalPath.string()] = {hitHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 延迟落盘：resolve 结束统一写，避免每文件全量重写 O(N^2)
            }
        } else {
            loaded.parsed.source = source;
            loaded.parsed.contentHash = contentHash;
            const std::vector<Token> tokens = tokenize(source, display);
            parseModuleFile(tokens, loaded.parsed, named);
            try {  // 接口落盘失败不影响本次编译，只损失下次命中
                const std::string text = serializeInterface(loaded.parsed, contentHash, source.size(), mtime);
                writeAtomic(cfgDir / (contentHash + ".rpmod"), text);
                interfaceIndex[canonicalPath.string()] = {contentHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 同上，延迟到 resolve 结束一次落盘
            } catch (...) {
            }
        }
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        (void)inserted;
        return it->second;
    }

    void System::addArgumentFile(const std::filesystem::path& path) {
        const std::filesystem::path canon = canonical(path);
        const bool isMain = argumentFiles.empty();
        loadParsed(canon, {path.lexically_normal().string(), 1, 1}, path.lexically_normal().string());
        argumentFiles.push_back(canon);
        if (isMain) mainFile = canon;
    }

    void System::attachModuleFile(const std::string& dotted, const std::filesystem::path& file) {
        if (named.count(dotted)) return;
        const std::vector<std::string> parts = splitDotted(dotted);
        for (size_t i = 0; i < parts.size(); ++i) {
            const std::string prefix = joinParts(parts, i + 1);
            if (!named.count(prefix)) {
                NamedModule module;
                if (i + 1 == parts.size()) {
                    module.files.insert(file);
                }
                named[prefix] = module;
            }
            if (i > 0) {
                NamedModule& parent = named[joinParts(parts, i)];
                mergeChildModule(parent, parts[i], prefix, true, {file.string(), 1, 1});
            }
        }
    }

    bool System::ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location) {
        if (named.count(dotted)) return true;
        const std::vector<std::string> parts = splitDotted(dotted);
        std::error_code error;
        for (const std::filesystem::path& argument : argumentFiles) {
            if (argument == fromFile && fromFile != mainFile) break;  // 模块只能用排在它前面的文件里声明的
            loadParsed(argument, location, argument.string());
            if (named.count(dotted)) return true;
        }
        if (named.count(dotted)) return true;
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
            if (named.count(dotted)) return true;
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
        auto tryFiles = [&](const std::vector<std::filesystem::path>& files) {
            for (const std::filesystem::path& file : files) {
                if (file == fromFile || resolvedFiles.count(file)) continue;
                try {
                    loadParsed(file, location, file.lexically_normal().string());
                } catch (const Error& caught) {
                    if (!failure) failure = caught;
                }
                if (named.count(dotted)) return true;
            }
            return named.count(dotted) != 0;
        };
        bool rebuilt = false;
        const auto mapped = directoryMaps.find(dirKey);
        if (mapped != directoryMaps.end() && mapped->second.fingerprint == fingerprint) {
            const auto rit = mapped->second.roots.find(parts[0]);
            if (rit == mapped->second.roots.end()) {
                if (haveLeaf) {
                    attachModuleFile(dotted, leaf);
                    return true;
                }
                return false;
            }
            if (tryFiles(rit->second)) return true;
            directoryMaps.erase(mapped);  // 映射与实际不符（如 stat 未变的内容替换）：作废后重扫一次
        }
        if (!rebuilt) {
            rebuilt = true;
            DirectoryMap fresh;
            fresh.fingerprint = fingerprint;
            fresh.roots = scanDirectoryRoots(dirEntries, interfaceIndex);
            directoryMaps[dirKey] = fresh;
            persistDirectoryMaps();
            const auto rit = fresh.roots.find(parts[0]);
            if (rit != fresh.roots.end() && tryFiles(rit->second)) return true;
        }
        if (named.count(dotted)) return true;
        if (haveLeaf) {
            attachModuleFile(dotted, leaf);
            return true;
        }
        if (failure) throw *failure;
        return false;
    }

    void System::validatePublicChain(const std::vector<std::string>& parts, const Location& location) const {
        auto it = named.find(parts[0]);
        if (it == named.end()) throw Error(location, "找不到模块 " + parts[0]);
        const NamedModule* definition = &it->second;
        std::string prefix = parts[0];
        for (size_t i = 1; i < parts.size(); ++i) {
            const std::string full = prefix + "." + parts[i];
            const auto child = definition->children.find(parts[i]);
            const auto nested = named.find(full);
            if (child == definition->children.end() || nested == named.end()) {
                throw Error(location, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            if (!definition->childExported.at(parts[i])) {
                const auto declared = definition->childDeclLocations.find(parts[i]);
                if (declared != definition->childDeclLocations.end()) {
                    throw Error(declared->second, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入（声明在 " +
                                                      describeLocation(declared->second) + "，导入在 " + describeLocation(location) + "）");
                }
                throw Error(location, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            definition = &nested->second;
            prefix = full;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(const std::string& full) const {
        // 不在此去重：前缀文件集可能有交叠，去重由 finishImport 的哈希索引完成；
        // 此处只按前缀顺序拼接（每文件一次路径拷贝），避免逐条 import 重建排序集合。
        std::vector<std::filesystem::path> result;
        const std::vector<std::string> parts = splitDotted(full);
        for (size_t i = 1; i <= parts.size(); ++i) {
            const auto it = named.find(joinParts(parts, i));
            if (it != named.end()) result.insert(result.end(), it->second.files.begin(), it->second.files.end());
        }
        return result;
    }

    void System::finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location) {
        for (const std::filesystem::path& dep : pending.deps) {
            if (file.parsed.directDepsSet.insert(dep).second) file.parsed.directDeps.push_back(dep);
        }
        const auto existing = file.bindings.find(pending.bindName);
        if (existing != file.bindings.end() && !(existing->second == pending.binding)) {
            throw Error(location, "'" + pending.bindName + "' 已定义");
        }
        file.bindings[pending.bindName] = pending.binding;
        file.removed.erase(pending.bindName);
    }

    bool System::processImportStep(ResolvedFile& file, const ImportRequest& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        const std::filesystem::path directory = file.parsed.path.parent_path();
        if (request.parts.size() == 1) {
            const std::filesystem::path candidate = directory / (request.parts[0] + ".rp");
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) {
                depCanon = canonical(candidate);
                loadParsed(depCanon, request.location, candidate.lexically_normal().string());
                depLocation = request.location;
                pending.binding = {false, depCanon, ""};
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            if (ensureNamed(request.parts[0], file.parsed.path, request.location)) {
                pending.binding = {true, {}, request.parts[0]};
                pending.deps = collectNamedFiles(request.parts[0]);
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                finishImport(file, pending, request.location);
                return true;
            }
            // 给出原来的“找不到”报错：loadParsed 对不存在的文件抛错；文件存在则 resolve 后结束本条
            depCanon = canonical(candidate);
            loadParsed(depCanon, request.location, candidate.lexically_normal().string());
            depLocation = request.location;
            pending.noop = true;
            return false;
        }
        const std::string dotted = joinParts(request.parts, request.parts.size());
        if (!ensureNamed(dotted, file.parsed.path, request.location)) {
            throw Error(request.location, "找不到模块 " + dotted);
        }
        validatePublicChain(request.parts, request.location);
        pending.deps = collectNamedFiles(dotted);
        if (request.bindName.empty()) {
            pending.bindName = request.parts[0];
            pending.binding = {true, {}, request.parts[0]};
        } else {
            pending.bindName = request.bindName;
            pending.binding = {true, {}, dotted};
        }
        finishImport(file, pending, request.location);
        return true;
    }

    void System::processUnimport(ResolvedFile& file, const UnimportRequest& request) {
        const std::vector<std::string>& parts = request.parts;
        if (parts.size() == 1) {
            const auto it = file.bindings.find(parts[0]);
            if (it == file.bindings.end()) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(it);
            file.removed.insert(parts[0]);
            return;
        }
        const auto root = file.bindings.find(parts[0]);
        if (root == file.bindings.end()) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->second.named) {
            std::string full = root->second.full;
            for (size_t i = 1; i < parts.size(); ++i) {
                const NamedModule& definition = named.at(full);
                const bool exists = definition.children.count(parts[i]) != 0;
                if (!exists) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                if (i + 1 < parts.size()) full += "." + parts[i];
                prefix += "." + parts[i];
            }
        } else {
            throw Error(request.location, "'" + parts[0] + "' 中没有 '" + parts[1] + "'，不能 unimport");
        }
        file.removedPaths.insert(joinParts(parts, parts.size()));
    }

    void System::resolveFile(const std::filesystem::path& canonicalPath, const Location& location) {
        // 显式栈迭代解析（与 Parser 的深嵌套处理同一策略）：导入链上万层时
        // 递归 resolveFile 会爆栈（benchmark chain_5000 实测 SIGSEGV）。
        struct Frame {
            std::filesystem::path path;
            std::vector<Action> actions;
            size_t next = 0;
            bool started = false;
            bool hasPending = false;
            ImportPending pending;
            Location pendingLocation{};
        };
        std::vector<Frame> stack;
        const auto pushFrame = [&](const std::filesystem::path& path, const Location& loc) {
            if (resolved.count(path)) return false;
            if (resolving.count(path)) {
                // 环路径按在途栈截取：<环起点> -> ... -> <当前> -> <环起点>
                std::string cycle;
                const auto begin = std::find(resolvingStack.begin(), resolvingStack.end(), path);
                if (begin == resolvingStack.end()) {
                    cycle = path.string() + " -> " + path.string();
                } else {
                    for (auto it = begin; it != resolvingStack.end(); ++it) {
                        if (it != begin) cycle += " -> ";
                        cycle += it->string();
                    }
                    cycle += " -> " + path.string();
                }
                throw Error(loc, "模块互相导入，循环路径: " + cycle);
            }
            resolving.insert(path);
            resolvingStack.push_back(path);
            Frame frame;
            frame.path = path;
            frame.actions = resolvedFiles.at(path).parsed.actions;
            stack.push_back(std::move(frame));
            return true;
        };
        try {
            if (!pushFrame(canonicalPath, location)) return;
            while (!stack.empty()) {
                Frame& fr = stack.back();
                if (!fr.started) {
                    fr.started = true;
                    ResolvedFile& file = resolvedFiles.at(fr.path);
                    file.bindings.clear();
                    const bool isMain = fr.path == mainFile;
                    const auto argumentIndex = std::find(argumentFiles.begin(), argumentFiles.end(), fr.path);
                    const bool isArgument = argumentIndex != argumentFiles.end();
                    for (const std::filesystem::path& argument : argumentFiles) {
                        if (argument == fr.path) continue;
                        const bool earlier = isArgument && std::find(argumentFiles.begin(), argumentIndex, argument) != argumentIndex;
                        if (isMain || !isArgument || earlier) {
                            file.bindings[argument.stem().string()] = {false, argument, ""};
                        }
                    }
                }
                if (fr.hasPending) {
                    fr.hasPending = false;
                    const ImportPending pending = fr.pending;
                    const Location loc = fr.pendingLocation;
                    ++fr.next;
                    if (!pending.noop) finishImport(resolvedFiles.at(fr.path), pending, loc);
                    continue;
                }
                if (fr.next >= fr.actions.size()) {
                    const std::filesystem::path done = fr.path;
                    resolving.erase(done);
                    resolvingStack.pop_back();
                    resolved.insert(done);
                    stack.pop_back();
                    continue;
                }
                const Action action = fr.actions[fr.next];
                if (!action.isImport) {
                    processUnimport(resolvedFiles.at(fr.path), action.unimport);
                    ++fr.next;
                    continue;
                }
                std::filesystem::path depCanon;
                Location depLocation{};
                const bool done = processImportStep(resolvedFiles.at(fr.path), action.import, fr.pending, depCanon, depLocation);
                if (done) {
                    ++fr.next;
                    continue;
                }
                fr.hasPending = true;
                fr.pendingLocation = depLocation;
                pushFrame(depCanon, depLocation);  // 已 resolve 时返回 false：下一轮直接续跑尾部
            }
        } catch (...) {
            for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
                resolving.erase(it->path);
                if (!resolvingStack.empty() && resolvingStack.back() == it->path) resolvingStack.pop_back();
            }
            throw;
        }
    }

    void System::persistInterfaceIndex() {
        // writeIndex 内部在咨询锁内读现有索引合并后全量重写；每文件调用一次是
        // O(文件数^2) 字节读写（5000 文件实测逾百秒）。改为 resolve 结束/出错时
        // 只调用一次：合并语义不变，只是落盘粒度从单文件变为整轮运行。
        if (!interfaceIndexDirty) return;
        writeIndex(configCacheDir() / "index.tsv", interfaceIndex);
        interfaceIndexDirty = false;
    }

    void System::resolve() {
        try {
            for (const std::filesystem::path& argument : argumentFiles) {
                resolveFile(argument, {argumentFiles.front().string(), 1, 1});
            }
        } catch (...) {
            persistInterfaceIndex();
            throw;
        }
        persistInterfaceIndex();
    }

    std::vector<std::filesystem::path> System::linkOrder() const {
        std::vector<std::filesystem::path> order;
        std::set<std::filesystem::path> visited;
        const std::function<void(const std::filesystem::path&)> visit = [&](const std::filesystem::path& path) {
            if (!visited.insert(path).second) return;
            const auto it = resolvedFiles.find(path);
            if (it != resolvedFiles.end()) {
                for (const std::filesystem::path& dep : it->second.parsed.directDeps) visit(dep);
            }
            order.push_back(path);
        };
        for (const std::filesystem::path& argument : argumentFiles) visit(argument);
        return order;
    }

    const ResolvedFile& System::file(const std::filesystem::path& canonicalPath) const { return resolvedFiles.at(canonicalPath); }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto cached = keys.find(canonicalPath);
        if (cached != keys.end()) return cached->second;
        const ResolvedFile& file = resolvedFiles.at(canonicalPath);
        // 流式哈希：逐piece喂给 fnvMix，与拼整串再哈希字节序列一致，但深嵌套时
        // 不再额外物化一份 O(总全名长) 的 records 字符串。
        uint64_t hash = fnvMix(14695981039346656037ULL, "stem=" + file.parsed.stem + "\n");
        std::vector<uint64_t> fullHash(file.parsed.declared.size(), 14695981039346656037ULL);
        for (size_t di = 0; di < file.parsed.declared.size(); ++di) {
            const DeclaredModule& decl = file.parsed.declared[di];
            uint64_t fh = decl.parent >= 0 && (size_t)decl.parent < di ? fullHash[(size_t)decl.parent] : 14695981039346656037ULL;
            if (decl.parent >= 0) fh = fnvMix(fh, ".");
            fh = fnvMix(fh, decl.segment);
            fullHash[di] = fh;
            uint64_t rec = fnvMix(fh, " " + std::to_string(decl.line) + ":" + std::to_string(decl.col));
            for (const auto& [childName, child] : decl.children) {
                rec = fnvMix(rec, " " + childName + ":" + (child.exported ? "1" : "0") + ":" + std::to_string(child.line) + ":" +
                                      std::to_string(child.col));
            }
            hash = fnvMix(hash, fnvHex(rec));
        }
        for (const Action& action : file.parsed.actions) {
            if (action.isImport) {
                hash = fnvMix(hash, "import " + action.import.bindName + " " +
                                        joinParts(action.import.parts, action.import.parts.size()) + " " +
                                        std::to_string(action.import.location.line) + ":" + std::to_string(action.import.location.col) + "\n");
            } else {
                hash = fnvMix(hash, "unimport " + joinParts(action.unimport.parts, action.unimport.parts.size()) + " " +
                                        std::to_string(action.unimport.location.line) + ":" + std::to_string(action.unimport.location.col) + "\n");
            }
        }
        std::vector<std::filesystem::path> deps = file.parsed.directDeps;
        std::sort(deps.begin(), deps.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) { return a.string() < b.string(); });
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (const std::filesystem::path& dep : deps) hash = fnvMix(hash, cacheKey(dep));
        const std::string key = fnvHex(fnvMix(14695981039346656037ULL, configHashHex() + ":" + fnvHex(hash)));
        keys[canonicalPath] = key;
        return keys[canonicalPath];
    }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
