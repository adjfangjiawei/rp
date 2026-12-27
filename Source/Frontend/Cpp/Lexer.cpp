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
        const size_t n = source.size();
        tokens.reserve(n / 6 + 16);
        size_t i = 0;
        int line = 1, col = 1;
        bool spaced = true;
        auto advanceOne = [&]() {
            if (i >= n) return;
            if (source[i] == '\n') { ++line; col = 1; i += 1; return; }
            i += (size_t)codepointLength(static_cast<unsigned char>(source[i]));
            ++col;
        };
        while (i < n) {
            const unsigned char c = static_cast<unsigned char>(source[i]);
            if (c == ' ' || c == '\t' || c == '\r') { ++i; ++col; spaced = true; continue; }
            if (c == '\n') { ++i; ++line; col = 1; spaced = true; continue; }
            Token token;
            token.file = &display;
            token.line = line;
            token.col = col;
            token.spaced = spaced;
            spaced = false;
            // ↑(U+2191)/↓(U+2193) 的 UTF-8 为 E2 86 91/93: 直接字节判断, 免旧 starts() 每
            // 次构造 std::string 再比较的分配与扫描。
            const bool arrow = c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x86 &&
                               (static_cast<unsigned char>(source[i + 2]) == 0x91 || static_cast<unsigned char>(source[i + 2]) == 0x93);
            if (arrow) {
                token.kind = Token::Symbol;
                token.text = std::string_view(source).substr(i, 3);
                i += 3;
                ++col;
            } else if (c == '"') {
                // 字符串: text 只含引号内原始内容(转义不展开, 由 Parser 在 import 路径处展开);
                // 反斜杠转义下一字符(免 " 误判闭合); 换行/文件结束未闭合则标 unterminated 交语法层报错。
                token.kind = Token::String;
                advanceOne();  // 开引号
                const size_t contentBegin = i;
                bool closed = false;
                while (i < n) {
                    const char ch = source[i];
                    if (ch == '\n') break;
                    if (ch == '\\' && i + 1 < n && source[i + 1] != '\n') { advanceOne(); advanceOne(); continue; }
                    if (ch == '"') { closed = true; break; }
                    advanceOne();
                }
                token.text = std::string_view(source).substr(contentBegin, i - contentBegin);
                token.unterminated = !closed;
                if (closed) advanceOne();  // 闭引号
            } else if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                token.kind = Token::Word;
                const size_t begin = i;
                while (i < n && isWordCodepoint(source, i)) {
                    const size_t len = (size_t)codepointLength(static_cast<unsigned char>(source[i]));
                    i += len;
                    ++col;
                }
                token.text = std::string_view(source).substr(begin, i - begin);
            } else {
                token.kind = Token::Symbol;
                const size_t len = (size_t)codepointLength(c);
                token.text = std::string_view(source).substr(i, len);
                i += len;
                ++col;
            }
            tokens.push_back(token);
        }
        Token end;
        end.kind = Token::End;
        end.file = &display;
        end.line = line;
        end.col = col;
        tokens.push_back(end);
        return tokens;
    }

}  // namespace rp::modules
