#pragma once

#include <filesystem>
#include <string>
#include <vector>

// 后端内部工具：执行外部程序（链接器、系统编译器驱动）并读取它写出的日志
namespace rp {

    std::vector<std::string> splitWords(const char* text);  // 以空白分隔，text 可以为空

    // 执行程序，输出写到文件 log，返回退出码。没有这个程序时返回 127
    int runProgram(const std::vector<std::string>& command, const std::string& log);

    std::string readFile(const std::filesystem::path& path);

}  // namespace rp
