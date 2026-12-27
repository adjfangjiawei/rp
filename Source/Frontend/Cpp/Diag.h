#pragma once

#include <stdexcept>
#include <string>
#include <utility>

// 诊断位置与错误类型（模块系统各层共用）：Location 由词法层在取值时物化（文件显示名+行列），
// Error 携带 Location 抛出并由驱动层打印。此头不依赖其余模块类型，可被任何层引用。
namespace rp::modules {

    struct Location {
        std::string file;
        int line = 1;
        int col = 1;
    };

    struct Error : std::runtime_error {
        Location location;
        Error(Location location, const std::string& message) : std::runtime_error(message), location(std::move(location)) {}
    };

    inline std::string describeLocation(const Location& location) {
        return location.file + ":" + std::to_string(location.line) + ":" + std::to_string(location.col);
    }

}  // namespace rp::modules
