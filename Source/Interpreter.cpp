#include "Interpreter.h"

#include <cmath>
#include <limits>
#include <utility>

#include "Parser.h"

namespace rp {

    namespace {

        long long integerArithmetic(BinaryOp op, long long lhs, long long rhs, Location location) {
            long long result = 0;
            bool overflow = false;
            switch (op) {
                case BinaryOp::Add:
                    overflow = __builtin_add_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Sub:
                    overflow = __builtin_sub_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Mul:
                    overflow = __builtin_mul_overflow(lhs, rhs, &result);
                    break;
                default:
                    if (rhs == 0) throw Error(location, "除数为0");
                    // 最小值除以 -1 是除法唯一的溢出情形
                    overflow = lhs == std::numeric_limits<long long>::min() && rhs == -1;
                    if (!overflow) result = op == BinaryOp::Div ? lhs / rhs : lhs % rhs;
            }
            if (overflow) throw Error(location, "整数溢出");
            return result;
        }

        double floatArithmetic(BinaryOp op, double lhs, double rhs, Location location) {
            double result = 0;
            switch (op) {
                case BinaryOp::Add:
                    result = lhs + rhs;
                    break;
                case BinaryOp::Sub:
                    result = lhs - rhs;
                    break;
                case BinaryOp::Mul:
                    result = lhs * rhs;
                    break;
                default:
                    if (rhs == 0) throw Error(location, "除数为0");
                    result = op == BinaryOp::Div ? lhs / rhs : std::fmod(lhs, rhs);
            }
            if (!std::isfinite(result)) throw Error(location, "浮点数溢出");
            return result;
        }

        template <typename T>
        bool compare(BinaryOp op, T lhs, T rhs) {
            switch (op) {
                case BinaryOp::Less:
                    return lhs < rhs;
                case BinaryOp::LessEqual:
                    return lhs <= rhs;
                case BinaryOp::Greater:
                    return lhs > rhs;
                default:
                    return lhs >= rhs;
            }
        }

        Value binary(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
            if (op == BinaryOp::Equal) return {static_cast<long long>(equal(lhs, rhs))};
            if (op == BinaryOp::NotEqual) return {static_cast<long long>(!equal(lhs, rhs))};

            bool arithmetic = op <= BinaryOp::Mod;
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            if (li && ri) {
                if (arithmetic) return {integerArithmetic(op, *li, *ri, location)};
                return {static_cast<long long>(compare(op, *li, *ri))};
            }

            auto* ld = std::get_if<double>(&lhs.data);
            auto* rd = std::get_if<double>(&rhs.data);
            if ((li || ld) && (ri || rd)) {
                double l = ld ? *ld : static_cast<double>(*li);
                double r = rd ? *rd : static_cast<double>(*ri);
                if (arithmetic) return {floatArithmetic(op, l, r, location)};
                return {static_cast<long long>(compare(op, l, r))};
            }

            // 多值逐项运算：与单个值运算时该值作用于每一项
            const Multi* lm = lhs.multi();
            const Multi* rm = rhs.multi();
            if (arithmetic && (lm || rm)) {
                if (lm && rm && lm->items.size() != rm->items.size()) {
                    throw Error(location, "两个多值的个数不同，无法运算");
                }
                Multi result;
                size_t count = (lm ? lm : rm)->items.size();
                for (size_t i = 0; i < count; ++i) {
                    result.items.push_back(binary(op, lm ? lm->items[i] : lhs, rm ? rm->items[i] : rhs, location));
                }
                return {Box<Multi>(std::move(result))};
            }

            throw Error(location,
                        std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() +
                            (arithmetic ? "进行算术运算" : "比较大小"));
        }

        bool isTrue(const Value& value, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) return *integer != 0;
            if (auto* boolean = std::get_if<bool>(&value.data)) return *boolean;
            if (auto* number = std::get_if<double>(&value.data)) return *number != 0;
            throw Error(location, std::string("循环条件不能是") + value.typeName());
        }

        // JSON 中没有多值，放入时转换为数组
        Value toJsonItem(Value value) {
            if (const Multi* multi = value.multi()) {
                return {Box<Array>(Array{multi->items})};
            }
            return value;
        }

        // levels 为值外层的嵌套层数
        void checkDepth(int levels, const Value& value, Location location) {
            if (levels + value.depth() > maxDepth) throw Error(location, "JSON 嵌套过深");
        }

        std::string keyText(const Value& value, Location location) {
            if (value.data.index() >= 5 || std::holds_alternative<std::nullptr_t>(value.data)) {
                throw Error(location, std::string("键名不能是") + value.typeName());
            }
            return toText(value);
        }

        void renameKey(Object& owner, Slot& slot, const Value& value, Location location) {
            std::string text = keyText(value, location);
            if (text == slot.key) return;
            if (!text.empty() && owner.findKey(text)) {
                throw Error(location, "键 \"" + text + "\" 已存在");
            }
            slot.key = std::move(text);
        }

