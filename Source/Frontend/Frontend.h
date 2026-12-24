#pragma once

#include <string>
#include <vector>

#include "AST.h"
#include "Lexer.h"

// 有两套前端，解析的结果和错误信息完全相同：Cpp 目录中的用 C++ 写成，默认使用；Rp 目录中的用 rp 写成，嵌在程序里，
// 由前者解析后执行，把 rp 的源码变成语法树，因此 rp 可以解析自己。标准库总是由前者解析，它是后者的起点
namespace rp {

    // 为真时，parse 使用用 rp 写的前端。默认为假，因为解释执行比 C++ 慢得多
    extern bool useRpFrontend;

    Program parseWithRp(Sources& sources, const std::vector<std::string>& files);

    // 只切分为 token，执行 Rp/词法.rp
    std::vector<Token> tokenizeWithRp(const std::string& source, int file = 0);

    // 标准库中可以直接使用的函数
    struct FunctionForm {
        std::string name;
        std::vector<std::string> inputs;
    };
    std::vector<FunctionForm> libraryFunctions();

}  // namespace rp
