#include "Interpreter.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

#include "Parser.h"

namespace rp {

    namespace {

        // 一次写入最多可在数组首尾补上的元素个数，防止写错下标耗尽内存
        constexpr long long maxArrayGap = 1000000;

        // 重复字符串所得结果的最大字节数
        constexpr size_t maxPowerSetSize = 16;
        constexpr size_t maxTextSize = 100000000;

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
                    if (!overflow) result = op == BinaryOp::IntDiv ? lhs / rhs : lhs % rhs;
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
                    result = op == BinaryOp::Mod ? std::fmod(lhs, rhs) : lhs / rhs;
                    if (op == BinaryOp::IntDiv) result = std::trunc(result);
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

        // none 和空字符串不影响加减的另一方。数组和对象除外，它们不能参与加减
        bool isNeutral(const Value& value) {
            auto* text = std::get_if<std::string>(&value.data);
            return value.isNone() || (text && text->empty());
        }

        // 缺省赋值的结果：保留类型，内容清空
        Value emptyOf(const Value& value) {
            if (std::holds_alternative<double>(value.data)) return {0.0};
            if (std::holds_alternative<bool>(value.data)) return {false};
            if (std::holds_alternative<std::string>(value.data)) return {std::string()};
            if (value.array()) return {std::make_shared<Array>()};
            if (value.object()) return {std::make_shared<Object>()};
            if (value.set()) return {std::make_shared<Set>()};
            if (Tuple* tuple = value.tuple()) {
                Tuple result;
                for (const Ref& item : tuple->items) result.items.push_back(makeCell(emptyOf(item->value)));
                return {std::make_shared<Tuple>(std::move(result))};
            }
            if (std::holds_alternative<long long>(value.data)) return {};
            return value;  // null、none
        }

        // 元组逐项运算：与单个值运算时该值作用于每一项
        template <typename Operation>
        Value elementwise(const Value& lhs, const Value& rhs, Location location, Operation operation) {
            Tuple* lm = lhs.tuple();
            Tuple* rm = rhs.tuple();
            if (lm && rm && lm->items.size() != rm->items.size()) {
                throw Error(location, "两个元组的个数不同，无法运算");
            }
            Tuple result;
            size_t count = (lm ? lm : rm)->items.size();
            for (size_t i = 0; i < count; ++i) {
                result.items.push_back(makeCell(operation(lm ? lm->items[i]->value : lhs, rm ? rm->items[i]->value : rhs)));
            }
            return {std::make_shared<Tuple>(std::move(result))};
        }

