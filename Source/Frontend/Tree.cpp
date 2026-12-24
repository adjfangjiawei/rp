#include "Tree.h"

#include <charconv>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "Cpp.h"
#include "Lexer.h"
#include "Library.h"
#include "Parser.h"

namespace rp {

    namespace {

        // 节点或列表：数组中的各项
        class List {
          public:
            explicit List(const Value& value) : items(&value.array()->items) {}

            size_t size() const { return items->size(); }
            const Value& operator[](size_t i) const { return (*items)[i]->value; }
            List list(size_t i) const { return List((*this)[i]); }
            const std::string& text(size_t i) const { return std::get<std::string>((*this)[i].data); }
            long long number(size_t i) const { return std::get<long long>((*this)[i].data); }
            int integer(size_t i) const { return static_cast<int>(number(i)); }
            bool flag(size_t i) const { return number(i) != 0; }

          private:
            const std::deque<Ref>* items;
        };

        class Tree {
          public:
            Tree(const List& nodes, const Sources& sources) : nodes(nodes), sources(sources), functions(nodes.size()), structures(nodes.size()), types(nodes.size()), blocks(nodes.size()) {}

            // C++ 代码中的错误先于其后的错误报告
            void parseForeign(const List& foreign) {
                for (size_t i = 0; i < foreign.size(); ++i) {
                    const List node = nodes.list(static_cast<size_t>(foreign.number(i)));
                    const int file = node.integer(1);
                    std::string directory;
                    if (!sources[static_cast<size_t>(file)].name.empty()) {
                        std::error_code error;
                        directory = std::filesystem::absolute(sources[static_cast<size_t>(file)].name, error).parent_path().string();
                    }
                    blocks[static_cast<size_t>(foreign.number(i))] = parseCpp(node.text(4), node.text(5), directory, {node.integer(6), node.integer(7), file});
                }
            }

            Program program(const List& ids) {
                Program result;
                for (size_t i = 0; i < ids.size(); ++i) result.push_back(statement(ids.number(i)));
                return result;
            }

          private:
            const List nodes;
            const Sources& sources;
            // 函数、结构体、枚举可以互相引用，因此先建立，再填入内容。下标是节点的编号
            std::vector<std::shared_ptr<Function>> functions;
            std::vector<std::shared_ptr<StructDef>> structures;
            std::vector<std::shared_ptr<EnumType>> types;
            std::vector<std::shared_ptr<const CppBlock>> blocks;

            List at(long long id) const { return nodes.list(static_cast<size_t>(id)); }
            static Location locate(const List& node) { return {node.integer(2), node.integer(3), node.integer(1)}; }

            static std::set<std::string> names(const Value& object) {
                std::set<std::string> result;
                for (const Member& member : object.object()->members) result.insert(std::get<std::string>(member.key->value.data));
                return result;
            }

            // ---- 定义 ----

            std::shared_ptr<EnumType> enumeration(long long id) {
                auto& type = types[static_cast<size_t>(id)];
                if (type) return type;
                const List node = at(id);
                type = std::make_shared<EnumType>();
                type->name = node.text(4);
                const List members = node.list(5);
                for (size_t i = 0; i < members.size(); ++i) type->members.push_back({members.list(i).text(0), members.list(i).number(1)});
                return type;
            }

            std::shared_ptr<Function> function(long long id) {
                auto& entry = functions[static_cast<size_t>(id)];
                if (entry) return entry;
                entry = std::make_shared<Function>();
                const auto result = entry;
                fill(*result, at(id));
                return result;
            }

            void fill(Function& function, const List& node) {
                function.name = node.text(4);
                function.location = locate(node);
                const List parameters = node.list(5);
                for (size_t i = 0; i < parameters.size(); ++i) function.parameters.push_back({parameters.list(i).text(0), parameters.list(i).flag(1)});
                function.outer = names(node[6]);
                function.members = names(node[7]);
                for (const Member& member : node[8].object()->members) {
                    function.captured[std::get<std::string>(member.key->value.data)] = this->function(std::get<long long>(member.value->value.data)).get();
                }
                if (node.number(9) >= 0) function.owner = structure(node.number(9)).get();
                function.statics = names(node[10]);
                function.init = program(node.list(11));
                function.body = program(node.list(12));
                function.isPublic = node.flag(13);
                function.nested = node.flag(14);
            }

