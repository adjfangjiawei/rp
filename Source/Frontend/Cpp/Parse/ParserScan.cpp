#include "ParserInternal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

// Parser 方法定义：调用/单元扫描探针（scanParenCall/scanBareCall/scanUnitEnd/parenCallAhead/isUserCallExpr；类声明在 ParserInternal.h；自 Parser.cpp 拆出）。


namespace rp::modules {
    namespace detail {

        bool Parser::scanParenCall(int enclosingFunc) {
            if (!isNameAt(0)) return false;
            std::vector<std::string> parts;
            size_t off = 0;
            parts.emplace_back(peek(off).text);
            while (isSymbol(".", off + 1) && peek(off + 2).kind == Token::Word) {
                parts.emplace_back(peek(off + 2).text);
                off += 2;
            }
            if (!isSymbol("(", off + 1) || peek(off + 1).spaced) return false;
            if (isSymbol(")", off + 2)) {
                CallSite call;
                call.enclosingFunc = enclosingFunc;
                call.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
                call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
                call.parts = std::move(parts);
                call.paren = true;
                call.location = locOf(peek());
                out.calls.push_back(std::move(call));
                pos += off + 3;
                return true;
            }
            return false;  // 带参形态由语句层处理，顶层裸出现带参括号不认
        }

        bool Parser::scanBareCall(int enclosingFunc, bool needBoundary) {
            if (isWord("delete")) return false;   // delete 名 是释放语句，不是裸调用
            if (!isNameAt(0)) return false;
            if (needBoundary && !atStatementBoundary(pos)) return false;
            // 点分路径裸调用（p.面积）：逐段吃 .名，末段后须是语句边界；带括号的走 scanParenCall
            size_t look = 0;
            while (isNameAt(look) && isSymbol(".", look + 1) && isNameAt(look + 2)) look += 2;
            const Token& next = peek(look + 1);
            if (next.kind == Token::String) return false;
            if (next.kind == Token::Symbol && !(next.text == "}" || next.text == ";" || next.text == "," ||
                                                 next.line > peek(look).line)) {
                return false;
            }
            CallSite call;
            call.enclosingFunc = enclosingFunc;
            call.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
            call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
            for (size_t k = 0; k <= look; k += 2) call.parts.push_back(std::string(peek(k).text));
            call.paren = false;
            call.location = locOf(peek());
            call.argCount = 0;
            out.calls.push_back(std::move(call));
            pos += look + 1;
            return true;
        }

        size_t Parser::scanUnitEnd(size_t p) const {
            const Token& t = tokAt(p);
            size_t q = npos;
            if (t.kind == Token::Number || t.kind == Token::String) {
                q = p + 1;
            } else if (t.kind == Token::Word) {
                q = p + 1;
                while (symAt(q, ".") && tokAt(q + 1).kind == Token::Word) q += 2;
                if (symAt(q, "(") && !tokAt(q).spaced) {
                    int depth = 0;
                    size_t r = q;
                    while (tokAt(r).kind != Token::End) {
                        if (symAt(r, "(")) ++depth;
                        else if (symAt(r, ")") && --depth == 0) { ++r; break; }
                        ++r;
                    }
                    if (depth != 0) return npos;
                    q = r;
                }
            } else if (t.kind == Token::Symbol && t.text == "(") {
                int depth = 0;
                size_t r = p;
                while (tokAt(r).kind != Token::End) {
                    if (symAt(r, "(")) ++depth;
                    else if (symAt(r, ")") && --depth == 0) { ++r; break; }
                    ++r;
                }
                if (depth != 0) return npos;
                q = r;
            } else if (t.kind == Token::Symbol && t.text == "@") {
                q = p + 1;
                while (tokAt(q).kind != Token::End && !symAt(q, "@")) ++q;
                if (!symAt(q, "@")) return npos;
                ++q;
            } else if (t.kind == Token::Symbol && t.text == "-") {
                return scanUnitEnd(p + 1);
            } else {
                return npos;
            }
            while (true) {
                if (symAt(q, "[")) {
                    int depth = 0;
                    size_t r = q;
                    while (tokAt(r).kind != Token::End) {
                        if (symAt(r, "[")) ++depth;
                        else if (symAt(r, "]") && --depth == 0) { ++r; break; }
                        ++r;
                    }
                    if (depth != 0) return npos;
                    q = r;
                    continue;
                }
                if (symAt(q, ".") && tokAt(q + 1).kind == Token::Word) { q += 2; continue; }
                if (tokAt(q).kind == Token::Symbol) {
                    const std::string_view tx = tokAt(q).text;
                    if (tx == "←←" || tx == "→→" || tx == "←←←" || tx == "→→→") {
                        ++q;
                        if (tokAt(q).kind == Token::Number && !tokAt(q).spaced) ++q;
                        continue;
                    }
                }
                break;
            }
            return q;
        }

        bool Parser::parenCallAhead() const {
            if (!isNameAt(0)) return false;
            size_t off = 0;
            off += 1;
            while (isSymbol(".", off) && peek(off + 1).kind == Token::Word) off += 2;
            return isSymbol("(", off) && !peek(off).spaced;
        }

        bool Parser::isUserCallExpr(const Expr& e) const {
            if (e.kind != ExprKind::Call || e.pathStringArg) return false;
            if (e.parts.size() == 1) {
                if (isExprBuiltinName(e.parts[0])) return false;
                std::string canon;
                if (isConversionCallName(e.parts[0], canon)) return false;
                return true;
            }
            if (!e.parts.empty() && isExprBuiltinName(e.parts.back())) return false;
            std::string canon;
            if (!e.parts.empty() && isConversionCallName(e.parts.back(), canon)) return false;
            return true;
        }

    }  // namespace detail
}  // namespace rp::modules
