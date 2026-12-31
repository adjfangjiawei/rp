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

// Parser 方法定义：核心：主循环、函数扫描、语句框架与构造（类声明在 ParserInternal.h）。

namespace rp::modules {
    namespace detail {

        Parser::Parser(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& fileDisplay)
            : tokens(tokens), out(out), named(named), fileDisplay(&fileDisplay) {
            exprDepth_.assign(out.exprs.size(), 1);  // 平行表对齐（解析期新文件通常为空）
            // 只对大文件预留：小文件逐个预留的容量会被 ParsedFile 长驻内存放大（chain 十万文件实测虚增百 MB）
            if (tokens.size() > 4096) {
                const size_t declReserve = tokens.size() / 4 + 16;
                out.declared.reserve(declReserve);
                out.childArena.reserve(declReserve);
                named.reserveForAdditional(declReserve);
                // 记录向量同窗口预留：大文件逐条 push_back 的增长搬移与元素数同量级
                // （VarStmt 数十万条时移动构造占解析尾部可见份额）；比例为粗估，宁少勿滥存常驻内存。
                out.variables.reserve(declReserve / 2);
                out.functions.reserve(declReserve / 4);
                out.calls.reserve(declReserve / 4);
                out.actions.reserve(declReserve / 8);
            }
        }

        void Parser::parse() {
            stack.push_back({"", npos, -1, false, 0});
            while (true) {
                if (peek().kind == Token::End) {
                    if (stack.size() > 1) fail(locOf(peek()), "应为 '}'");
                    break;
                }
                if (isSymbol("}")) {
                    if (stack.size() == 1) fail(locOf(peek()), "多余的 '}'");
                    ++pos;
                    stack.pop_back();
                    currentFull.resize(stack.back().fullLength);
                    continue;
                }
                if (importStartAt(0)) {
                    parseImport(-1);
                    continue;
                }
                if (isUnimportStart()) {
                    parseUnimport();
                    continue;
                }
                if (isWord("forever") && isSymbol("{", 1)) { parseOneStmt(StmtCtx{}); continue; }
                if (functionDefStartV2()) {
                    parseFunctionDef();
                    continue;
                }
                if (varPatternAt(0)) {
                    parseVarStmt(-1, stack.back().sectionPublic);
                    continue;
                }
                bool exported = stack.back().sectionPublic;
                if (isSymbol("↑")) {
                    const Token& next = peek(1);
                    if (next.kind == Token::End || next.line != peek().line || next.text == "}") {
                        stack.back().sectionPublic = !stack.back().sectionPublic;
                        ++pos;
                        continue;
                    }
                    if (next.spaced) { exported = true; ++pos; }
                }
                if (isWord("module") && peek(1).kind != Token::Word) {
                    fail(locOf(peek()), "module 需要名字，如 module p{ … }");
                }
                if (isWord("module") && peek(1).kind == Token::Word && !isSymbol("{", 2) && !isSymbol(":", 2)) {
                    fail(locOf(peek()), "module 名字后应为 '{'");
                }
                if (isModuleDeclStart()) {
                    Frame frame = startModule(exported);
                    stack.push_back(std::move(frame));
                    continue;
                }
                if (isWord("print") || isWord("if") || isWord("while") || isWord("switch")) {
                    parseOneStmt(StmtCtx{});
                    continue;
                }
                if (isNameAt(0) && (isSymbol("[", 1) || isArrowRunAt(1))) {
                    parseBareExprStmt(false);
                    continue;
                }
                if (isWord("unique")) { parseUniqueStmt(); continue; }
                if (isWord("unsafe")) { parseUnsafeStmt(); continue; }
                if (isWord("weak")) { parseWeakStmt(); continue; }
                if (isSymbol("*")) { parseStarStmt(); continue; }
                if (parenCallAhead()) { parseBareExprStmt(false); continue; }
                if (scanParenCall(-1)) continue;
                if (scanBareCall(-1, false)) continue;
                if (isWord("delete") && peek(1).kind == Token::Word && peek(1).line == peek().line) { parseOneStmt(StmtCtx{}); continue; }
                {
                    std::string hint;
                    if (isWord("global") && isSymbol("↑", 1))
                        hint = "；global 后不能接 ↑：导出真全局请写 ↑ global <名>=<值>，引入外层变量请写 global extern <名>";
                    fail(locOf(peek()), "无法解析的语句：'" + stmtSegmentText() + "'（文件里只能有 import、unimport、module、函数定义、无参函数调用和变量声明/赋值）" + hint);
                }
            }
            recordCallsReachable();
            // 子项收尾排序：按段名升序重挂链，与旧 std::map 迭代序一致（接口记录与内容哈希字节不变）
            {
                std::vector<int> chain;
                for (DeclaredModule& decl : out.declared) {
                    if (decl.childHead < 0 || out.childArena[(size_t)decl.childHead].nextSibling < 0) continue;
                    chain.clear();
                    for (int ci = decl.childHead; ci >= 0; ci = out.childArena[(size_t)ci].nextSibling) chain.push_back(ci);
                    std::sort(chain.begin(), chain.end(),
                              [&](int a, int b) { return out.childArena[(size_t)a].name < out.childArena[(size_t)b].name; });
                    for (size_t k = 0; k < chain.size(); ++k) {
                        out.childArena[(size_t)chain[k]].nextSibling = k + 1 < chain.size() ? chain[k + 1] : -1;
                    }
                    decl.childHead = chain.front();
                    decl.childTail = chain.back();
                }
            }
        }

