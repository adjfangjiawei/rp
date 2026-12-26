#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "Backend.h"
#include "Process.h"

namespace rp::backend {

    namespace {

        namespace fs = std::filesystem;

        // 离开时删除，用于存放目标文件
        class WorkingDirectory {
          public:
            WorkingDirectory() {
                std::error_code error;
                std::string name = (fs::temp_directory_path(error) / "rp-build-XXXXXX").string();
                if (error || !::mkdtemp(name.data())) throw Failure("不能建立临时目录");
                path = name;
            }
            ~WorkingDirectory() {
                std::error_code ignored;
                if (!path.empty()) fs::remove_all(path, ignored);
            }
            WorkingDirectory(const WorkingDirectory&) = delete;
            fs::path release() { return std::exchange(path, {}); }

            fs::path path;
        };

        // 依次尝试各个程序，直到找到存在的
        void link(const std::vector<std::vector<std::string>>& commands, const char* missing) {
            WorkingDirectory directory;
            const std::string log = directory.path / "log";
            for (const std::vector<std::string>& command : commands) {
                const int status = runProgram(command, log);
                if (status == 127) continue;
                if (status == 0) return;
                std::string output = readFile(log);
                while (!output.empty() && output.back() == '\n') output.pop_back();
                throw Failure("链接失败（" + command[0] + "）：" + output);
            }
            throw Failure(missing);
        }

        std::string chosen(const char* variable) {
            const char* value = std::getenv(variable);
            return value ? value : "";
        }

        // 缓存过多时，删去最久没有用到的
        void trim(const fs::path& cache) {
            std::vector<std::pair<fs::file_time_type, fs::path>> files;
            std::error_code error;
            for (const fs::directory_entry& entry : fs::directory_iterator(cache, error)) {
                const std::string file = entry.path().filename().string();
                if (file.starts_with("程序-") || file.starts_with("支持-")) files.push_back({entry.last_write_time(error), entry.path()});
            }
            constexpr size_t limit = 100;
            if (files.size() <= limit) return;
            std::sort(files.begin(), files.end());
            for (size_t i = 0; i < files.size() - limit; ++i) fs::remove(files[i].second, error);
        }

        // RP_LD_WAIT 时等它出现：安卓版第一次打开时在后台解压 gcc，完成后才有这个文件（与 RP_CXX_WAIT 相同）
        void waitExecutable(const std::string& path) {
            for (int i = 0; i < 1200 && ::access(path.c_str(), X_OK) != 0; ++i) ::usleep(100000);
        }

        // 编译和链接程序用的 C++ 编译器：RP_CXX 指定时只用它（RP_CXX_WAIT 时等它解压出来），否则依次试 c++、g++、clang++
        std::vector<std::vector<std::string>> compilerCommands() {
            if (const std::vector<std::string> compiler = splitWords(chosen("RP_CXX").c_str()); !compiler.empty()) {
                if (std::getenv("RP_CXX_WAIT")) waitExecutable(compiler[0]);
                return {compiler};
            }
            return {{"c++"}, {"g++"}, {"clang++"}};
        }

        void writeFile(const fs::path& path, const std::string& content) {
            std::ofstream file(path, std::ios::binary);
            file << content;
            if (!file) throw Failure("不能写入临时文件来编译 extern \"cpp\"");
        }

        // 把前端生成的 IR 模块逐个编成目标文件。后端只编译 IR，不编译核心源码、也不链接核心库。
        // 各模块互不依赖：没有链接 LLVM 时用外部 clang 并行编译（compiler 选项相同、实例不变的模块由 compile 的内容缓存复用）
        std::vector<fs::path> compileIrModules(const std::vector<std::string>& irs, const fs::path& directory, const char* prefix, int level) {
            struct Job {
                const std::string* ir;
                fs::path object;
            };
            std::vector<Job> jobs;
            std::vector<fs::path> objects;
            for (const std::string& ir : irs) {
                if (ir.empty()) continue;
                Job job{&ir, directory / (std::string(prefix) + std::to_string(jobs.size()) + ".o")};
                jobs.push_back(job);
                objects.push_back(job.object);
            }
            unsigned workers = std::thread::hardware_concurrency();
            if (workers == 0) workers = 2;
            if (workers > 4) workers = 4;
            if (jobs.size() < workers) workers = static_cast<unsigned>(jobs.size());
            if (workers > 1) {
                std::atomic<size_t> next{0};
                std::exception_ptr failure;
                std::mutex mutex;
                const auto run = [&] {
                    for (;;) {
                        const size_t index = next.fetch_add(1);
                        if (index >= jobs.size()) break;
                        try {
                            compile(*jobs[index].ir, jobs[index].object, level, true);
                        } catch (...) {
                            std::lock_guard guard(mutex);
                            if (!failure) failure = std::current_exception();
                        }
                    }
                };
                std::vector<std::thread> threads;
                for (unsigned worker = 1; worker < workers; ++worker) threads.emplace_back(run);
                run();
                for (std::thread& thread : threads) thread.join();
                if (failure) std::rethrow_exception(failure);
                return objects;
            }
            for (const Job& job : jobs) compile(*job.ir, job.object, level, true);
            return objects;
        }

