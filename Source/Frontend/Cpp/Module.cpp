#include "Module.h"

#include "Lexer.h"
#include "Parser.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <functional>
#include <optional>
#include <string_view>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <numeric>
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

        std::string configHashHexImpl() {
            return fnvHex(fnvMix(14695981039346656037ULL,
                                 "rp-module-interface-v8|rpc-2|opt=" + std::to_string(keyOptLevel()) + "|target=" + keyTarget()));
        }

        // 接口缓存文件名: 内容哈希与文件 stem 的配对哈希(见 loadParsed 调用点说明)。
        std::string interfaceFileName(const std::string& contentHash, const std::string& stem) {
            uint64_t h = fnvMix(14695981039346656037ULL, contentHash);
            h = fnvMix(h, ":");
            h = fnvMix(h, stem);
            return fnvHex(h) + ".rpmod";
        }

        // 动作记录文件名与声明接口同哈希配对、异后缀（接口 v8 的 .bnd 分离，见 serializeInterface）
        std::string bindingFileName(const std::string& contentHash, const std::string& stem) {
            std::string name = interfaceFileName(contentHash, stem);
            name.replace(name.size() - 6, 6, ".bnd");
            return name;
        }

        std::filesystem::path configCacheDir() { return cacheDirectory() / configHashHexImpl(); }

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
            // 会话级跳验（.timestamp 式）：同一路径一次进程运行内只 stat 一次——目录指纹与
            // loadParsed 账本对同一文件先后 stat、发现重试对未命中文件反复探测的重复系统调用由此免除。
            // 失败（不存在）不缓存：发现重试语义要求失败文件下次仍重试（与 canonicalCache 策略一致）。
            // 代价是运行期不感知"同一进程内文件被改"，与 canonicalCache 同一模型（批处理构建以进程为单位）。
            struct StatMemo {
                unsigned long long ticks;
                uint64_t size;
            };
            static std::unordered_map<std::filesystem::path, StatMemo> memo;
            const auto cached = memo.find(path);
            if (cached != memo.end()) {
                if (sizeOut) *sizeOut = cached->second.size;
                return cached->second.ticks;
            }
            struct stat info {};
            if (::stat(path.c_str(), &info) != 0) {
                if (sizeOut) *sizeOut = 0;
                return 0ULL;
            }
            const StatMemo entry{ticksFromStat(info), S_ISREG(info.st_mode) ? (uint64_t)info.st_size : 0};
            memo.emplace(path, entry);
            if (sizeOut) *sizeOut = entry.size;
            return entry.ticks;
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

        // 建目录备忘：同一目录单进程只 create_directories 一次（慢 FS 上逐文件检查父目录是显著元数据开销，
        // <1000 模块 tmpfs 冷编译 0.47s vs JuiceFS 12.6s 的差距主要来自此类逐文件元数据往返）
        void ensureDirectory(const std::filesystem::path& dir) {
            if (dir.empty()) return;
            static std::mutex mutex;
            static std::unordered_set<std::string> ensured;
            const std::string key = dir.string();
            {
                std::lock_guard<std::mutex> guard(mutex);
                if (ensured.count(key)) return;
            }
            std::error_code error;
            std::filesystem::create_directories(dir, error);
            std::lock_guard<std::mutex> guard(mutex);
            ensured.insert(key);
        }

        // 目录级共享咨询锁：同目录单进程复用同一 fd（open 只一次）+ 进程内互斥串行化短临界区，
        // flock 仍保证进程间互斥。逐文件 FileLock 的建目录检查/open/flock/close 在慢 FS 上每文件
        // 数毫秒，十万文件冷加载时是主要开销；此处临界区只包字节落盘，故可粗粒度按目录共享
        struct SharedDirLock {
            std::mutex mutex;
            int fd = -1;
        };
        std::shared_ptr<SharedDirLock> dirLockFor(const std::filesystem::path& dir) {
            static std::mutex mapMutex;
            static std::unordered_map<std::string, std::shared_ptr<SharedDirLock>> locks;
            std::lock_guard<std::mutex> guard(mapMutex);
            auto& slot = locks[dir.string()];
            if (!slot) {
                slot = std::make_shared<SharedDirLock>();
                ensureDirectory(dir);
                slot->fd = ::open((dir / ".rp-dir.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
                if (slot->fd < 0)
                    throw std::runtime_error("不能建立缓存目录锁 " + dir.string() + "：" + std::strerror(errno));
            }
            return slot;
        }
        struct DirLockGuard {
            std::shared_ptr<SharedDirLock> lock;
            explicit DirLockGuard(const std::filesystem::path& dir) : lock(dirLockFor(dir)) {
                lock->mutex.lock();
                if (::flock(lock->fd, LOCK_EX) != 0) {
                    const int saved = errno;
                    lock->mutex.unlock();
                    lock.reset();
                    throw std::runtime_error("不能建立缓存目录锁 " + dir.string() + "：" + std::strerror(saved));
                }
            }
            ~DirLockGuard() {
                if (lock) {
                    ::flock(lock->fd, LOCK_UN);
                    lock->mutex.unlock();
                }
            }
            DirLockGuard(const DirLockGuard&) = delete;
            DirLockGuard& operator=(const DirLockGuard&) = delete;
        };

        // 裸 fd 直写整文件（调用方已持锁串行化写者；撕裂只会被读侧校验拒绝并触发重写）
        bool writeFileDirect(const std::filesystem::path& path, const std::string& content) {
            const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
            if (fd < 0) return false;
            size_t done = 0;
            while (done < content.size()) {
                const ssize_t part = ::write(fd, content.data() + done, content.size() - done);
                if (part <= 0) {
                    ::close(fd);
                    return false;
                }
                done += (size_t)part;
            }
            ::close(fd);
            return true;
        }

        // 调用方须已持 FileLock(path + ".lock")；临时文件带 pid+计数，rename 原子替换
        bool writeAtomicUnlocked(const std::filesystem::path& path, const std::string& content) {
            ensureDirectory(path.parent_path());
            std::error_code error;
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

        // 接口配对落盘（v8 .rpmod+.bnd）：目录共享锁临界区内两文件直写。
        // 写者由同一目录锁串行化（进程内互斥 + 进程间 flock，纪律一致）；直写省逐文件开锁、
        // 临时文件与 rename 的元数据往返。撕裂文件只会被读侧逐条校验拒绝并触发重解析重写
        // （索引在 resolve 结束才落盘，不会先指向坏文件）。
        bool writeInterfacePair(const std::filesystem::path& rpmodPath, const std::string& rpmodText,
                                const std::filesystem::path& bndPath, const std::string& bndText) {
            try {
                DirLockGuard lock(rpmodPath.parent_path());
                return writeFileDirect(rpmodPath, rpmodText) && writeFileDirect(bndPath, bndText);
            } catch (...) {
                return false;
            }
        }

        struct NamedDecl {
            std::string segment;
            int parent = -1;
            int line = 1;
            int col = 1;
            std::vector<DeclaredChild> children;  // 接口文本中按段名有序，读入即有序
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
            char buffer[16];
            for (int i = 0; i < 16; ++i) buffer[i] = hexDigits[(value >> (60 - 4 * i)) & 0xFULL];
            out.append(buffer, 16);
        }

        // 接口序列化：记录按需重建两遍(先算长度/校验与索引偏移, 后写入正文), 输出字节与旧实现逐字一致,
        // 但不再为每条记录与每条校验存一份字符串(深嵌套/大文件时省去数万次分配)。
        // 接口 v8：声明记录落 .rpmod、动作记录落 .bnd（GCC 式定位与成员分离）
        // 两文件共享配置/内容/账本头，各自独立索引与整体校验；命中路径按需分读
        // （探测只读 .rpmod，后续代码生成可只读 .bnd），任一文件损坏即整体未命中重解析。
        std::pair<std::string, std::string> serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            const size_t moduleCount = parsed.declared.size();
            const size_t actionCount = parsed.actions.size();
            const size_t recordCount = moduleCount + actionCount;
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
                    if (decl.childHead < 0) {
                        out += '-';
                    } else {
                        bool firstChild = true;
                        for (const DeclaredChild& child : parsed.childrenOf(decl)) {
                            if (!firstChild) out += ',';
                            firstChild = false;
                            out += child.name;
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
                        appendUint(out, action.location.line);
                        out += ' ';
                        appendUint(out, action.location.col);
                        out += ' ';
                        out += action.bindName.empty() ? "-" : action.bindName;
                        out += ' ';
                        if (action.parts.empty()) out += '-';
                        else appendJoined(action.parts);
                        out += ' ';
                        if (action.path.empty()) {
                            out += '-';
                        } else {
                            appendUint(out, (uint64_t)action.path.size());
                            out += ':';
                            out += action.path;
                        }
                        out += ' ';
                        out += action.segment.empty() ? "-" : action.segment;
                    } else {
                        out += "action unimport ";
                        appendUint(out, action.location.line);
                        out += ' ';
                        appendUint(out, action.location.col);
                        out += ' ';
                        appendJoined(action.parts);
                        out += ' ';
                        out += action.segment.empty() ? "-" : action.segment;
                    }
                }
            };

            std::vector<size_t> recordSizes;
            std::vector<uint64_t> checksums;
            recordSizes.reserve(recordCount);
            checksums.reserve(recordCount);
            // 记录正文单遍建成（旧实现第二遍逐条 buildRecord 重拼进 text，正文构建成本付两遍）：
            // 先算尺寸/校验并把正文顺序落入 recordsText，偏移不动点只用尺寸做算术，最后拼装落盘。
            size_t estimate = 0;
            for (const DeclaredModule& decl : parsed.declared) {
                estimate += 28 + decl.segment.size();
                for (const DeclaredChild& child : parsed.childrenOf(decl)) estimate += child.name.size() + 14;
            }
            for (const Action& action : parsed.actions) {
                estimate += 40;
                if (action.isImport) {
                    for (const std::string& part : action.parts) estimate += part.size() + 1;
                    estimate += action.path.size() + action.bindName.size() + action.segment.size();
                } else {
                    for (const std::string& part : action.parts) estimate += part.size() + 1;
                    estimate += action.segment.size();
                }
            }
            std::string modulesText;
            std::string actionsText;
            modulesText.reserve(estimate);
            for (size_t i = 0; i < recordCount; ++i) {
                buildRecord(i, scratch);
                recordSizes.push_back(scratch.size());
                uint64_t h = fnvMix(14695981039346656037ULL, scratch);
                h = fnvMix(h, "\n");
                checksums.push_back(h);
                std::string& partText = i < moduleCount ? modulesText : actionsText;
                partText += scratch;
                partText += '\n';
            }

            std::string headerCommon = "config ";
            headerCommon += configHashHexImpl();
            headerCommon += "\ncontent ";
            headerCommon += contentHash;
            headerCommon += "\nstem ";
            headerCommon += parsed.stem;
            headerCommon += "\nledger ";
            appendUint(headerCommon, size);
            headerCommon += ' ';
            appendUint(headerCommon, mtime);
            headerCommon += ' ';
            headerCommon += contentHash;
            headerCommon += '\n';
            const std::string checksumLine = "index-checksum 0000000000000000\n";
            const std::string recordsLine = "records\n";
            // 单文件拼装（.rpmod/.bnd 共用同一组装）：版本行+公共头+本文件索引计数，
            // 索引序号为本文件内序号，偏移不动点在本文件内迭代；字段/校验格式与 v7 单文件版同构。
            const auto assemble = [&](const char* firstLine, bool isModule, size_t partBegin, size_t partCount,
                                      const std::string& partText) -> std::string {
                std::string header = firstLine;
                header += headerCommon;
                header += "index ";
                appendUint(header, partCount);
                header += '\n';
                const auto indexLineLength = [&](size_t num, uint64_t offset, size_t recSize) -> size_t {
                    // "module i off len hex\n" / "action i off len hex\n"：仅算字符数，不拼字符串
                    return 7 + digits10(num) + 1 + digits10(offset) + 1 + digits10(recSize + 1) + 1 + 16 + 1;
                };
                std::vector<uint64_t> offsets(partCount, 0);
                std::vector<uint64_t> nextOffsets(partCount, 0);
                for (int iteration = 0; iteration < 32; ++iteration) {
                    uint64_t position = header.size() + checksumLine.size() + recordsLine.size();
                    for (size_t k = 0; k < partCount; ++k) position += indexLineLength(k, offsets[k], recordSizes[partBegin + k]);
                    uint64_t current = position;
                    for (size_t k = 0; k < partCount; ++k) {
                        nextOffsets[k] = current;
                        current += recordSizes[partBegin + k] + 1;
                    }
                    if (nextOffsets == offsets) break;
                    offsets.swap(nextOffsets);
                }
                std::string text;
                text.reserve(header.size() + checksumLine.size() + recordsLine.size() + partText.size() + partCount * 40);
                text += header;
                for (size_t k = 0; k < partCount; ++k) {
                    text += isModule ? "module " : "action ";
                    appendUint(text, k);
                    text += ' ';
                    appendUint(text, offsets[k]);
                    text += ' ';
                    appendUint(text, recordSizes[partBegin + k] + 1);
                    text += ' ';
                    appendHex64(text, checksums[partBegin + k]);
                    text += '\n';
                }
                // 索引整体校验覆盖已写出的头+索引段(text 前缀), 直接在视图上算, 免 consumed 拷贝
                const uint64_t indexHash = fnvMix(14695981039346656037ULL, std::string_view(text));
                text += "index-checksum ";
                appendHex64(text, indexHash);
                text += '\n';
                text += recordsLine;
                text += partText;
                return text;
            };
            return {assemble("rp-module-interface 8\n", true, 0, moduleCount, modulesText),
                    assemble("rp-binding-data 8\n", false, moduleCount, actionCount, actionsText)};
        }

        // 接口读取（mmap）：文件映射后按头→索引→记录三阶段在视图上前进，
        // 记录只按索引偏移取其字节范围并逐条校验；未被索引的字节不触碰（由 OS 按页换入）。
        // modulesOnly/actionsOnly：只物化对应类记录（逐条校验仍全做）；v8 两文件各含一类，
        // 调用方分读 .rpmod/.bnd 后自行合并（data 在入口重置，合并须用临时 InterfaceData）
        bool readInterface(const std::filesystem::path& path, InterfaceData& data, bool modulesOnly = false, bool actionsOnly = false) {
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
                if (line != "rp-module-interface 8" && line != "rp-binding-data 8") return false;
                line = nextLine();
                const auto config = splitTokens(line);
                if (config.count != 2 || config[0] != "config" || config[1] != configHashHexImpl()) return false;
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
                if (!actionsOnly) data.modules.reserve(entries.size());
                if (!modulesOnly) data.actions.reserve(entries.size());
                for (const IndexEntry& entry : entries) {  // 阶段三：按索引偏移读记录字节并验每条校验
                    if (entry.offset > size || entry.length > size - (size_t)entry.offset) return false;
                    const std::string_view record = whole.substr((size_t)entry.offset, (size_t)entry.length);
                    if (fnvMix(14695981039346656037ULL, record) != entry.checksum) return false;
                    if (!entry.module && modulesOnly) continue;  // 只需声明时跳过动作记录物化（逐条校验仍做）
                    if (entry.module && actionsOnly) continue;   // 只需动作时跳过声明记录物化（逐条校验仍做）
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
                                child.name = std::string(item.substr(0, c1));
                                decl.children.push_back(child);
                                if (comma == std::string_view::npos) break;
                                begin = comma + 1;
                            }
                        }
                        data.modules.push_back(std::move(decl));
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "import") {
                        if (t.count < 6) return false;
                        Action action;
                        action.isImport = true;
                        action.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.bindName = t[4] == "-" ? "" : std::string(t[4]);
                        action.parts = t[5] == "-" ? std::vector<std::string>{} : splitDotted(std::string(t[5]));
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
                            action.path = std::string(rest.substr(colon + 1, (size_t)pathLen));
                            segToken = rest.substr(pathEnd + 1);
                        }
                        if (!segToken.empty() && segToken.back() == '\n') segToken.remove_suffix(1);
                        if (segToken.empty() || segToken.find(' ') != std::string_view::npos) return false;
                        action.segment = segToken == "-" ? "" : std::string(segToken);
                        data.actions.push_back(std::move(action));
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "unimport") {
                        if (t.count != 6) return false;
                        Action action;
                        action.isImport = false;
                        action.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.parts = splitDotted(std::string(t[4]));
                        action.segment = t[5] == "-" ? "" : std::string(t[5]);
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


        // 缓存剪枝（按闲置时长）：接口文件名由 (内容哈希,stem) 派生，内容变更后的旧接口成孤儿，
        // 长期运行下缓存目录只增不减。落盘轮次结束时扫一遍：未被现行索引引用、且在
        // RP_MODULE_CACHE_PRUNE_DAYS 天（默认 30，<=0 关闭）内未被写过的 .rpmod 删除。
        // 只在本次运行索引规模达阈值的轮次执行（小运行不为大缓存目录付扫描成本）；
        // 年龄阈值同时保护并发进程刚写出、尚未进索引的文件。任何失败一律吞掉，绝不影响编译。
        void pruneStaleInterfaces(size_t indexSize, const std::map<std::string, CacheIndexEntry>* loadedIndex) {
            try {
                if (indexSize < 256) return;
                long days = 30;
                if (const char* env = std::getenv("RP_MODULE_CACHE_PRUNE_DAYS"); env && *env) {
                    char* end = nullptr;
                    days = std::strtol(env, &end, 10);
                    if (end == env) days = 30;
                }
                if (days <= 0) return;
                if (days > 36500) days = 36500;
                const std::filesystem::path dir = configCacheDir();
                std::unordered_set<std::string> referenced;
                // 索引已完整加载在内存时引用集即内存映射（免落盘后回读解析整份 index.tsv）；
                // 未加载才回读（writeIndex 已把本轮条目合并落盘，回读结果即当前引用集）
                const std::map<std::string, CacheIndexEntry> fresh = loadedIndex ? *loadedIndex : readIndex(dir / "index.tsv");
                for (const auto& entry : fresh) {
                    referenced.insert(interfaceFileName(entry.second.content, std::filesystem::path(entry.first).stem().string()));
                    referenced.insert(bindingFileName(entry.second.content, std::filesystem::path(entry.first).stem().string()));
                }
                const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days);
                std::error_code error;
                for (const std::filesystem::directory_entry& item : std::filesystem::directory_iterator(dir, error)) {
                    const std::filesystem::path& path = item.path();
                    if (path.extension() != ".rpmod" && path.extension() != ".bnd") continue;
                    if (referenced.count(path.filename().string())) continue;
                    std::error_code timeError;
                    const auto written = std::filesystem::last_write_time(path, timeError);
                    if (timeError || written >= cutoff) continue;
                    std::error_code removeError;
                    std::filesystem::remove(path, removeError);
                }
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

    void mergeChildModule(System& system, int parentNode, const std::string& childName, bool exported,
                          const Location& declaration) {
        NamedChild& child = system.named_.childSlot(parentNode, childName);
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
        if (lockPath.has_parent_path()) ensureDirectory(lockPath.parent_path());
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
            for (const DeclaredChild& child : parsed.childrenOf(decl)) {
                rec = fnvMix(rec, " ");
                rec = fnvMix(rec, child.name);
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
                hash = fnvMix(hash, action.bindName);
                hash = fnvMix(hash, " ");
                hash = mixParts(hash, action.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.path);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            } else {
                hash = fnvMix(hash, "unimport ");
                hash = mixParts(hash, action.parts);
                hash = fnvMix(hash, " ");
                hash = fnvMix(hash, action.segment);
                hash = fnvMix(hash, " ");
                number.clear(); appendUint(number, (uint64_t)action.location.line); hash = fnvMix(hash, number);
                hash = fnvMix(hash, ":");
                number.clear(); appendUint(number, (uint64_t)action.location.col); hash = fnvMix(hash, number);
                hash = fnvMix(hash, "\n");
            }
        }
        return hash;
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
        const unsigned long long mtime = statMtimeTicks(canonicalPath, &fileSize);  // 会话级备忘：与指纹统计同源复用
        const std::filesystem::path cfgDir = configCacheDir();
        ensureInterfaceIndexLoaded();
        InterfaceData data;
        bool hit = false;
        std::string hitHash;
        std::string source;
        const auto idx = interfaceIndex.find(canonicalPath.string());
        if (idx != interfaceIndex.end()) {  // 先按 stat 账本命中：不读源码、不词法、不解析
            InterfaceData bndData;
            const bool pairOk = readInterface(cfgDir / interfaceFileName(idx->second.content, stem), data, true) &&
                                readInterface(cfgDir / bindingFileName(idx->second.content, stem), bndData, false, true) &&
                                bndData.stem == stem && bndData.content == idx->second.content && bndData.size == fileSize;
            if (pairOk && data.stem == stem &&
                data.size == fileSize && idx->second.size == fileSize && idx->second.mtime == mtime && data.content == idx->second.content) {
                data.actions = std::move(bndData.actions);  // .rpmod 与 .bnd 成对命中才算命中（任一损坏走重解析并重写两文件）
                hit = true;
                hitHash = idx->second.content;
            }
        }
        std::string contentHash;
        if (!hit) {
            if (!readTextFile(canonicalPath, source)) throw Error(location, "找不到模块 " + display);
            contentHash = fnvHex(fnvMix(14695981039346656037ULL, source));
            InterfaceData bndData;
            const bool pairOk = readInterface(cfgDir / interfaceFileName(contentHash, stem), data) &&
                                readInterface(cfgDir / bindingFileName(contentHash, stem), bndData, false, true) &&
                                bndData.stem == stem && bndData.content == contentHash && bndData.size == source.size();
            if (pairOk && data.stem == stem && data.size == source.size() && data.content == contentHash) {  // 内容哈希命中（mtime 变了也认）
                data.actions = std::move(bndData.actions);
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
        named_.beginLoad();  // 回滚轨迹自本次加载起算（新建/补全的边记入 loadTrail）
        const auto rollbackRegistration = [&]() {
            ++named_.generation;  // 登记虽回滚，代际只增不减（短路缓存至多多失效一次，保守）
            for (const auto& key : named_.loadEdges()) {
                const NamedChild* edge = named_.childEdge(key.parent, key.name);
                if (!edge) continue;
                // 与旧回滚等价：父在旧区且子下标 = 本次新节点 -> 摘边；父本身是本次新节点 -> 边随父节点失效摘除；
                // 父在旧区、仅占位（childIndex=-1 或旧节点）的边不摘，与旧 map 行为逐字一致。
                if ((size_t)key.parent >= registryBefore || edge->childIndex >= (int)registryBefore)
                    named_.eraseChild(key.parent, key.name);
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
            loaded.parsed.actions = std::move(data.actions);  // data.modules 后续仍用，actions 只此一处消费，移动免一份深拷贝
            for (auto& action : loaded.parsed.actions) {
                Location& loc = action.isImport ? action.location : action.location;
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
                // 子项顺序入竞技场挂链（NamedDecl 子项已按段名有序，与解析收尾序一致）
                for (const DeclaredChild& child : decl.children) {
                    const int ci = (int)loaded.parsed.childArena.size();
                    loaded.parsed.childArena.push_back(child);
                    if (record.childHead < 0) record.childHead = ci;
                    else loaded.parsed.childArena[(size_t)record.childTail].nextSibling = ci;
                    record.childTail = ci;
                    ++record.childCount;
                }
                loaded.parsed.declared.push_back(record);
                NamedModule& module = named_[myNode];
                module.declLine = decl.line;
                module.declCol = decl.col;
                named_.addFile(myNode, canonicalPath);
            }
            for (size_t di = 0; di < data.modules.size(); ++di) {
                const auto& decl = data.modules[di];
                const int myNode = nodeOf[di];
                for (const DeclaredChild& child : decl.children) {
                    mergeChildModule(*this, myNode, child.name, child.exported, {display, child.line, child.col});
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
            const std::vector<Token> tokens = tokenize(source);
            try {
                parseModuleFile(tokens, loaded.parsed, named_, display);
            } catch (...) {
                rollbackRegistration();
                throw;
            }
            try {  // 接口落盘失败不影响本次编译，只损失下次命中
                const auto texts = serializeInterface(loaded.parsed, contentHash, source.size(), mtime);
                writeInterfacePair(cfgDir / interfaceFileName(contentHash, stem), texts.first,
                                   cfgDir / bindingFileName(contentHash, stem), texts.second);
                interfaceIndex[canonicalPath.string()] = {contentHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 同上，延迟到 resolve 结束一次落盘
            } catch (...) {
            }
        }
        loaded.parsed.fileId = (int)filePaths_.size();
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        if (inserted) filePaths_.push_back(canonicalPath);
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
                    attachModuleFile(joinParts(parts, parts.size()), leaf);
                    if (nodeOut) *nodeOut = named_.lookup(parts);
                    return true;
                }
                return false;
            }
            if (tryFiles(rit->second, mapped->second.rootCursors[parts[0]])) { if (nodeOut) *nodeOut = named_.lookup(parts); return true; }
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
            const NamedChild* child = named_.childEdge(cur, parts[i]);
            if (!child) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            // 段落内部穿透：导入者段落是该层父前缀时不查导出标志（父模块内未导出子模块亦可达，
            // 导出只决定上一级能不能用）；其余层仍逐层要求导出。
            const bool insideContaining = segIsPrefix && segParts.size() <= i;
            if (!insideContaining && !child->exported) {
                if (!child->declaration.file.empty()) {
                    throw Error(child->declaration, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入（声明在 " +
                                                              describeLocation(child->declaration) + "，导入在 " + describeLocation(location) + "）");
                }
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            const int childNode = child->childIndex;
            if (childNode < 0) {
                throw Error(location, "模块 '" + prefixUpTo(i) + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            cur = childNode;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(int targetNode, ResolvedFile& importer) {
        // 按收集方在每个前缀节点的已收集计数(游标)增量返回新文件: 同根数万文件、每文件一个子模块时,
        // 旧实现每条 import 重新枚举根节点全部文件并逐个哈希探查已加载表 + 向量拷贝, 总量
        // O(导入数 x 根文件数) 平方膨胀(same_root 20000 实测逾 300s); 增量后每对(节点,文件)的
        // 收集方拷贝只发生一次。每块按路径排序后拼接: 与旧"全量排序集逐条去重"首现顺序一致
        // (新文件在当日排序全集中的相对序即块内排序序)，directDeps/cacheKey/linkOrder 输出不变。
        // 跨前缀交叠去重仍由 finishImport 的 addDirectDep（文件号）完成。
        // 节点行走：沿 parents 链上溯按根→目标序收集（与旧逐段行走块序一致，调用方保证目标链
        // 完整存在），全程数组读不做哈希探查（深路径下旧行走每步一 (父,段名) 哈希）。
        std::vector<std::filesystem::path> result;
        if (targetNode <= 0) return result;
        std::vector<int> chain;
        for (int cur = targetNode; cur > 0; cur = named_.parents[(size_t)cur]) chain.push_back(cur);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const int cur = *it;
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
            // deps 必为已加载文件（collectNamedFiles 已过滤 / processImportStep 已 loadParsed），
            // 按路径在已加载表取其文件号存边；未命中理论不可达（旧实现此处必命中）
            const auto depIt = resolvedFiles.find(dep);
            if (depIt != resolvedFiles.end()) file.parsed.addDirectDep(depIt->second.parsed.fileId);
        }
        const std::pair<std::string, std::string> key{pending.segment, pending.bindName};
        const Binding* existing = file.bindings.find(key);
        if (existing && !(*existing == pending.binding)) {
            throw Error(location, "'" + pending.bindName + "' 已定义");
        }
        file.bindings.insertOrAssign(key, pending.binding);
        file.removed.erase(key);
        recordImportEdges(file.parsed.path, pending, location);
        // 点分命名导入（目标全名含至少两段）完成登记：登记表代际未变时的重复导入可直接复用
        //（重复的边已在首条登记、依赖已在 directDeps 中，过程等价见 processImportStep）。
        if (pending.targetName.find('.') != std::string::npos) {
            std::string cacheKey = file.parsed.path.string();
            cacheKey += '\0'; cacheKey += pending.segment;
            cacheKey += '\0'; cacheKey += pending.bindName;
            cacheKey += '\0'; cacheKey += pending.targetName;
            dottedImportCache[cacheKey] = {pending, named_.generation};
        }
    }

    int System::graphModuleNode(const std::string& full) {
        const auto it = graphModuleIds.find(full);
        if (it != graphModuleIds.end()) return it->second;
        const int id = (int)graphNodes.size();
        graphModuleIds.emplace(full, id);
        graphNodes.push_back({true, full});
        return id;
    }

    int System::graphFileNode(const std::filesystem::path& path) {
        const auto it = graphFileIds.find(path);
        if (it != graphFileIds.end()) return it->second;
        const int id = (int)graphNodes.size();
        graphFileIds.emplace(path, id);
        graphNodes.push_back({false, path.string()});
        return id;
    }

    int System::graphFileNodeMemo(const std::filesystem::path& path) {
        if (graphMemoFromNode >= 0 && graphMemoFromPath == path) return graphMemoFromNode;
        graphMemoFromNode = graphFileNode(path);
        graphMemoFromPath = path;
        return graphMemoFromNode;
    }

    int System::graphFileNodeMemoAt(const std::filesystem::path& path) {
        if (graphMemoAtNode >= 0 && graphMemoAtPath == path) return graphMemoAtNode;
        graphMemoAtNode = graphFileNode(path);
        graphMemoAtPath = path;
        return graphMemoAtNode;
    }

    int System::graphModuleNodeMemo(const std::string& full) {
        if (graphMemoSegmentNode >= 0 && graphMemoSegment == full) return graphMemoSegmentNode;
        graphMemoSegmentNode = graphModuleNode(full);
        graphMemoSegment = full;
        return graphMemoSegmentNode;
    }

    void System::recordImportEdges(const std::filesystem::path& importerPath, const ImportPending& pending, const Location& location) {
        // 节点键与绑定键同一粒度：段落内导入的导入者是段落全名，文件顶层导入的导入者是文件节点；
        // 文件被导入即整文件求值（其全部段落动作都会执行），故另有 文件->根模块 的包含边，
        // 子段落的进出则由各段落自身的导入语句边连接。环的判定见 checkImportCycles。
        const int from = pending.segment.empty() ? graphFileNodeMemo(importerPath) : graphModuleNodeMemo(pending.segment);
        const int atFile = graphFileNodeMemoAt(std::filesystem::path(location.file));
        if (!pending.targetName.empty()) {
            importEdges.push_back({from, graphModuleNode(pending.targetName), atFile, location.line, location.col});
        }
        for (const std::filesystem::path& dep : pending.deps) {
            const int depNode = graphFileNode(dep);
            importEdges.push_back({from, depNode, atFile, location.line, location.col});
            const auto it = resolvedFiles.find(dep);
            if (it == resolvedFiles.end()) continue;
            for (const DeclaredModule& decl : it->second.parsed.declared) {
                if (decl.parent >= 0) continue;  // 只记根模块（其全名即段名）；子段落节点由段落导入边连接
                const int rootNode = graphModuleNode(decl.segment);
                importEdges.push_back({from, rootNode, atFile, location.line, location.col});
                importEdges.push_back({depNode, rootNode, depNode, decl.line, decl.col});
            }
        }
    }

    void System::checkImportCycles() {
        if (importEdges.empty()) return;
        // 节点定序：文件节点在前、模块节点在后，各按文本升序（与旧字符串键序一致，首个环报告确定）；
        // 边去重走 (rankFrom,rankTo,边序) 整数键排序，每对只留首边（位置取最早记录）。
        const size_t n = graphNodes.size();
        std::vector<int> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const GraphNode& ga = graphNodes[(size_t)a];
            const GraphNode& gb = graphNodes[(size_t)b];
            return ga.module != gb.module ? !ga.module : ga.text < gb.text;
        });
        std::vector<int> rankv(n);
        for (size_t i = 0; i < n; ++i) rankv[(size_t)order[i]] = (int)i;
        struct EdgeOrder {
            uint64_t key;
            uint32_t idx;
        };
        std::vector<EdgeOrder> eo;
        eo.reserve(importEdges.size());
        for (size_t i = 0; i < importEdges.size(); ++i) {
            const ImportEdge& e = importEdges[i];
            eo.push_back({((uint64_t)(uint32_t)rankv[(size_t)e.from] << 32) | (uint32_t)rankv[(size_t)e.to], (uint32_t)i});
        }
        std::sort(eo.begin(), eo.end(), [](const EdgeOrder& a, const EdgeOrder& b) {
            return a.key != b.key ? a.key < b.key : a.idx < b.idx;
        });
        std::vector<std::vector<size_t>> adj(n);  // 按 rank 的邻接：去重后边下标，目标 rank 天然有序
        for (size_t i = 0; i < eo.size(); ++i) {
            if (i && eo[i].key == eo[i - 1].key) continue;
            adj[(size_t)(eo[i].key >> 32)].push_back(eo[i].idx);
        }
        const auto display = [&](int rank) {
            const GraphNode& g = graphNodes[(size_t)order[(size_t)rank]];
            return g.module ? g.text : std::filesystem::path(g.text).stem().string();
        };
        std::vector<char> color(n, 0);  // 0 白 1 灰 2 黑
        struct DfsFrame {
            int node;
            size_t next;
        };
        std::vector<DfsFrame> stack;
        std::vector<int> path;  // 灰节点路径，与 stack 同步
        for (size_t start = 0; start < n; ++start) {
            if (color[start]) continue;
            color[start] = 1;
            stack.push_back({(int)start, 0});
            path.push_back((int)start);
            while (!stack.empty()) {
                DfsFrame& fr = stack.back();
                if (fr.next >= adj[(size_t)fr.node].size()) {
                    color[(size_t)fr.node] = 2;
                    stack.pop_back();
                    path.pop_back();
                    continue;
                }
                const size_t edgeIdx = adj[(size_t)fr.node][fr.next++];
                const int targetRank = rankv[(size_t)importEdges[edgeIdx].to];
                if (color[(size_t)targetRank] == 1) {
                    std::string cycle;
                    const auto begin = std::find(path.begin(), path.end(), targetRank);
                    for (auto it = begin; it != path.end(); ++it) {
                        if (it != begin) cycle += " -> ";
                        cycle += display(*it);
                    }
                    cycle += " -> " + display(targetRank);
                    const ImportEdge& e = importEdges[edgeIdx];
                    throw Error(Location{graphNodes[(size_t)e.atFile].text, e.line, e.col},
                                "模块互相导入，循环路径: " + cycle);
                }
                if (!color[(size_t)targetRank]) {
                    color[(size_t)targetRank] = 1;
                    stack.push_back({targetRank, 0});
                    path.push_back(targetRank);
                }
            }
        }
    }

    bool System::processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        pending.segment = request.segment;
        if (request.path.empty() && !request.parts.empty()) {
            // 禁令校验（仅声明层）：模块不能导入自己；子模块不能导入祖先模块——沿父链上溯的
            // 父、祖父、曾祖父等任何一级都不许导入（不只是紧挨着的那一层）。兄弟、父的兄弟、
            // 兄弟的子模块等不在祖先链上的模块可全名导入。本校验在导出链校验之前，禁令优先。
            // 所在段落全名：命名段落为段落路径，文件顶层段为本文件 stem（未具名模块名），顶层段无祖先。
            const std::string target = joinParts(request.parts, request.parts.size());
            const std::string containing = request.segment.empty() ? file.parsed.stem : request.segment;
            if (target == containing) {
                throw Error(request.location, "模块不能导入自己（" + target + "）");
            }
            if (!request.segment.empty() && target.size() < request.segment.size() &&
                request.segment.compare(0, target.size(), target) == 0 && request.segment[target.size()] == '.') {
                throw Error(request.location, "子模块不能导入祖先模块（" + target + "）");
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
            pending.binding = {false, resolvedFiles.at(depCanon).parsed.fileId, -1};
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
                pending.binding = {false, resolvedFiles.at(depCanon).parsed.fileId, -1};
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
                pending.binding = {false, resolvedFiles.at(depCanon).parsed.fileId, -1};
                pending.deps = {depCanon};
                pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
                return false;
            }
            int nodeIdx = -1;
            if (ensureNamedParts(request.parts, file.parsed.path, request.location, &nodeIdx)) {
                pending.binding = {true, -1, nodeIdx};
                pending.targetName = request.parts[0];
                pending.deps = collectNamedFiles(nodeIdx, file);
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
            pending.deps = {depCanon};
            recordImportEdges(file.parsed.path, pending, request.location);
            pending.noop = true;
            return false;
        }
        const std::string dotted = joinParts(request.parts, request.parts.size());
        // 重复导入短路（仅点分命名导入）：本文件内同一 (段落,绑定名,目标) 已完成、且登记表代际
        // 自首次完成以来未变时，首次的绑定结果与全路径重走逐项一致（依赖均已解析并在
        // directDeps 中、模块图边已在首条登记去重），只须复刻 finishImport 的绑定段
        //（冲突照常检出、unimport 后的重新导入照常生效）；代际变化即整条失效重走全路径。
        {
            const std::string& effBind = request.bindName.empty() ? request.parts[0] : request.bindName;
            std::string cacheKey = file.parsed.path.string();
            cacheKey += '\0'; cacheKey += request.segment;
            cacheKey += '\0'; cacheKey += effBind;
            cacheKey += '\0'; cacheKey += dotted;
            const auto cached = dottedImportCache.find(cacheKey);
            if (cached != dottedImportCache.end() && cached->second.second == named_.generation) {
                const ImportPending& done = cached->second.first;
                const std::pair<std::string, std::string> bkey{done.segment, done.bindName};
                const Binding* existing = file.bindings.find(bkey);
                if (existing && !(*existing == done.binding)) {
                    throw Error(request.location, "'" + done.bindName + "' 已定义");
                }
                file.bindings.insertOrAssign(bkey, done.binding);
                file.removed.erase(bkey);
                return true;
            }
        }
        int targetNode = -1;
        if (!ensureNamedParts(request.parts, file.parsed.path, request.location, &targetNode)) {
            throw Error(request.location, "找不到模块 " + dotted);
        }
        validatePublicChain(request.parts, request.location, request.segment);
        pending.targetName = dotted;
        pending.deps = collectNamedFiles(targetNode, file);
        if (request.bindName.empty()) {
            pending.bindName = request.parts[0];
            // 无别名点分导入绑定根名到根节点(旧语义 full=parts[0]): 多条 std.x 导入共用
            // 同一 'std' 绑定不冲突, unimport std.x 的行走也从根节点起步。
            pending.binding = {true, -1, named_.lookup({request.parts[0]})};
        } else {
            pending.bindName = request.bindName;
            pending.binding = {true, -1, targetNode};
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

    void System::processUnimport(ResolvedFile& file, const Action& request) {
        const std::vector<std::string>& parts = request.parts;
        const std::pair<std::string, std::string> key{request.segment, parts[0]};
        if (parts.size() == 1) {
            const Binding* it = file.bindings.find(key);
            if (!it) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(key);
            file.removed.insert(key);
            return;
        }
        const Binding* root = file.bindings.find(key);
        if (!root) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->named) {
            int cur = root->nodeIndex;
            for (size_t i = 1; i < parts.size(); ++i) {
                const NamedChild* edge = cur < 0 ? nullptr : named_.childEdge(cur, parts[i]);
                if (!edge || edge->childIndex < 0) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                cur = edge->childIndex;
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
        const auto pushFrame = [&](const std::filesystem::path& path, const Location&) {
            // 已 resolve 或正在 resolve（栈上祖先帧）都不重入：前者续跑尾部，后者是模块图中的回边。
            // 环与否在 resolve 末尾按模块图统一判定（checkImportCycles），不再按文件帧判环——
            // 同一文件不同模块段落经第三方互指不会再被误判成环，报告也直接用模块全名。
            if (resolved.count(path) || resolving.count(path)) return false;
            resolving.insert(path);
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
                        if (resolved.count(dep) || resolving.count(dep)) continue;  // 在途祖先帧的回边：绑定照常完成，环由模块图判定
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
                    resolved.insert(done);
                    stack.pop_back();
                    continue;
                }
                const Action& action = (*fr.actions)[fr.next];
                if (!action.isImport) {
                    processUnimport(resolvedFiles.at(fr.path), action);
                    ++fr.next;
                    continue;
                }
                std::filesystem::path depCanon;
                Location depLocation{};
                const bool done = processImportStep(resolvedFiles.at(fr.path), action, fr.pending, depCanon, depLocation);
                if (done) {
                    ++fr.next;
                    continue;
                }
                fr.hasPending = true;
                fr.pendingLocation = depLocation;
                pushFrame(depCanon, depLocation);  // 已 resolve 时返回 false：下一轮直接续跑尾部
            }
        } catch (...) {
            for (auto it = stack.rbegin(); it != stack.rend(); ++it) resolving.erase(it->path);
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
        pruneStaleInterfaces(interfaceIndex.size(), interfaceIndexLoaded ? &interfaceIndex : nullptr);  // 落盘后顺带剪掉超期孤儿接口（见 pruneStaleInterfaces）
    }

    void System::resolve() {
        try {
            for (const std::filesystem::path& argument : argumentFiles) {
                resolveFile(argument, {argumentFiles.front().string(), 1, 1});
            }
            checkImportCycles();  // 模块图环检测：处理帧只防重入，文件帧回边是否成环在此按模块全名判定并报告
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
                    const std::filesystem::path& dep = filePaths_[(size_t)it->second.parsed.directDeps[frame.next++]];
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

    std::vector<std::filesystem::path> System::directDepPaths(const std::filesystem::path& canonicalPath) const {
        const std::vector<int>& ids = resolvedFiles.at(canonicalPath).parsed.directDeps;
        std::vector<std::filesystem::path> deps;
        deps.reserve(ids.size());
        for (const int id : ids) deps.push_back(filePaths_[(size_t)id]);
        return deps;
    }

    std::vector<std::filesystem::path> System::sortedDirectDepPaths(const std::filesystem::path& canonicalPath) const {
        std::vector<std::filesystem::path> deps = directDepPaths(canonicalPath);
        std::sort(deps.begin(), deps.end());  // path 比较即原生字符串序, 与旧 a.string()<b.string() 同序(键值不变)
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        return deps;
    }

    void System::configureKeyDimensions(int optLevel, const std::string& target) {
        keyOptLevel() = optLevel < 0 ? 0 : optLevel > 3 ? 3 : optLevel;
        keyTarget() = target;
    }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto it = keys.find(canonicalPath);
        if (it != keys.end()) return it->second;
        computeAllKeys();
        return keys.at(canonicalPath);
    }

    void System::computeAllKeys() {
        if (keysReady) return;
        keysReady = true;
        // 文件级依赖图的键：模块图无环时文件图仍可环（同一文件的多个模块段落经第三方文件互指），
        // 旧递归在文件环上无定义。按 SCC 凝聚算键：单例 SCC（无自环）逐字沿用旧递归公式
        // （本地哈希顺次混入排序去重依赖的键），既有键值不变；多节点/自环 SCC 用凝聚键——
        // 成员本地哈希按路径序、外部依赖 SCC 键按序混入，结果与计算入口无关；
        // 成员文件键再混入自身本地哈希，同 SCC 内各文件互不相同。
        // 节点按路径排序序编号，下标序即路径序；邻接与归属全用整型下标（与旧路径版逐项对应）。
        const size_t n = resolvedFiles.size();
        std::vector<std::filesystem::path> nodes;
        nodes.reserve(n);
        for (const auto& entry : resolvedFiles) nodes.push_back(entry.first);
        std::sort(nodes.begin(), nodes.end());
        // 文件号 -> 路径序排位（nodes 按路径排序，下标即路径序）：边存文件号，排位直查数组，
        // 免旧 path->rank 哈希表（每文件一份 path 键副本 + 每边一次路径哈希）
        std::vector<int> rankOfFileId(filePaths_.size(), -1);
        for (size_t i = 0; i < n; ++i) rankOfFileId[(size_t)resolvedFiles.at(nodes[i]).parsed.fileId] = (int)i;
        std::vector<std::vector<int>> depsOf(n);
        std::vector<std::vector<int>> radj(n);
        std::vector<uint64_t> locals(n);
        for (size_t i = 0; i < n; ++i) {
            const ParsedFile& parsed = resolvedFiles.at(nodes[i]).parsed;
            locals[i] = localContentHash(parsed);
            std::vector<int> depIds = parsed.directDeps;
            std::sort(depIds.begin(), depIds.end(), [&](int a, int b) { return rankOfFileId[(size_t)a] < rankOfFileId[(size_t)b]; });
            depIds.erase(std::unique(depIds.begin(), depIds.end()), depIds.end());
            for (const int depId : depIds) {
                const int rank = rankOfFileId[(size_t)depId];
                if (rank < 0) continue;  // 依赖必在已加载集中，旧实现此处必然命中
                depsOf[i].push_back(rank);
                radj[(size_t)rank].push_back((int)i);
            }
        }
        // Kosaraju 第一遍：迭代 DFS 算完成序（起点与邻接均按路径序，结果确定）
        std::vector<int> finishOrder;
        finishOrder.reserve(n);
        std::vector<char> visited(n, 0);
        struct DfsFrame {
            int node;
            size_t next;
        };
        for (size_t start = 0; start < n; ++start) {
            if (visited[start]) continue;
            visited[start] = 1;
            std::vector<DfsFrame> stack;
            stack.push_back({(int)start, 0});
            while (!stack.empty()) {
                DfsFrame& fr = stack.back();
                const std::vector<int>& deps = depsOf[(size_t)fr.node];
                if (fr.next < deps.size()) {
                    const int dep = deps[fr.next++];
                    if (!visited[(size_t)dep]) {
                        visited[(size_t)dep] = 1;
                        stack.push_back({dep, 0});
                    }
                    continue;
                }
                finishOrder.push_back(fr.node);
                stack.pop_back();
            }
        }
        // Kosaraju 第二遍：逆图按完成序逆序遍历得各 SCC（成员按路径序即下标序）
        std::vector<int> compOf(n, -1);
        std::vector<std::vector<int>> comps;
        for (size_t oi = finishOrder.size(); oi-- > 0;) {
            const int start = finishOrder[oi];
            if (compOf[(size_t)start] >= 0) continue;
            const int cid = (int)comps.size();
            std::vector<int> members;
            std::vector<int> stack{start};
            compOf[(size_t)start] = cid;
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                members.push_back(cur);
                for (const int pre : radj[(size_t)cur]) {
                    if (compOf[(size_t)pre] < 0) {
                        compOf[(size_t)pre] = cid;
                        stack.push_back(pre);
                    }
                }
            }
            std::sort(members.begin(), members.end());
            comps.push_back(std::move(members));
        }
        // 凝聚图邻接：每个 SCC 的外部依赖 SCC（去重，按最小成员路径排序保证遍历确定）
        std::vector<std::vector<int>> compDeps(comps.size());
        for (size_t c = 0; c < comps.size(); ++c) {
            std::vector<int> deps;
            for (const int member : comps[c]) {
                for (const int dep : depsOf[(size_t)member]) {
                    const int dc = compOf[(size_t)dep];
                    if (dc != (int)c) deps.push_back(dc);
                }
            }
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            std::sort(deps.begin(), deps.end(), [&](int a, int b) {
                return nodes[(size_t)comps[(size_t)a].front()] < nodes[(size_t)comps[(size_t)b].front()];
            });
            compDeps[c] = std::move(deps);
        }
        // 凝聚图后序算键：依赖 SCC 先于本 SCC（配置哈希只算一次，值与旧实现逐次调用一致）
        const std::string cfg = configHashHexImpl();
        std::vector<std::string> compKey(comps.size());
        std::vector<char> compDone(comps.size(), 0);
        const auto finishComp = [&](int c) {
            const std::vector<int>& members = comps[(size_t)c];
            bool cyclic = members.size() > 1;
            if (!cyclic) {
                const int self = members[0];
                for (const int dep : depsOf[(size_t)self]) {
                    if (dep == self) cyclic = true;  // 自环
                }
            }
            if (!cyclic) {
                // 旧递归公式逐字复刻：本地哈希顺次混入排序去重依赖的键（成员以文件为单位时键即 SCC 键）
                const int f = members[0];
                uint64_t hash = locals[(size_t)f];
                for (const int dep : depsOf[(size_t)f]) hash = fnvMix(hash, keys.at(nodes[(size_t)dep]));
                const std::string key = fnvHex(fnvMix(14695981039346656037ULL, cfg + ":" + fnvHex(hash)));
                keys[nodes[(size_t)f]] = key;
                compKey[(size_t)c] = key;
                return;
            }
            uint64_t h = fnvMix(14695981039346656037ULL, "rp-file-scc-cycle");
            for (const int member : members) h = fnvMix(h, fnvHex(locals[(size_t)member]));
            std::vector<std::string> depKeys;
            for (const int dc : compDeps[(size_t)c]) depKeys.push_back(compKey[(size_t)dc]);
            std::sort(depKeys.begin(), depKeys.end());
            for (const std::string& k : depKeys) h = fnvMix(h, k);
            const std::string ck = fnvHex(fnvMix(14695981039346656037ULL, cfg + ":" + fnvHex(h)));
            compKey[(size_t)c] = ck;
            for (const int member : members) {
                keys[nodes[(size_t)member]] = fnvHex(fnvMix(14695981039346656037ULL, ck + ":" + fnvHex(locals[(size_t)member])));
            }
        };
        struct CompFrame {
            int c;
            size_t next;
        };
        for (size_t start = 0; start < comps.size(); ++start) {
            if (compDone[start]) continue;
            std::vector<CompFrame> stack;
            stack.push_back({(int)start, 0});
            while (!stack.empty()) {
                CompFrame& fr = stack.back();
                if (fr.next < compDeps[(size_t)fr.c].size()) {
                    const int dc = compDeps[(size_t)fr.c][fr.next++];
                    if (!compDone[(size_t)dc]) stack.push_back({dc, 0});
                    continue;
                }
                finishComp(fr.c);
                compDone[(size_t)fr.c] = 1;
                stack.pop_back();
            }
        }
    }

    std::string configHashHex() { return configHashHexImpl(); }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
