#include "ParserInternal.h"

// Parser 方法定义：语句解析（类声明在 ParserInternal.h）。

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

        void Parser::parseIfStmt() {
            const Location at = locOf(peek());
            ++pos;  // if
            const int si = pushStmtPlaceholder(StmtKind::IfStmt, at);
            parseIfHead(si);
            parseElseRest(si);
        }

        void Parser::parseIfHead(int si) {
            const auto [sepPos, hasSemi] = scanHeaderSep();
            (void)sepPos;
            int initB = -1, initE = -1;
            if (hasSemi) {
                initB = (int)out.stmts.size();
                parseInitStmtList();
                initE = (int)out.stmts.size();
                expectSymbol(";");
            }
            const int cond = parseExpression(ExprOpts{true, true});
            // 条件后的杂散记号不解析：跳到块首 '{' 或块尾 '}' 为止
            while (!isSymbol("{") && !isSymbol("}") && peek().kind != Token::End) ++pos;
            const int thenB = (int)out.stmts.size();
            if (isSymbol("{")) {
                ++pos;
                parseStmtList(StmtCtx{});
                expectSymbol("}");
            } else if (isSymbol("}")) {
                // 无块体：空体，} 留给外层块作块尾，不消费
            } else {
                expectSymbol("{");  // EOF：保持原错误
            }
            const int thenE = (int)out.stmts.size();
            Stmt& st = out.stmts[(size_t)si];
            st.initBegin = initB; st.initEnd = initE; st.cond = cond; st.thenBegin = thenB; st.thenEnd = thenE;
        }

        void Parser::parseElseRest(int si) {
            if (!isWord("else")) return;
            const Location at = locOf(peek());
            ++pos;
            if (isWord("if")) {
                ++pos;
                const int ni = pushStmtPlaceholder(StmtKind::IfStmt, at);
                out.stmts[(size_t)si].elseBegin = ni;
                out.stmts[(size_t)si].elseEnd = ni + 1;
                parseIfHead(ni);
                parseElseRest(ni);
                return;
            }
            if (isSymbol("{")) {
                ++pos;
                const int B = (int)out.stmts.size();
                parseStmtList(StmtCtx{});
                const int E = (int)out.stmts.size();
                expectSymbol("}");
                out.stmts[(size_t)si].elseBegin = B;
                out.stmts[(size_t)si].elseEnd = E;
                return;
            }
            const int ni = pushStmtPlaceholder(StmtKind::IfStmt, at);
            out.stmts[(size_t)si].elseBegin = ni;
            out.stmts[(size_t)si].elseEnd = ni + 1;
            parseIfHead(ni);
            parseElseRest(ni);
        }

        void Parser::parseWhileStmt() {
            const Location at = locOf(peek());
            ++pos;  // while
            const int si = pushStmtPlaceholder(StmtKind::WhileStmt, at);
            if (isSymbol("{")) {
                // while{} 循环一次：省略条件（cond=-1 且无范围变量，见 ExprModel::stmtIsOnce）
                ++pos;  // {
                const int thenB = (int)out.stmts.size();
                parseStmtList(StmtCtx{});
                const int thenE = (int)out.stmts.size();
                expectSymbol("}");
                Stmt& st = out.stmts[(size_t)si];
                st.thenBegin = thenB; st.thenEnd = thenE;
                return;
            }
            const auto [sepPos, hasSemi] = scanHeaderSep();
            (void)sepPos;
            int initB = -1, initE = -1;
            if (hasSemi) {
                initB = (int)out.stmts.size();
                parseInitStmtList();
                initE = (int)out.stmts.size();
                expectSymbol(";");
            }
            std::string rangeVar;
            int rangeVarExpr = -1;
            if (peek().kind == Token::Word && isSymbol(":", 1) && !isSymbol("=", 2)) {
                rangeVar = std::string(take().text);
                checkNotDoc02Reserved(rangeVar, at, "变量名");
                ++pos;  // :
                Expr ne; ne.kind = ExprKind::Name; ne.location = at; ne.parts = {rangeVar};
                rangeVarExpr = mkExpr(std::move(ne));
            }
            ExprOpts whOpts; whOpts.condArrows = false; whOpts.rangeArrows = true;
            const int first = parseExpression(whOpts);
            int cond = first;
            std::vector<int> ends;
            std::vector<char> dirs;
            if (isSymbol("→") || isSymbol("←")) {
                cond = -1;
                ends.push_back(first);
                while (isSymbol("→") || isSymbol("←")) {
                    dirs.push_back(isSymbol("→") ? 'R' : 'L');
                    ++pos;
                    ends.push_back(parseExpression(whOpts));
                }
            } else if (!rangeVar.empty()) {
                fail(at, "范围循环应写成 名字:端点→端点");
            }
            expectSymbol("{");
            const int thenB = (int)out.stmts.size();
            parseStmtList(StmtCtx{});
            const int thenE = (int)out.stmts.size();
            expectSymbol("}");
            Stmt& st = out.stmts[(size_t)si];
            st.initBegin = initB; st.initEnd = initE; st.cond = cond;
            st.rangeVar = rangeVar; st.rangeVarExpr = rangeVarExpr;
            st.rangeEnds = std::move(ends); st.rangeDirs = std::move(dirs);
            st.thenBegin = thenB; st.thenEnd = thenE;
        }

        void Parser::parseForeverStmt() {
            const Location at = locOf(peek());
            ++pos;  // forever
            const int si = pushStmtPlaceholder(StmtKind::WhileStmt, at);
            expectSymbol("{");
            const int thenB = (int)out.stmts.size();
            parseStmtList(StmtCtx{});
            const int thenE = (int)out.stmts.size();
            expectSymbol("}");
            BasicValue bv;
            bv.kind = BasicKind::Bool;
            bv.type = "bool";
            bv.boolValue = true;
            const int cond = mkLiteral(bv, at);  // forever = 条件恒真的 while（无 break，仅函数内 ↑ 返回可出）
            Stmt& st = out.stmts[(size_t)si];
            st.cond = cond;
            st.thenBegin = thenB; st.thenEnd = thenE;
        }

        void Parser::parseSwitchStmt() {
            const Location at = locOf(peek());
            ++pos;  // switch
            const int si = pushStmtPlaceholder(StmtKind::SwitchStmt, at);
            const int operand = parseExpression(ExprOpts{});
            expectSymbol("{");
            std::vector<SwitchCase> cases;
            while (true) {
                while (isSymbol(";") || isSymbol(",")) ++pos;
                if (peek().kind == Token::End) fail(locOf(peek()), "应为 '}'");
                if (isSymbol("}")) break;
                if (!isWord("case")) fail(locOf(peek()), "switch 块里应为 case");
                ++pos;
                SwitchCase sc;
                sc.exprs.push_back(parseAndLevel(ExprOpts{}));
                while (isSymbol("|")) {
                    pos += isSymbol("|", 1) ? 2 : 1;
                    sc.exprs.push_back(parseAndLevel(ExprOpts{}));
                }
                expectSymbol(":");
                switchFall_ = false;
                sc.begin = (int)out.stmts.size();
                parseStmtList(StmtCtx{false, false, true});
                sc.end = (int)out.stmts.size();
                sc.fallthrough = switchFall_;
                switchFall_ = false;
                cases.push_back(std::move(sc));
            }
            expectSymbol("}");
            out.stmts[(size_t)si].expr = operand;
            out.stmts[(size_t)si].cases = std::move(cases);
        }

        void Parser::parseUniqueStmt() {
            const Location at = locOf(peek());
            if (isWord("unsafe", 1)) fail(at, "unique 不能和 unsafe 一起声明");
            if (isWord("weak", 1)) fail(at, "unique 不能和 weak 一起声明");
            ++pos;  // unique
            if (!isSymbol("*")) fail(at, "unique 必须修饰堆变量");
            ++pos;  // *
            if (isSymbol("*")) fail(at, "* 只能写一个");
            if (!isNameAt(0)) fail(locOf(peek()), "unique 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.heap = true;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            stmt.unique = true;
            if (isSymbol(".") || isSymbol("[")) fail(at, "* 只能修饰变量名");
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::UniqueStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }

        void Parser::parseUnsafeStmt() {
            const Location at = locOf(peek());
            if (isWord("unique", 1)) fail(at, "unique 不能和 unsafe 一起声明");
            ++pos;  // unsafe
            if (!isSymbol("*")) fail(at, "unsafe 必须修饰堆变量");
            ++pos;  // *
            if (isSymbol("*")) fail(at, "* 只能写一个");
            if (!isNameAt(0)) fail(locOf(peek()), "unsafe 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.heap = true;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            stmt.unsafe = true;
            if (isSymbol(".") || isSymbol("[")) fail(at, "* 只能修饰变量名");
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }

        void Parser::parseWeakStmt() {
            const Location at = locOf(peek());
            if (isWord("unique", 1)) fail(at, "unique 不能和 weak 一起声明");
            ++pos;  // weak
            if (!isSymbol("*")) fail(at, "weak 必须修饰堆变量");
            ++pos;  // *
            if (isSymbol("*")) fail(at, "* 只能写一个");
            if (!isNameAt(0)) fail(locOf(peek()), "weak 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.heap = true;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            stmt.weak = true;
            if (isSymbol(".") || isSymbol("[")) fail(at, "* 只能修饰变量名");
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);
                // weak 是弱引用：只能指向已有的堆变量，不能用普通值自己建单元（如 weak *p=1）。
                if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() != 1)
                    fail(at, "weak 是弱引用，只能引用已有的堆变量，不能用普通值初始化");
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }

        // 裸 *名[=值|;]：默认（自动管理）堆变量声明。是否堆变量只看左侧 *；shared 是真全局标记，不在此设置。
        void Parser::parseStarStmt() {
            const Location at = locOf(peek());
            ++pos;  // *
            if (isSymbol("*")) fail(at, "* 只能写一个");
            if (!isNameAt(0)) fail(locOf(peek()), "* 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.heap = true;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            if (isSymbol(".") || isSymbol("[")) fail(at, "* 只能修饰变量名");
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);  // new 糖在 parseVarValue 入口统一处理（第 8 篇）
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }

        bool Parser::isLvalueExprIdx(int ei) const {
            const ExprKind k = out.exprs[(size_t)ei].kind;
            return k == ExprKind::Name || k == ExprKind::Index || k == ExprKind::DotIndex;
        }

        int Parser::parseAssignRhs() {
            if (isSymbol(";") || isSymbol("}") || peek().kind == Token::End) return -1;
            if (pos > 0 && peek().line > tokens[pos - 1].line) return -1;
            if (peek().kind == Token::Word && isStmtStarterWord(peek().text)) return -1;
            return parseExpression(ExprOpts{});
        }

        int Parser::tryFormalAssignTarget() {
            if (!isNameAt(0)) return -1;
            const size_t save = pos;
            int node = -1;
            try {
                node = parseFormalNameExpr();
            } catch (...) {
                pos = save;
                return -1;
            }
            if (!(isSymbol("=") && !isSymbol("=", 1))) {
                pos = save;
                return -1;
            }
            return node;
        }

        void Parser::parseBareExprStmt(bool initMode) {
            const Location at = locOf(peek());
            {
                const int target = tryFormalAssignTarget();
                if (target >= 0) {
                    ++pos;  // =
                    const int rhs = parseAssignRhs();
                    Expr e; e.kind = ExprKind::Assign; e.location = at; e.a = target; e.b = rhs;
                    mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(e)));
                    return;
                }
            }
            const int e = parseExpression(ExprOpts{false, false});
            if (initMode && isSymbol("←")) {
                if (!isLvalueExprIdx(e)) fail(at, "赋值目标必须是变量或下标");
                ++pos;
                const int rhs = parseExpression(ExprOpts{});
                Expr ae; ae.kind = ExprKind::Assign; ae.location = at; ae.a = e; ae.b = rhs;
                mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(ae)));
                return;
            }
            if (initMode && isSymbol("→")) {  // a→ 空操作
                ++pos;
                mkStmt(StmtKind::ExprStmt, at, e);
                return;
            }
            if (isWord("bind")) {
                ++pos;
                Stmt bs;
                bs.kind = StmtKind::BindStmt;
                bs.location = at;
                bs.segment = ctxSeg();
                bs.blockId = ctxBlock();
                bs.enclosingFunc = stmtFunc_;
                bs.expr = e;
                if (isWord("variable") && isSymbol("(", 1) && !peek(1).spaced) {
                    const int tgt = parsePrimaryCore(ExprOpts{});
                    const Expr& te = out.exprs[(size_t)tgt];
                    if (te.kind != ExprKind::Name || te.parts.size() != 1) fail(at, "bind 的右边应为变量名");
                    bs.bindName = te.parts[0];
                } else if (peek().kind == Token::Word) {
                    bs.bindName = std::string(take().text);
                    while (isSymbol(".") && peek(1).kind == Token::Word) {
                        ++pos;
                        bs.bindName += ".";
                        bs.bindName += std::string(take().text);
                    }
                } else {
                    fail(locOf(peek()), "bind 的右边应为变量名");
                }
                out.stmts.push_back(std::move(bs));
                return;
            }
            if (isSymbol("=") && !isSymbol("=", 1)) {
                if (!isLvalueExprIdx(e)) fail(at, "赋值目标必须是变量或下标");
                ++pos;
                const int rhs = parseAssignRhs();
                Expr ae; ae.kind = ExprKind::Assign; ae.location = at; ae.a = e; ae.b = rhs;
                mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(ae)));
                return;
            }
            if (isSymbol("→") && isSymbol("@", 1) && !peek().spaced) {
                ++pos;  // →
                expectSymbol("@");
                Stmt ds;
                ds.kind = StmtKind::DestructureStmt;
                ds.location = at;
                ds.segment = ctxSeg();
                ds.blockId = ctxBlock();
                ds.enclosingFunc = stmtFunc_;
                ds.expr = e;
                if (!isSymbol("@")) {
                    while (true) {
                        if (!isNameAt(0)) fail(locOf(peek()), "解构目标应为变量名");
                        Expr ne; ne.kind = ExprKind::Name; ne.location = locOf(peek());
                        ne.parts = {std::string(take().text)};
                        ds.destructureNames.push_back(mkExpr(std::move(ne)));
                        if (!isSymbol(",")) break;
                        ++pos;
                    }
                }
                expectSymbol("@");
                out.stmts.push_back(std::move(ds));
                return;
            }
            mkStmt(StmtKind::ExprStmt, at, e);
        }

    }  // namespace detail
}  // namespace rp::modules
