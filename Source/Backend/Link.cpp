#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <utility>

#include "Backend.h"
#include "Process.h"

namespace rp {
    extern const std::string cppBridge;  // Bridge.h 的内容，编译 extern "cpp" 的桥时写到临时目录
    extern const std::vector<std::pair<std::string, std::string>> cppRuntime;  // 运行时的源码，编译用户程序时当作普通代码编进去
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
                if (entry.path().filename().string().starts_with("程序-")) files.push_back({entry.last_write_time(error), entry.path()});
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

        // 运行时源码的内容指纹：源码变了，编好的目标文件和缓存中的程序都失效
        std::string runtimeMark() {
            std::string mark = "v1";
            for (const auto& [name, text] : cppRuntime) {
                mark += name;
                mark += std::to_string(text.size());
                mark += text;
            }
            return mark;
        }

        // 把运行时源码编成目标文件。只编一次，结果留在缓存目录中（按源码内容和编译器分开），
        // 以后每个程序都直接链接这些目标文件——编译出的程序自包含，不需要执行它的程序提供任何符号。
        // 源码和头文件写在同一目录，相互之间的 #include 按同目录查找。
        std::vector<fs::path> compileRuntime(const fs::path& fallback) {
            const std::vector<std::string> first = compilerCommands().front();
            const std::string compiler = first.empty() ? "" : first[0];
            const fs::path cache = cacheDirectory();
            const fs::path base = cache.empty() ? fallback : cache / ("运行时-" + std::to_string(hashOf(runtimeMark() + compiler)));
            std::error_code error;
            fs::create_directories(base, error);
            std::vector<fs::path> objects;
            bool complete = !cache.empty();
            for (const auto& [name, text] : cppRuntime) {
                if (!name.ends_with(".cpp")) continue;
                const fs::path object = base / (name.substr(0, name.size() - 4) + ".o");
                objects.push_back(object);
                if (!fs::exists(object, error)) complete = false;
            }
            if (complete) return objects;
            for (const auto& [name, text] : cppRuntime) writeFile(base / name, text);
            const std::string log = base / "runtime-log";
            for (const auto& [name, text] : cppRuntime) {
                if (!name.ends_with(".cpp")) continue;
                const fs::path object = base / (name.substr(0, name.size() - 4) + ".o");
                if (fs::exists(object, error)) continue;
                const fs::path temporary = object.string() + "-" + std::to_string(::getpid()) + ".tmp";
                const std::vector<std::string> arguments = {"-std=c++20", "-O2", "-w", "-fPIC", "-fvisibility=hidden",
                                                            "-I" + base.string(), "-c", (base / name).string(), "-o", temporary.string()};
                bool found = false;
                for (std::vector<std::string>& command : compilerCommands()) {
                    command.insert(command.end(), arguments.begin(), arguments.end());
                    const int status = runProgram(command, log);
                    if (status == 127) continue;
                    found = true;
                    if (status != 0) {
                        std::string failure = readFile(log);
                        while (!failure.empty() && failure.back() == '\n') failure.pop_back();
                        throw Failure("编译运行时失败（" + command[0] + "）：" + failure);
                    }
                    break;
                }
                if (!found) throw Failure("没有找到 C++ 编译器，编译程序需要 c++、g++ 或 clang++，或用环境变量 RP_CXX 指定");
                fs::rename(temporary, object, error);
                if (error) fs::remove(temporary, error);
            }
            return objects;
        }

        // 把每个桥编成目标文件，内容相同的只编一次，返回它们的位置。编译与运行时编译桥的方式相同，只是现在就编好并链接进程序
        std::vector<fs::path> compileBridges(const std::vector<Bridge>& bridges, const fs::path& directory) {
            std::vector<fs::path> objects;
            if (bridges.empty()) return objects;
            writeFile(directory / "bridge.h", rp::cppBridge);
            const std::string log = directory / "bridge-log";
            std::set<std::string> seen;
            for (const Bridge& bridge : bridges) {
                if (!seen.insert(bridge.source + '\0' + bridge.flags + '\0' + bridge.directory).second) continue;
                const std::string number = std::to_string(objects.size());
                const fs::path source = directory / ("bridge" + number + ".cpp");
                const fs::path object = directory / ("bridge" + number + ".o");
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
                arguments.insert(arguments.end(), {"-c", source.string(), "-o", object.string()});
                // 某一类实例化编不出来时去掉那一段再编：先去签名式通用实例化（//[[rp-generic-b]] …），
                // 再去编译时定的具体实例化（//[[rp-inst]] …），留固定参数的函数和转发式通用实例化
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
                    if (!stripped) stripped = strip(text, "//[[rp-inst]]\n", "//[[rp-inst-end]]\n");
                    if (!stripped) throw Failure("编译 extern \"cpp\" 失败（" + compiler + "）：" + failure);
                }
                objects.push_back(object);
            }
            return objects;
        }

        void linkShared(const fs::path& object, const fs::path& output, const std::vector<fs::path>& bridges, const std::vector<fs::path>& runtime) {
            std::vector<std::vector<std::string>> commands;
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s", object};
            for (const fs::path& one : runtime) options.push_back(one.string());
            for (const fs::path& bridge : bridges) options.push_back(bridge.string());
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

        void linkProgram(const fs::path& object, const fs::path& output, const std::vector<fs::path>& bridges, const std::vector<fs::path>& runtime) {
            std::vector<std::vector<std::string>> commands = compilerCommands();
            for (std::vector<std::string>& command : commands) {
                command.insert(command.end(), object.string());
                for (const fs::path& one : runtime) command.push_back(one.string());
                for (const fs::path& bridge : bridges) command.push_back(bridge.string());
                command.insert(command.end(), {"-ldl", "-o", output.string()});
            }
            link(commands, "没有找到 C++ 编译器，生成独立的程序需要用它链接");
        }

    }  // namespace

    void buildShared(const std::string& ir, const fs::path& output, int level, const std::vector<Bridge>& bridges) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        linkShared(directory.path / "program.o", output, compileBridges(bridges, directory.path), compileRuntime(directory.path));
    }

    void buildProgram(const std::string& ir, const fs::path& output, int level, const std::vector<Bridge>& bridges) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        linkProgram(directory.path / "program.o", output, compileBridges(bridges, directory.path), compileRuntime(directory.path));
    }

    Built::Built(const std::string& ir, int level, const std::vector<Bridge>& bridges) {
        // 运行时库的接口随 rpc 改变，因此换了 rpc 就要重新编译
        struct stat self {};
        ::stat("/proc/self/exe", &self);
        const char* target = std::getenv("RP_TARGET");
        std::string bridgeMark = bridges.empty() ? "n" : "b";
        for (const Bridge& bridge : bridges) bridgeMark += bridge.source + bridge.flags + bridge.directory;
        const std::string name = "程序-" + std::to_string(hashOf(ir)) + "-" + std::to_string(hashOf(std::to_string(ir.size()) + ir)) + "-" +
                                 std::to_string(hashOf(bridgeMark)) + "-" + std::to_string(hashOf(runtimeMark())) + "-" +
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
        linkShared(object, output, compileBridges(bridges, directory.path), compileRuntime(directory.path));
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
