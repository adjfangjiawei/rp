#include "ParserInternal.h"

// Parser 方法定义：字面量转换调用与基础字面量解析（类声明在 ParserInternal.h；自 ParserExpr.cpp 拆出）。

namespace rp::modules {
    namespace detail {

        bool Parser::isConversionStart() const {
            if (peek().kind != Token::Word || !isSymbol("(", 1) || peek(1).spaced) return false;
            const std::string_view name = peek().text;
            if (name == "bool" || name == "str" || name == "type" || name == "number" || name == "bytes" || name == "len" ||
                name == "chr" || name == "ord" || name == "hex" || name == "bin" || name == "frombase" || name == "tobase") {
                return true;
            }
            return parseNumericType(name).has_value();
        }

        Parser::BasicValue Parser::parseConversionCall() {
            const Location at = locOf(peek());
            const std::string name(take().text);
            expectSymbol("(");
            std::vector<BasicValue> args;
            if (!isSymbol(")")) {
                while (true) {
                    std::optional<BasicValue> arg = parseBasicPrimary();
                    if (!arg) fail(locOf(peek()), "转换的参数只能写字面量");
                    args.push_back(std::move(*arg));
                    if (!isSymbol(",")) break;
                    ++pos;
                }
            }
            expectSymbol(")");
            const auto needArgs = [&](size_t n) {
                if (args.size() != n) fail(at, name + " 需要 " + std::to_string(n) + " 个参数");
            };
            if (const std::optional<NumericType> ti = parseNumericType(name)) {
                needArgs(1);
                return convertToNumeric(args[0], *ti, at);
            }
            if (name == "bool") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String) fail(at, "无法将字符串转化为bool");
                BasicValue out;
                out.kind = BasicKind::Bool;
                out.type = "bool";
                if (a.kind == BasicKind::Bool) out.boolValue = a.boolValue;
                else if (a.kind == BasicKind::None) out.boolValue = false;
                else if (a.kind == BasicKind::Int) { __int128 x = 0; out.boolValue = parseI128Text(a.intText, x) && x != 0; }
                else if (a.kind == BasicKind::Float) out.boolValue = a.floatValue != 0.0;
                else fail(at, "这个值不能转成 bool");
                return out;
            }
            if (name == "str") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String || a.kind == BasicKind::Int) return makeStringValue(a.kind == BasicKind::String ? a.text : a.intText);
                if (a.kind == BasicKind::Float) return makeStringValue(formatDouble(a.floatValue));
                if (a.kind == BasicKind::Bytes) {
                    if (!validUtf8(a.text)) fail(at, "字节不是合法 UTF-8");
                    return makeStringValue(a.text);
                }
                if (a.kind == BasicKind::Bool) return makeStringValue(a.boolValue ? "true" : "false");
                return makeStringValue("none");
            }
            if (name == "type") {
                needArgs(1);
                return makeStringValue(args[0].type);
            }
            if (name == "number") {
                needArgs(1);
                if (args[0].kind != BasicKind::String) fail(at, "number 的参数应为字符串");
                try {
                    return parseNumericText(args[0].text, at);
                } catch (const Error&) {
                    BasicValue out;
                    return out;
                }
            }
            if (name == "bytes") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String || a.kind == BasicKind::Bytes) return makeBytesValue(a.text);
                if (a.kind == BasicKind::Int) {
                    __int128 x = 0;
                    if (!parseI128Text(a.intText, x) || x < 0 || x > 1000000) fail(at, "bytes 的整数参数应为 0 到 1000000");
                    return makeBytesValue(std::string((size_t)x, '\0'));
                }
                fail(at, "这个值不能转成 bytes");
            }
            if (name == "len") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::Bytes) return makeIntValue((__int128)a.text.size(), "int-64");
                if (a.kind == BasicKind::String) {
                    size_t count = 0;
                    if (!validUtf8(a.text, &count)) fail(at, "字符串不是合法 UTF-8");
                    return makeIntValue((__int128)count, "int-64");
                }
                fail(at, "len 的参数应为字符串或字节");
            }
            if (name == "chr") {
                needArgs(1);
                if (args[0].kind != BasicKind::Int) fail(at, "chr 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x) || x < 0 || x > 0x10FFFF) fail(at, "chr 的参数超出字符范围");
                const uint32_t cp = (uint32_t)x;
                if (cp >= 0xD800 && cp <= 0xDFFF) fail(at, "chr 的参数超出字符范围");
                return makeStringValue(encodeUtf8(cp));
            }
            if (name == "ord") {
                needArgs(1);
                if (args[0].kind != BasicKind::String) fail(at, "ord 的参数应为字符串");
                uint32_t cp = 0;
                size_t len = 0;
                if (!decodeFirstCodepoint(args[0].text, cp, len)) fail(at, "ord 的参数应为非空的合法 UTF-8 字符串");
                return makeIntValue((__int128)cp, "int-64");
            }
            if (name == "hex" || name == "bin") {
                needArgs(1);
                if (args[0].kind != BasicKind::Int) fail(at, name + " 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x)) fail(at, name + " 的参数超出范围");
                const bool neg = x < 0;
                unsigned __int128 mag = neg ? (unsigned __int128)(-(x + 1)) + 1 : (unsigned __int128)x;
                const unsigned base = name == "hex" ? 16 : 2;
                std::string digits = "0";
                if (mag != 0) {
                    digits.clear();
                    while (mag > 0) {
                        const unsigned d = (unsigned)(mag % base);
                        digits.push_back(d < 10 ? char('0' + d) : char('a' + d - 10));
                        mag /= base;
                    }
                    std::reverse(digits.begin(), digits.end());
                }
                return makeStringValue(neg ? "-" + digits : digits);
            }
            if (name == "frombase" || name == "tobase") {
                needArgs(2);
                if (args[1].kind != BasicKind::Int) fail(at, name + " 的底数应为整数");
                __int128 bx = 0;
                if (!parseI128Text(args[1].intText, bx) || bx < 2 || bx > 36) fail(at, name + " 的底数应为 2 到 36");
                const int base = (int)bx;
                if (name == "frombase") {
                    if (args[0].kind != BasicKind::String) fail(at, "frombase 的参数应为字符串");
                    std::string text = args[0].text;
                    bool neg = false;
                    if (!text.empty() && text[0] == '-') { neg = true; text.erase(text.begin()); }
                    // 上限为 128 位无符号量(按有符号位宽分 i64 块存入整数常量区, 超 i128max 时为三块): 超 u128 才在编译期拒绝
                    const unsigned __int128 limit = neg ? ((unsigned __int128)1 << 127) : ~((unsigned __int128)0);
                    unsigned __int128 mag = 0;
                    if (text.empty()) fail(at, "frombase 的文字写得不对");
                    for (char c : text) {
                        const int d = digitValue(c);
                        if (d < 0 || d >= base) fail(at, "frombase 的数字超出这个进制的范围");
                        if (mag > (limit - (unsigned __int128)d) / (unsigned __int128)base) fail(at, "整数超出本阶段 128 位范围");
                        mag = mag * (unsigned __int128)base + (unsigned __int128)d;
                    }
                    const bool fits64 = neg ? mag <= (unsigned __int128)9223372036854775808ULL
                                            : mag <= (unsigned __int128)9223372036854775807ULL;
                    BasicValue out;
                    out.kind = BasicKind::Int;
                    out.type = fits64 ? "int-64" : "int-128";
                    {
                        unsigned __int128 m = mag;
                        std::string digs;
                        if (m == 0) digs = "0";
                        while (m > 0) { digs.push_back(char('0' + (int)(m % 10))); m /= 10; }
                        std::reverse(digs.begin(), digs.end());
                        out.intText = neg ? "-" + digs : digs;
                    }
                    return out;
                }
                if (args[0].kind != BasicKind::Int) fail(at, "tobase 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x)) fail(at, "tobase 的参数超出范围");
                const bool neg = x < 0;
                unsigned __int128 mag = neg ? (unsigned __int128)(-(x + 1)) + 1 : (unsigned __int128)x;
                std::string digits = "0";
                if (mag != 0) {
                    digits.clear();
                    while (mag > 0) {
                        const unsigned d = (unsigned)(mag % (unsigned)base);
                        digits.push_back(d < 10 ? char('0' + d) : char('a' + d - 10));
                        mag /= (unsigned)base;
                    }
                    std::reverse(digits.begin(), digits.end());
                }
                return makeStringValue(neg ? "-" + digits : digits);
            }
            fail(at, "赋的值只能写字面量、变量名或字面量转换");
        }

        std::optional<Parser::BasicValue> Parser::parseBasicPrimary() {
            if (isSymbol("-")) {
                const Location at = locOf(peek());
                ++pos;
                std::optional<BasicValue> inner = parseBasicPrimary();
                if (!inner) fail(at, "赋的值只能写字面量、变量名或字面量转换");
                return negateBasicValue(*inner, at);
            }
            const Token& t = peek();
            if (t.kind == Token::Number) {
                const Location at = locOf(t);
                const std::string raw(take().text);
                return parseBasicNumberText(raw, at, false);
            }
            if (t.kind == Token::String) {
                const Token st = take();
                return makeStringValue(decodeStringToken(st));
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false") {
                    BasicValue out;
                    out.kind = BasicKind::Bool;
                    out.type = "bool";
                    out.boolValue = t.text == "true";
                    ++pos;
                    return out;
                }
                if (t.text == "none") {
                    ++pos;
                    return BasicValue{};
                }
                if (isConversionStart()) return parseConversionCall();
            }
            return std::nullopt;
        }

        int Parser::mkLiteral(const BasicValue& v, const Location& at) {
            Expr e;
            e.kind = ExprKind::Literal;
            e.location = at;
            e.basicKind = v.kind;
            e.basicType = v.type;
            e.intText = v.intText;
            e.floatValue = v.floatValue;
            e.boolValue = v.boolValue;
            e.textValue = v.text;
            return mkExpr(std::move(e));
        }

    }  // namespace detail
}  // namespace rp::modules
