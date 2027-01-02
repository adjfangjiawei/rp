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
                // 表达式/语句池同窗口预留（Expr/Stmt 单体数百字节，倍增搬移在解析尾部
                // 占可见份额）：量级取 tokens/2 与行数倍率的较小者——格式化源码每行
                // 至多数条语句/表达式，行数封顶避免词法密集（单行巨文件）时虚增常驻内存。
                const size_t lineHint = (size_t)tokens.back().line;
                out.exprs.reserve(std::min(tokens.size() / 2, lineHint * 4 + 64));
                out.stmts.reserve(std::min(tokens.size() / 2, lineHint * 2 + 64));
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

        Location Parser::locOf(const Token& token) const { return Location{*fileDisplay, token.line, token.col}; }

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

        [[noreturn]] void Parser::fail(const Location& at, const std::string& message) const { throw Error(at, message); }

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

    }  // namespace detail

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display) {
        detail::Parser(tokens, out, named, display).parse();
    }

}  // namespace rp::modules
