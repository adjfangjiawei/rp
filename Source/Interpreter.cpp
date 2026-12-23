#include "Interpreter.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "Parser.h"

namespace rp {

    namespace {

        // 一次写入最多可在数组末尾补上的元素个数，防止写错下标耗尽内存
        constexpr size_t maxArrayGap = 1000000;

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
            if (op == BinaryOp::Equal) return {static_cast<long long>(equal(lhs, rhs, location))};
            if (op == BinaryOp::NotEqual) return {static_cast<long long>(!equal(lhs, rhs, location))};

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
                return {std::make_shared<const Multi>(std::move(result))};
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
            const Multi* multi = value.multi();
            if (!multi) return value;
            auto array = std::make_shared<Array>();
            for (const Value& item : multi->items) array->items.push_back(makeCell(item));
            return {std::move(array)};
        }

        std::string keyText(const Value& value, Location location) {
            if (value.isContainer() || value.multi() || std::holds_alternative<std::nullptr_t>(value.data)) {
                throw Error(location, std::string("键名不能是") + value.typeName());
            }
            return toText(value);
        }

        // 单元被用作键名时，新值必须能作键名，且不与所在对象的其他键重复
        void checkKey(const Cell& cell, const Value& value, Location location) {
            if (cell.owners.empty()) return;
            std::string text = keyText(value, location);
            if (text.empty() || text == toText(cell.value)) return;
            for (Object* owner : cell.owners) {
                bool repeated = std::count(cell.owners.begin(), cell.owners.end(), owner) > 1;
                if (repeated || owner->findKey(text)) throw Error(location, "键 \"" + text + "\" 已存在");
            }
        }

