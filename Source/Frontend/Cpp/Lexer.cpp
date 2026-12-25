#include "Lexer.h"

#include "Cpp.h"

#include <cstdint>
#include <initializer_list>

namespace rp {

    namespace {

        bool isDigit(char c) { return c >= '0' && c <= '9'; }

        // 标识符可以使用中文等文字，但不能含有箭头、数学符号和中文标点
        bool isWordChar(uint32_t c) {
            if (c < 0x80) {
                return isDigit(static_cast<char>(c)) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
            }
            bool symbol = c < 0xAA || c == 0xD7 || c == 0xF7 || (c >= 0x2000 && c <= 0x2BFF) ||
                          (c >= 0x3000 && c <= 0x3004) || (c >= 0x3008 && c <= 0x3020) || c == 0xFEFF ||
                          (c >= 0xFF00 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) ||
                          (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65);
            return !symbol;
        }

        void appendUtf8(std::string& out, uint32_t c) {
            if (c < 0x80) {
                out += static_cast<char>(c);
            } else if (c < 0x800) {
                out += static_cast<char>(0xC0 | (c >> 6));
                out += static_cast<char>(0x80 | (c & 0x3F));
            } else if (c < 0x10000) {
                out += static_cast<char>(0xE0 | (c >> 12));
                out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (c & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | (c >> 18));
                out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
                out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (c & 0x3F));
            }
        }

        class Lexer {
          public:
            Lexer(const std::string& source, int file) : source(source) { location.file = file; }

            std::vector<Token> run() {
                if (peek() == '\xEF' && peek(1) == '\xBB' && peek(2) == '\xBF') {
                    pos = 3;  // 跳过 BOM
                }
                while (true) {
                    size_t end = pos;
                    skipBlanks();
                    bool spaced = pos != end;
                    Location start = location;
                    if (atEnd()) {
                        tokens.push_back({TokenKind::End, "", start, spaced});
                        return tokens;
                    }
                    if (isDigit(peek())) {
                        // 点号后是下标，a.0.1 不能把 0.1 当成小数
                        bool isIndex = !tokens.empty() && tokens.back().is(".");
                        tokens.push_back({TokenKind::Number, isIndex ? scanDigits() : scanNumber(), start, spaced});
                    } else if (peek() == '"') {
                        tokens.push_back({TokenKind::String, scanString(), start, spaced});
                        tokens.back().endLine = location.line;
                    } else if (isWordChar(decode().codepoint)) {
                        size_t begin = pos;
                        while (!atEnd() && isWordChar(decode().codepoint)) {
                            advance();
                        }
                        tokens.push_back({TokenKind::Word, source.substr(begin, pos - begin), start, spaced});
                    } else {
                        tokens.push_back({TokenKind::Symbol, scanSymbol(), start, spaced});
                        if (startsCpp()) scanCpp();
                    }
                }
            }

          private:
            struct Decoded {
                uint32_t codepoint;
                size_t length;
            };

            const std::string& source;
            std::vector<Token> tokens;
            size_t pos = 0;
            Location location;
            int spanning = 0;  // 最近一个跨行的字符串从哪一行开始，没有则为 0

            bool atEnd() const { return pos >= source.size(); }
            char peek(size_t offset = 0) const { return pos + offset < source.size() ? source[pos + offset] : '\0'; }

            Decoded decode() const {
                auto byte = [&](size_t i) { return static_cast<uint32_t>(static_cast<unsigned char>(peek(i))); };
                uint32_t first = byte(0);
                if (first < 0x80) {
                    return {first, 1};
                }
                size_t length = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : 2;
                uint32_t codepoint = first & (0x7F >> length);
                bool valid = first >= 0xC2 && first <= 0xF4;
                for (size_t i = 1; i < length; ++i) {
                    valid = valid && (byte(i) & 0xC0) == 0x80;
                    codepoint = (codepoint << 6) | (byte(i) & 0x3F);
                }
                static constexpr uint32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
                if (!valid || codepoint < minimum[length] || codepoint > 0x10FFFF ||
                    (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
                    throw Error(location, "源码不是有效的 UTF-8");
                }
                return {codepoint, length};
            }

            // 前进一个字符
            void advance() {
                Decoded current = decode();
                pos += current.length;
                if (current.codepoint == '\n') {
                    ++location.line;
                    location.column = 1;
                } else {
                    ++location.column;
                }
            }

            // 刚读完 extern "cpp"{ 或 extern "cpp" "编译选项"{
            bool startsCpp() const {
                if (tokens.empty() || !tokens.back().is("{")) return false;
                size_t i = tokens.size() - 1;
                size_t strings = 0;
                for (; i > 0 && tokens[i - 1].kind == TokenKind::String; --i) ++strings;
                return i > 0 && strings >= 1 && strings <= 2 && tokens[i - 1].isWord("extern") && !(i > 1 && tokens[i - 2].is("."));
            }

            // 花括号中的 C++ 代码原样成为一个字符串
            void scanCpp() {
                const Location open = tokens.back().location;
                const Location start = location;
                const size_t begin = pos;
                const size_t end = findCppEnd(source, pos);
                if (end == std::string::npos) throw Error(open, "extern \"cpp\" 的 '{' 没有配对的 '}'");
                while (pos < end) advance();
                tokens.push_back({TokenKind::String, source.substr(begin, end - begin), start, false, location.line});
            }

            // "//" 紧跟在操作数之后，且后面紧接另一个操作数时是整除，否则是注释。begin 为空白的起点
            bool isIntegerDivision(size_t begin) {
                if (pos != begin || tokens.empty()) return false;
                const Token& last = tokens.back();
                if (last.is("(") && peek(2) == ')') return true;  // 重载整除的函数 (//)
                bool operand = last.kind == TokenKind::Word || last.kind == TokenKind::Number || last.is(")") ||
                               last.is("]");
                if (!operand || pos + 2 >= source.size()) return false;
                pos += 2;
                bool result = peek() == '(' || peek() == '-' || isWordChar(decode().codepoint);
                pos -= 2;
                return result;
            }

            void skipBlanks() {
                size_t begin = pos;
                while (!atEnd()) {
                    char c = peek();
                    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                        advance();
                    } else if (c == '/' && peek(1) == '/') {
                        if (isIntegerDivision(begin)) return;
                        while (!atEnd() && peek() != '\n') advance();
                    } else if (c == '/' && peek(1) == '*') {
                        Location start = location;
                        advance();
                        advance();
                        while (!(peek() == '*' && peek(1) == '/')) {
                            if (atEnd()) throw Error(start, "注释没有结束");
                            advance();
                        }
                        advance();
                        advance();
                    } else {
                        return;
                    }
                }
            }