            std::shared_ptr<StructDef> structure(long long id) {
                auto& entry = structures[static_cast<size_t>(id)];
                if (entry) return entry;
                const List node = at(id);
                entry = std::make_shared<StructDef>();
                const auto result = entry;
                functions[static_cast<size_t>(node.number(10))] = {result, &result->init};
                result->name = node.text(4);
                if (node.number(5) >= 0) result->base = structure(node.number(5));
                const List fields = node.list(6), methods = node.list(7), inner = node.list(8), enums = node.list(9);
                for (size_t i = 0; i < fields.size(); ++i) result->fields.push_back({fields.list(i).text(0), fields.list(i).flag(1)});
                for (size_t i = 0; i < inner.size(); ++i) result->structs.push_back(structure(inner.number(i)));
                for (size_t i = 0; i < enums.size(); ++i) result->enums.push_back(enumeration(enums.number(i)));
                for (size_t i = 0; i < methods.size(); ++i) result->methods.push_back(function(methods.number(i)));
                fill(result->init, at(node.number(10)));
                result->complete = true;
                return result;
            }

            // ---- 语句 ----

            Header header(const List& parts) {
                Header result;
                result.init = program(parts.list(0));
                const List once = parts.list(1), statics = parts.list(2), bounds = parts.list(5), forward = parts.list(6);
                for (size_t i = 0; i < once.size(); ++i) result.once.push_back(once.flag(i));
                for (size_t i = 0; i < statics.size(); ++i) result.statics.insert(statics.text(i));
                result.condition = optional(parts.number(3));
                if (parts.number(4) >= 0) result.range.name = path(at(parts.number(4)));
                result.range.bounds = expressions(bounds);
                for (size_t i = 0; i < forward.size(); ++i) result.range.forward.push_back(forward.flag(i));
                return result;
            }

            Stmt statement(long long id) {
                const List node = at(id);
                const std::string& kind = node.text(0);
                if (kind == "印") return {PrintStmt{expression(node.number(4))}};
                if (kind == "赋") return {AssignStmt{path(at(node.number(4))), optional(node.number(5)), node.flag(6)}};
                if (kind == "绑句") return {BindStmt{path(at(node.number(4))), optional(node.number(5))}};
                if (kind == "句") return {ExprStmt{expression(node.number(4))}};
                if (kind == "函") return {FunctionStmt{function(node.number(4))}};
                if (kind == "构") return {StructStmt{structure(node.number(4))}};
                if (kind == "枚句") return {EnumStmt{enumeration(node.number(4))}};
                if (kind == "当") {
                    WhileStmt loop{header(node.list(4)), program(node.list(5)), {}};
                    const List fresh = node.list(6);
                    for (size_t i = 0; i < fresh.size(); ++i) {
                        const List name = fresh.list(i);
                        loop.fresh.push_back({name.text(0), {}, {name.integer(1), name.integer(2), node.integer(1)}});
                    }
                    return {std::move(loop)};
                }
                if (kind == "若") {
                    IfStmt choice;
                    const List branches = node.list(4);
                    for (size_t i = 0; i < branches.size(); ++i) {
                        choice.branches.push_back({header(branches.list(i).list(0)), program(branches.list(i).list(1))});
                    }
                    return {std::move(choice)};
                }
                throw std::logic_error("语法树中有未知的语句 " + kind);
            }

            // ---- 表达式 ----

            ExprPtr optional(long long id) { return id < 0 ? nullptr : expression(id); }

            std::vector<ExprPtr> expressions(const List& ids) {
                std::vector<ExprPtr> result;
                for (size_t i = 0; i < ids.size(); ++i) result.push_back(expression(ids.number(i)));
                return result;
            }

