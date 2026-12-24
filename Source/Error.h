#pragma once

#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace rp {

    // 源码位置，行列从1开始，列按字符计
    struct Location {
        int line = 1;
        int column = 1;
        int file = 0;  // 在 Sources 中的次序
    };

    // 程序用到的源文件，第一个是主程序，其余是 import 的模块
    struct Source {
        std::string name;
        std::string text;
    };
    using Sources = std::vector<Source>;

    // 词法、语法和运行时错误，遇到第一个即停止
    struct Error : std::runtime_error {
        Location location;

        Error(Location loc, const std::string& message) : std::runtime_error(message), location(loc) {}
    };

    // 输出“文件:行:列: 错误: 信息”和所在的源码行
    void report(std::ostream& output, const Sources& sources, const Error& error);

}  // namespace rp
