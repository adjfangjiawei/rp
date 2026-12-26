#pragma once

#include <string>
#include <vector>

#include "Module.h"

// 词法分析：把 .rp 源文本切成 Token 流（名字/数/字符串/符号），供语法分析（Parser.h）消费。
// 本层只负责切分与定位，不判断语法；import/module 的语法在 Parser 中。
namespace rp::modules {

    struct Token {
        enum Kind { Word, Number, String, Symbol, End } kind = End;
        std::string text;
        Location location;
        bool spaced = true;  // 与前一个 token 之间有空白/注释/换行
    };

    std::vector<Token> tokenize(const std::string& source, const std::string& display);

}  // namespace rp::modules