            // 名 或 取，第 5 项是各段取值
            std::vector<Segment> segments(const List& node) {
                std::vector<Segment> result;
                const List parts = node.list(5);
                for (size_t i = 0; i < parts.size(); ++i) {
                    const List part = parts.list(i);
                    constexpr Segment::Kind kinds[] = {Segment::Word, Segment::Quoted, Segment::Index};
                    result.push_back({kinds[part.number(0)], part.text(1), optional(part.number(2))});
                }
                return result;
            }
            Path path(const List& node) { return {node.text(4), segments(node), locate(node)}; }

            static BinaryOp operation(const std::string& symbol) {
                static const std::map<std::string, BinaryOp> operations = {
                    {"+", BinaryOp::Add}, {"-", BinaryOp::Sub}, {"*", BinaryOp::Mul}, {"/", BinaryOp::Div}, {"//", BinaryOp::IntDiv}, {"%", BinaryOp::Mod}, {"**", BinaryOp::Pow},
                    {"==", BinaryOp::Equal}, {"!=", BinaryOp::NotEqual}, {"<", BinaryOp::Less}, {"<=", BinaryOp::LessEqual}, {">", BinaryOp::Greater}, {">=", BinaryOp::GreaterEqual}};
                return operations.at(symbol);
            }

            static Value literal(const std::string& kind, const std::string& text) {
                if (kind == "整") {
                    long long number = 0;
                    std::from_chars(text.data(), text.data() + text.size(), number);
                    return {number};
                }
                if (kind == "浮") {
                    double number = 0;
                    std::from_chars(text.data(), text.data() + text.size(), number);
                    return {number};
                }
                if (kind == "串") return {text};
                if (kind == "真") return {true};
                if (kind == "假") return {false};
                if (kind == "空") return {nullptr};
                return {None{}};
            }

            std::shared_ptr<Call> call(const List& node) {
                auto result = std::make_shared<Call>();
                result->name = node.text(4);
                result->location = locate(node);
                result->args = expressions(node.list(5));
                const List names = node.list(6);
                for (size_t i = 0; i < names.size(); ++i) result->names.push_back(names.text(i));
                result->statement = node.flag(7);
                if (node.number(8) >= 0) result->function = function(node.number(8)).get();
                if (node.number(9) == 1) result->library = findLibrary(result->name);
                if (node.number(9) == 2) result->function = sharedFunction(result->name, result->args.size());
                if (node.number(10) >= 0) result->inside = structure(node.number(10)).get();
                if (node.number(11) >= 0) result->structure = structure(node.number(11)).get();
                result->method = node.flag(12);
                result->base = optional(node.number(13));
                if (node.number(14) >= 0) result->fixed = structure(node.number(14)).get();
                return result;
            }

            ArrowExpr chain(const List& node) {
                ArrowExpr result;
                const List steps = node.list(4);
                for (size_t i = 0; i < steps.size(); ++i) {
                    const List part = steps.list(i);
                    ArrowStep step{{}, nullptr, {}, nullptr, {}};
                    if (part.number(0) >= 0) step.target = path(at(part.number(0)));
                    step.base = optional(part.number(1));
                    const List ops = part.list(2);
                    for (size_t k = 0; k < ops.size(); ++k) step.ops.push_back(ops.integer(k));
                    step.amount = optional(part.number(3));
                    step.location = {part.integer(4), part.integer(5), node.integer(1)};
                    result.steps.push_back(std::move(step));
                }
                return result;
            }

            FlowExpr flow(const List& node) {
                FlowExpr result{expression(node.number(4)), node.flag(5), {}};
                const List steps = node.list(6);
                for (size_t i = 0; i < steps.size(); ++i) {
                    const List part = steps.list(i);
                    FlowStep step{static_cast<FlowStep::Kind>(part.number(0)), optional(part.number(1))};
                    if (part.number(2) > 0) step.location = {part.integer(2), part.integer(3), node.integer(1)};
                    result.steps.push_back(std::move(step));
                }
                return result;
            }

            ObjectExpr object(const List& node) {
                ObjectExpr result;
                const List entries = node.list(4);
                for (size_t i = 0; i < entries.size(); ++i) {
                    const List entry = entries.list(i);
                    result.entries.push_back({entry.text(0), entry.flag(1), entry.flag(2), {entry.integer(3), entry.integer(4), node.integer(1)}, expression(entry.number(5))});
                }
                return result;
            }

