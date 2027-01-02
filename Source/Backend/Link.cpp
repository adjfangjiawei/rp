#include <sys/stat.h>
#include <unistd.h>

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

        // 后端只执行链接器 ld，绝不执行任何编译器。RP_LD 指定时只用它（RP_LD_WAIT 时等它解压出来），
        // 否则依次试本程序旁边的 ld、ld、ld.lld、gld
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

        // 链接 .so：ld -shared 目标文件与 libraries 指定的系统库（每个库名加 -l，默认 stdc++）。
        // 直接用 ld 时没有启动文件提供 __dso_handle，补一个弱定义的目标（内部用 compile 编一小段 IR）。
        void linkShared(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            fs::path stubObject = directory.path / "handle.o";
            {
                try {
                    compile("@__dso_handle = weak hidden global ptr null, align 8\n", stubObject, 0);
                } catch (...) {
                    stubObject.clear();
                }
            }
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s"};
            for (const fs::path& object : objects) options.push_back(object.string());
            // 链接标准：除恒需的 -lc 外一律 --as-needed——无未定义符号引用的库不产生 DT_NEEDED（此前 -lm 无条件链入，致所有产物白链 libm）
            options.push_back("--as-needed");
            for (const std::string& library : libraries) options.push_back("-l" + library);
            options.push_back("-lm");
            options.insert(options.end(), {"--no-as-needed", "-lc"});
            if (!stubObject.empty()) options.push_back(stubObject.string());
            options.insert(options.end(), {"-o", output.string()});
            runCommands(linkerCommands(options), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
        }

        // 链接可执行程序：ld -pie，启动文件 Scrt1.o/crti.o/crtn.o 按精确文件名在 ld 的搜索目录里找（-l:），
        // 动态加载器按本机架构。后端不认识 gcc/clang，不找任何目录，只拼这几个参数。
        void linkExecutable(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            std::vector<std::string> options = {"-pie", "--eh-frame-hdr", "-z", "noexecstack", "-z", "relro"};
#if defined(__x86_64__)
            options.insert(options.end(), {"--dynamic-linker", "/lib64/ld-linux-x86-64.so.2"});
#elif defined(__aarch64__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux-aarch64.so.1"});
#elif defined(__arm__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux-armhf.so.3"});
#elif defined(__i386__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux.so.2"});
#endif
            options.insert(options.end(), {"-l:Scrt1.o", "-l:crti.o"});
            for (const fs::path& object : objects) options.push_back(object.string());
            // 链接标准同上：-ldl 与 libraries（默认 stdc++ 等）及 -lm 全部 --as-needed，无引用不链；仅 -lc 为启动/运行界面恒需
            options.push_back("--as-needed");
            options.push_back("-ldl");
            for (const std::string& library : libraries) options.push_back("-l" + library);
            options.insert(options.end(), {"-lm", "--no-as-needed", "-lc", "-l:crtn.o", "-o", output.string()});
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
