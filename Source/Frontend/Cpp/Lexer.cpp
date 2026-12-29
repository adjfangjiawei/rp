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

        // 箭头码点（← → ↑ ↓，UTF-8 E2 86 90/92/91/93）：箭头永远是运算符，不断词吞入
        // （第 5 篇：一串紧挨的箭头是一个运算符整体；粘连的 x↑ 也是 x 作用 ↑，不是名字）
        bool isArrowCodepointAt(const std::string& text, size_t i) {
            return i + 2 < text.size() && static_cast<unsigned char>(text[i]) == 0xE2 &&
                   static_cast<unsigned char>(text[i + 1]) == 0x86 &&
                   (static_cast<unsigned char>(text[i + 2]) == 0x90 || static_cast<unsigned char>(text[i + 2]) == 0x91 ||
                    static_cast<unsigned char>(text[i + 2]) == 0x92 || static_cast<unsigned char>(text[i + 2]) == 0x93);
        }

    }  // namespace

    std::vector<Token> tokenize(const std::string& source) {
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
            // 行注释: // 后为空白/行尾才是注释; // 后紧跟数字或名字是整除 //（如 7//2、a//b）
            if (c == '/' && i + 1 < n && source[i + 1] == '/' &&
                (i + 2 >= n || source[i + 2] == ' ' || source[i + 2] == '\t' || source[i + 2] == '\r' || source[i + 2] == '\n')) {
                while (i < n && source[i] != '\n') { ++i; ++col; }
                spaced = true;
                continue;
            }
            Token token;
            token.line = line;
            token.col = col;
            token.spaced = spaced;
            spaced = false;
            // ↑(U+2191)/↓(U+2193) 的 UTF-8 为 E2 86 91/93: 直接字节判断, 免旧 starts() 每
            // 次构造 std::string 再比较的分配与扫描。
            const bool arrow = c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x86 &&
                               (static_cast<unsigned char>(source[i + 2]) == 0x91 || static_cast<unsigned char>(source[i + 2]) == 0x93);
            // ←/→(E2 86 90/92) 水平箭头串: 连续同族箭头切成一个 Symbol(←←、→→→、←→ 等)
            const bool harrow = c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x86 &&
                                (static_cast<unsigned char>(source[i + 2]) == 0x90 || static_cast<unsigned char>(source[i + 2]) == 0x92);
            const auto isHarrowAt = [&](size_t at) {
                return at + 2 < n && static_cast<unsigned char>(source[at]) == 0xE2 &&
                       static_cast<unsigned char>(source[at + 1]) == 0x86 &&
                       (static_cast<unsigned char>(source[at + 2]) == 0x90 || static_cast<unsigned char>(source[at + 2]) == 0x92);
            };
            const auto isArrowAt = [&](size_t at) {
                return at + 2 < n && static_cast<unsigned char>(source[at]) == 0xE2 &&
                       static_cast<unsigned char>(source[at + 1]) == 0x86 &&
                       (static_cast<unsigned char>(source[at + 2]) == 0x91 || static_cast<unsigned char>(source[at + 2]) == 0x93);
            };
            if (harrow) {
                token.kind = Token::Symbol;
                const size_t begin = i;
                while (isHarrowAt(i)) { i += 3; ++col; }
                token.text = std::string_view(source).substr(begin, i - begin);
            } else if (arrow) {
                // ↑/↓ 连续串切成一个 Symbol(↑↑、↑↓ 等), 单个与旧切法一致
                token.kind = Token::Symbol;
                const size_t begin = i;
                while (isArrowAt(i)) { i += 3; ++col; }
                ;
                token.text = std::string_view(source).substr(begin, i - begin);
            } else if (c == '"') {
                // 字符串: text 只含引号内原始内容(转义不展开, 由 Parser 在 import 路径处展开);
                // 反斜杠转义下一字符(免 " 误判闭合); 字符串可跨行, 文件结束未闭合则标 unterminated 交语法层报错。
                token.kind = Token::String;
                advanceOne();  // 开引号
                const size_t contentBegin = i;
                bool closed = false;
                while (i < n) {
                    const char ch = source[i];
                    if (ch == '\\' && i + 1 < n) { advanceOne(); advanceOne(); continue; }
                    if (ch == '"') { closed = true; break; }
                    advanceOne();
                }
                token.text = std::string_view(source).substr(contentBegin, i - contentBegin);
                token.unterminated = !closed;
                if (closed) advanceOne();  // 闭引号
            } else if (c >= '0' && c <= '9') {
                // 数字字面量: 连续的字母/数字/#/./_ 一并吃进, 合法性(进制/位数/范围)由 Parser 判。
                token.kind = Token::Number;
                const size_t begin = i;
                while (i < n) {
                    const unsigned char ch = static_cast<unsigned char>(source[i]);
                    if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '#' || ch == '.' || ch == '_') {
                        advanceOne();
                    } else break;
                }
                token.text = std::string_view(source).substr(begin, i - begin);
            } else if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                token.kind = Token::Word;
                const size_t begin = i;
                while (i < n && isWordCodepoint(source, i) && !isArrowCodepointAt(source, i)) {
                    const size_t len = (size_t)codepointLength(static_cast<unsigned char>(source[i]));
                    i += len;
                    ++col;
                }
                // 类型名带连字符时一并切成一个 Word（int-64、hex-int-64、base-36-float-64 等），
                // 只在首段恰为类型名前缀时续接，普通减法不吞。
                const auto isTypePrefixWord = [&]() {
                    const std::string_view w = std::string_view(source).substr(begin, i - begin);
                    const size_t dash = w.find('-');
                    const std::string_view first = w.substr(0, dash);
                    return first == "int" || first == "bigint" || first == "float" || first == "bigfloat" || first == "hex" || first == "binary" || first == "base";
                };
                while (i < n && source[i] == '-' && i + 1 < n && isWordCodepoint(source, i + 1) && isTypePrefixWord()) {
                    advanceOne();  // '-'
                    while (i < n && isWordCodepoint(source, i) && !isArrowCodepointAt(source, i)) {
                        const size_t len = (size_t)codepointLength(static_cast<unsigned char>(source[i]));
                        i += len;
                        ++col;
                    }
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
        end.line = line;
        end.col = col;
        tokens.push_back(end);
        return tokens;
    }

    std::set<std::string> peekTopLevelRoots(const std::string& source) {
        // 单遍流式扫描（不物化 token 流）：分词规则与 tokenize 逐项一致（空白/箭头/引号字符串
        // 跳过含转义与未闭合到换行/词起始与续接/单码点符号），只识别深度 0 的 `module 名 {` 与带 :priority 的形态
        // 并流式跟踪花括号深度。旧实现整文件 tokenize 后回扫（深/大文件每 token 一份 Token
        // + 向量分配），目录冷发现时对每个候选文件全量执行一遍。
        std::set<std::string> roots;
        const size_t n = source.size();
        size_t i = 0;
        struct ScanTok {
            int kind;  // 0 Word 1 Symbol 2 String
            std::string_view text;
        };
        const auto nextTok = [&]() -> ScanTok {
            while (i < n) {
                const unsigned char c = static_cast<unsigned char>(source[i]);
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
                // 行注释与 tokenize 同口径跳过（免注释里的花括号污染深度）
                if (c == '/' && i + 1 < n && source[i + 1] == '/' &&
                    (i + 2 >= n || source[i + 2] == ' ' || source[i + 2] == '\t' || source[i + 2] == '\r' || source[i + 2] == '\n')) {
                    while (i < n && source[i] != '\n') ++i;
                    continue;
                }
                const bool arrow = c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x86 &&
                                   (static_cast<unsigned char>(source[i + 2]) == 0x91 || static_cast<unsigned char>(source[i + 2]) == 0x93);
                if (arrow) {
                    ScanTok tok{1, std::string_view(source).substr(i, 3)};
                    i += 3;
                    return tok;
                }
                if (c == '"') {
                    ++i;  // 开引号
                    const size_t begin = i;
                    bool closed = false;
                    while (i < n) {
                        const char ch = source[i];
                        if (ch == '\\' && i + 1 < n) {
                            i += 1 + (size_t)codepointLength(static_cast<unsigned char>(source[i + 1]));
                            continue;
                        }
                        if (ch == '"') { closed = true; break; }
                        i += (size_t)codepointLength(static_cast<unsigned char>(ch));
                    }
                    ScanTok tok{2, std::string_view(source).substr(begin, i - begin)};
                    if (closed) ++i;  // 闭引号
                    return tok;
                }
                if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                    const size_t begin = i;
                    while (i < n && isWordCodepoint(source, i) && !isArrowCodepointAt(source, i)) {
                        i += (size_t)codepointLength(static_cast<unsigned char>(source[i]));
                    }
                    return {0, std::string_view(source).substr(begin, i - begin)};
                }
                const size_t len = (size_t)codepointLength(c);
                ScanTok tok{1, std::string_view(source).substr(i, len)};
                i += len;
                return tok;
            }
            return {-1, {}};
        };
        // 状态机识别深度 0 的 `module 名 {` 与 `module 名:priority 值 {`（值可为数字/浮点
        // 或转换调用 int-32(1) 形态）；以 module token 处的深度为准（旧三 token 环形窗口同口径）。
        int stage = 0;  // 0 空闲 1 已见 module 2 已见名 3 已见冒号 4 已见 priority 5 已见值 6 转换调用引导(token序列) 7 转换括号内
        int parenDepth = 0;
        int moduleDepth = 0;
        std::string_view candName;
        int depth = 0;
        while (true) {
            const ScanTok tok = nextTok();
            if (tok.kind < 0) break;
            if (tok.kind == 1 && tok.text == "{" && moduleDepth == 0 && (stage == 2 || stage == 5)) {
                roots.insert(std::string(candName));
            }
            if (stage == 1 && tok.kind == 0) {
                candName = tok.text;
                stage = 2;
            } else if (tok.kind == 0 && tok.text == "module" && depth == 0) {
                stage = 1;
                moduleDepth = depth;
            } else if (stage == 1) {
                stage = 0;
            } else if (stage == 2) {
                stage = (tok.kind == 1 && tok.text == ":") ? 3 : 0;
            } else if (stage == 3) {
                stage = (tok.kind == 0 && tok.text == "priority") ? 4 : 0;
            } else if (stage == 4) {
                stage = (tok.kind == 1 && tok.text.size() == 1 && tok.text[0] >= '0' && tok.text[0] <= '9') ? 5 : 0;
            } else if (stage == 5) {
                if (!(tok.kind == 1 && tok.text.size() == 1 && tok.text[0] >= '0' && tok.text[0] <= '9')) stage = 0;
            }
            if (tok.kind == 1 && tok.text == "{") ++depth;
            if (tok.kind == 1 && tok.text == "}" && depth > 0) --depth;
        }
        return roots;
    }


}  // namespace rp::modules
