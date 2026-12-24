#pragma once

#include <string>
#include <vector>

#include "Value.h"

namespace rp {

    // 标准库的函数。参数都是输入，总有一个结果；用户可以定义同名的函数取代它
    struct LibraryFunction {
        const char* name;
        size_t least;  // 参数的个数
        size_t most;
        bool views;  // 只读取参数，不把其中的元素放入结果，因此不必先复制
        Value (*call)(std::vector<Value>& arguments, Location location);
    };

    const LibraryFunction* findLibrary(const std::string& name);

}  // namespace rp
