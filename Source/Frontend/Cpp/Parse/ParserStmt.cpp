#include "ParserInternal.h"

// Parser 方法定义：变量语句与语句分派（类声明在 ParserInternal.h）。

namespace rp::modules {
    namespace detail {

        bool Parser::varPatternAt(size_t off) const {
            size_t i = off;
            bool arrow = false;
            if (isSymbol("↑", i)) { arrow = true; ++i; }
            // ↑ 与名字不在同一行时不是变量声明（↑ 单独一行是段落导出开关，见主循环），不劫持
            if (arrow && peek(i).line > peek(off).line) return false;
            if (peek(i).kind == Token::Word && peek(i).text == "global")
                return isNameAt(i + 1) || (peek(i + 1).kind == Token::Word && peek(i + 1).text == "extern" && isNameAt(i + 2));
            if (peek(i).kind == Token::Word && peek(i).text == "extern") return isNameAt(i + 1);
            if (!isNameAt(i)) return false;
            size_t j = i + 1;
            while (isSymbol(".", j) && peek(j + 1).kind == Token::Word) j += 2;
            if (isSymbol(";", j) || isSymbol("=", j)) return true;
            if (isSymbol(":", j) && isSymbol("=", j + 1)) return true;
            // ↑a 型导出声明（无分号、直接跟块尾/行尾）：a 初始化为 none 并导出（第 17 篇）
            if (arrow && j == i + 1 && (isSymbol("}", j) || peek(j).kind == Token::End || peek(j).line > peek(i).line)) return true;
            return false;
        }

        bool Parser::isStmtStarterWord(std::string_view w) const {
            return w == "print" || w == "if" || w == "while" || w == "switch" || w == "else" || w == "json" ||
                   w == "global" || w == "struct" || w == "enum" || w == "module" || w == "import" ||
                   w == "unimport" || w == "extern" || w == "case";
        }

        bool Parser::unitFollowedByArrow(size_t p) const {
            const size_t q = scanUnitEnd(p);
            return q != npos && arrowRunAtAbs(q);
        }

        bool Parser::stmtEndAt(size_t k) const {
            if (k >= tokens.size()) return true;
            const Token& t = tokens[k];
            if (t.kind == Token::End) return true;
            if (t.kind == Token::Symbol && (t.text == ";" || t.text == "}" || t.text == ",")) return true;
            return k > 0 && t.line > tokens[k - 1].line;
        }

