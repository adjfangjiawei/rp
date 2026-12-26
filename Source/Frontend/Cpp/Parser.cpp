#include "Parser.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

#include "Cpp.h"
#include "Lexer.h"
#include "Library.h"

namespace rp {

    namespace {

        struct OperatorInfo {
            const char* symbol;
            BinaryOp op;
            int precedence;
        };

        constexpr OperatorInfo operators[] = {
            {"||", BinaryOp::Or, 0},         {"&&", BinaryOp::And, 1},
            {"==", BinaryOp::Equal, 2},     {"!=", BinaryOp::NotEqual, 2}, {"<", BinaryOp::Less, 3},
            {"<=", BinaryOp::LessEqual, 3}, {">", BinaryOp::Greater, 3},   {">=", BinaryOp::GreaterEqual, 3},
            {"+", BinaryOp::Add, 4}, {"-", BinaryOp::Sub, 4}, {"*", BinaryOp::Mul, 5},
            {"/", BinaryOp::Div, 5},        {"//", BinaryOp::IntDiv, 5},   {"%", BinaryOp::Mod, 5},
        };

        constexpr int comparison = 3;  // < <= > >= 的优先级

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
            for (const char* reserved : {"print", "json", "while", "if", "else", "bind", "unbind", "global", "struct", "enum", "import", "meta", "extern", "true", "false", "null", "none"}) {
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
        constexpr size_t maxFiles = 1000;

        // 被 import 的文件，写法与结构体的内容相同，整个程序中只有一个实例，放在名为 variable 的变量中
        struct Module {
            std::shared_ptr<StructDef> structure;  // 正在解析时为空
            std::string variable;
        };

        // 主程序和各个模块的解析器共用
        struct Modules {
            Sources& sources;
            std::map<std::filesystem::path, Module> loaded;
            Program pending;  // 建立实例的语句，被依赖的模块在前
            std::vector<std::filesystem::path> files = {};  // 项目中的其他文件，不必写 import
            std::map<std::string, std::shared_ptr<StructDef>> named{};       // 命名的模块：全名到定义，可由多个文件共同声明
            std::map<std::string, std::string> namedVariable{};              // 根模块的全名到保存实例的变量
            std::set<std::string> views{};                                   // 已生成“子模块实例”取值的变量
        };

        class Parser {
          public:
            // 标准库的函数，先按名字、再按输入参数的个数查找
            using Library = std::map<std::string, std::map<size_t, const Function*>>;

            explicit Parser(const std::string& source, Library* library = nullptr) : tokens(tokenize(source)), library(library) {}
            Parser(Modules& modules, size_t file)
                : tokens(tokenize(modules.sources[file].text, static_cast<int>(file))), library(nullptr), modules(&modules), file(file) {}

            static std::vector<FunctionForm> functionForms() {
                std::vector<FunctionForm> result;
                for (const Library* library : {&sharedLibrary<true>(), &sharedLibrary<false>()}) {
                    for (const auto& [name, versions] : *library) {
                        if (name[0] == '_') continue;
                        for (const auto& [count, function] : versions) {
                            FunctionForm form{name, {}};
                            for (const Function::Parameter& parameter : function->parameters) {
                                if (!parameter.output) form.inputs.push_back(parameter.name);
                            }
                            result.push_back(std::move(form));
                        }
                    }
                }
                return result;
            }

            Program run() {
                if (modules && !modules->sources[file].name.empty() && isModuleFile()) return runAsModule();
                importFiles();
                Program program;
                if (modules) program = std::exchange(modules->pending, {});
                for (Stmt& stmt : parseStatements()) program.push_back(std::move(stmt));
                if (peek().kind != TokenKind::End) fail("多余的 '}'");
                finish();
                return program;
            }

            // 有左侧写着 ↑ 的公有成员，如 ↑ 面积 c ↓,r ↑{…}，或单独一行的 ↑。这样的文件是模块，直接执行时也按模块解析
            bool isModuleFile() const {
                int depth = 0;
                for (size_t i = 0; i + 1 < tokens.size(); ++i) {
                    const Token& token = tokens[i];
                    if (token.is("(") || token.is("[") || token.is("{")) ++depth;
                    if (token.is(")") || token.is("]") || token.is("}")) --depth;
                    const Token& after = tokens[i + 1];
                    const bool isFirst = i == 0 || tokens[i - 1].endLine != token.location.line;
                    if (depth == 0 && isFirst && token.is("↑") &&
                        (after.location.line != token.location.line || (after.kind == TokenKind::Word && after.spaced))) return true;
                }
                return false;
            }
            Program runAsModule() {
                const std::string name = modules->sources[file].name;
                Module loaded;
                read(loaded, name, name, modules->sources[file].text, {1, 1, static_cast<int>(file)});
                return std::exchange(modules->pending, {});
            }

            // 整个文件是一个模块
            std::shared_ptr<StructDef> runModule(const std::string& name) {
                auto definition = std::make_shared<StructDef>();
                definition->name = definition->init.name = name;
                definition->init.location = peek().location;
                module = definition.get();
                importFiles();
                parseMembers(*definition);
                finish();
                return definition;
            }

          private:
            void finish() {
                for (const PendingCall& call : calls) {
                    if (auto existing = call.call.lock()) resolveCall(*existing, *call.scope);
                }
                for (const FunctionBody& body : bodies) {
                    for (Function::Parameter& parameter : body.function->parameters) {
                        parameter.viewed = !parameter.output && isViewed(parameter.name, body);
                    }
                }
            }

            struct DepthGuard {
                int& depth;

                explicit DepthGuard(Parser& parser) : depth(parser.depth) {
                    if (depth >= maxDepth) parser.fail("嵌套过深");
                    ++depth;
                }
                ~DepthGuard() { --depth; }
            };

            std::vector<Token> tokens;
            Library* library;  // 正在解析标准库时不为空
            bool basic = false;  // 正在解析标准库中基本的部分
            struct FunctionBody {
                Function* function;
                size_t begin, end;
            };
            Modules* modules = nullptr;   // 正在解析标准库时为空
            size_t file = 0;              // 正在解析的文件在 Sources 中的次序
            StructDef* module = nullptr;  // 正在解析模块时，由整个文件构成的结构体
            std::vector<FunctionBody> bodies;  // 标准库的各个函数，全部解析完后确定哪些参数不必复制
            size_t index = 0;
            int depth = 0;

            // 在 while、if 的条件中，'=' 是比较；单个的 → ← 在 while 中分隔范围，在 if 中即 > <
            enum class Mode { Normal, Loop, Branch };
            Mode mode = Mode::Normal;
            bool inTuple = false;  // 正在解析元组的一项，且不在其中的括号内
            int switchCases = 0;   // 解析 switch 的 case 体时为 1，体中单独一行的 ↓ 是落入下一个 case
            int parentheses = 0;  // 所在的括号层数
            bool inMember = false;  // 正在解析结构体变量的初值

            // 名字的定义，四者之一；枚举的一项是 enumeration 和 member，模块是 structure 和 variable
            struct Entity {
                std::shared_ptr<Function> function;
                std::shared_ptr<StructDef> structure;
                std::shared_ptr<EnumType> enumeration;
                std::optional<size_t> member;
                std::string variable = {};

                bool isModule() const { return !variable.empty(); }
                bool isType() const { return !isModule() && (structure || (enumeration && !member)); }
                explicit operator bool() const { return function || structure || enumeration; }
            };

            // 定义的作用域：最外层、每个函数、每个结构体各一个，内层可以使用外层的定义
            struct Scope {
                const Scope* parent = nullptr;
                const StructDef* structure = nullptr;  // 结构体的作用域
                std::map<std::string, Entity> names;
                std::set<std::string> removed;       // 被 unimport 失效的名字
                std::set<std::string> removedPaths;  // 被 unimport 失效的全名，如 hello.hello
            };

            // 调用可以先于定义，因此全部解析完后才查找。退回重新解析时，作废的调用随之释放
            struct PendingCall {
                std::weak_ptr<Call> call;
                const Scope* scope;
            };

            std::vector<std::unique_ptr<Scope>> scopes;
            Scope* scope = newScope(nullptr);
            std::vector<PendingCall> calls;
            std::set<std::string> variables;  // 用作变量的名字，y(5) 中的 y 可以是其中之一

            // 当前函数中已出现的变量。循环体结束时，其中新出现的只属于这个循环，随即去掉
            struct Mentioned {
                std::set<std::string> names;
                std::vector<Path> order;
            };
            Mentioned mentioned;
            const StructDef* structure = nullptr;    // 正在解析的结构体
            std::set<std::string> globals;           // 最外层已写过 global 的变量
            Function* current = nullptr;             // 正在解析的函数
            Header* header = nullptr;                // 正在解析它的初始化
            int blocks = 0;                          // 所在的 while、if 代码块的层数，其中不能有定义
            int inits = 0;                           // 大于0时正在尝试解析初始化

            bool inHeader() const { return mode != Mode::Normal; }

            // 当前的 '{' 是条件之后的代码块；括号之内不会有代码块
            bool isBlock() const { return inHeader() && parentheses == 0 && peek().is("{"); }

            // 退出作用域时恢复，解析初始化失败后重试也不受影响
            struct Nesting {
                int& depth;
                explicit Nesting(int& depth) : depth(++depth) {}
                Nesting(const Nesting&) = delete;
                ~Nesting() { --depth; }
            };

            Scope* newScope(const Scope* parent, const StructDef* structure = nullptr) {
                scopes.push_back(std::make_unique<Scope>(Scope{parent, structure, {}}));
                return scopes.back().get();
            }

            void mention(const std::string& name, Location location) {
                for (const Scope* part = scope; part; part = part->parent)
                    if (part->removed.count(name)) throw Error(location, "'" + name + "' 已被 unimport，不能使用");
                variables.insert(name);
                if (mentioned.names.insert(name).second) mentioned.order.push_back({name, {}, location});
            }

            // 去掉第 count 个以后出现的，返回它们
            std::vector<Path> forget(size_t count) {
                const auto first = mentioned.order.begin() + static_cast<std::ptrdiff_t>(count);
                std::vector<Path> removed(std::make_move_iterator(first), std::make_move_iterator(mentioned.order.end()));
                mentioned.order.erase(first, mentioned.order.end());
                for (const Path& path : removed) mentioned.names.erase(path.name);
                return removed;
            }

            // ---- 定义的名字 ----

            // 结构体中定义的结构体、枚举，包括继承来的
            static Entity findNested(const StructDef* type, const std::string& name) {
                for (const StructDef* part = type; part; part = part->base.get()) {
                    for (const auto& nested : part->structs) {
                        if (nested->name == name) return {nullptr, nested, nullptr, {}};
                    }
                    for (const auto& nested : part->enums) {
                        if (nested->name == name) return {nullptr, nullptr, nested, {}};
                        if (nested->name.empty()) {
                            if (auto member = findMember(*nested, name)) return {nullptr, nullptr, nested, member};
                        }
                    }
                }
                return {};
            }

            static std::optional<size_t> findMember(const EnumType& type, const std::string& name) {
                for (size_t i = 0; i < type.members.size(); ++i) {
                    if (type.members[i].name == name) return i;
                }
                return std::nullopt;
            }

            static Entity find(const std::string& name, const Scope* scope) {
                for (; scope; scope = scope->parent) {
                    if (auto it = scope->names.find(name); it != scope->names.end()) return it->second;
                    if (!scope->structure) continue;
                    if (Entity nested = findNested(scope->structure, name)) return nested;
                }
                return {};
            }

            // 从 offset 处的单词开始的定义，如 h、h.Dog、p.q；length 为占用的 token 数
            Entity entityAt(size_t offset, size_t& length) const {
                length = 0;
                if (!isVariable(peek(offset))) return {};
                const std::string& first = peek(offset).text;
                for (const Scope* part = scope; part; part = part->parent)
                    if (part->removed.count(first))
                        throw Error(peek(offset).location, "'" + first + "' 已被 unimport，不能使用");
                std::string dotted = first;
                Entity entity = find(peek(offset).text, scope);
                length = 1;
                while ((entity.isType() || entity.isModule()) && peek(offset + length).is(".") && peek(offset + length + 1).kind == TokenKind::Word) {
                    const std::string& name = peek(offset + length + 1).text;
                    Entity nested;
                    if (entity.structure) {
                        nested = findNested(entity.structure.get(), name);
                    } else if (auto member = findMember(*entity.enumeration, name)) {
                        nested = {nullptr, nullptr, entity.enumeration, member};
                    } else {
                        throw Error(peek(offset + length + 1).location, "枚举 " + entity.enumeration->name + " 中没有 '" + name + "'");
                    }
                    if (!nested) break;
                    dotted += "." + name;
                    for (const Scope* part = scope; part; part = part->parent)
                        if (part->removedPaths.count(dotted))
                            throw Error(peek(offset + length + 1).location, "'" + dotted + "' 已被 unimport，不能使用");
                    entity = std::move(nested);
                    length += 2;
                }
                return entity;
            }

            // 当前位置是枚举的一项，或 p.q() 这样建立定义在结构体中的结构体
            bool isStatic() const {
                size_t length = 0;
                const Entity entity = entityAt(0, length);
                if (entity.member) return true;
                return entity.structure && length > 1 && peek(length).is("(") && !peek(length).spaced;
            }

            // h j=…、p.q x：类型之后隔开的变量。返回类型占用的 token 数
            size_t typeLength() const {
                size_t length = 0;
                if (!entityAt(0, length).isType() || !isVariable(peek(length))) return 0;
                return peek(length).location.line == peek().location.line ? length : 0;
            }

            // 在当前作用域中加入一个定义
            void define(const std::string& name, Entity entity, Location location) {
                scope->removed.erase(name);
                for (auto it = scope->removedPaths.begin(); it != scope->removedPaths.end();)
                    if (*it == name || it->rfind(name + ".", 0) == 0) it = scope->removedPaths.erase(it);
                    else ++it;
                auto existing = scope->names.find(name);
                if (existing != scope->names.end()) {
                    const Entity& old = existing->second;
                    if (old.function && entity.function) {
                        throw Error(location, "函数 '" + name + "' 已定义；若是调用，请写成 " + name + "(...)");
                    }
                    if (old.structure && entity.structure && !old.isModule() && !entity.isModule()) throw Error(location, "结构体 '" + name + "' 已定义");
                    throw Error(location, "'" + name + "' 已是" + describe(old) + "的名字");
                }
                if (scope->structure) {
                    bool used = scope->structure->findOwn(name);
                    for (const StructDef::Field& field : scope->structure->fields) used = used || field.name == name;
                    if (used) throw Error(location, "'" + name + "' 已是结构体的成员");
                }
                if (entity.enumeration && current && !scope->structure) {
                    for (const Function::Parameter& parameter : current->parameters) {
                        if (parameter.name == name) throw Error(location, "'" + name + "' 已是参数");
                    }
                }
                scope->names.emplace(name, std::move(entity));
            }

            static const char* describe(const Entity& entity) {
                if (entity.member) return "枚举中一项";
                if (entity.isModule()) return "模块";
                return entity.function ? "函数" : entity.structure ? "结构体" : "枚举";
            }

            // 枚举和其中的各项、模块是固定的，不能作变量
            void rejectEnum(const std::string& name, Location location) const {
                const Entity entity = find(name, scope);
                if (entity.isModule()) throw Error(location, "'" + name + "' 是模块，不能作变量；它的成员写作 " + name + ".名字");
                if (!entity.enumeration) return;
                if (entity.member) throw Error(location, "'" + name + "' 是枚举中的一项，不能作变量");
                if (entity.enumeration->members.empty()) throw Error(location, "枚举 '" + name + "' 还没有定义完");
                throw Error(location, "'" + name + "' 是枚举，应写作 " + name + "." + entity.enumeration->members[0].name);
            }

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
            Program parseStatements(bool inSwitch = false) {
                const int outer = switchCases;
                switchCases = inSwitch ? 1 : 0;
                Program statements;
                while (true) {
                    if (accept(";") || accept(",")) continue;
                    if (peek().kind == TokenKind::End || peek().is("}") || (inSwitch && peek().isWord("case"))) {
                        switchCases = outer;
                        return statements;
                    }
                    if (isImport()) {
                        parseImport();
                        for (Stmt& stmt : modules->pending) statements.push_back(std::move(stmt));
                        modules->pending.clear();
                        continue;
                    }
                    if (isUnimport()) {
                        parseUnimport();
                        continue;
                    }
                    if (isModuleDecl()) {
                        if (blocks > 0 || inits > 0 || current || structure || !modules) fail("module 只能写在文件的最外层");
                        parseModuleDecl(nullptr, false);
                        for (Stmt& stmt : modules->pending) statements.push_back(std::move(stmt));
                        modules->pending.clear();
                        continue;
                    }
                    const bool global = peek().isWord("global");
                    if (global && parseGlobal()) continue;
                    (global && current ? current->init : statements).push_back(parseStatement());
                }
            }

            // 单独一行的 ↓：落入下一个 case
            Stmt parseFall() {
                const Location at = next().location;
                if (peek().is(";")) next();
                if (peek().kind != TokenKind::End && !peek().is("}") && !peek().isWord("case") && peek().location.line == at.line) {
                    fail("'↓' 应单独写在一行，表示落到下一个 case");
                }
                return {FallStmt{}};
            }

            // case 的表达式是不是比较（布尔）表达式：是时真值匹配，否则与操作数相等才匹配
            bool isBooleanExpr(const Expr& expr) const {
                if (std::holds_alternative<CompareExpr>(expr.node)) return true;
                if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
                    if (operation->op >= BinaryOp::Equal) return true;
                    if (operation->op == BinaryOp::Mul || operation->op == BinaryOp::Add || operation->op == BinaryOp::Sub) {
                        return isBooleanExpr(*operation->lhs) && isBooleanExpr(*operation->rhs);
                    }
                }
                return false;
            }

            // ---- 编译期类型检查：只判定字面量及由它们组成的表达式，变量与调用的结果在编译期无法确定，留给运行时检查 ----
            enum class StaticKind { Unknown, Bool, Int, Float, String, None, Array, Object, Null, Set, Other, Enum, Tuple };

            // 表达式的静态类型，与 rp 版前端（语法.rp 的 exprkind）对应；AccessExpr 在字面量容器上进一步解析元素/成员
            StaticKind exprKind(const Expr& expr) const {
                if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
                    const Value& v = literal->value;
                    if (std::holds_alternative<bool>(v.data)) return StaticKind::Bool;
                    if (std::holds_alternative<long long>(v.data)) return StaticKind::Int;
                    if (std::holds_alternative<double>(v.data)) return StaticKind::Float;
                    if (std::holds_alternative<std::string>(v.data)) return StaticKind::String;
                    if (v.isNone()) return StaticKind::None;
                    if (std::holds_alternative<std::nullptr_t>(v.data)) return StaticKind::Null;
                    if (std::holds_alternative<Enum>(v.data)) return StaticKind::Enum;
                    return StaticKind::Unknown;
                }
                if (std::holds_alternative<ArrayExpr>(expr.node)) return StaticKind::Array;
                if (std::holds_alternative<ObjectExpr>(expr.node)) return StaticKind::Object;
                if (std::holds_alternative<SetExpr>(expr.node)) return StaticKind::Set;
                if (std::holds_alternative<TupleExpr>(expr.node)) return StaticKind::Tuple;
                if (auto* typed = std::get_if<TypedExpr>(&expr.node)) {
                    return typed->enumeration ? StaticKind::Enum : StaticKind::Other;
                }
                if (std::holds_alternative<NewExpr>(expr.node)) return StaticKind::Other;
                if (auto* negate = std::get_if<NegateExpr>(&expr.node)) return exprKind(*negate->operand);
                if (std::holds_alternative<CompareExpr>(expr.node)) return StaticKind::Bool;
                if (auto* binary = std::get_if<BinaryExpr>(&expr.node)) {
                    switch (binary->op) {
                        case BinaryOp::Equal: case BinaryOp::NotEqual:
                        case BinaryOp::Less: case BinaryOp::LessEqual:
                        case BinaryOp::Greater: case BinaryOp::GreaterEqual:
                        case BinaryOp::And: case BinaryOp::Or:
                            return StaticKind::Bool;
                        default: break;
                    }
                    const StaticKind a = exprKind(*binary->lhs), b = exprKind(*binary->rhs);
                    if (a == StaticKind::Tuple || b == StaticKind::Tuple) return StaticKind::Tuple;
                    if (a == StaticKind::Set && b == StaticKind::Set &&
                        (binary->op == BinaryOp::Add || binary->op == BinaryOp::Sub || binary->op == BinaryOp::Mul)) return StaticKind::Set;  // 并、差、交
                    if (a == StaticKind::String || b == StaticKind::String) return StaticKind::String;
                    if (binary->op == BinaryOp::Div || a == StaticKind::Float || b == StaticKind::Float) return StaticKind::Float;
                    if (a == StaticKind::Int && b == StaticKind::Int) return StaticKind::Int;
                    return StaticKind::Unknown;
                }
                if (auto* access = std::get_if<AccessExpr>(&expr.node)) return accessKind(*access);
                return StaticKind::Unknown;
            }

