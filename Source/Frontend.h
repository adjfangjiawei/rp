#pragma once

#include <string>
#include <vector>

#include "Lexer.h"

namespace rp {

    // 用 rp 写的词法分析器：执行 Library/语法.rp 的 tokens，结果与 tokenize 相同。
    // 标准库自己和模块的名字仍由 C++ 的词法分析器处理，前者是用 rp 写的编译器的起点
    std::vector<Token> tokenizeWithRp(const std::string& source, int file = 0);

    // 为真时，解析主程序和模块用 tokenizeWithRp。默认为假，因为解释执行比 C++ 慢得多
    extern bool useRpFrontend;

    // 标准库中可以直接使用的函数
    struct FunctionForm {
        std::string name;
        std::vector<std::string> inputs;
    };
    std::vector<FunctionForm> libraryFunctions();

}  // namespace rp