            ExprPtr expression(long long id) {
                const List node = at(id);
                const std::string& kind = node.text(0);
                if (kind == "名" && node.size() > 6) return std::make_unique<Expr>(Expr{{node.integer(6), node.integer(7), node.integer(1)}, path(node)});  // variable(…)
                const auto make = [&](auto content) { return std::make_unique<Expr>(Expr{locate(node), std::move(content)}); };
                if (kind == "值") return make(LiteralExpr{literal(node.text(4), node.text(5))});
                if (kind == "名") return make(path(node));
                if (kind == "枚") return make(LiteralExpr{Value{Enum{enumeration(node.number(4)).get(), static_cast<size_t>(node.number(5))}}});
                if (kind == "外") return make(LiteralExpr{Native::create(blocks[static_cast<size_t>(id)])});
                if (kind == "调") return make(CallExpr{call(node)});
                if (kind == "算") {
                    ExprPtr lhs = expression(node.number(5));
                    return make(BinaryExpr{operation(node.text(4)), std::move(lhs), expression(node.number(6))});
                }
                if (kind == "比") {
                    CompareExpr compare{expressions(node.list(4)), {}};
                    const List ops = node.list(5);
                    for (size_t i = 0; i < ops.size(); ++i) compare.ops.push_back(operation(ops.text(i)));
                    return make(std::move(compare));
                }
                if (kind == "负") return make(NegateExpr{expression(node.number(4))});
                if (kind == "箭") return make(chain(node));
                if (kind == "流") return make(flow(node));
                if (kind == "对") {
                    PairExpr pair{expression(node.number(4)), {}};
                    const List steps = node.list(5);
                    for (size_t i = 0; i < steps.size(); ++i) pair.steps.push_back({steps.list(i).flag(0), expression(steps.list(i).number(1))});
                    return make(std::move(pair));
                }
                if (kind == "取") {
                    ExprPtr base = expression(node.number(4));
                    return make(AccessExpr{std::move(base), Path{"", segments(node), {node.integer(6), node.integer(7), node.integer(1)}}});
                }
                if (kind == "元组") return make(TupleExpr{expressions(node.list(4))});
                if (kind == "数组") return make(ArrayExpr{expressions(node.list(4))});
                if (kind == "集合") return make(SetExpr{expressions(node.list(4))});
                if (kind == "对象") return make(object(node));
                if (kind == "绑") return make(BindExpr{expression(node.number(4))});
                if (kind == "元") return make(MetaExpr{expression(node.number(4))});
                if (kind == "型") {
                    return make(TypedExpr{expression(node.number(4)), node.number(5) < 0 ? nullptr : structure(node.number(5)).get(), node.number(6) < 0 ? nullptr : enumeration(node.number(6)).get()});
                }
                throw std::logic_error("语法树中有未知的表达式 " + kind);
            }
        };

    }  // namespace

    Program makeTree(const Value& result, Sources& sources) {
        const List parts(result);
        const List files = parts.list(2);
        std::string unreadable;
        for (size_t i = 1; i < files.size(); ++i) {
            const List file = files.list(i);
            if (file[1].isNone()) {
                unreadable = file.text(0);
            } else {
                sources.push_back({file.text(0), file.text(1)});
            }
        }
        Tree tree(parts.list(1), sources);
        tree.parseForeign(parts.list(3));
        if (!parts[4].isNone()) {
            const List trouble = parts.list(4);
            const Location location{trouble.integer(1), trouble.integer(2), trouble.integer(0)};
            if (!trouble[3].isNone()) throw Error(location, trouble.text(3));
            // 不能读取，或不是 UTF-8 编码
            std::ifstream input(unreadable, std::ios::binary);
            if (!input) throw Error(location, "无法打开模块 " + unreadable);
            sources.push_back({unreadable, {std::istreambuf_iterator<char>(input), {}}});
            tokenize(sources.back().text, static_cast<int>(sources.size() - 1));
            throw Error(location, "无法读取模块 " + unreadable);
        }
        return tree.program(parts.list(0));
    }

}  // namespace rp