        const Token& Parser::peek(size_t k) const { return tokens[std::min(pos + k, tokens.size() - 1)]; }

        Token Parser::take() { return tokens[pos++]; }

        bool Parser::isSymbol(const char* s, size_t k) const { return peek(k).kind == Token::Symbol && peek(k).text == s; }

        bool Parser::isWord(const char* s, size_t k) const { return peek(k).kind == Token::Word && peek(k).text == s; }

        Location Parser::locOf(const Token& token) const { return Location{*fileDisplay, token.line, token.col}; }

        [[noreturn]] void Parser::fail(const Location& at, const std::string& message) const { throw Error(at, message); }

        void Parser::expectSymbol(const char* s) {
            if (!isSymbol(s)) fail(locOf(peek()), std::string("应为 '") + s + "'");
            ++pos;
        }

        bool Parser::isReservedName(std::string_view text) {
            return text == "print" || text == "json" || text == "while" || text == "if" || text == "else" ||
                   text == "bind" || text == "unbind" || text == "global" || text == "struct" || text == "enum" ||
                   text == "import" || text == "meta" || text == "extern" || text == "true" || text == "false" ||
                   text == "null" || text == "none" || text == "module" || text == "as" || text == "unimport";
        }

        bool Parser::isNameAt(size_t k) const { return peek(k).kind == Token::Word && !isReservedName(peek(k).text); }

        bool Parser::atStatementBoundary(size_t at) const {
            if (at == 0) return true;
            const Token& prev = tokens[at - 1];
            if (prev.line < tokens[at].line) return true;
            return prev.kind == Token::Symbol && (prev.text == "{" || prev.text == ";" || prev.text == "," || prev.text == "}");
        }

        std::string Parser::funcKey(const std::string& name, const std::string& segment, int parent) {
            return parent >= 0 ? "N" + std::to_string(parent) + '\x1f' + name : "T" + segment + '\x1f' + name;
        }

