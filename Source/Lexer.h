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

        bool is(const char* symbol) const { return kind == TokenKind::Symbol && text == symbol; }
        bool isWord(const char* word) const { return kind == TokenKind::Word && text == word; }
    };

    // 把 UTF-8 源码切分为 token，最后一个总是 End
    std::vector<Token> tokenize(const std::string& source);

}  // namespace rp
