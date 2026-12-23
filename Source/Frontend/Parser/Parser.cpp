#include "Frontend/Parser/Parser.h"

#include <charconv>
#include <utility>

namespace rp {
    namespace frontend {

        namespace {

            // 遇到第一个语法错误即中止解析；错误信息已提交给诊断引擎
            struct ParseAborted {};

            struct OperatorInfo {
                BinaryOp op;
                int precedence;
            };

            std::optional<OperatorInfo> binaryOperator(TokenKind kind) {
                switch (kind) {
                    case TokenKind::EqualEqual:
                        return OperatorInfo{BinaryOp::Equal, 1};
                    case TokenKind::ExclaimEqual:
                        return OperatorInfo{BinaryOp::NotEqual, 1};
                    case TokenKind::Less:
                        return OperatorInfo{BinaryOp::Less, 2};
                    case TokenKind::LessEqual:
                        return OperatorInfo{BinaryOp::LessEqual, 2};
                    case TokenKind::Greater:
                        return OperatorInfo{BinaryOp::Greater, 2};
                    case TokenKind::GreaterEqual:
                        return OperatorInfo{BinaryOp::GreaterEqual, 2};
                    case TokenKind::Plus:
                        return OperatorInfo{BinaryOp::Add, 3};
                    case TokenKind::Minus:
                        return OperatorInfo{BinaryOp::Sub, 3};
                    case TokenKind::Star:
                        return OperatorInfo{BinaryOp::Mul, 4};
                    case TokenKind::Slash:
                        return OperatorInfo{BinaryOp::Div, 4};
                    case TokenKind::Percent:
                        return OperatorInfo{BinaryOp::Mod, 4};
                    default:
                        return std::nullopt;
                }
            }

            bool isPrint(const Token& token) {
                return token.getKind() == TokenKind::Identifier && token.getText() == "print";
            }

            bool isVariable(const Token& token) {
                return token.getKind() == TokenKind::Identifier && !isPrint(token);
            }

            template <typename Node>
            ExprPtr makeExpr(const SourceLocation& location, Node node) {
                return std::make_unique<Expr>(Expr{location, std::move(node)});
            }

        }  // namespace

        Parser::Parser(const std::string& source, const std::string& filename, std::shared_ptr<DiagnosticEngine> diag)
            : lexer(diag), diagnostics(std::move(diag)) {
            lexer.setSource(source.data(), source.size(), filename);
        }

        std::optional<Program> Parser::parse() {
            try {
                Program program = parseStatements(false);
                // 词法错误不一定会产生 Invalid token，因此以诊断结果为准
                if (diagnostics->hasErrors()) {
                    return std::nullopt;
                }
                return program;
            } catch (const ParseAborted&) {
                return std::nullopt;
            }
        }

        Program Parser::parseStatements(bool insideBlock) {
            Program statements;
            while (true) {
                Token token = lexer.peekToken();
                if (token.getKind() == TokenKind::EndOfFile || (insideBlock && token.getKind() == TokenKind::RBrace)) {
                    return statements;
                }
                parseStatement(statements);
            }
        }

        void Parser::parseStatement(Program& out) {
            Token token = lexer.nextToken();

            if (token.getKind() == TokenKind::Semicolon) {
                return;
            }

            if (isPrint(token)) {
                out.push_back({PrintStmt{parseExpression()}});
                return;
            }

            if (token.getKind() == TokenKind::Keyword_While) {
                ExprPtr condition = parseExpression();
                out.push_back({WhileStmt{std::move(condition), parseBlock()}});
                return;
            }

            if (isVariable(token)) {
                Token next = lexer.peekToken();
                if (next.getKind() == TokenKind::Equal) {
                    lexer.nextToken();
                    out.push_back({AssignStmt{std::string(token.getText()), parseExpression()}});
                    return;
                }
                if (next.getKind() == TokenKind::ArrowUp) {
                    parseArrowChain(token, out);
                    return;
                }
                fail(next, "变量 '" + std::string(token.getText()) + "' 后应为 '=' 或 '↑'");
            }

            fail(token, "此处应为语句");
        }

