#pragma once

#include <map>
#include <string>
#include <vector>

#include "Bridge.h"
#include "Bytes.h"

namespace rp {

    // 标准库用 rp 和 extern "cpp" 写成，在 Library 目录中，构建时嵌入程序。librarySource 是基本的各个文件依次连接的内容，
    // extraLibrarySource 是网络、图像、界面和插件，用到时才解析；它可以使用前者，反过来不行，两者的函数不能同名
    extern const std::string librarySource;
    extern const std::string extraLibrarySource;

    // 用 rp 写的前端，即 Source/Frontend/Rp 中的各个文件
    extern const std::map<std::string, std::string> frontendSources;

    // 标准库中 extern "cpp" 导出的函数。构建时由 Embed.cpp 找出并编译，因此使用标准库不需要 C++ 编译器。参数都是输入
    struct LibraryFunction {
        const char* name;
        std::vector<std::string> inputs;
        size_t least;  // 参数的个数，inputs 中其余的有缺省值
        RpEntry entry;
    };
    extern const std::vector<LibraryFunction> libraryEntries;

    const LibraryFunction* findLibrary(const std::string& name);

}  // namespace rp
