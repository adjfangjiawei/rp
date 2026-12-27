#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <unordered_map>
#include <sstream>
#include <mutex>
#include <thread>
#include <fstream>
#include <iostream>
#include <iterator>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Backend.h"
#include "Module.h"

// 前端：解析命令行。输入为 IR 文件时直接交给后端编译、链接；输入为 .rp 文件时先走模块系统
// （Lexer/Parser/Module：词法、语法分析、导入解析、可见性检查、按文件预编译并按内容哈希缓存），
// 每个模块编成目标文件后再由后端链接成 .so 或可执行程序。
namespace {

    void printUsage(std::ostream& out, const char* program) {
        out << "用法: " << program << " <IR文件> -o <输出> [--link-lib <库名>] [--no-link-stdlib] [-O0|-O1|-O2|-O3] [--jobs N] [--target <三元组>]\n"
            << "      " << program << " <主程序.rp> [模块.rp…] -o <输出> [同上]\n"
            << "      " << program << " --scan <主程序.rp> [模块.rp…] > <映射文件>\n"
            << "      " << program << " --from-scan <映射文件> -o <输出> [--jobs N]\n"
            << "输出以 .o 结尾时只把 IR 编成目标文件，以 .so 结尾时链接为动态库，其余链接为可执行程序\n"
            << "--link-lib <库名> 可重复：额外链接的系统库（默认链 stdc++，--no-link-stdlib 取消默认）；-O0 到 -O3 默认为 -O1；--target <三元组> 指定目标并与级别一起进配置/对象键（默认后端三元组，RP_TARGET 同效，代码生成接入前目标只影响键）\n";
    }

    int usage(const char* program) {
        printUsage(std::cerr, program);
        return 1;
    }

    struct Options {
        std::string input;
        std::string output;
        std::vector<std::string> files;  // 一起编译的模块文件（第一个 .rp 是主程序）
        std::vector<std::string> libraries = {"stdc++"};  // 默认链 stdc++，--link-lib 增加、--no-link-stdlib 取消
        int level = 1;
        std::string target;  // --target 目标三元组（空为后端默认/RP_TARGET），与 level 一起进配置与对象键（M6）
        int jobs = 0;       // 模块对象并行度，0 为按机器核数自动（RP_JOBS 可覆盖，上限 64）
        bool scan = false;  // 只输出依赖图与模块映射，不编译不链接
        std::string fromScan;  // 第二阶段：只消费 --scan 映射文件编译，不重解析源码
    };

    void addLibrary(Options& options, const std::string& name) {
        if (std::find(options.libraries.begin(), options.libraries.end(), name) == options.libraries.end()) options.libraries.push_back(name);
    }

    // 模块对象的 IR：本步只实现模块本身（解析/导入/预编译管线），模块代码生成待下一步接入，
    // 每个模块先编成一个只含注释的合法空模块对象。IR 文本不含模块名（注释不影响对象字节），
    // 故空模块 IR 彼此相同，compileCachedObject 按 IR 文本去重只编一次、其余复制对象字节；
    // 接入真实代码生成后 IR 按模块内容生成，去重自然按内容进行。
    std::string moduleIr() { return "; rp 预编译模块\n"; }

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

