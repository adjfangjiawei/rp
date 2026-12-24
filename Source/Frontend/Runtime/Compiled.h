#pragma once

#include <string>

// 执行编译出的程序。它们使用 RuntimeApi.cpp 中的 rp_*
namespace rp {

    // 执行 rpc 编译出的动态库，返回退出码。正在执行的 rp 程序不受影响。path 中应有 '/'
    int runCompiled(const std::string& path);

}  // namespace rp