            static std::optional<long long> staticIndex(const Segment& segment) {
                if (segment.kind != Segment::Index) return std::nullopt;
                if (segment.numbered) return segment.number;
                if (segment.index) {
                    if (auto* literal = std::get_if<LiteralExpr>(&segment.index->node)) {
                        if (auto* integer = std::get_if<long long>(&literal->value.data)) return *integer;
                    }
                    return std::nullopt;
                }
                if (!segment.text.empty()) {  // [整数] 的静态下标存放在 text 中
                    try {
                        size_t used = 0;
                        const long long value = std::stoll(segment.text, &used);
                        if (used == segment.text.size()) return value;
                    } catch (...) {
                    }
                }
                return std::nullopt;
            }

            static std::optional<std::string> staticKey(const Segment& segment) {
                if (segment.kind == Segment::Word) return segment.text;
                if ((segment.kind == Segment::Key || segment.kind == Segment::Index) && segment.index) {
                    if (auto* literal = std::get_if<LiteralExpr>(&segment.index->node)) {
                        if (auto* text = std::get_if<std::string>(&literal->value.data)) return *text;
                    }
                }
                return std::nullopt;
            }

            // 字面量容器上的索引/成员：数组、元组按静态整数下标，对象按引号键，字符串按下标；解析不出则 Unknown
            StaticKind accessKind(const AccessExpr& access) const {
                const Expr* current = access.base.get();
                StaticKind kind = StaticKind::Unknown;
                for (const Segment& segment : access.path.segments) {
                    kind = StaticKind::Unknown;
                    if (segment.kind == Segment::Quoted) return StaticKind::String;  // ."key" 读键名
                    const Expr* following = nullptr;
                    if (auto* array = std::get_if<ArrayExpr>(&current->node)) {
                        const std::optional<long long> index = staticIndex(segment);
                        if (!index) return StaticKind::Unknown;
                        if (*index < 0 || *index >= (long long)array->items.size()) return StaticKind::Int;  // 越界读得整数 0
                        following = array->items[(size_t)*index].get();
                    } else if (auto* tuple = std::get_if<TupleExpr>(&current->node)) {
                        const std::optional<long long> index = staticIndex(segment);
                        if (!index || *index < 0 || *index >= (long long)tuple->items.size()) return StaticKind::Unknown;
                        following = tuple->items[(size_t)*index].get();
                    } else if (auto* object = std::get_if<ObjectExpr>(&current->node)) {
                        const std::optional<std::string> key = staticKey(segment);
                        if (!key) return StaticKind::Unknown;
                        for (auto it = object->entries.rbegin(); it != object->entries.rend(); ++it) {
                            if (it->quoted && it->key == *key) { following = it->value.get(); break; }
                        }
                        if (!following) return StaticKind::Unknown;
                    } else if (auto* literal = std::get_if<LiteralExpr>(&current->node)) {
                        if (std::holds_alternative<std::string>(literal->value.data) && segment.kind == Segment::Index) {
                            return StaticKind::String;
                        }
                        return StaticKind::Unknown;
                    } else return StaticKind::Unknown;
                    kind = exprKind(*following);
                    current = following;
                }
                return kind;
            }

            // 二元运算的操作数类型检查，错误在编译期报告，与运行时对应的报错一致
            void checkBinary(BinaryOp op, const Expr& lhs, const Expr& rhs, Location location) const {
                const StaticKind ka = exprKind(lhs), kb = exprKind(rhs);
                const bool ab = ka == StaticKind::Bool, bb = kb == StaticKind::Bool;
                auto failAt = [&location](const std::string& message) { throw Error(location, message); };
                switch (op) {
                    case BinaryOp::Add: case BinaryOp::Sub: case BinaryOp::Mul: case BinaryOp::Div:
                    case BinaryOp::IntDiv: case BinaryOp::Mod: case BinaryOp::Pow: {
                        if (ab || bb) failAt("布尔值不能参与算术运算");
                        if (ka == StaticKind::Array || kb == StaticKind::Array) failAt("数组不能参与算术运算");
                        if (ka == StaticKind::Object || kb == StaticKind::Object) failAt("对象不能参与算术运算");
                        if (ka == StaticKind::Null || kb == StaticKind::Null) failAt("null 不能参与算术运算");
                        if (ka == StaticKind::Enum || kb == StaticKind::Enum) failAt("枚举不能参与算术运算");
                        if (ka == StaticKind::Other || kb == StaticKind::Other) failAt("该类型的值不能参与算术运算");
                        if (ka == StaticKind::Set || kb == StaticKind::Set) {
                            if (op != BinaryOp::Add && op != BinaryOp::Sub && op != BinaryOp::Mul) failAt("集合只能进行并、差、交运算");
                            if ((ka == StaticKind::Set && kb != StaticKind::Unknown && kb != StaticKind::Set) ||
                                (kb == StaticKind::Set && ka != StaticKind::Unknown && ka != StaticKind::Set)) {
                                failAt("集合只能与集合进行运算");
                            }
                        }
                        if (ka == StaticKind::Tuple || kb == StaticKind::Tuple) {
                            const StaticKind other = ka == StaticKind::Tuple ? kb : ka;
                            if (other == StaticKind::String || other == StaticKind::Array || other == StaticKind::Object ||
                                other == StaticKind::Null || other == StaticKind::Set || other == StaticKind::Other || other == StaticKind::Enum) {
                                failAt("元组只能与元组或数值进行运算");
                            }
                        }
                        if (ka == StaticKind::String || kb == StaticKind::String) {
                            if (op != BinaryOp::Add) failAt("字符串只能进行拼接运算");
                            if ((ka == StaticKind::String && kb != StaticKind::Unknown && kb != StaticKind::String) ||
                                (kb == StaticKind::String && ka != StaticKind::Unknown && ka != StaticKind::String)) {
                                failAt("字符串只能与字符串拼接");
                            }
                        }
                        break;
                    }
                    case BinaryOp::Equal: case BinaryOp::NotEqual: {
                        if ((ka == StaticKind::Int && kb == StaticKind::Float) || (ka == StaticKind::Float && kb == StaticKind::Int)) {
                            failAt("整数与浮点数不能直接比较，须显式转换");
                        }
                        if ((ka == StaticKind::Enum && (kb == StaticKind::Int || kb == StaticKind::Float)) ||
                            (kb == StaticKind::Enum && (ka == StaticKind::Int || ka == StaticKind::Float))) {
                            if (ka == StaticKind::Float || kb == StaticKind::Float) failAt("不能比较枚举和浮点数");
                            failAt("不能比较枚举和整数");
                        }
                        if ((ab && (kb == StaticKind::Int || kb == StaticKind::Float)) ||
                            (bb && (ka == StaticKind::Int || ka == StaticKind::Float))) {
                            if (ka == StaticKind::Float || kb == StaticKind::Float) failAt("不能比较布尔值和浮点数");
                            failAt("不能比较布尔值和整数");
                        }
                        break;
                    }
                    case BinaryOp::Less: case BinaryOp::LessEqual: case BinaryOp::Greater: case BinaryOp::GreaterEqual: {
                        if (ab || bb) failAt("不能对布尔值进行大小比较");
                        if ((ka == StaticKind::Int && kb == StaticKind::Float) || (ka == StaticKind::Float && kb == StaticKind::Int)) {
                            failAt("整数与浮点数不能直接比较大小，须显式转换");
                        }
                        const bool na = ka == StaticKind::Int || ka == StaticKind::Float;
                        const bool nb = kb == StaticKind::Int || kb == StaticKind::Float;
                        if (ka != StaticKind::Unknown && kb != StaticKind::Unknown && (!na || !nb) &&
                            !(ka == StaticKind::String && kb == StaticKind::String) &&
                            !(ka == StaticKind::Enum && kb == StaticKind::Enum)) {
                            failAt("不能比较不同类型的大小");
                        }
                        break;
                    }
                    case BinaryOp::And: case BinaryOp::Or: {
                        if ((ka != StaticKind::Unknown && ka != StaticKind::Bool) || (kb != StaticKind::Unknown && kb != StaticKind::Bool)) {
                            failAt("逻辑运算只能用于布尔值");
                        }
                        break;
                    }
                }
            }

            // 条件必须是布尔值：静态可判为非布尔的条件在编译期拒绝，须写成显式比较
            void checkCondition(const Expr& expr) const {
                const StaticKind kind = exprKind(expr);
                if (kind == StaticKind::Tuple) throw Error(expr.location, "条件不能是元组");
                if (kind == StaticKind::Enum) throw Error(expr.location, "条件不能是枚举");
                if (kind != StaticKind::Unknown && kind != StaticKind::Bool) throw Error(expr.location, "条件必须是布尔值");
            }

            // 取负只能用于数值
            void checkNegate(const Expr& expr, Location location) const {
                switch (exprKind(expr)) {
                    case StaticKind::Bool: throw Error(location, "不能对布尔值取负");
                    case StaticKind::String: throw Error(location, "不能对字符串取负");
                    case StaticKind::Array: case StaticKind::Object: throw Error(location, "不能对数组或对象取负");
                    case StaticKind::Null: throw Error(location, "不能对 null 取负");
                    case StaticKind::Set: throw Error(location, "不能对集合取负");
                    case StaticKind::Other: throw Error(location, "不能对该类型的值取负");
                    case StaticKind::Enum: throw Error(location, "不能对枚举取负");
                    default: break;
                }
            }

            // switch 操作数{case 表达式: 语句…}：第一个匹配的 case 执行，↓ 落入下一个
            // case 的候选表达式：'|'/'||' 是候选之间的分隔符，在这里停下（优先级从 1 起），逐个与操作数相等比较
            ExprPtr parseCaseCondition() { return isFlow(peek()) ? parseExpression() : parseBinary(1); }

            Stmt parseSwitch() {
                next();  // switch
                const Mode outerMode = std::exchange(mode, Mode::Branch);
                ExprPtr value = parseExpression();
                mode = outerMode;
                expect("{");
                SwitchStmt stmt;
                stmt.value = std::move(value);
                while (!accept("}")) {
                    if (peek().kind == TokenKind::End) fail("switch 中应为 'case 表达式:' 或 '}'");
                    if (!peek().isWord("case")) fail("switch 中应为 'case 表达式:'");
                    const Location caseLocation = peek().location;
                    next();
                    SwitchStmt::Case instance;
                    const Mode before = std::exchange(mode, Mode::Branch);
                    instance.conditions.push_back(parseCaseCondition());
                    while (peek().is("||") || peek().is("|")) {  // case a || b: 任意一个与操作数相等即匹配
                        next();
                        instance.conditions.push_back(parseCaseCondition());
                    }
                    mode = before;
                    instance.conditional = instance.conditions.size() == 1 && isBooleanExpr(*instance.conditions.front());
                    if (!instance.conditional) {
                        for (const ExprPtr& candidate : instance.conditions) {
                            checkBinary(BinaryOp::Equal, *stmt.value, *candidate, caseLocation);
                        }
                    }
                    expect(":");
                    instance.body = parseStatements(true);
                    stmt.cases.push_back(std::move(instance));
                }
                return {std::move(stmt)};
            }

            // global a 只是声明；global a↑ 则在声明之后还有语句 a↑，此时返回 false。
            // 声明由书写的位置决定，与执行的次序无关
            bool parseGlobal() {
                next();
                const size_t start = index;
                const size_t type = typeLength();  // global h j=…
                index += type;
                if (!isVariable(peek()) || isCall()) fail("global 后应为变量");
                if (isUnnamed()) fail("结构体的定义不能写 global");
                std::optional<Name> left = leftName();
                const Location location = peek().location;
                const std::string name = left ? left->text : parseWord().name;
                if (current) {
                    for (const Function::Parameter& parameter : current->parameters) {
                        if (parameter.name == name) throw Error(location, "'" + name + "' 已是参数，不能再声明为 global");
                    }
                }
                if (header) {
                    header->statics.insert(name);
                } else if (current) {
                    current->statics.insert(name);
                    current->outer.erase(name);
                    current->captured.erase(name);
                } else {
                    globals.insert(name);
                }
                if (type == 0 && !left && endsStatement()) return true;
                index = start;
                return false;
            }

            // offset 处的前一个 token 可以是语句的结尾
            bool endsStatement(size_t offset = 0) const {
                const Token& after = peek(offset);
                if (after.is("=") || after.isWord("bind")) return false;
                return after.location.line != tokens[index + offset - 1].endLine || after.kind == TokenKind::End ||
                       after.kind == TokenKind::Word || after.is(";") || after.is(",") || after.is("}");
            }

