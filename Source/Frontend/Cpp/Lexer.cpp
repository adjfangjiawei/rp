#include "Lexer.h"

#include <algorithm>

namespace rp::modules {

    namespace {

        int codepointLength(unsigned char c) {
            if (c < 0x80) return 1;
            if ((c & 0xE0) == 0xC0) return 2;
            if ((c & 0xF0) == 0xE0) return 3;
            if ((c & 0xF8) == 0xF0) return 4;
            return 1;
        }

        bool isWordCodepoint(const std::string& text, size_t i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            return c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        }

    }  // namespace

    std::vector<Token> tokenize(const std::string& source, const std::string& display) {
        std::vector<Token> tokens;
        size_t i = 0;
        int line = 1, col = 1;
        bool spaced = true;
        const size_t n = source.size();
        auto starts = [&](const char* s) {
            const size_t len = std::string(s).size();
            return i + len <= n && source.compare(i, len, s) == 0;
        };
        auto advanceOne = [&]() {
            if (i >= n) return;
            if (source[i] == '\n') { ++line; col = 1; i += 1; return; }
            i += (size_t)codepointLength(static_cast<unsigned char>(source[i]));
            ++col;
        };
        auto advanceBytes = [&](size_t count) {
            const size_t target = std::min(n, i + count);
            while (i < target) advanceOne();
        };
        while (i < n) {
            const unsigned char c = static_cast<unsigned char>(source[i]);
            if (c == ' ' || c == '\t' || c == '\r') { ++i; ++col; spaced = true; continue; }
            if (c == '\n') { ++i; ++line; col = 1; spaced = true; continue; }
            Token token;
            token.location = {display, line, col};
            token.spaced = spaced;
            spaced = false;
            if (c >= 0x80 && (starts("↑") || starts("↓"))) {
                token.kind = Token::Symbol;
                const int len = codepointLength(c);
                token.text = source.substr(i, (size_t)len);
                advanceBytes((size_t)len);
            } else if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                token.kind = Token::Word;
                const size_t begin = i;
                while (i < n && isWordCodepoint(source, i)) advanceBytes((size_t)codepointLength(static_cast<unsigned char>(source[i])));
                token.text = source.substr(begin, i - begin);
            } else {
                token.kind = Token::Symbol;
                const int len = codepointLength(c);
                token.text = source.substr(i, (size_t)len);
                advanceBytes((size_t)len);
            }
            tokens.push_back(std::move(token));
        }
        Token end;
        end.kind = Token::End;
        end.location = {display, line, col};
        tokens.push_back(end);
        return tokens;
    }

}  // namespace rp::modules