        Value binary(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
            if (op == BinaryOp::Equal) return {static_cast<long long>(equal(lhs, rhs, location))};
            if (op == BinaryOp::NotEqual) return {static_cast<long long>(!equal(lhs, rhs, location))};

            bool arithmetic = op <= BinaryOp::Mod;
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            if (li && ri && op != BinaryOp::Div) {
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

            if (op == BinaryOp::Add || op == BinaryOp::Sub) {
                auto* ls = std::get_if<std::string>(&lhs.data);
                auto* rs = std::get_if<std::string>(&rhs.data);
                if (op == BinaryOp::Add && ls && rs) return {*ls + *rs};
                if (isNeutral(rhs) && !lhs.isContainer()) return lhs;
                if (isNeutral(lhs) && !rhs.isContainer()) {
                    if (op == BinaryOp::Add) return rhs;
                    return binary(op, Value{}, rhs, location);
                }
            }

            if (arithmetic && (lhs.tuple() || rhs.tuple())) {
                return elementwise(lhs, rhs, location,
                                   [&](const Value& l, const Value& r) { return binary(op, l, r, location); });
            }

            throw Error(location,
                        std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() +
                            (arithmetic ? "进行算术运算" : "比较大小"));
        }

        long long integerPower(long long base, long long exponent, Location location) {
            long long result = 1;
            while (true) {
                if (exponent & 1) result = integerArithmetic(BinaryOp::Mul, result, base, location);
                exponent >>= 1;
                if (exponent == 0) return result;
                base = integerArithmetic(BinaryOp::Mul, base, base, location);
            }
        }

        // 高德纳箭头：level 3 为乘方，每高一级就是把低一级从右向左迭代 height 次
        long long hyperPower(int level, long long base, long long height, Location location) {
            if (level == 3) return integerPower(base, height, location);
            // 0 和 1 不会增长，直接得出结果，否则迭代次数没有上限
            if (base == 0) return height % 2 == 0 ? 1 : 0;
            if (base == 1 || height == 0) return 1;
            long long result = base;
            for (long long i = 1; i < height; ++i) result = hyperPower(level - 1, base, result, location);
            return result;
        }

        bool hasText(const Value& value) {
            if (std::holds_alternative<std::string>(value.data)) return true;
            Tuple* tuple = value.tuple();
            return tuple && std::any_of(tuple->items.begin(), tuple->items.end(), [](const Ref& item) { return hasText(item->value); });
        }

        // 幂集，按二进制计数的顺序列出：{,}、{1}、{2}、{1,2}……
        Value powerSet(const Set& set, Location location) {
            if (set.items.size() > maxPowerSetSize) {
                throw Error(location, "集合超过 " + std::to_string(maxPowerSetSize) + " 个元素，幂集过大");
            }
            auto result = std::make_shared<Set>();
            for (size_t mask = 0; mask < size_t{1} << set.items.size(); ++mask) {
                auto subset = std::make_shared<Set>();
                for (size_t i = 0; i < set.items.size(); ++i) {
                    if (mask >> i & 1) subset->add(set.items[i], location);
                }
                result->add({std::move(subset)}, location);
            }
            return {std::move(result)};
        }

        // 没有右侧的连续 level 个 ↑：集合的 ↑↑ 是幂集，其余的值不变
        Value climb(int level, const Value& value, Location location) {
            if (hasText(value)) throw Error(location, "字符串不支持连续的 '↑'");
            if (value.tuple()) {
                return elementwise(value, Value{}, location, [&](const Value& item, const Value&) { return climb(level, item, location); });
            }
            if (!value.set()) return value;
            if (level > 2) throw Error(location, "集合只支持 '↑↑'，即幂集");
            return powerSet(*value.set(), location);
        }

        // 没有右侧的 ↑：数字加1，字符串再重复一次，空字符串成为一个空格
        Value increase(const Value& value, Location location) {
            if (auto* number = std::get_if<long long>(&value.data)) {
                return {integerArithmetic(BinaryOp::Add, *number, 1, location)};
            }
            const Value unit{1LL};
            if (value.tuple()) {
                return elementwise(value, unit, location, [&](const Value& item, const Value&) { return increase(item, location); });
            }
            auto* text = std::get_if<std::string>(&value.data);
            if (!text) return binary(BinaryOp::Add, value, unit, location);
            if (text->empty()) return {std::string(" ")};
            if (text->size() > maxTextSize / 2) throw Error(location, "字符串过长");
            return {*text + *text};
        }

        // 连续 level 个 ↑ 的运算：1 加、2 乘（即累加 rhs 次）、3 乘方……
        Value raise(int level, const Value& lhs, const Value& rhs, Location location) {
            if (level == 1) return binary(BinaryOp::Add, lhs, rhs, location);
            if (lhs.tuple() || rhs.tuple()) {
                return elementwise(lhs, rhs, location,
                                   [&](const Value& l, const Value& r) { return raise(level, l, r, location); });
            }
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            if (hasText(lhs)) throw Error(location, "字符串不支持连续的 '↑'");
            if (level == 2) return binary(BinaryOp::Mul, lhs, rhs, location);
            if (level == 3) {
                if (li && ri && *ri >= 0) return {integerPower(*li, *ri, location)};
                auto* ld = std::get_if<double>(&lhs.data);
                auto* rd = std::get_if<double>(&rhs.data);
                if ((li || ld) && (ri || rd)) {
                    double result = std::pow(ld ? *ld : static_cast<double>(*li), rd ? *rd : static_cast<double>(*ri));
                    if (!std::isfinite(result)) throw Error(location, "乘方的结果不是有限的实数");
                    return {result};
                }
            } else if (li && ri) {
                if (*li < 0 || *ri < 0) throw Error(location, "四个以上的 '↑' 只能用于非负整数");
                return {hyperPower(level, *li, *ri, location)};
            }
            throw Error(location, std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() + "进行乘方运算");
        }

        // 字符串按字符移动，长度不变，空出的位置补空格
        std::string shiftText(bool left, const std::string& text, long long count) {
            std::vector<size_t> starts;  // 每个字符的起点
            for (size_t i = 0; i < text.size(); ++i) {
                if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) starts.push_back(i);
            }
            size_t moved = count > static_cast<long long>(starts.size()) ? starts.size() : static_cast<size_t>(count);
            starts.push_back(text.size());
            std::string result;
            if (left) result = text.substr(starts[moved]);
            result.append(moved, ' ');
            if (!left) result.append(text, 0, starts[starts.size() - 1 - moved]);
            return result;
        }

        // 十进制移位：每左移一位乘10，每右移一位除以10，整数舍去移出的数字
        Value shift(bool left, const Value& value, const Value& amount, Location location) {
            if (value.tuple() || amount.tuple()) {
                return elementwise(value, amount, location,
                                   [&](const Value& v, const Value& n) { return shift(left, v, n, location); });
            }
            auto* count = std::get_if<long long>(&amount.data);
            if (!count || *count < 0) throw Error(location, "移动的位数必须是非负整数");
            if (auto* text = std::get_if<std::string>(&value.data)) return {shiftText(left, *text, *count)};
            if (auto* number = std::get_if<double>(&value.data)) {
                if (*number == 0) return value;
                double scale = std::pow(10.0, static_cast<double>(*count));
                return {floatArithmetic(left ? BinaryOp::Mul : BinaryOp::Div, *number, scale, location)};
            }
            if (auto* integer = std::get_if<long long>(&value.data)) {
                long long result = *integer;
                for (long long i = 0; i < *count && result != 0; ++i) {
                    result = left ? integerArithmetic(BinaryOp::Mul, result, 10, location) : result / 10;
                }
                return {result};
            }
            if (Array* array = value.array()) {
                // 移出的元素被去掉，其余元素的单元移到新数组，绑定关系不变
                auto size = static_cast<long long>(array->items.size());
                auto moved = static_cast<std::ptrdiff_t>(std::min(*count, size));
                auto result = std::make_shared<Array>();
                result->items.assign(array->items.begin() + (left ? moved : 0),
                                     array->items.end() - (left ? 0 : moved));
                if (!result->items.empty()) result->first = array->first;
                return {std::move(result)};
            }
            throw Error(location, std::string("无法移动") + value.typeName());
        }

        // 元组的各项不会再是元组，因此加入元组时展开。value 不能与别处共用单元
        void append(Tuple& tuple, const Value& value) {
            if (Tuple* inner = value.tuple()) {
                tuple.items.insert(tuple.items.end(), inner->items.begin(), inner->items.end());
            } else {
                tuple.items.push_back(makeCell(value));
            }
        }

