#pragma once

#include <string>
#include <vector>

#include "Error.h"

namespace rp {

    enum class TokenKind { End, Word, Number, String, Symbol };

    struct Token {
        TokenKind kind;
        std::string text;  // 单词、数字和符号为原文，字符串为转义后的内容
        Location location;
        bool spaced;  // 与前一个 token 之间有空白或注释
        int endLine = location.line;  // 结尾所在的行，只有跨行的字符串与开头不同；extern "cpp"{…} 的内容也是字符串

        bool is(const char* symbol) const { return kind == TokenKind::Symbol && text == symbol; }
        bool isWord(const char* word) const { return kind == TokenKind::Word && text == word; }
    };

    // 把 UTF-8 源码切分为 token，最后一个总是 End
    std::vector<Token> tokenize(const std::string& source, int file = 0);

}  // namespace rp
