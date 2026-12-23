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

        bool isFlow(const Token& token) { return token.is("→") || token.is("←"); }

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
        constexpr size_t maxArrows = 100;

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
                if (!isVariable(peek())) {
                    // 5→a 这样的语句以值开头，此外只写一个值没有意义
                    const Token& first = peek();
                    bool value = first.kind == TokenKind::Number || first.kind == TokenKind::String || isFlow(first) || isArrow(first);
                    for (const char* symbol : {"(", "[", "{", "@", "-"}) value = value || first.is(symbol);
                    if (!value) fail("此处应为语句");
                    ExprPtr flow = parseExpression();
                    if (!std::holds_alternative<FlowExpr>(flow->node)) throw Error(first.location, "此处应为语句");
                    return {ExprStmt{std::move(flow)}};
                }

                if (std::optional<Name> name = leftName()) {
                    Path target = parseLeft(*name);
                    if (peek().is("=")) return parseAssignment(std::move(target));
                    next();
                    return {BindStmt{std::move(target), parseBindSource()}};
                }

                ExprPtr value = parseExpression();
                // 只写一个变量没有任何作用，多半是写漏了
                if (std::holds_alternative<Path>(value->node)) fail("此处应为 '='、'↑'、'↓' 或其他运算符");
                return {ExprStmt{std::move(value)}};
            }

            Stmt parseAssignment(Path target) {
                Token equals = next();
                ExprPtr value;
                bool reset = peek().location.line != equals.location.line || peek().kind == TokenKind::End ||
                             peek().is(";") || peek().is(",") || peek().is("}") || peek().is(":") ||
                             peek().isWord("print") || peek().isWord("json") || peek().isWord("while");
                if (!reset) value = parseExpression();
                bool toValue = !target.segments.empty() && accept(":");
                return {AssignStmt{std::move(target), std::move(value), toValue}};
            }

            struct Name {
                std::string text;
                size_t length;  // 占用的 token 数
                std::string error;
            };

            // 语句左侧的 ↑ 组成名字而不是运算，各部分必须紧挨着，否则 "b↑ a=1" 无法写成两条语句：
            //   a↑=、a↑5=      => 再重复1次、5次单词，即 aa、aaaaaa
            //   a↑b=           => b 是上标，"a↑b" 整体是一个名字
            //   a↑↑=、a↑↑3=    => 叠1层、3层，即 a、a↑a↑a；a↑↑↑3 即 a↑↑a↑↑a
            //   a↑↑b=          => 整体是一个名字
            Name scanName() const {
                std::string unit = peek().text;  // 最后一个单词
                Name name{unit, 1, ""};
                while (peek(name.length).is("↑") && !peek(name.length).spaced) {
                    size_t arrows = 0;
                    do {
                        ++arrows;
                        ++name.length;
                    } while (peek(name.length).is("↑") && !peek(name.length).spaced);

                    const Token& after = peek(name.length);
                    std::string joint;
                    for (size_t i = 0; i < arrows; ++i) joint += "↑";
                    if (!after.spaced && isVariable(after)) {
                        name.text += joint + after.text;
                        unit = after.text;
                        ++name.length;
                        continue;
                    }

                    size_t count = 1;
                    if (!after.spaced && after.kind == TokenKind::Number) {
                        const char* end = after.text.data() + after.text.size();
                        auto result = std::from_chars(after.text.data(), end, count);
                        if (result.ec != std::errc{} || result.ptr != end) count = maxNameSize;
                        ++name.length;
                    }
                    if (arrows > 1) {
                        if (count == 0) name.error = "变量名至少要叠1层";
                        count = count == 0 ? 0 : count - 1;
                    }
                    std::string repeated = arrows > 1 ? joint.substr(std::string("↑").size()) + unit : unit;
                    if (count + 1 >= maxNameSize || name.text.size() + repeated.size() * count > maxNameSize) {
                        name.error = "变量名的重复次数必须是整数，且名字不能过长";
                        count = 0;
                    }
                    for (size_t i = 0; i < count; ++i) name.text += repeated;
                }
                return name;
            }

            // 当前位置是赋值或 bind 语句的左侧时返回它的名字
            std::optional<Name> leftName() const {
                if (!isVariable(peek())) return std::nullopt;
                Name name = scanName();
                if (isWrapped()) name.length = wordLength();
                const Token& after = peek(pathLength(name.length));
                if (!after.is("=") && !after.isWord("bind")) {
                    rejectOtherArrows();
                    return std::nullopt;
                }
                if (isWrapped()) fail("variable() 只能用在右侧，左侧直接写名字");
                if (!name.error.empty()) fail(name.error);
                return name;
            }

            // 左侧只能用 ↑ 组成名字，紧挨着写的 a↓b=1、a→b=1 没有意义
            void rejectOtherArrows() const {
                size_t length = wordLength();
                bool other = false;
                while ((isArrow(peek(length)) || isFlow(peek(length))) && !peek(length).spaced) {
                    other = other || !peek(length).is("↑");
                    const Token& after = peek(++length);
                    if (!after.spaced && (isVariable(after) || after.kind == TokenKind::Number)) ++length;
                }
                const Token& after = peek(pathLength(length));
                if (other && (after.is("=") || after.isWord("bind"))) {
                    fail("左侧的名字中只能有 '↑'；若是两条语句，请用空格或 ';' 分开");
                }
            }

            Path parseLeft(const Name& name) {
                Path path{name.text, {}, peek().location};
                index += name.length;
                parseSegments(path);
                return path;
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

            // variable(a↑b)：在右侧取出形式名字对应的变量
            bool isWrapped() const { return peek().isWord("variable") && peek(1).is("(") && !peek(1).spaced; }

            // 当前变量占用的 token 数，不含后面的取值
            size_t wordLength() const {
                if (!isWrapped()) return 1;
                size_t length = 1;
                int open = 0;
                do {
                    if (peek(length).kind == TokenKind::End) return length;
                    if (peek(length).is("(")) ++open;
                    if (peek(length).is(")")) --open;
                    ++length;
                } while (open > 0);
                return length;
            }

            Path parseWord() {
                Location location = peek().location;
                if (!isWrapped()) return Path{next().text, {}, location};
                next();
                next();
                if (!isVariable(peek())) fail("variable() 中应为变量名");
                Name name = scanName();
                if (!name.error.empty()) fail(name.error);
                Path path = parseLeft(name);
                expect(")");
                return path;
            }

            size_t pathLength() const { return pathLength(wordLength()); }

            // 从当前变量开始的路径占用的 token 数，length 为其中名字的部分
            size_t pathLength(size_t length) const {
                while (true) {
                    if (peek(length).is(".")) {
                        length += peek(length + 1).is("-") ? 3 : 2;
                    } else if (peek(length).is("[") && !peek(length).spaced) {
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
                Path path = parseWord();
                parseSegments(path);
                return path;
            }

            void parseSegments(Path& path) {
                while (true) {
                    if (!peek().spaced && accept("[")) {  // 有空格的 [ 是另一个数组
                        path.segments.push_back(parseIndex());
                        continue;
                    }
                    if (!accept(".")) return;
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
                Name name = scanName();
                if (!name.error.empty()) fail(name.error);
                Path target{name.text, {}, peek().location};
                index += name.length;
                if (!peek().is("{") && !peek().is("[")) fail("此处应为 '{' 或 '['");

                bool object = peek(1).is("}") || peek(peek(1).isWord("bind") ? 3 : 2).is(":");
                if (peek().is("[") || object) return {AssignStmt{std::move(target), parsePrimary()}};

                expect("{");
                ExprPtr value = parseExpression();
                expect("}");
                return {AssignStmt{std::move(target), std::move(value)}};
            }

            // 从 offset 开始紧挨着的一串箭头，必须与前一个 token 同行
            std::vector<const char*> runAt(size_t offset) const {
                std::vector<const char*> run;
                if (peek(offset).location.line != tokens[std::min(index + offset, tokens.size()) - 1].location.line) return run;
                while ((isArrow(peek(offset)) || isFlow(peek(offset))) && (run.empty() || !peek(offset).spaced)) {
                    for (const char* symbol : {"↑", "↓", "→", "←"}) {
                        if (peek(offset).is(symbol)) run.push_back(symbol);
                    }
                    ++offset;
                }
                return run;
            }

            static std::string join(const std::vector<const char*>& run) {
                std::string text;
                for (const char* symbol : run) text += symbol;
                return text;
            }

            // → ← ←→ →← 单独使用时优先级最低，由 parseExpression 处理；其他箭头串紧跟左侧的操作数
            bool isTightRun(size_t offset) const {
                std::string run = join(runAt(offset));
                return !run.empty() && run != "→" && run != "←" && run != "←→" && run != "→←";
            }

            [[noreturn]] void failUndefined() const {
                fail("这种箭头写法的含义尚未定义，见 docs/箭头组合.md；可用空格或括号拆开");
            }

            // 连续的 ↑、成对的 →→ 和 ←← 各合为一步，其余每个箭头一步
            std::vector<int> parseSteps() {
                std::vector<const char*> run = runAt(0);
                std::vector<int> ops;
                for (size_t i = 0; i < run.size();) {
                    std::string symbol = run[i];
                    size_t count = 1;
                    while (i + count < run.size() && run[i + count] == symbol) ++count;
                    if (symbol == "↑") {
                        if (count > maxArrows) fail("连续的 '↑' 过多");
                        ops.push_back(static_cast<int>(count));
                    } else if (symbol == "↓") {
                        ops.insert(ops.end(), count, arrow::down);
                    } else {
                        bool right = symbol == "→";
                        if (count > 2) fail("连续三个以上的 '" + symbol + "' 没有意义");
                        ops.push_back(count == 2 ? (right ? arrow::shiftRight : arrow::shiftLeft)
                                                 : (right ? arrow::right : arrow::left));
                    }
                    i += count;
                }
                index += run.size();
                return ops;
            }

            // 除最后两项外，每一项都没有右侧，按1运算；最后两项结合，除非链以箭头结尾：
            //   a↑b     => a=a+b
            //   a↑b↑    => a=a+1  b=b+1
            //   a↓↑b↑c  => a=a-1  a=a+1  b=b+c
            // first 是已经解析的左侧
            ExprPtr parseArrowChain(ExprPtr first) {
                Location start = first->location;
                ArrowExpr chain;
                while (true) {
                    ArrowStep step{{}, nullptr, {}, nullptr, peek().location};
                    if (auto* path = std::get_if<Path>(&first->node)) {
                        step.target = std::move(*path);
                    } else {
                        step.base = std::move(first);
                    }
                    step.ops = parseSteps();

                    // 链不跨行；"b↑ a=1" 中的 a 是下一条语句的开头
                    bool sameLine = peek().location.line == step.location.line;
                    bool path = sameLine && isVariable(peek()) && !(peek().spaced && leftName());
                    size_t length = path ? pathLength() : 1;
                    if (path && isTightRun(length)) {
                        Location location = peek().location;
                        first = makeExpr(location, parsePath());
                        requireOperand(step);
                        chain.steps.push_back(std::move(step));
                        continue;
                    }

                    const Token& after = peek(length);
                    if (path && !after.is("=") && !after.isWord("bind")) {
                        // 箭头优先于点号，因此只取变量本身，后面的 .x 作用于整个结果；
                        // 以 → 或 ← 结尾时与单独的 a→b.x 一致，右侧是完整的路径
                        Location location = peek().location;
                        bool whole = step.ops.back() == arrow::right || step.ops.back() == arrow::left;
                        step.amount = makeExpr(location, whole ? parsePath() : parseWord());
                    } else if (sameLine && (peek().kind == TokenKind::Number || peek().kind == TokenKind::String ||
                                            peek().is("("))) {
                        step.amount = parseAtom();
                        if (isTightRun(0)) fail("箭头链中间的各项必须是变量");
                    }
                    requireOperand(step);
                    chain.steps.push_back(std::move(step));

                    ExprPtr result = makeExpr(start, std::move(chain));
                    Path access{"", {}, peek().location};
                    parseSegments(access);
                    if (access.segments.empty()) return result;
                    return makeExpr(start, AccessExpr{std::move(result), std::move(access)});
                }
            }

            void requireOperand(const ArrowStep& step) const {
                bool path = step.amount && std::holds_alternative<Path>(step.amount->node);
                for (int op : step.ops) {
                    if (op == arrow::left && !step.amount) throw Error(step.location, "'←' 缺少右侧");
                    if (op == arrow::right && step.amount && !path) throw Error(step.location, "'→' 的右侧必须是变量");
                }
            }

            // 单独的 → ← ←→ →← 优先级最低：a+1→b 即 b=a+1
            ExprPtr parseExpression() {
                Location start = peek().location;
                FlowExpr flow{nullptr, false, {}};
                if (isFlow(peek())) {
                    if (peek().is("←") || isArrow(peek(1)) || isFlow(peek(1))) failUndefined();
                    next();
                    if (!isVariable(peek())) fail("'→' 后应为要清空的变量");
                    flow.clear = true;
                    flow.first = makeExpr(peek().location, parsePath());
                    if (isTightRun(0)) failUndefined();
                } else {
                    flow.first = parseBinary(1);
                }
                bool path = std::holds_alternative<Path>(flow.first->node);
                while (true) {
                    std::string run = join(runAt(0));
                    if (run.empty() || isTightRun(0)) break;
                    Location location = peek().location;
                    index += runAt(0).size();
                    if ((run == "←→" || run == "←") && !path) {
                        throw Error(location, "'" + run + "' 的左侧必须是变量");
                    }
                    bool sameLine = peek().location.line == location.line;
                    if (run == "→←" || run == "←") {
                        if (!sameLine) throw Error(location, "'" + run + "' 缺少右侧");
                        ExprPtr operand = parseBinary(1);
                        path = run == "←";
                        flow.steps.push_back({path ? FlowStep::Take : FlowStep::Join, std::move(operand)});
                        continue;
                    }

                    // 与 ↑ 链一样不跨行，"a→ b=1" 中的 b 是下一条语句的开头
                    if (sameLine && isVariable(peek()) && !(peek().spaced && leftName())) {
                        ExprPtr operand = makeExpr(peek().location, parsePath());
                        if (isTightRun(0)) failUndefined();
                        flow.steps.push_back({run == "→" ? FlowStep::Assign : FlowStep::Swap, std::move(operand)});
                        path = true;
                        continue;
                    }
                    bool value = peek().kind == TokenKind::Number || peek().kind == TokenKind::String;
                    for (const char* symbol : {"(", "[", "@", "-"}) value = value || peek().is(symbol);
                    if (run == "←→" || (sameLine && value)) fail("'" + run + "' 的右侧必须是变量");
                    flow.steps.push_back({FlowStep::Nothing, nullptr});
                }
                if (!flow.clear && flow.steps.empty()) return std::move(flow.first);
                return makeExpr(start, std::move(flow));
            }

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
                if (peek().kind == TokenKind::Number && !isTightRun(1)) return parseNumber("-");
                return makeExpr(location, NegateExpr{parseUnary()});
            }

            ExprPtr parsePrimary() {
                DepthGuard guard(*this);
                ExprPtr atom = parseAtom();
                return isTightRun(0) ? parseArrowChain(std::move(atom)) : std::move(atom);
            }

            ExprPtr parseAtom() {
                const Token& token = peek();
                if (token.kind == TokenKind::Number) return parseNumber("");
                if (isVariable(token)) return makeExpr(token.location, parsePath());
                if (token.is("{")) return parseObject();
                if (token.is("[")) return parseArray();
                if (token.is("@")) return parseTuple();
                if (isArrow(token) || isFlow(token)) failUndefined();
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

            ExprPtr parseTuple() {
                Location start = next().location;
                TupleExpr tuple;
                do {
                    tuple.items.push_back(parseExpression());
                } while (accept(","));
                if (tuple.items.size() < 2) fail("元组至少要有两项");
                expect("@");
                return makeExpr(start, std::move(tuple));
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
