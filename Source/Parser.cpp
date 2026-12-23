#include "Parser.h"

#include <algorithm>
#include <charconv>
#include <optional>

#include "Lexer.h"

namespace rp {

    namespace {

        struct OperatorInfo {
            const char* symbol;
            BinaryOp op;
            int precedence;
        };

        constexpr int additive = 3;

        constexpr OperatorInfo operators[] = {
            {"==", BinaryOp::Equal, 1},     {"!=", BinaryOp::NotEqual, 1}, {"<", BinaryOp::Less, 2},
            {"<=", BinaryOp::LessEqual, 2}, {">", BinaryOp::Greater, 2},   {">=", BinaryOp::GreaterEqual, 2},
            {"+", BinaryOp::Add, additive}, {"-", BinaryOp::Sub, additive}, {"*", BinaryOp::Mul, 4},
            {"/", BinaryOp::Div, 4},        {"%", BinaryOp::Mod, 4},
        };

        const OperatorInfo* findOperator(const Token& token) {
            for (const OperatorInfo& info : operators) {
                if (token.is(info.symbol)) return &info;
            }
            return nullptr;
        }

        bool isVariable(const Token& token) {
            if (token.kind != TokenKind::Word) return false;
            for (const char* reserved : {"print", "json", "while", "true", "false", "null"}) {
                if (token.text == reserved) return false;
            }
            return true;
        }

        template <typename Node>
        ExprPtr makeExpr(Location location, Node node) {
            return std::make_unique<Expr>(Expr{location, std::move(node)});
        }

        class Parser {
          public:
            explicit Parser(const std::string& source) : tokens(tokenize(source)) {}

            Program run() {
                Program program = parseStatements();
                if (peek().kind != TokenKind::End) fail("多余的 '}'");
                return program;
            }

          private:
            struct DepthGuard {
                int& depth;

                explicit DepthGuard(Parser& parser) : depth(parser.depth) {
                    if (depth >= maxDepth) parser.fail("嵌套过深");
                    ++depth;
                }
                ~DepthGuard() { --depth; }
            };

            std::vector<Token> tokens;
            size_t index = 0;
            int depth = 0;

            const Token& peek(size_t offset = 0) const { return tokens[std::min(index + offset, tokens.size() - 1)]; }

            const Token& next() {
                const Token& token = peek();
                if (index + 1 < tokens.size()) ++index;
                return token;
            }

            bool accept(const char* symbol) {
                if (!peek().is(symbol)) return false;
                next();
                return true;
            }

            void expect(const char* symbol) {
                if (!accept(symbol)) fail(std::string("此处应为 '") + symbol + "'");
            }

            [[noreturn]] void fail(const std::string& message) const { throw Error(peek().location, message); }

            // 解析到 '}' 或文件结尾为止
            Program parseStatements() {
                Program statements;
                while (true) {
                    if (accept(";")) continue;
                    if (peek().kind == TokenKind::End || peek().is("}")) return statements;
                    statements.push_back(parseStatement());
                }
            }

            Stmt parseStatement() {
                if (peek().isWord("print")) {
                    next();
                    return {PrintStmt{parseExpression()}};
                }
                if (peek().isWord("json")) {
                    next();
                    return parseJson();
                }
                if (peek().isWord("while")) {
                    next();
                    DepthGuard guard(*this);
                    ExprPtr condition = parseExpression();
                    expect("{");
                    Program body = parseStatements();
                    expect("}");
                    return {WhileStmt{std::move(condition), std::move(body)}};
                }
                if (!isVariable(peek())) fail("此处应为语句");

                if (peek(1).is("↑")) return {ArrowStmt{parseArrowChain()}};

                std::string name = peek().text;
                // a+x 单独成句时把结果存回 a
                if (peek(1).is("+")) return {AssignStmt{std::move(name), parseBinary(additive)}};

                next();
                if (!accept("=")) fail("变量 '" + name + "' 后应为 '='、'↑' 或 '+'");
                return {AssignStmt{std::move(name), parseExpression()}};
            }

            // json a{"k":1}、json a[1,2]，以及用 {} 包住其他任意 JSON 的 json a{[1,2]}
            Stmt parseJson() {
                if (!isVariable(peek())) fail("json 后应为变量名");
                std::string name = next().text;
                if (!peek().is("{") && !peek().is("[")) fail("此处应为 '{' 或 '['");

                bool object = peek(1).is("}") || peek(2).is(":");
                if (peek().is("[") || object) return {AssignStmt{std::move(name), parsePrimary()}};

                expect("{");
                ExprPtr value = parseExpression();
                expect("}");
                return {AssignStmt{std::move(name), std::move(value)}};
            }

