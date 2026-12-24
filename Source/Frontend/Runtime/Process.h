#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// 执行其他程序（C++ 编译器、链接器），以及存放编译结果的目录
namespace rp {

    std::vector<std::string> splitWords(const char* text);  // 以空白分隔，text 可以为空

    // 执行程序，输出写到文件 log，返回退出码。没有这个程序时返回 127
    int runProgram(const std::vector<std::string>& command, const std::string& log);

    std::string readFile(const std::filesystem::path& path);

    // $XDG_CACHE_HOME/rp 或 ~/.cache/rp，编译结果留在这里供以后使用。不能使用时为空
    std::filesystem::path cacheDirectory();

    std::uint64_t hashOf(std::string_view text);

}  // namespace rp
