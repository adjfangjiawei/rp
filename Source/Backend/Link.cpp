#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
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
                if (entry.path().filename().string().starts_with("程序-")) files.push_back({entry.last_write_time(error), entry.path()});
            }
            constexpr size_t limit = 100;
            if (files.size() <= limit) return;
            std::sort(files.begin(), files.end());
            for (size_t i = 0; i < files.size() - limit; ++i) fs::remove(files[i].second, error);
        }

        fs::path runtimeLibrary() {
            if (const std::string path = chosen("RP_RUNTIME"); !path.empty()) return path;
            std::error_code error;
            const fs::path directory = fs::read_symlink("/proc/self/exe", error).parent_path().parent_path();
            const fs::path installed = directory / "lib/librpruntime.a";
            return fs::exists(installed, error) ? installed : directory / "librpruntime.a";
        }

        void linkShared(const fs::path& object, const fs::path& output) {
            std::vector<std::vector<std::string>> commands;
            const std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s", object, "-o", output};
            std::vector<std::string> linkers = {"ld", "ld.lld", "gld"};
            if (const std::string linker = chosen("RP_LD"); !linker.empty()) linkers = {linker};
            for (const std::string& linker : linkers) {
                commands.push_back({linker});
                commands.back().insert(commands.back().end(), options.begin(), options.end());
            }
            link(commands, "没有找到链接器 ld，可以用环境变量 RP_LD 指定");
        }

        void linkProgram(const fs::path& object, const fs::path& output) {
            const fs::path runtime = runtimeLibrary();
            if (!fs::exists(runtime)) throw Failure("找不到运行时库 " + runtime.string() + "，可以用环境变量 RP_RUNTIME 指定");
            std::vector<std::vector<std::string>> commands = {{"c++"}, {"g++"}, {"clang++"}};
            if (const std::vector<std::string> compiler = splitWords(chosen("RP_CXX").c_str()); !compiler.empty()) commands = {compiler};
            for (std::vector<std::string>& command : commands) command.insert(command.end(), {object, runtime, "-ldl", "-o", output});
            link(commands, "没有找到 C++ 编译器，生成独立的程序需要用它链接");
        }

    }  // namespace

    void buildShared(const std::string& ir, const fs::path& output, int level) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        linkShared(directory.path / "program.o", output);
    }

    void buildProgram(const std::string& ir, const fs::path& output, int level) {
        WorkingDirectory directory;
        compile(ir, directory.path / "program.o", level);
        linkProgram(directory.path / "program.o", output);
    }

    Built::Built(const std::string& ir, int level) {
        // 运行时库的接口随 rpc 改变，因此换了 rpc 就要重新编译
        struct stat self {};
        ::stat("/proc/self/exe", &self);
        const std::string name = "程序-" + std::to_string(hashOf(ir)) + "-" + std::to_string(hashOf(std::to_string(ir.size()) + ir)) + "-" +
                                 std::to_string(hashOf(std::to_string(self.st_mtime) + "." + std::to_string(self.st_size) + "." + std::to_string(level))) + ".so";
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
        linkShared(object, output);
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