        std::string supportMark(const std::vector<std::string>& supportIr) {
            std::string mark = "ir1";
            for (const std::string& ir : supportIr) {
                mark += std::to_string(ir.size());
                mark += ir;
            }
            return mark;
        }

// 把每个桥的 IR 编成目标文件，内容相同的只编一次，返回它们的位置。
        // 后端只编译 IR：桥必须由前端先生成好 IR（bridge.ir 非空），没有 IR 时拒绝，
        // 不在后端编译 C++ 源码。各桥互不依赖，并行编译（线程上限与 compileIrModules 相同），
        // 任一失败在汇合后抛出第一个异常。
        std::vector<fs::path> compileBridges(const std::vector<Bridge>& bridges, const fs::path& directory, int level) {
            for (const Bridge& bridge : bridges) {
                if (bridge.ir.empty()) throw Failure("后端只编译 IR：桥还没有生成 IR（应由前端先把桥源码编成 IR 再交给后端）");
            }
            struct Job {
                const Bridge* bridge;
                fs::path object;
            };
            std::vector<Job> jobs;
            std::vector<fs::path> objects;
            std::set<std::string> seen;
            for (const Bridge& bridge : bridges) {
                if (!seen.insert(bridge.ir).second) continue;
                jobs.push_back(Job{&bridge, directory / ("bridge" + std::to_string(jobs.size()) + ".o")});
                objects.push_back(jobs.back().object);
            }
            unsigned workers = std::thread::hardware_concurrency();
            if (workers == 0) workers = 2;
            if (workers > 4) workers = 4;
            if (jobs.size() < workers) workers = static_cast<unsigned>(jobs.size());
            if (workers > 1) {
                std::atomic<size_t> next{0};
                std::exception_ptr failure;
                std::mutex mutex;
                const auto run = [&] {
                    for (;;) {
                        const size_t index = next.fetch_add(1);
                        if (index >= jobs.size()) break;
                        try {
                            compile(jobs[index].bridge->ir, jobs[index].object, level);
                        } catch (...) {
                            std::lock_guard guard(mutex);
                            if (!failure) failure = std::current_exception();
                        }
                    }
                };
                std::vector<std::thread> threads;
                for (unsigned worker = 1; worker < workers; ++worker) threads.emplace_back(run);
                run();
                for (std::thread& thread : threads) thread.join();
                if (failure) std::rethrow_exception(failure);
            } else {
                for (const Job& job : jobs) compile(job.bridge->ir, job.object, level);
            }
            return objects;
        }

// 只用 ld 直接链接，不经编译器驱动、不添加任何库参数（不链接 -lstdc++ 等外部运行时）。
        // 直接用 ld 时没有 crt 提供 __dso_handle，补一个弱定义的对象（能链能跑，但程序的析构可能不跑）；
        // .so 里未定义的系统符号由加载它的进程提供。
        void linkShared(const fs::path& object, const fs::path& output, const std::vector<fs::path>& extra) {
            WorkingDirectory stubDirectory;
            fs::path stubObject;
            {
                writeFile(stubDirectory.path / "handle.cpp",
                          "extern \"C\" __attribute__((weak, visibility(\"hidden\"))) void* __dso_handle = nullptr;\n");
                stubObject = stubDirectory.path / "handle.o";
                auto stubCommands = compilerCommands();
                bool built = false;
                if (!stubCommands.empty()) {
                    auto& command = stubCommands[0];
                    command.insert(command.end(), {"-c", (stubDirectory.path / "handle.cpp").string(), "-o", stubObject.string()});
                    built = runProgram(command, (stubDirectory.path / "log").string()) == 0;
                }
                if (!built) stubObject.clear();
            }
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s", object.string()};
            for (const fs::path& one : extra) options.push_back(one.string());
            if (!stubObject.empty()) options.push_back(stubObject.string());
            options.insert(options.end(), {"-o", output.string()});
            std::vector<std::string> linkers;
            if (const std::string linker = chosen("RP_LD"); !linker.empty()) {
                if (std::getenv("RP_LD_WAIT")) waitExecutable(linker);
                linkers = {linker};
            } else {
                // 本程序旁边的 ld：安卓上自带的 gcc 把 ld 放在同一个 lib 目录里，改名为 libgld.so
                std::error_code error;
                const fs::path directory = fs::read_symlink("/proc/self/exe", error).parent_path();
                if (!error) {
                    for (const char* name : {"libgld.so", "libld.so", "ld"}) {
                        const fs::path candidate = directory / name;
                        if (fs::exists(candidate, error)) linkers.push_back(candidate.string());
                    }
                }
                linkers.insert(linkers.end(), {"ld", "ld.lld", "gld"});
            }
            std::vector<std::vector<std::string>> commands;
            for (const std::string& linker : linkers) {
                commands.push_back({linker});
                commands.back().insert(commands.back().end(), options.begin(), options.end());
            }
            link(commands, "没有找到链接器 ld，可以用环境变量 RP_LD 指定；安卓版从自带的 gcc 中取得");
        }

    }  // namespace

