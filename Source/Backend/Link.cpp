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

namespace rp {
    extern const std::string cppBridge;  // Bridge.h 的内容，编译 extern "cpp" 的桥时写到临时目录
}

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
#ifndef RP_LLVM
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
#endif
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

        // 把每个桥编成目标文件，内容相同的只编一次，返回它们的位置。编译与运行时编译桥的方式相同，只是现在就编好并链接进程序。
        // 各桥互不依赖（临时文件各用各的编号，日志也按编号分开），并行编译（线程上限与 compileIrModules 相同）：
        // 已有 IR 的在进程内编译，只有源码的启外部编译器子进程。任一失败在汇合后抛出第一个异常,
        // 与原来串行逐个抛出时报错的内容一致，只是其余桥可能已经编完（结果在临时目录里，不影响正确性）
        std::vector<fs::path> compileBridges(const std::vector<Bridge>& bridges, const fs::path& directory, int level) {
            std::vector<fs::path> objects;
            if (bridges.empty()) return objects;
            writeFile(directory / "bridge.h", rp::cppBridge);
            struct Job {
                const Bridge* bridge;
                std::string number;
                fs::path object;
            };
            std::vector<Job> jobs;
            std::set<std::string> seen;
            for (const Bridge& bridge : bridges) {
                if (!seen.insert(bridge.source + '\0' + bridge.flags + '\0' + bridge.directory + '\0' + bridge.ir).second) continue;
                const std::string number = std::to_string(jobs.size());
                jobs.push_back(Job{&bridge, number, directory / ("bridge" + number + ".o")});
                objects.push_back(jobs.back().object);
            }
            const auto runJob = [&](const Job& job) {
                const Bridge& bridge = *job.bridge;
                if (!bridge.ir.empty()) {
                    compile(bridge.ir, job.object, level);
                    return;
                }
                const fs::path source = directory / ("bridge" + job.number + ".cpp");
                const std::string log = (directory / ("bridge-log" + job.number)).string();
                std::string text = "#include \"bridge.h\"\n"
                                  "extern \"C\" void rp_prebuilt_register(const char* source, std::size_t size, const RpEntry* entries, std::size_t count);\n"
                                  "extern \"C\" void rp_prebuilt_register_ex(const char* source, std::size_t size, std::size_t index, const char* key, std::size_t keySize, RpEntry entry);\n"
                                  "#if !defined(_WIN32)  // 直接用 ld 链接动态库时没有 crt 提供它；与 crtbegin 的强定义同时存在时以它为准\n"
                                  "extern \"C\" __attribute__((weak, visibility(\"hidden\"))) void* __dso_handle = nullptr;\n"
                                  "#endif\n" +
                                      bridge.source;
                std::vector<std::string> arguments = {"-std=c++20", "-O2", "-w", "-DRP_LIBRARY", "-fPIC", "-I" + directory.string()};
                if (!bridge.directory.empty()) arguments.insert(arguments.end(), {"-iquote", bridge.directory});
                const std::vector<std::string> extra = splitWords(bridge.flags.c_str());
                arguments.insert(arguments.end(), extra.begin(), extra.end());
                arguments.insert(arguments.end(), {"-c", source.string(), "-o", job.object.string()});
                // 某一类实例化编不出来时去掉那一段再编：先去签名式通用实例化（//[[rp-generic-b]] …），
                // 再去运行期特化的预编译实例化（//[[rp-common]] …），最后去编译时定的具体实例化（//[[rp-inst]] …），
                // 留固定参数的函数和转发式通用实例化
                const auto strip = [](std::string& target, const std::string& begin, const std::string& end) {
                    const size_t at = target.find(begin);
                    if (at == std::string::npos) return false;
                    const size_t stop = target.find(end, at);
                    if (stop == std::string::npos) return false;
                    target.erase(at, stop + end.size() - at);
                    return true;
                };
                for (;;) {
                    writeFile(source, text);
                    std::string failure;
                    std::string compiler;
                    bool found = false;
                    for (std::vector<std::string>& command : compilerCommands()) {
                        command.insert(command.end(), arguments.begin(), arguments.end());
                        const int status = runProgram(command, log);
                        if (status == 127) continue;
                        found = true;
                        compiler = command[0];
                        if (status != 0) {
                            failure = readFile(log);
                            while (!failure.empty() && failure.back() == '\n') failure.pop_back();
                        }
                        break;
                    }
                    if (!found) throw Failure("没有找到 C++ 编译器，编译 extern \"cpp\" 需要 c++、g++ 或 clang++，或用环境变量 RP_CXX 指定");
                    if (failure.empty()) break;
                    bool stripped = strip(text, "//[[rp-generic-b]]\n", "//[[rp-generic-b-end]]\n");
                    if (!stripped) stripped = strip(text, "//[[rp-common]]\n", "//[[rp-common-end]]\n");
                    if (!stripped) stripped = strip(text, "//[[rp-inst]]\n", "//[[rp-inst-end]]\n");
                    if (!stripped) throw Failure("编译 extern \"cpp\" 失败（" + compiler + "）：" + failure);
                }
            };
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
                            runJob(jobs[index]);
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
                for (const Job& job : jobs) runJob(job);
            }
            return objects;
        }

        void linkShared(const fs::path& object, const fs::path& output, const std::vector<fs::path>& extra) {
            std::vector<std::vector<std::string>> commands;
            if (!std::getenv("RP_LD")) {
                // 先用编译器驱动链接：它提供 crtbegin 的 __dso_handle，生成的程序卸载时能正常析构全局量
                for (std::vector<std::string>& command : compilerCommands()) {
                    std::vector<std::string> withVersion = command;
                    // zig 这类驱动默认不链 C++ 标准库（还把 -lstdc++ 换成自备的 libc++），生成的程序里要有它：用带版本的库名先试
                    for (const char* library : {"-l:libstdc++.so.6", "-lstdc++"}) {
                        std::vector<std::string> attempt = withVersion;
                        attempt.push_back("-shared");
                        attempt.push_back(object.string());
                        for (const fs::path& one : extra) attempt.push_back(one.string());
                        attempt.push_back(library);
                        attempt.insert(attempt.end(), {"-o", output.string()});
                        commands.push_back(std::move(attempt));
                    }
                }
            }
            // 再直接用 ld 链接：这时没有 crt 提供 __dso_handle，补一个弱定义的对象（能链能跑，但程序的析构可能不跑）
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
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s", object, "-lstdc++"};
            for (const fs::path& one : extra) options.push_back(one.string());
            if (!stubObject.empty()) options.push_back(stubObject.string());
            options.insert(options.end(), {"-o", output});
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
            for (const std::string& linker : linkers) {
                commands.push_back({linker});
                commands.back().insert(commands.back().end(), options.begin(), options.end());
            }
            link(commands, "没有找到链接器 ld，可以用环境变量 RP_LD 指定；安卓版从自带的 gcc 中取得");
        }

        void linkProgram(const fs::path& object, const fs::path& output, const std::vector<fs::path>& extra) {
            std::vector<std::vector<std::string>> commands = compilerCommands();
            for (std::vector<std::string>& command : commands) {
                command.insert(command.end(), object.string());
                for (const fs::path& one : extra) command.push_back(one.string());
                command.insert(command.end(), {"-ldl", "-o", output.string()});
            }
            link(commands, "没有找到 C++ 编译器，生成独立的程序需要用它链接");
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

    void buildProgram(const std::string& ir, const fs::path& output, int level, const std::vector<Bridge>& bridges,
                      const std::vector<std::string>& supportIr) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        std::vector<fs::path> extra = compileIrModules(supportIr, directory.path, "support", level);
        for (const fs::path& one : compileBridges(bridges, directory.path, level)) extra.push_back(one);
        linkProgram(directory.path / "program.o", output, extra);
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