        void store(Cell& cell, Value value, Location location) {
            checkKey(cell, value, location);
            cell.value = std::move(value);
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
                   (segment.kind == Segment::Word && member.variable == segment.text);
        }

    }  // namespace

    void Interpreter::run(const Program& program) {
        for (const Stmt& stmt : program) {
            if (auto* print = std::get_if<PrintStmt>(&stmt.node)) {
                output << toText(view(*print->value), print->value->location) << '\n';
            } else if (auto* assign = std::get_if<AssignStmt>(&stmt.node)) {
                this->assign(*assign);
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
            Place place = locate(*path, false);
            if (!place.ref || !(*place.ref)->value.isContainer()) return read(*path);
            Ref copy = makeCell();
            copyInto(copy, *place.ref, tracker, expr.location);
            return copy->value;
        }
        if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
            Value operand = evaluate(*negate->operand);
            // 0-x 无法得到 -0.0，浮点数单独处理
            if (auto* number = std::get_if<double>(&operand.data)) return {-*number};
            return binary(BinaryOp::Sub, Value{}, operand, expr.location);
        }
        if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
            // 右侧可能用 ↑ 修改左侧的变量，只有确定不会时才免去复制
            const Expr& right = *operation->rhs;
            bool pure = std::holds_alternative<Path>(right.node) || std::holds_alternative<LiteralExpr>(right.node);
            Value lhs = pure ? view(*operation->lhs) : evaluate(*operation->lhs);
            Value rhs = view(right);
            return binary(operation->op, lhs, rhs, expr.location);
        }
        if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
            return evaluateArrow(*chain);
        }
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
            return evaluateArray(*array, false);
        }
        return evaluateObject(std::get<ObjectExpr>(expr.node), false);
    }

    Value Interpreter::view(const Expr& expr) {
        auto* path = std::get_if<Path>(&expr.node);
        return path ? read(*path) : evaluate(expr);
    }

    Value Interpreter::evaluateArrow(const ArrowExpr& chain) {
        Multi results;
        for (const ArrowStep& step : chain.steps) {
            Value current = read(step.target);
            Value amount = step.amount ? view(*step.amount) : Value{1LL};
            Value result = binary(BinaryOp::Add, current, amount, step.location);
            write(step.target, result, false);

            if (chain.steps.size() == 1) return result;
            if (const Multi* multi = result.multi()) {
                results.items.insert(results.items.end(), multi->items.begin(), multi->items.end());
            } else {
                results.items.push_back(std::move(result));
            }
        }
        return {std::make_shared<const Multi>(std::move(results))};
    }

    Value Interpreter::evaluateArray(const ArrayExpr& array, bool linking) {
        auto result = std::make_shared<Array>();
        for (const ExprPtr& item : array.items) {
            result->items.push_back(evaluateItem(*item, linking));
        }
        return {std::move(result)};
    }

    // 从上到下、由外到内求值：先确定键名，再进入它的值
    Value Interpreter::evaluateObject(const ObjectExpr& object, bool linking) {
        auto result = std::make_shared<Object>();
        std::unordered_map<std::string, size_t> index;
        bool stable = true;  // 含有绑定的键时，键名在求值过程中可能变化，不能使用 index
        for (const ObjectExpr::Entry& entry : object.entries) {
            Member member{evaluateKey(entry), entry.quoted ? "" : entry.key, nullptr};
            member.value = evaluateItem(*entry.value, linking);
            if (entry.bound) stable = false;

            // 重复的键以最后一次为准，匿名键除外
            std::string text = keyText(member.key->value, entry.location);
            Member* existing = nullptr;
            if (!text.empty()) {
                auto [it, inserted] = index.emplace(text, result->members.size());
                if (!stable) {
                    existing = result->findKey(text);
                } else if (!inserted) {
                    existing = &result->members[it->second];
                }
            }
            if (existing) {
                result->replace(*existing, std::move(member));
            } else {
                result->add(std::move(member));
            }
        }
        return {std::move(result)};
    }

    Ref Interpreter::evaluateItem(const Expr& expr, bool linking) {
        if (auto* binding = std::get_if<BindExpr>(&expr.node)) return evaluateItem(*binding->source, true);
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) return makeCell(evaluateArray(*array, linking));
        if (auto* object = std::get_if<ObjectExpr>(&expr.node)) return makeCell(evaluateObject(*object, linking));
        if (auto* path = std::get_if<Path>(&expr.node)) {
            if (linking) return link(*path);
            Ref cell = makeCell();
            Place place = locate(*path, false);
            if (place.ref && (*place.ref)->value.isContainer()) {
                copyInto(cell, *place.ref, tracker, expr.location);
                return cell;
            }
        }
        return makeCell(toJsonItem(evaluate(expr)));
    }

    Ref Interpreter::evaluateKey(const ObjectExpr::Entry& entry) {
        if (entry.quoted) return makeCell({entry.key});
        auto it = variables.find(entry.key);
        if (it == variables.end()) {
            // 变量未定义时是匿名键；bind 则使变量也成为 ""
            Ref key = makeCell({std::string()});
            if (entry.bound) {
                tracker.track(key);
                variables[entry.key] = key;
            }
            return key;
        }
        keyText(it->second->value, entry.location);
        if (!entry.bound) return makeCell(it->second->value);
        tracker.track(it->second);
        return it->second;
    }

    Interpreter::Place Interpreter::descend(Value& container, const Segment& segment, Location location,
                                            bool create) {
        if (Array* array = container.array()) {
            Value index;
            if (segment.kind == Segment::Word) {
                index = read(Path{segment.text, {}, location});
            } else if (segment.kind == Segment::Index) {
                bool fits = segment.text.size() <= 18;
                index.data = fits ? std::stoll(segment.text) : std::numeric_limits<long long>::max();
            } else {
                index.data = nullptr;
            }
            auto* position = std::get_if<long long>(&index.data);
            if (!position) throw Error(location, "数组下标 '" + segment.text + "' 不是整数");
            if (*position < 0) throw Error(location, "数组下标 '" + segment.text + "' 是负数");

            auto offset = static_cast<size_t>(*position);
            size_t size = array->items.size();
            if (offset >= size) {
                if (!create) return {};
                if (offset - size > maxArrayGap) throw Error(location, "数组下标 '" + segment.text + "' 过大");
                while (array->items.size() <= offset) array->items.push_back(makeCell());
            }
            return {&array->items[offset]};
        }
        Object* object = container.object();
        if (!object) {
            throw Error(location, std::string("无法从") + container.typeName() + "中取 '" + segment.text + "'");
        }
        Member* member = findMember(*object, segment);
        if (!member) {
            if (!create) return {};
            member = &object->add({makeCell({segment.text}), "", makeCell()});
        }
        return refersToKey(segment, *member) ? Place{&member->key, true} : Place{&member->value};
    }

    Interpreter::Place Interpreter::locate(const Path& path, bool create, bool toValue) {
        auto it = variables.find(path.name);
        bool created = it == variables.end();
        if (created) {
            if (!create) return {};
            it = variables.emplace(path.name, makeCell()).first;
        }
        Place place{&it->second};
        for (const Segment& segment : path.segments) {
            // 刚补上的变量、键或元素，还要继续进入时成为对象
            if (created) (*place.ref)->value.data = std::make_shared<Object>();

            Value container = (*place.ref)->value;  // 持有容器
            Place next = descend(container, segment, path.location, false);
            created = !next.ref;
            if (created) {
                if (!create) return {};
                next = descend(container, segment, path.location, true);
            }
            bool last = &segment == &path.segments.back();
            if (next.key && (toValue || !last)) {
                next = {&findMember(*container.object(), segment)->value};
            }
            place = next;
        }
        return place;
    }

    // 取得单元本身以供共用，不存在则补上
    Ref Interpreter::link(const Path& path) {
        const Ref& cell = *locate(path, true).ref;
        cell->value = toJsonItem(cell->value);
        tracker.track(cell);
        return cell;
    }

    Value Interpreter::read(const Path& path) {
        Place place = locate(path, false);
        if (place.ref) return (*place.ref)->value;
        bool key = !path.segments.empty() && path.segments.back().kind == Segment::Quoted;
        return key ? Value{std::string()} : Value{};
    }

    void Interpreter::write(const Path& path, Value value, bool toValue) {
        const Ref& cell = *locate(path, true, toValue).ref;
        // 与其他位置共用的变量也可能在 JSON 之内
        if (!path.segments.empty() || cell.use_count() > 1) value = toJsonItem(std::move(value));
        store(*cell, std::move(value), path.location);
    }

    void Interpreter::assign(const AssignStmt& stmt) {
        auto* path = std::get_if<Path>(&stmt.value->node);
        Place source = path ? locate(*path, false) : Place{};
        if (!source.ref || !(*source.ref)->value.isContainer()) {
            write(stmt.target, evaluate(*stmt.value), stmt.toValue);
            return;
        }

        // 直接复制到目标单元，使副本中指向自身的引用指向目标。先复制再补上目标，否则 a.x=a 会多出 x
        Ref from = *source.ref;
        Place target = locate(stmt.target, false, stmt.toValue);
        if (target.ref) {
            Ref cell = *target.ref;
            checkKey(*cell, from->value, stmt.target.location);
            copyInto(cell, from, tracker, stmt.value->location);
            return;
        }
        Ref copy = makeCell();
        copyInto(copy, from, tracker, stmt.value->location);
        target = locate(stmt.target, true, stmt.toValue);
        checkKey(**target.ref, copy->value, stmt.target.location);
        *target.ref = std::move(copy);
    }

    void Interpreter::bind(const BindStmt& stmt) {
        auto* source = std::get_if<Path>(&stmt.source->node);
        if (!source) {
            // 先补上左侧，右侧的字面量才能引用到它
            Ref cell = link(stmt.target);
            store(*cell, evaluateItem(*stmt.source, true)->value, stmt.target.location);
            return;
        }

        // 左侧已存在时右侧跟随左侧；左侧的值还不存在时取右侧的
        bool key = !stmt.target.segments.empty() && stmt.target.segments.back().kind == Segment::Quoted;
        bool forward = key || locate(stmt.target, false).ref;
        Ref cell = link(forward ? stmt.target : *source);
        const Path& follower = forward ? *source : stmt.target;
        Place place = locate(follower, true);
        if (place.key) throw Error(follower.location, "bind 的右侧不能是键名");
        std::swap(*place.ref, cell);
    }

}  // namespace rp
