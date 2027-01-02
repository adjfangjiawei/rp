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

// Parser 方法定义：函数定义头判定与解析（functionDefStartV2/parseFunctionDef；类声明在 ParserInternal.h；自 Parser.cpp 拆出）。


namespace rp::modules {
    namespace detail {

        bool Parser::functionDefStartV2() const {
            size_t i = pos;
            if (symAt(i, "↑")) {
                if (tokAt(i + 1).line != tokAt(i).line) return false;
                ++i;
            }
            if (!nameAtAbs(i)) return false;
            if (symAt(i + 1, "{")) return true;
            size_t j = i + 1;
            bool anyParam = false;
            while (true) {
                bool preDir = false;
                if (symAt(j, "↓") || symAt(j, "↑")) {
                    // 前缀方向（↓名 输入 / ↑名 输出）：箭头必须紧贴参数名，空格形不认（仍归后缀风格）
                    if (tokAt(j + 1).kind != Token::Word || tokAt(j + 1).spaced) return false;
                    preDir = true;
                    ++j;
                }
                if (tokAt(j).kind != Token::Word) return false;
                ++j;
                if (symAt(j, "=")) {
                    ++j;
                    int depth = 0;
                    while (tokAt(j).kind != Token::End) {
                        if (symAt(j, "(") || symAt(j, "[")) ++depth;
                        else if (symAt(j, ")") || symAt(j, "]")) --depth;
                        else if (depth == 0 && (symAt(j, "↓") || symAt(j, "↑"))) break;
                        ++j;
                    }
                }
                // 参数名后箭头归属：已带前缀方向且箭头紧贴下一参数名时，箭头是下一参数的前缀，不吃
                if ((symAt(j, "↑") || symAt(j, "↓")) &&
                    !(preDir && tokAt(j + 1).kind == Token::Word && !tokAt(j + 1).spaced)) ++j;
                else if (!preDir) return false;
                anyParam = true;
                if (symAt(j, "=")) {
                    ++j;
                    int depth = 0;
                    while (tokAt(j).kind != Token::End) {
                        if (symAt(j, "(") || symAt(j, "[")) ++depth;
                        else if (symAt(j, ")") || symAt(j, "]")) --depth;
                        else if (depth == 0 && (symAt(j, ",") || symAt(j, "{"))) break;
                        ++j;
                    }
                }
                if (symAt(j, ",")) { ++j; continue; }
                if (tokAt(j).kind == Token::Word && (symAt(j + 1, "↑") || symAt(j + 1, "↓"))) continue;   // 空格分隔的下一参数
                if ((symAt(j, "↓") || symAt(j, "↑")) && tokAt(j + 1).kind == Token::Word && !tokAt(j + 1).spaced) continue;   // 紧贴前缀形的下一参数
                break;
            }
            return anyParam && symAt(j, "{");
        }

        void Parser::parseFunctionDef() {
            bool exported = stmtFunc_ < 0 && stack.back().sectionPublic;
            if (isSymbol("↑")) { exported = true; ++pos; }
            const Token nameTok = take();
            const std::string fname(nameTok.text);
            checkNotDoc02Reserved(fname, locOf(nameTok), "函数名");
            std::vector<FuncParam> params;
            if (!isSymbol("{")) {
                while (true) {
                    // 前缀方向：↓名 = 输入参数、↑名 = 输出参数（箭头紧贴参数名）
                    bool preDir = false, preOut = false;
                    if ((isSymbol("↓") || isSymbol("↑")) && peek(1).kind == Token::Word && !peek(1).spaced) {
                        preOut = isSymbol("↑");
                        ++pos;
                        preDir = true;
                    }
                    if (peek().kind != Token::Word) fail(locOf(peek()), "参数应为名字");
                    const Token pTok = take();
                    FuncParam pm;
                    pm.name = std::string(pTok.text);
                    pm.location = locOf(pTok);
                    checkNotDoc02Reserved(pm.name, pm.location, "变量名");
                    for (const FuncParam& prev : params)
                        if (prev.name == pm.name) fail(pm.location, "参数名 " + pm.name + " 重复");
                    if (isSymbol("=")) {
                        ++pos;
                        ExprOpts dopts; dopts.noArrowTail = true;
                        pm.defaultExpr = parseExpression(dopts);
                        pm.hasDefault = true;
                    }
                    // 紧贴下一参数名的箭头归下一参数（前缀），不算本参数后缀
                    const bool mineArrow = (isSymbol("↓") || isSymbol("↑")) &&
                        !(preDir && peek(1).kind == Token::Word && !peek(1).spaced);
                    if (mineArrow && !peek().spaced) fail(locOf(peek()), "参数后缺少箭头（↓ 输入 / ↑ 输出）");
                    if (mineArrow) {
                        if (preDir) fail(locOf(peek()), "参数方向只能写一处");
                        pm.output = isSymbol("↑");
                        ++pos;
                    } else if (preDir) {
                        pm.output = preOut;
                    } else fail(locOf(peek()), "参数后应为 ↓（输入）或 ↑（输出）");
                    if (isSymbol("=")) {
                        ++pos;
                        pm.defaultExpr = parseExpression(ExprOpts{});
                        pm.hasDefault = true;
                    }
                    params.push_back(std::move(pm));
                    if (isSymbol(",")) { ++pos; continue; }
                    if (!isSymbol("{") && peek().kind == Token::Word && (isSymbol("↓", 1) || isSymbol("↑", 1))) continue;   // 空格分隔的下一参数
                    if ((isSymbol("↓") || isSymbol("↑")) && peek(1).kind == Token::Word && !peek(1).spaced) continue;   // 紧贴前缀形的下一参数
                    break;
                }
            }
            expectSymbol("{");
            const int parent = stmtFunc_;
            const std::string seg = parent >= 0 ? out.functions[(size_t)parent].segment : currentFull;
            const int blk = parent >= 0 ? out.functions[(size_t)parent].blockId : stack.back().blockId;
            const int idx = registerFunction(fname, seg, parent, exported, locOf(nameTok), blk, params);
            const int savedFunc = stmtFunc_;
            stmtFunc_ = idx;
            out.functions[(size_t)idx].bodyBegin = (int)out.stmts.size();
            parseStmtList(StmtCtx{true, false, false});
            out.functions[(size_t)idx].bodyEnd = (int)out.stmts.size();
            stmtFunc_ = savedFunc;
            expectSymbol("}");
        }

    }  // namespace detail
}  // namespace rp::modules
