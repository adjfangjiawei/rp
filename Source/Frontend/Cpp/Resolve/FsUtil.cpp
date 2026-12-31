// 文件系统原语：stat 纪元校准与会话级跳验备忘、文本读取、目录确保、原子写（临时文件+rename、
// 目录共享锁双直写）、接口配对写与咨询锁 FileLock 的实现。声明见 ModuleInternal.h（FileLock 在 System.h）。
#include "ModuleInternal.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::modules {

    namespace {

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

    }  // namespace

    namespace {

        // 会话级跳验（.timestamp 式）：同一路径一次进程运行内只 stat 一次——目录指纹与
        // loadParsed 账本对同一文件先后 stat、发现重试对未命中文件反复探测的重复系统调用由此免除。
        // 失败（不存在）不缓存：发现重试语义要求失败文件下次仍重试（与 canonicalCache 策略一致）。
        // 代价是运行期不感知"同一进程内文件被改"，与 canonicalCache 同一模型（批处理构建以进程为单位）。
        struct StatMemo {
            unsigned long long ticks;
            uint64_t size;
            bool regular;
        };
        std::unordered_map<std::filesystem::path, StatMemo> g_statMemo;

        // 单次 stat 全量备忘查询：成功返回备忘项，stat 失败返回 nullptr（不缓存失败）
        const StatMemo* queryStat(const std::filesystem::path& path) {
            const auto cached = g_statMemo.find(path);
            if (cached != g_statMemo.end()) return &cached->second;
            struct stat info {};
            if (::stat(path.c_str(), &info) != 0) return nullptr;
            const StatMemo entry{ticksFromStat(info), S_ISREG(info.st_mode) ? (uint64_t)info.st_size : 0, S_ISREG(info.st_mode) != 0};
            return &g_statMemo.emplace(path, entry).first->second;
        }

    }  // namespace

        unsigned long long statMtimeTicks(const std::filesystem::path& path, uint64_t* sizeOut) {
            const StatMemo* entry = queryStat(path);
            if (!entry) {
                if (sizeOut) *sizeOut = 0;
                return 0ULL;
            }
            if (sizeOut) *sizeOut = entry->size;
            return entry->ticks;
        }

        // 同路径一次 stat 取 size/mtime/是否常规文件（调用方共享 queryStat 备忘，免 is_regular_file
        // 与 statMtimeTicks 对同一条目各 stat 一次——慢盘大目录双倍元数据往返）
        bool statFileInfo(const std::filesystem::path& path, uint64_t* sizeOut, unsigned long long* ticksOut, bool* regularOut) {
            const StatMemo* entry = queryStat(path);
            if (!entry) return false;
            if (sizeOut) *sizeOut = entry->size;
            if (ticksOut) *ticksOut = entry->ticks;
            if (regularOut) *regularOut = entry->regular;
            return true;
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

    namespace {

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

    }  // namespace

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
        // 临时文件与 rename 的元数据往返。撕裂文件只会被读侧校验和拒绝并触发重解析重写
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

}  // namespace rp::modules