        int Parser::registerFunction(const std::string& name, const std::string& segment, int parent, bool exported, const Location& loc, int blockId, const std::vector<FuncParam>& params) {
            std::string dirK;
            for (const FuncParam& pm : params) dirK.push_back(pm.output ? 'o' : 'i');
            if (!funcIndexReady && out.functions.size() >= 64) {
                funcIndex.reserve(out.functions.size() * 2);
                for (int i = 0; i < (int)out.functions.size(); ++i) {
                    const FunctionDecl& f = out.functions[(size_t)i];
                    funcIndex.emplace(funcKey(f.name, f.segment, f.parentFunc) + "|" + f.dirKey() + "#" + std::to_string(f.params.size()), i);
                }
                funcIndexReady = true;
            }
            if (funcIndexReady) {
                std::string key = funcKey(name, segment, parent) + "|" + dirK + "#" + std::to_string(params.size());
                const auto it = funcIndex.find(key);
                if (it != funcIndex.end()) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(out.functions[(size_t)it->second].location) + "）");
                }
                const int idx = (int)out.functions.size();
                out.functions.push_back(FunctionDecl{name, segment, parent, exported, loc, blockId, params, -1, -1});
                funcIndex.emplace(std::move(key), idx);
                return idx;
            }
            for (const FunctionDecl& f : out.functions) {
                if (f.name == name && f.parentFunc == parent && (parent >= 0 || f.segment == segment) &&
                    f.dirKey() == dirK && f.params.size() == params.size()) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(f.location) + "）");
                }
            }
            out.functions.push_back(FunctionDecl{name, segment, parent, exported, loc, blockId, params, -1, -1});
            return (int)out.functions.size() - 1;
        }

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

        std::string Parser::ctxSeg() const {
            return stmtFunc_ >= 0 ? out.functions[(size_t)stmtFunc_].segment : currentFull;
        }

        int Parser::ctxBlock() const {
            return stmtFunc_ >= 0 ? out.functions[(size_t)stmtFunc_].blockId : stack.back().blockId;
        }

        int Parser::mkExpr(Expr&& e) {
            e.seg = ctxSeg();
            e.blockId = ctxBlock();
            e.encFunc = stmtFunc_;
            // 子树深度：子节点先建后挂（a/b/args 下标必小于本节点）。下游检查/代码生成按 AST 递归走，
            // 无括号长链（1+1+…）解析不吃层数、深度可达数千——建树时超限即干净报错，免栈溢出崩溃。
            // 括号类下降深度另由 parseExpression 的 exprNest_ 守卫（下降先于建树触底）。
            int depth = 1;
            const auto childDepth = [&](int c) {
                if (c >= 0 && c < (int)exprDepth_.size()) depth = std::max(depth, exprDepth_[(size_t)c] + 1);
            };
            childDepth(e.a);
            childDepth(e.b);
            for (const int c : e.args) childDepth(c);
            if (depth > 1000) fail(e.location, "表达式嵌套过深（超过 1000 层）");
            exprDepth_.push_back(depth);
            out.exprs.push_back(std::move(e));
            return (int)out.exprs.size() - 1;
        }

        const Token& Parser::tokAt(size_t i) const { return tokens[std::min(i, tokens.size() - 1)]; }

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

        int Parser::pushStmtPlaceholder(StmtKind kind, const Location& at) {
            Stmt st;
            st.kind = kind;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            out.stmts.push_back(std::move(st));
            return (int)out.stmts.size() - 1;
        }

        int Parser::mkStmt(StmtKind kind, const Location& at, int expr) {
            const int idx = pushStmtPlaceholder(kind, at);
            out.stmts[(size_t)idx].expr = expr;
            return idx;
        }

        void Parser::parseStmtList(const StmtCtx& cx) {
            const bool saved = inStmtCtx_;
            inStmtCtx_ = true;
            while (true) {
                while (isSymbol(";") || isSymbol(",")) ++pos;
                if (peek().kind == Token::End) fail(locOf(peek()), "应为 '}'");
                if (isSymbol("}")) break;
                if (cx.stopAtCase && isWord("case")) break;
                parseOneStmt(cx);
            }
            inStmtCtx_ = saved;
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

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display) {
        detail::Parser(tokens, out, named, display).parse();
    }

}  // namespace rp::modules
