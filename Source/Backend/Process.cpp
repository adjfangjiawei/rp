#include "Process.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rp {

    std::vector<std::string> splitWords(const char* text) {
        std::istringstream input(text ? text : "");
        return {std::istream_iterator<std::string>(input), {}};
    }

    // 执行程序，输出写到文件 log。没有这个程序时返回 127
    int runProgram(const std::vector<std::string>& command, const std::string& log) {
        std::vector<char*> arguments;
        for (const std::string& argument : command) arguments.push_back(const_cast<char*>(argument.c_str()));
        arguments.push_back(nullptr);
        std::string locale = "LC_ALL=C";  // 按英文的格式找出错误信息
        std::vector<char*> environment;
        for (char** item = environ; *item; ++item) {
            if (std::strncmp(*item, "LC_ALL=", 7) != 0) environment.push_back(*item);
        }
        environment.push_back(locale.data());
        environment.push_back(nullptr);

        const pid_t process = ::fork();
        if (process < 0) return -1;
        if (process == 0) {
            const int file = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            const int empty = ::open("/dev/null", O_RDONLY);
            if (file < 0 || empty < 0) ::_exit(126);
            ::dup2(empty, 0);
            ::dup2(file, 1);
            ::dup2(file, 2);
            environ = environment.data();
            ::execvp(arguments[0], arguments.data());
            ::_exit(errno == ENOENT || errno == EACCES ? 127 : 126);
        }
        int status = 0;
        while (::waitpid(process, &status, 0) < 0) {
            if (errno != EINTR) return -1;
        }
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), {}};
    }

    // 编译结果留在这里供以后使用，不能使用时为空
    std::filesystem::path cacheDirectory() {
        const char* base = std::getenv("XDG_CACHE_HOME");
        const char* home = std::getenv("HOME");
        std::filesystem::path path;
        if (base && *base == '/') {
            path = std::filesystem::path(base) / "rp";
        } else if (home && *home == '/') {
            path = std::filesystem::path(home) / ".cache" / "rp";
        } else {
            return {};
        }
        std::error_code error;
        std::filesystem::create_directories(path, error);
        struct stat info {};
        // 会执行其中的代码，因此不能让别人写入
        if (::stat(path.c_str(), &info) != 0 || info.st_uid != ::geteuid()) return {};
        if ((info.st_mode & 022) != 0 && ::chmod(path.c_str(), 0700) != 0) return {};
        return ::access(path.c_str(), W_OK) == 0 ? path : std::filesystem::path{};
    }

    std::uint64_t hashOf(std::string_view text) {
        std::uint64_t hash = 14695981039346656037u;
        for (const char c : text) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211u;
        return hash;
    }

}  // namespace rp

#endif