            Stmt parseStatement() {
                if (isModuleDecl()) fail("module 只能写在文件的最外层");
                if (peek().isWord("unimport")) fail("unimport 只能写在文件的最外层");
                if (peek().isWord("print")) {
                    next();
                    return {PrintStmt{parseExpression()}};
                }
                if (peek().isWord("json")) {
                    next();
                    return parseJson();
                }
                if (peek().isWord("struct") || isUnnamed()) return {StructStmt{parseStruct()}};
                if (peek().isWord("enum")) return {EnumStmt{parseEnum()}};
                if (peek().isWord("while")) {
                    next();
                    DepthGuard guard(*this);
                    WhileStmt loop;
                    parseHeader(loop.header, Mode::Loop);
                    const size_t known = mentioned.order.size();
                    loop.body = parseBody();
                    loop.fresh = forget(known);
                    if (!current) {
                        const auto shared = [&](const Path& path) { return globals.count(path.name) > 0; };
                        loop.fresh.erase(std::remove_if(loop.fresh.begin(), loop.fresh.end(), shared), loop.fresh.end());
                    }
                    return {std::move(loop)};
                }
                if (peek().isWord("if")) {
                    next();
                    IfStmt branches;
                    parseBranch(branches, true);
                    bool last = false;
                    while (peek().isWord("else")) {
                        if (last) fail("前面的 else 没有条件，其后不能再有 else");
                        next();
                        if (peek().isWord("if")) next();  // else if 与 else 相同
                        last = tokens[index - 1].isWord("else") && peek().is("{") && !isSetCondition();
                        parseBranch(branches, !last);
                    }
                    return {std::move(branches)};
                }
                if (peek().isWord("else")) fail("else 前面没有对应的 if");
                if (peek().isWord("unbind")) {
                    next();
                    ExprPtr target = parseExpression();
                    auto* path = std::get_if<Path>(&target->node);
                    if (!path) throw Error(target->location, "unbind 后应为变量，或变量中的一项，如 unbind a.k");
                    return {BindStmt{std::move(*path), nullptr}};
                }
                if (peek().isWord("switch")) return parseSwitch();
                if (peek().is("↓") && switchCases > 0) return parseFall();
                if (peek().is("*") || peek().is("**")) return parsePointerAssign();
                if (peek().isWord("unsafe") || peek().isWord("unique") || peek().isWord("weak")) {
                    // 后接 *、另一个声明词，或“变量名后接 = / 语句结尾”才是声明；否则是普通标识符（如名为 unique 的方法、变量）
                    const Token& after = peek(1);
                    const bool decl = after.is("*") || after.is("**") || after.isWord("unsafe") || after.isWord("unique") || after.isWord("weak") ||
                                      (isVariable(after) && (peek(2).is("=") || endsStatement(2)));
                    if (decl) return parsePtrDecl(peek().isWord("unsafe") ? 1 : peek().isWord("unique") ? 2 : 3);
                }
                if (peek().isWord("delete") && isVariable(peek(1))) return parseDelete();
                if (!isVariable(peek())) {
                    // 5→a 这样的语句以值开头，此外只写一个值没有意义
                    const Token& first = peek();
                    bool value = first.kind == TokenKind::Number || first.kind == TokenKind::String || isFlow(first) || isArrow(first);
                    for (const char* symbol : {"(", "[", "{", "@", "-"}) value = value || first.is(symbol);
                    value = value || first.isWord("meta") || first.isWord("extern");
                    if (!value) fail("此处应为语句");
                    const bool isExtern = first.isWord("extern");
                    ExprPtr flow = parseExpression();
                    // →a↑ 和 (a←→b)↑ 会修改变量
                    bool arrows = (isFlow(first) || first.is("(")) && (std::holds_alternative<ArrowExpr>(flow->node) ||
                                                                       std::holds_alternative<AccessExpr>(flow->node));
                    if (auto* call = std::get_if<CallExpr>(&flow->node)) {  // meta{x}.member("c").call(5)
                        call->call->statement = true;
                        return {ExprStmt{std::move(flow)}};
                    }
                    if (isExtern && std::holds_alternative<LiteralExpr>(flow->node)) throw Error(first.location, "extern 的结果要放入变量，如 x=extern \"cpp\"{...}");
                    if (!arrows && !std::holds_alternative<FlowExpr>(flow->node) && !std::holds_alternative<PairExpr>(flow->node)) {
                        throw Error(first.location, "此处应为语句");
                    }
                    return {ExprStmt{std::move(flow)}};
                }

                if (inits == 0 && isDefinition()) return parseDefinition();
                if (typeLength() > 0) return parseTyped();
                if (isPlainCall()) return {ExprStmt{parsePlainCall()}};

                if (std::optional<Name> name = leftName()) {
                    Path target = parseLeft(*name);
                    if (peek().is("=")) return parseAssignment(std::move(target));
                    next();
                    return {BindStmt{std::move(target), parseBindSource()}};
                }

                ExprPtr value = parseExpression();
                // 只写一个变量没有任何作用，多半是写漏了
                if (std::holds_alternative<Path>(value->node) || std::holds_alternative<LiteralExpr>(value->node)) fail("此处应为 '='、'↑'、'↓' 或其他运算符");
                if (auto* call = std::get_if<CallExpr>(&value->node)) call->call->statement = true;
                return {ExprStmt{std::move(value)}};
            }

            // ---- 函数 ----

            // offset 处的参数名占用的 token 数。紧挨着的 ↑ 是名字的一部分，规则与左侧相同：x↑ 是 xx
            size_t parameterLength(size_t offset) const {
                if (!isVariable(peek(offset))) return 0;
                size_t length = 1;
                while (peek(offset + length).is("↑") && !peek(offset + length).spaced) {
                    ++length;
                    const Token& after = peek(offset + length);
                    if (!after.spaced && (isVariable(after) || after.kind == TokenKind::Number)) ++length;
                }
                return length;
            }

            // 名字后面是参数和 '{'：dog{、dog a ↑,b ↓{，也可写作 dog(a ↑,b ↓){。
            // strict 为真时每个参数都要有箭头：结构体中没有箭头的名字是另一个成员
            bool isDefinition(size_t i = 1, bool strict = false) const {
                const bool wrapped = peek(i).is("(");
                if (wrapped) ++i;
                while (const size_t length = parameterLength(i)) {
                    if (strict && !isArrow(peek(i + length))) return false;
                    i += length + (isArrow(peek(i + length)) ? 1 : 0);
                    if (!peek(i).is(",")) break;
                    ++i;
                }
                if (wrapped && !peek(i++).is(")")) return false;
                return peek(i).is("{");
            }

            Stmt parseDefinition() {
                if (blocks > 0) fail("函数不能定义在 while、if 的 '{}' 中");
                auto function = std::make_shared<Function>();
                function->name = peek().text;
                function->location = peek().location;
                function->nested = current;
                const bool shared = library && !current;
                if (!shared) define(function->name, {function, nullptr, nullptr, {}}, function->location);
                next();
                const size_t start = index;
                parseFunction(*function);
                if (library) bodies.push_back({function.get(), start, index});
                if (shared) {
                    const size_t inputs = function->parameters.size() - (function->name[0] == '_' ? 0 : function->outputs());
                    if (!(*library)[function->name].emplace(inputs, function.get()).second || (!basic && sharedLibrary<true>().count(function->name))) {
                        throw Error(function->location, "标准库的函数 '" + function->name + "' 重复");
                    }
                }
                return {FunctionStmt{std::move(function)}};
            }

            // 标准库的函数中，只直接传给函数的参数不必复制，如 array(x)、find(x,y)
            bool isViewed(const std::string& name, const FunctionBody& body) const {
                std::vector<bool> open;  // 各层括号是否属于这样的函数
                size_t i = body.begin;
                while (!tokens[i].is("{")) ++i;
                for (; i < body.end; ++i) {
                    const Token& token = tokens[i];
                    if (token.is("(")) {
                        const Token& before = tokens[i - 1];
                        open.push_back(!token.spaced && isVariable(before) && !tokens[i - 2].is(".") && !mayWrite(before.text, countArguments(i)));
                    } else if (token.is(")") && !open.empty()) {
                        open.pop_back();
                    } else if (token.kind == TokenKind::Word && token.text == name) {
                        const bool alone = (tokens[i - 1].is("(") || tokens[i - 1].is(",")) && (tokens[i + 1].is(")") || tokens[i + 1].is(","));
                        if (open.empty() || !open.back() || !alone) return false;
                    }
                }
                return true;
            }

            // position 处的括号中有几个参数
            size_t countArguments(size_t position) const {
                size_t count = tokens[position + 1].is(")") ? 0 : 1;
                int depth = 0;
                for (size_t i = position;; ++i) {
                    const Token& token = tokens[i];
                    if (token.is("(") || token.is("[") || token.is("{")) ++depth;
                    if (token.is(")") || token.is("]") || token.is("}")) --depth;
                    if (depth == 0) return count;
                    count += depth == 1 && token.is(",");
                }
            }

            // 标准库内部的函数可以写出输出参数，从而修改传入的变量；省略输出参数时不会
            bool mayWrite(const std::string& name, size_t count) const {
                if (name[0] != '_' || findLibrary(name)) return false;
                const auto* found = findShared(name);
                return !found || std::any_of(found->begin(), found->end(), [&](const auto& entry) { return entry.first == count && entry.second->outputs() > 0; });
            }

            // 函数中的变量默认是局部的；外面在此之前声明过 global 的除外
            void inheritGlobals(Function& function) const {
                if (!current) {
                    function.outer = globals;
                    return;
                }
                function.outer = current->outer;
                function.captured = current->captured;
                for (const std::string& name : current->statics) function.captured[name] = current;
            }

            // 名字之后的参数和函数体
            void parseFunction(Function& target) {
                Function* function = &target;
                function->library = library;
                const bool wrapped = accept("(");
                while (isVariable(peek())) {
                    Name scanned = scanName();
                    if (!scanned.error.empty()) fail(scanned.error);
                    std::string name = std::move(scanned.text);
                    for (const Function::Parameter& parameter : function->parameters) {
                        if (parameter.name == name) fail("参数 '" + name + "' 重复");
                    }
                    rejectEnum(name, peek().location);
                    index += scanned.length;
                    if (!isArrow(peek())) {
                        const std::string hint = scanned.length > 1 ? "；紧挨着名字的 '↑' 是名字的一部分，要用空格隔开" : "";
                        fail("参数 '" + name + "' 后应为 '↓'（输入）或 '↑'（输出）" + hint);
                    }
                    if (!peek().spaced) fail("参数与 '" + peek().text + "' 之间要有空格，如 " + name + " " + peek().text);
                    variables.insert(name);
                    function->parameters.push_back({std::move(name), next().is("↑"), false});
                    accept(",");
                }
                if (wrapped) expect(")");
                DepthGuard guard(*this);
                inheritGlobals(*function);
                for (const Function::Parameter& parameter : function->parameters) {
                    function->outer.erase(parameter.name);
                    function->captured.erase(parameter.name);
                }
                function->owner = structure;
                Function* outerFunction = std::exchange(current, function);
                Scope* outerScope = std::exchange(scope, newScope(scope));
                const int outerBlocks = std::exchange(blocks, -1);  // 函数体本身不算
                Mentioned outerMentioned = std::exchange(mentioned, {});
                for (const Function::Parameter& parameter : function->parameters) mention(parameter.name, function->location);
                function->body = parseBody();
                mentioned = std::move(outerMentioned);
                blocks = outerBlocks;
                scope = outerScope;
                current = outerFunction;
            }

            // h j=h.Dog、p.q x=p.q()：值须属于这个类型。省略值时是枚举的第一项，或新建的实例
            Stmt parseTyped() {
                size_t length = 0;
                const Entity type = entityAt(0, length);
                index += length;
                const Location location = peek().location;
                AssignStmt assign;
                if (std::optional<Name> name = leftName()) {
                    Path target = parseLeft(*name);
                    if (!target.segments.empty()) fail("带类型的声明中应为变量名");
                    if (!peek().is("=")) fail("带类型的声明只能用 '=' 赋值");
                    assign = std::get<AssignStmt>(parseAssignment(std::move(target)).node);
                } else {
                    const Name plain = scanName();
                    if (!plain.error.empty()) fail(plain.error);
                    assign.target = parseLeft(plain);
                    if (!endsStatement()) fail("带类型的声明中，变量后应为 '='");
                }
                assign.value = typedValue(type, std::move(assign.value), location);
                return {std::move(assign)};
            }

            ExprPtr typedValue(const Entity& type, ExprPtr value, Location location) const {
                if (value) return makeExpr(location, TypedExpr{std::move(value), type.structure.get(), type.enumeration.get()});
                if (type.enumeration) return makeExpr(location, LiteralExpr{Value{Enum{type.enumeration.get(), 0}}});
                auto call = std::make_shared<Call>();
                call->name = type.structure->name;
                call->location = location;
                call->structure = type.structure.get();
                return makeExpr(location, CallExpr{std::move(call)});
            }

            // enum h{Dog,Cat=5}，没有名字时各项可直接使用
            std::shared_ptr<EnumType> parseEnum() {
                if (blocks > 0 || inits > 0) fail("枚举不能定义在 while、if 中");
                next();
                auto type = std::make_shared<EnumType>();
                const Location location = peek().location;
                if (!peek().is("{")) {
                    if (!isVariable(peek())) fail("enum 后应为枚举的名字或 '{'");
                    type->name = next().text;
                    if (scope->structure) {
                        const StructDef* outer = scope->structure;
                        for (const auto& nested : outer->structs)
                            if (nested->name == type->name) throw Error(location, "结构体 '" + type->name + "' 已定义");
                        for (const auto& nested : outer->enums)
                            if (nested->name == type->name) throw Error(location, "枚举 '" + type->name + "' 已定义");
                        for (const StructDef::Field& field : outer->fields)
                            if (field.name == type->name) throw Error(location, "'" + type->name + "' 已是结构体的成员");
                        if (outer->findOwn(type->name)) throw Error(location, "'" + type->name + (outer != module && !outer->isModule ? "' 已是结构体的成员" : "' 已是函数的名字"));
                    }
                    define(type->name, {nullptr, nullptr, type, {}}, location);
                }
                expect("{");
                long long value = 0;
                bool overflow = false;
                while (!accept("}")) {
                    if (accept(",") || accept(";")) continue;
                    if (!isVariable(peek())) fail("此处应为枚举的一项");
                    const Token& token = next();
                    if (findMember(*type, token.text)) throw Error(token.location, "枚举中的 '" + token.text + "' 重复");
                    if (accept("=")) {
                        const Location start = peek().location;
                        ExprPtr expr = parseExpression();
                        auto* literal = std::get_if<LiteralExpr>(&expr->node);
                        auto* number = literal ? std::get_if<long long>(&literal->value.data) : nullptr;
                        if (!number) throw Error(start, "枚举的值必须是整数");
                        value = *number;
                        overflow = false;
                    }
                    if (overflow) throw Error(token.location, "枚举的值超出64位范围");
                    type->members.push_back({token.text, value});
                    if (type->name.empty()) define(token.text, {nullptr, nullptr, type, type->members.size() - 1}, token.location);
                    overflow = __builtin_add_overflow(value, 1, &value);
                }
                if (type->members.empty()) throw Error(location, "枚举至少要有一项");
                return type;
            }

            // ---- 结构体 ----

            // g=struct{...}，与 struct g{...} 相同；也可继承：g=struct↑j{...}
            bool isUnnamed() const {
                return isVariable(peek()) && peek(1).is("=") && peek(2).isWord("struct") && (peek(3).is("{") || peek(3).is("↑"));
            }

            // struct j{a ↑;b ↓=5;↑ get r ↑{r=b}}，struct p↑j{get↑ r ↑{r=1}}，或 isUnnamed 的写法
            std::shared_ptr<StructDef> parseStruct() {
                if (blocks > 0 || inits > 0) fail("结构体不能定义在 while、if 中");
                const bool unnamed = isUnnamed();
                if (!unnamed) next();
                if (!isVariable(peek())) fail(peek().is("{") ? "没有名字的结构体写作 名字=struct{...}" : "struct 后应为结构体的名字");
                auto definition = std::make_shared<StructDef>();
                definition->name = peek().text;
                definition->init.name = peek().text;
                definition->library = definition->init.library = library;
                definition->init.location = peek().location;
                if (scope->structure) {  // 合并声明同一模块的后续文件里重名时 define 看不到前一个，在此一并检查
                    const StructDef* outer = scope->structure;
                    for (const auto& nested : outer->structs)
                        if (nested->name == definition->name) throw Error(peek().location, "结构体 '" + definition->name + "' 已定义");
                    for (const auto& nested : outer->enums)
                        if (nested->name == definition->name) throw Error(peek().location, "'" + definition->name + "' 已是枚举的名字");
                    for (const StructDef::Field& field : outer->fields)
                        if (field.name == definition->name) throw Error(peek().location, "'" + definition->name + "' 已是结构体的成员");
                    if (outer->findOwn(definition->name)) throw Error(peek().location, "'" + definition->name + (outer != module && !outer->isModule ? "' 已是结构体的成员" : "' 已是函数的名字"));
                }
                define(definition->name, {nullptr, definition, nullptr, {}}, peek().location);
                index += unnamed ? 3 : 1;
                if (accept("↑")) {
                    size_t length = 0;
                    const Entity base = entityAt(0, length);
                    if (!base.structure || base.isModule()) fail("'↑' 后应为已定义的结构体");
                    if (!base.structure->complete) fail("结构体 '" + base.structure->name + "' 还没有定义完，不能继承它");
                    definition->base = base.structure;
                    index += length;
                }
                expect("{");
                parseMembers(*definition);
                expect("}");
                return definition;
            }