        // 除最后两项外，每一项都是自增；最后两项之间的 ↑ 是累加，除非链以 ↑ 结尾：
        //   a↑      => a=a+1
        //   a↑b     => a=a+b
        //   a↑b↑    => a=a+1  b=b+1
        //   a↑b↑c   => a=a+1  b=b+c
        void Parser::parseArrowChain(const Token& first, Program& out) {
            Token target = first;
            while (lexer.peekToken().getKind() == TokenKind::ArrowUp) {
                Token arrow = lexer.nextToken();
                SourceLocation location = locationOf(arrow);
                std::string name(target.getText());

                ExprPtr amount;
                bool finished = true;
                if (!continuesArrowChain(arrow)) {
                    amount = makeExpr(location, NumberExpr{1});
                } else {
                    Token operand = lexer.nextToken();
                    bool followedByArrow = lexer.peekToken().getKind() == TokenKind::ArrowUp;
                    if (operand.getKind() == TokenKind::NumberLiteral) {
                        if (followedByArrow) {
                            fail(operand, "整数不能自增，'↑' 的左侧必须是变量");
                        }
                        amount = parseNumber(operand);
                    } else if (followedByArrow) {
                        amount = makeExpr(location, NumberExpr{1});
                        target = operand;
                        finished = false;
                    } else {
                        amount = makeExpr(locationOf(operand), VariableExpr{std::string(operand.getText())});
                    }
                }

                ExprPtr current = makeExpr(location, VariableExpr{name});
                ExprPtr sum = makeExpr(location, BinaryExpr{BinaryOp::Add, std::move(current), std::move(amount)});
                out.push_back({AssignStmt{std::move(name), std::move(sum)}});

                if (finished) {
                    return;
                }
            }
        }

        // ↑ 之后同一行上的变量或整数属于同一条链；"b↑ a=1" 中的 a 则是下一条语句的开头
        bool Parser::continuesArrowChain(const Token& arrow) {
            Token next = lexer.peekToken();
            if (next.getLine() != arrow.getLine()) {
                return false;
            }
            if (next.getKind() == TokenKind::NumberLiteral) {
                return true;
            }
            return isVariable(next) && lexer.peekToken(2).getKind() != TokenKind::Equal;
        }

        Program Parser::parseBlock() {
            expect(TokenKind::LBrace, "'{'");
            Program body = parseStatements(true);
            expect(TokenKind::RBrace, "'}'");
            return body;
        }

        ExprPtr Parser::parseExpression() { return parseBinary(1); }

        ExprPtr Parser::parseBinary(int minPrecedence) {
            ExprPtr lhs = parseUnary();
            while (true) {
                auto info = binaryOperator(lexer.peekToken().getKind());
                if (!info || info->precedence < minPrecedence) {
                    return lhs;
                }
                SourceLocation location = locationOf(lexer.nextToken());
                ExprPtr rhs = parseBinary(info->precedence + 1);
                lhs = makeExpr(location, BinaryExpr{info->op, std::move(lhs), std::move(rhs)});
            }
        }

        ExprPtr Parser::parseUnary() {
            if (lexer.peekToken().getKind() == TokenKind::Minus) {
                SourceLocation location = locationOf(lexer.nextToken());
                return makeExpr(location, NegateExpr{parseUnary()});
            }
            return parsePrimary();
        }

        ExprPtr Parser::parsePrimary() {
            Token token = lexer.nextToken();
            if (token.getKind() == TokenKind::NumberLiteral) {
                return parseNumber(token);
            }
            if (isVariable(token)) {
                return makeExpr(locationOf(token), VariableExpr{std::string(token.getText())});
            }
            if (token.getKind() == TokenKind::LParen) {
                ExprPtr inner = parseExpression();
                expect(TokenKind::RParen, "')'");
                return inner;
            }
            fail(token, "此处应为表达式");
        }

        // 目前只支持十进制整数。直接解析原文，因为词法器用 double 保存数值，且不区分整数与浮点数
        ExprPtr Parser::parseNumber(const Token& token) {
            std::string_view text = token.getText();
            long long value = 0;
            auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            bool leadingZero = text.size() > 1 && text.front() == '0';
            if (error != std::errc{} || end != text.data() + text.size() || leadingZero) {
                fail(token, "目前只支持十进制整数，无法识别 '" + std::string(text) + "'");
            }
            return makeExpr(locationOf(token), NumberExpr{value});
        }

        Token Parser::expect(TokenKind kind, const std::string& what) {
            Token token = lexer.nextToken();
            if (token.getKind() != kind) {
                fail(token, "此处应为 " + what);
            }
            return token;
        }

        SourceLocation Parser::locationOf(const Token& token) const {
            return {token.getFilename(), token.getLine(), token.getColumn()};
        }

        void Parser::fail(const Token& token, const std::string& message) {
            // Invalid token 已由词法器报告过，不再重复
            if (token.getKind() != TokenKind::Invalid || !diagnostics->hasErrors()) {
                lexer.reportError(message, token.getLine(), token.getColumn());
            }
            throw ParseAborted{};
        }

    }  // namespace frontend
}  // namespace rp