        // 单词优先匹配不加引号的变量键，其次匹配键名
        Member* findMember(Object& object, const Segment& segment) {
            if (segment.kind == Segment::Word) {
                if (Member* member = object.findVariable(segment.text)) return member;
            }
            return object.findKey(segment.text);
        }

        // 路径以 ."hello" 结尾，或以匹配到变量键的 .hello 结尾时，指的是键名本身
        bool refersToKey(const Segment& segment, const Member& member) {
            return segment.kind == Segment::Quoted ||
                   (segment.kind == Segment::Word && member->variable == segment.text);
        }

    }  // namespace

    void Interpreter::run(const Program& program) {
        for (const Stmt& stmt : program) {
            if (auto* print = std::get_if<PrintStmt>(&stmt.node)) {
                output << toText(evaluate(*print->value)) << '\n';
            } else if (auto* assign = std::get_if<AssignStmt>(&stmt.node)) {
                write(assign->target, evaluate(*assign->value), assign->toValue);
            } else if (auto* binding = std::get_if<BindStmt>(&stmt.node)) {
                bind(*binding);
            } else if (auto* expression = std::get_if<ExprStmt>(&stmt.node)) {
                evaluate(*expression->value);
            } else if (auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
                while (isTrue(evaluate(*loop->condition), loop->condition->location)) {
                    run(loop->body);
                }
            }
        }
    }

    Value Interpreter::evaluate(const Expr& expr) {
        if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
            return literal->value;
        }
        if (auto* path = std::get_if<Path>(&expr.node)) {
            return read(*path);
        }
        if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
            Value operand = evaluate(*negate->operand);
            // 0-x 无法得到 -0.0，浮点数单独处理
            if (auto* number = std::get_if<double>(&operand.data)) return {-*number};
            return binary(BinaryOp::Sub, Value{}, operand, expr.location);
        }
        if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
            Value lhs = evaluate(*operation->lhs);
            Value rhs = evaluate(*operation->rhs);
            return binary(operation->op, lhs, rhs, expr.location);
        }
        if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
            return evaluateArrow(*chain);
        }
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
            return evaluateArray(*array, expr.location);
        }
        return evaluateObject(std::get<ObjectExpr>(expr.node), expr.location);
    }

    Value Interpreter::evaluateArrow(const ArrowExpr& chain) {
        Multi results;
        for (const ArrowStep& step : chain.steps) {
            Value current = read(step.target);
            Value amount = step.amount ? evaluate(*step.amount) : Value{1LL};
            Value result = binary(BinaryOp::Add, current, amount, step.location);
            write(step.target, result, false);

            if (chain.steps.size() == 1) return result;
            if (const Multi* multi = result.multi()) {
                results.items.insert(results.items.end(), multi->items.begin(), multi->items.end());
            } else {
                results.items.push_back(std::move(result));
            }
        }
        return {Box<Multi>(std::move(results))};
    }

    Value Interpreter::evaluateArray(const ArrayExpr& array, Location location) {
        Array result;
        for (const ExprPtr& item : array.items) {
            result.items.push_back(toJsonItem(evaluate(*item)));
            checkDepth(1, result.items.back(), location);
        }
        return {Box<Array>(std::move(result))};
    }

    Value Interpreter::evaluateObject(const ObjectExpr& object, Location location) {
        Object result;
        std::unordered_map<std::string, size_t> index;
        for (const ObjectExpr::Entry& entry : object.entries) {
            std::string text = entry.key;
            if (!entry.quoted) {
                // 变量未定义时是匿名键
                text = findVariable(entry.key) ? keyText(readVariable(entry.key), entry.location) : "";
            }
            Value value = toJsonItem(evaluate(*entry.value));
            checkDepth(1, value, location);

            Member member(text, entry.quoted ? "" : entry.key, std::move(value));
            // 重复的键以最后一次为准，匿名键除外
            auto [it, inserted] = index.emplace(text, result.members.size());
            if (inserted || text.empty()) {
                result.members.push_back(std::move(member));
            } else {
                result.members[it->second] = std::move(member);
            }
        }
        return {Box<Object>(std::move(result))};
    }

    Interpreter::Variable* Interpreter::findVariable(const std::string& name) {
        auto it = variables.find(name);
        if (it == variables.end()) return nullptr;
        Variable& variable = it->second;
        if (variable.slot && !variable.slot->attached) {
            // 所在的 JSON 已不存在，保留最后的值并恢复为普通变量
            Value last = variable.toKey ? Value{variable.slot->key} : variable.slot->value;
            variable = Variable{std::move(last)};
        }
        return &variable;
    }

    Value Interpreter::readVariable(const std::string& name) {
        Variable* variable = findVariable(name);
        if (!variable) return {};
        if (!variable->slot) return variable->value;
        return variable->toKey ? Value{variable->slot->key} : variable->slot->value;
    }

    void Interpreter::writeVariable(const std::string& name, Value value, Location location) {
        Variable* variable = findVariable(name);
        if (!variable) {
            variables[name].value = std::move(value);
        } else if (!variable->slot) {
            variable->value = std::move(value);
        } else if (variable->toKey) {
            renameKey(*variable->slot->owner, *variable->slot, value, location);
        } else {
            value = toJsonItem(std::move(value));
            checkDepth(variable->level, value, location);
            variable->slot->value = std::move(value);
        }
    }

    Value* Interpreter::descend(Value& container, const Segment& segment, Location location, bool create) {
        if (Array* array = container.array()) {
            Value index;
            if (segment.kind == Segment::Word) {
                index = readVariable(segment.text);
            } else if (segment.kind == Segment::Index) {
                // 超过18位的下标必然越界
                index.data = segment.text.size() > 18 ? -1LL : std::stoll(segment.text);
            } else {
                index.data = nullptr;
            }
            auto* position = std::get_if<long long>(&index.data);
            if (!position) throw Error(location, "数组下标 '" + segment.text + "' 不是整数");
            if (*position < 0 || *position >= static_cast<long long>(array->items.size())) {
                throw Error(location, "数组下标 '" + segment.text + "' 越界");
            }
            return &array->items[static_cast<size_t>(*position)];
        }
        Object* object = container.object();
        if (!object) {
            throw Error(location, std::string("无法从") + container.typeName() + "中取 '" + segment.text + "'");
        }
        if (Member* member = findMember(*object, segment)) return &(*member)->value;
        if (!create) return nullptr;
        object->members.emplace_back(segment.text, "", Value{Box<Object>(Object{})});
        return &object->members.back()->value;
    }

    Value Interpreter::read(const Path& path) {
        Variable* variable = findVariable(path.name);
        if (path.segments.empty() || !variable) return readVariable(path.name);

        Value key = variable->toKey ? Value{variable->slot->key} : Value{};
        Value* current = variable->toKey ? &key : variable->slot ? &variable->slot->value : &variable->value;
        for (const Segment& segment : path.segments) {
            Object* object = current->object();
            if (object && &segment == &path.segments.back()) {
                Member* member = findMember(*object, segment);
                if (member && refersToKey(segment, *member)) return {(*member)->key};
                if (!member && segment.kind == Segment::Quoted) {
                    throw Error(path.location, "没有键 \"" + segment.text + "\"");
                }
            }
            current = descend(*current, segment, path.location, false);
            if (!current) return {};
        }
        return *current;
    }

    void Interpreter::write(const Path& path, Value value, bool toValue) {
        if (path.segments.empty()) {
            writeVariable(path.name, std::move(value), path.location);
            return;
        }
        Variable* variable = findVariable(path.name);
        if (!variable) {
            // 未定义的变量自动成为对象
            variable = &variables[path.name];
            variable->value.data = Box<Object>(Object{});
        }
        if (variable->toKey) throw Error(path.location, "无法修改字符串的元素");

        value = toJsonItem(std::move(value));
        checkDepth(variable->level + static_cast<int>(path.segments.size()), value, path.location);
        Value* current = variable->slot ? &variable->slot->value : &variable->value;
        for (const Segment& segment : path.segments) {
            Object* object = current->object();
            if (object && !toValue && &segment == &path.segments.back()) {
                Member* member = findMember(*object, segment);
                if (member && refersToKey(segment, *member)) {
                    renameKey(*object, *member->shared(), value, path.location);
                    return;
                }
                if (!member && segment.kind == Segment::Quoted) {
                    throw Error(path.location, "没有键 \"" + segment.text + "\"");
                }
            }
            current = descend(*current, segment, path.location, true);
        }
        *current = std::move(value);
    }

    void Interpreter::bind(const BindStmt& stmt) {
        const Path& path = stmt.target;
        Variable* variable = findVariable(path.name);
        Value* current = nullptr;
        if (variable && !variable->toKey) current = variable->slot ? &variable->slot->value : &variable->value;
        for (size_t i = 0; current && i + 1 < path.segments.size(); ++i) {
            current = descend(*current, path.segments[i], path.location, false);
        }
        Object* object = current && !path.segments.empty() ? current->object() : nullptr;
        Member* member = object ? findMember(*object, path.segments.back()) : nullptr;
        if (!member) throw Error(path.location, "bind 的左侧必须是 JSON 对象中已有的键");

        (*member)->owner = object;
        bool toKey = refersToKey(path.segments.back(), *member);
        int level = variable->level + static_cast<int>(path.segments.size());
        variables[stmt.name] = Variable{Value{}, member->shared(), toKey, level};
    }

}  // namespace rp