            // 除最后两项外，每一项都自增；最后两项之间是累加，除非链以 ↑ 结尾：
            //   a↑b     => a=a+b
            //   a↑b↑    => a=a+1  b=b+1
            //   a↑b↑c   => a=a+1  b=b+c
            ExprPtr parseArrowChain() {
                Location start = peek().location;
                ArrowExpr chain;
                while (true) {
                    std::string name = next().text;
                    Token arrow = next();
                    const Token& operand = peek();

                    // 链不跨行；"b↑ a=1" 中的 a 是下一条语句的开头
                    bool sameLine = operand.location.line == arrow.location.line;
                    if (sameLine && isVariable(operand) && peek(1).is("↑")) {
                        chain.steps.push_back({std::move(name), nullptr, arrow.location});
                        continue;
                    }

                    ExprPtr amount;
                    if (sameLine && ((isVariable(operand) && !peek(1).is("=")) || operand.kind == TokenKind::Number ||
                                     operand.is("("))) {
                        amount = parsePrimary();
                        if (peek().is("↑")) fail("'↑' 的左侧必须是变量");
                    }
                    chain.steps.push_back({std::move(name), std::move(amount), arrow.location});
                    return makeExpr(start, std::move(chain));
                }
            }

            ExprPtr parseExpression() { return parseBinary(1); }

            ExprPtr parseBinary(int minPrecedence) {
                ExprPtr lhs = parseUnary();
                while (true) {
                    const OperatorInfo* info = findOperator(peek());
                    if (!info || info->precedence < minPrecedence) return lhs;
                    Location location = next().location;
                    ExprPtr rhs = parseBinary(info->precedence + 1);
                    lhs = makeExpr(location, BinaryExpr{info->op, std::move(lhs), std::move(rhs)});
                }
            }

            ExprPtr parseUnary() {
                if (!peek().is("-")) return parsePrimary();
                DepthGuard guard(*this);
                Location location = next().location;
                // 负数直接解析，否则无法表示最小的64位整数
                if (peek().kind == TokenKind::Number) return parseNumber("-");
                return makeExpr(location, NegateExpr{parseUnary()});
            }

            ExprPtr parsePrimary() {
                DepthGuard guard(*this);
                const Token& token = peek();
                if (token.kind == TokenKind::Number) return parseNumber("");
                if (isVariable(token)) {
                    if (peek(1).is("↑")) return parseArrowChain();
                    next();
                    return makeExpr(token.location, VariableExpr{token.text});
                }
                if (token.is("{")) return parseObject();
                if (token.is("[")) return parseArray();
                if (accept("(")) {
                    ExprPtr inner = parseExpression();
                    expect(")");
                    return inner;
                }

                std::optional<Value> literal;
                if (token.kind == TokenKind::String) literal = Value{token.text};
                if (token.isWord("true")) literal = Value{true};
                if (token.isWord("false")) literal = Value{false};
                if (token.isWord("null")) literal = Value{nullptr};
                if (!literal) fail("此处应为表达式");
                next();
                return makeExpr(token.location, LiteralExpr{std::move(*literal)});
            }

            ExprPtr parseNumber(const std::string& sign) {
                const Token& token = next();
                std::string text = sign + token.text;
                const char* end = text.data() + text.size();
                if (text.find_first_of(".eE") == std::string::npos) {
                    long long value = 0;
                    if (std::from_chars(text.data(), end, value).ec != std::errc{}) {
                        throw Error(token.location, "整数超出64位范围");
                    }
                    return makeExpr(token.location, LiteralExpr{Value{value}});
                }
                double value = 0;
                if (std::from_chars(text.data(), end, value).ec != std::errc{}) {
                    throw Error(token.location, "浮点数超出范围");
                }
                return makeExpr(token.location, LiteralExpr{Value{value}});
            }

            ExprPtr parseArray() {
                Location start = next().location;
                ArrayExpr array;
                if (!accept("]")) {
                    do {
                        array.items.push_back(parseExpression());
                    } while (accept(","));
                    expect("]");
                }
                return makeExpr(start, std::move(array));
            }

            // 键可以不加引号，此时键就是这个单词本身，而不是同名变量的值
            ExprPtr parseObject() {
                Location start = next().location;
                ObjectExpr object;
                if (!accept("}")) {
                    do {
                        if (peek().kind != TokenKind::String && peek().kind != TokenKind::Word) fail("此处应为键名");
                        std::string key = next().text;
                        expect(":");
                        object.members.emplace_back(std::move(key), parseExpression());
                    } while (accept(","));
                    expect("}");
                }
                return makeExpr(start, std::move(object));
            }
        };

    }  // namespace

    Program parse(const std::string& source) { return Parser(source).run(); }

}  // namespace rp
