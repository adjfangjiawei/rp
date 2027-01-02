#include "ParserInternal.h"

// Parser 方法定义：控制与特殊语句形态（if/while/forever/switch/unique/unsafe/weak/star 与裸赋值）（类声明在 ParserInternal.h；自 ParserStmt.cpp 拆出）。

namespace rp::modules {
    namespace detail {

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
