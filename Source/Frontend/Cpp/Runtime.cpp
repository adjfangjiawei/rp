#include "Runtime.h"

#include "Cpp.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace rp {

    namespace {

        // 一次写入最多可在数组首尾补上的元素个数，防止写错下标耗尽内存
        constexpr long long maxArrayGap = 1000000;

        // 可以求幂集的最大元素个数
        constexpr size_t maxPowerSetSize = 16;

        // 重复字符串所得结果的最大字节数
        constexpr size_t maxTextSize = 100000000;

        // 连接字节所得结果的最大长度
        constexpr size_t maxBytesSize = size_t{1} << (sizeof(size_t) > 4 ? 32 : 30);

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
            if (value.bytes()) return {std::make_shared<Bytes>()};
            if (Tuple* tuple = value.tuple()) {
                Tuple result;
                for (const Ref& item : tuple->items) result.items.push_back(makeCell(emptyOf(item->value)));
                return {std::make_shared<Tuple>(std::move(result))};
            }
            if (Struct* instance = value.instance()) {
                if (instance->visiting) return {};  // 循环引用
                instance->visiting = true;
                auto result = std::make_shared<Struct>(instance->type);
                for (const auto& [name, cell] : instance->fields) result->fields.emplace(name, makeCell(emptyOf(cell->value)));
                instance->visiting = false;
                return {std::move(result)};
            }
            if (const Pointer* pointer = value.pointer()) {
                return {std::make_shared<Pointer>(Pointer{nullptr, pointer->bound, false})};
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

        // 并、差、交，保持左侧元素的次序，并集新增的元素在后
        Value combineSets(BinaryOp op, const Set& lhs, const Set& rhs, Location location) {
            auto result = std::make_shared<Set>();
            for (const Value& item : lhs.items) {
                if (op == BinaryOp::Add || rhs.has(item, location) == (op == BinaryOp::Mul)) result->add(item, location);
            }
            if (op == BinaryOp::Add) {
                for (const Value& item : rhs.items) result->add(item, location);
            }
            return {std::move(result)};
        }

        unsigned char byteOf(const Value& value, Location location) {
            auto* number = std::get_if<long long>(&value.data);
            if (!number) throw Error(location, std::string("字节应为 0 到 255 的整数，不能是") + value.typeName());
            if (*number < 0 || *number > 255) throw Error(location, "字节应为 0 到 255 的整数，不能是 " + std::to_string(*number));
            return static_cast<unsigned char>(*number);
        }

        void splice(Bytes& bytes, size_t position, size_t count, std::string_view content, Location location) {
            try {
                bytes.splice(position, count, content);
            } catch (const std::runtime_error& error) {
                throw Error(location, std::string("无法写入映射的文件：") + error.what());
            }
        }

        // 不在范围内时在首尾补 0
        void setByte(Bytes& bytes, long long position, const Value& value, Location location) {
            const unsigned char byte = byteOf(value, location);
            const auto size = static_cast<long long>(bytes.size());
            long long offset = 0;
            const bool overflow = __builtin_sub_overflow(position, bytes.first, &offset);
            if (overflow || offset < -maxArrayGap || offset - size > maxArrayGap) {
                throw Error(location, "下标 '" + std::to_string(position) + "' 离已有的字节太远");
            }
            if (offset < 0) {
                if (bytes.isMapped()) throw Error(location, "文件的开头之前不能再有内容，下标不能是负数");
                splice(bytes, 0, 0, std::string(static_cast<size_t>(-offset), '\0'), location);
                bytes.first = position;
                offset = 0;
            } else if (offset >= size) {
                splice(bytes, bytes.size(), 0, std::string(static_cast<size_t>(offset - size + 1), '\0'), location);
            }
            bytes.set(static_cast<size_t>(offset), byte);
        }

        // ---- 字符串的字符：按字符下标，与 array() 的元素一致 ----

        std::size_t textCharSize(std::string_view text) {
            const std::size_t size = rp_bridge::characterSize(text);
            return size == 0 ? 1 : size;  // 不是 UTF-8 时按单个字节算
        }

        std::size_t textCharCount(std::string_view text) {
            std::size_t count = 0;
            while (!text.empty()) {
                text.remove_prefix(textCharSize(text));
                ++count;
            }
            return count;
        }

        // 第 position 个字符的字节范围（假设在范围内）
        std::pair<std::size_t, std::size_t> textCharRange(std::string_view text, std::size_t position) {
            std::size_t at = 0;
            for (std::size_t i = 0; i < position; ++i) at += textCharSize(text.substr(at));
            return {at, at + textCharSize(text.substr(at))};
        }

        // 把第 position 个字符换成 value 的第一个字符；value 是字符串的第一个字符，空则删去该字符，none 也删去
        void setTextChar(std::string& text, long long position, const Value& value, Location location) {
            std::string replacement;
            if (!value.isNone()) {
                auto* other = std::get_if<std::string>(&value.data);
                if (!other) {
                    throw Error(location, std::string("字符串的字符应为字符串，不能是") + value.typeName());
                }
                if (!other->empty()) replacement = other->substr(0, textCharSize(*other));
            }
            const auto [begin, end] = textCharRange(text, static_cast<std::size_t>(position));
            text.replace(begin, end - begin, replacement);
        }

        // 字节，以及可以接在字节后面的字符串，none 是空的
        std::optional<std::string_view> contentOf(const Value& value) {
            if (Bytes* bytes = value.bytes()) return bytes->view();
            if (auto* text = std::get_if<std::string>(&value.data)) return *text;
            if (value.isNone()) return std::string_view();
            return std::nullopt;
        }

        Value join(std::string_view first, std::string_view second, Location location) {
            if (first.size() + second.size() > maxBytesSize) throw Error(location, "字节过多");
            std::string content;
            content.reserve(first.size() + second.size());
            content.append(first).append(second);
            return {std::make_shared<Bytes>(std::move(content))};
        }

        Value binary(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
            if (op == BinaryOp::Equal || op == BinaryOp::NotEqual) {
                // 布尔与数值不能比较：静默返回假会掩盖类型错误（如 has(字典)==false）
                const bool leftBool = std::holds_alternative<bool>(lhs.data), rightBool = std::holds_alternative<bool>(rhs.data);
                const bool leftNumber = std::holds_alternative<long long>(lhs.data) || std::holds_alternative<double>(lhs.data);
                const bool rightNumber = std::holds_alternative<long long>(rhs.data) || std::holds_alternative<double>(rhs.data);
                if ((leftBool && rightNumber) || (rightBool && leftNumber))
                    throw Error(location, std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() + "进行比较大小");
                return {op == BinaryOp::Equal ? equal(lhs, rhs, location) : !equal(lhs, rhs, location)};
            }

            bool arithmetic = op <= BinaryOp::Mod;
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            if (li && ri && op != BinaryOp::Div) {
                if (arithmetic) return {integerArithmetic(op, *li, *ri, location)};
                return {compare(op, *li, *ri)};
            }

            auto* ld = std::get_if<double>(&lhs.data);
            auto* rd = std::get_if<double>(&rhs.data);
            if ((li || ld) && (ri || rd)) {
                double l = ld ? *ld : static_cast<double>(*li);
                double r = rd ? *rd : static_cast<double>(*ri);
                if (arithmetic) return {floatArithmetic(op, l, r, location)};
                return {compare(op, l, r)};
            }

            if (lhs.bytes() || rhs.bytes()) {
                if (op == BinaryOp::Add && (lhs.bytes() || isNeutral(lhs))) {
                    const auto first = contentOf(lhs);
                    const auto second = contentOf(rhs);
                    if (first && second) return join(*first, *second, location);
                }
                if (!arithmetic && lhs.bytes() && rhs.bytes()) return {compare(op, lhs.bytes()->view(), rhs.bytes()->view())};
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

            if ((op == BinaryOp::Add || op == BinaryOp::Sub || op == BinaryOp::Mul) && lhs.set() && rhs.set()) {
                return combineSets(op, *lhs.set(), *rhs.set(), location);
            }

            if (arithmetic && (lhs.tuple() || rhs.tuple())) {
                return elementwise(lhs, rhs, location,
                                   [&](const Value& l, const Value& r) { return binary(op, l, r, location); });
            }

            // 字符串按编码的次序比较
            auto* lt = std::get_if<std::string>(&lhs.data);
            auto* rt = std::get_if<std::string>(&rhs.data);
            if (!arithmetic && lt && rt) return {compare(op, *lt, *rt)};

            auto* le = std::get_if<Enum>(&lhs.data);
            auto* re = std::get_if<Enum>(&rhs.data);
            if (!arithmetic && le && re && le->type == re->type) return {compare(op, le->value(), re->value())};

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
            if (level > 2) throw Error(location, "没有右侧时，集合只支持 '↑↑'，即幂集");
            return powerSet(*value.set(), location);
        }

        // 枚举中的下一项或上一项，首尾相接
        Enum stepEnum(const Enum& item, bool forward) {
            const size_t count = item.type->members.size();
            return {item.type, (item.index + (forward ? 1 : count - 1)) % count};
        }

        // 数组地址移一位：↑ 是下一个元素，↓ 是上一个
        Value moveAddress(const Value& value, long long step) {
            Pointer moved = *value.pointer();
            moved.index += step;
            moved.target = moved.index >= 0 && moved.index < static_cast<long long>(moved.array->items.size())
                               ? moved.array->items[static_cast<size_t>(moved.index)]
                               : nullptr;
            return {std::make_shared<Pointer>(std::move(moved))};
        }

        bool isArrayAddress(const Value& value) {
            const Pointer* pointer = value.pointer();
            return pointer && pointer->array && !pointer->isRaw;
        }

        // 没有右侧的 ↓：数字减1，枚举取上一项，数组地址移上一个元素
        Value decrease(const Value& value, Location location) {
            const Value unit{1LL};
            if (value.tuple()) {
                return elementwise(value, unit, location, [&](const Value& item, const Value&) { return decrease(item, location); });
            }
            if (auto* item = std::get_if<Enum>(&value.data)) return {stepEnum(*item, false)};
            if (isArrayAddress(value)) return moveAddress(value, -1);
            return binary(BinaryOp::Sub, value, unit, location);
        }

        // 没有右侧的 ↑：数字加1，枚举取下一项，集合再套一层，字符串再重复一次，空字符串成为一个空格
        Value increase(const Value& value, Location location) {
            if (auto* number = std::get_if<long long>(&value.data)) {
                return {integerArithmetic(BinaryOp::Add, *number, 1, location)};
            }
            const Value unit{1LL};
            if (value.tuple()) {
                return elementwise(value, unit, location, [&](const Value& item, const Value&) { return increase(item, location); });
            }
            auto* text = std::get_if<std::string>(&value.data);
            if (isArrayAddress(value)) return moveAddress(value, 1);
            if (auto* item = std::get_if<Enum>(&value.data)) return {stepEnum(*item, true)};
            if (Set* set = value.set()) {
                auto result = std::make_shared<Set>();
                result->add({std::make_shared<Set>(*set)}, location);
                return {std::move(result)};
            }
            if (value.bytes()) return binary(BinaryOp::Add, value, value, location);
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

        // 连续 level 个 ↓ 的运算，与同样个数的 ↑ 相反：2 除、3 以 lhs 为底 rhs 的对数。
        // 对数是使 lhs↑↑↑x 等于 rhs 的 x；4 以上同样是右侧的层数，取使 lhs↑…↑x 不超过 rhs 的最大整数
        Value lower(int level, const Value& lhs, const Value& rhs, Location location) {
            if (hasText(lhs) || hasText(rhs)) throw Error(location, "字符串不支持连续的 '↓'");
            if (level == 2) return binary(BinaryOp::Div, lhs, rhs, location);
            if (lhs.tuple() || rhs.tuple()) {
                return elementwise(lhs, rhs, location,
                                   [&](const Value& l, const Value& r) { return lower(level, l, r, location); });
            }
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            auto* ld = std::get_if<double>(&lhs.data);
            auto* rd = std::get_if<double>(&rhs.data);
            if (!(li || ld) || !(ri || rd)) {
                throw Error(location, std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() + "进行对数运算");
            }
            if (level == 3) {
                const double base = ld ? *ld : static_cast<double>(*li);
                const double power = rd ? *rd : static_cast<double>(*ri);
                if (base <= 0 || base == 1 || power <= 0) throw Error(location, "对数的底必须是不为1的正数，真数必须是正数");
                const double result = std::log(power) / std::log(base);
                // 恰为整数次方时去掉误差，如 5↓↓↓125 是 3.0
                const double nearest = std::round(result);
                return {std::pow(base, nearest) == power ? nearest : result};
            }
            if (!li || !ri || *li < 2 || *ri < 1) throw Error(location, "四个以上的 '↓' 要求左侧是大于1的整数，右侧是正整数");
            long long height = 0;
            try {
                while (hyperPower(level, *li, height + 1, location) <= *ri) ++height;
            } catch (const Error&) {
                // 溢出，已超过 rhs
            }
            return {height};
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
            if (Bytes* bytes = value.bytes()) {
                const std::string_view view = bytes->view();
                const size_t moved = std::min(static_cast<size_t>(*count), view.size());
                auto result = std::make_shared<Bytes>(std::string(view.substr(left ? moved : 0, view.size() - moved)));
                if (result->size() > 0) result->first = bytes->first;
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
            if (const Pointer* pointer = value.pointer()) return pointer->isRaw ? pointer->raw != 0 : pointer->locked() != nullptr;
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
            if (text == toText(cell.value)) return;
            for (Object* owner : cell.owners) {
                bool repeated = std::count(cell.owners.begin(), cell.owners.end(), owner) > 1;
                if (!text.empty() && (repeated || owner->findKey(text))) throw Error(location, "键 \"" + text + "\" 已存在");
            }
            for (Object* owner : cell.owners) owner->forget();
        }

        // 单词优先匹配不加引号的变量键，其次匹配键名
        Member* findMember(Object& object, const Segment& segment) {
            if (segment.kind == Segment::Word) {
                if (Member* member = object.findVariable(segment.text)) return member;
            }
            return object.findKey(segment.shown());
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

    }  // namespace

    void Runtime::store(Cell& cell, Value value, Location location) {
        checkKey(cell, value, location);
        touch(cell, location);
        cell.value = std::move(value);
    }

    void Runtime::note(const std::shared_ptr<Object>& object, std::optional<std::string> key, Location location) {
        if (notifying) return;
        if (!changes.empty() && changes.back().object == object && changes.back().key == key) return;
        changes.push_back({object, std::move(key), location});
    }

    void Runtime::touch(const Cell& cell, Location location) {
        if (!cell.watched) return;
        auto it = watched.find(&cell);
        if (it == watched.end()) return;
        if (auto object = it->second.first.lock()) note(object, it->second.second, location);
    }

    void Runtime::share(const Place& place) {
        if (!live) return;
        (*place.ref)->watched = true;
        watched[place.ref->get()] = {live, liveKey};
        live = nullptr;
    }

    void Runtime::sync() {
        if (changes.empty() || notifying) return;
        struct Guard {
            Runtime& runtime;
            explicit Guard(Runtime& runtime) : runtime(runtime) { runtime.notifying = true; }
            ~Guard() { runtime.notifying = false; }
        } guard(*this);
        for (const Change& change : std::exchange(changes, {})) {
            const Watch watch = *change.object->watch;
            const Operand function(Value{watch.function});
            Invocation invocation = beginMethod(&function, "call", 3, nullptr, false, change.location);
            addArgument(invocation, Value{change.object}, change.location);
            addArgument(invocation, watch.id, change.location);
            addArgument(invocation, change.key ? Value{*change.key} : Value{None{}}, change.location);
            invoke(invocation, false);
        }
    }

    Value Runtime::keepMapping(const Path& target, Value value, Location location) {
        Bytes* bytes = value.bytes();
        if (!bytes) return value;
        const Value current = read(target);
        if (!current.bytes() || current.bytes() == bytes || !current.bytes()->isMapped()) return value;
        splice(*current.bytes(), 0, current.bytes()->size(), bytes->view(), location);
        return current;
    }

    void Runtime::print(const Value& value, Location location) { output << toText(value, location) << '\n'; }

    Value Runtime::arithmetic(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
        if (op == BinaryOp::And) return {truth(lhs, location) && truth(rhs, location)};
        if (op == BinaryOp::Or) return {truth(lhs, location) || truth(rhs, location)};
        if (op == BinaryOp::Equal || op == BinaryOp::NotEqual) {
            // 同类型的整数、文本、布尔直接比较：解析器对标记文本的相等判断很多，省掉 Comparer 的访问分发
            if (const auto* li = std::get_if<long long>(&lhs.data); li) {
                if (const auto* ri = std::get_if<long long>(&rhs.data); ri) return {op == BinaryOp::Equal ? *li == *ri : *li != *ri};
            } else if (const auto* ls = std::get_if<std::string>(&lhs.data); ls) {
                if (const auto* rs = std::get_if<std::string>(&rhs.data); rs) return {op == BinaryOp::Equal ? *ls == *rs : *ls != *rs};
            } else if (const auto* lb = std::get_if<bool>(&lhs.data); lb) {
                if (const auto* rb = std::get_if<bool>(&rhs.data); rb) return {op == BinaryOp::Equal ? *lb == *rb : *lb != *rb};
            }
        }
        if (op == BinaryOp::Equal || op == BinaryOp::NotEqual) {
            const bool leftBool = std::holds_alternative<bool>(lhs.data), rightBool = std::holds_alternative<bool>(rhs.data);
            const bool leftNumber = std::holds_alternative<long long>(lhs.data) || std::holds_alternative<double>(lhs.data);
            const bool rightNumber = std::holds_alternative<long long>(rhs.data) || std::holds_alternative<double>(rhs.data);
            if ((leftBool && rightNumber) || (rightBool && leftNumber))
                throw Error(location, std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() + "进行比较大小");
        }
        if (lhs.pointer() || rhs.pointer()) {
            if (lhs.pointer() && rhs.pointer()) {
                if (op == BinaryOp::Equal) return {equal(lhs, rhs, location)};
                if (op == BinaryOp::NotEqual) return {!equal(lhs, rhs, location)};
                if (op > BinaryOp::Pow) {  // 比较大小：层级对齐（升等）后按所指单元的地址
                    const Pointer *l = lhs.pointer(), *r = rhs.pointer();
                    int steps = 0;
                    Ref holdL, holdR;  // 沿链取单元时持有它们，l/r 指向其中的指针值
                    while (l->bound > r->bound) {
                        holdL = l->locked();
                        if (!holdL || !holdL->value.pointer() || ++steps > 128) throw Error(location, "指针层级不同，不能比较大小");
                        l = holdL->value.pointer();
                    }
                    while (r->bound > l->bound) {
                        holdR = r->locked();
                        if (!holdR || !holdR->value.pointer() || ++steps > 128) throw Error(location, "指针层级不同，不能比较大小");
                        r = holdR->value.pointer();
                    }
                    const auto a = reinterpret_cast<std::uintptr_t>(l->locked().get());
                    const auto b = reinterpret_cast<std::uintptr_t>(r->locked().get());
                    const long long cmp = a == b ? 0 : a < b ? -1 : 1;
                    return {op == BinaryOp::Less ? cmp < 0 : op == BinaryOp::LessEqual ? cmp <= 0
                                                : op == BinaryOp::Greater      ? cmp > 0
                                                                               : cmp >= 0};
                }
                throw Error(location, "指针不能进行算术运算");
            }
            // 一边是指针：完全解引用后再运算，空指针按 none
            return arithmetic(op, plainValue(lhs, location), plainValue(rhs, location), location);
        }
        if (lhs.instance() || rhs.instance() || lhs.tuple() || rhs.tuple()) {
            if (auto result = overload(op, lhs, rhs, location)) return *result;
        }
        return op == BinaryOp::Pow ? raise(3, lhs, rhs, location) : binary(op, lhs, rhs, location);
    }

    namespace {

        const Runtime::Method* findOperator(const Value& value, const std::string& name) {
            if (!value.instance()) return nullptr;
            for (const StructType* type = value.instance()->type; type; type = type->base) {
                const auto& candidates = static_cast<const Runtime::Type*>(type)->methodsNamed(name);
                if (!candidates.empty()) return candidates.front();
            }
            return nullptr;
        }

        bool hasInstance(const Value& value) {
            if (value.instance()) return true;
            const Tuple* tuple = value.tuple();
            return tuple && std::any_of(tuple->items.begin(), tuple->items.end(), [](const Ref& item) { return item->value.instance(); });
        }

        std::string arrowText(int op) {
            const int count = op > arrow::fall ? op - arrow::fall : op;
            if (op > 0) {
                std::string text;
                for (int i = 0; i < count; ++i) text += op > arrow::fall ? "↓" : "↑";
                return text;
            }
            switch (op) {
                case arrow::down: return "↓";
                case arrow::right: return "→";
                case arrow::left: return "←";
                case arrow::shiftRight: return "→→";
                case arrow::shiftLeft: return "←←";
                case arrow::insert: return "←←←";
                case arrow::remove: return "→→→";
                default: return "";
            }
        }

    }  // namespace

    Value Runtime::callOperator(const Operand& target, const Method& method, const Value* argument, Location location) {
        const auto outputs = static_cast<size_t>(
            std::count_if(method.parameters.begin(), method.parameters.end(), [](const Method::Parameter& p) { return p.output; }));
        const size_t inputs = method.parameters.size() - outputs;
        if (argument && inputs == 0) throw Error(location, "'" + method.name + "' 没有输入参数，不能有右侧");
        Invocation invocation = beginMethod(&target, method.name, inputs, nullptr, outputs > 0, location);
        if (inputs > 0) {
            const Value amount = !argument ? Value{1LL} : argument->isContainer() ? detach(*argument, location) : *argument;
            addArgument(invocation, Operand(amount), location);
        }
        return invoke(invocation, outputs > 0);
    }

    std::optional<Value> Runtime::overload(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
        static const char* names[] = {"(+)", "(-)", "(*)", "(/)", "(//)", "(%)", "(**)", "(==)", "(!=)", "(<)", "(<=)", "(>)", "(>=)"};
        const auto nameOf = [](BinaryOp op) { return names[static_cast<size_t>(op)]; };
        // 普通的运算不修改两侧，因此在副本上执行
        const auto attempt = [&](const Value& self, BinaryOp op, const Value& other) -> std::optional<Value> {
            const Method* method = findOperator(self, nameOf(op));
            if (!method) return std::nullopt;
            return callOperator(Operand(detach(self, location)), *method, &other, location);
        };
        if (op <= BinaryOp::Pow) {
            if ((lhs.tuple() || rhs.tuple()) && (hasInstance(lhs) || hasInstance(rhs))) {
                return elementwise(lhs, rhs, location, [&](const Value& l, const Value& r) { return arithmetic(op, l, r, location); });
            }
            auto result = attempt(lhs, op, rhs);
            if (!result && (op == BinaryOp::Add || op == BinaryOp::Mul)) result = attempt(rhs, op, lhs);  // 左右可以交换
            return result;
        }

        const auto test = [&](const Value& self, BinaryOp op, const Value& other, bool expected = true) -> std::optional<Value> {
            auto result = attempt(self, op, other);
            if (result) result = Value{static_cast<long long>(truth(*result, location) == expected)};
            return result;
        };
        // 左侧的重载优先；没有时用右侧的，或由相反的比较得到
        const auto either = [&](BinaryOp op, BinaryOp mirrored, bool expected = true) {
            auto result = test(lhs, op, rhs, expected);
            return result ? result : test(rhs, mirrored, lhs, expected);
        };
        std::optional<Value> result;
        switch (op) {
            case BinaryOp::Equal: return either(BinaryOp::Equal, BinaryOp::Equal);
            case BinaryOp::NotEqual:
                result = either(BinaryOp::NotEqual, BinaryOp::NotEqual);
                return result ? result : either(BinaryOp::Equal, BinaryOp::Equal, false);
            case BinaryOp::Less: return either(BinaryOp::Less, BinaryOp::Greater);
            case BinaryOp::Greater: return either(BinaryOp::Greater, BinaryOp::Less);
            case BinaryOp::LessEqual:
                result = either(BinaryOp::LessEqual, BinaryOp::GreaterEqual);
                return result ? result : either(BinaryOp::Greater, BinaryOp::Less, false);
            default:
                result = either(BinaryOp::GreaterEqual, BinaryOp::LessEqual);
                return result ? result : either(BinaryOp::Less, BinaryOp::Greater, false);
        }
    }

    std::optional<Value> Runtime::overloadArrow(int op, const Operand& target, const Value& value, const Value* amount, Location location) {
        const std::string text = arrowText(op);
        if (text.empty() || !hasInstance(value)) return std::nullopt;
        if (const Tuple* tuple = value.tuple()) {  // 每一项都重载了才逐项执行
            const Tuple* amounts = amount ? amount->tuple() : nullptr;
            if (amounts && amounts->items.size() != tuple->items.size()) return std::nullopt;
            const std::string single = text.substr(0, std::string("↑").size());
            for (const Ref& item : tuple->items) {
                if (!findOperator(item->value, "(" + text + ")") && !findOperator(item->value, "(" + single + ")")) return std::nullopt;
            }
            for (size_t i = 0; i < tuple->items.size(); ++i) {
                const Value item = tuple->items[i]->value;
                if (!overloadArrow(op, Operand(item), item, amounts ? &amounts->items[i]->value : amount, location)) return std::nullopt;
            }
            return value;
        }
        const auto run = [&](const Method& method) {
            Value result = callOperator(target, method, amount, location);
            const bool output = std::any_of(method.parameters.begin(), method.parameters.end(), [](const Method::Parameter& p) { return p.output; });
            return output ? result : value;
        };
        if (const Method* method = findOperator(value, "(" + text + ")")) return run(*method);
        const std::string single = text.substr(0, std::string("↑").size());
        const size_t count = text.size() / single.size();
        const Method* method = count > 1 ? findOperator(value, "(" + single + ")") : nullptr;
        if (!method) return std::nullopt;
        // c↓↓ 就是两次 c↓；→ 的右侧是赋值，因此带个数时写作 c→→3
        if (amount) return op == arrow::shiftRight || op == arrow::shiftLeft ? std::optional<Value>(run(*method)) : std::nullopt;
        Value result;
        for (size_t i = 0; i < count; ++i) result = run(*method);
        return result;
    }

    Value Runtime::negate(const Value& value, Location location) {
        if (value.pointer()) return negate(plainValue(value, location), location);
        if (const Method* method = value.instance() ? findOperator(value, "(-x)") : nullptr) return callOperator(Operand(detach(value, location)), *method, nullptr, location);
        // 0-x 无法得到 -0.0，浮点数单独处理
        if (auto* number = std::get_if<double>(&value.data)) return {-*number};
        return binary(BinaryOp::Sub, Value{}, value, location);
    }

    bool Runtime::truth(const Value& value, Location location) { return isTrue(value, location); }

    bool Runtime::switchEqual(const Value& lhs, const Value& rhs, Location location) {
        const bool leftBool = std::holds_alternative<bool>(lhs.data), rightBool = std::holds_alternative<bool>(rhs.data);
        const bool leftNumber = std::holds_alternative<long long>(lhs.data) || std::holds_alternative<double>(lhs.data);
        const bool rightNumber = std::holds_alternative<long long>(rhs.data) || std::holds_alternative<double>(rhs.data);
        if ((leftBool && rightNumber) || (rightBool && leftNumber)) return false;
        return truth(arithmetic(BinaryOp::Equal, lhs, rhs, location), location);
    }

    long long Runtime::rangeBound(const Value& value, Location location) {
        auto* integer = std::get_if<long long>(&value.data);
        if (!integer) throw Error(location, std::string("循环范围必须是整数，不能是") + value.typeName());
        return *integer;
    }

    Runtime::Runtime(std::ostream& output) : output(output), epoch(nextEpoch()), generation(epoch) {
        char here = 0;
        stack = reinterpret_cast<std::intptr_t>(&here);
        current = this;
    }

    void Runtime::useStack(size_t depth, std::intptr_t size) {
        char here = 0;
        stack = reinterpret_cast<std::intptr_t>(&here);
        stackSize = size;
        deepest = depth;
    }

    Runtime::Argument Runtime::inputArgument(std::string name, Value value) { return {std::move(name), false, makeCell(std::move(value)), {}}; }

    Runtime::Argument Runtime::outputArgument(std::string name, const Path* path) {
        if (!path) return {std::move(name), true, nullptr, {}};
        const Place current = locate(*path, false);
        if (!current.ref) return {std::move(name), true, nullptr, *path};
        if (current.byte) return {std::move(name), true, makeCell(valueAt(current, *path)), *path, true};
        live = nullptr;
        const Place place = locate(*path, true);
        share(place);
        Ref cell = *place.ref;
        // JSON 内部不能存放元组，因此仍算作共用
        if (place.json) {
            cell->inJson = true;
        } else {
            cell->borrowed += 2;  // locals 和 outputs 各持有一次
        }
        return {std::move(name), true, std::move(cell), *path};
    }

    void Runtime::enter(Scope* scope, std::vector<Argument> arguments, Location location, std::shared_ptr<Struct> self) {
        char here = 0;
        const auto used = std::abs(stack - reinterpret_cast<std::intptr_t>(&here));
        if (frames.size() >= deepest || used > stackSize) throw Error(location, "函数调用嵌套过深");
        Frame frame{scope, {}, {}, location, epoch, removals, std::move(self)};
        frame.id = nextEpoch();  // 全局计数，每次激活都不同，局部变量的缓存按它认激活
        for (Argument& argument : arguments) {
            frame.locals.emplace(argument.name, argument.cell);
            if (argument.output) frame.outputs.push_back(std::move(argument));
        }
        frames.push_back(std::move(frame));
        epoch = nextEpoch();
    }

    Location Runtime::locate(Location location) const {
        for (auto it = frames.rbegin(); it != frames.rend() && it->scope->library; ++it) location = it->location;
        return location;
    }

    Value Runtime::leave(bool needResult) {
        Frame frame = std::move(frames.back());
        frames.pop_back();
        epoch = removals == frame.removals ? frame.epoch : nextEpoch();

        Value result;
        const bool multiple = frame.outputs.size() > 1;
        if (needResult && multiple) result.data = std::make_shared<Tuple>();
        for (const Argument& argument : frame.outputs) {
            const Ref& current = frame.locals.at(argument.name);
            if (needResult) {
                Value value = current ? current->value : Value{};
                if (value.isContainer()) value = detach(value, frame.location);
                if (multiple) {
                    appendValue(result, value);
                } else {
                    result = std::move(value);
                }
            }
            if (argument.cell) argument.cell->borrowed = std::max(0, argument.cell->borrowed - 2);
            // 通常是同一个单元，不需要写回。例外是原来不存在，或函数内又绑定到了别的变量
            if (!argument.path || !current || (current == argument.cell && !argument.byte)) continue;
            const bool existing = locate(*argument.path, false).ref;
            const Place place = locate(*argument.path, true);
            if (place.byte) {
                if (Bytes* bytes = (*place.ref)->value.bytes()) {
                    setByte(*bytes, place.position, current->value, frame.location);
                } else {
                    setTextChar(std::get<std::string>((*place.ref)->value.data), place.position, current->value, frame.location);
                }
                continue;
            }
            if (isInside(place)) current->value = toJsonItem(current->value);
            Ref& target = *place.ref;
            if (existing) {
                checkKey(*target, current->value, frame.location);
                touch(*target, frame.location);
                copyInto(target, current, tracker, frame.location);
            } else {
                target = current;
            }
        }
        reflected = nullptr;
        sync();
        return result;
    }

    Runtime* Runtime::current = nullptr;

    void Runtime::unwind(size_t depth, size_t levels, int scratch) {
        while (true) {
            while (saved.size() > levels && saved.back().depth == frames.size()) {
                if (saved.back().active) endLocals();
                restoreLocals();
            }
            if (frames.size() <= depth) break;
            for (const Argument& argument : frames.back().outputs) {
                if (argument.cell) argument.cell->borrowed = std::max(0, argument.cell->borrowed - 2);
            }
            frames.pop_back();
        }
        for (; scratchCount > scratch; --scratchCount) globals.erase(scratchName(scratchCount));
        reflected = nullptr;
        live = nullptr;
        changes.clear();
        invalidate();
    }

    Runtime::Outcome Runtime::attempt(const Value& function, const std::vector<Value>& arguments, bool needResult, Location location) {
        const size_t depth = frames.size();
        const size_t levels = saved.size();
        const int scratch = scratchCount;
        const size_t turns = loops.size();
        const std::function<void()> restore = mark ? mark() : [] {};
        try {
            const Operand target(function);
            Invocation invocation = beginMethod(&target, "call", arguments.size(), nullptr, needResult, location);
            for (const Value& argument : arguments) addArgument(invocation, Operand(argument), location);
            return {invoke(invocation, needResult), std::nullopt};
        } catch (const Error& error) {
            const Error located(locate(error.location), error.what());
            unwind(depth, levels, scratch);
            loops.resize(turns);
            restore();
            return {{}, located};
        }
    }

    bool Runtime::hasOutput(const Value& function) {
        const Meta* meta = std::get_if<Meta>(&function.data);
        if (!meta) return true;
        for (const StructType* type = meta->instance->type; type; type = type->base) {
            const auto& candidates = static_cast<const Type*>(type)->methodsNamed(meta->method);
            if (!candidates.empty()) {
                const Method& method = *candidates.front();
                return std::any_of(method.parameters.begin(), method.parameters.end(), [](const Method::Parameter& p) { return p.output; });
            }
        }
        return false;
    }

    Value Runtime::duplicate(const Value& value, Location location) { return value.isContainer() ? detach(value, location) : value; }

    Value* Runtime::global(const std::string& name) {
        const auto found = globals.find(name);
        return found == globals.end() || !found->second ? nullptr : &found->second->value;
    }

    const std::vector<const Runtime::Method*>& Runtime::Type::methodsNamed(const std::string& name) const {
        if (methodIndexSize != methods.size()) {
            methodIndex.clear();
            for (const Method& method : methods) methodIndex[method.name].push_back(&method);
            methodIndexSize = methods.size();
        }
        static const std::vector<const Method*> none;
        auto it = methodIndex.find(name);
        return it == methodIndex.end() ? none : it->second;
    }

    Runtime::Type* Runtime::newType(std::string name, const Type* base) {
        Type& type = types.emplace_back();
        type.name = std::move(name);
        type.base = base;
        if (base) type.fields = base->fields;
        return &type;
    }

    void Runtime::addField(Type* type, std::string name, bool isPublic) { type->fields.push_back({std::move(name), isPublic, type}); }

    std::shared_ptr<Struct> Runtime::create(const Type* type) {
        auto instance = std::make_shared<Struct>(type);
        for (const StructType::Field& field : type->fields) instance->fields.emplace(field.name, makeCell());
        return instance;
    }

    std::vector<const Runtime::Type*> Runtime::initializers(const Type* type) {
        std::vector<const Type*> result;
        for (; type; type = static_cast<const Type*>(type->base)) {
            if (type->scope) result.insert(result.begin(), type);
        }
        return result;
    }

    void Runtime::checkType(const Value& value, const Type* type, Location location) {
        const StructType* current = value.instance() ? value.instance()->type : nullptr;
        for (; current; current = current->base) {
            if (current == type) return;
        }
        throw Error(location, "应为结构体 " + type->name + "，不能是" + (value.instance() ? " " + value.instance()->type->name : value.typeName()));
    }

    void Runtime::checkType(const Value& value, const EnumType* type, Location location) {
        auto* item = std::get_if<Enum>(&value.data);
        if (item && item->type == type) return;
        throw Error(location, "应为枚举 " + type->name + " 的一项，不能是" + (item ? " " + item->text() : value.typeName()));
    }

    Runtime::Invocation Runtime::beginMethod(const Operand* base, const std::string& name, size_t count, const Type* fixed, bool needResult,
                                             Location location) {
        Invocation invocation;
        invocation.method = nullptr;
        invocation.location = location;
        invocation.omitted = false;
        invocation.named = count == named;
        const Value value = base ? view(*base) : Value{};
        if (const Native* native = value.native()) {
            const bool isExport = native->index == Native::whole ? native->find(name) != Native::whole : native->function().name == name;
            const bool isKnown = name == "call" || name == "specialize" || name == "member" || name == "name" || name == "form";
            if (!isExport && !isKnown) throw Error(location, native->text() + " 没有导出函数 '" + name + "'");
            const size_t expected = name == "member" ? 1 : 0;
            if (!isExport && name != "call" && name != "specialize" && count != expected) {
                throw Error(location, "函数 '" + name + "' 需要 " + std::to_string(expected) + " 个参数");
            }
            if ((isExport || name == "call") && count == named) throw Error(location, "C++ 函数的参数要按次序传入，不能写名字");
            invocation.native = std::get<std::shared_ptr<const Native>>(isExport ? native->member({name}, location).data : value.data);
            invocation.name = isExport ? "call" : name;
            invocation.needResult = needResult;
            return invocation;
        }
        if (value.foreign()) {
            if (count == named) throw Error(location, "C++ 函数的参数要按次序传入，不能写名字");
            invocation.foreign = std::get<std::shared_ptr<const Foreign>>(value.data);
            invocation.name = name;
            invocation.needResult = needResult;
            return invocation;
        }
        const Meta* meta = std::get_if<Meta>(&value.data);
        if (!meta && base && name == "call" && !value.instance()) throw Error(location, std::string("只有函数才能调用，这里是") + value.typeName());
        if (meta && !(name == "call" && !meta->method.empty())) {
            const bool member = name == "member" && meta->method.empty();
            if (!member && name != "name" && name != "form") {
                throw Error(location, value.typeName() + (meta->method.empty() ? std::string("{结构体} 只有函数 member、name、form，没有 '")
                                                                               : std::string("{函数} 只有函数 call、name、form，没有 '")) +
                                          name + "'");
            }
            if (count != static_cast<size_t>(member)) throw Error(location, "函数 '" + name + "' 需要 " + (member ? "1" : "0") + " 个参数");
            invocation.meta = *meta;
            invocation.name = name;
            return invocation;
        }
        if (meta) {
            invocation.self = meta->instance;
        } else if (!base) {
            if (!frames.empty()) invocation.self = frames.back().self;
            if (!invocation.self) throw Error(location, "global 语句在声明时执行，还没有实例，不能调用结构体的函数 '" + name + "'");
        } else {
            if (!value.instance()) {
                throw Error(location, std::string("只有结构体才能调用 '.") + name + "()'，这里是" + value.typeName());
            }
            // 函数可能修改实例，因此与输出参数一样，在初始化中先换成副本
            const Value& target = base->isPath() ? (*locate(base->ref(), true).ref)->value : value;
            invocation.self = std::get<std::shared_ptr<Struct>>(target.data);
        }

        const std::string& target = meta ? meta->method : name;
        const StructType* introduced = nullptr;  // 最初声明它的结构体，决定私有的范围
        const StructType* type = fixed ? fixed : invocation.self->type;
        for (const StructType* current = type; current; current = current->base) {
            const auto& candidates = static_cast<const Type*>(current)->methodsNamed(target);
            if (!candidates.empty()) {
                invocation.method = candidates.front();
                introduced = current;
                break;
            }
        }
        if (!invocation.method) {
            const bool field = invocation.self->type->findField(name);
            throw Error(location, "结构体 " + type->name + (field ? " 的 '" + name + "' 是变量，不是函数" : " 没有函数 '" + name + "'"));
        }
        const Method& method = *invocation.method;
        if (!meta && !method.isPublic && introduced != currentType()) {  // meta 在 member() 时已检查
            throw Error(location, "'" + name + "' 是结构体 " + introduced->name + " 的私有函数");
        }

        const size_t total = method.parameters.size();
        const auto outputs = static_cast<size_t>(
            std::count_if(method.parameters.begin(), method.parameters.end(), [](const Method::Parameter& p) { return p.output; }));
        if (count != named && count != total && count != total - outputs) {
            std::string message = "函数 '" + target + "' 需要 " + std::to_string(total) + " 个参数";
            if (outputs > 0) message += "，省略输出参数时为 " + std::to_string(total - outputs) + " 个";
            throw Error(location, message);
        }
        if (outputs == 0 && needResult) throw Error(location, "函数 '" + target + "' 没有输出参数，不能作为值");
        invocation.omitted = count != named && count != total;
        if (invocation.named) invocation.arguments.resize(total);
        return invocation;
    }

    void Runtime::addArgument(Invocation& invocation, const Operand& operand, Location location, const std::string& name) {
        if (invocation.meta || invocation.native || invocation.foreign) {
            invocation.values.push_back(load(operand));
            if (!invocation.meta) {
                invocation.names.push_back(name);
                invocation.targets.push_back(operand);
            }
            return;
        }
        const std::vector<Method::Parameter>& parameters = invocation.method->parameters;
        if (invocation.named) {
            size_t i = invocation.next;
            if (name.empty()) {
                if (i == parameters.size()) throw Error(location, "函数 '" + invocation.method->name + "' 的参数过多");
                ++invocation.next;
            } else {
                for (i = 0; i < parameters.size() && parameters[i].name != name;) ++i;
                if (i == parameters.size()) throw Error(location, "函数 '" + invocation.method->name + "' 没有参数 '" + name + "'");
            }
            Argument& argument = invocation.arguments[i];
            if (!argument.name.empty()) throw Error(location, "参数 '" + argument.name + "' 重复");
            if (!parameters[i].output) {
                argument = inputArgument(parameters[i].name, load(operand));
            } else if (operand.isPath()) {
                argument = outputArgument(parameters[i].name, &operand.ref());
            } else {
                throw Error(location, "输出参数 '" + parameters[i].name + "' 处必须是变量");
            }
            return;
        }
        while (invocation.omitted && parameters[invocation.next].output) {
            invocation.arguments.push_back(outputArgument(parameters[invocation.next++].name, nullptr));
        }
        const Method::Parameter& parameter = parameters[invocation.next++];
        if (!parameter.output) {
            invocation.arguments.push_back(inputArgument(parameter.name, load(operand)));
        } else if (operand.isPath()) {
            invocation.arguments.push_back(outputArgument(parameter.name, &operand.ref()));
        } else {
            throw Error(location, "输出参数 '" + parameter.name + "' 处必须是变量");
        }
    }

    void Runtime::enterMethod(Invocation& invocation) {
        const Method& method = *invocation.method;
        for (size_t i = 0; invocation.named && i < method.parameters.size(); ++i) {
            const Method::Parameter& parameter = method.parameters[i];
            if (!invocation.arguments[i].name.empty()) continue;
            if (!parameter.output) throw Error(invocation.location, "函数 '" + method.name + "' 缺少参数 '" + parameter.name + "'");
            invocation.arguments[i] = outputArgument(parameter.name, nullptr);
        }
        for (; !invocation.named && invocation.next < method.parameters.size(); ++invocation.next) {
            invocation.arguments.push_back(outputArgument(method.parameters[invocation.next].name, nullptr));
        }
        enter(method.scope, std::move(invocation.arguments), invocation.location, std::move(invocation.self));
    }

    Value Runtime::meta(const Operand& operand, Location location) {
        const Value value = view(operand);
        if (!value.instance()) throw Error(location, std::string("meta{} 中应为结构体，不能是") + value.typeName());
        // 通过 meta 可能修改实例，因此与调用函数一样，在初始化中先换成副本
        const Value target = operand.isPath() ? (*locate(operand.ref(), true).ref)->value : value;
        const auto& instance = std::get<std::shared_ptr<Struct>>(target.data);
        // 实例的变量可以再存放它的 meta 而形成循环
        for (const auto& [name, cell] : instance->fields) tracker.track(cell);
        return {Meta{instance, ""}};
    }

    void Runtime::addMethodForm(Object& form, const Method& method) {
        auto params = std::make_shared<Object>();
        for (const Method::Parameter& parameter : method.parameters) {
            params->add({makeCell({parameter.name}), "", makeCell({std::string(parameter.output ? "↑" : "↓")})});
        }
        form.add({makeCell({std::string("public")}), "", makeCell({method.isPublic})});
        form.add({makeCell({std::string("params")}), "", makeCell({std::move(params)})});
    }

    bool Runtime::sameTarget(const Operand& left, const Operand& right) {
        if (!left.isPath() || !right.isPath()) return false;
        if (!left.storage && !right.storage && left.path == right.path) return true;
        const Path& a = left.ref();
        const Path& b = right.ref();
        if (a.name != b.name || a.stars != b.stars || a.unsafe != b.unsafe || a.unique != b.unique || a.weak != b.weak) return false;
        if (a.segments.size() != b.segments.size()) return false;
        for (size_t i = 0; i < a.segments.size(); ++i) {
            const Segment& x = a.segments[i];
            const Segment& y = b.segments[i];
            if (x.kind != y.kind || x.text != y.text || x.number != y.number || x.numbered != y.numbered || x.index != y.index) return false;
        }
        return true;
    }

    void Runtime::shareNativeArguments(std::vector<Value>& values, const std::vector<Operand>& targets) {
        for (size_t i = 0; i < targets.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                if (sameTarget(targets[j], targets[i])) { values[i] = values[j]; break; }
            }
        }
    }

    Value Runtime::callNative(Invocation& invocation) {
        const Location location = invocation.location;
        std::vector<bool> writable;
        for (const Operand& target : invocation.targets) writable.push_back(target.isPath());
        std::vector<Native::Update> updates;
        const auto finish = [&](Value result) {
            for (Native::Update& update : updates) {
                writeNative(invocation.targets[update.index].ref(), std::move(update.value));
            }
            return result;
        };
        shareNativeArguments(invocation.values, invocation.targets);
        if (invocation.foreign) return finish(invocation.foreign->call(invocation.name, invocation.values, writable, invocation.needResult, updates, location));
        const Native& native = *invocation.native;
        if (invocation.name == "name") return native.name(location);
        if (invocation.name == "form") return native.form();
        if (invocation.name == "member") return native.member(invocation.values[0], location);
        if (invocation.name == "specialize") return native.specialize(invocation.values, invocation.names, location);
        return finish(native.call(invocation.values, writable, invocation.needResult, updates, location));
    }

    Value Runtime::reflect(Invocation& invocation) {
        if (!invocation.meta) return callNative(invocation);
        const Meta& meta = *invocation.meta;
        const auto* type = static_cast<const Type*>(meta.instance->type);
        const std::string& name = meta.method.empty() ? type->name : meta.method;
        if (invocation.name == "name") return {name};

        std::vector<const Type*> parts;  // 基结构体在前
        for (const Type* part = type; part; part = static_cast<const Type*>(part->base)) parts.insert(parts.begin(), part);

        if (invocation.name == "member") {
            auto* text = std::get_if<std::string>(&invocation.values[0].data);
            if (!text) throw Error(invocation.location, std::string("member() 的参数应为成员的名字，不能是") + invocation.values[0].typeName());
            const Type* introduced = nullptr;
            bool isPublic = false;
            for (const Type* part : parts) {
                const auto& candidates = part->methodsNamed(*text);
                if (!candidates.empty()) {
                    if (!introduced) introduced = part;
                    isPublic = candidates.back()->isPublic;
                }
            }
            const StructType::Field* field = introduced ? nullptr : type->findField(*text);
            if (!introduced && !field) throw Error(invocation.location, "结构体 " + type->name + " 没有成员 '" + *text + "'");
            const StructType* owner = introduced ? introduced : field->owner;
            if (!(introduced ? isPublic : field->isPublic) && owner != currentType()) {
                throw Error(invocation.location, "'" + *text + "' 是结构体 " + owner->name + " 的私有成员");
            }
            if (introduced) return {Meta{meta.instance, *text}};
            reflected = meta.instance->fields.at(*text);
            const Value& value = reflected->value;
            return value.isContainer() ? detach(value, invocation.location) : value;
        }

        auto form = std::make_shared<Object>();
        form->add({makeCell({std::string("name")}), "", makeCell({name})});
        if (!meta.method.empty()) {
            const Method* found = nullptr;
            for (const Type* part : parts) {
                const auto& candidates = part->methodsNamed(name);
                if (!candidates.empty()) found = candidates.back();
            }
            addMethodForm(*form, *found);
            return {std::move(form)};
        }
        if (type->base) form->add({makeCell({std::string("base")}), "", makeCell({type->base->name})});
        auto members = std::make_shared<Object>();
        for (const StructType::Field& field : type->fields) {
            auto entry = std::make_shared<Object>();
            entry->add({makeCell({std::string("public")}), "", makeCell({field.isPublic})});
            members->add({makeCell({field.name}), "", makeCell({std::move(entry)})});
        }
        for (const Type* part : parts) {
            for (const Method& method : part->methods) {
                auto entry = std::make_shared<Object>();
                addMethodForm(*entry, method);
                if (Member* existing = members->findKey(method.name)) {
                    existing->value->value = {std::move(entry)};
                } else {
                    members->add({makeCell({method.name}), "", makeCell({std::move(entry)})});
                }
            }
        }
        form->add({makeCell({std::string("members")}), "", makeCell({std::move(members)})});
        return {std::move(form)};
    }

    Ref Runtime::memberCell(Value value, bool json) {
        Ref cell = std::exchange(reflected, nullptr);
        if (!cell) cell = makeCell(std::move(value));
        if (json) {
            cell->inJson = true;
            cell->value = toJsonItem(cell->value);
        }
        tracker.track(cell);
        return cell;
    }

    void Runtime::bindMember(const Path& target, Value value) {
        // 与 bind 字面量一样，总是取右侧的值
        live = nullptr;
        const Place place = locate(target, true);
        if (place.byte) throw Error(target.location, std::holds_alternative<std::string>((*place.ref)->value.data) ? "单个字符不能绑定" : "单个字节不能绑定");
        const Ref cell = memberCell(std::move(value), place.json);
        checkKey(**place.ref, cell->value, target.location);
        *place.ref = cell;
        share(place);
        sync();
        if (place.key) throw Error(target.location, "键名不能绑定到结构体的成员");
    }

    bool Runtime::beginLocals(Scope* scope) {
        saved.push_back({{}, frames.size(), scope});
        ++localizing;
        if (!scope) return false;
        // 没有语句静态变量的层不会遮蔽任何路径缓存，savedVersion 与 epoch 都不必失效
        if (!scope->statics.empty()) {
            ++savedVersion;
            invalidate();
        }
        return scope->start();
    }

    void Runtime::endLocals() {
        saved.back().active = false;
        --localizing;
    }

    void Runtime::restoreLocals() {
        const bool changed = !saved.back().entries.empty() || (saved.back().scope && !saved.back().scope->statics.empty());
        for (Locals::Entry& entry : saved.back().entries) {
            if (entry.cell) {
                (*entry.scope)[entry.name] = std::move(entry.cell);
            } else {
                erase(*entry.scope, entry.name);
            }
        }
        saved.pop_back();
        if (changed) {
            ++savedVersion;
            invalidate();
        }
    }

    // 各个 Runtime 之间也不重复
    unsigned long long Runtime::nextEpoch() {
        static unsigned long long last = 0;
        return ++last;
    }

    void Runtime::invalidate() {
        epoch = nextEpoch();
        ++removals;
    }

    // 函数中的变量默认是局部的，没有时补在 locals 中。临时变量总在 globals 中
    const Runtime::Variables& Runtime::scopeOf(const std::string& name) const {
        if (!name.empty() && name.back() == '#') return globals;
        // 由内到外查找正在执行的语句专有的变量，调用者的语句不可见
        for (auto level = saved.rbegin(); level != saved.rend() && level->depth == frames.size(); ++level) {
            if (level->scope && level->scope->statics.count(name)) return level->scope->statics;
        }
        if (frames.empty()) return globals;
        const Frame& frame = frames.back();
        if (!frame.scope->statics.empty() && frame.scope->statics.count(name)) return frame.scope->statics;
        if (frame.self && frame.scope->members.count(name)) return frame.self->fields;
        if (!frame.scope->captured.empty()) {
            auto it = frame.scope->captured.find(name);
            if (it != frame.scope->captured.end()) return it->second->statics;
        }
        if (!frame.scope->outer.empty() && frame.scope->outer.count(name)) return globals;
        return frame.locals;
    }

    Runtime::Variables& Runtime::scopeOf(const std::string& name) {
        return const_cast<Variables&>(static_cast<const Runtime*>(this)->scopeOf(name));
    }

    bool Runtime::exists(const std::string& name) const {
        const Variables& scope = scopeOf(name);
        auto it = scope.find(name);
        return it != scope.end() && it->second;
    }

    void Runtime::erase(Variables& scope, const std::string& name) {
        scope[name] = nullptr;  // 仍记着这个名字属于哪里，地址也不变，见 findVariable、loops
    }

    Ref* Runtime::findVariable(const Path& path) {
        auto syncOrigin = [&]() {
            Path* origin = path.cacheOrigin;
            if (origin && origin != &path) {
                origin->cached = path.cached;
                origin->epoch = path.epoch;
                origin->cachedKind = path.cachedKind;
                origin->cachedFrame = path.cachedFrame;
                origin->cachedScope = path.cachedScope;
                origin->cachedSelf = path.cachedSelf;
                origin->savedVersion = path.savedVersion;
                origin->cachedGeneration = path.cachedGeneration;
                origin->savedDepth = path.savedDepth;
                origin->cachedNegativeKind = path.cachedNegativeKind;
                origin->cachedNegativeMap = path.cachedNegativeMap;
            }
        };
        if (path.cachedGeneration == generation && path.epoch == epoch) return *path.cached ? path.cached : nullptr;
        // 解析到全局、静态或字段的变量只与当时的作用域和 self 有关，
        // 同一作用域里没有被语句块的静态变量挡住时可直接用缓存
        if (path.cachedKind == 6 && path.cachedGeneration == generation) {
            // 负缓存：上次解析没找到。作用域链的成员集合不变，savedVersion 未变时只需在解析到的表里再查一次
            bool ok = false;
            if (!frames.empty()) {
                const Frame& frame = frames.back();
                if (path.cachedNegativeKind == 3) {
                    const auto held = path.cachedSelf.lock();
                    ok = path.cachedScope == frame.scope && held && held.get() == frame.self.get();
                } else if (path.cachedNegativeKind != 3) ok = path.cachedNegativeKind == 4 || path.cachedScope == frame.scope;
            } else ok = path.cachedScope == nullptr && path.cachedNegativeKind != 3 && path.cachedNegativeKind != 5;
            if (ok && (path.savedVersion != savedVersion || path.savedDepth != frames.size())) {
                for (auto level = saved.rbegin(); level != saved.rend() && level->depth == frames.size(); ++level) {
                    if (level->scope && level->scope->statics.count(path.name)) { ok = false; break; }
                }
                if (ok) {
                    path.savedVersion = savedVersion;
                    path.savedDepth = frames.size();
                }
            }
            if (ok) {
                const Variables* map = nullptr;
                switch (path.cachedNegativeKind) {
                    case 1: case 4: map = &globals; break;
                    case 2: map = static_cast<const Variables*>(path.cachedNegativeMap); break;
                    case 3: map = &frames.back().self->fields; break;
                    case 5: map = &frames.back().locals; break;
                    default: break;
                }
                if (map) {
                    auto it = map->find(path.name);
                    if (it == map->end() || !it->second) {
                        syncOrigin();
                        return nullptr;
                    }
                }
            }
        } else if (path.cached && path.cachedKind && path.cachedGeneration == generation) {
            bool ok = path.cachedKind == 4;
            if (!ok && !frames.empty()) {
                const Frame& frame = frames.back();
                if (path.cachedKind == 5) {
                    ok = path.cachedFrame == frame.id;  // 同一次激活里的局部变量
                    if (!ok && path.cachedScope == frame.scope) {
                        // 同一函数作用域的另一次激活：解析到 locals 不变，只在本次激活里找它的单元，
                        // 省掉 scopeOf 依次查语句静态、函数静态、字段、捕获的多次哈希查找
                        auto it = frames.back().locals.find(path.name);
                        if (it != frames.back().locals.end() && it->second) {
                            path.cached = &it->second;
                            path.epoch = epoch;
                            path.cachedFrame = frame.id;
                            ok = true;
                        }
                    }
                } else if (path.cachedScope == frame.scope) {
                    if (path.cachedKind == 3) {
                        const auto held = path.cachedSelf.lock();
                        ok = held && held.get() == frame.self.get();
                    } else ok = true;
                }
            } else if (!ok && frames.empty()) {
                ok = path.cachedKind == 1 && path.cachedScope == nullptr;
            }
            if (ok && *path.cached) {
                if (path.savedVersion != savedVersion || path.savedDepth != frames.size()) {
                    for (auto level = saved.rbegin(); level != saved.rend() && level->depth == frames.size(); ++level) {
                        if (level->scope && level->scope->statics.count(path.name)) { ok = false; break; }
                    }
                    if (ok) {
                        path.savedVersion = savedVersion;
                        path.savedDepth = frames.size();
                    }
                }
                if (ok) { syncOrigin(); return path.cached; }
            }
        }
        Variables& scope = scopeOf(path.name);
        auto it = scope.find(path.name);
        if (it == scope.end() || !it->second) {
            // 不更新 epoch：epoch 命中时要求缓存槽非空，见上
            path.cachedKind = 6;
            path.cachedGeneration = generation;
            path.cachedFrame = frames.empty() ? 0 : frames.back().id;
            path.cachedScope = frames.empty() ? nullptr : frames.back().scope;
            path.cachedSelf.reset();
            path.savedVersion = savedVersion;
            path.savedDepth = frames.size();
            if (!path.name.empty() && path.name.back() == '#') { path.cachedNegativeKind = 4; path.cachedNegativeMap = nullptr; }
            else if (&scope == &globals) { path.cachedNegativeKind = 1; path.cachedNegativeMap = nullptr; }
            else if (!frames.empty() && &scope == &frames.back().locals) { path.cachedNegativeKind = 5; path.cachedNegativeMap = nullptr; }
            else if (!frames.empty() && frames.back().self && &scope == &frames.back().self->fields) { path.cachedNegativeKind = 3; path.cachedNegativeMap = nullptr; path.cachedSelf = frames.back().self; }
            else { path.cachedNegativeKind = 2; path.cachedNegativeMap = &scope; }
            if (it != scope.end()) { path.cached = &it->second; path.epoch = epoch; }
            else path.epoch = ~0ULL;  // 键不在解析到的表里，不能用 epoch 命中（可能后来被创建）
            syncOrigin();
            return nullptr;
        }
        path.cached = &it->second;  // 元素的地址在移除之前不变
        path.epoch = epoch;
        path.cachedGeneration = generation;
        path.cachedKind = 0;
        path.cachedFrame = 0;
        path.cachedScope = nullptr;
        path.cachedSelf.reset();
        path.cachedNegativeKind = 0;
        path.cachedNegativeMap = nullptr;
        if (!path.name.empty() && path.name.back() == '#') {
            path.cachedKind = 4;
        } else if (&scope == &globals) {
            path.cachedKind = 1;
            path.cachedScope = frames.empty() ? nullptr : frames.back().scope;
        } else if (!frames.empty()) {
            const Frame& frame = frames.back();
            if (&scope == &frame.locals) {
                path.cachedKind = 5;  // 只在同一次激活里有效（按 frame.id 认）
                path.cachedFrame = frame.id;
                path.cachedScope = frame.scope;
            } else if (frame.self && &scope == &frame.self->fields) {
                path.cachedKind = 3;
                path.cachedScope = frame.scope;
                path.cachedSelf = frame.self;
            } else {
                // 语句块的静态变量只在块内可见，不能记成跨 epoch 缓存（出块后会误指到块内静态）
                bool statementStatic = false;
                for (auto level = saved.rbegin(); level != saved.rend() && level->depth == frames.size(); ++level) {
                    if (level->scope && &level->scope->statics == &scope) { statementStatic = true; break; }
                }
                if (!statementStatic) {
                    path.cachedKind = 2;  // 静态或捕获的静态，都只与当前 scope 有关
                    path.cachedScope = frame.scope;
                }
            }
        }
        syncOrigin();
        return path.cached;
    }

    void Runtime::addFresh(const Path& path) {
        Variables& scope = scopeOf(path.name);
        if (&scope != (frames.empty() ? &globals : &frames.back().locals)) return;
        Ref& variable = scope[path.name];
        if (!variable) loops.back().push_back(&variable);
    }

    void Runtime::nextTurn() {
        for (Ref* variable : loops.back()) variable->reset();
        live = nullptr;
    }

    long long* Runtime::integerCell(const Path& path, bool writable) {
        if (!path.segments.empty() || path.stars > 0) return nullptr;
        Ref* variable = findVariable(path);
        if (!variable) {
            static long long missing;
            missing = 0;
            if (!writable) return &missing;
            if (localizing) return nullptr;
            variable = &scopeOf(path.name)[path.name];
            *variable = makeCell(Value{0LL});
        }
        Cell& cell = **variable;
        if (cell.ptrDepth > 0 || cell.value.pointer()) return nullptr;  // 指针变量不走整数直写
        if (writable && (localizing || cell.watched || !cell.owners.empty())) return nullptr;
        return std::get_if<long long>(&cell.value.data);
    }

    bool Runtime::isInside(const Place& place, long extra) {
        const Ref& cell = *place.ref;
        return place.json || (cell->inJson && cell.use_count() - cell->borrowed - extra > 1);
    }

    void Runtime::localize(const std::string& name) {
        if (localizing == 0 || name.back() == '#') return;  // 临时变量不必保存
        Variables& scope = scopeOf(name);
        const bool local = !frames.empty() && &scope == &frames.back().locals;
        const bool member = !frames.empty() && frames.back().self && &scope == &frames.back().self->fields;
        if (&scope != &globals && !local && !member) return;  // 专有的变量
        // 找到最内层未结束的初始化。更内层的语句已保存过时，现在的单元本来就是副本
        auto level = saved.rbegin();
        for (;; ++level) {
            for (const Locals::Entry& entry : level->entries) {
                if (entry.scope == &scope && entry.name == name) return;
            }
            if (level->active) break;
        }
        // 初始化中所调用函数的局部变量，随函数返回而消失
        if (frames.size() > level->depth && local) return;
        // 其他实例在调用时已换成副本，只有当前实例需要逐个保存
        if (frames.size() > level->depth && member && (level->depth == 0 || frames[level->depth - 1].self != frames.back().self)) return;
        auto it = scope.find(name);
        level->entries.push_back({&scope, name, it == scope.end() ? nullptr : it->second});
        if (it == scope.end() || !it->second) return;
        Ref copy = makeCell();
        copyInto(copy, it->second, tracker, {});
        it->second = std::move(copy);
    }

    Value Runtime::tupleOf(const std::vector<Slot>& slots) {
        Tuple tuple;
        for (const Slot& slot : slots) append(tuple, slot.path ? copyOf(*slot.path) : detach(slot.value, {}));
        return {std::make_shared<Tuple>(std::move(tuple))};
    }

    void Runtime::spread(const Value& value, const std::vector<Slot>& targets, Location location, const std::vector<size_t>& sizes) {
        const Tuple* tuple = value.tuple();
        size_t total = 0;
        for (size_t size : sizes) total += size;
        const bool sliced = tuple && tuple->items.size() == total;
        if (tuple && !sliced && tuple->items.size() != targets.size()) {
            throw Error(location, "两个元组的个数不同，无法逐项赋值");
        }
        if (const Array* array = value.array(); array && array->items.size() == targets.size()) {
            std::vector<Value> items;  // 写入时可能会改到来源，先全部取出
            for (const Ref& item : array->items) items.push_back(item->value.isContainer() ? detach(item->value, location) : item->value);
            for (size_t i = 0; i < targets.size(); ++i) {
                if (targets[i].path) write(*targets[i].path, std::move(items[i]), false);
            }
            return;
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

    Value Runtime::load(const Operand& operand) {
        if (operand.isPath()) return copyOf(operand.ref());
        return operand.slots.empty() ? operand.value : tupleOf(operand.slots);
    }

    Value Runtime::view(const Operand& operand) { return operand.isPath() ? read(operand.ref()) : operand.value; }

    void Runtime::appendSlots(std::vector<Slot>& slots, const Operand& operand) {
        if (operand.isPath()) {
            slots.push_back({operand.ref(), {}});
        } else if (operand.slots.empty()) {
            slots.push_back({std::nullopt, operand.value});
        } else {
            slots.insert(slots.end(), operand.slots.begin(), operand.slots.end());
        }
    }

    void Runtime::appendSwapped(std::vector<Slot>& slots, const Operand& operand) {
        swap(*slots.back().path, operand.ref());
        appendSlots(slots, operand);
    }

    void Runtime::appendValue(Value& tuple, const Value& value) { append(*tuple.tuple(), value); }

    // 从第 begin 步起还会修改左侧
    bool Runtime::Arrow::modifies(size_t begin) const {
        return std::any_of(ops + begin, ops + count, [](int op) { return op != arrow::right && op != arrow::join; });
    }

    // 左侧是值时借用一个临时变量，源码中不可能写出它的名字
    void Runtime::useScratch(Arrow& arrow, Value value) {
        Path path{scratchName(++scratchCount), {}, arrow.location};
        globals[path.name] = makeCell(std::move(value));
        arrow.target = Operand(std::move(path));
    }

    // 左侧是 a←→b、a→←b 时，元组的各项与变量绑定，每次修改元组后写回
    void Runtime::writeBack(const Arrow& arrow) {
        if (!arrow.bound.empty()) spread(read(arrow.target.ref()), arrow.bound, arrow.location, arrow.sizes);
    }

    Runtime::Arrow Runtime::beginArrow(Operand left, const int* ops, size_t count, Location location) {
        Arrow arrow;
        arrow.ops = ops;
        arrow.count = count;
        arrow.location = location;
        arrow.scratchBegin = scratchCount;
        if (left.isPath()) {
            arrow.variable = true;
            if (arrow.modifies(0)) localize(left.ref().name);
            arrow.target = std::move(left);
        } else if (!left.slots.empty()) {
            arrow.bound = std::move(left.slots);
            Tuple tuple;
            for (const Slot& slot : arrow.bound) {
                if (slot.path) localize(slot.path->name);
                Value item = slot.path ? read(*slot.path) : slot.value;
                arrow.sizes.push_back(item.tuple() ? item.tuple()->items.size() : 1);
                append(tuple, item);
            }
            useScratch(arrow, {std::make_shared<Tuple>(std::move(tuple))});
        } else {
            useScratch(arrow, std::move(left.value));
        }
        arrow.initial = read(arrow.target.ref());
        return arrow;
    }

    Value Runtime::finishArrow(Arrow& arrow, const Operand* amountOperand, bool needResult) {
        Value result = std::move(arrow.initial);

        // 每一步都重新读取右侧的变量；其他右侧只求值一次。amounts 是右侧的多个变量，可用 → 逐项赋值
        static const std::vector<Slot> none;
        const Path* source = amountOperand && amountOperand->isPath() ? &amountOperand->ref() : nullptr;
        const std::vector<Slot>& amounts = amountOperand ? amountOperand->slots : none;
        auto readAmount = [&] { return source ? read(*source) : tupleOf(amounts); };
        Value amount{1LL};
        if (amountOperand) amount = source || !amounts.empty() ? readAmount() : amountOperand->value;

        // 右侧只作用于末尾的一段竖直箭头，或末尾的移位
        size_t tail = arrow.count;
        if (amountOperand) {
            while (tail > 0 && arrow.ops[tail - 1] >= 0) --tail;
            if (tail == arrow.count) --tail;
        }
        std::optional<Value> output;  // 最后一步是重载的箭头时，它的结果
        for (size_t i = 0; i < arrow.count; ++i) {
            int op = arrow.ops[i];
            output = std::nullopt;
            if (result.instance() || result.tuple() || amount.instance()) {
                const bool tailing = amountOperand && i >= tail;
                const Value current = i > 0 ? read(arrow.target.ref()) : result;
                if (i > 0 && (source || !amounts.empty())) amount = readAmount();
                if (!(amountOperand && (op == arrow::right || op == arrow::left))) {
                    output = overloadArrow(op, arrow.target, current, tailing ? &amount : nullptr, arrow.location);
                    if (output) {
                        writeBack(arrow);
                        continue;
                    }
                }
                // 没有重载箭头时，用重载的运算：a↑b 即 a=a+b，与其他类型相同
                static const std::pair<int, BinaryOp> operations[] = {{1, BinaryOp::Add}, {2, BinaryOp::Mul}, {3, BinaryOp::Pow},
                                                                      {arrow::down, BinaryOp::Sub}, {arrow::fall + 2, BinaryOp::Div}};
                auto operation = std::find_if(std::begin(operations), std::end(operations), [&](const auto& item) { return item.first == op; });
                if (operation != std::end(operations) && (tailing || op == 1 || op == arrow::down) && (hasInstance(current) || hasInstance(amount))) {
                    if (auto value = overload(operation->second, current, tailing ? amount : Value{1LL}, arrow.location)) {
                        write(arrow.target.ref(), *value, false);
                        writeBack(arrow);
                        continue;
                    }
                }
            }
            if (op == arrow::right) {
                if (source) assignPath(*source, arrow.target.ref(), false);
                if (!amounts.empty()) spread(copyOf(arrow.target.ref()), amounts, arrow.location);
                continue;
            }
            if (op == arrow::clear) {
                reset(arrow.target.ref(), false);
                writeBack(arrow);
                continue;
            }
            if (op == arrow::swap) {
                swap(arrow.target.ref(), *source);
                writeBack(arrow);
                continue;
            }
            if (op == arrow::join) {
                Tuple tuple;
                auto join = [&](const Value& item) {
                    arrow.sizes.push_back(item.tuple() ? item.tuple()->items.size() : 1);
                    append(tuple, item);
                };
                if (arrow.bound.empty()) {
                    arrow.bound.push_back({arrow.variable ? std::optional<Path>(arrow.target.ref()) : std::nullopt, {}});
                    join(read(arrow.target.ref()));
                } else {
                    append(tuple, read(arrow.target.ref()));
                }
                std::vector<Slot> others = amounts;
                if (source) others.push_back({*source, {}});
                if (others.empty()) others.push_back({std::nullopt, detach(amount, arrow.location)});
                for (const Slot& slot : others) {
                    if (slot.path && arrow.modifies(i + 1)) localize(slot.path->name);
                    join(slot.path ? read(*slot.path) : slot.value);
                    arrow.bound.push_back(slot);
                }
                useScratch(arrow, {std::make_shared<Tuple>(std::move(tuple))});
                continue;
            }
            if (op == arrow::left) {
                if (!amountOperand) {
                    reset(arrow.target.ref(), false);
                } else if (source) {
                    assignPath(arrow.target.ref(), *source, false);
                } else {
                    write(arrow.target.ref(), amount.isContainer() ? detach(amount, arrow.location) : amount, false);
                }
                writeBack(arrow);
                continue;
            }
            if (i > 0) {
                result = read(arrow.target.ref());
                if (source || !amounts.empty()) amount = readAmount();
            }
            bool tailing = i >= tail;
            if (op >= 2 && !tailing && std::holds_alternative<long long>(result.data)) continue;  // a↑↑、a↓↓ 就是 a
            const Value unit{1LL};
            const Value& operand = tailing ? amount : unit;
            if (op > arrow::fall) {
                if (tailing) {
                    result = lower(op - arrow::fall, result, operand, arrow.location);
                } else if (hasText(result)) {
                    throw Error(arrow.location, "字符串不支持连续的 '↓'");
                }
            } else if (op == arrow::down && !tailing) {
                result = decrease(result, arrow.location);
            } else if (op == arrow::down) {
                result = binary(BinaryOp::Sub, result, operand, arrow.location);
            } else if (op == 1 && !tailing) {
                result = increase(result, arrow.location);
            } else if (op >= 2 && !tailing) {
                result = climb(op, result, arrow.location);
            } else if (op == arrow::insert || op == arrow::remove) {
                if (!locate(arrow.target.ref(), false).ref) result = {None{}};
                auto change = [&](const Value& container) {
                    if (op == arrow::insert) return insert(container, operand, arrow.location);
                    return remove(container, amountOperand && tailing ? &operand : nullptr, arrow.location);
                };
                // 与变量绑定的元组，分别作用于每个变量；其他元组本身就是容器
                if (arrow.bound.empty()) {
                    result = change(result);
                } else {
                    result = elementwise(result, Value{}, arrow.location, [&](const Value& item, const Value&) { return change(item); });
                }
            } else if (op > 0) {
                result = raise(op, result, operand, arrow.location);
            } else {
                result = shift(op == arrow::shiftLeft, result, operand, arrow.location);
            }
            result = keepMapping(arrow.target.ref(), std::move(result), arrow.location);
            write(arrow.target.ref(), result, false);
            writeBack(arrow);
        }
        result = !needResult ? Value{} : output ? *output : read(arrow.target.ref());
        if (needResult && arrow.ops[arrow.count - 1] == arrow::swap) {
            Tuple tuple;
            append(tuple, copyOf(arrow.target.ref()));
            append(tuple, copyOf(*source));
            result.data = std::make_shared<Tuple>(std::move(tuple));
        }
        for (; scratchCount > arrow.scratchBegin; --scratchCount) globals.erase(scratchName(scratchCount));
        if (needResult && result.isContainer()) result = detach(result, arrow.location);
        return result;
    }

    Value Runtime::insert(const Value& container, const Value& element, Location location) {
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
            } else if (Bytes* bytes = result.bytes()) {
                const std::string single(1, contentOf(value) ? '\0' : static_cast<char>(byteOf(value, location)));
                splice(*bytes, bytes->size(), 0, contentOf(value).value_or(single), location);
            } else if (Object* object = result.object()) {
                if (!value.object()) throw Error(location, std::string("向对象中加入的必须是对象，不能是") + value.typeName());
                for (const Member& member : value.object()->members) {
                    std::string key = toText(member.key->value);
                    if (object->watch) note(std::get<std::shared_ptr<Object>>(result.data), key, location);
                    if (Member* existing = key.empty() ? nullptr : object->findKey(key)) {
                        store(*existing->value, member.value->value, location);
                    } else {
                        // 活动对象没有复制过，不能共用它的单元
                        object->add({makeCell(member.key->value), "", value.object()->watch ? makeCell(member.value->value) : member.value});
                    }
                }
            } else {
                throw Error(location, std::string("无法向") + result.typeName() + "中加入元素");
            }
        }
        return result;
    }

    Value Runtime::remove(const Value& container, const Value* element, Location location) {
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
        } else if (Bytes* bytes = container.bytes()) {
            if (!element && bytes->size() > 0) splice(*bytes, bytes->size() - 1, 1, {}, location);
            for (const Value& value : values) {  // 移除第一次出现的
                const std::string single(1, contentOf(value) ? '\0' : static_cast<char>(byteOf(value, location)));
                const std::string_view content = contentOf(value).value_or(single);
                const size_t position = bytes->view().find(content);
                if (position != std::string_view::npos) splice(*bytes, position, content.size(), {}, location);
            }
            if (bytes->size() == 0) bytes->first = 0;
        } else if (Object* object = container.object()) {
            const auto& shared = std::get<std::shared_ptr<Object>>(container.data);
            if (!element && !object->members.empty()) {
                if (object->watch) note(shared, toText(object->members.back().key->value), location);
                object->remove(object->members.back());
            }
            for (const Value& value : values) {
                std::vector<std::string> keys;
                if (value.object()) {
                    for (const Member& member : value.object()->members) keys.push_back(toText(member.key->value));
                } else {
                    keys.push_back(keyText(value, location));
                }
                for (const std::string& key : keys) {
                    Member* member = object->findKey(key);
                    if (!member) continue;
                    if (object->watch) note(shared, key, location);
                    object->remove(*member);
                }
            }
        } else {
            throw Error(location, std::string("无法从") + container.typeName() + "中移除元素");
        }
        return container;
    }

    Value Runtime::detach(const Value& value, Location location) {
        Ref copy = makeCell();
        copyInto(copy, makeCell(value), tracker, location);
        return copy->value;
    }

    void Runtime::flowClear(const Operand& state) {
        if (state.isPath()) reset(state.ref(), false);
        for (const Slot& slot : state.slots) reset(*slot.path, false);
    }

    void Runtime::flowAlone(Operand& state, bool right, Location location) {
        const int op = right ? arrow::right : arrow::left;
        if (state.slots.empty()) {
            const Value value = view(state);
            if (auto result = overloadArrow(op, state, value, nullptr, location)) {
                if (result->instance() != value.instance()) state = Operand(std::move(*result));  // 有输出参数
                return;
            }
        } else {
            bool all = true;
            for (const Slot& slot : state.slots) all = all && findOperator(slot.path ? read(*slot.path) : slot.value, right ? "(→)" : "(←)");
            if (all) {
                for (const Slot& slot : state.slots) {
                    const Value value = slot.path ? read(*slot.path) : slot.value;
                    overloadArrow(op, slot.path ? Operand(&*slot.path) : Operand(value), value, nullptr, location);
                }
                return;
            }
        }
        if (!right) flowClear(state);
    }

    void Runtime::flowAssign(Operand& state, Operand target, Location location) {
        if (!target.isPath()) {
            spread(load(state), target.slots, location);
        } else if (state.isPath()) {
            assignPath(target.ref(), state.ref(), false);
        } else {
            write(target.ref(), load(state), false);
        }
        state = std::move(target);
    }

    void Runtime::flowTake(Operand& state, Operand source, Location location) {
        if (!state.slots.empty()) {
            spread(load(source), state.slots, location);
        } else if (source.isPath()) {
            assignPath(state.ref(), source.ref(), false);
            state = std::move(source);
        } else {
            write(state.ref(), std::move(source.value), false);
        }
    }

    void Runtime::swap(const Path& left, const Path& right) {
        if (left.stars > 0 || right.stars > 0) {  // 跟到所指单元时交换其内容
            Value value = read(left);
            write(left, read(right), false);
            write(right, std::move(value), false);
            return;
        }
        // 交换单元的内容而不是单元本身，绑定到两处的变量随之看到新内容
        locate(right, true);  // 先补上，否则补上 right 时 left 的位置可能改变
        const Place leftPlace = locate(left, true);
        const Place rightPlace = locate(right, true);
        if (leftPlace.byte || rightPlace.byte) {
            Value value = valueAt(leftPlace, left);
            write(left, valueAt(rightPlace, right), false);
            write(right, std::move(value), false);
            return;
        }
        Ref l = *leftPlace.ref;
        Ref r = *rightPlace.ref;
        if (l == r) return;
        checkKey(*l, r->value, left.location);
        checkKey(*r, l->value, right.location);
        touch(*l, left.location);
        touch(*r, right.location);
        std::swap(l->value, r->value);
        if (isInside(leftPlace, 1)) l->value = toJsonItem(l->value);  // l、r 自身持有一次
        if (isInside(rightPlace, 1)) r->value = toJsonItem(r->value);
        // 与自己的内部交换会形成循环
        tracker.track(l);
        tracker.track(r);
        sync();
    }

    Value Runtime::access(Value base, const Path& path) {
        // 元组按数组取其中一项
        Ref root = makeCell(toJsonItem(std::move(base)));
        if (!root->value.isContainer() && !std::holds_alternative<std::string>(root->value.data)) {
            throw Error(path.location, std::string("无法从") + root->value.typeName() +
                                           "中取元素。'↑' 优先于 '.'，要加上元素请写成 a↑(b.x)");
        }
        return valueAt(walk({&root}, false, path, false, false), path);
    }

    Ref Runtime::itemOf(const Operand& operand, Location location) {
        if (!operand.isPath()) return makeCell(toJsonItem(load(operand)));
        Place place = locate(operand.ref(), false);
        if (!place.ref || place.byte) return makeCell(valueAt(place, operand.ref()));
        Ref cell = makeCell();
        copyInto(cell, *place.ref, tracker, location);
        cell->value = toJsonItem(cell->value);
        return cell;
    }

    void Runtime::objectKey(ObjectBuilder& builder, const std::string& name, bool quoted, bool bound, Location location) {
        // 变量在这里第一次出现时，由这个键声明它，等同于写了 bind
        bool linked = bound || (!quoted && !exists(name));
        builder.pending = {keyOf(name, quoted, linked, location), quoted ? "" : name, nullptr, linked};
        builder.location = location;
    }

    void Runtime::objectValue(ObjectBuilder& builder, Ref value) {
        Object& object = *builder.object;
        Member member = std::move(builder.pending);
        member.value = std::move(value);
        if (member.linked) builder.stable = false;

        // 重复的键以最后一次为准，匿名键除外
        std::string text = keyText(member.key->value, builder.location);
        Member* existing = nullptr;
        if (!text.empty()) {
            auto [it, inserted] = builder.index.emplace(text, object.members.size());
            if (!builder.stable) {
                existing = object.findKey(text);
            } else if (!inserted) {
                existing = &object.members[it->second];
            }
        }
        if (existing) {
            object.replace(*existing, std::move(member));
        } else {
            object.add(std::move(member));
        }
    }

    Ref Runtime::keyOf(const std::string& name, bool quoted, bool link, Location location) {
        if (quoted) return makeCell({name});
        Variables& scope = scopeOf(name);
        auto it = scope.find(name);
        if (it == scope.end() || !it->second) {
            // 变量未定义时是匿名键，变量也随之成为 ""
            localize(name);
            Ref key = makeCell({std::string()});
            tracker.track(key);
            scope[name] = key;
            return key;
        }
        keyText(it->second->value, location);
        if (!link) return makeCell(it->second->value);
        tracker.track(it->second);
        return it->second;
    }

    void Runtime::setIndex(Segment& segment, const Value& index, Location location) {
        if (const Method* method = index.instance() ? findOperator(index, "([])") : nullptr) {
            const Value value = callOperator(Operand(index), *method, nullptr, location);
            if (value.instance()) throw Error(location, "'([])' 的结果应为整数或字符串，不能是结构体");
            return setIndex(segment, value, location);
        }
        segment.index = nullptr;
        segment.fieldType = nullptr;
        if (auto* text = std::get_if<std::string>(&index.data)) {
            segment.kind = Segment::Key;
            segment.numbered = false;
            segment.text = *text;
            return;
        }
        auto* number = std::get_if<long long>(&index.data);
        auto* item = std::get_if<Enum>(&index.data);  // 枚举用它的整数值
        if (!number && !item) throw Error(location, std::string("数组下标不能是") + index.typeName());
        segment.kind = Segment::Index;
        segment.number = number ? *number : item->value();
        segment.numbered = true;
        segment.text.clear();
    }

    long long Runtime::indexOf(const Segment& segment, Location location) {
        if (segment.numbered) return segment.number;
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

    Runtime::Place Runtime::descend(Value& container, const Segment& segment, Location location, bool create) {
        if (Tuple* tuple = container.tuple()) {
            long long position = indexOf(segment, location);
            if (position >= 0 && position < static_cast<long long>(tuple->items.size())) {
                return {&tuple->items[static_cast<size_t>(position)], false, true};
            }
            if (create) throw Error(location, "元组的项数固定，没有下标 '" + segment.shown() + "'");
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
                    throw Error(location, "数组下标 '" + segment.shown() + "' 离已有元素太远");
                }
                for (; offset < 0; ++offset, --array->first) array->items.push_front(makeCell());
                while (static_cast<long long>(array->items.size()) <= offset) array->items.push_back(makeCell());
            }
            return {&array->items[static_cast<size_t>(offset)], false, true};
        }
        if (container.bytes()) throw std::logic_error("字节由 walk 处理");
        if (Struct* instance = container.instance()) {
            const StructType& type = *instance->type;
            if (segment.kind != Segment::Word) throw Error(location, "结构体 " + type.name + " 的变量应写作 '.名字'");
            const StructType::Field* field = nullptr;
            if (segment.fieldType == instance->type && segment.fieldIndex < type.fields.size() && type.fields[segment.fieldIndex].name == segment.text)
                field = &type.fields[segment.fieldIndex];
            else {
                field = type.findField(segment.text);
                if (field) {
                    segment.fieldType = instance->type;
                    segment.fieldIndex = static_cast<size_t>(field - type.fields.data());
                }
            }
            if (!field) throw Error(location, "结构体 " + type.name + " 没有变量 '" + segment.text + "'");
            if (!field->isPublic && field->owner != currentType()) {
                throw Error(location, "'" + segment.text + "' 是结构体 " + field->owner->name + " 的私有变量");
            }
            return {&instance->fields.at(segment.text)};
        }
        if (const Native* native = container.native(); native && !create) return {&native->part(segment.shown(), location)};  // x.名字
        Object* object = container.object();
        if (!object) {
            throw Error(location, std::string("无法从") + container.typeName() + "中取 '" + segment.shown() + "'");
        }
        Member* member = findMember(*object, segment);
        if (!member) {
            if (!create) return {};
            member = &object->add({makeCell({segment.shown()}), "", makeCell()});
        }
        return refersToKey(segment, *member) ? Place{&member->key, true, true} : Place{&member->value, false, true};
    }

    Runtime::Place Runtime::locate(const Path& path, bool create, bool toValue) {
        if (create) localize(path.name);
        Ref* variable = findVariable(path);
        bool created = !variable;
        if (created) {
            if (!create) return {};
            variable = path.epoch == epoch ? path.cached : &scopeOf(path.name)[path.name];
            *variable = makeCell();
        }
        return walk({variable}, created, path, create, toValue);
    }

    Runtime::Place Runtime::walk(Place place, bool created, const Path& path, bool create, bool toValue) {
        if (!path.segments.empty() && place.ref && !place.byte && !place.key &&
            (pointerDepthOf(**place.ref) > 0 || path.stars > 0)) {
            place.ref = ultimateRef(place.ref, true, path.location);  // 根是堆变量时先落到终点，段在其中取
        }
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

            bool last = &segment == &path.segments.back();
            if (Bytes* bytes = (*place.ref)->value.bytes()) {
                const long long position = indexOf(segment, path.location);
                if (!last) throw Error(path.location, "单个字节是整数，没有下标");
                long long offset = 0;
                const bool outside = __builtin_sub_overflow(position, bytes->first, &offset) || offset < 0 ||
                                     offset >= static_cast<long long>(bytes->size());
                if (outside && !create) return {};
                return {place.ref, false, false, true, position};
            }
            if (auto* text = std::get_if<std::string>(&(*place.ref)->value.data)) {
                const long long position = indexOf(segment, path.location);
                if (!last) throw Error(path.location, "单个字符后面不能再取下标");
                if (position < 0 || static_cast<std::size_t>(position) >= textCharCount(*text)) {
                    if (!create) return {};
                    throw Error(path.location, "字符串下标 '" + segment.shown() + "' 超出范围");
                }
                return {place.ref, false, false, true, position};
            }

            Value container = (*place.ref)->value;  // 持有容器
            Place next = descend(container, segment, path.location, false);
            created = !next.ref;
            if (created) {
                if (!create) return {};
                next = descend(container, segment, path.location, true);
            }
            if (create && container.object() && container.object()->watch) {
                const auto& object = std::get<std::shared_ptr<Object>>(container.data);
                Member& member = *findMember(*object, segment);
                Object* inner = member.value->value.object();
                live = object;
                liveKey = toText(member.key->value);
                if (next.key && last && !toValue) {
                    note(object, std::nullopt, path.location);  // 将要改名
                } else if (last || !inner || !inner->watch) {
                    note(object, liveKey, path.location);
                }
            }
            if (next.key && (toValue || !last)) {
                next = {&findMember(*container.object(), segment)->value, false, true};
            }
            place = next;
        }
        return place;
    }

    // 取得单元本身以供共用，不存在则补上
    Ref Runtime::link(const Path& path, bool json) {
        live = nullptr;
        const Place place = locate(path, true);
        if (place.byte) throw Error(path.location, std::holds_alternative<std::string>((*place.ref)->value.data) ? "单个字符不能绑定" : "单个字节不能绑定");
        share(place);
        const Ref& cell = *place.ref;
        if (json) {
            cell->inJson = true;
            cell->value = toJsonItem(cell->value);
        }
        tracker.track(cell);
        return cell;
    }

    void Runtime::清除弱缓存() {
        std::vector<std::weak_ptr<Pointer>> alive;
        alive.reserve(weakCaches.size());
        for (auto& weak : weakCaches) {
            if (auto pointer = weak.lock()) {
                pointer->target.reset();   // 放下缓存的强引用，让真正的所有者决定所指单元的寿命
                alive.push_back(weak);
            }
        }
        weakCaches.swap(alive);
    }

    void Runtime::storeValue(Cell& cell, Value value, Location location) {
        if (cell.owners.empty() && !cell.watched) {
            cell.value.data = std::move(value.data);
        } else {
            store(cell, std::move(value), location);
        }
    }

    Ref Runtime::followPointer(const Ref& cell, int steps, Location location) {
        Ref current = cell;
        for (int step = 0; step < steps; ++step) {
            if (Pointer* pointer = current->value.pointer()) {
                if (pointer->isRaw) {
                    throw Error(location, "非法地址 '" + std::to_string(pointer->raw) + "'：不能解引用这个地址");
                }
                if (Ref locked = pointer->locked()) {
                    current = locked;
                    continue;
                }
                // 空指针：分配所指单元，内容为 none
                Ref fresh = makeCell(Value{None{}});
                tracker.track(fresh);
                const int depth = pointer->bound;
                current->value = Value{std::make_shared<Pointer>(Pointer{fresh, depth, true})};
                current = std::move(fresh);
                continue;
            }
            if (current->value.isNone() && current->ptrDepth > 0) {  // unsafe 声明后还没分配
                Ref fresh = makeCell(Value{None{}});
                tracker.track(fresh);
                current->value = Value{std::make_shared<Pointer>(Pointer{fresh, current->ptrDepth, true})};
                current = std::move(fresh);
                continue;
            }
            // 普通值：包到一个新单元里，跟着它的变量从此是指针变量
            Ref fresh = makeCell(current->value);
            tracker.track(fresh);
            current->value = Value{std::make_shared<Pointer>(Pointer{fresh, 1, true})};
            current->ptrDepth = std::max(current->ptrDepth, 1);
            current = std::move(fresh);
        }
        return current;
    }

    int Runtime::pointerDepthOf(const Cell& cell) {
        const Pointer* pointer = cell.value.pointer();
        return (cell.ptrDepth > 0 || (pointer && pointer->bound > 0)) ? 1 : 0;
    }

    // 沿指针链落到最终单元：中间单元里存的指针（如 getaddress 赋进来的）也一并跟到底；
    // makePointer 时第一个普通值包进堆单元成为指针变量。返回的指针指向链上最后一个 Ref 字段，随后存取期间不搬动
    Ref* Runtime::ultimateRef(Ref* ref, bool makePointer, Location location) {
        Ref* current = ref;
        bool first = true;
        for (int step = 0; step < 128; ++step) {
            Cell& cell = **current;
            if (Pointer* pointer = cell.value.pointer()) {
                if (pointer->isRaw) {
                    throw Error(location, "非法地址 '" + std::to_string(pointer->raw) + "'：不能解引用这个地址");
                }
                if (pointer->isWeak) pointer->target.reset();  // 放下上次锁定的缓存，重新确认所指单元是否还活着
                Ref locked = pointer->locked();
                if (!locked) {  // 空指针或已过期的弱引用：分配所指单元，内容为 none（弱引用转为强链接，自己分配的单元要能读回）
                    Ref fresh = makeCell(Value{None{}});
                    tracker.track(fresh);
                    cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                    pointer = cell.value.pointer();
                } else if (pointer->isWeak) {
                    auto shared = std::get<std::shared_ptr<Pointer>>(cell.value.data);
                    bool seen = false;
                    for (auto& weak : weakCaches) if (weak.lock() == shared) { seen = true; break; }
                    if (!seen) weakCaches.emplace_back(shared);
                    pointer->target = locked;  // 缓存本次锁定的单元，返回它在 value 中的字段（下次操作入口统一清除）
                }
                current = &pointer->target;
                first = false;
                continue;
            }
            if (cell.value.isNone() && cell.ptrDepth > 0) {  // unsafe 声明后还没分配
                Ref fresh = makeCell(Value{None{}});
                tracker.track(fresh);
                cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                current = &cell.value.pointer()->target;
                first = false;
                continue;
            }
            if (first && makePointer) {  // 第一个普通值包到新单元里，此后是堆变量
                Ref fresh = makeCell(cell.value);
                tracker.track(fresh);
                cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                cell.ptrDepth = std::max(cell.ptrDepth, 1);
                current = &cell.value.pointer()->target;
                first = false;
                continue;
            }
            break;
        }
        return current;
    }

    Ref* Runtime::followBindings(Ref* ref, bool makePointer, Location location) {
        Ref* current = ref;
        bool first = true;
        for (int step = 0; step < 128; ++step) {
            Cell& cell = **current;
            if (Pointer* pointer = cell.value.pointer()) {
                if (pointer->isRaw) {
                    throw Error(location, "非法地址 '" + std::to_string(pointer->raw) + "'：不能解引用这个地址");
                }
                if (pointer->bound == 0) break;  // 地址值只是普通值存着：读到这里停下，打印它就是打印地址（* 只是声明装饰，读变量不解引用）
                if (pointer->isWeak) pointer->target.reset();  // 放下上次锁定的缓存，重新确认所指单元是否还活着
                Ref locked = pointer->locked();
                if (!locked) {  // 空指针或已过期的弱引用：分配所指单元，内容为 none
                    Ref fresh = makeCell(Value{None{}});
                    tracker.track(fresh);
                    cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                    pointer = cell.value.pointer();
                } else if (pointer->isWeak) {
                    auto shared = std::get<std::shared_ptr<Pointer>>(cell.value.data);
                    bool seen = false;
                    for (auto& weak : weakCaches) if (weak.lock() == shared) { seen = true; break; }
                    if (!seen) weakCaches.emplace_back(shared);
                    pointer->target = locked;  // 缓存本次锁定的单元，返回它在 value 中的字段（下次操作入口统一清除）
                }
                current = &pointer->target;
                first = false;
                continue;
            }
            if (cell.value.isNone() && cell.ptrDepth > 0) {  // unsafe 声明后还没分配
                Ref fresh = makeCell(Value{None{}});
                tracker.track(fresh);
                cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                current = &cell.value.pointer()->target;
                first = false;
                continue;
            }
            if (first && makePointer) {  // 第一个普通值包到新单元里，此后是堆变量
                Ref fresh = makeCell(cell.value);
                tracker.track(fresh);
                cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                cell.ptrDepth = std::max(cell.ptrDepth, 1);
                current = &cell.value.pointer()->target;
                first = false;
                continue;
            }
            break;
        }
        return current;
    }


    Ref* Runtime::directHeapRef(Ref* ref, Location location) {
        Cell& cell = **ref;
        if (Pointer* pointer = cell.value.pointer()) {
            if (pointer->isRaw) {
                throw Error(location, "非法地址 '" + std::to_string(pointer->raw) + "'：不能解引用这个地址");
            }
            if (pointer->isWeak) pointer->target.reset();  // 与 ultimateRef 相同：先放下缓存再确认
            Ref locked = pointer->locked();
            if (!locked) {
                Ref fresh = makeCell(Value{None{}});
                tracker.track(fresh);
                cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                pointer = cell.value.pointer();
            } else if (pointer->isWeak) {
            auto shared = std::get<std::shared_ptr<Pointer>>(cell.value.data);
            bool seen = false;
            for (auto& weak : weakCaches) if (weak.lock() == shared) { seen = true; break; }
            if (!seen) weakCaches.emplace_back(shared);
                pointer->target = locked;
            }
            return &pointer->target;
        }
        if (cell.value.isNone() && cell.ptrDepth > 0) {
            Ref fresh = makeCell(Value{None{}});
            tracker.track(fresh);
            cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
            return &cell.value.pointer()->target;
        }
        Ref fresh = makeCell(cell.value);
        tracker.track(fresh);
        cell.value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
        cell.ptrDepth = std::max(cell.ptrDepth, 1);
        return &cell.value.pointer()->target;
    }

    void Runtime::assignCell(const Ref& cell, Value value, Location location) {
        if (const Pointer* pointer = value.pointer()) {
            if (pointer->bound == 0 && !pointer->isRaw) {
                // 地址值：getaddress 的结果只是普通值，存入这个单元（堆变量则写进它直接的堆单元，只跟一层），不绑定
                if (cell->ptrDepth > 0) {
                    Ref* target = directHeapRef(const_cast<Ref*>(&cell), location);
                    storeValue(**target, std::move(value), location);
                } else {
                    storeValue(*cell, std::move(value), location);
                }
                return;
            }
            // 绑定（new、address() 的结果）：重新绑定到它所指的单元
            cell->ptrDepth = 1;
            storeValue(*cell, std::move(value), location);
            return;
        }
        if (cell->ptrDepth == 0 && !cell->value.pointer()) {
            storeValue(*cell, std::move(value), location);
            return;
        }
        // 普通值：写到最里层（缺失的中间层一并分配）
        Ref* target = ultimateRef(const_cast<Ref*>(&cell), true, location);
        storeValue(**target, std::move(value), location);
    }

    Value Runtime::plainValue(const Value& value, Location location) {
        (void)location;
        Value current = value;
        for (int steps = 0; steps < 128 && current.pointer(); ++steps) {
            const Pointer* pointer = current.pointer();
            if (pointer->isRaw) {
                throw Error(location, "非法地址 '" + std::to_string(pointer->raw) + "'：不能解引用这个地址");
            }
            if (!pointer->locked()) return {None{}};  // 空指针与已过期的弱引用都是 none
            Ref holder = makeCell(current);
            current = (**ultimateRef(&holder, true, location)).value;
        }
        return current;
    }

    void Runtime::markPtr(const Path& path, Cell& cell) {
        if ((path.unique && cell.ptrUnsafe && !path.unsafe) || (path.unsafe && cell.ptrUnique && !path.unique)) {
            throw Error(path.location, "unique 不能与 unsafe 同时声明");
        }
        if (path.unique || path.weak || path.unsafe) cell.ptrDepth = std::max(cell.ptrDepth, 1);
        if (path.unique) cell.ptrUnique = true;
        if (path.weak) cell.ptrWeak = true;
        if (path.unsafe) cell.ptrUnsafe = true;
    }

    void Runtime::declare(const Path& path) {
        const bool existed = locate(path, false).ref != nullptr;
        Place place = locate(path, true);
        if (place.byte) return;
        Cell& cell = **place.ref;
        cell.ptrDepth = std::max(cell.ptrDepth, (path.stars > 0 || path.unsafe) ? 1 : 0);  // * 个数不影响层级
        markPtr(path, cell);
        if (!existed && !place.key) cell.value = Value{None{}};  // 从未赋值的指针变量是 none，真正的分配等到用时
    }

    void Runtime::release(const Path& path) {
        清除弱缓存();
        Place place = locate(path, false);
        if (!place.ref || place.byte) return;  // 从未声明的变量：无事发生
        Cell& cell = **place.ref;
        if (cell.ptrDepth > 0 || cell.value.pointer()) store(cell, Value{None{}}, path.location);
    }

    Value Runtime::makeNew(Value value, Location location) {
        Ref cell = makeCell();
        store(*cell, std::move(value), location);
        tracker.track(cell);
        if (const Pointer* pointer = cell->value.pointer()) cell->ptrDepth = pointer->bound;
        return {std::make_shared<Pointer>(Pointer{std::move(cell), 1, true})};
    }

    Value Runtime::addressOf(const Path& path) {
        清除弱缓存();
        Place place = locate(path, true);
        if (place.byte) {
            Ref cell = makeCell(valueAt(place, path));
            tracker.track(cell);
            return {std::make_shared<Pointer>(Pointer{std::move(cell), 0, true})};
        }
        Ref cell = *place.ref;  // 写不写 * 都一样：恒为路径自身单元的地址
        std::shared_ptr<Array> array;
        long long index = 0;
        if (!path.segments.empty() && place.ref && !place.key) {
            // 终点是数组元素时记下数组与偏移，地址可以用 ↑↓ 移位
            Place root = locate(Path{path.name, {}, path.location}, true);
            Ref* current = root.ref;
            if (pointerDepthOf(**current) > 0 || path.stars > 0) current = ultimateRef(current, true, path.location);
            for (size_t i = 0; i < path.segments.size(); ++i) {
                Value container = (**current).value;
                if (i + 1 == path.segments.size()) {
                    if (Array* items = container.array()) {
                        const long long offset = indexOf(path.segments[i], path.location) - items->first;
                        if (offset >= 0 && offset < static_cast<long long>(items->items.size())) {
                            array = std::get<std::shared_ptr<Array>>(container.data);
                            index = offset;
                        }
                    }
                    break;
                }
                Place next = descend(container, path.segments[i], path.location, false);
                if (!next.ref) break;
                current = next.ref;
            }
        }
        // bound 记 0：这是地址值，打印出来是地址本身，存入变量也只是普通变量
        return {std::make_shared<Pointer>(Pointer{std::move(cell), 0, true, 0, false, std::move(array), index})};
    }

    // address(值)：地址或绑定原样（地址转为绑定），整数成为原始地址（没有所指单元，解引用时报非法地址）
    Value Runtime::castAddress(const Value& value, Location location) {
        if (const Pointer* pointer = value.pointer()) {
            if (pointer->isRaw) return value;
            if (pointer->array) {  // 数组地址：落到偏移处的元素单元，超出已有部分时补上
                Array& array = *pointer->array;
                long long offset = pointer->index;
                const long long size = static_cast<long long>(array.items.size());
                if (offset < -maxArrayGap || offset - size > maxArrayGap) {
                    throw Error(location, "数组下标 '" + std::to_string(array.first + offset) + "' 离已有元素太远");
                }
                for (; offset < 0; ++offset, --array.first) array.items.push_front(makeCell());
                while (static_cast<long long>(array.items.size()) <= offset) array.items.push_back(makeCell());
                return {std::make_shared<Pointer>(Pointer{array.items[static_cast<size_t>(offset)], 1, true})};
            }
            if (pointer->bound == 0) {  // 地址值转成绑定
                Pointer bound = *pointer;
                bound.bound = 1;
                return {std::make_shared<Pointer>(std::move(bound))};
            }
            return value;
        }
        if (const auto* number = std::get_if<long long>(&value.data)) {
            return {std::make_shared<Pointer>(Pointer{nullptr, 1, true, *number, true})};
        }
        throw Error(location, std::string("address 应为指针或整数地址，不能是") + value.typeName());
    }

    // address(变量)：堆变量取它存的地址，转成绑定到所指位置的变量；
    // 路径在容器中的位置（a[0]、o.x）绑到那个单元；栈变量取其值（整数成为原始地址，地址值转成绑定）
    Value Runtime::castAddressPath(const Path& path) {
        Place place = locate(path, true, true);
        if (place.ref && !place.byte && !place.key) {
            if (pointerDepthOf(**place.ref) > 0) {
                Ref* target = ultimateRef(place.ref, true, path.location);
                return {std::make_shared<Pointer>(Pointer{*target, 1, true})};
            }
            if (!path.segments.empty()) {
                return {std::make_shared<Pointer>(Pointer{*place.ref, 1, true})};
            }
        }
        return castAddress(read(path), path.location);
    }

    Value Runtime::addressOfValue(Value value, Location location) {
        Ref cell = makeCell();
        store(*cell, std::move(value), location);
        tracker.track(cell);
        if (const Pointer* pointer = cell->value.pointer()) cell->ptrDepth = pointer->bound;
        return {std::make_shared<Pointer>(Pointer{std::move(cell), 0, true})};  // 地址值：打印为地址
    }

    Value Runtime::read(const Path& path) {
        清除弱缓存();
        Place place = locate(path, false);
        if (place.ref && !place.byte && !place.key) {
            const bool rooted = path.segments.empty();
            if (rooted) {
                Ref* target = followBindings(place.ref, path.stars > 0, path.location);
                return (**target).value;
            }
            if (pointerDepthOf(**place.ref) > 0) {
                Ref* target = ultimateRef(place.ref, true, path.location);
                return (**target).value;
            }
        }
        return valueAt(place, path);
    }

    Value Runtime::valueAt(const Place& place, const Path& path) {
        if (place.byte) {
            if (const Bytes* bytes = (*place.ref)->value.bytes()) {
                const long long offset = place.position - bytes->first;
                return {offset >= 0 && offset < static_cast<long long>(bytes->size()) ? static_cast<long long>(bytes->at(static_cast<size_t>(offset))) : 0};
            }
            const std::string& text = std::get<std::string>((*place.ref)->value.data);
            if (place.position < 0 || static_cast<std::size_t>(place.position) >= textCharCount(text)) return {std::string()};
            const auto [begin, end] = textCharRange(text, static_cast<std::size_t>(place.position));
            return {text.substr(begin, end - begin)};
        }
        if (place.ref) return (*place.ref)->value;
        bool key = !path.segments.empty() && path.segments.back().kind == Segment::Quoted;
        return key ? Value{std::string()} : Value{};
    }

    void Runtime::writeNative(const Path& path, Value value) {
        localize(path.name);
        // 原生函数直接改了参数所指的同一个容器时内容已到位，不必再拷贝写回
        const Place place = locate(path, false);
        if (place.ref && !place.key && !place.byte) {
            const Value& current = (**place.ref).value;
            bool identical = (current.array() && value.array() && current.array() == value.array()) ||
                             (current.tuple() && value.tuple() && current.tuple() == value.tuple()) ||
                             (current.set() && value.set() && current.set() == value.set()) ||
                             (current.instance() && value.instance() && current.instance() == value.instance()) ||
                             (current.bytes() && value.bytes() && current.bytes() == value.bytes());
            if (identical) return;
        }
        write(path, std::move(value), false);
    }

    void Runtime::write(const Path& path, Value value, bool toValue) {
        清除弱缓存();
        const Place place = locate(path, true, toValue);
        const Ref& cell = *place.ref;
        if (place.byte) {
            if (Bytes* bytes = cell->value.bytes()) {
                setByte(*bytes, place.position, value, path.location);
            } else {
                setTextChar(std::get<std::string>(cell->value.data), place.position, value, path.location);
            }
            return;
        }
        if (path.segments.empty() && (path.unique || path.weak || path.unsafe)) markPtr(path, *cell);
        if (!place.key && value.pointer()) {  // 指针或地址：写几个 * 都一样
            if (path.segments.empty() && path.stars > 0 && cell->ptrDepth == 0) {
                // 第一次成为堆变量：把当前存的值包进堆单元（哪怕它本身是个地址），*p 此后写这个堆单元
                Ref fresh = makeCell(cell->value);
                tracker.track(fresh);
                cell->value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                cell->ptrDepth = 1;
            }
            assignCell(cell, std::move(value), path.location);
            if (!changes.empty()) sync();
            return;
        }
        if (!place.key && (pointerDepthOf(*cell) > 0 || (path.segments.empty() && path.stars > 0))) {
            // 普通值写进变量绑定的单元（* 只是声明装饰）；第一次带 * 写时先把原来的值包进堆单元
            Ref* target;
            if (path.segments.empty()) {
                if (path.stars > 0 && cell->ptrDepth == 0) {
                    Ref fresh = makeCell(cell->value);
                    tracker.track(fresh);
                    cell->value = Value{std::make_shared<Pointer>(Pointer{std::move(fresh), 1, true})};
                    cell->ptrDepth = 1;
                }
                target = followBindings(place.ref, false, path.location);
            } else {
                target = ultimateRef(place.ref, true, path.location);
            }
            storeValue(**target, std::move(value), path.location);
            if (!changes.empty()) sync();
            return;
        }
        if (isInside(place) && value.tuple()) value = toJsonItem(std::move(value));
        storeValue(*cell, std::move(value), path.location);
        if (!changes.empty()) sync();
    }

    void Runtime::reset(const Path& path, bool toValue) {
        清除弱缓存();
        bool existing = locate(path, false, toValue).ref;
        Place place = locate(path, true, toValue);
        if (place.byte) return write(path, Value{}, toValue);
        Cell& cell = **place.ref;
        if (!place.key && path.segments.empty() && path.stars > 0) {  // *p=：清空它所指单元的内容
            Ref* target = followBindings(place.ref, path.stars > 0, path.location);
            store(**target, emptyOf((**target).value), path.location);
        } else if (!place.key && path.segments.empty() && cell.ptrDepth > 0) {  // p=：释放指针，层级保留，以后再赋值会重新分配
            store(cell, Value{None{}}, path.location);
        } else if (!place.key && pointerDepthOf(cell) > 0) {  // 段单元本身是堆变量：清它绑定的单元
            Ref* target = followBindings(place.ref, false, path.location);
            store(**target, emptyOf((**target).value), path.location);
        } else {
            Value value = place.key ? Value{std::string()} : existing ? emptyOf(cell.value) : Value{None{}};
            store(cell, std::move(value), path.location);
        }
        sync();
    }

    Value Runtime::copyOf(const Path& path) {
        清除弱缓存();
        Place place = locate(path, false);
        if (place.ref && !place.byte && !place.key) {
            const bool rooted = path.segments.empty();
            if (rooted || pointerDepthOf(**place.ref) > 0) {
                Ref* target = rooted ? followBindings(place.ref, path.stars > 0, path.location)
                                     : ultimateRef(place.ref, true, path.location);
                const Ref& cell = *target;
                if (!cell->value.isContainer()) return cell->value;
                Ref copy = makeCell();
                copyInto(copy, cell, tracker, path.location);
                return copy->value;
            }
        }
        if (!place.ref || place.byte || !(*place.ref)->value.isContainer()) return valueAt(place, path);
        Ref copy = makeCell();
        copyInto(copy, *place.ref, tracker, path.location);
        return copy->value;
    }

    bool Runtime::isFresh(const Path& target) const { return target.segments.empty() && !exists(target.name); }

    void Runtime::assign(const Path& target, Value value, bool toValue, bool fresh) {
        if (target.stars > 0) {  // *p=… 直接写所指单元，不做“刚声明”处理
            write(target, std::move(value), toValue);
            return;
        }
        // a={a:1} 中的键刚声明了 a，随即被整个对象取代，不再与键名绑定
        if (fresh && value.isContainer()) {
            Variables& scope = scopeOf(target.name);
            auto it = scope.find(target.name);
            if (it != scope.end() && it->second && !it->second->owners.empty()) {
                erase(scope, target.name);
                invalidate();
            }
        }
        write(target, std::move(value), toValue);
    }

    void Runtime::assignPath(const Path& target, const Path& source, bool toValue) {
        清除弱缓存();
        localize(target.name);
        if (target.segments.empty() && (target.unique || target.weak || target.unsafe)) {
            Place marked = locate(target, true, toValue);
            if (marked.ref && !marked.byte) markPtr(target, **marked.ref);
        }
        Place origin = locate(source, false);
        // h=p：p 是 unique 变量时是移动，所指堆单元的所有权转给 h，p 变为 none（h=p 本身则无事发生）
        if (!toValue && source.stars == 0 && origin.ref && !origin.byte && (*origin.ref)->ptrUnique &&
            (*origin.ref)->ptrDepth > 0) {
            Place targetPlace = locate(target, false, toValue);
            if (!targetPlace.byte && !(targetPlace.ref && *targetPlace.ref == *origin.ref)) {
                Ref from = *origin.ref;
                Place place = targetPlace.ref ? targetPlace : locate(target, true, toValue);
                if (place.ref && !place.byte) {
                    Value moved = from->value;
                    assignCell(*place.ref, moved, source.location);
                    from->value = Value{None{}};
                    sync();
                    return;
                }
            }
        }
        // weak *p=q：p 弱链接到 q 所指的堆单元，不延长它的寿命（q 释放后 *p 为 none）
        if (!toValue && target.weak && target.segments.empty() && source.stars == 0 && target.stars > 0) {
            Place originW = locate(source, false);
            if (originW.ref && !originW.byte) {
                const Pointer* sp = (*originW.ref)->value.pointer();
                Ref locked = sp ? sp->locked() : nullptr;
                if (locked && sp->bound > 0 && !sp->isRaw) {
                    Place tp = locate(target, true, toValue);
                    if (tp.ref && !tp.byte) {
                        Ref link = *tp.ref;
                        markPtr(target, *link);
                        Pointer weakPtr;
                        weakPtr.bound = 1;
                        weakPtr.allocated = true;
                        weakPtr.isWeak = true;
                        weakPtr.weakTarget = locked;
                        storeValue(*link, Value{std::make_shared<Pointer>(std::move(weakPtr))}, source.location);
                        sync();
                        return;
                    }
                }
            }
        }
        // 指针参与时走普通赋值：目标的解引用与写穿、来源的解引用都在 write/copyOf 里处理
        Place targetPlace = locate(target, false, toValue);
        if (target.stars > 0 || source.stars > 0 || (targetPlace.ref && (*targetPlace.ref)->ptrDepth > 0) ||
            (origin.ref && (*origin.ref)->value.pointer())) {
            write(target, copyOf(source), toValue);
            return;
        }
        if (!origin.ref || origin.byte || !(*origin.ref)->value.isContainer()) {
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
        if (place.byte) return write(target, from->value, toValue);  // 报错
        if (place.ref) {
            Ref cell = *place.ref;
            checkKey(*cell, from->value, target.location);
            locate(target, true, toValue);  // 记下对活动对象的修改
            touch(*cell, target.location);
            copyInto(cell, from, tracker, source.location);
            sync();
            return;
        }
        Ref copy = makeCell();
        copyInto(copy, from, tracker, source.location);
        place = locate(target, true, toValue);
        checkKey(**place.ref, copy->value, target.location);
        *place.ref = std::move(copy);
        sync();
    }

    void Runtime::bindCell(const Path& target, const Ref& cell, const Value& value) {
        store(*cell, value, target.location);
        sync();
    }

    void Runtime::bind(const Path& left, const Path& right) {
        // 左侧已存在时右侧跟随左侧；左侧的值还不存在时取右侧的
        bool key = !left.segments.empty() && left.segments.back().kind == Segment::Quoted;
        bool forward = key || locate(left, false).ref;
        const Path& follower = forward ? right : left;
        const bool json = locate(follower, true).json || locate(forward ? left : right, true).json;
        Ref cell = link(forward ? left : right, json);
        live = nullptr;
        Place place = locate(follower, true);
        if (place.key) throw Error(follower.location, "bind 的右侧不能是键名");
        if (place.byte) throw Error(follower.location, std::holds_alternative<std::string>((*place.ref)->value.data) ? "单个字符不能绑定" : "单个字节不能绑定");
        std::swap(*place.ref, cell);
        share(place);
        sync();
    }

    void Runtime::unbind(const Path& target) {
        Place place = locate(target, false);
        if (!place.ref || place.byte) return;  // 还不存在的变量和单个字节都没有绑定
        if (place.key) {
            Path parent = target;
            const Segment segment = std::move(parent.segments.back());
            parent.segments.pop_back();
            const Value container = read(parent);
            Member& member = *findMember(*container.object(), segment);
            container.object()->replace(member, {makeCell(member.key->value), "", member.value});
        } else if (place.ref->use_count() > 1) {
            const Ref cell = makeCell(copyOf(target));
            live = nullptr;
            place = locate(target, true);
            cell->inJson = (*place.ref)->inJson;
            *place.ref = cell;
            share(place);
            sync();
        }
        invalidate();
    }

}  // namespace rp
