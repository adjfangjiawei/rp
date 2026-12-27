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

        size_t digits10(uint64_t value) {
            size_t n = 1;
            while (value >= 10) { value /= 10; ++n; }
            return n;
        }

        // M6 键维度（优化级、目标三元组）：配置哈希的输入，决定接口缓存目录、接口头校验与 cacheKey，
        // 从而决定对象命名。空目标只在未注入时出现（Main 注入前已解析为后端默认三元组）。
        int& keyOptLevel() { static int level = 1; return level; }
        std::string& keyTarget() { static std::string target; return target; }

        std::string configHashHex() {
            return fnvHex(fnvMix(14695981039346656037ULL,
                                 "rp-module-interface-v7|rpc-2|opt=" + std::to_string(keyOptLevel()) + "|target=" + keyTarget()));
        }

        // 接口缓存文件名: 内容哈希与文件 stem 的配对哈希(见 loadParsed 调用点说明)。
        std::string interfaceFileName(const std::string& contentHash, const std::string& stem) {
            uint64_t h = fnvMix(14695981039346656037ULL, contentHash);
            h = fnvMix(h, ":");
            h = fnvMix(h, stem);
            return fnvHex(h) + ".rpmod";
        }

        std::filesystem::path configCacheDir() { return cacheDirectory() / configHashHex(); }

        std::string describeLocation(const Location& location) {
            return location.file + ":" + std::to_string(location.line) + ":" + std::to_string(location.col);
        }

        // stat 的 mtime(ns 域) 到 filesystem::file_clock ticks 的纪元偏移：libstdc++ 的
        // file_clock 纪元不在 Unix 纪元(offset 约 204 年)，直接用 stat 秒/纳秒会与
        // 既有 index.tsv/fingerprint 中的 ticks 不一致。进程内以自身可执行文件校准一次，
        // 与平台无关（libc++ 纪元即 Unix 时偏移自然为 0）。
        long long fileClockEpochOffsetNs() {
            static const long long offset = [] {
                struct stat info {};
                if (::stat("/proc/self/exe", &info) != 0) return 0LL;
                std::error_code error;
                const auto written = std::filesystem::last_write_time("/proc/self/exe", error);
                if (error) return 0LL;
                const long long statNs = (long long)info.st_mtim.tv_sec * 1000000000LL + (long long)info.st_mtim.tv_nsec;
                return statNs - (long long)written.time_since_epoch().count();
            }();
            return offset;
        }

        unsigned long long ticksFromStat(const struct stat& info) {
            const long long statNs = (long long)info.st_mtim.tv_sec * 1000000000LL + (long long)info.st_mtim.tv_nsec;
            return (unsigned long long)(statNs - fileClockEpochOffsetNs());
        }

        unsigned long long statMtimeTicks(const std::filesystem::path& path, uint64_t* sizeOut = nullptr) {
            struct stat info {};
            if (::stat(path.c_str(), &info) != 0) {
                if (sizeOut) *sizeOut = 0;
                return 0ULL;
            }
            if (sizeOut) *sizeOut = S_ISREG(info.st_mode) ? (uint64_t)info.st_size : 0;
            return ticksFromStat(info);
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
        void appendUint(std::string& out, uint64_t value) {
            char buffer[24];
            size_t pos = sizeof(buffer);
            do {
                buffer[--pos] = (char)('0' + value % 10);
                value /= 10;
            } while (value != 0);
            out.append(buffer + pos, sizeof(buffer) - pos);
        }

        void appendHex64(std::string& out, uint64_t value) {
            static const char* const hexDigits = "0123456789abcdef";
            for (int shift = 60; shift >= 0; shift -= 4) out += hexDigits[(value >> shift) & 0xFULL];
        }

        // 接口序列化：记录按需重建两遍(先算长度/校验与索引偏移, 后写入正文), 输出字节与旧实现逐字一致,
        // 但不再为每条记录与每条校验存一份字符串(深嵌套/大文件时省去数万次分配)。
        std::string serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            const size_t moduleCount = parsed.declared.size();
            const size_t recordCount = moduleCount + parsed.actions.size();
            std::string scratch;
                        const auto buildRecord = [&](size_t i, std::string& out) {
                out.clear();
                if (i < moduleCount) {
                    const DeclaredModule& decl = parsed.declared[i];
                    out += "module ";
                    if (decl.parent < 0) out += "-1";
                    else appendUint(out, (uint64_t)decl.parent);
                    out += ' ';
                    out += decl.segment;
                    out += ' ';
                    appendUint(out, decl.line);
                    out += ' ';
                    appendUint(out, decl.col);
                    out += ' ';
                    if (decl.children.empty()) {
                        out += '-';
                    } else {
                        bool firstChild = true;
                        for (const auto& [childName, child] : decl.children) {
                            if (!firstChild) out += ',';
                            firstChild = false;
                            out += childName;
                            out += ':';
                            out += child.exported ? '1' : '0';
                            out += ':';
                            appendUint(out, child.line);
                            out += ':';
                            appendUint(out, child.col);
                        }
                    }
                } else {
                    const Action& action = parsed.actions[i - moduleCount];
                    const auto appendJoined = [&](const std::vector<std::string>& parts) {
                        for (size_t pi = 0; pi < parts.size(); ++pi) {
                            if (pi) out += '.';
                            out += parts[pi];
                        }
                    };
                    if (action.isImport) {
                        out += "action import ";
                        appendUint(out, action.import.location.line);
                        out += ' ';
                        appendUint(out, action.import.location.col);
                        out += ' ';
                        out += action.import.bindName.empty() ? "-" : action.import.bindName;
                        out += ' ';
                        if (action.import.parts.empty()) out += '-';
                        else appendJoined(action.import.parts);
                        out += ' ';
                        if (action.import.path.empty()) {
                            out += '-';
                        } else {
                            appendUint(out, (uint64_t)action.import.path.size());
                            out += ':';
                            out += action.import.path;
                        }
                        out += ' ';
                        out += action.import.segment.empty() ? "-" : action.import.segment;
                    } else {
                        out += "action unimport ";
                        appendUint(out, action.unimport.location.line);
                        out += ' ';
                        appendUint(out, action.unimport.location.col);
                        out += ' ';
                        appendJoined(action.unimport.parts);
                        out += ' ';
                        out += action.unimport.segment.empty() ? "-" : action.unimport.segment;
                    }
                }
            };

            std::vector<size_t> recordSizes;
            std::vector<uint64_t> checksums;
            recordSizes.reserve(recordCount);
            checksums.reserve(recordCount);
            size_t recordsBytes = 0;
            for (size_t i = 0; i < recordCount; ++i) {
                buildRecord(i, scratch);
                recordSizes.push_back(scratch.size());
                recordsBytes += scratch.size() + 1;
                uint64_t h = fnvMix(14695981039346656037ULL, scratch);
                h = fnvMix(h, "\n");
                checksums.push_back(h);
            }

            std::string header = "rp-module-interface 7\nconfig ";
            header += configHashHex();
            header += "\ncontent ";
            header += contentHash;
            header += "\nstem ";
            header += parsed.stem;
            header += "\nledger ";
            appendUint(header, size);
            header += ' ';
            appendUint(header, mtime);
            header += ' ';
            header += contentHash;
            header += "\nindex ";
            appendUint(header, recordCount);
            header += '\n';
            const std::string checksumLine = "index-checksum 0000000000000000\n";
            const std::string recordsLine = "records\n";
            auto indexLineLength = [&](size_t i, uint64_t offset) -> size_t {
                // "module i off len hex\n" / "action i off len hex\n"：仅算字符数，不拼字符串
                const size_t num = i < moduleCount ? i : i - moduleCount;
                return 7 + digits10(num) + 1 + digits10(offset) + 1 + digits10(recordSizes[i] + 1) + 1 + 16 + 1;
            };
            std::vector<uint64_t> offsets(recordCount, 0);
            for (int iteration = 0; iteration < 32; ++iteration) {
                uint64_t position = header.size() + checksumLine.size() + recordsLine.size();
                for (size_t i = 0; i < recordCount; ++i) position += indexLineLength(i, offsets[i]);
                std::vector<uint64_t> next(recordCount, 0);
                uint64_t current = position;
                for (size_t i = 0; i < recordCount; ++i) {
                    next[i] = current;
                    current += recordSizes[i] + 1;
                }
                if (next == offsets) break;
                offsets = next;
            }

            std::string text;
            text.reserve(header.size() + checksumLine.size() + recordsLine.size() + recordsBytes + recordCount * 40);
            text += header;
            for (size_t i = 0; i < recordCount; ++i) {
                text += i < moduleCount ? "module " : "action ";
                appendUint(text, i < moduleCount ? i : i - moduleCount);
                text += ' ';
                appendUint(text, offsets[i]);
                text += ' ';
                appendUint(text, recordSizes[i] + 1);
                text += ' ';
                appendHex64(text, checksums[i]);
                text += '\n';
            }
            // 索引整体校验覆盖已写出的头+索引段(text 前缀), 直接在视图上算, 免 consumed 拷贝
            const uint64_t indexHash = fnvMix(14695981039346656037ULL, std::string_view(text));
            text += "index-checksum ";
            appendHex64(text, indexHash);
            text += '\n';
            text += recordsLine;
            for (size_t i = 0; i < recordCount; ++i) {
                buildRecord(i, scratch);
                text += scratch;
                text += '\n';
            }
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
            void* mapped = nullptr;
            struct MappingGuard {
                void* address;
                size_t length;
                int fd;
                ~MappingGuard() {
                    if (address) ::munmap(address, length);
                    ::close(fd);
                }
            };
            std::string owned;
            // 小接口(常态: 每文件数百字节~数十 KB)直接 read 入缓冲: open/read/close 三个
            // 系统调用, 省去 mmap/munmap 与按页换入; 大接口(深嵌套单文件 MB 级)仍 mmap,
            // 按索引偏移只触碰被读记录的页, 不整文件拷贝。
            if (size <= 65536) {
                owned.resize(size);
                size_t got = 0;
                while (got < size) {
                    const ssize_t part = ::read(fd, owned.data() + got, size - got);
                    if (part <= 0) { ::close(fd); return false; }
                    got += (size_t)part;
                }
            } else {
                mapped = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                if (mapped == MAP_FAILED) { ::close(fd); return false; }
            }
            MappingGuard guard{mapped, size, fd};
            const std::string_view whole = mapped ? std::string_view(static_cast<const char*>(mapped), size)
                                                  : std::string_view(owned);
            data = InterfaceData{};
            // 栈上分词(免每行/每记录一次 vector 分配); 超过 8 个 token 以 count=9 哨兵
            // 让所有既有“t.size()==N”检查失败, 与旧的“多于预期即拒绝”语义一致。
            struct SplitTokens {
                std::string_view parts[8];
                size_t count = 0;
                const std::string_view& operator[](size_t i) const { return parts[i]; }
            };
            const auto splitTokens = [](std::string_view text) {
                SplitTokens result;
                size_t i = 0;
                while (i < text.size()) {
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) ++i;
                    if (i >= text.size()) break;
                    const size_t begin = i;
                    while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') ++i;
                    if (result.count >= 8) { result.count = 9; return result; }
                    result.parts[result.count++] = text.substr(begin, i - begin);
                }
                return result;
            };
            // 手工十进制解析: 旧 std::stoull(std::string(...)) 每字段一次堆分配+locale+异常路径;
            // 非法字符/空串仍抛异常被外层捕获拒绝, 与旧语义一致。
            const auto parseULL = [](std::string_view text) -> unsigned long long {
                if (text.empty()) throw std::runtime_error("bad number");
                unsigned long long value = 0;
                for (const char ch : text) {
                    if (ch < '0' || ch > '9') throw std::runtime_error("bad number");
                    value = value * 10ULL + (unsigned long long)(ch - '0');
                }
                return value;
            };
            const auto parseInt = [&](std::string_view text) -> int {
                if (!text.empty() && text[0] == '-') return -(int)parseULL(text.substr(1));
                return (int)parseULL(text);
            };
            const auto parseHex64 = [](std::string_view text, uint64_t& value) -> bool {
                if (text.size() != 16) return false;
                uint64_t result = 0;
                for (const char ch : text) {
                    result <<= 4;
                    if (ch >= '0' && ch <= '9') result |= (uint64_t)(ch - '0');
                    else if (ch >= 'a' && ch <= 'f') result |= (uint64_t)(ch - 'a' + 10);
                    else if (ch >= 'A' && ch <= 'F') result |= (uint64_t)(ch - 'A' + 10);
                    else return false;
                }
                value = result;
                return true;
            };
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
                std::string_view key;
                uint64_t offset = 0;
                uint64_t length = 0;
                uint64_t checksum = 0;
            };
            std::vector<IndexEntry> entries;
            try {
                std::string_view line = nextLine();  // 阶段一：头（只读视图头部若干行）
                if (line != "rp-module-interface 7") return false;
                line = nextLine();
                const auto config = splitTokens(line);
                if (config.count != 2 || config[0] != "config" || config[1] != configHashHex()) return false;
                line = nextLine();
                const auto content = splitTokens(line);
                if (content.count != 2 || content[0] != "content") return false;
                data.content = std::string(content[1]);
                line = nextLine();
                const auto stemLine = splitTokens(line);
                if (stemLine.count != 2 || stemLine[0] != "stem") return false;
                data.stem = std::string(stemLine[1]);
                line = nextLine();
                const auto ledger = splitTokens(line);
                if (ledger.count != 4 || ledger[0] != "ledger" || ledger[3] != data.content) return false;
                data.size = parseULL(ledger[1]);
                data.mtime = parseULL(ledger[2]);
                line = nextLine();
                const auto index = splitTokens(line);
                if (index.count != 2 || index[0] != "index") return false;
                const unsigned long long count = parseULL(index[1]);
                entries.reserve(count <= size ? (size_t)count : 0);  // 畸形大计数不预留(后续逐行必失败)
                for (unsigned long long i = 0; i < count; ++i) {  // 阶段二：索引（整体校验在下方）
                    line = nextLine();
                    const auto t = splitTokens(line);
                    if (t.count != 5 || (t[0] != "module" && t[0] != "action")) return false;
                    IndexEntry entry;
                    entry.module = t[0] == "module";
                    entry.key = t[1];
                    entry.offset = parseULL(t[2]);
                    entry.length = parseULL(t[3]);
                    if (!parseHex64(t[4], entry.checksum)) return false;
                    entries.push_back(entry);
                }
                const size_t beforeChecksum = cursor;
                line = nextLine();
                const auto checksum = splitTokens(line);
                uint64_t wantChecksum = 0;
                if (checksum.count != 2 || checksum[0] != "index-checksum" || !parseHex64(checksum[1], wantChecksum) ||
                    wantChecksum != fnvMix(14695981039346656037ULL, whole.substr(0, beforeChecksum)))
                    return false;
                line = nextLine();
                if (line != "records") return false;
                data.modules.reserve(entries.size());
                data.actions.reserve(entries.size());
                for (const IndexEntry& entry : entries) {  // 阶段三：按索引偏移读记录字节并验每条校验
                    if (entry.offset > size || entry.length > size - (size_t)entry.offset) return false;
                    const std::string_view record = whole.substr((size_t)entry.offset, (size_t)entry.length);
                    if (fnvMix(14695981039346656037ULL, record) != entry.checksum) return false;
                    const auto t = splitTokens(record);
                    if (entry.module) {
                        if (t.count != 6 || t[0] != "module") return false;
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
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "import") {
                        if (t.count < 6) return false;
                        Action action;
                        action.isImport = true;
                        action.import.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.import.bindName = t[4] == "-" ? "" : std::string(t[4]);
                        action.import.parts = t[5] == "-" ? std::vector<std::string>{} : splitDotted(std::string(t[5]));
                        // 第 7 字段为引号路径(长度前缀, 可含空格): 不能用 splitTokens 整条切分,
                        // 手工扫过前 6 个字段后取其余字节(v6 记录恒有此字段, "-" 表示无路径)。
                        size_t scanPos = 0;
                        for (int k = 0; k < 6; ++k) {
                            while (scanPos < record.size() && record[scanPos] == ' ') ++scanPos;
                            while (scanPos < record.size() && record[scanPos] != ' ') ++scanPos;
                        }
                        if (scanPos >= record.size() || record[scanPos] != ' ') return false;
                        const std::string_view rest = record.substr(scanPos + 1);
                        std::string_view segToken;
                        if (!rest.empty() && rest.front() == '-') {
                            if (rest.size() < 3 || rest[1] != ' ') return false;
                            segToken = rest.substr(2);
                        } else {
                            const size_t colon = rest.find(':');
                            if (colon == std::string_view::npos) return false;
                            const unsigned long long pathLen = parseULL(rest.substr(0, colon));
                            const size_t pathEnd = colon + 1 + (size_t)pathLen;
                            if (rest.size() <= pathEnd || rest[pathEnd] != ' ') return false;
                            action.import.path = std::string(rest.substr(colon + 1, (size_t)pathLen));
                            segToken = rest.substr(pathEnd + 1);
                        }
                        if (!segToken.empty() && segToken.back() == '\n') segToken.remove_suffix(1);
                        if (segToken.empty() || segToken.find(' ') != std::string_view::npos) return false;
                        action.import.segment = segToken == "-" ? "" : std::string(segToken);
                        data.actions.push_back(std::move(action));
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "unimport") {
                        if (t.count != 6) return false;
                        Action action;
                        action.isImport = false;
                        action.unimport.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.unimport.parts = splitDotted(std::string(t[4]));
                        action.unimport.segment = t[5] == "-" ? "" : std::string(t[5]);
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
            // 手工按行/制表分段 + 手工十进制解析(旧 istringstream+stoull 每行构造流并分配):
            // 字段数异常或数字非法跳过该行, 与旧 catch 后 continue 语义一致(含负号回绕)。
            const auto parseLegacyULL = [](std::string_view field, unsigned long long& value) -> bool {
                if (field.empty()) return false;
                bool negative = false;
                if (field[0] == '-') { negative = true; field.remove_prefix(1); }
                else if (field[0] == '+') field.remove_prefix(1);
                if (field.empty()) return false;
                unsigned long long parsed = 0;
                for (const char ch : field) {
                    if (ch < '0' || ch > '9') return false;
                    parsed = parsed * 10ULL + (unsigned long long)(ch - '0');
                }
                value = negative ? 0ULL - parsed : parsed;
                return true;
            };
            const std::string_view whole(text);
            size_t cursor = 0;
            while (cursor < whole.size()) {
                const size_t newline = whole.find('\n', cursor);
                const std::string_view line = whole.substr(cursor, newline == std::string_view::npos ? std::string_view::npos : newline - cursor);
                cursor = newline == std::string_view::npos ? whole.size() : newline + 1;
                if (line.empty()) continue;
                std::string_view fields[4];
                size_t fieldCount = 0;
                size_t begin = 0;
                while (true) {
                    const size_t tab = line.find('\t', begin);
                    const std::string_view field = line.substr(begin, tab == std::string_view::npos ? std::string_view::npos : tab - begin);
                    if (fieldCount >= 4) { fieldCount = 5; break; }
                    fields[fieldCount++] = field;
                    if (tab == std::string_view::npos) break;
                    begin = tab + 1;
                }
                if (fieldCount != 4) continue;
                unsigned long long size = 0, mtime = 0;
                if (!parseLegacyULL(fields[2], size) || !parseLegacyULL(fields[3], mtime)) continue;
                result[std::string(fields[0])] = {std::string(fields[1]), size, mtime};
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

        // 只 peek 顶层 module 声明的名字（嵌套 module 的根名取最外层），不做语法解析
        std::set<std::string> peekTopLevelRoots(const std::string& source, const std::string& display) {
            std::set<std::string> roots;
            const std::vector<Token> tokens = tokenize(source, display);
            int depth = 0;
            for (size_t i = 0; i < tokens.size(); ++i) {
                const Token& token = tokens[i];
                if (token.kind == Token::Word && token.text == "module" && depth == 0 && i + 2 < tokens.size() &&
                    tokens[i + 1].kind == Token::Word && tokens[i + 2].kind == Token::Symbol && tokens[i + 2].text == "{") {
                    roots.insert(std::string(tokens[i + 1].text));
                }
                if (token.kind == Token::Symbol && token.text == "{") ++depth;
                if (token.kind == Token::Symbol && token.text == "}" && depth > 0) --depth;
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

    std::map<std::string, std::vector<std::filesystem::path>> System::scanDirectoryRoots(
        const std::vector<std::filesystem::path>& entries, const std::map<std::string, CacheIndexEntry>& interfaceIndex) {
        std::map<std::string, std::vector<std::filesystem::path>> roots;
        for (const std::filesystem::path& entry : entries) {
            const std::filesystem::path key = canonical(entry);
            std::set<std::string> names;
            std::string source;
            if (readTextFile(entry, source)) {
                names = peekTopLevelRoots(source, entry.lexically_normal().string());
            } else {
                // 源码不可读时用已索引接口的模块段作提示，实际加载由 loadParsed 校验
                const auto idx = interfaceIndex.find(key.string());
                if (idx != interfaceIndex.end()) {
                    InterfaceData data;
                    if (readInterface(configCacheDir() / interfaceFileName(idx->second.content, key.stem().string()), data) && data.stem == key.stem().string()) {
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

    void mergeChildModule(System& system, int parentNode, const std::string& childName, bool exported,
                          const Location& declaration) {
        NamedModule& module = system.named_[parentNode];
        const auto [cit, inserted] = module.children.try_emplace(childName);
        (void)inserted;
        NamedChild& child = cit->second;
        // intern 可能已建占位条目(childIndex>=0, declaration 空): 此时不算已合并, 不得误判冲突;
        // 已合并条目的 declaration 必已落盘, 故以 declaration 是否为空判首次合并(与旧语义等价)。
        const bool firstMerge = child.declaration.file.empty();
        if (firstMerge) child.declaration = declaration;
        if (!firstMerge && child.exported != exported) {
            const std::string previous = child.declaration.file.empty()
                                             ? "声明位置未知"
                                             : "在 " + describeLocation(child.declaration) + " 声明";
            const std::string fullChild = parentNode == 0 ? childName : system.named_.fullName(parentNode) + "." + childName;
            throw Error(declaration, "子模块 '" + fullChild + "' 导出标志冲突：此前" + previous + "为" +
                                         (child.exported ? "导出" : "私有") + "，此处声明为" + (exported ? "导出" : "私有") +
                                         "，不能合并");
        }
        child.exported = exported;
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

    // 单文件的本地内容哈希(不含依赖): 与旧 cacheKey 前段逐字节一致(collect 后混入依赖键)。
    uint64_t localContentHash(const ParsedFile& parsed) {
        uint64_t hash = fnvMix(fnvMix(fnvMix(14695981039346656037ULL, "stem="), parsed.stem), "\n");
        std::vector<uint64_t> fullHash(parsed.declared.size(), 14695981039346656037ULL);
        std::string number;  // 数字串复用缓冲，免逐条分配（喂入字节序列不变）
        for (size_t di = 0; di < parsed.declared.size(); ++di) {
            const DeclaredModule& decl = parsed.declared[di];
            uint64_t fh = decl.parent >= 0 && (size_t)decl.parent < di ? fullHash[(size_t)decl.parent] : 14695981039346656037ULL;
            if (decl.parent >= 0) fh = fnvMix(fh, ".");
            fh = fnvMix(fh, decl.segment);
            fullHash[di] = fh;
            uint64_t rec = fnvMix(fh, " ");
            number.clear(); appendUint(number, (uint64_t)decl.line); rec = fnvMix(rec, number);
            rec = fnvMix(rec, ":");
            number.clear(); appendUint(number, (uint64_t)decl.col); rec = fnvMix(rec, number);
            for (const auto& [childName, child] : decl.children) {
                rec = fnvMix(rec, " ");
                rec = fnvMix(rec, childName);
                rec = fnvMix(rec, child.exported ? ":1:" : ":0:");
                number.clear(); appendUint(number, (uint64_t)child.line); rec = fnvMix(rec, number);
                rec = fnvMix(rec, ":");
                number.clear(); appendUint(number, (uint64_t)child.col); rec = fnvMix(rec, number);
            }
            hash = fnvMix(hash, fnvHex(rec));
        }
        // 逐片喂哈希（字节序列与旧拼整串一致，键值不变；免每条边一次大字符串分配）
        auto mixParts = [&](uint64_t h, const std::vector<std::string>& parts) {
            for (size_t i = 0; i < parts.size(); ++i) {
                if (i) h = fnvMix(h, ".");
                h = fnvMix(h, parts[i]);
            }
            return h;
        };
        for (const Action& action : parsed.actions) {
            if (action.isImport) {
                hash = fnvMix(hash, "import ");
                hash = fnvMix(hash, action.import.bindName);
                hash = fnvMix(hash, " ");
                hash = mixParts(hash, action.import.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.import.path);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.import.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.import.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.import.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            } else {
                hash = fnvMix(hash, "unimport ");
                hash = mixParts(hash, action.unimport.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.unimport.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.unimport.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.unimport.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            }
        }
        return hash;
    }

    std::vector<std::filesystem::path> sortedUniqueDeps(const ParsedFile& parsed) {
        std::vector<std::filesystem::path> deps = parsed.directDeps;
        std::sort(deps.begin(), deps.end());  // path 比较即原生字符串序, 与旧 a.string()<b.string() 同序(键值不变), 且免每比较一次分配
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        return deps;
    }

    // ---------------- System ----------------

    std::filesystem::path System::canonical(const std::filesystem::path& path) const {
        const auto cached = canonicalCache.find(path);
        if (cached != canonicalCache.end()) return cached->second;
        std::error_code error;
        std::filesystem::path result = std::filesystem::canonical(path, error);
        if (error) {
            // 失败（如文件不存在）不缓存：调用方随后可能创建/再探测该路径
            return std::filesystem::absolute(path, error).lexically_normal();
        }
        canonicalCache[path] = result;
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

    ResolvedFile& System::loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display) {
        const auto existing = resolvedFiles.find(canonicalPath);
        if (existing != resolvedFiles.end()) return existing->second;
        const std::string stem = canonicalPath.stem().string();
        uint64_t fileSize = 0;
        unsigned long long mtime = 0;
        {
            struct stat info {};
            if (::stat(canonicalPath.c_str(), &info) == 0 && S_ISREG(info.st_mode)) {
                fileSize = (uint64_t)info.st_size;
                mtime = ticksFromStat(info);
            }
        }
        const std::filesystem::path cfgDir = configCacheDir();
        ensureInterfaceIndexLoaded();
        InterfaceData data;
        bool hit = false;
        std::string hitHash;
        std::string source;
        const auto idx = interfaceIndex.find(canonicalPath.string());
        if (idx != interfaceIndex.end()) {  // 先按 stat 账本命中：不读源码、不词法、不解析
            if (readInterface(cfgDir / interfaceFileName(idx->second.content, stem), data) && data.stem == stem &&
                data.size == fileSize && idx->second.size == fileSize && idx->second.mtime == mtime && data.content == idx->second.content) {
                hit = true;
                hitHash = idx->second.content;
            }
        }
        std::string contentHash;
        if (!hit) {
            if (!readTextFile(canonicalPath, source)) throw Error(location, "找不到模块 " + display);
            contentHash = fnvHex(fnvMix(14695981039346656037ULL, source));
            if (readInterface(cfgDir / interfaceFileName(contentHash, stem), data) && data.stem == stem &&
                data.size == source.size() && data.content == contentHash) {  // 内容哈希命中（mtime 变了也认）
                hit = true;
                hitHash = contentHash;
            }
        }
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = stem;
        // 登记回滚快照: 解析/接口合并中途失败(如导出标志冲突)时, 本文件已 insert 进若干
        // 节点的 files 集且可能 intern 出新节点——不回滚则失败文件会以"幽灵依赖"形态留在
        // 登记表里, 后续 collectNamedFiles 带出它而 cacheKey 按未加载文件查表崩溃。
        // 发现阶段的试探加载(tryFiles)正是靠捕获失败继续找其他文件, 故必须事务化。
        const size_t registryBefore = named_.size();
        const auto rollbackRegistration = [&]() {
            for (size_t i = registryBefore; i < named_.size(); ++i) {
                const int parent = named_.parents[i];
                if (parent >= 0 && (size_t)parent < registryBefore) {
                    const auto it = named_[parent].children.find(named_.segments[i]);
                    if (it != named_[parent].children.end() && it->second.childIndex == (int)i)
                        named_[parent].children.erase(it);
                }
            }
            named_.nodes.resize(registryBefore);
            named_.segments.resize(registryBefore);
            named_.parents.resize(registryBefore);
            for (size_t i = 0; i < registryBefore; ++i) {
                std::vector<std::filesystem::path>& files = named_[i].files;
                if (!files.empty() && files.back() == canonicalPath) {
                    files.pop_back();  // 本次加载的登记必在尾部(加载事件连续无交错)
                } else {
                    const auto it = std::find(files.begin(), files.end(), canonicalPath);
                    if (it != files.end()) files.erase(it);
                }
            }
        };
        if (hit) {
            loaded.parsed.contentHash = hitHash;
            loaded.parsed.actions = data.actions;
            for (auto& action : loaded.parsed.actions) {
                Location& loc = action.isImport ? action.import.location : action.unimport.location;
                loc.file = display;
            }
            // 接口命中：逐条 intern 登记（父下标即已登记节点），不再物化全名表——
            // 深嵌套接口文件每层全名副本曾是 O(深度^2) 内存主因
            std::vector<int> nodeOf;
            nodeOf.reserve(data.modules.size());
            try {
            for (const auto& decl : data.modules) {
                const int parentNode = decl.parent >= 0 ? nodeOf[(size_t)decl.parent] : 0;
                const int myNode = named_.intern(parentNode, decl.segment);
                nodeOf.push_back(myNode);
                DeclaredModule record;
                record.segment = decl.segment;
                record.parent = decl.parent;
                record.line = decl.line;
                record.col = decl.col;
                record.children = decl.children;
                loaded.parsed.declared.push_back(record);
                NamedModule& module = named_[myNode];
                module.declLine = decl.line;
                module.declCol = decl.col;
                named_.addFile(myNode, canonicalPath);
            }
            for (size_t di = 0; di < data.modules.size(); ++di) {
                const auto& decl = data.modules[di];
                const int myNode = nodeOf[di];
                for (const auto& [childName, child] : decl.children) {
                    mergeChildModule(*this, myNode, childName, child.exported, {display, child.line, child.col});
                }
            }
            } catch (...) {
                rollbackRegistration();
                throw;
            }
            if (idx == interfaceIndex.end() || idx->second.mtime != mtime || idx->second.content != hitHash) {
                interfaceIndex[canonicalPath.string()] = {hitHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 延迟落盘：resolve 结束统一写，避免每文件全量重写 O(N^2)
            }
        } else {
            loaded.parsed.contentHash = contentHash;
            const std::vector<Token> tokens = tokenize(source, display);
            try {
                parseModuleFile(tokens, loaded.parsed, named_);
            } catch (...) {
                rollbackRegistration();
                throw;
            }
            try {  // 接口落盘失败不影响本次编译，只损失下次命中
                const std::string text = serializeInterface(loaded.parsed, contentHash, source.size(), mtime);
                writeAtomic(cfgDir / interfaceFileName(contentHash, stem), text);
                interfaceIndex[canonicalPath.string()] = {contentHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 同上，延迟到 resolve 结束一次落盘
            } catch (...) {
            }
        }
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        (void)inserted;
        loadedByStem.emplace(canonicalPath.stem().string(), canonicalPath);  // 按模块名登记已加载文件(首次为准): 单段 import 先查此处, 与目录/顺序无关
        return it->second;
    }

    void System::addArgumentFile(const std::filesystem::path& path) {
        const std::filesystem::path canon = canonical(path);
        loadParsed(canon, {path.lexically_normal().string(), 1, 1}, path.lexically_normal().string());  // 加载时已在 loadedByStem 按名登记
        argumentFiles.push_back(canon);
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

    bool System::ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location) {
        const std::vector<std::string> parts = splitDotted(dotted);
        // 命令行文件已在 addArgumentFile 时全部加载并按名登记, 上面 lookup 未命中即不在其中;
        // 以下按路径与同目录发现查找, 一律按模块名, 与命令行顺序无关。
        if (named_.lookup(parts) >= 0) return true;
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
            if (named_.lookup(parts) >= 0) return true;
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
                    attachModuleFile(dotted, leaf);
                    return true;
                }
                return false;
            }
            if (tryFiles(rit->second, mapped->second.rootCursors[parts[0]])) return true;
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
                if (tryFiles(rit->second, directoryMaps[dirKey].rootCursors[parts[0]])) return true;
            }
        }
        if (named_.lookup(parts) >= 0) return true;
        if (haveLeaf) {
            attachModuleFile(dotted, leaf);
            return true;
        }
        if (failure) throw *failure;
        return false;
    }

    void System::validatePublicChain(const std::vector<std::string>& parts, const Location& location, const std::string& segment) const {
        // 所在段落是否为本次导入全名的前缀（循环外算一次，避免逐层重切段落串造成 O(深度^2)）
        const std::vector<std::string> segParts = segment.empty() ? std::vector<std::string>{} : splitDotted(segment);
        bool segIsPrefix = !segParts.empty() && segParts.size() <= parts.size();
        if (segIsPrefix) {
            for (size_t k = 0; k < segParts.size(); ++k) {
                if (parts[k] != segParts[k]) { segIsPrefix = false; break; }
            }
        }
        int cur = named_.lookup({parts[0]});
        if (cur < 0) throw Error(location, "找不到模块 " + parts[0]);
        // 错误信息里的前缀名只在抛错时现拼（成功路径不再逐层拼接全名串，与旧逐层 prefix 字节一致）
        const auto prefixUpTo = [&](size_t count) {
            std::string prefix;
            for (size_t k = 0; k < count; ++k) {
                if (k) prefix += '.';
                prefix += parts[k];
            }
            return prefix;
        };
        for (size_t i = 1; i < parts.size(); ++i) {
            const NamedModule& definition = named_[cur];
            const auto child = definition.children.find(parts[i]);
            if (child == definition.children.end()) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            // 段落内部穿透：导入者段落是该层父前缀时不查导出标志（父模块内未导出子模块亦可达，
            // 导出只决定上一级能不能用）；其余层仍逐层要求导出。
            const bool insideContaining = segIsPrefix && segParts.size() <= i;
            if (!insideContaining && !child->second.exported) {
                if (!child->second.declaration.file.empty()) {
                    throw Error(child->second.declaration, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入（声明在 " +
                                                              describeLocation(child->second.declaration) + "，导入在 " + describeLocation(location) + "）");
                }
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            const int childNode = child->second.childIndex;
            if (childNode < 0) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            cur = childNode;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(const std::vector<std::string>& parts, ResolvedFile& importer) {
        // 按收集方在每个前缀节点的已收集计数(游标)增量返回新文件: 同根数万文件、每文件一个子模块时,
        // 旧实现每条 import 重新枚举根节点全部文件并逐个哈希探查已加载表 + 向量拷贝, 总量
        // O(导入数 x 根文件数) 平方膨胀(same_root 20000 实测逾 300s); 增量后每对(节点,文件)的
        // 收集方拷贝只发生一次。每块按路径排序后拼接: 与旧"全量排序集逐条去重"首现顺序一致
        // (新文件在当日排序全集中的相对序即块内排序序)，directDeps/cacheKey/linkOrder 输出不变。
        // 跨前缀交叠去重仍由 finishImport 的 directDepsSet 完成。
        // 节点行走：逐层 intern 表查子下标，不拼前缀全名（深路径省 O(深度^2) 拼接）。
        std::vector<std::filesystem::path> result;
        int cur = 0;
        for (const std::string& part : parts) {
            const auto it = named_[cur].children.find(part);
            if (it == named_[cur].children.end() || it->second.childIndex < 0) break;
            cur = it->second.childIndex;
            const NamedModule& node = named_[cur];
            size_t& attached = importer.attachedCounts[cur];
            if (attached < node.files.size()) {
                std::vector<std::filesystem::path> chunk;
                chunk.reserve(node.files.size() - attached);
                for (size_t i = attached; i < node.files.size(); ++i) {
                    // 双重防御: 只带已加载文件(回滚后理论上不含失败文件)
                    if (resolvedFiles.count(node.files[i])) chunk.push_back(node.files[i]);
                }
                attached = node.files.size();
                std::sort(chunk.begin(), chunk.end());
                result.insert(result.end(), chunk.begin(), chunk.end());
            }
        }
        return result;
    }

    void System::finishImport(ResolvedFile& file, const ImportPending& pending, const Location& location) {
        for (const std::filesystem::path& dep : pending.deps) {
            if (file.parsed.directDepsSet.insert(dep).second) file.parsed.directDeps.push_back(dep);
        }
        const std::pair<std::string, std::string> key{pending.segment, pending.bindName};
        const auto existing = file.bindings.find(key);
        if (existing != file.bindings.end() && !(existing->second == pending.binding)) {
            throw Error(location, "'" + pending.bindName + "' 已定义");
        }
        file.bindings[key] = pending.binding;
        file.removed.erase(key);
    }

    bool System::processImportStep(ResolvedFile& file, const ImportRequest& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        pending.segment = request.segment;
        if (request.path.empty() && !request.parts.empty()) {
            // 禁令校验（仅声明层）：模块不能导入自己，子模块不能导入直系父模块。
            // 所在段落全名：命名段落为段落路径，文件顶层段为本文件 stem（未具名模块名）。
            const std::string target = joinParts(request.parts, request.parts.size());
            const std::string containing = request.segment.empty() ? file.parsed.stem : request.segment;
            if (target == containing) {
                throw Error(request.location, "模块不能导入自己（" + target + "）");
            }
            if (!request.segment.empty()) {
                const std::vector<std::string> segParts = splitDotted(request.segment);
                if (segParts.size() >= 2 && target == joinParts(segParts, segParts.size() - 1)) {
                    throw Error(request.location, "子模块不能导入直系父模块（" + target + "）");
                }
            }
        }
        const std::filesystem::path directory = file.parsed.path.parent_path();
        if (!request.path.empty()) {
            // 引号路径导入: 相对本文件所在目录(写有 import 的文件)解析, .rp 可省略时补齐;
            // 绑定名取 = 前的名字/as 别名, 否则目标文件 stem。走子帧 resolve: 环检测与依赖登记与普通文件导入一致。
            std::filesystem::path candidate = directory / std::filesystem::path(request.path);
            if (candidate.extension() != ".rp") candidate += ".rp";
            depCanon = canonical(candidate);
            loadParsed(depCanon, request.location, candidate.lexically_normal().string());
            depLocation = request.location;
            pending.binding = {false, depCanon, -1};
            pending.deps = {depCanon};
            pending.bindName = request.bindName.empty() ? candidate.stem().string() : request.bindName;
            return false;
        }
        if (request.parts.size() == 1) {
            // 先按模块名查已加载文件(一起编译的/已导入过的, 见 loadedByStem): 与命令行顺序、
            // 是否同目录无关(文档次序: 已声明过的在按路径查找之前); 未加载才按路径在同目录找文件。
            const auto stemIt = loadedByStem.find(request.parts[0]);
            if (stemIt != loadedByStem.end()) {
                depCanon = stemIt->second;
                loadParsed(depCanon, request.location, depCanon.lexically_normal().string());
                depLocation = request.location;
                pending.binding = {false, depCanon, -1};
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            const std::string leafName = request.parts[0] + ".rp";
            const std::filesystem::path candidate = directory / leafName;
            if (directoryFileNames(directory).count(leafName)) {
                depCanon = canonical(candidate);
                loadParsed(depCanon, request.location, candidate.lexically_normal().string());
                depLocation = request.location;
                pending.binding = {false, depCanon, -1};
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            if (ensureNamed(request.parts[0], file.parsed.path, request.location)) {
                pending.binding = {true, {}, named_.lookup(request.parts)};
                pending.deps = collectNamedFiles(request.parts, file);
                pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                if (pending.deps.empty()) {
                    finishImport(file, pending, request.location);
                    return true;
                }
                depCanon = pending.deps.front();
                depLocation = request.location;
                return false;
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
        validatePublicChain(request.parts, request.location, request.segment);
        pending.deps = collectNamedFiles(request.parts, file);
        if (request.bindName.empty()) {
            pending.bindName = request.parts[0];
            // 无别名点分导入绑定根名到根节点(旧语义 full=parts[0]): 多条 std.x 导入共用
            // 同一 'std' 绑定不冲突, unimport std.x 的行走也从根节点起步。
            pending.binding = {true, {}, named_.lookup({request.parts[0]})};
        } else {
            pending.bindName = request.bindName;
            pending.binding = {true, {}, named_.lookup(request.parts)};
        }
        pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
        if (pending.deps.empty()) {
            finishImport(file, pending, request.location);
            return true;
        }
        depCanon = pending.deps.front();
        depLocation = request.location;
        return false;
    }

    void System::processUnimport(ResolvedFile& file, const UnimportRequest& request) {
        const std::vector<std::string>& parts = request.parts;
        const std::pair<std::string, std::string> key{request.segment, parts[0]};
        if (parts.size() == 1) {
            const auto it = file.bindings.find(key);
            if (it == file.bindings.end()) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(it);
            file.removed.insert(key);
            return;
        }
        const auto root = file.bindings.find(key);
        if (root == file.bindings.end()) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->second.named) {
            int cur = root->second.nodeIndex;
            for (size_t i = 1; i < parts.size(); ++i) {
                const auto childIt = cur < 0 ? named_[0].children.end() : named_[cur].children.find(parts[i]);
                if (cur < 0 || childIt == named_[cur].children.end() || childIt->second.childIndex < 0) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                cur = childIt->second.childIndex;
                prefix += "." + parts[i];
            }
        } else {
            throw Error(request.location, "'" + parts[0] + "' 中没有 '" + parts[1] + "'，不能 unimport");
        }
        file.removedPaths.insert({request.segment, joinParts(parts, parts.size())});
    }

    void System::resolveFile(const std::filesystem::path& canonicalPath, const Location& location) {
        // 显式栈迭代解析（与 Parser 的深嵌套处理同一策略）：导入链上万层时
        // 递归 resolveFile 会爆栈（benchmark chain_5000 实测 SIGSEGV）。
        struct Frame {
            std::filesystem::path path;
            // 指向 ResolvedFile::parsed.actions: unordered_map 节点不随插入/扩容移动,
            // 向量缓冲区亦稳定, 故无需拷贝; 帧向量扩容只搬 Frame 本身(指针原样复制)。
            const std::vector<Action>* actions = nullptr;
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
            frame.actions = &resolvedFiles.at(path).parsed.actions;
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
                    // 本文件的绑定只来自它自己的显式 import: 命令行顺序不产生任何隐含绑定——
                    // 主程序用模块、模块用模块都必须按名写 import(模块内用其导出的内层模块除外, 那是
                    // 名字解析规则而非命令行顺序); 文件在不在、同目录与否、排在第几位都不影响可用性。
                    file.bindings.clear();
                }
                if (fr.hasPending) {
                    fr.hasPending = false;
                    ImportPending pending = std::move(fr.pending);
                    const Location loc = fr.pendingLocation;
                    bool pushed = false;
                    while (!pending.noop && pending.depIndex < pending.deps.size()) {
                        const std::filesystem::path dep = pending.deps[pending.depIndex++];
                        if (resolved.count(dep)) continue;
                        fr.pending = std::move(pending);  // deps 向量移动赋值：逐个拷贝会在万级依赖下成平方开销
                        fr.hasPending = true;
                        fr.pendingLocation = loc;
                        pushFrame(dep, loc);  // 子帧完成后从这里续跑（已 resolve 的依赖直接跳过）
                        pushed = true;
                        break;
                    }
                    if (pushed) continue;
                    ++fr.next;
                    if (!pending.noop) finishImport(resolvedFiles.at(fr.path), pending, loc);
                    continue;
                }
                if (fr.next >= fr.actions->size()) {
                    const std::filesystem::path done = fr.path;
                    resolving.erase(done);
                    resolvingStack.pop_back();
                    resolved.insert(done);
                    stack.pop_back();
                    continue;
                }
                const Action& action = (*fr.actions)[fr.next];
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
        std::unordered_set<std::filesystem::path> visited;
        // 显式栈迭代 DFS: 帧存路径与已遍历依赖下标, 进入时标记 visited(同递归版),
        // 依赖按 directDeps 原序逐个下钻, 帧耗尽后才输出路径 —— 逆后序与递归版逐项一致,
        // 但不再受调用栈深度限制(导入链十万层)。
        struct Frame {
            std::filesystem::path path;
            size_t next = 0;
        };
        std::vector<Frame> stack;
        for (const std::filesystem::path& argument : argumentFiles) {
            if (!visited.insert(argument).second) continue;
            stack.push_back(Frame{argument, 0});
            while (!stack.empty()) {
                Frame& frame = stack.back();
                const auto it = resolvedFiles.find(frame.path);
                const size_t depCount = it == resolvedFiles.end() ? 0 : it->second.parsed.directDeps.size();
                if (frame.next < depCount) {
                    const std::filesystem::path dep = it->second.parsed.directDeps[frame.next++];
                    if (visited.insert(dep).second) stack.push_back(Frame{dep, 0});
                    continue;
                }
                order.push_back(frame.path);
                stack.pop_back();
            }
        }
        return order;
    }

    const ResolvedFile& System::file(const std::filesystem::path& canonicalPath) const { return resolvedFiles.at(canonicalPath); }

    void System::configureKeyDimensions(int optLevel, const std::string& target) {
        keyOptLevel() = optLevel < 0 ? 0 : optLevel > 3 ? 3 : optLevel;
        keyTarget() = target;
    }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto rootCached = keys.find(canonicalPath);
        if (rootCached != keys.end()) return rootCached->second;
        // 显式后序栈迭代(原递归 cacheKey 在导入链万层深度靠栈余量, 十万层必-overflow):
        // 帧保存已排序去重的依赖表与下标, 依赖全部入表后才算本文件键并回填 memo,
        // 混入顺序与递归版一致(依赖按排序序逐个混入), 故所有键值不变。
        struct Frame {
            std::filesystem::path path;
            std::vector<std::filesystem::path> deps;
            size_t next = 0;
        };
        std::vector<Frame> stack;
        std::unordered_set<std::filesystem::path> inStack;
        const auto pushFrame = [&](const std::filesystem::path& path) {
            stack.push_back(Frame{path, sortedUniqueDeps(resolvedFiles.at(path).parsed), 0});
            inStack.insert(path);
        };
        pushFrame(canonicalPath);
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.next < frame.deps.size()) {
                const std::filesystem::path dep = frame.deps[frame.next++];
                if (keys.count(dep)) continue;
                if (inStack.count(dep)) throw std::runtime_error("依赖图存在循环: " + dep.string() + "（cacheKey）");
                pushFrame(dep);
                continue;
            }
            const std::filesystem::path path = frame.path;
            uint64_t hash = localContentHash(resolvedFiles.at(path).parsed);
            for (const std::filesystem::path& dep : frame.deps) hash = fnvMix(hash, keys.at(dep));
            const std::string key = fnvHex(fnvMix(14695981039346656037ULL, configHashHex() + ":" + fnvHex(hash)));
            keys[path] = key;
            inStack.erase(path);
            stack.pop_back();
        }
        return keys.at(canonicalPath);
    }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
