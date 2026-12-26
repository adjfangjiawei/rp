#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <utility>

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

        // RP_LD_WAIT / RP_CXX_WAIT 时等它出现：安卓版第一次打开时在后台解压 gcc，完成后才有这个文件
        void waitExecutable(const std::string& path) {
            for (int i = 0; i < 1200 && ::access(path.c_str(), X_OK) != 0; ++i) ::usleep(100000);
        }

        // 生成可执行程序时用的链接驱动：RP_CXX 指定时只用它（RP_CXX_WAIT 时等它解压出来），否则依次试 c++、g++。
        // 后端不自动调用 clang++ 命令。
        std::vector<std::vector<std::string>> driverCommands() {
            if (const std::vector<std::string> driver = splitWords(chosen("RP_CXX").c_str()); !driver.empty()) {
                if (std::getenv("RP_CXX_WAIT")) waitExecutable(driver[0]);
                return {driver};
            }
            return {{"c++"}, {"g++"}};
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
            for (const fs::path& object : objects) options.push_back(object.string());
            for (const std::string& library : libraries) options.push_back("-l" + library);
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
            runCommands(commands, "没有找到链接器 ld，可以用环境变量 RP_LD 指定；安卓版从自带的 gcc 中取得", directory.path / "log");
        }

        // 链接可执行程序：用系统编译器驱动链接目标文件与 libraries 指定的系统库。
        void linkProgram(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            std::vector<std::vector<std::string>> commands = driverCommands();
            for (std::vector<std::string>& command : commands) {
                for (const fs::path& object : objects) command.push_back(object.string());
                command.insert(command.end(), {"-ldl"});
                for (const std::string& library : libraries) command.push_back("-l" + library);
                command.insert(command.end(), {"-o", output.string()});
            }
            runCommands(commands, "没有找到 C++ 编译器，生成独立的程序需要用它链接", directory.path / "log");
        }

    }  // namespace

    void link(const std::vector<fs::path>& objects, const std::filesystem::path& output, const std::vector<std::string>& libraries, bool shared) {
        if (objects.empty()) throw Failure("没有要链接的目标文件");
        if (shared) {
            linkShared(objects, output, libraries);
        } else {
            linkProgram(objects, output, libraries);
        }
    }

}  // namespace rp::backend
