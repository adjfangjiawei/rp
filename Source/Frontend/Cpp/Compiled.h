#pragma once

#include <string>

// 执行编译出的程序。程序是自包含的（运行时代码已经编进程序），这里只负责把它载入并调用入口
namespace rp {

    // 执行 rpc 编译出的动态库，返回退出码。正在执行的 rp 程序不受影响。path 中应有 '/'
    int runCompiled(const std::string& path);

}  // namespace rp