            // 各个成员，到 '}' 或文件结尾为止
            void parseMembers(StructDef& definition) {
                DepthGuard guard(*this);
                const StructDef* outerStructure = std::exchange(structure, &definition);
                Scope* outerScope = std::exchange(scope, newScope(scope, &definition));
                definition.init.owner = structure;
                inheritGlobals(definition.init);
                bool isPublic = false;  // 在两行单独的 ↑ 之间
                while (!peek().is("}") && peek().kind != TokenKind::End) {
                    if (!accept(";") && !accept(",")) parseMember(definition, isPublic);
                }
                if (&definition == module && peek().is("}")) fail("多余的 '}'");
                structure = outerStructure;
                scope = outerScope;
                definition.complete = true;

                std::set<std::string> visible;
                for (const StructDef* part = &definition; part; part = part->base.get()) {
                    for (const StructDef::Field& field : part->fields) {
                        if (field.isPublic || part == &definition) visible.insert(field.name);
                    }
                }
                definition.init.members = visible;
                for (const auto& method : definition.methods) setMembers(*method, visible);
            }

            // 路径中任何一层被 unimport 失效时报错，如 unimport std.hello 之后写 std.hello.f()
            void checkRemovedPath(const std::string& first, const Path& path, Location location) const {
                for (const Scope* part = scope; part; part = part->parent)
                    if (part->removed.count(first)) throw Error(location, "'" + first + "' 已被 unimport，不能使用");
                std::string dotted = first;
                for (const Segment& segment : path.segments) {
                    if (segment.kind != Segment::Word) break;
                    dotted += "." + segment.text;
                    for (const Scope* part = scope; part; part = part->parent)
                        if (part->removedPaths.count(dotted)) throw Error(location, "'" + dotted + "' 已被 unimport，不能使用");
                }
            }

            // 从当前词向前按 token 逐层查点分路径（方法调用的那一段在取值段中一带而过，只有这里看得到），如 hello.hello() 查 hello 与 hello.hello
            void checkRemovedAhead() const {
                if (!isVariable(peek())) return;
                std::string dotted = peek().text;
                for (const Scope* part = scope; part; part = part->parent)
                    if (part->removed.count(dotted)) throw Error(peek().location, "'" + dotted + "' 已被 unimport，不能使用");
                for (size_t step = 0; peek(step + 1).is(".") && peek(step + 2).kind == TokenKind::Word; step += 2) {
                    dotted += "." + peek(step + 2).text;
                    for (const Scope* part = scope; part; part = part->parent)
                        if (part->removedPaths.count(dotted)) throw Error(peek(step + 2).location, "'" + dotted + "' 已被 unimport，不能使用");
                }
            }

            // ---- 模块 ----

            // import 几何、import "lib/几何.rp"，或另起名字：g=import 几何
            // import std.hello、import std.hello as hello、g=import std.hello：按全名导入命名模块
            bool isImport() const {
                return peek().isWord("import") || (isVariable(peek()) && peek(1).is("=") && peek(2).isWord("import") &&
                                                     peek(2).location.line == peek().location.line);
            }

            static std::vector<std::string> splitModulePath(const std::string& dotted) {
                std::vector<std::string> parts;
                for (size_t begin = 0;;) {
                    const size_t dot = dotted.find('.', begin);
                    parts.push_back(dotted.substr(begin, dot - begin));
                    if (dot == std::string::npos) return parts;
                    begin = dot + 1;
                }
            }

            static std::string joinModulePath(const std::vector<std::string>& parts, size_t count) {
                std::string text;
                for (size_t i = 0; i < count; ++i) {
                    if (i) text += '.';
                    text += parts[i];
                }
                return text;
            }

            // 文件像不像模块文件、且最外层声明了根模块 root，如 module std{...}；顶层写着语句的是主程序，不能按模块解析
            static bool declaresModule(const std::filesystem::path& path, const std::string& root) {
                std::ifstream input(path, std::ios::binary);
                if (!input) return false;
                const std::vector<Token> tokens = tokenize(std::string{std::istreambuf_iterator<char>(input), {}});
                int depth = 0;
                bool declared = false;
                for (size_t i = 0; i + 1 < tokens.size(); ++i) {
                    const Token& token = tokens[i];
                    if (token.is("(") || token.is("[") || token.is("{")) ++depth;
                    if (token.is(")") || token.is("]") || token.is("}")) --depth;
                    if (depth == 0 && token.isWord("module") && tokens[i + 1].kind == TokenKind::Word && tokens[i + 1].text == root) declared = true;
                    if (depth == 0 && (token.isWord("print") || token.isWord("while") || token.isWord("if") || token.isWord("else") ||
                                       token.isWord("json") || token.isWord("global") || token.isWord("bind") || token.isWord("unbind") || token.isWord("delete")))
                        return false;
                }
                return declared;
            }

            // 把一个按路径找到的模块文件接成全名链上的一环，如 std/hello.rp 接到 std.hello；中间的环节按需建立空模块
            void attachModuleFile(const std::string& dotted, const std::shared_ptr<StructDef>& definition, const std::string& variable) {
                const std::vector<std::string> parts = splitModulePath(dotted);
                std::shared_ptr<StructDef> parent;
                for (size_t i = 0; i + 1 < parts.size(); ++i) {
                    const std::string prefix = joinModulePath(parts, i + 1);
                    auto [entry, inserted] = modules->named.try_emplace(prefix);
                    if (inserted) {
                        auto created = std::make_shared<StructDef>();
                        created->name = created->init.name = parts[i];
                        created->isModule = true;
                        created->modulePath = prefix;
                        created->init.location = {1, 1, 0};
                        entry->second = created;
                        if (i == 0) {
                            const std::string var = "import @" + parts[0];
                            modules->namedVariable[parts[0]] = var;
                            modules->pending.push_back({StructStmt{created}});
                            AssignStmt create;
                            create.target = Path{var, {}, {1, 1, 0}};
                            create.value = typedValue({nullptr, created, nullptr, {}}, nullptr, {1, 1, 0});
                            modules->pending.push_back({std::move(create)});
                        } else {
                            parent->structs.push_back(created);
                            parent->fields.push_back({parts[i], true});
                            parent->init.members.insert(parts[i]);
                            for (const auto& method : parent->methods) method->members.insert(parts[i]);
                            AssignStmt assign;
                            assign.target = Path{parts[i], {}, {1, 1, 0}};
                            assign.value = typedValue({nullptr, created, nullptr, {}}, nullptr, {1, 1, 0});
                            parent->init.body.push_back({std::move(assign)});
                        }
                    }
                    parent = entry->second;
                }
                definition->isModule = true;
                definition->modulePath = dotted;
                modules->named[dotted] = definition;
                if (parts.size() == 1) {
                    modules->namedVariable[dotted] = variable;
                    return;
                }
                bool field = false;
                for (const StructDef::Field& candidate : parent->fields) field = field || candidate.name == parts.back();
                if (!field) {
                    parent->structs.push_back(definition);
                    parent->fields.push_back({parts.back(), true});
                    parent->init.members.insert(parts.back());
                    for (const auto& method : parent->methods) method->members.insert(parts.back());
                    AssignStmt assign;
                    assign.target = Path{parts.back(), {}, {1, 1, 0}};
                    assign.value = typedValue({nullptr, definition, nullptr, {}}, nullptr, {1, 1, 0});
                    parent->init.body.push_back({std::move(assign)});
                }
            }

            // 让全名 dotted 的命名模块已注册：查项目文件、import 所在目录下的候选文件（a/b/c.rp、a/b.rp、a.rp）、声明了 module 首段的同目录文件
            // 一个模块的内容可以散在多个文件中，所以找的时候项目文件、候选文件、同目录声明了同名模块的文件要全部载入后才判定，判定之前不能见一个就停
            bool ensureNamed(const std::string& dotted, Location location) {
                if (!modules || modules->named.count(dotted)) return modules && modules->named.count(dotted);
                const std::vector<std::string> parts = splitModulePath(dotted);
                std::error_code error;
                for (const std::filesystem::path& path : modules->files) {
                    if (std::filesystem::equivalent(path, modules->sources[file].name, error)) break;
                    if (modules->loaded.count(std::filesystem::canonical(path, error))) continue;
                    load(path, location);
                }
                const std::filesystem::path directory = std::filesystem::path(modules->sources[file].name).parent_path();
                const Module* leaf = nullptr;
                for (size_t count = parts.size(); count > 0; --count) {
                    std::filesystem::path candidate = directory;
                    for (size_t i = 0; i < count; ++i) candidate /= parts[i];
                    candidate += ".rp";
                    if (!std::filesystem::is_regular_file(candidate, error)) continue;
                    const Module& loaded = load(candidate, location);
                    if (loaded.structure && loaded.structure->name == parts.back()) leaf = &loaded;
                }
                const std::filesystem::path folder = directory.empty() ? std::filesystem::path(".") : directory;
                std::optional<Error> failure;
                for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
                    if (it->path().extension() != ".rp" || std::filesystem::equivalent(it->path(), modules->sources[file].name, error)) continue;
                    if (!declaresModule(it->path(), parts[0])) continue;
                    try {
                        load(it->path(), location);
                    } catch (const Error& caught) {
                        if (!failure) failure = caught;
                    }
                }
                if (modules->named.count(dotted)) return true;
                if (!leaf) {
                    if (failure) throw *failure;
                    return false;
                }
                attachModuleFile(dotted, leaf->structure, leaf->variable);
                return true;
            }