    struct ObjectItem {
        std::filesystem::path path;
        std::string stem;
        std::filesystem::path object;
        std::vector<std::filesystem::path> deps;
    };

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
                        compileCachedObject(moduleIr(), item.object, level);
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
    int runModuleProgram(const Options& options) {
        namespace fs = std::filesystem;
        rp::modules::System system;
        // M6：优化级与目标三元组进配置/对象键（空目标取后端默认三元组，RP_TARGET 环境变量同效）；
        // 真实代码生成接入前目标只影响键，对象字节不变。
        system.configureKeyDimensions(options.level,
                                      options.target.empty() ? rp::backend::defaultTargetTriple() : options.target);
        system.addArgumentFile(options.input);
        for (const std::string& file : options.files) system.addArgumentFile(file);
        system.resolve();

        const std::vector<fs::path> order = system.linkOrder();
        if (options.scan) {
            for (const fs::path& path : order) {
                std::cout << "file " << path.string() << '\n';
                std::vector<fs::path> deps = system.file(path).parsed.directDeps;
                std::sort(deps.begin(), deps.end());
                deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
                for (const fs::path& dep : deps) std::cout << "depends-on " << dep.string() << '\n';
                std::cout << "cache-key " << path.string() << ' ' << system.cacheKey(path) << '\n';
            }
            const auto& reg = system.registry();
            for (size_t idx = 1; idx < reg.size(); ++idx) {
                const auto& module = reg[(int)idx];
                if (module.files.empty()) continue;  // 纯中间节点（仅导出标志/路径前缀）不输出，与旧全名表一致
                std::cout << "module " << reg.fullName((int)idx);
                std::vector<fs::path> moduleFiles(module.files.begin(), module.files.end());
                std::sort(moduleFiles.begin(), moduleFiles.end());
                for (const fs::path& f : moduleFiles) std::cout << ' ' << f.string();
                std::cout << '\n';
            }
            // 编译参数清单（扫描侧归一化，对应 Clang applyDiscoveredDependencies 写入的 compile_commands.json）：
            // 绑定本扫描文件产生时的配置（opt/target/接口版本），--from-scan 据此校验拒绝错配消费
            std::cout << "compile-manifest " << rp::modules::configHashHex() << '\n';
            return 0;
        }
        if (options.output.ends_with(".o")) {
            if (order.size() != 1) throw std::runtime_error("多个模块不能只编译成一个目标文件，请输出 .so 或可执行程序");
            rp::backend::compile(moduleIr(), options.output, options.level);
            return 0;
        }
        const fs::path cache = rp::modules::cacheDirectory();
        std::error_code error;
        fs::create_directories(cache, error);
        std::vector<ObjectItem> items;
        for (const fs::path& path : order) {
            items.push_back({path, system.file(path).parsed.stem, cache / (system.cacheKey(path) + ".o"),
                             system.file(path).parsed.directDeps});
        }
        buildCachedObjects(items, resolveJobs(options), options.level);
        std::vector<fs::path> objects;
        for (const ObjectItem& item : items) objects.push_back(item.object);
        rp::backend::link(objects, options.output, options.libraries, options.output.ends_with(".so"));
        return 0;
    }

    bool isCacheKeyText(const std::string& key) {
        if (key.size() != 16) return false;
        for (const char c : key) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }

    std::string joinWords(const std::vector<std::string>& words, size_t begin, size_t end) {
        std::string result;
        for (size_t i = begin; i < end; ++i) {
            if (i > begin) result += ' ';
            result += words[i];
        }
        return result;
    }

