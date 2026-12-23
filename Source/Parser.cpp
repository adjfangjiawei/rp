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

        constexpr OperatorInfo operators[] = {
            {"==", BinaryOp::Equal, 1},     {"!=", BinaryOp::NotEqual, 1}, {"<", BinaryOp::Less, 2},
            {"<=", BinaryOp::LessEqual, 2}, {">", BinaryOp::Greater, 2},   {">=", BinaryOp::GreaterEqual, 2},
            {"+", BinaryOp::Add, 3}, {"-", BinaryOp::Sub, 3}, {"*", BinaryOp::Mul, 4},
            {"/", BinaryOp::Div, 4},        {"//", BinaryOp::IntDiv, 4},   {"%", BinaryOp::Mod, 4},
        };

        const OperatorInfo* findOperator(const Token& token) {
            for (const OperatorInfo& info : operators) {
                if (token.is(info.symbol)) return &info;
            }
            return nullptr;
        }

        bool isArrow(const Token& token) { return token.is("↑") || token.is("↓"); }

        bool isVariable(const Token& token) {
            if (token.kind != TokenKind::Word) return false;
            for (const char* reserved : {"print", "json", "while", "bind", "true", "false", "null", "none"}) {
                if (token.text == reserved) return false;
            }
            return true;
        }

        template <typename Node>
        ExprPtr makeExpr(Location location, Node node) {
            return std::make_unique<Expr>(Expr{location, std::move(node)});
        }

        constexpr size_t maxNameSize = 10000;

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
                    if (accept(";") || accept(",")) continue;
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

                if (std::optional<PowerName> power = powerName()) {
                    Path target{std::move(power->name), {}, peek().location};
                    index += power->length;
                    return parseAssignment(std::move(target), power->superscript);
                }
                const Token& after = peek(pathLength());
                if (after.is("=")) return parseAssignment(parsePath(), false);
                if (after.isWord("bind")) {
                    Path target = parsePath();
                    next();
                    return {BindStmt{std::move(target), parseBindSource()}};
                }

                ExprPtr value = parseExpression();
                // 只写一个变量没有任何作用，多半是写漏了
                if (std::holds_alternative<Path>(value->node)) fail("此处应为 '='、'↑'、'↓' 或其他运算符");
                return {ExprStmt{std::move(value)}};
            }

            Stmt parseAssignment(Path target, bool superscript) {
                Token equals = next();
                ExprPtr value;
                bool reset = peek().location.line != equals.location.line || peek().kind == TokenKind::End ||
                             peek().is(";") || peek().is(",") || peek().is("}") || peek().is(":") ||
                             peek().isWord("print") || peek().isWord("json") || peek().isWord("while");
                if (!reset) value = parseExpression();
                bool toValue = !target.segments.empty() && accept(":");
                return {AssignStmt{std::move(target), std::move(value), toValue, superscript}};
            }

            struct PowerName {
                std::string name;
                size_t length;     // 占用的 token 数，不含 '='
                bool superscript;  // 名字中含有上标
            };

            // 赋值左侧的 ↑ 组成名字而不是运算，各部分必须紧挨着，否则 "b↑ a=1" 无法写成两条语句：
            //   a↑=、a↑5=  => 再重复1次、5次，即 aa、aaaaaa
            //   a↑b=       => b 是上标，"a↑b" 整体是一个名字
            std::optional<PowerName> powerName() const {
                if (!isVariable(peek())) return std::nullopt;
                std::string prefix;
                std::string unit = peek().text;  // 每次重复的单词
                std::string base = unit;
                std::string error;
                size_t length = 1;
                while (peek(length).is("↑") && !peek(length).spaced) {
                    const Token& after = peek(++length);
                    if (!after.spaced && isVariable(after)) {
                        prefix += base + "↑";
                        unit = base = after.text;
                        ++length;
                        continue;
                    }
                    size_t count = 1;
                    if (!after.spaced && after.kind == TokenKind::Number) {
                        const char* end = after.text.data() + after.text.size();
                        auto result = std::from_chars(after.text.data(), end, count);
                        if (result.ec != std::errc{} || result.ptr != end) count = maxNameSize;
                        ++length;
                    }
                    if (count >= maxNameSize || base.size() + unit.size() * count > maxNameSize) {
                        error = "变量名的重复次数必须是整数，且名字不能过长";
                        count = 0;
                    }
                    for (size_t i = 0; i < count; ++i) base += unit;
                }
                if (length == 1 || !peek(length).is("=")) return std::nullopt;
                if (!error.empty()) fail(error);
                return PowerName{prefix + base, length, !prefix.empty()};
            }

            ExprPtr parseBindSource() {
                if (isVariable(peek())) return makeExpr(peek().location, parsePath());
                if (!peek().is("{") && !peek().is("[")) fail("bind 后应为变量、数组或对象");
                return parsePrimary();
            }

            // 数组元素或对象的值
            ExprPtr parseItem() {
                if (!peek().isWord("bind")) return parseExpression();
                Location location = next().location;
                return makeExpr(location, BindExpr{parseBindSource()});
            }

            // 从当前变量开始的路径占用的 token 数
            size_t pathLength() const {
                size_t length = 1;
                while (true) {
                    if (peek(length).is(".")) {
                        length += peek(length + 1).is("-") ? 3 : 2;
                    } else if (peek(length).is("[")) {
                        int open = 0;
                        do {
                            if (peek(length).kind == TokenKind::End) return length;
                            if (peek(length).is("[")) ++open;
                            if (peek(length).is("]")) --open;
                            ++length;
                        } while (open > 0);
                    } else {
                        return length;
                    }
                }
            }

            Path parsePath() {
                Path path{peek().text, {}, peek().location};
                next();
                while (true) {
                    if (accept("[")) {
                        path.segments.push_back(parseIndex());
                        continue;
                    }
                    if (!accept(".")) return path;
                    if (accept("-")) {
                        if (peek().kind != TokenKind::Number || peek().text.find_first_of(".eE") != std::string::npos) {
                            fail("'.-' 后应为整数下标");
                        }
                        path.segments.push_back({Segment::Index, "-" + next().text});
                        continue;
                    }
                    Segment::Kind kind = Segment::Word;
                    if (peek().kind == TokenKind::String) {
                        kind = Segment::Quoted;
                    } else if (peek().kind == TokenKind::Number) {
                        kind = Segment::Index;
                    } else if (peek().kind != TokenKind::Word) {
                        fail("'.' 后应为键名或下标");
                    }
                    path.segments.push_back({kind, next().text});
                }
            }

            // '[' 之后的下标，整数字面量直接转为文本
            Segment parseIndex() {
                ExprPtr index = parseExpression();
                expect("]");
                if (auto* literal = std::get_if<LiteralExpr>(&index->node)) {
                    if (auto* number = std::get_if<long long>(&literal->value.data)) {
                        return {Segment::Index, std::to_string(*number)};
                    }
                }
                return {Segment::Index, "", std::move(index)};
            }

            // json a{"k":1}、json a[1,2]，以及用 {} 包住其他任意 JSON 的 json a{[1,2]}
            Stmt parseJson() {
                if (!isVariable(peek())) fail("json 后应为变量名");
                Path target{peek().text, {}, peek().location};
                next();
                if (!peek().is("{") && !peek().is("[")) fail("此处应为 '{' 或 '['");

                bool object = peek(1).is("}") || peek(peek(1).isWord("bind") ? 3 : 2).is(":");
                if (peek().is("[") || object) return {AssignStmt{std::move(target), parsePrimary()}};

                expect("{");
                ExprPtr value = parseExpression();
                expect("}");
                return {AssignStmt{std::move(target), std::move(value)}};
            }

            // 除最后两项外，每一项都以1运算；最后两项结合，除非链以箭头结尾：
            //   a↑b     => a=a+b
            //   a↑b↑    => a=a+1  b=b+1
            //   a↓↑b↑c  => a=a-1  a=a+1  b=b+c
            ExprPtr parseArrowChain() {
                Location start = peek().location;
                ArrowExpr chain;
                std::string name;
                bool compact = true;  // 可以看作 a↑b 这样的整体名字
                while (true) {
                    Path target = parsePath();
                    Location location = peek().location;
                    compact = compact && target.segments.empty() && !peek().spaced;
                    std::vector<BinaryOp> ops;
                    int line = location.line;
                    while (isArrow(peek()) && peek().location.line == line) {
                        ops.push_back(next().is("↑") ? BinaryOp::Add : BinaryOp::Sub);
                    }
                    compact = compact && ops.size() == 1 && ops[0] == BinaryOp::Add && !peek().spaced;
                    if (compact) name += target.name + "↑";

                    // 链不跨行；"b↑ a=1" 中的 a 是下一条语句的开头
                    bool sameLine = peek().location.line == line;
                    bool path = sameLine && isVariable(peek()) && !(peek().spaced && powerName());
                    const Token& after = peek(path ? pathLength() : 1);
                    if (path && isArrow(after)) {
                        chain.steps.push_back({std::move(target), std::move(ops), nullptr, location});
                        continue;
                    }

                    ExprPtr amount;
                    if ((path && !after.is("=") && !after.isWord("bind")) ||
                        (sameLine && (peek().kind == TokenKind::Number || peek().is("(")))) {
                        amount = parsePrimary();
                        if (isArrow(peek())) fail("'↑'、'↓' 的左侧必须是变量");
                        auto* last = std::get_if<Path>(&amount->node);
                        if (compact && path && last->segments.empty()) {
                            chain.superscript = Path{name + last->name, {}, start};
                        }
                    }
                    chain.steps.push_back({std::move(target), std::move(ops), std::move(amount), location});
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
                    BinaryOp op = info->op;
                    // a/↑b：↑ 把 '/' 再重复一次，即 a//b
                    if (op == BinaryOp::Div && accept("↑")) op = BinaryOp::IntDiv;
                    ExprPtr rhs = parseBinary(info->precedence + 1);
                    lhs = makeExpr(location, BinaryExpr{op, std::move(lhs), std::move(rhs)});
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
                    if (isArrow(peek(pathLength()))) return parseArrowChain();
                    return makeExpr(token.location, parsePath());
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
                if (token.isWord("none")) literal = Value{None{}};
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
                        array.items.push_back(parseItem());
                    } while (accept(","));
                    expect("]");
                }
                return makeExpr(start, std::move(array));
            }

            ExprPtr parseObject() {
                Location start = next().location;
                ObjectExpr object;
                if (!accept("}")) {
                    do {
                        bool bound = peek().isWord("bind") && peek(1).kind == TokenKind::Word;
                        if (bound) next();
                        bool quoted = peek().kind == TokenKind::String;
                        if (!quoted && !isVariable(peek())) {
                            fail(peek().kind == TokenKind::Word ? "保留字作键名时必须加引号" : "此处应为键名");
                        }
                        const Token& key = next();
                        expect(":");
                        object.entries.push_back({key.text, quoted, bound, key.location, parseItem()});
                    } while (accept(","));
                    expect("}");
                }
                return makeExpr(start, std::move(object));
            }
        };

    }  // namespace

    Program parse(const std::string& source) { return Parser(source).run(); }

}  // namespace rp