            // 导入的每一层都须是导出的（升）：std.hello 中的 hello 须在 std 中写作 升 module hello
            void validatePublicChain(const std::vector<std::string>& parts, Location location) const {
                const StructDef* definition = modules->named.at(parts[0]).get();
                std::string prefix = parts[0];
                for (size_t i = 1; i < parts.size(); ++i) {
                    const StructDef::Field* field = nullptr;
                    for (const StructDef::Field& candidate : definition->fields)
                        if (candidate.name == parts[i]) field = &candidate;
                    const StructDef* nested = nullptr;
                    for (const auto& candidate : definition->structs)
                        if (candidate->name == parts[i]) nested = candidate.get();
                    if (!field || !field->isPublic || !nested)
                        throw Error(location, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入");
                    definition = nested;
                    prefix += "." + parts[i];
                }
            }

            // 把根模块 name 绑到当前作用域；allowExisting 时同文件重复声明或声明后导入不报错
            void bindNamedRoot(const std::string& name, Location location, bool allowExisting) {
                const std::string& variable = modules->namedVariable.at(name);
                const auto existing = scope->names.find(name);
                if (existing != scope->names.end() && existing->second.variable == variable) {
                    if (implicit.erase(name)) return;
                    if (allowExisting) return;
                }
                if (existing != scope->names.end() && existing->second.isModule() && implicit.count(name)) {
                    scope->names.erase(existing);
                    implicit.erase(name);
                }
                define(name, {nullptr, modules->named.at(name), nullptr, {}, variable}, location);
                globals.insert(variable);
                if (module) module->init.outer.insert(variable);
            }

            // 把全名 dotted 的模块以 name 绑定；根模块直接用它的实例变量，子模块生成一条从根实例取值的语句
            void bindNamedPath(const std::string& dotted, const std::string& tag, Location location) {
                const std::vector<std::string> parts = splitModulePath(dotted);
                const std::string& rootVariable = modules->namedVariable.at(parts[0]);
                std::string variable = rootVariable;
                if (parts.size() > 1) {
                    variable = "import @" + dotted;
                    if (modules->views.insert(variable).second) {
                        Path path{rootVariable, {}, location};
                        for (size_t i = 1; i < parts.size(); ++i) path.segments.push_back({Segment::Word, parts[i]});
                        AssignStmt assign;
                        assign.target = Path{variable, {}, location};
                        assign.value = makeExpr(location, std::move(path));
                        modules->pending.push_back({std::move(assign)});
                    }
                }
                define(tag, {nullptr, modules->named.at(dotted), nullptr, {}, variable}, location);
                globals.insert(variable);
                if (module) module->init.outer.insert(variable);
            }

            void parseImport() {
                if (blocks > 0 || inits > 0 || current || structure != module || !modules) fail("import 只能写在文件的最外层");
                const Location location = peek().location;
                std::string name;
                if (isVariable(peek())) {
                    name = next().text;
                    next();
                }
                next();
                if (peek().kind == TokenKind::String) {
                    const Token target = next();
                    if (target.text.empty()) throw Error(target.location, "import 后应为模块的名字，或加引号的路径");
                    if (peek().isWord("as")) {
                        if (!name.empty()) throw Error(peek().location, "导入已起了名字，不能再写 as 别名");
                        next();
                        if (!isVariable(peek())) fail("as 后应为别名");
                        name = next().text;
                    }
                    std::filesystem::path path(target.text);
                    if (path.extension() != ".rp") path += ".rp";
                    if (name.empty()) {
                        name = path.stem().string();
                        const std::vector<Token> words = tokenize(name);
                        if (words.size() != 2 || !isVariable(words[0]) || words[0].text != name) {
                            throw Error(target.location, "'" + name + "' 不能作名字，应写作 名字=import \"" + target.text + "\"");
                        }
                    }
                    useModule(name, load(std::filesystem::path(modules->sources[file].name).parent_path() / path, target.location), location);
                    return;
                }
                if (!isVariable(peek())) fail("import 后应为模块的名字，或加引号的路径");
                std::vector<std::string> parts{next().text};
                while (peek().is(".") && isVariable(peek(1))) {
                    next();
                    parts.push_back(next().text);
                }
                if (peek().isWord("as")) {
                    if (!name.empty()) throw Error(peek().location, "导入已起了名字，不能再写 as 别名");
                    next();
                    if (!isVariable(peek())) fail("as 后应为别名");
                    name = next().text;
                }
                const std::string dotted = joinModulePath(parts, parts.size());
                if (parts.size() == 1) {
                    // 单个名字先按同目录的文件处理（未声明 module 时一个文件就是一个模块）
                    const std::filesystem::path candidate =
                        std::filesystem::path(modules->sources[file].name).parent_path() / (parts[0] + ".rp");
                    if (std::filesystem::is_regular_file(candidate)) {
                        useModule(name.empty() ? parts[0] : name, load(candidate, location), location);
                        return;
                    }
                    if (ensureNamed(dotted, location)) {
                        if (name.empty()) bindNamedRoot(parts[0], location, false);
                        else bindNamedPath(dotted, name, location);
                        return;
                    }
                    useModule(name.empty() ? parts[0] : name, load(candidate, location), location);  // 找不到时给出原来的报错
                    return;
                }
                if (!ensureNamed(dotted, location)) throw Error(location, "找不到模块 " + dotted);
                validatePublicChain(parts, location);
                if (name.empty()) bindNamedRoot(parts[0], location, false);
                else bindNamedPath(dotted, name, location);
            }

            // unimport hello：此后 hello 失效；unimport hello.hello：只让内层的 hello 失效，外层的其他成员仍可用
            bool isUnimport() const { return peek().isWord("unimport") && isVariable(peek(1)); }

            // module 名{...} 的形态才算模块声明；其余位置的 module 仍是普通变量名
            bool isModuleDecl() const { return peek().isWord("module") && isVariable(peek(1)) && peek(2).is("{"); }

            void parseUnimport() {
                if (blocks > 0 || inits > 0 || current || structure != module || !modules) fail("unimport 只能写在文件的最外层");
                next();
                if (!isVariable(peek())) fail("unimport 后应为导入的名字");
                const Location location = peek().location;
                std::vector<std::string> parts{next().text};
                while (peek().is(".") && isVariable(peek(1))) {
                    next();
                    parts.push_back(next().text);
                }
                if (parts.size() == 1) {
                    for (Scope* part = scope; part; part = const_cast<Scope*>(part->parent)) {
                        auto found = part->names.find(parts[0]);
                        if (found == part->names.end()) continue;
                        if (!found->second.isModule()) throw Error(location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
                        part->names.erase(found);
                        part->removed.insert(parts[0]);
                        return;
                    }
                    throw Error(location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
                }
                const Entity root = find(parts[0], scope);
                if (!root.isModule()) throw Error(location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
                const StructDef* definition = root.structure.get();
                std::string prefix = parts[0];
                for (size_t i = 1; i < parts.size(); ++i) {
                    bool exists = definition->findOwn(parts[i]) != nullptr;
                    for (const auto& nested : definition->structs) exists = exists || nested->name == parts[i];
                    for (const auto& nested : definition->enums) exists = exists || nested->name == parts[i];
                    for (const StructDef::Field& field : definition->fields) exists = exists || field.name == parts[i];
                    const StructDef* nested = nullptr;
                    for (const auto& candidate : definition->structs)
                        if (candidate->name == parts[i]) nested = candidate.get();
                    if (!exists) throw Error(location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                    if (!nested && i + 1 < parts.size()) throw Error(location, "'" + prefix + "." + parts[i] + "' 中没有 '" + parts[i + 1] + "'，不能 unimport");
                    if (nested) definition = nested;
                    prefix += "." + parts[i];
                }
                scope->removedPaths.insert(joinModulePath(parts, parts.size()));
            }

            // module std{...}：在文件中声明命名模块 std，多个文件声明同一个模块是往里续写；parent 不为空时是内嵌的子模块，如 std 中的 hello
            void parseModuleDecl(StructDef* parent, bool isPublic) {
                if (!modules) fail("module 只能写在模块中");
                next();  // module
                if (!isVariable(peek())) fail("module 后应为模块的名字");
                const Token nameToken = next();
                const std::string& name = nameToken.text;
                expect("{");
                const std::string path = parent ? parent->modulePath + "." + name : name;
                auto [entry, inserted] = modules->named.try_emplace(path);
                std::shared_ptr<StructDef> definition;
                if (inserted) {
                    definition = std::make_shared<StructDef>();
                    definition->name = definition->init.name = name;
                    definition->isModule = true;
                    definition->modulePath = path;
                    definition->init.location = nameToken.location;
                    entry->second = definition;
                } else {
                    definition = entry->second;
                }
                if (parent) {
                    if (inserted) {
                        for (const auto& nested : parent->structs)
                            if (nested->name == name) throw Error(nameToken.location, "'" + name + "' 已是结构体 \"" + parent->name + "\" 的成员");
                        for (const auto& nested : parent->enums)
                            if (nested->name == name) throw Error(nameToken.location, "'" + name + "' 已是结构体 \"" + parent->name + "\" 的成员");
                        for (const StructDef::Field& field : parent->fields)
                            if (field.name == name) throw Error(nameToken.location, "'" + name + "' 与模块的变量重复");
                        if (parent->findOwn(name)) throw Error(nameToken.location, "'" + name + "' 与模块的函数重复");
                        parent->structs.push_back(definition);
                        parent->fields.push_back({name, isPublic});
                        AssignStmt assign;
                        assign.target = Path{name, {}, nameToken.location};
                        assign.value = typedValue({nullptr, definition, nullptr, {}}, nullptr, nameToken.location);
                        parent->init.body.push_back({std::move(assign)});
                    } else {
                        for (StructDef::Field& field : parent->fields)
                            if (field.name == name) field.isPublic = field.isPublic || isPublic;
                    }
                } else {
                    if (inserted) {
                        const std::string variable = "import @" + name;
                        modules->namedVariable[name] = variable;
                        modules->pending.push_back({StructStmt{definition}});
                        AssignStmt create;
                        create.target = Path{variable, {}, nameToken.location};
                        create.value = typedValue({nullptr, definition, nullptr, {}}, nullptr, nameToken.location);
                        modules->pending.push_back({std::move(create)});
                    }
                    bindNamedRoot(name, nameToken.location, true);
                }
                definition->complete = false;
                const std::set<std::string> outer = definition->init.outer;
                try {
                    parseMembers(*definition);
                } catch (...) {
                    if (inserted) {
                        modules->named.erase(path);
                        if (!parent) modules->namedVariable.erase(name);
                    }
                    throw;
                }
                definition->init.outer.insert(outer.begin(), outer.end());
                expect("}");
            }

            // 项目中的文件不必写 import；一个文件能使用排在它前面的，主程序能使用全部
            std::set<std::string> implicit;
            void importFiles() {
                if (!modules) return;
                std::error_code error;
                for (const std::filesystem::path& path : modules->files) {
                    if (std::filesystem::equivalent(path, modules->sources[file].name, error)) return;
                    const auto entry = modules->loaded.find(std::filesystem::canonical(path, error));
                    if (entry != modules->loaded.end() && !entry->second.structure) continue;  // 是它在导入这个文件
                    const Module& loaded = load(path, {1, 1, static_cast<int>(file)});
                    useModule(path.stem().string(), loaded, {1, 1, static_cast<int>(file)});
                    implicit.insert(path.stem().string());
                }
            }

            void useModule(const std::string& name, const Module& loaded, Location location) {
                const auto existing = scope->names.find(name);
                if (existing != scope->names.end() && existing->second.variable == loaded.variable && implicit.erase(name)) return;  // 项目中的文件又写了 import
                define(name, {nullptr, loaded.structure, nullptr, {}, loaded.variable}, location);
                // 此后定义的函数都能使用
                globals.insert(loaded.variable);
                if (module) module->init.outer.insert(loaded.variable);
            }

            // 每个文件只解析一次
            const Module& load(const std::filesystem::path& path, Location location) {
                const std::string name = path.lexically_normal().string();
                std::error_code error;
                if (!std::filesystem::is_regular_file(path, error)) throw Error(location, "找不到模块 " + name);
                auto [entry, inserted] = modules->loaded.try_emplace(std::filesystem::canonical(path, error));
                Module& loaded = entry->second;
                if (!inserted) {
                    if (!loaded.structure) throw Error(location, "模块 " + name + " 正在导入，不能互相导入");
                    return loaded;
                }
                if (modules->sources.size() >= maxFiles) throw Error(location, "导入的模块过多");
                std::ifstream input(path, std::ios::binary);
                if (!input) throw Error(location, "无法打开模块 " + name);
                read(loaded, path, name, {std::istreambuf_iterator<char>(input), {}}, location);
                return loaded;
            }

            void read(Module& loaded, const std::filesystem::path& path, const std::string& name, std::string text, Location location) {
                const size_t index = modules->sources.size();
                modules->sources.push_back({name, std::move(text)});
                DepthGuard guard(*this);
                Parser parser(*modules, index);
                parser.depth = depth;
                auto structure = parser.runModule(path.stem().string());

                // 源码中不可能写出这样的变量名
                loaded.variable = "import " + std::to_string(index);
                AssignStmt create;
                create.target = Path{loaded.variable, {}, location};
                create.value = typedValue({nullptr, structure, nullptr, {}}, nullptr, location);
                modules->pending.push_back({StructStmt{structure}});
                modules->pending.push_back({std::move(create)});
                loaded.structure = std::move(structure);
            }

            // 当前位置是模块的成员，如 几何.面积：返回保存模块实例的变量
            std::string moduleVariable() const { return peek(1).is(".") ? find(peek().text, scope).variable : ""; }

            // 函数及其中定义的函数里可以直接使用的结构体变量，与参数同名的除外
            static void setMembers(Function& function, const std::set<std::string>& visible) {
                function.members = visible;
                for (const Function::Parameter& parameter : function.parameters) function.members.erase(parameter.name);
                for (const Stmt& stmt : function.body) {
                    if (auto* nested = std::get_if<FunctionStmt>(&stmt.node)) setMembers(*nested->function, function.members);
                }
            }

            // 可见性写在左侧：↑ a、↑ get r ↑{}，↑ 是公有，↓ 是私有，都不写则由 section 决定；变量也可写在右侧：a ↑。
            // 单独一行的 ↑ 使 section 反转。紧挨着名字的 ↑ 是重写基结构体的函数
            void parseMember(StructDef& definition, bool& section) {
                if (isUnimport()) {
                    if (&definition != module) fail("unimport 只能写在文件的最外层");
                    parseUnimport();
                    return;
                }
                if (isImport()) return parseImport();
                bool isPublic = section;
                const bool leading = isArrow(peek());
                if (leading) {
                    const Token& arrow = next();
                    isPublic = arrow.is("↑");
                    if (peek().location.line != arrow.location.line || peek().is("}")) {
                        if (!isPublic) throw Error(arrow.location, "单独一行的只能是 '↑'");
                        section = !section;
                        return;
                    }
                    if ((peek().isWord("struct") || peek().isWord("enum") || isUnnamed()) && !isPublic) {
                        throw Error(arrow.location, "定义在结构体中的结构体和枚举总是公有的");
                    }
                }
                if (isModuleDecl()) {
                    if (&definition == module) return parseModuleDecl(nullptr, isPublic);
                    if (!definition.isModule) fail("module 只能写在模块中");
                    return parseModuleDecl(&definition, isPublic);
                }
                if (peek().isWord("struct") || isUnnamed()) {
                    definition.structs.push_back(parseStruct());
                    return;
                }
                if (peek().isWord("enum")) {
                    definition.enums.push_back(parseEnum());
                    return;
                }
                Entity type;
                if (typeLength() > 0 && !isDefinition(1, true)) {  // h kind ↑=h.Cat；`名字 参数{` 是函数定义（如模块里与模块同名的函数），优先按函数不按类型声明
                    size_t length = 0;
                    type = entityAt(0, length);
                    index += length;
                }
                if (peek().is("(") && !type && &definition != module) {
                    if (leading && !isPublic) fail("重载的运算符总是公有的");
                    return parseOperator(definition);
                }
                if (!isVariable(peek())) {
                    if (&definition == module) fail("此处应为模块的成员：变量、函数、结构体、枚举或 import");
                    fail(peek().isWord("global") ? "global 不能用于结构体的变量" : "此处应为结构体的成员");
                }
                const Token& token = next();
                const std::string& name = token.text;
                rejectEnum(name, token.location);
                if (auto it = scope->names.find(name); it != scope->names.end()) {
                    throw Error(token.location, "'" + name + "' 已是" + describe(it->second) + "的名字");
                }
                const auto sameLine = [&] { return peek().location.line == tokens[index - 1].endLine; };
                const bool overriding = peek().is("↑") && !peek().spaced;
                if (overriding) {
                    if (!isDefinition(1, true)) {
                        fail("名字与 '↑' 之间要有空格，如 " + name + " ↑；'a↑{...}' 是重写基结构体的函数 a");
                    }
                    next();
                }
                const bool function = isDefinition(0, true) && (sameLine() || peek().is("{"));
                if (!function && !leading && isArrow(peek()) && sameLine()) {
                    isPublic = next().is("↑");
                    if (peek().is("{")) {
                        const std::string arrow = tokens[index - 1].text;
                        throw Error(token.location, "函数的可见性写在左侧，如 " + arrow + " " + name + "{...}");
                    }
                }

                const Function* inherited = nullptr;
                const StructDef::Field* baseField = nullptr;
                for (const StructDef* part = definition.base.get(); part; part = part->base.get()) {
                    if (!inherited) inherited = part->findOwn(name);
                    for (const StructDef::Field& field : part->fields) {
                        if (field.name == name) baseField = &field;
                    }
                }

                if (!function) {
                    for (const StructDef::Field& field : definition.fields) {
                        if (field.name == name) throw Error(token.location, "变量 '" + name + "' 重复");
                    }
                    if (baseField) throw Error(token.location, "基结构体中已有变量 '" + name + "'");
                    definition.fields.push_back({name, isPublic});
                    variables.insert(name);
                    if (!peek().is("=") && !type) return;
                    Function* outerFunction = std::exchange(current, &definition.init);
                    AssignStmt assign;
                    assign.target = Path{name, {}, token.location};
                    const bool outerMember = std::exchange(inMember, true);
                    if (peek().is("=")) assign = std::get<AssignStmt>(parseAssignment(std::move(assign.target)).node);
                    inMember = outerMember;
                    current = outerFunction;
                    if (type) {
                        if (!assign.value && type.structure && !type.structure->complete) {
                            throw Error(token.location, "'" + name + "' 会使结构体无限地包含自身；去掉类型即可，它最初是 0");
                        }
                        assign.value = typedValue(type, std::move(assign.value), token.location);
                    }
                    definition.init.body.push_back({std::move(assign)});
                    return;
                }
                if (type) throw Error(token.location, "函数前面不能写类型");

                if (definition.findOwn(name)) throw Error(token.location, "函数 '" + name + "' 重复");
                if (overriding && !inherited && !baseField) {
                    throw Error(token.location, "没有可以重写的函数 '" + name + "'；公有函数写作 '↑ " + name + "{...}'");
                }
                if (!overriding && inherited) {
                    throw Error(token.location, "基结构体中已有函数 '" + name + "'，重写时写作 '" + name + "↑{...}'");
                }
                auto method = std::make_shared<Function>();
                method->name = name;
                method->location = token.location;
                method->isPublic = !overriding ? isPublic : inherited ? inherited->isPublic : baseField->isPublic;
                if (overriding && leading && method->isPublic != isPublic) {
                    throw Error(token.location, "重写的函数沿用基结构体中的可见性，'" + name + "' 是" + (method->isPublic ? "公有" : "私有") + "的");
                }
                definition.methods.push_back(method);
                parseFunction(*method);
            }

            // 重载运算符：(+) o ↓,r ↑{}，(↓) n ↓{}，([]) r ↑{}。它是以 "(+)" 为名字的公有函数，由运算调用。
            // 取负没有输入，名字是 "(-x)"
            void parseOperator(StructDef& definition) {
                const Location location = next().location;
                std::string symbol;
                while (!peek().is(")") && peek().kind == TokenKind::Symbol && !peek().is("{")) symbol += next().text;
                if (symbol == "/↑") symbol = "//";
                if (symbol == "*↑") symbol = "**";
                static const std::set<std::string> binary = {"+", "-", "*", "/", "//", "%", "**", "==", "!=", "<", "<=", ">", ">="};
                static const std::set<std::string> flows = {"→", "←", "→→", "←←", "→→→", "←←←"};
                const std::string arrow = symbol.substr(0, std::string("↑").size());
                bool vertical = arrow == "↑" || arrow == "↓";
                for (size_t i = 0; vertical && i < symbol.size(); i += arrow.size()) vertical = symbol.compare(i, arrow.size(), arrow) == 0;
                const bool index = symbol == "[]";
                const bool operation = binary.count(symbol) > 0;
                if (!vertical && !index && !operation && !flows.count(symbol)) {
                    throw Error(location, "括号中应为可以重载的运算符，如 (+)、(==)、(↓)、(→)、([])");
                }
                expect(")");

                const bool overriding = peek().is("↑") && !peek().spaced;
                if (overriding) next();
                if (!isDefinition(0, true)) fail("重载的写法是 (" + symbol + ") 参数{...}，参数后要有 '↓' 或 '↑'");
                size_t inputs = 0;
                for (size_t i = 0; !peek(i).is("{"); ++i) inputs += peek(i).is("↓");
                if (symbol == "-" && inputs == 0) symbol = "-x";
                const std::string name = "(" + symbol + ")";

                const StructDef* introduced = nullptr;
                if (definition.findOwn(name)) throw Error(location, "函数 '" + name + "' 重复");
                const bool inherited = findMethod(definition.base.get(), name, introduced);
                if (overriding && !inherited) throw Error(location, "基结构体中没有 '" + name + "'，不能重写");
                if (!overriding && inherited) throw Error(location, "基结构体中已有 '" + name + "'，重写时写作 '" + name + "↑ 参数{...}'");

                auto method = std::make_shared<Function>();
                method->name = name;
                method->location = location;
                method->isPublic = true;
                definition.methods.push_back(method);
                parseFunction(*method);
                const bool unary = index || symbol == "-x";
                if (unary && inputs > 0) throw Error(location, "'" + name + "' 没有输入参数");
                if (operation && !unary && inputs != 1) throw Error(location, "'" + name + "' 应有一个输入参数，即右侧的值");
                if ((operation || unary) && method->outputs() == 0) throw Error(location, "'" + name + "' 应有输出参数，如 r ↑，作为运算的结果");
                if (inputs > 1) throw Error(location, "'" + name + "' 最多有一个输入参数，即右侧的值");
            }

            // 结构体的函数中直接写名字时可以用到的函数；introduced 为最初声明它的结构体
            static const Function* findMethod(const StructDef* type, const std::string& name, const StructDef*& introduced) {
                const Function* found = nullptr;
                for (const StructDef* part = type; part; part = part->base.get()) {
                    const Function* method = part->findOwn(name);
                    if (!method) continue;
                    if (!found) found = method;
                    introduced = part;
                }
                return found;
            }

            // 基结构体的私有变量在派生结构体中不可见；当作局部变量容易出错，因此报告
            void checkName(const std::string& name, Location location) const {
                rejectEnum(name, location);
                if (!structure) return;
                if (current) {
                    for (const Function::Parameter& parameter : current->parameters) {
                        if (parameter.name == name) return;
                    }
                }
                for (const StructDef* part = structure->base.get(); part; part = part->base.get()) {
                    for (const StructDef::Field& field : part->fields) {
                        if (field.name == name && !field.isPublic) {
                            throw Error(location, "'" + name + "' 是基结构体 " + part->name + " 的私有变量");
                        }
                    }
                }
            }

            // dog(…)，左括号紧挨着名字
            bool isCall() const {
                return isVariable(peek()) && peek(1).is("(") && !peek(1).spaced && !isWrapped() && !isArrowGroup(1);
            }

            // 单独成句时可省略括号：dog x,5,y；这样才知道参数的个数，因此函数须已在前面定义
            bool isPlainCall() const {
                const Function* function = plainFunction(peek().text);
                if (!function) return false;
                const Token& after = peek(1);
                const bool sameLine = after.location.line == peek().location.line;
                if (function->parameters.empty()) return endsStatement(1);
                if (!sameLine || !after.spaced || after.is("{") || after.isWord("bind")) return false;
                if (after.is("-")) return !peek(2).spaced;
                if (after.kind == TokenKind::Word) return true;
                return after.kind == TokenKind::Number || after.kind == TokenKind::String || after.is("(") || after.is("[") || after.is("@");
            }

            const Function* plainFunction(const std::string& name) const {
                const StructDef* introduced = nullptr;
                if (const Function* method = findMethod(structure, name, introduced)) return method;
                return find(name, scope).function.get();
            }

            std::shared_ptr<Call> makeCall(const Token& name) {
                auto call = std::make_shared<Call>();
                call->name = name.text;
                call->location = name.location;
                call->inside = structure;
                return call;
            }

            ExprPtr parsePlainCall() {
                const Token& name = next();
                const size_t count = plainFunction(name.text)->parameters.size();
                auto call = makeCall(name);
                call->statement = true;
                for (size_t i = 0; i < count; ++i) {
                    if (i > 0) expect(",");
                    call->args.push_back(parseExpression());
                }
                calls.push_back({call, scope});
                return makeExpr(name.location, CallExpr{std::move(call)});
            }

            ExprPtr parseCall() {
                DepthGuard guard(*this);
                for (const Scope* part = scope; part; part = part->parent)
                    if (part->removed.count(peek().text)) throw Error(peek().location, "'" + peek().text + "' 已被 unimport，不能使用");
                auto call = makeCall(next());
                parseArguments(*call);
                Location location = call->location;
                calls.push_back({call, scope});
                return parseSuffix(makeExpr(location, CallExpr{std::move(call)}));
            }

            // 名字后的 .dog(…)
            bool isMethod(size_t offset = 0) const {
                return peek(offset).is(".") && peek(offset + 1).kind == TokenKind::Word && peek(offset + 2).is("(") &&
                       !peek(offset + 2).spaced && !isArrowGroup(offset + 2);
            }

            // 从当前变量开始的 x.k.dog(…)
            bool isMethodPath() const { return isVariable(peek()) && isMethod(pathLength()); }

            // 值后面的取值和函数调用
            ExprPtr parseSuffix(ExprPtr value) {
                DepthGuard guard(*this);
                const Location start = value->location;
                while (true) {
                    // x.specialize("T"=int)(5)
                    if (auto* made = std::get_if<CallExpr>(&value->node); made && peek().is("(") && !peek().spaced && !isArrowGroup(0) &&
                                                                          made->call->method && made->call->base &&
                                                                          (made->call->name == "specialize" || made->call->name == "member")) {
                        auto call = makeCall(peek());
                        call->name = "call";
                        call->method = true;
                        call->base = std::move(value);
                        parseArguments(*call);
                        const Location location = call->location;
                        value = makeExpr(location, CallExpr{std::move(call)});
                        continue;
                    }
                    if (isMethod()) {
                        next();
                        auto call = makeCall(next());
                        call->method = true;
                        call->base = std::move(value);
                        auto* path = std::get_if<Path>(&call->base->node);
                        const Entity named = path && path->segments.empty() ? find(path->name, scope) : Entity{};
                        for (const StructDef* part = structure; named.structure && part; part = part->base.get()) {
                            if (part == named.structure.get()) call->fixed = part;
                        }
                        if (call->fixed) call->base = nullptr;
                        parseArguments(*call);
                        calls.push_back({call, scope});
                        const Location location = call->location;
                        value = makeExpr(location, CallExpr{std::move(call)});
                        continue;
                    }
                    Path access{"", {}, peek().location};
                    parseSegments(access);
                    if (access.segments.empty()) return value;
                    value = makeExpr(start, AccessExpr{std::move(value), std::move(access)});
                }
            }

            void parseArguments(Call& call) {
                expect("(");
                const bool outer = std::exchange(inTuple, false);
                Nesting nesting(parentheses);
                if (!peek().is(")")) {
                    do {
                        const bool named = peek().kind == TokenKind::String && peek(1).is("=");
                        if (named || !call.names.empty()) {
                            if (!named) fail("按名字传入的参数之后，其余参数也要写名字");
                            if (peek().text.empty()) fail("参数的名字不能为空");
                            call.names.resize(call.args.size());
                            call.names.push_back(next().text);
                            next();
                        }
                        call.args.push_back(call.method && call.name == "specialize" && isCppType() ? parseCppType() : parseExpression());
                    } while (accept(","));
                }
                inTuple = outer;
                expect(")");
            }

            // specialize 的参数以 C++ 的类型名开头时，直接写类型，如 int、unsigned long、std::vector<int>；其他的是普通的表达式
            bool isCppType() const {
                static const std::set<std::string> names = {"void", "bool", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "const", "string"};
                if (peek().kind != TokenKind::Word) return false;
                if (names.count(peek().text) > 0) return true;
                return peek().text == "std" && peek(1).is(":") && peek(2).is(":");
            }

            ExprPtr parseCppType() {
                const Location location = peek().location;
                std::string type;
                for (int depth = 0; depth > 0 || !(peek().is(",") || peek().is(")"));) {
                    if (peek().kind == TokenKind::End) fail("缺少 ')'");
                    for (const char* symbol : {"<", "(", "["}) depth += peek().is(symbol);
                    for (const char* symbol : {">", ")", "]"}) depth -= peek().is(symbol);
                    if (peek().spaced && !type.empty()) type += ' ';
                    type += next().text;
                }
                return makeExpr(location, LiteralExpr{Value{std::move(type)}});
            }

            // y(5) 中的 y 不是函数的名字，而是放着函数的变量
            bool callsVariable(const Call& call, const Scope& scope) const {
                if (call.method || call.structure || call.fixed || variables.count(call.name) == 0) return false;
                const StructDef* introduced = nullptr;
                const Entity entity = find(call.name, &scope);
                if (findMethod(call.inside, call.name, introduced) || entity.function || entity.structure || entity.enumeration || entity.isModule()) return false;
                const bool shared = (library || call.name[0] != '_') && (findLibrary(call.name) || findShared(call.name));
                return !shared;
            }

            void resolveCall(Call& call, const Scope& scope) const {
                if (callsVariable(call, scope)) {  // 与 y.call(5) 相同
                    call.base = makeExpr(call.location, Path{std::exchange(call.name, "call"), {}, call.location});
                    call.method = true;
                }
                if (!call.names.empty() && !call.method) {
                    throw Error(call.location, "按名字传入参数只能用于 x.函数(...) 和 f.call(...)");
                }
                if (call.structure) {
                    create(call, *call.structure);
                    return;
                }
                // 在结构体的函数中定义的同名函数更近
                bool local = false;
                for (const Scope* part = &scope; !call.method && part && !part->structure; part = part->parent) {
                    local = local || part->names.count(call.name);
                }
                if (call.fixed || (!call.method && !(local && call.inside))) {
                    const StructDef* introduced = nullptr;
                    const Function* method = findMethod(call.fixed ? call.fixed : call.inside, call.name, introduced);
                    if (method && !method->isPublic && introduced != call.inside) {
                        throw Error(call.location, "'" + call.name + "' 是基结构体 " + introduced->name + " 的私有函数");
                    }
                    if (call.fixed && !method) throw Error(call.location, "结构体 " + call.fixed->name + " 没有函数 '" + call.name + "'");
                    if (method) call.method = true;
                }
                if (call.method) return;  // 参数在执行时检查
                const Entity entity = find(call.name, &scope);
                if (entity.isModule()) throw Error(call.location, "'" + call.name + "' 是模块，不能调用");
                if (entity.structure) {
                    create(call, *entity.structure);
                    return;
                }
                if (entity.enumeration) throw Error(call.location, "'" + call.name + "' 是" + describe(entity) + "，不能调用");
                if (!entity.function) {
                    resolveLibrary(call);
                    return;
                }
                const Function& function = *entity.function;
                if (function.owner && function.owner != call.inside) {
                    throw Error(call.location, "函数 '" + call.name + "' 属于结构体 " + function.owner->name + " 的实例，不能在另一个结构体中调用");
                }
                const size_t count = function.parameters.size();
                const size_t outputs = function.outputs();
                if (call.args.size() != count && call.args.size() != count - outputs) {
                    std::string message = "函数 '" + call.name + "' 需要 " + std::to_string(count) + " 个参数";
                    if (outputs > 0) message += "，省略输出参数时为 " + std::to_string(count - outputs) + " 个";
                    throw Error(call.location, message);
                }
                if (outputs == 0 && !call.statement) throw Error(call.location, "函数 '" + call.name + "' 没有输出参数，不能作为值");
                call.function = &function;
                if (call.omitsOutputs()) return;
                for (size_t i = 0; i < count; ++i) {
                    if (function.parameters[i].output && !std::holds_alternative<Path>(call.args[i]->node)) {
                        throw Error(call.args[i]->location, "输出参数 '" + function.parameters[i].name + "' 处必须是变量");
                    }
                }
            }

            // 标准库的函数总是只传入输入参数。以 _ 开头的只在标准库内使用，全部参数都要写出，或省略全部输出参数
            void resolveLibrary(Call& call) const {
                const auto* found = findShared(call.name);
                const LibraryFunction* native = library || call.name[0] != '_' ? findLibrary(call.name) : nullptr;
                const bool known = found && (library || call.name[0] != '_');
                if (!known && !native) throw Error(call.location, "没有定义函数 '" + call.name + "'");

                // max(1,2,3) 即 max([1,2,3])
                if ((call.name == "max" || call.name == "min") && call.args.size() > 1) {
                    ArrayExpr items{std::move(call.args)};
                    call.args.clear();
                    call.args.push_back(makeExpr(call.location, std::move(items)));
                }
                const size_t count = call.args.size();
                size_t least = native ? native->least : count + 1;
                size_t most = native ? native->inputs.size() : 0;
                if (native && count >= least && count <= most) {
                    call.library = native;
                    return;
                }
                if (known) {
                    if (!native) least = found->begin()->first;
                    for (const auto& [inputs, function] : *found) {
                        least = std::min(least, inputs);
                        most = std::max(most, inputs);
                        if (count != inputs && !(call.name[0] == '_' && count == inputs - function->outputs())) continue;
                        call.function = function;
                        return;
                    }
                }
                std::string message = "函数 '" + call.name + "' 需要 " + std::to_string(least);
                if (most != least) message += " 到 " + std::to_string(most);
                throw Error(call.location, message + " 个参数");
            }

            // 按输入参数个数区分的各个同名函数，没有时为空。基本的部分中没有的，才去解析其余的部分
            const std::map<size_t, const Function*>* findShared(const std::string& name) const {
                const auto find = [&](const Library& functions) {
                    const auto found = functions.find(name);
                    return found == functions.end() ? nullptr : &found->second;
                };
                if (library) {
                    if (const auto* found = find(*library)) return found;
                    if (basic) return nullptr;
                }
                if (const auto* found = find(sharedLibrary<true>())) return found;
                return library ? nullptr : find(sharedLibrary<false>());
            }

            // 第一次用到时解析，之后各个程序共用。内容在 Library 目录中：各文件先登记其中的 extern "cpp" 块，
            // 再拼成一份一次解析（函数体在全部声明登记完后才解析，所以基本库内部可以互相调用，与清单次序无关）
            template <bool isBasic>
            static const Library& sharedLibrary() {
                static const auto parsed = [] {
                    auto result = std::make_unique<std::pair<Library, Program>>();
                    const std::filesystem::path directory = libraryDirectory();
                    std::string joined;
                    std::vector<std::pair<std::string, std::string>> originals;  // 路径、原文（出错时定位用）
                    std::vector<int> starts;                                     // 各文件在拼成的一份中的起始行
                    int line = 1;
                    for (const std::string& file : isBasic ? basicLibraryFiles : extraLibraryFiles) {
                        const std::filesystem::path path = directory / file;
                        std::ifstream input(path, std::ios::binary);
                        if (!input) throw std::logic_error("找不到标准库文件 " + path.string() + "，可以用环境变量 RP_LIBRARY_DIR 指定 Library 目录");
                        std::string source{std::istreambuf_iterator<char>(input), {}};
                        const std::string cleaned = registerLibraryText(source, directory.string(), isBasic ? 1 : 2);
                        originals.push_back({path.string(), source});
                        starts.push_back(line);
                        int lines = 0;
                        for (const char c : cleaned) lines += c == '\n';
                        joined += cleaned;
                        if (!cleaned.empty() && cleaned.back() != '\n') {
                            joined += '\n';
                            ++lines;
                        }
                        line += lines;
                    }
                    try {
                        Parser parser(joined, &result->first);
                        parser.basic = isBasic;
                        result->second = parser.run();
                    } catch (const Error& error) {
                        // 拼成的一份里的行号换算回出错的那个文件
                        size_t at = 0;
                        for (size_t i = 0; i < starts.size(); ++i) if (starts[i] <= error.location.line) at = i;
                        const Error located{{error.location.line - starts[at] + 1, error.location.column, 0}, error.what()};
                        std::ostringstream message;
                        report(message, {{originals[at].first, originals[at].second}}, located);
                        throw std::logic_error(message.str());
                    }
                    return result;
                }();
                return parsed->first;
            }

            static void create(Call& call, const StructDef& type) {
                if (!call.args.empty()) throw Error(call.location, "建立结构体写作 " + call.name + "()，不带参数");
                call.structure = &type;
            }

            Program parseBody() {
                Nesting nesting(blocks);
                expect("{");
                Program body = parseStatements();
                expect("}");
                return body;
            }

            void parseBranch(IfStmt& stmt, bool conditional) {
                DepthGuard guard(*this);
                IfStmt::Branch branch;
                if (conditional) parseHeader(branch.header, Mode::Branch);
                branch.body = parseBody();
                stmt.branches.push_back(std::move(branch));
            }

            // 当前的 '{' 是条件开头的集合而不是代码块，如 {x}-s=={,}：与它配对的 '}' 之后还有运算符或代码块
            bool startsWithSet() const {
                int open = 0;
                size_t i = 0;
                do {
                    if (peek(i).is("{")) ++open;
                    if (peek(i).is("}")) --open;
                    if (peek(i++).kind == TokenKind::End) return false;
                } while (open > 0);
                const Token& after = peek(i);
                if (after.location.line != tokens[index + i - 1].location.line) return false;
                if (isArrow(after) || isFlow(after)) return true;
                static const std::set<std::string> symbols = {"{", ")", "+", "-", "*", "=", "==", "!=", "<", ">", "<=", ">="};
                return after.kind == TokenKind::Symbol && symbols.count(after.text) > 0;
            }

            // else 后的 '{' 可能是代码块，其后另有语句，如 else{a=1} -5→b；能连成条件并且后面还有代码块时才是条件
            bool isSetCondition() {
                if (!startsWithSet()) return false;
                const size_t start = index;
                const size_t known = mentioned.order.size();
                const bool outer = inTuple;
                bool condition = false;
                mode = Mode::Branch;
                try {
                    parseExpression();
                    condition = peek().is("{");
                } catch (const Error&) {
                }
                mode = Mode::Normal;
                inTuple = outer;
                index = start;
                forget(known);
                return condition;
            }

            // 括号包住了整个循环头，如 while(a=1){...}；outer 为外面已有的层数
            bool isWrappedHeader(size_t outer) const {
                int open = 0;
                for (size_t i = 0; peek(i).kind != TokenKind::End; ++i) {
                    if (peek(i).is("(")) ++open;
                    if (peek(i).is(")")) --open;
                    if (open > 0) continue;
                    if (i == 0) return false;
                    for (; outer > 0; --outer) {
                        if (!peek(++i).is(")")) return false;
                    }
                    return peek(i + 1).is("{");
                }
                return false;
            }

            // 尝试解析 "初始化;"，不是初始化时退回原处。返回其中的语法错误，确定有初始化时才需要报告
            std::optional<Error> parseInit(Header& header) {
                const size_t start = index;
                const size_t known = mentioned.order.size();
                const bool outer = inTuple;
                Nesting nesting(inits);
                std::optional<Error> error;
                bool declaring = false;  // 条件中不会有 global，因此它的错误可以直接报告
                this->header = &header;
                try {
                    while (!peek().is("{") && !peek().is(")") && !peek().isWord("while") && !peek().isWord("if") &&
                           peek().kind != TokenKind::End) {
                        if (accept(";")) {
                            this->header = nullptr;
                            return std::nullopt;
                        }
                        if (accept(",")) continue;
                        const bool global = declaring = peek().isWord("global");
                        const bool complete = global && parseGlobal();
                        declaring = false;
                        if (complete) continue;
                        header.init.push_back(parseStatement());
                        header.once.push_back(global);
                    }
                } catch (const Error& caught) {
                    if (declaring) throw;
                    error = caught;
                }
                this->header = nullptr;
                mode = Mode::Normal;
                inTuple = outer;
                index = start;
                forget(known);
                header = {};
                return error;
            }

            void parseHeader(Header& header, Mode mode) {
                size_t wrapped = 0;
                for (; isWrappedHeader(wrapped); ++wrapped) next();
                std::optional<Error> initError = parseInit(header);
                for (; isWrappedHeader(wrapped); ++wrapped) next();
                if ((peek().is("{") && !startsWithSet()) || peek().is(")")) fail("缺少条件");

                Range& range = header.range;
                if (mode == Mode::Loop && isVariable(peek()) && !isWrapped()) {
                    Name name = scanName();
                    if (peek(pathLength(name.length)).is(":")) {
                        if (!name.error.empty()) fail(name.error);
                        range.name = parseLeft(name);
                        next();
                    }
                }

                std::optional<Nesting> nesting;
                if (wrapped > 0) nesting.emplace(parentheses);
                this->mode = mode;
                ExprPtr first = parseExpression();
                if (mode == Mode::Loop && isFlow(peek())) {
                    range.bounds.push_back(std::move(first));
                    while (isFlow(peek())) {
                        next();
                        requireRightSide();
                        range.forward.push_back(tokens[index - 1].is("→"));
                        range.bounds.push_back(parseExpression());
                    }
                } else if (range.name) {
                    fail("循环变量的 ':' 后应为范围，如 a:0→10");
                } else {
                    header.condition = std::move(first);
                    checkCondition(*header.condition);
                }
                this->mode = Mode::Normal;
                if (initError && peek().is(";")) throw *initError;
                for (; wrapped > 0; --wrapped) expect(")");
            }

            // 刚读过条件中的 → 或 ←
            void requireRightSide() const {
                const Token& arrow = tokens[index - 1];
                if (peek().is("{") || peek().is(")")) throw Error(arrow.location, "条件中的 '" + arrow.text + "' 缺少右侧");
            }

            // 星号加路径，返回时 stars 是星的个数（** 记 2）
            Path parseStarPath(int& stars) {
                stars = 0;
                while (peek().is("*") || peek().is("**")) {
                    stars += peek().is("**") ? 2 : 1;
                    next();
                }
                if (!isVariable(peek()) && !isWrapped()) fail("* 后应为变量名");
                Path path = parsePath();
                path.stars = stars;
                return path;
            }

            // *p=…（写到堆上）或 *p;（只登记堆变量）
            Stmt parsePointerAssign() {
                int stars = 0;
                Path target = parseStarPath(stars);
                if (peek().is("=")) return parseAssignment(std::move(target));
                if (peek().is(";") || endsStatement()) {
                    if (peek().is(";")) next();
                    return {DeclStmt{std::move(target)}};
                }
                fail("*a 语句应为 '*a = 表达式' 或 '*a;'");
            }

            // unsafe **p; 或 unsafe *p=…：登记堆变量，真正的分配等到赋值、读取或写入时（kind: 1=unsafe, 2=unique, 3=weak）
            // 写几个 * 都一样；unique 不能与 unsafe（或 weak）写在同一声明里
            Stmt parsePtrDecl(int kind) {
                const char* word = kind == 1 ? "unsafe" : kind == 2 ? "unique" : "weak";
                next();  // 吃掉声明词
                if (kind != 1 && peek().isWord("unsafe")) fail(std::string(word) + " 不能与 unsafe 同时声明");
                if (kind == 1 && peek().isWord("unique")) fail("unique 不能与 unsafe 同时声明");
                if (kind == 1 && peek().isWord("weak")) fail("weak 不能与 unsafe 同时声明");
                if (kind == 2 && peek().isWord("weak")) fail("unique 不能与 weak 同时声明");
                if (kind == 3 && peek().isWord("unique")) fail("weak 不能与 unique 同时声明");
                Path target;
                if (peek().is("*") || peek().is("**")) {
                    int stars = 0;
                    target = parseStarPath(stars);
                } else {
                    if (!isVariable(peek()) && !isWrapped()) fail(std::string(word) + " 后应为变量名");
                    target = parsePath();
                }
                if (kind == 1) target.unsafe = true;
                else if (kind == 2) target.unique = true;
                else target.weak = true;
                if (peek().is("=")) {
                    if (target.stars == 0) target.stars = 1;  // unsafe p=… 与 *p=… 相同
                    return parseAssignment(std::move(target));
                }
                if (peek().is(";") || endsStatement()) {
                    if (peek().is(";")) next();
                    return {DeclStmt{std::move(target)}};
                }
                fail(std::string(word) + " 语句应为 '" + word + " *a;' 或 '" + word + " *a = 表达式'");
            }

            // delete p;：释放指针，之后再给 p 赋值会重新分配；p 从未声明时无事发生
            Stmt parseDelete() {
                next();  // 吃掉 delete
                Path target = parsePath();
                if (!peek().is(";") && !endsStatement()) fail("delete 语句应为 'delete 变量;'");
                if (peek().is(";")) next();
                return {DeleteStmt{std::move(target)}};
            }

            Stmt parseAssignment(Path target) {
                Token equals = next();
                ExprPtr value;
                bool reset = peek().location.line != equals.location.line || peek().kind == TokenKind::End ||
                             peek().is(";") || peek().is(",") || peek().is("}") || peek().is(":") ||
                             peek().isWord("print") || peek().isWord("json") || peek().isWord("while") ||
                             peek().isWord("if") || peek().isWord("global") || peek().isWord("struct") ||
                             peek().isWord("enum");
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
                if (inHeader() || !isVariable(peek())) return std::nullopt;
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
                checkRemovedAhead();
                const std::string variable = name.length == 1 ? moduleVariable() : "";
                if (variable.empty()) checkName(name.text, peek().location);
                Path path{variable.empty() ? name.text : variable, {}, peek().location};
                mention(path.name, path.location);
                index += name.length;
                parseSegments(path);
                checkRemovedPath(name.text, path, path.location);
                return path;
            }

            ExprPtr parseBindSource() {
                if (peek().isWord("meta") || isMethodPath()) {
                    const Location location = peek().location;
                    ExprPtr member = parseAtom();
                    if (!isMember(*member)) throw Error(location, "bind 后应为变量、数组、对象或 k.member(...)");
                    return member;
                }
                if (isVariable(peek()) && !isStatic()) return makeExpr(peek().location, parsePath());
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
                if (!isWrapped()) {
                    if (std::string variable = moduleVariable(); !variable.empty()) {
                        next();
                        return Path{std::move(variable), {}, location};
                    }
                    checkName(peek().text, location);
                    mention(peek().text, location);
                    return Path{next().text, {}, location};
                }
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
                    if (isMethod(length)) return length;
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
                checkRemovedAhead();
                Path path = parseWord();
                parseSegments(path);
                return path;
            }

            void parseSegments(Path& path) {
                while (true) {
                    if (isMethod()) return;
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
                checkName(name.text, peek().location);
                Path target{name.text, {}, peek().location};
                index += name.length;
                if (peek().is("=")) return parseAssignment(std::move(target));  // json j=f.form()
                if (!peek().is("{") && !peek().is("[")) fail("此处应为 '='、'{' 或 '['");

                if (peek().is("[") || isObject() || peek(1).is(",")) return {AssignStmt{std::move(target), parsePrimary()}};

                // 只有一项时 {} 是包装，有多项时是集合
                const size_t start = index;
                expect("{");
                ExprPtr value = parseExpression();
                if (peek().is(",")) {
                    index = start;
                    return {AssignStmt{std::move(target), parsePrimary()}};
                }
                expect("}");
                return {AssignStmt{std::move(target), std::move(value)}};
            }

            // 一串箭头。symbols 中的 "|" 是括号的位置，两侧的箭头不能合并
            struct Run {
                std::vector<std::string> symbols;
                size_t length = 0;  // 占用的 token 数

                std::string text() const {
                    std::string text;
                    for (const std::string& symbol : symbols) text += symbol;
                    return text;
                }
            };

            // offset 处的括号中只有箭头
            bool isArrowGroup(size_t offset) const {
                int open = 0;
                bool found = false;
                for (size_t i = offset;; ++i) {
                    const Token& token = peek(i);
                    if (i != offset && token.spaced) return false;
                    if (token.is("(")) {
                        ++open;
                    } else if (token.is(")")) {
                        if (--open == 0) return found;
                    } else if (isArrow(token) || isFlow(token)) {
                        found = true;
                    } else {
                        return false;
                    }
                }
            }

            // 从 offset 开始紧挨着的一串箭头，必须与前一个 token 同行
            Run runAt(size_t offset) const {
                Run run;
                if (peek(offset).location.line != tokens[std::min(index + offset, tokens.size()) - 1].endLine) {
                    return run;
                }
                // a=1 ↑ get r ↑{}：成员初值之后，两侧都隔开的是下一个成员的可见性
                if (inMember && parentheses == 0 && isArrow(peek(offset)) && peek(offset).spaced && peek(offset + 1).spaced) return run;
                int open = 0;
                while (run.length == 0 || !peek(offset + run.length).spaced) {
                    const Token& token = peek(offset + run.length);
                    if (inHeader() && open == 0 && isFlow(token)) {
                        const Token& pair = peek(offset + run.length + 1);
                        if (!isFlow(pair) || pair.spaced) break;
                        run.symbols.push_back(token.text);
                        ++run.length;
                        run.symbols.push_back(pair.text);
                        ++run.length;
                        // →→→ 是一个整体，而不是移位后再接范围
                        const Token& third = peek(offset + run.length);
                        if (!third.is(token.text.c_str()) || pair.text != token.text || third.spaced) continue;
                        run.symbols.push_back(third.text);
                        ++run.length;
                        continue;
                    }
                    if (isArrow(token) || isFlow(token)) {
                        run.symbols.push_back(token.text);
                    } else if (token.is("(") && isArrowGroup(offset + run.length)) {
                        ++open;
                        run.symbols.push_back("|");
                    } else if (token.is(")") && open > 0) {
                        --open;
                        run.symbols.push_back("|");
                    } else {
                        break;
                    }
                    ++run.length;
                }
                return run;
            }

            // 单独的 → ← 由 parseExpression 处理，单独的 ←→ →← 由 parsePairs 处理；其他箭头串紧跟左侧的操作数。
            // grouping 为真时考虑分组：a→b↑ 中的 b 已有自己的箭头，所以是 a→ 和 b↑，与 a↑b↑ 一样
            bool isTightRun(size_t offset, bool grouping) {
                std::string run = runAt(offset).text();
                if (run.empty() || run == "←→" || run == "→←") return false;
                if (run != "→" && run != "←") return true;
                if (!grouping || peek(offset + 1).location.line != peek(offset).location.line) return false;
                if (!isVariable(peek(offset + 1))) return false;

                size_t saved = index;
                index += offset + 1;
                bool tight = !(peek().spaced && leftName()) && isTightRun(unitLength(), true);
                index = saved;
                return tight;
            }

            // offset 处是单独的 ←→ 或 →←
            bool isPair(size_t offset) const {
                std::string run = runAt(offset).text();
                return run == "←→" || run == "→←";
            }

            // ←→ 和 →← 优先于其他一切运算：a+b→←c 即 a+(b→←c)，a←→b↑ 即 (a←→b)↑
            ExprPtr parsePairs(ExprPtr first) {
                if (!isPair(0)) return first;
                Location start = first->location;
                bool path = std::holds_alternative<Path>(first->node);
                PairExpr pair{std::move(first), {}};
                while (isPair(0)) {
                    Run run = runAt(0);
                    Location location = peek().location;
                    index += run.length;
                    bool sameLine = peek().location.line == location.line;
                    if (run.text() == "→←") {
                        if (!sameLine || !startsOperand()) throw Error(location, "'→←' 缺少右侧");
                        pair.steps.push_back({false, parseSigned()});
                        path = false;
                        continue;
                    }
                    if (!path) throw Error(location, "'←→' 的左侧必须是变量");
                    // 与 ↑ 链一样不跨行，另起一句的赋值也不是右侧
                    if (!sameLine || !isVariable(peek()) || isCall() || (peek().spaced && leftName())) fail("'←→' 的右侧必须是变量");
                    pair.steps.push_back({true, makeExpr(peek().location, parsePath())});
                }
                return makeExpr(start, std::move(pair));
            }

            // 从当前变量开始的路径及其后的 ←→ →← 占用的 token 数
            size_t unitLength() {
                const size_t start = index;
                index += pathLength();
                while (isPair(0)) {
                    index += runAt(0).length;
                    if (peek().is("-")) next();
                    skipOperand();
                }
                const size_t length = index - start;
                index = start;
                return length;
            }

            void skipOperand() {
                if (isCall()) {
                    next();
                } else if (isVariable(peek())) {
                    index += pathLength();
                    if (!isMethod()) return;
                    index += 2;
                }
                const bool tuple = peek().is("@");
                int open = 0;
                do {
                    const Token& token = next();
                    if (token.is("(") || token.is("[") || token.is("{")) ++open;
                    if (token.is(")") || token.is("]") || token.is("}")) --open;
                } while (peek().kind != TokenKind::End && (open > 0 || (tuple && !peek().is("@"))));
                if (tuple) next();
            }

            // 可带负号的单个操作数
            ExprPtr parseSigned() {
                if (!peek().is("-")) return parseAtom();
                Location location = next().location;
                if (peek().kind == TokenKind::Number) return parseNumber("-");
                ExprPtr operand = parseAtom();
                checkNegate(*operand, location);
                return makeExpr(location, NegateExpr{std::move(operand)});
            }

            // 各项都是变量的元组、配对，可以逐项赋值
            static bool isTargets(const Expr& expr) {
                auto valid = [](const Expr& item) {
                    return std::holds_alternative<Path>(item.node) ||
                           (std::holds_alternative<PairExpr>(item.node) && isTargets(item));
                };
                if (auto* tuple = std::get_if<TupleExpr>(&expr.node)) {
                    return std::all_of(tuple->items.begin(), tuple->items.end(), [&](const ExprPtr& item) { return valid(*item); });
                }
                auto* pair = std::get_if<PairExpr>(&expr.node);
                return pair && valid(*pair->first) &&
                       std::all_of(pair->steps.begin(), pair->steps.end(), [&](const PairExpr::Step& step) { return valid(*step.operand); });
            }

            // 与箭头串分组有关的左侧：变量，或 ←→ →← 得到的元组
            static bool isReference(const Expr& expr) {
                return std::holds_alternative<Path>(expr.node) || std::holds_alternative<PairExpr>(expr.node);
            }

            [[noreturn]] void failUndefined() const {
                fail("这里的箭头无法组合，见 docs/箭头组合.md；可用空格或括号拆开");
            }

            // 从左到右把箭头串分成若干步，能合并的都合并：连续的 ↑、连续的 ↓、→→、←←、←→、→←
            std::vector<int> parseSteps() {
                Run run = runAt(0);
                const std::vector<std::string>& symbols = run.symbols;
                std::vector<int> ops;
                for (size_t i = 0; i < symbols.size();) {
                    const std::string& symbol = symbols[i];
                    size_t count = 1;
                    while (i + count < symbols.size() && symbols[i + count] == symbol) ++count;
                    if (symbol == "↑") {
                        if (count > maxArrows) fail("连续的 '↑' 过多");
                        ops.push_back(static_cast<int>(count));
                    } else if (symbol == "↓") {
                        if (count > maxArrows) fail("连续的 '↓' 过多");
                        ops.push_back(count == 1 ? arrow::down : arrow::fall + static_cast<int>(count));
                    } else if (symbol != "|") {
                        bool right = symbol == "→";
                        bool paired = i + 1 < symbols.size() && symbols[i + 1] == (right ? "←" : "→");
                        if (count > 3) fail("连续四个以上的 '" + symbol + "' 没有意义");
                        if (count == 3) {
                            ops.push_back(right ? arrow::remove : arrow::insert);
                        } else if (count == 2) {
                            ops.push_back(right ? arrow::shiftRight : arrow::shiftLeft);
                        } else if (paired) {
                            ops.push_back(right ? arrow::join : arrow::swap);
                            count = 2;
                        } else {
                            if (inHeader()) fail("条件中单个的 '→'、'←' 不能放在箭头串的括号里");
                            ops.push_back(right ? arrow::right : arrow::left);
                        }
                    }
                    i += count;
                }
                index += run.length;
                return ops;
            }

            // 除最后两项外，每一项都没有右侧，按1运算；最后两项结合，除非链以箭头结尾：
            //   a↑b     => a=a+b
            //   a↑b↑    => a=a+1  b=b+1
            //   a↓↑b↑c  => a=a-1  a=a+1  b=b+c
            // first 是已经解析的左侧；clear 为真时先清空它，即 →a↑
            ExprPtr parseArrowChain(ExprPtr first, bool clear = false) {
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
                    if (clear) step.ops.insert(step.ops.begin(), arrow::clear);
                    clear = false;

                    // 链不跨行；"b↑ a=1" 中的 a 是下一条语句的开头
                    bool sameLine = peek().location.line == step.location.line;
                    // "b↑ f(x)" 中的调用也是下一条语句，"b↑f(x)" 才是右侧
                    if (sameLine && isVariable(peek()) && peek().spaced && !inHeader() && (isCall() || isMethodPath() || isPlainCall())) sameLine = false;
                    const bool constant = sameLine && isStatic();
                    bool path = sameLine && isVariable(peek()) && !constant && !isCall() && !isMethodPath() && !(peek().spaced && leftName());
                    size_t length = path ? unitLength() : 1;
                    if (path && isTightRun(length, true)) {
                        Location location = peek().location;
                        first = parsePairs(makeExpr(location, parsePath()));
                        requireOperand(step);
                        chain.steps.push_back(std::move(step));
                        continue;
                    }

                    const bool horizontal = step.ops.back() == arrow::right || step.ops.back() == arrow::left;
                    const bool element = step.ops.back() == arrow::insert || step.ops.back() == arrow::remove;
                    const Token& after = peek(length);
                    if (path && (inHeader() || (!after.is("=") && !after.isWord("bind")))) {
                        // 箭头优先于点号，因此只取变量本身，后面的 .x 作用于整个结果；
                        // 以 → 或 ← 结尾时与单独的 a→b.x 一致，右侧是完整的路径
                        Location location = peek().location;
                        bool whole = !moduleVariable().empty() || horizontal || element || step.ops.back() == arrow::swap;
                        if (isPair(pathLength())) {
                            step.amount = parsePairs(makeExpr(location, parsePath()));
                        } else {
                            step.amount = makeExpr(location, whole ? parsePath() : parseWord());
                        }
                    } else if (sameLine && (peek().kind == TokenKind::Number || peek().kind == TokenKind::String ||
                                            peek().is("(") || constant || isCall() || isMethodPath() ||
                                            (peek().is("@") && !peek().spaced && !inTuple && horizontal))) {
                        step.amount = parsePairs(parseAtom());
                        if (isTightRun(0, false)) fail("箭头链中间的各项必须是变量");
                    } else if (sameLine && (element || (step.ops.back() >= 0 && peek().is("{"))) && !peek().spaced && startsOperand() &&
                               !isVariable(peek()) && !isBlock()) {
                        // 加入或移除的元素可以是任意值；↑ ↓ 的右侧还可以是集合。条件中的 '{' 则是代码块
                        step.amount = parsePairs(parseSigned());
                        if (!element && isTightRun(0, false)) fail("箭头链中间的各项必须是变量");
                    }
                    requireOperand(step);
                    chain.steps.push_back(std::move(step));

                    ExprPtr result = makeExpr(start, std::move(chain));
                    return parseSuffix(std::move(result));
                }
            }

            void requireOperand(const ArrowStep& step) const {
                bool path = step.amount && std::holds_alternative<Path>(step.amount->node);
                for (size_t i = 0; i < step.ops.size(); ++i) {
                    const int op = step.ops[i];
                    if (op == arrow::insert && (!step.amount || i + 1 < step.ops.size())) {
                        throw Error(step.location, "'←←←' 后应为要加入的元素");
                    }
                    if ((op == arrow::swap || op == arrow::join) && !step.amount) {
                        throw Error(step.location, "'←→' 和 '→←' 缺少右侧");
                    }
                    if (op == arrow::right && step.amount && isTargets(*step.amount)) continue;
                    if ((op == arrow::right || op == arrow::swap) && step.amount && !path) {
                        throw Error(step.location, "'→' 和 '←→' 的右侧必须是变量");
                    }
                }
            }

            // 当前 token 可以开始一个操作数，且不是下一条语句的左侧
            bool startsOperand() const {
                const Token& token = peek();
                if (isVariable(token)) return !(token.spaced && leftName());
                if (token.kind == TokenKind::Number || token.kind == TokenKind::String) return true;
                if (token.is("@")) return !inTuple;  // 元组中的 @ 是它的结尾
                for (const char* symbol : {"(", "[", "{", "-"}) {
                    if (token.is(symbol)) return true;
                }
                return token.isWord("true") || token.isWord("false") || token.isWord("null") || token.isWord("none") || token.isWord("meta") ||
                       token.isWord("extern");
            }

            // 单独的 → ← 优先级最低：a+1→b 即 b=a+1
            ExprPtr parseExpression() {
                Location start = peek().location;
                FlowExpr flow{nullptr, false, {}};
                if (isFlow(peek())) {
                    parsePrefix(flow);
                } else {
                    flow.first = parseBinary(0);
                }
                bool path = std::holds_alternative<Path>(flow.first->node);
                bool targets = isTargets(*flow.first);
                while (true) {
                    std::string run = runAt(0).text();
                    if (run != "→" && run != "←") break;
                    Location location = peek().location;
                    index += runAt(0).length;
                    bool sameLine = peek().location.line == location.line;
                    if (run == "←") {
                        bool operand = sameLine && startsOperand();
                        if (!path && !targets) throw Error(location, "'←' 的左侧必须是变量");
                        if (operand) {
                            flow.steps.push_back({FlowStep::Take, parseBinary(0)});
                            path = std::holds_alternative<Path>(flow.steps.back().operand->node);
                            targets = false;
                        } else {
                            flow.steps.push_back({FlowStep::Clear, nullptr, location});
                        }
                        continue;
                    }

                    if (!sameLine || !startsOperand() || peek().is("{")) {
                        flow.steps.push_back({FlowStep::Nothing, nullptr, location});
                        targets = false;
                        continue;
                    }
                    ExprPtr operand;
                    if (isVariable(peek()) || peek().is("@") || peek().is("(")) operand = parsePairs(parseAtom());
                    if (!operand || !(std::holds_alternative<Path>(operand->node) || isTargets(*operand))) {
                        const bool number = peek().kind == TokenKind::Number;
                        throw Error(location, std::string("'→' 的右侧必须是变量，或各项都是变量的元组") + (number ? "；移动或移位写作 a→→" + peek().text : ""));
                    }
                    if (isTightRun(0, false)) failUndefined();
                    path = std::holds_alternative<Path>(operand->node);
                    targets = false;
                    flow.steps.push_back({FlowStep::Assign, std::move(operand)});
                }
                if (!flow.clear && flow.steps.empty()) return std::move(flow.first);
                return makeExpr(start, std::move(flow));
            }

            // →a 清空 a，←a 没有任何效果；后面还有箭头时接着执行，→a↑ 即 →a;a↑
            void parsePrefix(FlowExpr& flow) {
                if (inHeader()) fail("条件中的 '" + peek().text + "' 缺少左侧");
                if (isArrow(peek(1)) || isFlow(peek(1))) {
                    fail("变量前面只能有一个 '→' 或 '←'；移位写在变量后面，如 a→→、a←←");
                }
                bool clear = next().is("→");
                if (isVariable(peek()) || peek().is("(")) flow.first = parsePairs(parseAtom());
                bool pair = flow.first && std::holds_alternative<PairExpr>(flow.first->node) && isTargets(*flow.first);
                if (!flow.first || !(pair || std::holds_alternative<Path>(flow.first->node))) {
                    fail("前置的 '→'、'←' 后应为变量");
                }
                if (isTightRun(0, true)) {
                    flow.first = parseArrowChain(std::move(flow.first), clear);
                } else if (clear) {
                    flow.clear = true;
                } else {
                    flow.steps.push_back({FlowStep::Nothing, nullptr});  // 没有位置，不执行重载的 →
                }
            }

            // *p=…、**p.x=… 是写指针语句的开头：不当作乘法/乘方续到前面的表达式里（条件中 '=' 是 '=='，不算）
            bool isPointerWriteHere() const {
                if (inHeader()) return false;
                size_t length = 0;
                int depth = 0;
                while (peek(length).is("*") || peek(length).is("**")) {
                    depth += peek(length).is("**") ? 2 : 1;
                    if (depth > 2) return false;
                    ++length;
                }
                if (depth == 0) return false;
                const bool wrapped = peek(length).isWord("variable") && peek(length + 1).is("(") && !peek(length + 1).spaced;
                if (wrapped) {
                    ++length;
                    int open = 0;
                    do {
                        if (peek(length).kind == TokenKind::End) return false;
                        if (peek(length).is("(")) ++open;
                        if (peek(length).is(")")) --open;
                        ++length;
                    } while (open > 0);
                } else {
                    if (!isVariable(peek(length))) return false;
                    ++length;
                }
                return peek(pathLength(length)).is("=");
            }

            const OperatorInfo* operatorHere() const {
                const Token& token = peek();
                if ((token.is("*") || token.is("**")) && isPointerWriteHere()) return nullptr;
                if (inHeader() && token.is("=")) return findOperator(Token{TokenKind::Symbol, "==", token.location, false});
                if (mode == Mode::Branch && isFlow(token) && (!isFlow(peek(1)) || peek(1).spaced)) {
                    return findOperator(Token{TokenKind::Symbol, token.is("→") ? ">" : "<", token.location, false});
                }
                return findOperator(token);
            }

            ExprPtr parseBinary(int minPrecedence) {
                ExprPtr lhs = parseUnary();
                while (true) {
                    const OperatorInfo* info = operatorHere();
                    if (!info || info->precedence < minPrecedence) return lhs;
                    Location location = next().location;
                    BinaryOp op = info->op;
                    if (isFlow(tokens[index - 1])) requireRightSide();
                    // a/↑b：↑ 把 '/' 再重复一次，即 a//b
                    if (op == BinaryOp::Div && accept("↑")) op = BinaryOp::IntDiv;
                    ExprPtr rhs = parseBinary(info->precedence + 1);
                    // 连续的大小比较
                    const OperatorInfo* following = operatorHere();
                    if (info->precedence == comparison && following && following->precedence == comparison) {
                        CompareExpr compare;
                        compare.operands.push_back(std::move(lhs));
                        compare.operands.push_back(std::move(rhs));
                        compare.ops.push_back(op);
                        for (; following && following->precedence == comparison; following = operatorHere()) {
                            compare.ops.push_back(following->op);
                            if (isFlow(next())) requireRightSide();
                            compare.operands.push_back(parseBinary(comparison + 1));
                        }
                        for (size_t i = 0; i + 1 < compare.operands.size(); ++i) {
                            checkBinary(compare.ops[i], *compare.operands[i], *compare.operands[i + 1], location);
                        }
                        lhs = makeExpr(location, std::move(compare));
                        continue;
                    }
                    checkBinary(op, *lhs, *rhs, location);
                    lhs = makeExpr(location, BinaryExpr{op, std::move(lhs), std::move(rhs)});
                }
            }

            ExprPtr parseUnary() {
                if (peek().isWord("new")) {  // 后面能开始一个操作数时才是关键字，否则是名为 new 的变量
                    const Token& after = peek(1);
                    const bool operand = after.kind == TokenKind::Number || after.kind == TokenKind::String || after.kind == TokenKind::Word ||
                                         after.is("(") || after.is("[") || after.is("{") || after.is("@") || after.is("-") || after.is("*") || after.is("**");
                    if (operand) {
                        const Location location = next().location;
                        return makeExpr(location, NewExpr{parseUnary()});
                    }
                }
                if (!peek().is("-")) return parsePower();
                DepthGuard guard(*this);
                Location location = next().location;
                // 负数直接解析，否则无法表示最小的64位整数
                bool alone = !isTightRun(1, false) && !isPair(1) && !isPower(1);
                if (peek().kind == TokenKind::Number && alone) return parseNumber("-");
                ExprPtr operand = parseUnary();
                checkNegate(*operand, location);
                return makeExpr(location, NegateExpr{std::move(operand)});
            }

            // a**b，也可写作 a*↑b
            bool isPower(size_t offset) const {
                return peek(offset).is("**") || (peek(offset).is("*") && peek(offset + 1).is("↑"));
            }

            // 右结合，优先于取负：-2**2 为 -4
            ExprPtr parsePower() {
                int stars = 0;
                while (peek().is("*") || peek().is("**")) {
                    stars += peek().is("**") ? 2 : 1;
                    next();
                }
                ExprPtr base = parsePrimary();
                if (stars > 0) {
                    Path* path = std::get_if<Path>(&base->node);
                    if (!path) fail("* 只能放在变量前面，如 *p");
                    path->stars += stars;
                }
                if (isPointerWriteHere()) return base;  // **p=… 是下一条写指针语句，不当作乘方
                if (!isPower(0)) return base;
                DepthGuard guard(*this);
                Location location = peek().location;
                index += peek().is("**") ? 1 : 2;
                ExprPtr exponent = parseUnary();
                checkBinary(BinaryOp::Pow, *base, *exponent, location);
                return makeExpr(location, BinaryExpr{BinaryOp::Pow, std::move(base), std::move(exponent)});
            }

            ExprPtr parsePrimary() {
                DepthGuard guard(*this);
                ExprPtr atom = parseAtom();
                while (true) {
                    atom = parsePairs(std::move(atom));
                    if (!isTightRun(0, isReference(*atom))) return atom;
                    atom = parseArrowChain(std::move(atom));
                }
            }

            ExprPtr parseAtom() {
                const Token& token = peek();
                if (token.kind == TokenKind::Number) return parseSuffix(parseNumber(""));
                if ((token.isWord("address") || token.isWord("getaddress")) && peek(1).is("(") && !peek(1).spaced) {
                    const bool take = token.isWord("getaddress");  // getaddress：取自身单元的地址；address：把值当指针
                    const Location location = next().location;
                    next();
                    ExprPtr operand = parseExpression();
                    expect(")");
                    return makeExpr(location, AddressExpr{std::move(operand), take});
                }
                if (isCall()) return parseCall();
                if (isStatic()) return parseStatic();
                if (isVariable(token)) return parseSuffix(makeExpr(token.location, parsePath()));
                if (token.is("{")) return parseSuffix(isObject() ? parseObject() : parseSet());
                if (token.is("[")) return parseSuffix(parseArray());
                if (token.is("@")) return parseSuffix(parseTuple());
                if (isArrow(token)) fail("'" + token.text + "' 不能写在变量前面");
                if (isFlow(token)) fail("'" + token.text + "' 不能写在这里");
                if (accept("(")) {
                    const bool outer = std::exchange(inTuple, false);
                    Nesting nesting(parentheses);
                    ExprPtr inner = parseExpression();
                    inTuple = outer;
                    expect(")");
                    return parseSuffix(std::move(inner));
                }

                if (token.isWord("meta")) return parseMeta();
                if (token.isWord("extern")) return parseExtern();
                if (token.isWord("struct")) fail("没有名字的结构体只能写作 名字=struct{...}");

                std::optional<Value> literal;
                if (token.kind == TokenKind::String) literal = Value{token.text};
                if (token.isWord("true")) literal = Value{true};
                if (token.isWord("false")) literal = Value{false};
                if (token.isWord("null")) literal = Value{nullptr};
                if (token.isWord("none")) literal = Value{None{}};
                if (token.isWord("global")) fail("global 只能写在语句的开头；写在条件中时，须在 ';' 之前");
                if (!literal) fail("此处应为表达式");
                next();
                return parseSuffix(makeExpr(token.location, LiteralExpr{std::move(*literal)}));
            }

            // extern "cpp"{…}：C++ 代码，得到其中用 exportrp 导出的函数。"cpp" 后还可以有给编译器的选项
            ExprPtr parseExtern() {
                const Location location = next().location;
                if (peek().kind != TokenKind::String || peek().text != "cpp") fail("extern 后应为 \"cpp\"");
                next();
                const std::string flags = peek().kind == TokenKind::String ? next().text : "";
                expect("{");
                const Token& code = next();
                std::string directory;
                if (modules && !modules->sources[file].name.empty()) {
                    std::error_code error;
                    directory = std::filesystem::absolute(modules->sources[file].name, error).parent_path().string();
                }
                Value value = Native::create(parseCpp(code.text, flags, directory, code.location));
                expect("}");
                return parseSuffix(makeExpr(location, LiteralExpr{std::move(value)}));
            }

            // meta{g}：g 是实例，或结构体的名字，后者新建一个实例
            ExprPtr parseMeta() {
                const Location location = next().location;
                expect("{");
                size_t length = 0;
                const Entity entity = entityAt(0, length);
                MetaExpr meta;
                if (entity.isModule() && peek(length).is("}")) {
                    meta.value = makeExpr(peek().location, Path{entity.variable, {}, peek().location});
                    index += length;
                } else if (entity.structure && peek(length).is("}")) {
                    meta.value = typedValue(entity, nullptr, peek().location);
                    index += length;
                } else {
                    const Mode outerMode = std::exchange(mode, Mode::Normal);
                    const bool outer = std::exchange(inTuple, false);
                    meta.value = parseExpression();
                    inTuple = outer;
                    mode = outerMode;
                }
                expect("}");
                return parseSuffix(makeExpr(location, std::move(meta)));
            }

            // 枚举的一项，或 p.q()
            ExprPtr parseStatic() {
                size_t length = 0;
                const Entity entity = entityAt(0, length);
                const Location location = peek().location;
                index += length;
                if (entity.member) return parseSuffix(makeExpr(location, LiteralExpr{Value{Enum{entity.enumeration.get(), *entity.member}}}));
                auto call = std::make_shared<Call>();
                call->name = entity.structure->name;
                call->location = location;
                call->structure = entity.structure.get();
                parseArguments(*call);
                create(*call, *entity.structure);
                return parseSuffix(makeExpr(location, CallExpr{std::move(call)}));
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
                const bool outer = std::exchange(inTuple, true);
                do {
                    tuple.items.push_back(parseExpression());
                } while (accept(","));
                inTuple = outer;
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

            // '{' 开头的是对象而不是集合
            bool isObject() const { return peek(1).is("}") || peek(1).isWord("bind") || peek(2).is(":"); }

            ExprPtr parseSet() {
                Location start = next().location;
                SetExpr set;
                if (!accept(",")) {
                    do {
                        set.items.push_back(parseExpression());
                    } while (accept(","));
                }
                expect("}");
                return makeExpr(start, std::move(set));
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
                        if (!quoted) mention(key.text, key.location);
                        object.entries.push_back({key.text, quoted, bound, key.location, parseItem()});
                    } while (accept(","));
                    expect("}");
                }
                return makeExpr(start, std::move(object));
            }
        };

    }  // namespace

    Program parse(Sources& sources) { return parse(sources, {}); }

    Program parse(Sources& sources, const std::vector<std::string>& files) {
        Modules modules{sources, {}, {}, std::vector<std::filesystem::path>(files.begin(), files.end())};
        std::error_code error;
        const std::filesystem::path main = std::filesystem::canonical(sources[0].name, error);
        if (!error) modules.loaded.try_emplace(main);  // 主程序不能作为模块
        std::erase_if(modules.files, [&](const std::filesystem::path& path) { return std::filesystem::equivalent(path, main, error); });
        return Parser(modules, 0).run();
    }

    std::vector<std::shared_ptr<const CppBlock>> libraryBlocks() { return libraryBlockPtrs(); }

    std::vector<FunctionForm> libraryFunctions() { return Parser::functionForms(); }

    Program parse(const std::string& source) {
        Sources sources{{"", source}};
        return parse(sources);
    }

}  // namespace rp
