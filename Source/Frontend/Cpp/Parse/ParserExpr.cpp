#include "ParserInternal.h"

// Parser 方法定义：表达式优先级阶梯与箭头/符号探针（类声明在 ParserInternal.h）。

namespace rp::modules {
    namespace detail {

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
