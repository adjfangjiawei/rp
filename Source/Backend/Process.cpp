#include "Process.h"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

#ifndef _WIN32
#include <fcntl.h>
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

}  // namespace rp

#endif