        bool isTrue(const Value& value, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) return *integer != 0;
            if (auto* boolean = std::get_if<bool>(&value.data)) return *boolean;
            if (auto* number = std::get_if<double>(&value.data)) return *number != 0;
            if (value.isNone()) return false;
            throw Error(location, std::string("条件不能是") + value.typeName());
        }

        // JSON 中没有元组，放入时转换为数组。各项的单元直接移交给数组，因此 value 不能再被别处使用
        Value toJsonItem(Value value) {
            Tuple* tuple = value.tuple();
            if (!tuple) return value;
            auto array = std::make_shared<Array>();
            array->items.assign(tuple->items.begin(), tuple->items.end());
            return {std::move(array)};
        }

        std::string keyText(const Value& value, Location location) {
            if (value.isContainer() || std::holds_alternative<std::nullptr_t>(value.data)) {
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

        // 路径以 ."hello" 结尾，或以匹配到已绑定的变量键的 .hello 结尾时，指的是键名本身
        bool refersToKey(const Segment& segment, const Member& member) {
            return segment.kind == Segment::Quoted ||
                   (segment.kind == Segment::Word && member.linked && member.variable == segment.text);
        }

        std::string scratchName(int number) {
            std::string name = std::to_string(number);
            name.push_back('#');
            return name;
        }

        bool hasComputedIndex(const Path& path) {
            return std::any_of(path.segments.begin(), path.segments.end(), [](const Segment& s) { return s.index; });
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
                auto* flow = std::get_if<FlowExpr>(&expression->value->node);
                if (flow) {
                    evaluateFlow(*flow, false);
                } else if (auto* pair = std::get_if<PairExpr>(&expression->value->node)) {
                    evaluatePair(*pair);  // 与自己的内部交换后，右侧可能已不在原处，因此不去读取
                } else if (auto* chain = std::get_if<ArrowExpr>(&expression->value->node)) {
                    evaluateArrow(*chain, false);
                } else {
                    evaluate(*expression->value);
                }
            } else if (auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
                Locals saved = initialize(loop->header.init);
                if (const ExprPtr& condition = loop->header.condition) {
                    while (isTrue(evaluate(*condition), condition->location)) run(loop->body);
                } else {
                    runRange(*loop);
                }
                restore(saved);
            } else if (auto* branch = std::get_if<IfStmt>(&stmt.node)) {
                // 前面条件中的初始化在后面的分支中仍有效
                std::vector<Locals> saved;
                for (const IfStmt::Branch& candidate : branch->branches) {
                    saved.push_back(initialize(candidate.header.init));
                    const ExprPtr& condition = candidate.header.condition;
                    if (condition && !isTrue(evaluate(*condition), condition->location)) continue;
                    run(candidate.body);
                    break;
                }
                for (; !saved.empty(); saved.pop_back()) restore(saved.back());
            }
        }
    }

    Interpreter::Locals Interpreter::initialize(const Program& init) {
        Locals saved;
        if (init.empty()) return saved;
        locals = &saved;
        run(init);
        locals = nullptr;
        return saved;
    }

    void Interpreter::restore(Locals& saved) {
        for (auto& [name, cell] : saved) {
            if (cell) {
                variables[name] = std::move(cell);
            } else {
                variables.erase(name);
            }
        }
    }

    void Interpreter::localize(const std::string& name) {
        if (!locals || name.back() == '#') return;  // 临时变量不必保存
        for (const auto& local : *locals) {
            if (local.first == name) return;
        }
        auto it = variables.find(name);
        locals->emplace_back(name, it == variables.end() ? nullptr : it->second);
        if (it == variables.end()) return;
        Ref copy = makeCell();
        copyInto(copy, it->second, tracker, {});
        it->second = std::move(copy);
    }

    void Interpreter::runRange(const WhileStmt& loop) {
        const Range& range = loop.header.range;
        // 边界只在开始时求值一次
        std::vector<long long> bounds;
        for (const ExprPtr& bound : range.bounds) {
            Value value = evaluate(*bound);
            auto* integer = std::get_if<long long>(&value.data);
            if (!integer) throw Error(bound->location, std::string("循环范围必须是整数，不能是") + value.typeName());
            bounds.push_back(*integer);
        }
        std::optional<Path> storage;
        const Path* name = range.name ? &resolve(*range.name, storage) : nullptr;

        for (size_t begin = 0; begin < range.forward.size();) {
            size_t end = begin + 1;
            while (end < range.forward.size() && range.forward[end] == range.forward[begin]) ++end;
            long long i = bounds[range.forward[begin] ? begin : end];
            const long long stop = bounds[range.forward[begin] ? end : begin];
            for (const long long step = i < stop ? 1 : -1; i != stop; i += step) {
                if (name) write(*name, Value{i}, false);
                run(loop.body);
            }
            begin = end;
        }
    }