    // 第二阶段：只读 --scan 写出的映射（file 顺序即链接顺序、depends-on 边、cache-key），
    // 不打开任何 .rp 源码、不做导入解析；按映射建缓存对象后链接。映射可由不同进程在
    // 源码已删除/不可读之后消费，对象命名仍由扫描阶段的内容键决定。
    int runFromScan(const Options& options) {
        namespace fs = std::filesystem;
        std::ifstream input(options.fromScan);
        if (!input) throw std::runtime_error("不能读取扫描映射 " + options.fromScan);
        std::vector<fs::path> nodes;
        std::unordered_map<fs::path, size_t> nodeIndex;
        std::unordered_map<fs::path, std::vector<fs::path>> depsByPath;
        std::unordered_map<fs::path, std::string> keys;
        std::string lineText;
        size_t lineNo = 0;
        while (std::getline(input, lineText)) {
            ++lineNo;
            // 手工分段: 首词为行类型, 其后为路径(可含空格, 与旧 joinWords 拼接等价地取子串);
            // cache-key 行末词为键。逐行 istringstream+words 分配在十万行扫描文件上开销显著。
            const std::string_view line(lineText);
            size_t begin = 0;
            while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
            if (begin >= line.size()) continue;
            size_t kindEnd = begin;
            while (kindEnd < line.size() && line[kindEnd] != ' ' && line[kindEnd] != '\t') ++kindEnd;
            const std::string_view kind = line.substr(begin, kindEnd - begin);
            size_t restBegin = kindEnd;
            while (restBegin < line.size() && (line[restBegin] == ' ' || line[restBegin] == '\t')) ++restBegin;
            const std::string_view rest = line.substr(restBegin);
            const std::string where = "扫描映射第 " + std::to_string(lineNo) + " 行";
            if (kind == "file") {
                if (rest.empty()) throw std::runtime_error(where + "缺少文件路径");
                const fs::path path = std::string(rest);
                if (nodeIndex.count(path)) throw std::runtime_error(where + "重复列出文件 " + path.string());
                nodeIndex[path] = nodes.size();
                nodes.push_back(path);
                depsByPath[path] = {};
            } else if (kind == "depends-on") {
                if (rest.empty() || nodes.empty()) throw std::runtime_error(where + "的 depends-on 没有所属文件");
                depsByPath[nodes.back()].push_back(fs::path(std::string(rest)));
            } else if (kind == "cache-key") {
                size_t split = rest.rfind(' ');
                if (split == std::string_view::npos) split = rest.rfind('\t');
                if (split == std::string_view::npos) throw std::runtime_error(where + "缺少缓存键");
                const std::string key(rest.substr(split + 1));
                if (!isCacheKeyText(key)) throw std::runtime_error(where + "的缓存键不合法: " + key);
                keys[fs::path(std::string(rest.substr(0, split)))] = key;
            } else if (kind == "module") {
                continue;  // 扫描阶段的模块映射在第二阶段不需要重查
            } else if (kind == "compile-manifest") {
                // 存在清单行时须与当前运行配置一致（旧扫描文件无此行则跳过校验，向后兼容）：
                // 缓存键虽已内嵌配置，但账本/接口按当前配置目录装载，清单不一致意味着整批键与接口成对错位
                const std::string manifest(rest);
                if (!isCacheKeyText(manifest)) throw std::runtime_error(where + "的 compile-manifest 不合法: " + manifest);
                if (manifest != rp::modules::configHashHex())
                    throw std::runtime_error(where + "的 compile-manifest 与当前编译参数不一致，请以相同参数重新扫描");
            } else {
                throw std::runtime_error(where + "无法识别: " + lineText);
            }
        }
        if (nodes.empty()) throw std::runtime_error("扫描映射为空");
        for (auto& [path, deps] : depsByPath) {
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            for (const fs::path& dep : deps) {
                if (!nodeIndex.count(dep)) throw std::runtime_error("扫描映射的 depends-on 引用了未列出的文件: " + dep.string());
            }
        }
        const fs::path cache = rp::modules::cacheDirectory();
        std::error_code error;
        fs::create_directories(cache, error);
        std::vector<ObjectItem> items;
        for (const fs::path& path : nodes) {
            const auto key = keys.find(path);
            if (key == keys.end()) throw std::runtime_error("扫描映射缺少 cache-key: " + path.string());
            items.push_back({path, path.stem().string(), cache / (key->second + ".o"), depsByPath[path]});
        }
        if (options.output.ends_with(".o")) {
            if (items.size() != 1) throw std::runtime_error("多个模块不能只编译成一个目标文件，请输出 .so 或可执行程序");
            rp::backend::compile(moduleIr(), options.output, options.level);
            return 0;
        }
        buildCachedObjects(items, resolveJobs(options), options.level);
        std::vector<fs::path> objects;
        for (const ObjectItem& item : items) objects.push_back(item.object);
        rp::backend::link(objects, options.output, options.libraries, options.output.ends_with(".so"));
        return 0;
    }

}  // namespace

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);  // --scan 大输出(边数十万行)免同步流逐次刷新; cerr tie 仍保证错误前刷新
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (argument == "--scan") {
            options.scan = true;
        } else if (argument == "--from-scan" && i + 1 < argc) {
            options.fromScan = argv[++i];
        } else if (argument.starts_with("--from-scan=") && argument.size() > 12) {
            options.fromScan = argument.substr(12);
        } else if (argument == "--jobs" && i + 1 < argc) {
            try {
                options.jobs = std::stoi(argv[++i]);
            } catch (...) {
                return usage(argv[0]);
            }
            if (options.jobs <= 0) return usage(argv[0]);
        } else if (argument.starts_with("--jobs=") && argument.size() > 7) {
            try {
                options.jobs = std::stoi(argument.substr(7));
            } catch (...) {
                return usage(argv[0]);
            }
            if (options.jobs <= 0) return usage(argv[0]);
        } else if (argument == "-o" && options.output.empty() && i + 1 < argc) {
            options.output = argv[++i];
        } else if (argument == "--no-link-stdlib") {
            std::erase(options.libraries, "stdc++");
        } else if (argument == "--link-lib" && i + 1 < argc) {
            addLibrary(options, argv[++i]);
        } else if (argument.starts_with("--link-lib=") && argument.size() > 11) {
            addLibrary(options, argument.substr(11));
        } else if (argument == "--target" && i + 1 < argc) {
            options.target = argv[++i];
        } else if (argument.starts_with("--target=") && argument.size() > 9) {
            options.target = argument.substr(9);
        } else if (argument.size() == 3 && argument.starts_with("-O") && argument[2] >= '0' && argument[2] <= '3') {
            options.level = argument[2] - '0';
        } else if (argument.starts_with("-")) {
            return usage(argv[0]);
        } else if (options.input.empty()) {
            options.input = argument;
        } else {
            options.files.push_back(argument);
        }
    }
    if (!options.scan && options.output.empty()) return usage(argv[0]);
    if (options.fromScan.empty() && options.input.empty()) return usage(argv[0]);
    if (!options.fromScan.empty() && (!options.input.empty() || !options.files.empty())) return usage(argv[0]);

    try {
        if (!options.fromScan.empty()) return runFromScan(options);
        if (options.input.ends_with(".rp")) return runModuleProgram(options);
        if (!options.files.empty()) return usage(argv[0]);  // 多文件只用于 .rp 模块
        std::string ir;
        {
            std::ifstream file(options.input, std::ios::binary | std::ios::ate);
            if (!file) throw std::runtime_error("不能读取文件 " + options.input);
            const std::streampos end = file.tellg();
            if (end < 0) throw std::runtime_error("不能读取文件 " + options.input);
            ir.resize(static_cast<size_t>(end));
            file.seekg(0);
            if (end > 0 && !file.read(ir.data(), static_cast<std::streamsize>(end)))
                throw std::runtime_error("不能读取文件 " + options.input);
        }

        namespace fs = std::filesystem;
        if (options.output.ends_with(".o")) {  // 只编译：IR -> 目标文件
            rp::backend::compile(ir, options.output, options.level);
            return 0;
        }
        const fs::path object = fs::temp_directory_path() / ("rpc-" + std::to_string(::getpid()) + ".o");
        try {
            rp::backend::compile(ir, object, options.level);
            // 输出以 .so 结尾链接为动态库，其余链接为可执行程序
            rp::backend::link({object}, options.output, options.libraries, options.output.ends_with(".so"));
        } catch (...) {
            std::error_code ignored;
            fs::remove(object, ignored);
            throw;
        }
        std::error_code ignored;
        fs::remove(object, ignored);
        return 0;
    } catch (const rp::modules::Error& error) {
        std::cerr << error.location.file << ':' << error.location.line << ':' << error.location.col << ": 错误: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