            void takeDigits(std::string& out) {
                while (isDigit(peek())) {
                    out += peek();
                    advance();
                }
            }

            std::string scanDigits() {
                std::string text;
                takeDigits(text);
                return text;
            }

            // 与 JSON 的数字格式一致：不允许前导0，小数点两侧必须有数字
            std::string scanNumber() {
                Location start = location;
                std::string text = scanDigits();
                if (text.size() > 1 && text[0] == '0') {
                    throw Error(start, "数字不能以 0 开头");
                }
                if (peek() == '.' && isDigit(peek(1))) {
                    text += '.';
                    advance();
                    takeDigits(text);
                }
                if (peek() == 'e' || peek() == 'E') {
                    size_t sign = peek(1) == '+' || peek(1) == '-' ? 1 : 0;
                    if (isDigit(peek(1 + sign))) {
                        for (size_t i = 0; i <= sign; ++i) {
                            text += peek();
                            advance();
                        }
                        takeDigits(text);
                    }
                }
                return text;
            }

            std::string scanString() {
                Location start = location;
                std::string text;
                advance();
                while (true) {
                    if (atEnd()) {
                        std::string message = "字符串没有结束";
                        // 漏写引号时，会一直读到下一个字符串的开头，这时真正出错的是前面那个
                        if (spanning > 0) message += "，也可能是第 " + std::to_string(spanning) + " 行开始的字符串漏写了结尾的引号";
                        throw Error(start, message);
                    }
                    char c = peek();
                    if (c == '\n' || (c == '\r' && peek(1) == '\n')) {  // 换行统一为 \n，与源文件的换行方式无关
                        if (c == '\r') advance();
                        advance();
                        text += '\n';
                        continue;
                    }
                    if (c == '"') {
                        advance();
                        if (location.line != start.line) spanning = start.line;
                        return text;
                    }
                    if (c == '\\') {
                        scanEscape(text);
                        continue;
                    }
                    if (static_cast<unsigned char>(c) < 0x20) {
                        throw Error(location, "字符串中的控制字符必须转义");
                    }
                    size_t begin = pos;
                    advance();
                    text.append(source, begin, pos - begin);
                }
            }

            void scanEscape(std::string& out) {
                Location start = location;
                advance();
                char c = peek();
                if (c == 'u') {
                    uint32_t codepoint = scanHex4(start);
                    if (codepoint >= 0xD800 && codepoint <= 0xDBFF && peek() == '\\' && peek(1) == 'u') {
                        advance();
                        uint32_t low = scanHex4(start);
                        if (low < 0xDC00 || low > 0xDFFF) throw Error(start, "无效的 Unicode 代理对");
                        codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
                    } else if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
                        throw Error(start, "无效的 Unicode 代理对");
                    }
                    appendUtf8(out, codepoint);
                    return;
                }
                static const std::string names = "\"\\/bfnrt";
                static const std::string values = "\"\\/\b\f\n\r\t";
                size_t index = names.find(c);
                if (atEnd() || index == std::string::npos) {
                    throw Error(start, "无效的转义序列");
                }
                out += values[index];
                advance();
            }

            // 从 'u' 处开始读取4位十六进制数
            uint32_t scanHex4(Location start) {
                advance();
                uint32_t value = 0;
                for (int i = 0; i < 4; ++i) {
                    static const std::string digits = "0123456789abcdef";
                    char c = peek();
                    size_t digit = digits.find(c >= 'A' && c <= 'F' ? static_cast<char>(c + 32) : c);
                    if (atEnd() || digit == std::string::npos) throw Error(start, "\\u 后应为4位十六进制数");
                    value = value * 16 + static_cast<uint32_t>(digit);
                    advance();
                }
                return value;
            }

            std::string scanSymbol() {
                // 较长的符号在前
                for (const char* symbol : {"==", "!=", "<=", ">=", "//", "**", "||", "&&", "↑", "↓", "→", "←", "=", "<", ">", "+", "-", "*", "/", "%",
                                           "(",  ")",  "{",  "}",  "[", "]", ",", ":", ";", ".", "@", "|"}) {
                    std::string text = symbol;
                    if (source.compare(pos, text.size(), text) == 0) {
                        size_t end = pos + text.size();
                        while (pos < end) advance();
                        return text;
                    }
                }
                throw Error(location, "无法识别的字符 '" + source.substr(pos, decode().length) + "'");
            }
        };

    }  // namespace

    std::vector<Token> tokenize(const std::string& source, int file) { return Lexer(source, file).run(); }

}  // namespace rp