    Value Interpreter::evaluate(const Expr& expr) {
        if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
            return literal->value;
        }
        if (auto* path = std::get_if<Path>(&expr.node)) return copyOf(*path);
        if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
            Value operand = evaluate(*negate->operand);
            // 0-x 无法得到 -0.0，浮点数单独处理
            if (auto* number = std::get_if<double>(&operand.data)) return {-*number};
            return binary(BinaryOp::Sub, Value{}, operand, expr.location);
        }
        if (auto* compare = std::get_if<CompareExpr>(&expr.node)) return evaluateCompare(*compare);
        if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
            // 右侧可能用 ↑ 修改左侧的变量，只有确定不会时才免去复制
            const Expr& right = *operation->rhs;
            auto* path = std::get_if<Path>(&right.node);
            bool pure = path ? !hasComputedIndex(*path) : std::holds_alternative<LiteralExpr>(right.node);
            Value lhs = pure ? view(*operation->lhs) : evaluate(*operation->lhs);
            Value rhs = view(right);
            if (operation->op == BinaryOp::Pow) return raise(3, lhs, rhs, expr.location);
            return binary(operation->op, lhs, rhs, expr.location);
        }
        if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
            return evaluateArrow(*chain);
        }
        if (auto* pair = std::get_if<PairExpr>(&expr.node)) return tupleOf(evaluatePair(*pair));
        if (auto* literal = std::get_if<SetExpr>(&expr.node)) {
            Value set{std::make_shared<Set>()};
            for (const ExprPtr& item : literal->items) insert(set, evaluate(*item), item->location);
            return set;
        }
        if (auto* flow = std::get_if<FlowExpr>(&expr.node)) {
            return evaluateFlow(*flow, true);
        }
        if (auto* literal = std::get_if<TupleExpr>(&expr.node)) {
            Tuple tuple;
            for (const ExprPtr& item : literal->items) append(tuple, evaluate(*item));
            return {std::make_shared<Tuple>(std::move(tuple))};
        }
        if (auto* access = std::get_if<AccessExpr>(&expr.node)) {
            return evaluateAccess(*access);
        }
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
            return evaluateArray(*array, false);
        }
        return evaluateObject(std::get<ObjectExpr>(expr.node), false);
    }

    Value Interpreter::view(const Expr& expr) {
        auto* path = std::get_if<Path>(&expr.node);
        if (!path) return evaluate(expr);
        std::optional<Path> storage;
        return read(resolve(*path, storage));
    }

    Value Interpreter::copyOf(const Path& path) {
        std::optional<Path> storage;
        const Path& resolved = resolve(path, storage);
        Place place = locate(resolved, false);
        if (!place.ref || !(*place.ref)->value.isContainer()) return valueAt(place, resolved);
        Ref copy = makeCell();
        copyInto(copy, *place.ref, tracker, path.location);
        return copy->value;
    }

    Value Interpreter::evaluateCompare(const CompareExpr& compare) {
        bool result = true;
        Value lhs = evaluate(*compare.operands[0]);
        for (size_t i = 0; i < compare.ops.size(); ++i) {
            const Expr& operand = *compare.operands[i + 1];
            Value rhs = evaluate(operand);
            // 已不成立时仍求值，使其中的箭头总会执行
            if (!isTrue(binary(compare.ops[i], lhs, rhs, operand.location), operand.location)) result = false;
            lhs = std::move(rhs);
        }
        return {static_cast<long long>(result)};
    }

    std::vector<Interpreter::Slot> Interpreter::slotsOf(const Expr& expr) {
        if (auto* pair = std::get_if<PairExpr>(&expr.node)) return evaluatePair(*pair);
        std::vector<Slot> slots;
        if (auto* tuple = std::get_if<TupleExpr>(&expr.node)) {
            for (const ExprPtr& item : tuple->items) {
                std::vector<Slot> inner = slotsOf(*item);
                slots.insert(slots.end(), inner.begin(), inner.end());
            }
        } else if (auto* path = std::get_if<Path>(&expr.node)) {
            std::optional<Path> storage;
            slots.push_back({resolve(*path, storage), {}});
        } else {
            slots.push_back({std::nullopt, evaluate(expr)});
        }
        return slots;
    }

    std::vector<Interpreter::Slot> Interpreter::evaluatePair(const PairExpr& pair) {
        std::vector<Slot> slots = slotsOf(*pair.first);
        for (const PairExpr::Step& step : pair.steps) {
            std::vector<Slot> operand = slotsOf(*step.operand);
            if (step.swap) swap(*slots.back().path, *operand[0].path);
            slots.insert(slots.end(), operand.begin(), operand.end());
        }
        return slots;
    }

    Value Interpreter::tupleOf(const std::vector<Slot>& slots) {
        Tuple tuple;
        for (const Slot& slot : slots) append(tuple, slot.path ? copyOf(*slot.path) : detach(slot.value, {}));
        return {std::make_shared<Tuple>(std::move(tuple))};
    }

    void Interpreter::spread(const Value& value, const std::vector<Slot>& targets, Location location, const std::vector<size_t>& sizes) {
        const Tuple* tuple = value.tuple();
        size_t total = 0;
        for (size_t size : sizes) total += size;
        const bool sliced = tuple && tuple->items.size() == total;
        if (tuple && !sliced && tuple->items.size() != targets.size()) {
            throw Error(location, "两个元组的个数不同，无法逐项赋值");
        }
        size_t offset = 0;
        for (size_t i = 0; i < targets.size(); ++i) {
            const size_t size = sliced ? sizes[i] : 1;
            Value item = tuple ? tuple->items[offset]->value : value.isContainer() ? detach(value, location) : value;
            if (size > 1) {
                Tuple part;
                for (size_t k = 0; k < size; ++k) part.items.push_back(makeCell(tuple->items[offset + k]->value));
                item = {std::make_shared<Tuple>(std::move(part))};
            }
            offset += size;
            if (targets[i].path) write(*targets[i].path, std::move(item), false);
        }
    }

    Value Interpreter::evaluateArrow(const ArrowExpr& chain, bool needResult) {
        Tuple results;
        for (const ArrowStep& step : chain.steps) {
            // 左侧是值时借用一个临时变量，源码中不可能写出它的名字
            int scratchBegin = scratchCount;
            std::optional<Path> targetStorage, amountStorage;
            const Path* target = nullptr;
            auto useScratch = [&](Value value) {
                targetStorage = Path{scratchName(++scratchCount), {}, step.location};
                variables[targetStorage->name] = makeCell(std::move(value));
                target = &*targetStorage;
            };
            // 左侧是 a←→b、a→←b 时，元组的各项与变量绑定，每次修改元组后写回
            std::vector<Slot> bound;
            std::vector<size_t> sizes;
            auto writeBack = [&] {
                if (!bound.empty()) spread(read(*target), bound, step.location, sizes);
            };
            // 从第 begin 步起还会修改左侧
            auto modifies = [&](size_t begin) {
                return std::any_of(step.ops.begin() + static_cast<std::ptrdiff_t>(begin), step.ops.end(),
                                   [](int op) { return op != arrow::right && op != arrow::join; });
            };
            if (auto* pair = step.base ? std::get_if<PairExpr>(&step.base->node) : nullptr) {
                bound = evaluatePair(*pair);
                Tuple tuple;
                for (const Slot& slot : bound) {
                    if (slot.path) localize(slot.path->name);
                    Value item = slot.path ? read(*slot.path) : slot.value;
                    sizes.push_back(item.tuple() ? item.tuple()->items.size() : 1);
                    append(tuple, item);
                }
                useScratch({std::make_shared<Tuple>(std::move(tuple))});
            } else if (step.base) {
                useScratch(evaluate(*step.base));
            } else {
                target = &resolve(step.target, targetStorage);
                if (modifies(0)) localize(target->name);
            }
            Value result = read(*target);

            // 每一步都重新读取右侧的变量；括号中的表达式只求值一次
            const Path* source = step.amount ? std::get_if<Path>(&step.amount->node) : nullptr;
            if (source) source = &resolve(*source, amountStorage);
            std::vector<Slot> amounts;  // 右侧是多个变量，可用 → 逐项赋值
            if (step.amount && std::holds_alternative<PairExpr>(step.amount->node)) amounts = slotsOf(*step.amount);
            if (step.amount && std::holds_alternative<TupleExpr>(step.amount->node)) amounts = slotsOf(*step.amount);
            auto readAmount = [&] { return source ? read(*source) : tupleOf(amounts); };
            Value amount{1LL};
            if (source || !amounts.empty()) {
                amount = readAmount();
            } else if (step.amount) {
                amount = evaluate(*step.amount);
            }

            // 右侧只作用于末尾的一段竖直箭头，或末尾的移位
            size_t tail = step.ops.size();
            if (step.amount) {
                while (tail > 0 && step.ops[tail - 1] >= 0) --tail;
                if (tail == step.ops.size()) --tail;
            }
            for (size_t i = 0; i < step.ops.size(); ++i) {
                int op = step.ops[i];
                if (op == arrow::right) {
                    if (source) assignPath(*source, *target, false);
                    if (!amounts.empty()) spread(copyOf(*target), amounts, step.location);
                    continue;
                }
                if (op == arrow::clear) {
                    reset(*target, false);
                    writeBack();
                    continue;
                }
                if (op == arrow::swap) {
                    swap(*target, *source);
                    writeBack();
                    continue;
                }
                if (op == arrow::join) {
                    Tuple tuple;
                    auto join = [&](const Value& item) {
                        sizes.push_back(item.tuple() ? item.tuple()->items.size() : 1);
                        append(tuple, item);
                    };
                    if (bound.empty()) {
                        bound.push_back({step.base ? std::nullopt : std::optional<Path>(*target), {}});
                        join(read(*target));
                    } else {
                        append(tuple, read(*target));
                    }
                    std::vector<Slot> others = amounts;
                    if (source) others.push_back({*source, {}});
                    if (others.empty()) others.push_back({std::nullopt, detach(amount, step.location)});
                    for (const Slot& slot : others) {
                        if (slot.path && modifies(i + 1)) localize(slot.path->name);
                        join(slot.path ? read(*slot.path) : slot.value);
                        bound.push_back(slot);
                    }
                    useScratch({std::make_shared<Tuple>(std::move(tuple))});
                    continue;
                }
                if (op == arrow::left) {
                    if (!step.amount) {
                        reset(*target, false);
                    } else if (source) {
                        assignPath(*target, *source, false);
                    } else {
                        write(*target, amount.isContainer() ? detach(amount, step.location) : amount, false);
                    }
                    writeBack();
                    continue;
                }
                if (i > 0) {
                    result = read(*target);
                    if (source || !amounts.empty()) amount = readAmount();
                }
                bool tailing = i >= tail;
                if (op >= 2 && !tailing && std::holds_alternative<long long>(result.data)) continue;  // a↑↑ 就是 a
                const Value unit{1LL};
                const Value& operand = tailing ? amount : unit;
                if (op == arrow::down) {
                    result = binary(BinaryOp::Sub, result, operand, step.location);
                } else if (op == 1 && !tailing) {
                    result = increase(result, step.location);
                } else if (op >= 2 && !tailing) {
                    result = climb(op, result, step.location);
                } else if (op == arrow::insert || op == arrow::remove) {
                    if (!locate(*target, false).ref) result = {None{}};
                    auto change = [&](const Value& container) {
                        if (op == arrow::insert) return insert(container, operand, step.location);
                        return remove(container, step.amount && tailing ? &operand : nullptr, step.location);
                    };
                    // 与变量绑定的元组，分别作用于每个变量；其他元组本身就是容器
                    if (bound.empty()) {
                        result = change(result);
                    } else {
                        result = elementwise(result, Value{}, step.location, [&](const Value& item, const Value&) { return change(item); });
                    }
                } else if (op > 0) {
                    result = raise(op, result, operand, step.location);
                } else {
                    result = shift(op == arrow::shiftLeft, result, operand, step.location);
                }
                write(*target, result, false);
                writeBack();
            }
            result = needResult ? read(*target) : Value{};
            if (needResult && step.ops.back() == arrow::swap) {
                Tuple tuple;
                append(tuple, copyOf(*target));
                append(tuple, copyOf(*source));
                result.data = std::make_shared<Tuple>(std::move(tuple));
            }
            for (; scratchCount > scratchBegin; --scratchCount) variables.erase(scratchName(scratchCount));

            if (!needResult) continue;
            if (result.isContainer()) result = detach(result, step.location);
            if (chain.steps.size() == 1) return result;
            append(results, std::move(result));
        }
        return {std::make_shared<Tuple>(std::move(results))};
    }

    Value Interpreter::insert(const Value& container, const Value& element, Location location) {
        // 元组就是多个值，逐个加入。加入的是副本，且可能就是 container 自身，因此先复制
        const Value copy = element.isContainer() ? detach(element, location) : element;
        std::vector<Value> values;
        if (Tuple* tuple = copy.tuple()) {
            for (const Ref& item : tuple->items) values.push_back(item->value);
        } else {
            values.push_back(copy);
        }

        // 数组、集合和对象原地修改，使其余元素的绑定不变，也免去复制
        const Value result = container.isNone() ? Value{std::make_shared<Array>()} : container;
        if (Tuple* tuple = result.tuple()) {
            Tuple longer = *tuple;
            for (Value& value : values) longer.items.push_back(makeCell(std::move(value)));
            return {std::make_shared<Tuple>(std::move(longer))};
        }
        for (Value& value : values) {
            if (Array* array = result.array()) {
                array->items.push_back(makeCell(std::move(value)));
            } else if (Set* set = result.set()) {
                set->add(std::move(value), location);
            } else if (Object* object = result.object()) {
                if (!value.object()) throw Error(location, std::string("向对象中加入的必须是对象，不能是") + value.typeName());
                for (const Member& member : value.object()->members) {
                    std::string key = toText(member.key->value);
                    if (Member* existing = key.empty() ? nullptr : object->findKey(key)) {
                        store(*existing->value, member.value->value, location);
                    } else {
                        object->add({makeCell(member.key->value), "", member.value});
                    }
                }
            } else {
                throw Error(location, std::string("无法向") + result.typeName() + "中加入元素");
            }
        }
        return result;
    }

    Value Interpreter::remove(const Value& container, const Value* element, Location location) {
        std::vector<Value> values;
        if (element && element->tuple()) {
            for (const Ref& item : element->tuple()->items) values.push_back(item->value);
        } else if (element) {
            values.push_back(element->isContainer() ? detach(*element, location) : *element);
        }
        // 移除第一个相等的元素，没有则不变
        auto removeFrom = [&](auto& items) {
            if (!element && !items.empty()) items.pop_back();
            for (const Value& value : values) {
                auto it = std::find_if(items.begin(), items.end(), [&](const Ref& item) { return equal(item->value, value, location); });
                if (it != items.end()) items.erase(it);
            }
        };

        if (container.isNone()) return container;
        if (Array* array = container.array()) {
            removeFrom(array->items);
            if (array->items.empty()) array->first = 0;
        } else if (Tuple* tuple = container.tuple()) {
            Tuple shorter = *tuple;
            removeFrom(shorter.items);
            if (shorter.items.empty()) return {None{}};
            if (shorter.items.size() == 1) return shorter.items[0]->value;  // 元组至少两项
            return {std::make_shared<Tuple>(std::move(shorter))};
        } else if (Set* set = container.set()) {
            if (!element) set->removeLast(location);
            for (const Value& value : values) set->remove(value, location);
        } else if (Object* object = container.object()) {
            if (!element && !object->members.empty()) object->remove(object->members.back());
            for (const Value& value : values) {
                std::vector<std::string> keys;
                if (value.object()) {
                    for (const Member& member : value.object()->members) keys.push_back(toText(member.key->value));
                } else {
                    keys.push_back(keyText(value, location));
                }
                for (const std::string& key : keys) {
                    if (Member* member = object->findKey(key)) object->remove(*member);
                }
            }
        } else {
            throw Error(location, std::string("无法从") + container.typeName() + "中移除元素");
        }
        return container;
    }

    Value Interpreter::detach(const Value& value, Location location) {
        Ref copy = makeCell();
        copyInto(copy, makeCell(value), tracker, location);
        return copy->value;
    }

    Value Interpreter::evaluateFlow(const FlowExpr& flow, bool needResult) {
        // 当前的左侧：一个变量，多个变量（组成元组），或者一个值
        std::optional<Path> place;
        std::vector<Slot> slots;
        Value value;
        auto pathOf = [&](const Expr& expr) {
            std::optional<Path> storage;
            return resolve(std::get<Path>(expr.node), storage);
        };
        auto current = [&]() -> Value {
            if (!slots.empty()) return tupleOf(slots);
            return place ? copyOf(*place) : value;
        };
        auto clear = [&] {
            if (place) reset(*place, false);
            for (const Slot& slot : slots) reset(*slot.path, false);
        };

        const bool modified = !flow.steps.empty() && (flow.steps[0].kind == FlowStep::Take || flow.steps[0].kind == FlowStep::Clear);
        if (std::holds_alternative<Path>(flow.first->node)) {
            place = pathOf(*flow.first);
        } else if (modified || std::holds_alternative<PairExpr>(flow.first->node)) {
            slots = slotsOf(*flow.first);
        } else {
            value = evaluate(*flow.first);
        }
        if (flow.clear) clear();

        for (const FlowStep& step : flow.steps) {
            switch (step.kind) {
                case FlowStep::Nothing:
                    break;
                case FlowStep::Assign: {
                    if (!std::holds_alternative<Path>(step.operand->node)) {
                        std::vector<Slot> targets = slotsOf(*step.operand);
                        spread(current(), targets, step.operand->location);
                        slots = std::move(targets);
                        place.reset();
                        break;
                    }
                    Path target = pathOf(*step.operand);
                    if (place) {
                        assignPath(target, *place, false);
                    } else {
                        write(target, current(), false);
                    }
                    place = std::move(target);
                    slots.clear();
                    break;
                }
                case FlowStep::Clear:
                    clear();
                    break;
                case FlowStep::Take:
                    if (!slots.empty()) {
                        spread(evaluate(*step.operand), slots, step.operand->location);
                    } else if (std::holds_alternative<Path>(step.operand->node)) {
                        Path source = pathOf(*step.operand);
                        assignPath(*place, source, false);
                        place = std::move(source);
                    } else {
                        write(*place, evaluate(*step.operand), false);
                    }
                    break;
            }
        }
        // 清空或赋值后，右侧可能已不在原处，因此不需要结果时不去读取
        return needResult ? current() : Value{};
    }

    void Interpreter::swap(const Path& left, const Path& right) {
        // 交换单元的内容而不是单元本身，绑定到两处的变量随之看到新内容
        Ref l = *locate(left, true).ref;
        Ref r = *locate(right, true).ref;
        if (l == r) return;
        checkKey(*l, r->value, left.location);
        checkKey(*r, l->value, right.location);
        std::swap(l->value, r->value);
        // 除 l、r 自身外只有变量表持有时，才是可以存放元组的普通变量
        if (!left.segments.empty() || l.use_count() > 2) l->value = toJsonItem(l->value);
        if (!right.segments.empty() || r.use_count() > 2) r->value = toJsonItem(r->value);
        // 与自己的内部交换会形成循环
        tracker.track(l);
        tracker.track(r);
    }

    Value Interpreter::evaluateAccess(const AccessExpr& access) {
        // 元组按数组取其中一项
        Ref root = makeCell(toJsonItem(evaluate(*access.base)));
        std::optional<Path> storage;
        const Path& path = resolve(access.path, storage);
        if (!root->value.isContainer()) {
            throw Error(path.location, std::string("无法从") + root->value.typeName() +
                                           "中取元素。'↑' 优先于 '.'，要加上元素请写成 a↑(b.x)");
        }
        return valueAt(walk({&root}, false, path, false, false), path);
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
            // 变量在这里第一次出现时，由这个键声明它，等同于写了 bind
            bool linked = entry.bound || (!entry.quoted && !variables.count(entry.key));
            Member member{evaluateKey(entry, linked), entry.quoted ? "" : entry.key, nullptr, linked};
            member.value = evaluateItem(*entry.value, linking);
            if (linked) stable = false;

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
            std::optional<Path> storage;
            const Path& resolved = resolve(*path, storage);
            if (linking) return link(resolved);
            Place place = locate(resolved, false);
            if (!place.ref) return makeCell(valueAt(place, resolved));
            Ref cell = makeCell();
            copyInto(cell, *place.ref, tracker, expr.location);
            cell->value = toJsonItem(cell->value);
            return cell;
        }
        return makeCell(toJsonItem(evaluate(expr)));
    }

    Ref Interpreter::evaluateKey(const ObjectExpr::Entry& entry, bool link) {
        if (entry.quoted) return makeCell({entry.key});
        auto it = variables.find(entry.key);
        if (it == variables.end()) {
            // 变量未定义时是匿名键，变量也随之成为 ""
            localize(entry.key);
            Ref key = makeCell({std::string()});
            tracker.track(key);
            variables[entry.key] = key;
            return key;
        }
        keyText(it->second->value, entry.location);
        if (!link) return makeCell(it->second->value);
        tracker.track(it->second);
        return it->second;
    }

    long long Interpreter::indexOf(const Segment& segment, Location location) {
        const std::string& text = segment.text;
        if (segment.kind == Segment::Index) {
            long long number = 0;
            if (std::from_chars(text.data(), text.data() + text.size(), number).ec != std::errc{}) {
                using Limits = std::numeric_limits<long long>;
                number = text[0] == '-' ? Limits::min() : Limits::max();
            }
            return number;
        }
        Value index{nullptr};
        if (segment.kind == Segment::Word) index = read(Path{text, {}, location});
        auto* number = std::get_if<long long>(&index.data);
        if (!number) throw Error(location, "下标 '" + text + "' 不是整数");
        return *number;
    }

    Interpreter::Place Interpreter::descend(Value& container, const Segment& segment, Location location,
                                            bool create) {
        if (Tuple* tuple = container.tuple()) {
            long long position = indexOf(segment, location);
            if (position >= 0 && position < static_cast<long long>(tuple->items.size())) {
                return {&tuple->items[static_cast<size_t>(position)]};
            }
            if (create) throw Error(location, "元组的项数固定，没有下标 '" + segment.text + "'");
            return {};
        }
        if (Array* array = container.array()) {
            long long position = indexOf(segment, location);
            auto size = static_cast<long long>(array->items.size());
            long long offset = 0;
            bool overflow = __builtin_sub_overflow(position, array->first, &offset);
            if (overflow || offset < 0 || offset >= size) {
                if (!create) return {};
                if (overflow || offset < -maxArrayGap || offset - size > maxArrayGap) {
                    throw Error(location, "数组下标 '" + segment.text + "' 离已有元素太远");
                }
                for (; offset < 0; ++offset, --array->first) array->items.push_front(makeCell());
                while (static_cast<long long>(array->items.size()) <= offset) array->items.push_back(makeCell());
            }
            return {&array->items[static_cast<size_t>(offset)]};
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
        if (create) localize(path.name);
        auto it = variables.find(path.name);
        bool created = it == variables.end();
        if (created) {
            if (!create) return {};
            it = variables.emplace(path.name, makeCell()).first;
        }
        return walk({&it->second}, created, path, create, toValue);
    }

    Interpreter::Place Interpreter::walk(Place place, bool created, const Path& path, bool create, bool toValue) {
        for (const Segment& segment : path.segments) {
            // 刚补上的变量、键或元素以及 none，还要继续进入时按下一段成为数组或对象
            if (created || (*place.ref)->value.isNone()) {
                if (!create) return {};
                Value& value = (*place.ref)->value;
                if (segment.kind == Segment::Index) {
                    value.data = std::make_shared<Array>();
                } else {
                    value.data = std::make_shared<Object>();
                }
            }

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

    const Path& Interpreter::resolve(const Path& path, std::optional<Path>& storage) {
        if (!hasComputedIndex(path)) return path;
        storage = path;
        for (Segment& segment : storage->segments) {
            if (!segment.index) continue;
            Value index = view(*segment.index);
            auto* number = std::get_if<long long>(&index.data);
            if (!number) {
                throw Error(segment.index->location, std::string("数组下标不能是") + index.typeName());
            }
            segment.text = std::to_string(*number);
            segment.index = nullptr;
        }
        return *storage;
    }

    Value Interpreter::read(const Path& path) { return valueAt(locate(path, false), path); }

    Value Interpreter::valueAt(const Place& place, const Path& path) {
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

    void Interpreter::reset(const Path& path, bool toValue) {
        bool existing = locate(path, false, toValue).ref;
        Place place = locate(path, true, toValue);
        Cell& cell = **place.ref;
        Value value = place.key ? Value{std::string()} : existing ? emptyOf(cell.value) : Value{None{}};
        store(cell, std::move(value), path.location);
    }

    void Interpreter::assign(const AssignStmt& stmt) {
        std::optional<Path> sourceStorage, targetStorage;
        if (!stmt.value) return reset(resolve(stmt.target, targetStorage), stmt.toValue);
        if (auto* path = std::get_if<Path>(&stmt.value->node)) {
            const Path& source = resolve(*path, sourceStorage);
            return assignPath(resolve(stmt.target, targetStorage), source, stmt.toValue);
        }

        bool fresh = stmt.target.segments.empty() && !variables.count(stmt.target.name);
        Value value = evaluate(*stmt.value);
        // a={a:1} 中的键刚声明了 a，随即被整个对象取代，不再与键名绑定
        if (fresh && value.isContainer()) {
            auto it = variables.find(stmt.target.name);
            if (it != variables.end() && !it->second->owners.empty()) variables.erase(it);
        }
        write(resolve(stmt.target, targetStorage), std::move(value), stmt.toValue);
    }

    void Interpreter::assignPath(const Path& target, const Path& source, bool toValue) {
        localize(target.name);
        Place origin = locate(source, false);
        if (!origin.ref || !(*origin.ref)->value.isContainer()) {
            write(target, valueAt(origin, source), toValue);
            return;
        }
        if ((*origin.ref)->value.tuple()) {
            write(target, copyOf(source), toValue);
            return;
        }

        // 直接复制到目标单元，使副本中指向自身的引用指向目标。先复制再补上目标，否则 a.x=a 会多出 x
        Ref from = *origin.ref;
        Place place = locate(target, false, toValue);
        if (place.ref) {
            Ref cell = *place.ref;
            checkKey(*cell, from->value, target.location);
            copyInto(cell, from, tracker, source.location);
            return;
        }
        Ref copy = makeCell();
        copyInto(copy, from, tracker, source.location);
        place = locate(target, true, toValue);
        checkKey(**place.ref, copy->value, target.location);
        *place.ref = std::move(copy);
    }

    void Interpreter::bind(const BindStmt& stmt) {
        std::optional<Path> leftStorage, rightStorage;
        const Path& left = resolve(stmt.target, leftStorage);
        const Path* right = std::get_if<Path>(&stmt.source->node);
        if (!right) {
            // 先补上左侧，右侧的字面量才能引用到它
            Ref cell = link(left);
            store(*cell, evaluateItem(*stmt.source, true)->value, left.location);
            return;
        }
        right = &resolve(*right, rightStorage);

        // 左侧已存在时右侧跟随左侧；左侧的值还不存在时取右侧的
        bool key = !left.segments.empty() && left.segments.back().kind == Segment::Quoted;
        bool forward = key || locate(left, false).ref;
        Ref cell = link(forward ? left : *right);
        const Path& follower = forward ? *right : left;
        Place place = locate(follower, true);
        if (place.key) throw Error(follower.location, "bind 的右侧不能是键名");
        std::swap(*place.ref, cell);
    }

}  // namespace rp
