#include "ParserInternal.h"

// Parser 方法定义：主表达式核心与后缀链（类声明在 ParserInternal.h；自 ParserExpr.cpp 拆出）。

namespace rp::modules {
    namespace detail {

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

    }  // namespace detail
}  // namespace rp::modules