    void buildShared(const std::string& ir, const fs::path& output, int level, const std::vector<Bridge>& bridges,
                     const std::vector<std::string>& supportIr) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        std::vector<fs::path> extra = compileIrModules(supportIr, directory.path, "support", level);
        for (const fs::path& one : compileBridges(bridges, directory.path, level)) extra.push_back(one);
        linkShared(directory.path / "program.o", output, extra);
    }

    Built::Built(const std::string& ir, int level, const std::vector<Bridge>& bridges, const std::vector<std::string>& supportIr) {
        // 运行时库的接口随 rpc 改变，因此换了 rpc 就要重新编译
        struct stat self {};
        ::stat("/proc/self/exe", &self);
        const char* target = std::getenv("RP_TARGET");
        std::string bridgeMark = bridges.empty() ? "n" : "b";
        for (const Bridge& bridge : bridges) bridgeMark += bridge.source + bridge.flags + bridge.directory + bridge.ir;
        const std::string name = "程序-" + std::to_string(hashOf(ir)) + "-" + std::to_string(hashOf(std::to_string(ir.size()) + ir)) + "-" +
                                 std::to_string(hashOf(bridgeMark)) + "-" + std::to_string(hashOf(supportMark(supportIr))) + "-" +
                                 std::to_string(hashOf(std::to_string(self.st_mtime) + "." + std::to_string(self.st_size) + "." + std::to_string(level) + "." +
                                                       (target ? target : ""))) +
                                 ".so";
        const fs::path cache = cacheDirectory();
        std::error_code error;
        if (!cache.empty()) {
            file = cache / name;
            if (fs::exists(file, error)) {
                fs::last_write_time(file, fs::file_time_type::clock::now(), error);
                reused = true;
                return;
            }
        }
        WorkingDirectory directory;
        const fs::path object = directory.path / "program.o";
        const fs::path output = directory.path / "program.so";
        compile(ir, object, level);
        std::vector<fs::path> extra = compileIrModules(supportIr, directory.path, "support", level);
        for (const fs::path& one : compileBridges(bridges, directory.path, level)) extra.push_back(one);
        linkShared(object, output, extra);
        if (!cache.empty()) {
            // 先写到别的名字再改名，其他程序不会读到一半
            const fs::path partial = cache / (name + "." + std::to_string(::getpid()));
            fs::copy_file(output, partial, fs::copy_options::overwrite_existing, error);
            if (!error) fs::rename(partial, file, error);
            if (!error) {
                trim(cache);
                return;
            }
        }
        temporary = directory.release();
        file = output;
    }

    Built::~Built() {
        std::error_code ignored;
        if (!temporary.empty()) fs::remove_all(temporary, ignored);
    }

}  // namespace rp::backend
