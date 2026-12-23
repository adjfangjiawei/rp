#pragma once

#include <stdexcept>
#include <string>

namespace rp {

    // 源码位置，行列从1开始，列按字符计
    struct Location {
        int line = 1;
        int column = 1;
    };

    // 词法、语法和运行时错误，遇到第一个即停止
    struct Error : std::runtime_error {
        Location location;

        Error(Location loc, const std::string& message) : std::runtime_error(message), location(loc) {}
    };

}  // namespace rp
