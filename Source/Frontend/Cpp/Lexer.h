#pragma once

#include <string>
#include <vector>

#include "Module.h"

// 词法分析：把 .rp 源文本切成 Token 流（只有标识符与符号），供语法分析（Parser.h）消费。
// 本层只负责切分与定位，不判断语法；import/module 的语法在 Parser 中。
// 注释、字符串与数字字面量不在本任务语法内，词法层不提供其切分，出现即由语法层拒绝。
namespace rp::modules {

    struct Token {
        enum Kind { Word, Symbol, End } kind = End;
        std::string text;
        Location location;
        bool spaced = true;  // 与前一个 token 之间有空白/注释/换行
    };

    std::vector<Token> tokenize(const std::string& source, const std::string& display);

}  // namespace rp::modules
