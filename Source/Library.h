#pragma once

#include <string>
#include <vector>

#include "Value.h"

namespace rp {

    // 标准库用 rp 写成，在 Library 目录中，构建时嵌入程序。librarySource 是各个文件依次连接的内容
    extern const std::string librarySource;

    // 标准库中无法用 rp 写出的函数：与系统、类型和内部存储有关。参数都是输入，总有一个结果
    struct LibraryFunction {
        const char* name;
        size_t least;  // 参数的个数
        size_t most;
        bool views;  // 只读取参数，不把其中的元素放入结果，因此不必先复制
        Value (*call)(std::vector<Value>& arguments, Location location);
    };

    const LibraryFunction* findLibrary(const std::string& name);

}  // namespace rp
