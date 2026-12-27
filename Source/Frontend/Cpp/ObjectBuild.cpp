// 模块对象缓存构建实现：对象编译备忘（代表对象落盘后登记）、硬链接快路径、
// 每输出咨询锁与锁内复查、按依赖拓扑层并行建对象（层内独立、产物字节与并行度无关）。

#include "ObjectBuild.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Backend.h"
#include "Codegen.h"
#include "Module.h"

namespace rp::cli {

namespace {

    // 登记，内容不可变故复制/硬链接安全）；备忘命中走无锁快路径：同目录硬链接一次元数据操作原子
    // 呈现目标，失败回退临时文件复制+rename。未命中才取每输出咨询锁，锁内复查命中再编译到临时
    // 文件 rename，并发双写只产出一份完整对象、半成品永不被命中。慢 FS 上逐对象开锁/建目录检查
    // 是千级模块冷编译的主要开销（JuiceFS 实测占九成以上），故快路径不取文件锁。

    void compileCachedObject(const std::string& ir, const std::filesystem::path& object, int level) {
        namespace fs = std::filesystem;
        std::error_code error;
        static std::mutex memoMutex;
        static std::unordered_map<std::string, fs::path> compiledByIr;
        const std::string memoKey = ir + "\x1f" + std::to_string(level);
        static std::atomic<unsigned long long> counter{0};
        const auto tempFor = [&]() {
            return fs::path(object.string() + ".tmp." + std::to_string(::getpid()) + "." +
                            std::to_string(counter.fetch_add(1)));
        };
        const auto copyRepresentative = [&](const fs::path& representative) {
            fs::create_hard_link(representative, object, error);
            if (!error) return;
            error.clear();
            if (fs::exists(object, error)) return;  // 并发者已建好（同一字节内容）
            const fs::path temp = tempFor();
            try {
                fs::copy_file(representative, temp, error);
                if (error) throw std::runtime_error("不能复制缓存对象 " + representative.string() + "：" + error.message());
                fs::rename(temp, object, error);
                if (error) throw std::runtime_error("不能写入缓存对象 " + object.string() + "：" + error.message());
            } catch (...) {
                std::error_code ignored;
                fs::remove(temp, ignored);
                throw;
            }
        };
        if (fs::exists(object, error)) return;  // 已缓存对象（含 from-scan 快路径的占位 IR）直接命中，免备忘误抄
        fs::path representative;
        {
            std::lock_guard<std::mutex> guard(memoMutex);
            const auto it = compiledByIr.find(memoKey);
            if (it != compiledByIr.end()) representative = it->second;
        }
        if (!representative.empty()) {
            copyRepresentative(representative);  // 硬链接成败自带存在性判定, 免先 stat
            return;
        }
        if (fs::exists(object, error)) return;  // 已缓存对象免锁返回(rename 原子发布, 存在即完整)
        rp::modules::FileLock lock(fs::path(object.string() + ".lock"));
        if (fs::exists(object, error)) return;
        {
            std::lock_guard<std::mutex> guard(memoMutex);
            const auto it = compiledByIr.find(memoKey);
            if (it != compiledByIr.end()) representative = it->second;
        }
        if (!representative.empty()) {
            copyRepresentative(representative);
            return;
        }
        const fs::path temp = tempFor();
        try {
            rp::backend::compile(ir, temp, level);
            fs::rename(temp, object, error);
            if (error) throw std::runtime_error("不能写入缓存对象 " + object.string() + "：" + error.message());
        } catch (...) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            throw;
        }
        {
            std::lock_guard<std::mutex> guard(memoMutex);
            compiledByIr.emplace(memoKey, object);  // 先到者为代表
        }
    }

}  // namespace

    int resolveJobs(const Options& options) {
        long long jobs = options.jobs;
        if (jobs <= 0) {
            if (const char* value = std::getenv("RP_JOBS"); value && *value) {
                try {
                    jobs = std::stoll(value);
                } catch (...) {
                    jobs = 0;
                }
            }
        }
        if (jobs <= 0) {
            const unsigned cores = std::thread::hardware_concurrency();
            jobs = cores == 0 ? 1 : (long long)cores;
        }
        return (int)std::min<long long>(std::max<long long>(jobs, 1), 64);
    }

    // 把一个模块对象编入缓存。进程内按 (IR 文本, 优化级) 去重（备忘只在代表对象 rename 落盘后

    // 按拓扑层并行建缓存对象：层号由直接依赖图 DFS 求得（环在此报错并给出路径），
    // 层内相互独立可并行；对象路径唯一去重，故不同并行度下产物字节与完成顺序无关。
    // 调用方给定的 items 顺序即链接顺序（扫描阶段确定的逆后序）。

    void buildCachedObjects(const std::vector<ObjectItem>& items, int jobs, int level) {
        namespace fs = std::filesystem;
        std::unordered_map<fs::path, size_t> indexByPath;
        for (size_t i = 0; i < items.size(); ++i) indexByPath.emplace(items[i].path, i);
        std::vector<int> memo(items.size(), -1);
        std::vector<char> state(items.size(), 0);
        // 层号改显式栈迭代 DFS(原递归 levelOf 在长链依赖上吃栈; memo/环路径语义与递归版一致:
        // 依赖按 deps 原序处理, 帧耗尽后层号 = max(依赖层号+1, 0), 环报错路径同格式)。
        struct LevelFrame {
            size_t index;
            size_t next = 0;
            int best = 0;
        };
        const auto computeLevel = [&](size_t root) {
            if (memo[root] >= 0) return;
            std::vector<LevelFrame> frames;
            std::vector<size_t> stack;
            state[root] = 1;
            frames.push_back(LevelFrame{root, 0, 0});
            stack.push_back(root);
            while (!frames.empty()) {
                LevelFrame& frame = frames.back();
                const size_t i = frame.index;
                if (frame.next < items[i].deps.size()) {
                    const fs::path& dep = items[i].deps[frame.next++];
                    const auto it = indexByPath.find(dep);
                    if (it == indexByPath.end()) continue;
                    const size_t j = it->second;
                    if (memo[j] >= 0) {
                        frame.best = std::max(frame.best, memo[j] + 1);
                        continue;
                    }
                    if (state[j] == 1) {
                        std::string cycle;
                        const auto begin = std::find(stack.begin(), stack.end(), j);
                        for (auto k = begin; k != stack.end(); ++k) {
                            if (k != begin) cycle += " -> ";
                            cycle += items[*k].path.string();
                        }
                        cycle += " -> " + items[j].path.string();
                        throw std::runtime_error("依赖图存在循环: " + cycle);
                    }
                    state[j] = 1;
                    frames.push_back(LevelFrame{j, 0, 0});
                    stack.push_back(j);
                    continue;
                }
                memo[i] = frame.best;
                state[i] = 2;
                frames.pop_back();
                stack.pop_back();
            }
        };
        const auto levelOf = [&](size_t i) -> int {
            computeLevel(i);
            return memo[i];
        };
        std::map<int, std::vector<size_t>> layers;
        for (size_t i = 0; i < items.size(); ++i) layers[levelOf(i)].push_back(i);
        for (const auto& [layer, members] : layers) {
            (void)layer;
            std::map<std::string, size_t> uniqueObjects;
            for (size_t i : members) uniqueObjects.emplace(items[i].object.string(), i);
            std::vector<size_t> tasks;
            for (const auto& [objectPath, i] : uniqueObjects) tasks.push_back(i);
            if (tasks.empty()) continue;
            std::atomic<size_t> next{0};
            std::mutex mutex;
            std::exception_ptr failure;
            const auto worker = [&]() {
                while (true) {
                    const size_t taskIndex = next.fetch_add(1);
                    if (taskIndex >= tasks.size()) return;
                    const ObjectItem& item = items[tasks[taskIndex]];
                    try {
                        compileCachedObject(item.ir, item.object, level);
                    } catch (...) {
                        std::lock_guard<std::mutex> guard(mutex);
                        if (!failure) failure = std::current_exception();
                        return;
                    }
                }
            };
            if (jobs == 1 || tasks.size() == 1) {
                worker();
            } else {
                const size_t threads = std::min<size_t>((size_t)jobs, tasks.size());
                std::vector<std::thread> pool;
                pool.reserve(threads);
                for (size_t i = 0; i < threads; ++i) pool.emplace_back(worker);
                for (std::thread& thread : pool) thread.join();
            }
            if (failure) std::rethrow_exception(failure);
        }
    }

    // .rp 输入：解析全部模块、解析导入、逐个按缓存键预编译（命中缓存不重编），最后链接

}  // namespace rp::cli