        void Parser::parseVarValue(VarStmt& stmt) {
            const Location at = locOf(peek());
            const int eqLine = pos > 0 ? tokens[pos - 1].line : at.line;
            // new 是语法糖（第 8 篇）：赋值右值开头的 new 跳过，与普通赋值等价（*p=new V 与 *p=V、
            // p=new V 与 p=V 同义）。仅同行且其后确有值时跳，单独的 new 仍按变量名读。
            if (peek().kind == Token::Word && peek().text == "new" && peek().line == eqLine &&
                peek(1).line == peek().line && peek(1).kind != Token::End &&
                !isSymbol(";", 1) && !isSymbol("}", 1))
                ++pos;
            // 右值单写 global（同行、后不接变量名）：关键字作引用名（a=global 读变量 global）
            if (peek().kind == Token::Word && peek().text == "global" && peek().line == eqLine && !isNameAt(1)) {
                stmt.valueKind = VarValueKind::Ref;
                stmt.valueParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.valueParts.push_back(std::string(take().text));
                }
                if (isSymbol(";")) ++pos;
                return;
            }
            const bool clearPos = isSymbol(";") || isSymbol("}") || peek().kind == Token::End ||
                                  peek().line > eqLine ||
                                  (peek().kind == Token::Word && isStmtStarterWord(peek().text));
            if (clearPos) {  // a=; 清空
                stmt.valueKind = VarValueKind::Expr;
                stmt.clearValue = true;
                stmt.exprIndex = -1;
                if (isSymbol(";")) ++pos;
                return;
            }
            if (!valueLooksBasic()) {
                stmt.valueKind = VarValueKind::Expr;
                stmt.exprIndex = parseExpression(ExprOpts{});
                if (isSymbol(";")) ++pos;
                return;
            }
            if (std::optional<BasicValue> lit = parseBasicPrimary()) {
                assignBasicValue(stmt, *lit);
            } else if (peek().kind == Token::Word) {
                stmt.valueKind = VarValueKind::Ref;
                stmt.valueParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.valueParts.push_back(std::string(take().text));
                }
            } else {
                fail(at, "赋的值只能写字面量、变量名或字面量转换");
            }
            if (isSymbol(";")) ++pos;
        }

        void Parser::parseVarStmt(int enclosingFunc, bool exportedFlag) {
            VarStmt stmt;
            stmt.enclosingFunc = enclosingFunc;
            stmt.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
            stmt.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
            stmt.location = locOf(peek());
            if (isSymbol("↑")) { stmt.exported = true; ++pos; } else stmt.exported = exportedFlag;
            const bool atTop = enclosingFunc < 0;
            if (isWord("global")) {
                ++pos;
                // global shared：shared 上下文敏感（未保留字），只在后跟变量名且同行时作真全局标记；
                // 否则 shared 本身是变量名（如 global shared; / global shared:=v）。
                // := 只提供 shared 语义、不自带 global：global a:=v 的真全局来自 global+:= 组合（见 Variables）。
                if (isWord("shared") && isNameAt(1) && peek(1).line == peek().line) {
                    ++pos;
                    stmt.shared = true;
                    if (!atTop) fail(stmt.location, "shared 只能在段落顶层写");
                }
                if (isWord("extern")) {
                    // global extern 名：带 global 前缀的 extern 声明（函数体内直绑外层格）；
                    // 外层变量带 global 时函数内直接使用即可绑，extern 在此仅作显式声明
                    const Location at = locOf(peek());
                    ++pos;
                    if (!isNameAt(0)) fail(locOf(peek()), "extern 后应为变量名");
                    if (atTop) fail(at, "extern 只能在函数体内声明");
                    stmt.name = std::string(take().text);
                    checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
                    stmt.lhsParts.push_back(stmt.name);
                    if (isSymbol(".")) fail(stmt.location, "extern 只能写简单变量名");
                    if (isSymbol(":")) {
                        ++pos;
                        expectSymbol("=");
                        stmt.form = VarForm::ExternAssign;
                        stmt.colonEq = true;
                        parseVarValue(stmt);
                    } else if (isSymbol("=")) {
                        ++pos;
                        stmt.form = VarForm::ExternAssign;
                        parseVarValue(stmt);
                    } else {
                        stmt.form = VarForm::ExternDecl;
                        if (isSymbol(";")) ++pos;
                    }
                } else {
                    if (!isNameAt(0)) fail(locOf(peek()), "global 后应为变量名");
                    stmt.name = std::string(take().text);
                    checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
                    stmt.lhsParts.push_back(stmt.name);
                    if (isSymbol(":")) {
                        ++pos;
                        expectSymbol("=");
                        stmt.form = VarForm::GlobalAssign;
                        stmt.colonEq = true;
                        parseVarValue(stmt);
                    } else if (isSymbol("=")) {
                        ++pos;
                        stmt.form = VarForm::GlobalAssign;
                        parseVarValue(stmt);
                    } else {
                        stmt.form = VarForm::GlobalSemi;
                        if (isSymbol(";")) ++pos;
                    }
                }
            } else if (isWord("extern")) {
                const Location at = locOf(peek());
                ++pos;
                if (!isNameAt(0)) fail(locOf(peek()), "extern 后应为变量名");
                if (atTop) fail(at, "extern 只能在函数体内声明");
                stmt.name = std::string(take().text);
                checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
                stmt.lhsParts.push_back(stmt.name);
                if (isSymbol(".")) fail(stmt.location, "extern 只能写简单变量名");
                if (isSymbol(":")) {
                    ++pos;
                    expectSymbol("=");
                    stmt.form = VarForm::ExternAssign;
                    stmt.colonEq = true;
                    parseVarValue(stmt);
                } else if (isSymbol("=")) {
                    ++pos;
                    stmt.form = VarForm::ExternAssign;
                    parseVarValue(stmt);
                } else {
                    stmt.form = VarForm::ExternDecl;
                    if (isSymbol(";")) ++pos;
                }
            } else {
                stmt.lhsParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.lhsParts.push_back(std::string(take().text));
                }
                stmt.name = stmt.lhsParts.back();
                if (stmt.lhsParts.size() == 1) checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
                if (isSymbol(":")) {
                    ++pos;
                    expectSymbol("=");
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "真全局声明只能写简单变量名");
                    stmt.form = VarForm::ColonEq;
                    stmt.colonEq = true;
                    parseVarValue(stmt);
                } else if (isSymbol("=")) {
                    ++pos;
                    stmt.form = VarForm::Assign;
                    parseVarValue(stmt);
                } else if (isSymbol(";")) {
                    ++pos;
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "变量声明只能写简单变量名");
                    stmt.form = VarForm::DeclSemi;
                } else {
                    // ↑a 型：无分号导出声明
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "变量声明只能写简单变量名");
                    stmt.form = VarForm::DeclSemi;
                }
            }
            out.variables.push_back(std::move(stmt));
            if (inStmtCtx_) appendVarDeclStmt((int)out.variables.size() - 1);
        }

        void Parser::checkNotDoc02Reserved(const std::string& name, const Location& at, const char* what) const {
            if (isDoc02ReservedName(name)) fail(at, name + " 不能用作" + what);
        }

        void Parser::appendVarDeclStmt(int varIndex) {
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = out.variables[(size_t)varIndex].location;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = varIndex;
            out.stmts.push_back(std::move(st));
        }

        std::pair<size_t, bool> Parser::scanHeaderSep() const {
            int depth = 0;
            for (size_t i = pos; tokAt(i).kind != Token::End; ++i) {
                const Token& t = tokAt(i);
                if (t.kind != Token::Symbol) continue;
                if (t.text == "(" || t.text == "[") ++depth;
                else if (t.text == "{") { if (depth == 0) return {i, false}; ++depth; }
                else if (t.text == ")" || t.text == "]" || t.text == "}") { if (depth == 0) return {i, false}; --depth; }
                else if (t.text == ";" && depth == 0) return {i, true};
            }
            return {npos, false};
        }

        void Parser::parseOneStmt(const StmtCtx& cx) {
            if (isSymbol(";") || isSymbol(",")) { ++pos; return; }
            if (isSymbol("↓")) { ++pos; switchFall_ = true; return; }
            if (stmtFunc_ >= 0 && isSymbol("↑")) {
                // 函数体内单独一行 ↑（后无同行名字）= 按函数头输出直接返回（早退）；
                // ↑名 同行仍是导出变量声明，段落顶层单独 ↑ 仍是导出开关（走主循环），互不冲突
                const Token& nx = peek(1);
                if (nx.kind == Token::End || nx.line != peek().line || nx.text == "}" || isSymbol(";", 1)) {
                    const Location at2 = locOf(peek());
                    ++pos;
                    mkStmt(StmtKind::ReturnStmt, at2, -1);
                    return;
                }
            }
            const Location at = locOf(peek());
            if (isWord("delete") && peek(1).kind == Token::Word && peek(1).line == peek().line) {
                // delete 名：释放该变量堆指针并置 none（登记保留，再赋值重新分配；未声明变量无事发生）
                // 目标存为 Name 表达式，绑定解析与代码生成复用普通名字通道（局格/全局格）
                ++pos;
                Expr ne; ne.kind = ExprKind::Name; ne.location = locOf(peek());
                ne.parts = {std::string(take().text)};
                const int ni = mkExpr(std::move(ne));
                mkStmt(StmtKind::DeleteStmt, at, ni);
                out.stmts.back().deleteName = out.exprs[(size_t)ni].parts[0];
                return;
            }
            if (isWord("print")) {
                ++pos;
                const int e = parseExpression(ExprOpts{});
                mkStmt(StmtKind::PrintStmt, at, e);
                return;
            }
            if (isWord("if")) { parseIfStmt(); return; }
            if (isWord("while")) { parseWhileStmt(); return; }
            if (isWord("forever") && isSymbol("{", 1)) { parseForeverStmt(); return; }
            if (isWord("switch")) { parseSwitchStmt(); return; }
            if (functionDefStartV2()) {
                if (!cx.allowDef) fail(at, "if/while 块里不能定义函数");
                parseFunctionDef();
                return;
            }
            if (importStartAt(0)) { parseImport(stmtFunc_); return; }
            if (isWord("unique")) { parseUniqueStmt(); return; }
            if (isWord("unsafe")) { parseUnsafeStmt(); return; }
            if (isWord("weak")) { parseWeakStmt(); return; }
            if (isSymbol("*")) { parseStarStmt(); return; }
            if (isSymbol("{")) {
                // 裸块语句：块内语句按当前上下文展开（归属同外层）
                ++pos;
                parseStmtList(StmtCtx{cx.allowDef, cx.initMode, false});
                expectSymbol("}");
                return;
            }
            if (varPatternAt(0)) { parseVarStmt(stmtFunc_, false); return; }
            parseBareExprStmt(cx.initMode);
        }

        void Parser::parseInitStmtList() {
            while (true) {
                while (isSymbol(",")) ++pos;
                if (isSymbol(";") || isSymbol("{") || peek().kind == Token::End) return;
                parseOneStmt(StmtCtx{false, true, false});
            }
        }

    }  // namespace detail
}  // namespace rp::modules
