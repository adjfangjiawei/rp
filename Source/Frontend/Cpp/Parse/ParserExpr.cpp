#include "ParserInternal.h"

// Parser 方法定义：表达式解析（类声明在 ParserInternal.h）。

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

        std::string Parser::arrowRunText(std::string_view t) {
            if (t.empty()) return {};
            std::string out;
            for (size_t i = 0; i < t.size();) {
                const auto c = static_cast<unsigned char>(t[i]);
                if (c == 0xE2 && i + 2 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x86) {
                    const unsigned char d = static_cast<unsigned char>(t[i + 2]);
                    if (d == 0x90 || d == 0x91 || d == 0x92 || d == 0x93) { out.append(t.substr(i, 3)); i += 3; continue; }
                }
                return {};
            }
            return out;
        }

        int Parser::countArrowChar(const std::string& run, char ty) {
            // ty: 'u' 只数 ↑，'d' 只数 ↓
            int n = 0;
            for (size_t i = 0; i + 2 < run.size(); i += 3) {
                const unsigned char d = static_cast<unsigned char>(run[i + 2]);
                if ((ty == 'u' && d == 0x91) || (ty == 'd' && d == 0x93)) ++n;
            }
            return n;
        }

        bool Parser::isArrowRunAt(size_t k) const { return peek(k).kind == Token::Symbol && !arrowRunText(peek(k).text).empty(); }

        bool Parser::symAt(size_t i, const char* t) const { const Token& tk = tokAt(i); return tk.kind == Token::Symbol && tk.text == t; }

        bool Parser::nameAtAbs(size_t i) const { const Token& tk = tokAt(i); return tk.kind == Token::Word && !isReservedName(tk.text); }

        bool Parser::arrowRunAtAbs(size_t i) const { const Token& tk = tokAt(i); return tk.kind == Token::Symbol && !arrowRunText(tk.text).empty(); }

        bool Parser::canStartExprAt(size_t k) const {
            const Token& t = peek(k);
            if (t.kind == Token::Number || t.kind == Token::String) return true;
            if (t.kind == Token::Word) return !isStmtStarterWord(t.text);
            if (t.kind == Token::Symbol) {
                return t.text == "(" || t.text == "@" || t.text == "-" || t.text == "!";
            }
            return false;
        }

        int Parser::parseExpression(const ExprOpts& opts) {
            // 下降递归守卫：括号/实参/下标/一元层层递归调用本函数，深度 ~900 即栈溢出（实测）；
            // 超 512 干净报错（正常代码嵌套远小于此；子树总深度在 mkExpr 另限 1000 覆盖长链）。
            struct NestGuard {
                Parser& p;
                ~NestGuard() { --p.exprNest_; }
            };
            if (++exprNest_ > 512) fail(locOf(peek()), "表达式嵌套过深（超过 512 层）");
            NestGuard guard{*this};
            return parseOrLevel(opts);
        }

        int Parser::parseOrLevel(const ExprOpts& opts) {
            int left = parseAndLevel(opts);
            while (isSymbol("|") && isSymbol("|", 1)) {
                const Location at = locOf(peek());
                pos += 2;
                const int right = parseAndLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::Or; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }

        int Parser::parseAndLevel(const ExprOpts& opts) {
            int left = parseEqLevel(opts);
            while (isSymbol("&") && isSymbol("&", 1)) {
                const Location at = locOf(peek());
                pos += 2;
                const int right = parseEqLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::And; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }

        int Parser::parseEqLevel(const ExprOpts& opts) {
            int left = parseRelLevel(opts);
            while (true) {
                uint8_t cmp = 0;
                bool take = false;
                if (isSymbol("=") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Eq; take = true; }
                else if (isSymbol("!") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Ne; take = true; }
                else if (opts.eqIsCompare && isSymbol("=")) { cmp = (uint8_t)CmpOp::Eq; take = true; }
                if (!take) break;
                const Location at = locOf(peek());
                pos += (cmp == (uint8_t)CmpOp::Eq && isSymbol("=", 1) && peek().text == "=") ? 2 : (isSymbol("!", 0) ? 2 : 1);
                // 上面取法对单 = 不进 == 分支；若误入 == 而实为单 =，两分支条件已互斥，这里按实际记号复核：
                const int right = parseRelLevel(opts);
                Expr e; e.kind = ExprKind::Compare; e.location = at; e.args = {left, right};
                e.ops = {cmp};
                left = mkExpr(std::move(e));
            }
            return left;
        }

        int Parser::parseRelLevel(const ExprOpts& opts) {
            int first = parseAddLevel(opts);
            std::vector<int> operands{first};
            std::vector<uint8_t> cmps;
            while (true) {
                uint8_t cmp = 0;
                size_t takeN = 0;
                if (isSymbol("<") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Le; takeN = 2; }
                else if (isSymbol(">") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Ge; takeN = 2; }
                else if (isSymbol("<")) { cmp = (uint8_t)CmpOp::Lt; takeN = 1; }
                else if (isSymbol(">")) { cmp = (uint8_t)CmpOp::Gt; takeN = 1; }
                else if (opts.condArrows && isSymbol("→")) { cmp = (uint8_t)CmpOp::Gt; takeN = 1; }
                else if (opts.condArrows && isSymbol("←")) { cmp = (uint8_t)CmpOp::Lt; takeN = 1; }
                if (takeN == 0) break;
                const Location at = locOf(peek());
                (void)at;
                pos += takeN;
                cmps.push_back(cmp);
                operands.push_back(parseAddLevel(opts));
            }
            if (cmps.empty()) return first;
            Expr e; e.kind = ExprKind::Compare; e.location = out.exprs[(size_t)first].location;
            e.args = std::move(operands);
            e.ops = std::move(cmps);
            return mkExpr(std::move(e));
        }

        int Parser::parseAddLevel(const ExprOpts& opts) {
            int left = parseMulLevel(opts);
            while (isSymbol("+") || isSymbol("-")) {
                const Location at = locOf(peek());
                const bool sub = isSymbol("-");
                ++pos;
                const int right = parseMulLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)(sub ? BinOp::Sub : BinOp::Add); e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }

        int Parser::parseMulLevel(const ExprOpts& opts) {
            int left = parseUnaryLevel(opts);
            while (true) {
                BinOp op;
                size_t takeN = 1;
                if (isSymbol("*")) {
                    op = BinOp::Mul;
                } else if (isSymbol("/") && isArrowRunAt(1) && peek(1).text == "↑") {
                    op = BinOp::DivInt; takeN = 2;
                } else if (isSymbol("/") && isSymbol("/", 1) && !peek().spaced && !peek(1).spaced) {
                    op = BinOp::DivInt; takeN = 2;  // 7//2：// 两边紧挨操作数才是整除
                } else if (isSymbol("/")) {
                    op = BinOp::DivReal;
                } else if (isSymbol("%")) {
                    op = BinOp::Mod;
                } else {
                    break;
                }
                const Location at = locOf(peek());
                pos += takeN;
                const int right = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)op; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }

        int Parser::parseUnaryLevel(const ExprOpts& opts) {
            if (isSymbol("-")) {
                const Location at = locOf(peek());
                ++pos;
                // -数字 直接折叠为负字面量（使 -9223372036854775808 可写）；
                // 后跟 ** 时不折叠，保持 -2**2 = -(2**2) 的优先级。
                if (peek().kind == Token::Number &&
                    !(isSymbol("*", 1) && (isSymbol("*", 2) || (isArrowRunAt(2) && peek(2).text == "↑")))) {
                    BasicValue v = parseBasicNumberText(peek().text, at, true);
                    ++pos;
                    return mkLiteral(v, at);
                }
                const int inner = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Unary; e.op = (uint8_t)UnOp::Neg; e.location = at; e.a = inner;
                return mkExpr(std::move(e));
            }
            if (isSymbol("!")) {
                const Location at = locOf(peek());
                ++pos;
                const int inner = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Unary; e.op = (uint8_t)UnOp::Not; e.location = at; e.a = inner;
                return mkExpr(std::move(e));
            }
            if (isArrowRunAt(0)) fail(locOf(peek()), "箭头不能写在表达式前面");
            return parsePowLevel(opts);
        }

        int Parser::parsePowLevel(const ExprOpts& opts) {
            int left = parsePostfixPrimary(opts);
            size_t takeN = 0;
            if (isSymbol("*") && isSymbol("*", 1)) takeN = 2;
            else if (isSymbol("*") && isArrowRunAt(1) && peek(1).text == "↑") takeN = 2;
            if (takeN == 0) return left;
            const Location at = locOf(peek());
            pos += takeN;
            const int right = parseUnaryLevel(opts);
            Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::Pow; e.location = at; e.a = left; e.b = right;
            return mkExpr(std::move(e));
        }

        int Parser::parsePostfixPrimary(const ExprOpts& opts) {
            int node = parsePrimaryCore(opts);
            return parsePostfixTail(node, !opts.noArrowTail, opts.rangeArrows);
        }

        std::pair<std::vector<int>, std::vector<std::string>> Parser::parseCallArgs() {
            expectSymbol("(");
            std::vector<int> args;
            std::vector<std::string> names;
            if (!isSymbol(")")) {
                while (true) {
                    if (peek().kind == Token::Word && isSymbol("=", 1) && !isSymbol("=", 2)) {
                        names.push_back(std::string(take().text));
                        ++pos;  // =
                    } else {
                        names.push_back("");
                    }
                    args.push_back(parseExpression(ExprOpts{}));
                    if (!isSymbol(",")) break;
                    ++pos;
                }
            }
            expectSymbol(")");
            return {std::move(args), std::move(names)};
        }

        int Parser::parsePrimaryCore(const ExprOpts& opts) {
            (void)opts;
            const Token& t = peek();
            const Location at = locOf(t);
            if (t.kind == Token::Number) {
                BasicValue v = parseBasicNumberText(t.text, at, false);
                ++pos;
                return mkLiteral(v, at);
            }
            if (t.kind == Token::String) {
                const Token st = take();
                return mkLiteral(makeStringValue(decodeStringToken(st)), at);
            }
            if (t.kind == Token::Symbol && t.text == "(") {
                ++pos;
                const int inner = parseExpression(ExprOpts{});
                expectSymbol(")");
                return inner;
            }
            if (t.kind == Token::Symbol && t.text == "@") {
                ++pos;
                Expr e; e.kind = ExprKind::Tuple; e.location = at;
                if (!isSymbol("@")) {
                    while (true) {
                        e.args.push_back(parseExpression(ExprOpts{}));
                        if (!isSymbol(",")) break;
                        ++pos;
                    }
                }
                expectSymbol("@");
                return mkExpr(std::move(e));
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false") {
                    BasicValue v; v.kind = BasicKind::Bool; v.type = "bool"; v.boolValue = t.text == "true";
                    ++pos;
                    return mkLiteral(v, at);
                }
                if (t.text == "none") {
                    ++pos;
                    return mkLiteral(BasicValue{}, at);
                }
                if (t.text == "variable" && isSymbol("(", 1) && !peek(1).spaced) {
                    pos += 2;
                    const int inner = parseFormalNameExpr();
                    expectSymbol(")");
                    return inner;
                }
                // 点分路径（名字步）与调用：步可以是名字或字符串字面量（A.str("x") 的转换形态）
                std::vector<std::string> parts;
                bool stringArgEnd = false;
                parts.push_back(std::string(take().text));
                while (true) {
                    if (isSymbol(".") && peek(1).kind == Token::Word) {
                        if (peek(1).spaced && false) break;
                        ++pos;
                        parts.push_back(std::string(take().text));
                        stringArgEnd = false;
                        continue;
                    }
                    if (isSymbol(".") && peek(1).kind == Token::String) {
                        ++pos;
                        parts.push_back(decodeStringToken(take()));
                        stringArgEnd = true;
                        continue;
                    }
                    break;
                }
                if (isSymbol("(") && !peek().spaced) {
                    auto [cargs, cnames] = parseCallArgs();
                    Expr e; e.kind = ExprKind::Call; e.location = at; e.parts = parts;
                    e.args = std::move(cargs); e.argNames = std::move(cnames);
                    e.pathStringArg = stringArgEnd;
                    int node = mkExpr(std::move(e));
                    // 链式方法步：type(x).len() —— 词后紧跟 .名字( 即以前结果为首参的调用
                    while (isSymbol(".") && peek(1).kind == Token::Word && isSymbol("(", 2) && !peek(2).spaced) {
                        ++pos;
                        const std::string mname(take().text);
                        auto [margs, mnames] = parseCallArgs();
                        Expr ce; ce.kind = ExprKind::Call; ce.location = at; ce.parts = {mname};
                        ce.args.push_back(node);
                        ce.argNames.push_back("");
                        for (size_t i = 0; i < margs.size(); ++i) { ce.args.push_back(margs[i]); ce.argNames.push_back(mnames[i]); }
                        node = mkExpr(std::move(ce));
                    }
                    return node;
                }
                if (stringArgEnd) fail(at, "点号后不能直接写字符串");
                Expr e; e.kind = ExprKind::Name; e.location = at; e.parts = std::move(parts);
                return mkExpr(std::move(e));
            }
            fail(at, "此处应为表达式");
        }

        int Parser::parseFormalNameExpr() {
            if (!isNameAt(0)) fail(locOf(peek()), "应为变量名");
            const std::string base(take().text);
            struct Seg { std::string run; int num = -1; std::string ident; };
            std::vector<Seg> segs;
            while (isArrowRunAt(0) && !peek().spaced) {
                Seg sg;
                sg.run = std::string(take().text);
                if (countArrowChar(sg.run, 'd') > 0) fail(locOf(peek()), "左边的箭头只能有 ↑");
                if (peek().kind == Token::Number && !peek().spaced) {
                    const std::string numText(peek().text);
                    if (numText.find_first_not_of("0123456789") == std::string::npos) {
                        long long d = 0;
                        for (char c : numText) { d = d * 10 + (c - '0'); if (d > 1000000) fail(locOf(peek()), "形式名字太长"); }
                        sg.num = (int)d;
                        ++pos;
                    }
                } else if (peek().kind == Token::Word && !peek().spaced) {
                    sg.ident = std::string(take().text);
                }
                segs.push_back(std::move(sg));
            }
            std::string expanded = base;
            for (const Seg& sg : segs) {
                const int k = countArrowChar(sg.run, 'u');
                if (!sg.ident.empty()) {
                    expanded += sg.run + sg.ident;
                } else {
                    const int d = sg.num < 0 ? 1 : sg.num;
                    const int reps = (k == 1 ? d : d - 1);
                    std::string unit;
                    for (int i = 1; i < k; ++i) unit += "↑";
                    unit += base;
                    for (int i = 0; i < reps; ++i) expanded += unit;
                }
            }
            Expr e; e.kind = ExprKind::Name; e.location = locOf(peek());
            e.parts = {expanded};
            e.fromVariable = !segs.empty();
            int node = mkExpr(std::move(e));
            // 下标/点步（variable(a↑b["x"])）
            while (true) {
                if (isSymbol("[")) {
                    const Location sat = locOf(peek());
                    ++pos;
                    const int sub = parseExpression(ExprOpts{});
                    expectSymbol("]");
                    Expr ie; ie.kind = ExprKind::Index; ie.location = sat; ie.a = node; ie.b = sub;
                    node = mkExpr(std::move(ie));
                    continue;
                }
                if (isSymbol(".") && peek(1).kind == Token::Word) {
                    const Location sat = locOf(peek());
                    ++pos;
                    const std::string nm(take().text);
                    Expr ie; ie.kind = ExprKind::DotIndex; ie.location = sat; ie.a = node; ie.parts = {nm};
                    node = mkExpr(std::move(ie));
                    continue;
                }
                break;
            }
            return node;
        }

        int Parser::parsePostfixTail(int node, bool arrows, bool rangeArrows) {
            while (true) {
                if (isSymbol("[")) {
                    const Location at = locOf(peek());
                    ++pos;
                    const int sub = parseExpression(ExprOpts{});
                    expectSymbol("]");
                    Expr e; e.kind = ExprKind::Index; e.location = at; e.a = node; e.b = sub;
                    node = mkExpr(std::move(e));
                    continue;
                }
                if (isSymbol(".") && peek(1).kind == Token::Word) {
                    const Location at = locOf(peek());
                    ++pos;
                    const std::string nm(take().text);
                    Expr e; e.kind = ExprKind::DotIndex; e.location = at; e.a = node; e.parts = {nm};
                    node = mkExpr(std::move(e));
                    continue;
                }
                if (peek().kind == Token::Symbol) {
                    const std::string_view tx = peek().text;
                    const Location at = locOf(peek());
                    if (tx == "←←" || tx == "→→" || tx == "←←←" || tx == "→→→") {
                        const bool appendLike = tx == "←←←";
                        const bool removeLike = tx == "→→→";
                        ++pos;
                        Expr e; e.kind = ExprKind::Binary; e.location = at; e.a = node;
                        if (appendLike || removeLike) {
                            e.op = (uint8_t)(appendLike ? BinOp::Append : BinOp::RemoveFirst);
                            if (canStartExprAt(0) && !peek().spaced) e.b = parsePrimaryCore(ExprOpts{});
                        } else {
                            e.op = (uint8_t)(tx == "←←" ? BinOp::ShiftL : BinOp::ShiftR);
                            if (peek().kind == Token::Number && !peek().spaced) {
                                BasicValue v = parseBasicNumberText(peek().text, locOf(peek()), false);
                                ++pos;
                                e.b = mkLiteral(v, at);
                            }
                        }
                        node = mkExpr(std::move(e));
                        continue;
                    }
                }
                // 箭头链的箭头须与前一 token 同行：单独成行的 ↑（函数体内为返回语句）不被上一表达式吃掉；
                // 函数体内带空格的 ↑ 后紧跟 } / ; 时同样留给语句层（res=a/b ↑} 单行尾随返回形）。
                // 紧挨前一 token 的 ↑ 是运算符段：s↑} 为自增，不得被返回尾规则吃掉
                // （单语句函数体 inc{s↑} 曾因此只发 load 不写回，输出恒 0）。
                const bool arrowSameLine = pos == 0 || tokens[pos - 1].line == peek().line;
                const bool arrowReturnTail = inStmtCtx_ && stmtFunc_ >= 0 && peek().spaced && peek().text == "↑" &&
                    (peek(1).kind == Token::End || isSymbol("}", 1) || isSymbol(";", 1));
                if (arrows && arrowSameLine && !arrowReturnTail && isArrowRunAt(0) && !(rangeArrows && (peek().text == "→" || peek().text == "←"))) {
                    // 箭头链分段：段 = 左主式 + 箭头串 + 右操作数（紧挨、且该单位后没有续箭头时才 take）
                    std::vector<int> segs;
                    int lhs = node;
                    while (true) {
                        const Location at = locOf(peek());
                        const std::string run = std::string(take().text);
                        int operand = -1;
                        if (!peek().spaced && canStartExprAt(0) && !unitFollowedByArrow(pos)) {
                            operand = parsePrimaryCore(ExprOpts{});
                        }
                        Expr e; e.kind = ExprKind::ArrowSeg; e.location = at; e.a = lhs; e.b = operand; e.arrowRun = run;
                        const int segIdx = mkExpr(std::move(e));
                        segs.push_back(segIdx);
                        if (operand >= 0) break;
                        if (!canStartExprAt(0)) break;
                        // 下一段的左是下一个单位（主键 + []/点/移位后缀，不含箭头），
                        // 且该单位之后须紧跟箭头才续链：预读后无箭头则整单位退回，
                        // 否则独立语句（inc() 调用、b=false）会被链路预读吞掉丢失
                        // （fn_call_loop 的 inc() 曾因此不发、int 累加输出恒 0）。
                        const int savePos = pos;
                        const int saveExprs = (int)out.exprs.size();
                        const int saveCalls = (int)out.calls.size();
                        int nextLhs = parsePrimaryCore(ExprOpts{});
                        nextLhs = parsePostfixTail(nextLhs, false, rangeArrows);
                        if (!isArrowRunAt(0)) {
                            pos = savePos;
                            out.exprs.resize((size_t)saveExprs);
                            exprDepth_.resize((size_t)saveExprs);
                            out.calls.resize((size_t)saveCalls);
                            break;
                        }
                        lhs = nextLhs;
                        if (rangeArrows && (peek().text == "→" || peek().text == "←")) break;
                    }
                    if (segs.size() == 1) {
                        node = segs[0];
                    } else {
                        Expr e; e.kind = ExprKind::ArrowChain; e.location = out.exprs[(size_t)segs[0]].location;
                        e.args = std::move(segs);
                        node = mkExpr(std::move(e));
                    }
                    continue;
                }
                break;
            }
            return node;
        }

        void Parser::assignBasicValue(VarStmt& stmt, const BasicValue& v) {
            stmt.basicKind = v.kind;
            stmt.basicType = v.type;
            stmt.intText = v.intText;
            stmt.floatValue = v.floatValue;
            stmt.boolValue = v.boolValue;
            stmt.textValue = v.text;
            switch (v.kind) {
                case BasicKind::None: stmt.valueKind = VarValueKind::NoneLit; break;
                case BasicKind::Bool: stmt.valueKind = v.boolValue ? VarValueKind::TrueLit : VarValueKind::FalseLit; break;
                default: stmt.valueKind = VarValueKind::BasicLit; break;
            }
        }

        bool Parser::isConversionStartAt(size_t p) const {
            if (tokAt(p).kind != Token::Word || !symAt(p + 1, "(") || tokAt(p + 1).spaced) return false;
            const std::string_view name = tokAt(p).text;
            if (name == "bool" || name == "str" || name == "type" || name == "number" || name == "bytes" || name == "len" ||
                name == "chr" || name == "ord" || name == "hex" || name == "bin" || name == "frombase" || name == "tobase") {
                return true;
            }
            return parseNumericType(name).has_value();
        }

        size_t Parser::basicLiteralSpanEnd(size_t p) const {
            const Token& t = tokAt(p);
            if (t.kind == Token::Number || t.kind == Token::String) return p + 1;
            if (t.kind == Token::Symbol && t.text == "-") return basicLiteralSpanEnd(p + 1);
            if (t.kind == Token::Symbol && t.text == "(") {
                const size_t inner = basicLiteralSpanEnd(p + 1);
                if (inner == npos) return npos;
                return symAt(inner, ")") ? inner + 1 : npos;
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false" || t.text == "none") return p + 1;
                if (isConversionStartAt(p)) {
                    if (basicLiteralSpanEnd(p + 2) == npos) return npos;
                    int depth = 0;
                    for (size_t r = p + 1; tokAt(r).kind != Token::End; ++r) {
                        if (symAt(r, "(")) ++depth;
                        else if (symAt(r, ")") && --depth == 0) return r + 1;
                    }
                    return npos;
                }
            }
            return npos;
        }

        bool Parser::valueLooksBasic() const {
            const size_t end = basicLiteralSpanEnd(pos);
            if (end != npos) return stmtEndAt(end);
            if (nameAtAbs(pos)) {
                size_t j = pos + 1;
                while (symAt(j, ".") && tokAt(j + 1).kind == Token::Word) j += 2;
                return stmtEndAt(j);
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::modules
