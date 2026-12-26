#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>

#include "Backend.h"
#include "Process.h"

namespace rp::backend {

    namespace {

        namespace fs = std::filesystem;

        // 离开时删除，用于存放日志与 __dso_handle 的弱定义目标
        class TemporaryDirectory {
          public:
            TemporaryDirectory() {
                std::error_code error;
                std::string name = (fs::temp_directory_path(error) / "rp-link-XXXXXX").string();
                if (error || !::mkdtemp(name.data())) throw Failure("不能建立临时目录");
                path = name;
            }
            ~TemporaryDirectory() {
                std::error_code ignored;
                if (!path.empty()) fs::remove_all(path, ignored);
            }
            TemporaryDirectory(const TemporaryDirectory&) = delete;

            fs::path path;
        };

        // 依次尝试各个命令，直到找到存在的并成功；都不存在时报 missing
        void runCommands(const std::vector<std::vector<std::string>>& commands, const char* missing, const fs::path& log) {
            for (const std::vector<std::string>& command : commands) {
                const int status = runProgram(command, log.string());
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

        // RP_LD_WAIT 时等它出现：安卓版第一次打开时在后台解压链接器，完成后才有这个文件
        void waitExecutable(const std::string& path) {
            for (int i = 0; i < 1200 && ::access(path.c_str(), X_OK) != 0; ++i) ::usleep(100000);
        }

        // 后端只执行链接器 ld，绝不执行任何 C++ 编译器。生成各候选链接命令：
        // RP_LD 指定时只用它（RP_LD_WAIT 时等它解压出来），否则依次试本程序旁边的 ld、ld、ld.lld、gld
        std::vector<std::vector<std::string>> linkerCommands(const std::vector<std::string>& options) {
            std::vector<std::string> linkers;
            if (const std::string linker = chosen("RP_LD"); !linker.empty()) {
                if (std::getenv("RP_LD_WAIT")) waitExecutable(linker);
                linkers = {linker};
            } else {
                // 本程序旁边的 ld：安卓版把 ld 放在同一个 lib 目录里，改名为 libgld.so
                std::error_code error;
                const fs::path exeDirectory = fs::read_symlink("/proc/self/exe", error).parent_path();
                if (!error) {
                    for (const char* name : {"libgld.so", "libld.so", "ld"}) {
                        const fs::path candidate = exeDirectory / name;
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
            return commands;
        }

        bool fileExists(const fs::path& path) {
            std::error_code error;
            return fs::exists(path, error);
        }

        // 在给定目录里依次找名字，找到的第一个；找不到为空。只查文件，不执行任何程序。
        fs::path findFirst(const std::vector<fs::path>& directories, std::initializer_list<const char*> names) {
            for (const fs::path& directory : directories) {
                for (const char* name : names) {
                    const fs::path candidate = directory / name;
                    if (fileExists(candidate)) return candidate;
                }
            }
            return {};
        }

        // gcc 运行库目录（含 libstdc++.so、libgcc.a、crtbegin.o 等）：ld 的默认搜索路径不含它，链接时用 -L 加上。
        // 目录形如 /usr/lib/gcc/<目标三元组>/<版本>/，版本从高到低
        std::vector<fs::path> gccLibraryDirectories() {
            std::vector<fs::path> result;
            std::error_code error;
            for (const fs::directory_entry& triplet : fs::directory_iterator("/usr/lib/gcc", error)) {
                std::vector<fs::path> versions;
                for (const fs::directory_entry& version : fs::directory_iterator(triplet.path(), error)) {
                    if (fs::is_directory(version.path(), error)) versions.push_back(version.path());
                }
                std::sort(versions.begin(), versions.end(), [](const fs::path& a, const fs::path& b) { return a.string() > b.string(); });
                for (const fs::path& version : versions) {
                    if (fileExists(version / "libstdc++.so") || fileExists(version / "libgcc.a")) result.push_back(version);
                }
            }
            return result;
        }

        // 本机 libc 库目录（启动文件 crt1.o、crti.o、crtn.o 与 libc.so 所在）
        std::vector<fs::path> libcDirectories() {
            std::vector<fs::path> result;
            for (const char* directory : {"/usr/local/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu",
                                          "/usr/lib64", "/lib64", "/usr/lib", "/lib"}) {
                if (fileExists(directory)) result.emplace_back(directory);
            }
            return result;
        }

        void addLibraryDirectories(std::vector<std::string>& options, const std::vector<fs::path>& directories) {
            for (const fs::path& directory : directories) options.push_back("-L" + directory.string());
        }

        // 可执行程序的动态加载器路径，按 RP_TARGET 或本机架构。未知架构时为空（不传 --dynamic-linker，用 ld 默认）
        std::string dynamicLinker() {
            std::string arch;
            if (const char* target = std::getenv("RP_TARGET"); target && *target) {
                arch.assign(target);
                arch = arch.substr(0, arch.find('-'));
            }
            if (arch.empty()) {
#if defined(__x86_64__)
                arch = "x86_64";
#elif defined(__aarch64__)
                arch = "aarch64";
#elif defined(__arm__)
                arch = "arm";
#elif defined(__i386__)
                arch = "i386";
#endif
            }
            if (arch == "x86_64") return "/lib64/ld-linux-x86-64.so.2";
            if (arch == "aarch64") return "/lib/ld-linux-aarch64.so.1";
            if (arch == "arm" || arch == "armv7a" || arch == "armv6l") return "/lib/ld-linux-armhf.so.3";
            if (arch == "i386" || arch == "i686" || arch == "i586") return "/lib/ld-linux.so.2";
            return "";
        }

        // 链接 .so：只用 ld 直接链接目标文件与 libraries 指定的系统库（每个库名加 -l，默认 stdc++）。
        // 直接用 ld 时没有 crt 提供 __dso_handle，补一个弱定义的目标（用一小段 IR 交给 compile 编，不调用外部编译器）。
        void linkShared(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            fs::path stubObject;
            {
                stubObject = directory.path / "handle.o";
                try {
                    compile("@__dso_handle = weak hidden global ptr null, align 8\n", stubObject, 0);
                } catch (...) {
                    stubObject.clear();
                }
            }
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s"};
            addLibraryDirectories(options, gccLibraryDirectories());
            addLibraryDirectories(options, libcDirectories());
            for (const fs::path& object : objects) options.push_back(object.string());
            for (const std::string& library : libraries) options.push_back("-l" + library);
            if (!stubObject.empty()) options.push_back(stubObject.string());
            options.insert(options.end(), {"-o", output.string()});
            runCommands(linkerCommands(options), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
        }

        // 链接可执行程序：只用 ld，启动文件与默认库自己找（只查目录，不执行 C++ 编译器）：
        // Scrt1.o/crt1.o、crti.o、crtbegin(S).o 在目标文件之前，库与 crtend(S).o、crtn.o 在其后。
        void linkExecutable(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            std::vector<fs::path> directories = gccLibraryDirectories();
            const std::vector<fs::path> libcDirs = libcDirectories();
            directories.insert(directories.end(), libcDirs.begin(), libcDirs.end());

            const fs::path start = findFirst(directories, {"Scrt1.o", "crt1.o"});
            const fs::path init = findFirst(directories, {"crti.o"});
            const fs::path begin = findFirst(directories, {"crtbeginS.o", "crtbegin.o"});
            const fs::path end = begin.filename() == "crtbeginS.o" ? findFirst(directories, {"crtendS.o", "crtend.o"})
                                                                   : findFirst(directories, {"crtend.o", "crtendS.o"});
            const fs::path fini = findFirst(directories, {"crtn.o"});
            std::string missing;
            if (start.empty()) missing += " Scrt1.o/crt1.o";
            if (init.empty()) missing += " crti.o";
            if (begin.empty()) missing += " crtbegin.o/crtbeginS.o";
            if (end.empty()) missing += " crtend.o/crtendS.o";
            if (fini.empty()) missing += " crtn.o";
            if (!missing.empty()) {
                throw Failure("链接可执行程序缺少启动文件" + missing +
                              "：需要本机装有 libc 开发文件与 libstdc++ 开发文件；后端只用 ld 链接，不执行 C++ 编译器");
            }

            std::vector<std::string> options = {"-pie", "--eh-frame-hdr", "-z", "noexecstack", "-z", "relro"};
            if (const std::string interpreter = dynamicLinker(); !interpreter.empty()) {
                options.insert(options.end(), {"--dynamic-linker", interpreter});
            }
            addLibraryDirectories(options, directories);
            options.push_back(start.string());
            options.push_back(init.string());
            options.push_back(begin.string());
            for (const fs::path& object : objects) options.push_back(object.string());
            if (!findFirst(directories, {"libdl.so", "libdl.a"}).empty()) options.push_back("-ldl");
            for (const std::string& library : libraries) options.push_back("-l" + library);
            if (!findFirst(directories, {"libgcc.a"}).empty()) options.push_back("-lgcc");
            if (!findFirst(directories, {"libgcc_s.so"}).empty()) options.insert(options.end(), {"--as-needed", "-lgcc_s", "--no-as-needed"});
            options.push_back("-lc");
            options.push_back(end.string());
            options.push_back(fini.string());
            options.insert(options.end(), {"-o", output.string()});
            runCommands(linkerCommands(options), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
        }

    }  // namespace

    void link(const std::vector<fs::path>& objects, const std::filesystem::path& output, const std::vector<std::string>& libraries, bool shared) {
        if (objects.empty()) throw Failure("没有要链接的目标文件");
        if (shared) {
            linkShared(objects, output, libraries);
        } else {
            linkExecutable(objects, output, libraries);
        }
    }

}  // namespace rp::backend
