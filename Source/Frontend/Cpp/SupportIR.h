#pragma once

#include <string>
#include <vector>

namespace rp {

    // C++ 前端在构建时把解释执行用的 C++ 支持代码编译成 LLVM IR，编译用户程序时
    // 把这些 IR 模块交给后端一起编译。后端只编译 IR，不链接任何预编译的核心库。
    extern const std::vector<std::string> cppSupportIr;
    extern const std::string cppBridge;  // Bridge.h 的内容，生成 extern "cpp" 桥时放在前面

}  // namespace rp
