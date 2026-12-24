#include "Library.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <unordered_map>

#include "Runtime.h"

namespace rp {

    namespace {

        using Arguments = std::vector<Value>;

        constexpr double pi = 3.14159265358979323846;
        constexpr size_t maxItems = 100000000;

        // ---- 参数 ----

        [[noreturn]] void reject(const char* expected, const Value& value, Location location) {
            throw Error(location, std::string("参数应为") + expected + "，不能是" + value.typeName());
        }

        bool isNumber(const Value& value) {
            return std::holds_alternative<long long>(value.data) || std::holds_alternative<double>(value.data);
        }

        double number(const Value& value, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) return static_cast<double>(*integer);
            if (auto* real = std::get_if<double>(&value.data)) return *real;
            reject("数字", value, location);
        }

        long long integer(const Value& value, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) return *integer;
            reject("整数", value, location);
        }

        const std::string& text(const Value& value, Location location) {
            if (auto* text = std::get_if<std::string>(&value.data)) return *text;
            reject("字符串", value, location);
        }

        Value real(double value, Location location) {
            if (!std::isfinite(value)) throw Error(location, "结果不是有限的实数");
            return {value};
        }

        Value truncated(double value, Location location) {
            if (!(value >= -9223372036854775808.0 && value < 9223372036854775808.0)) throw Error(location, "整数超出64位范围");
            return {static_cast<long long>(value)};
        }

        Value boolean(bool value) { return {static_cast<long long>(value)}; }

        Value arrayOf(const std::vector<Value>& items) {
            auto array = std::make_shared<Array>();
            for (const Value& item : items) array->items.push_back(makeCell(item));
            return {std::move(array)};
        }

        // UTF-8 的各个字符
        std::vector<std::string> characters(const std::string& text) {
            std::vector<std::string> result;
            for (char c : text) {
                if ((static_cast<unsigned char>(c) & 0xC0) != 0x80 || result.empty()) result.emplace_back();
                result.back() += c;
            }
            return result;
        }

        bool isSequence(const Value& value) { return value.array() || value.tuple() || value.set(); }

        std::vector<Value> itemsOf(const Value& value, Location location) {
            std::vector<Value> result;
            if (Set* set = value.set()) return set->items;
            if (Array* array = value.array()) {
                for (const Ref& item : array->items) result.push_back(item->value);
            } else if (Tuple* tuple = value.tuple()) {
                for (const Ref& item : tuple->items) result.push_back(item->value);
            } else {
                reject("数组、元组或集合", value, location);
            }
            return result;
        }

        bool less(const Value& lhs, const Value& rhs, Location location) {
            auto* l = std::get_if<std::string>(&lhs.data);
            auto* r = std::get_if<std::string>(&rhs.data);
            if (l && r) return *l < *r;
            return Runtime::truth(Runtime::arithmetic(BinaryOp::Less, lhs, rhs, location), location);
        }

        // ---- 数学 ----

        template <double (*function)(double)>
        Value apply(Arguments& arguments, Location location) {
            return real(function(number(arguments[0], location)), location);
        }

        template <double (*function)(double)>
        Value toInteger(Arguments& arguments, Location location) {
            if (std::holds_alternative<long long>(arguments[0].data)) return arguments[0];
            return truncated(function(number(arguments[0], location)), location);
        }

        Value absolute(Arguments& arguments, Location location) {
            if (number(arguments[0], location) >= 0) return arguments[0];
            return Runtime::negate(arguments[0], location);
        }

        Value roundTo(Arguments& arguments, Location location) {
            if (arguments.size() == 1) return toInteger<std::round>(arguments, location);
            const double value = number(arguments[0], location);
            const long long digits = integer(arguments[1], location);
            if (digits < 0 || digits > 15) throw Error(location, "小数位数应为 0 到 15");
            const double scale = std::pow(10.0, static_cast<double>(digits));
            const double scaled = value * scale;
            return real(std::isfinite(scaled) ? std::round(scaled) / scale : value, location);
        }

        Value arcTangent(Arguments& arguments, Location location) {
            const double y = number(arguments[0], location);
            return {arguments.size() == 1 ? std::atan(y) : std::atan2(y, number(arguments[1], location))};
        }

        Value greatestDivisor(Arguments& arguments, Location location) {
            // 以无符号数计算，最小的整数取绝对值会溢出
            auto magnitude = [](long long value) {
                return value < 0 ? 0ULL - static_cast<unsigned long long>(value) : static_cast<unsigned long long>(value);
            };
            const unsigned long long result =
                std::gcd(magnitude(integer(arguments[0], location)), magnitude(integer(arguments[1], location)));
            if (result > static_cast<unsigned long long>(std::numeric_limits<long long>::max())) throw Error(location, "整数溢出");
            return {static_cast<long long>(result)};
        }

        // 多个参数中，或一个数组、元组、集合中最大或最小的一项
        template <bool largest>
        Value extreme(Arguments& arguments, Location location) {
            const std::vector<Value> items = arguments.size() == 1 && isSequence(arguments[0]) ? itemsOf(arguments[0], location) : arguments;
            if (items.empty()) return {None{}};
            const Value* best = &items[0];
            for (const Value& item : items) {
                if (largest ? less(*best, item, location) : less(item, *best, location)) best = &item;
            }
            return *best;
        }

        Value sum(Arguments& arguments, Location location) {
            Value result;
            for (const Value& item : itemsOf(arguments[0], location)) result = Runtime::arithmetic(BinaryOp::Add, result, item, location);
            return result;
        }

        std::mt19937_64& generator() {
            static std::mt19937_64 engine{std::random_device{}()};
            return engine;
        }

        Value seed(Arguments& arguments, Location location) {
            generator().seed(static_cast<unsigned long long>(integer(arguments[0], location)));
            return {None{}};
        }

        // random() 为 [0,1) 的浮点数，random(n) 为 0 到 n-1，random(a,b) 为 a 到 b-1 的整数
        Value random(Arguments& arguments, Location location) {
            if (arguments.empty()) return {static_cast<double>(generator()() >> 11) / 9007199254740992.0};
            const long long low = arguments.size() == 1 ? 0 : integer(arguments[0], location);
            const long long high = integer(arguments.back(), location);
            if (low >= high) throw Error(location, "随机数的范围是空的");
            const unsigned long long range = static_cast<unsigned long long>(high) - static_cast<unsigned long long>(low);
            // 去掉末尾不足一轮的部分，使各数的概率相同
            const unsigned long long excess = (0ULL - range) % range;
            unsigned long long value = generator()();
            while (value < excess) value = generator()();
            return {static_cast<long long>(static_cast<unsigned long long>(low) + value % range)};
        }

        // ---- 转换 ----

        std::string trimmed(const std::string& text) {
            const char* blank = " \t\r\n";
            const size_t begin = text.find_first_not_of(blank);
            return begin == std::string::npos ? "" : text.substr(begin, text.find_last_not_of(blank) - begin + 1);
        }

        // 不是数字时返回 false
        bool parseNumber(const std::string& source, Value& result) {
            const char* begin = source.data();
            const char* end = begin + source.size();
            long long whole = 0;
            auto parsed = std::from_chars(begin, end, whole);
            if (parsed.ec == std::errc{} && parsed.ptr == end) {
                result = {whole};
                return true;
            }
            double value = 0;
            auto fraction = std::from_chars(begin, end, value);
            if (fraction.ec != std::errc{} || fraction.ptr != end || !std::isfinite(value)) return false;
            result = {value};
            return true;
        }

        Value toNumber(const Value& value, Location location) {
            if (isNumber(value)) return value;
            if (auto* flag = std::get_if<bool>(&value.data)) return {static_cast<long long>(*flag)};
            if (auto* item = std::get_if<Enum>(&value.data)) return {item->value()};
            if (value.isNone()) return {};
            Value result;
            if (parseNumber(trimmed(text(value, location)), result)) return result;
            throw Error(location, "无法把 \"" + text(value, location) + "\" 转换为数字");
        }

        Value toInt(Arguments& arguments, Location location) {
            const Value value = toNumber(arguments[0], location);
            if (auto* fraction = std::get_if<double>(&value.data)) return truncated(std::trunc(*fraction), location);
            return value;
        }

        Value toFloat(Arguments& arguments, Location location) { return {number(toNumber(arguments[0], location), location)}; }

        Value toString(Arguments& arguments, Location location) { return {toText(arguments[0], location)}; }

        Value typeOf(Arguments& arguments, Location) {
            const Value& value = arguments[0];
            if (value.instance()) return {value.instance()->type->name};
            auto* item = std::get_if<Enum>(&value.data);
            if (item && !item->type->name.empty()) return {item->type->name};
            return {std::string(value.typeName())};
        }

        Value toArray(Arguments& arguments, Location location) {
            if (auto* source = std::get_if<std::string>(&arguments[0].data)) {
                std::vector<Value> items;
                for (std::string& character : characters(*source)) items.push_back({std::move(character)});
                return arrayOf(items);
            }
            return arrayOf(itemsOf(arguments[0], location));
        }

        Value toSet(Arguments& arguments, Location location) {
            auto set = std::make_shared<Set>();
            const Value array = toArray(arguments, location);
            for (const Ref& item : array.array()->items) set->add(item->value, location);
            return {std::move(set)};
        }

        std::string encode(unsigned long code) {
            std::string result;
            if (code < 0x80) {
                result += static_cast<char>(code);
            } else if (code < 0x800) {
                result += static_cast<char>(0xC0 | code >> 6);
                result += static_cast<char>(0x80 | (code & 63));
            } else if (code < 0x10000) {
                result += static_cast<char>(0xE0 | code >> 12);
                result += static_cast<char>(0x80 | (code >> 6 & 63));
                result += static_cast<char>(0x80 | (code & 63));
            } else {
                result += static_cast<char>(0xF0 | code >> 18);
                result += static_cast<char>(0x80 | (code >> 12 & 63));
                result += static_cast<char>(0x80 | (code >> 6 & 63));
                result += static_cast<char>(0x80 | (code & 63));
            }
            return result;
        }

        Value fromCode(Arguments& arguments, Location location) {
            const long long code = integer(arguments[0], location);
            if (code < 0 || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) throw Error(location, "不是有效的字符编码");
            return {encode(static_cast<unsigned long>(code))};
        }

        Value toCode(Arguments& arguments, Location location) {
            const std::vector<std::string> source = characters(text(arguments[0], location));
            if (source.empty()) throw Error(location, "空字符串没有字符编码");
            const std::string& first = source[0];
            auto byte = [&](size_t i) { return static_cast<long long>(static_cast<unsigned char>(first[i])); };
            if (first.size() == 1) return {byte(0)};
            long long code = byte(0) & (0x7F >> first.size());
            for (size_t i = 1; i < first.size(); ++i) code = code << 6 | (byte(i) & 63);
            return {code};
        }

        // ---- 字符串与容器 ----

        Value length(Arguments& arguments, Location location) {
            const Value& value = arguments[0];
            size_t size = 0;
            if (auto* source = std::get_if<std::string>(&value.data)) {
                size = characters(*source).size();
            } else if (value.object()) {
                size = value.object()->members.size();
            } else if (isSequence(value)) {
                size = value.array() ? value.array()->items.size() : value.tuple() ? value.tuple()->items.size() : value.set()->items.size();
            } else {
                reject("字符串、数组、对象、元组或集合", value, location);
            }
            return {static_cast<long long>(size)};
        }

        // 只转换 ASCII 字母
        template <char first, char last>
        Value changeCase(Arguments& arguments, Location location) {
            std::string result = text(arguments[0], location);
            for (char& c : result) {
                if (c >= first && c <= last) c ^= 0x20;
            }
            return {std::move(result)};
        }

        Value trim(Arguments& arguments, Location location) { return {trimmed(text(arguments[0], location))}; }

        // 没有分隔符时按空白分开；分隔符为空时分成单个字符
        Value split(Arguments& arguments, Location location) {
            const std::string& source = text(arguments[0], location);
            std::vector<Value> parts;
            if (arguments.size() == 1) {
                const char* blank = " \t\r\n";
                for (size_t begin = source.find_first_not_of(blank); begin != std::string::npos;) {
                    const size_t end = std::min(source.find_first_of(blank, begin), source.size());
                    parts.push_back({source.substr(begin, end - begin)});
                    begin = source.find_first_not_of(blank, end);
                }
                return arrayOf(parts);
            }
            const std::string& separator = text(arguments[1], location);
            if (separator.empty()) return toArray(arguments, location);
            size_t begin = 0;
            for (size_t end = source.find(separator); end != std::string::npos; end = source.find(separator, begin)) {
                parts.push_back({source.substr(begin, end - begin)});
                begin = end + separator.size();
            }
            parts.push_back({source.substr(begin)});
            return arrayOf(parts);
        }

        Value join(Arguments& arguments, Location location) {
            const std::string separator = arguments.size() > 1 ? text(arguments[1], location) : "";
            std::string result;
            bool first = true;
            for (const Value& item : itemsOf(arguments[0], location)) {
                if (!first) result += separator;
                first = false;
                result += toText(item, location);
            }
            return {std::move(result)};
        }

        Value replace(Arguments& arguments, Location location) {
            const std::string& source = text(arguments[0], location);
            const std::string& from = text(arguments[1], location);
            const std::string& to = text(arguments[2], location);
            if (from.empty()) throw Error(location, "要替换的内容不能为空");
            std::string result;
            size_t begin = 0;
            for (size_t end = source.find(from); end != std::string::npos; end = source.find(from, begin)) {
                result.append(source, begin, end - begin);
                result += to;
                begin = end + from.size();
            }
            return {result.append(source, begin, std::string::npos)};
        }

        Value repeat(Arguments& arguments, Location location) {
            const long long count = integer(arguments[1], location);
            if (count < 0) throw Error(location, "重复的次数不能是负数");
            const std::string& source = text(arguments[0], location);
            if (!source.empty() && static_cast<unsigned long long>(count) > maxItems / source.size()) throw Error(location, "字符串过长");
            std::string result;
            for (long long i = 0; !source.empty() && i < count; ++i) result += source;
            return {std::move(result)};
        }

        // 所在的下标，字符串按字符计算；没有时为 none
        Value find(Arguments& arguments, Location location) {
            if (auto* source = std::get_if<std::string>(&arguments[0].data)) {
                const size_t position = source->find(text(arguments[1], location));
                if (position == std::string::npos) return {None{}};
                return {static_cast<long long>(characters(source->substr(0, position)).size())};
            }
            long long index = arguments[0].array() ? arguments[0].array()->first : 0;
            for (const Value& item : itemsOf(arguments[0], location)) {
                if (equal(item, arguments[1], location)) return {index};
                ++index;
            }
            return {None{}};
        }

        // 对象中是否有这个键，其余为是否含有这一项
        Value has(Arguments& arguments, Location location) {
            if (Object* object = arguments[0].object()) return boolean(object->findKey(toText(arguments[1], location)));
            if (Set* set = arguments[0].set()) return boolean(set->has(arguments[1], location));
            return boolean(!find(arguments, location).isNone());
        }

        // 从 from 到 to-1，超出的部分忽略；省略 to 时到末尾
        Value slice(Arguments& arguments, Location location) {
            const auto* source = std::get_if<std::string>(&arguments[0].data);
            std::vector<Value> items;
            if (source) {
                for (std::string& character : characters(*source)) items.push_back({std::move(character)});
            } else {
                items = itemsOf(arguments[0], location);
            }
            const long long first = arguments[0].array() ? arguments[0].array()->first : 0;
            const long long last = first + static_cast<long long>(items.size());
            const long long from = std::clamp(integer(arguments[1], location), first, last);
            const long long to = arguments.size() > 2 ? std::clamp(integer(arguments[2], location), from, last) : last;
            const std::vector<Value> part(items.begin() + (from - first), items.begin() + (to - first));
            if (!source) return arrayOf(part);
            std::string result;
            for (const Value& item : part) result += std::get<std::string>(item.data);
            return {std::move(result)};
        }

        Value sort(Arguments& arguments, Location location) {
            std::vector<Value> items = itemsOf(arguments[0], location);
            // 先确认各项可以互相比较
            for (const Value& item : items) less(items[0], item, location);
            std::stable_sort(items.begin(), items.end(), [&](const Value& l, const Value& r) { return less(l, r, location); });
            return arrayOf(items);
        }

        Value reverse(Arguments& arguments, Location location) {
            if (auto* source = std::get_if<std::string>(&arguments[0].data)) {
                std::vector<std::string> parts = characters(*source);
                std::string result;
                for (auto it = parts.rbegin(); it != parts.rend(); ++it) result += *it;
                return {std::move(result)};
            }
            std::vector<Value> items = itemsOf(arguments[0], location);
            std::reverse(items.begin(), items.end());
            return arrayOf(items);
        }

        template <bool key>
        Value members(Arguments& arguments, Location location) {
            Object* object = arguments[0].object();
            if (!object) reject("对象", arguments[0], location);
            std::vector<Value> items;
            for (const Member& member : object->members) items.push_back((key ? member.key : member.value)->value);
            return arrayOf(items);
        }

        // range(n) 为 0 到 n-1，range(a,b) 从 a 到 b，不含 b，与 while 的范围相同
        Value range(Arguments& arguments, Location location) {
            long long i = arguments.size() == 1 ? 0 : integer(arguments[0], location);
            const long long stop = integer(arguments.back(), location);
            const unsigned long long size = i < stop ? static_cast<unsigned long long>(stop) - static_cast<unsigned long long>(i)
                                                     : static_cast<unsigned long long>(i) - static_cast<unsigned long long>(stop);
            if (size > maxItems) throw Error(location, "数组过大");
            auto array = std::make_shared<Array>();
            for (const long long step = i < stop ? 1 : -1; i != stop; i += step) array->items.push_back(makeCell({i}));
            return {std::move(array)};
        }

        // ---- JSON ----

        class JsonReader {
          public:
            JsonReader(const std::string& source, Location location) : source(source), location(location) {}

            Value run() {
                Value value = read(0);
                skip();
                if (position != source.size()) fail();
                return value;
            }

          private:
            const std::string& source;
            Location location;
            size_t position = 0;

            [[noreturn]] void fail() const { throw Error(location, "第 " + std::to_string(position + 1) + " 个字节不符合 JSON 的格式"); }

            void skip() { position = std::min(source.find_first_not_of(" \t\r\n", position), source.size()); }

            bool accept(char symbol) {
                skip();
                if (position == source.size() || source[position] != symbol) return false;
                ++position;
                return true;
            }

            void expect(char symbol) {
                if (!accept(symbol)) fail();
            }

            Value read(int depth) {
                if (depth > maxDepth) throw Error(location, "JSON 嵌套过深");
                if (accept('{')) return readObject(depth);
                if (accept('[')) {
                    std::vector<Value> items;
                    if (accept(']')) return arrayOf(items);
                    do {
                        items.push_back(read(depth + 1));
                    } while (accept(','));
                    expect(']');
                    return arrayOf(items);
                }
                if (accept('"')) return {readString()};
                for (const auto& [word, value] : {std::pair<std::string, Value>{"true", {true}}, {"false", {false}}, {"null", {nullptr}}}) {
                    if (source.compare(position, word.size(), word) != 0) continue;
                    position += word.size();
                    return value;
                }
                const size_t end = std::min(source.find_first_not_of("+-.0123456789eE", position), source.size());
                Value result;
                if (!parseNumber(source.substr(position, end - position), result)) fail();
                position = end;
                return result;
            }

            // 重复的键以最后一次为准
            Value readObject(int depth) {
                auto object = std::make_shared<Object>();
                std::unordered_map<std::string, size_t> index;
                if (accept('}')) return {std::move(object)};
                do {
                    expect('"');
                    std::string key = readString();
                    expect(':');
                    Value value = read(depth + 1);
                    auto [it, inserted] = index.emplace(key, object->members.size());
                    if (inserted) {
                        object->add({makeCell({std::move(key)}), "", makeCell(std::move(value))});
                    } else {
                        object->members[it->second].value->value = std::move(value);
                    }
                } while (accept(','));
                expect('}');
                return {std::move(object)};
            }

            unsigned long readHex() {
                unsigned long code = 0;
                const char* begin = source.data() + position;
                const char* end = source.data() + std::min(position + 4, source.size());
                auto parsed = std::from_chars(begin, end, code, 16);
                if (parsed.ec != std::errc{} || parsed.ptr != begin + 4) fail();
                position += 4;
                return code;
            }

            // 开头的引号已读过
            std::string readString() {
                static const std::map<char, char> escapes = {{'n', '\n'}, {'t', '\t'}, {'r', '\r'}, {'b', '\b'},
                                                             {'f', '\f'}, {'"', '"'},  {'\\', '\\'}, {'/', '/'}};
                std::string result;
                while (true) {
                    if (position == source.size()) fail();
                    const char c = source[position++];
                    if (c == '"') return result;
                    if (c != '\\') {
                        result += c;
                        continue;
                    }
                    if (position == source.size()) fail();
                    const char escaped = source[position++];
                    if (escaped != 'u') {
                        auto it = escapes.find(escaped);
                        if (it == escapes.end()) fail();
                        result += it->second;
                        continue;
                    }
                    unsigned long code = readHex();
                    if (code >= 0xD800 && code < 0xE000) {  // 用一对编码表示一个字符
                        if (code >= 0xDC00 || source.compare(position, 2, "\\u") != 0) fail();
                        position += 2;
                        const unsigned long low = readHex();
                        if (low < 0xDC00 || low >= 0xE000) fail();
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    }
                    result += encode(code);
                }
            }
        };

        Value parseJson(Arguments& arguments, Location location) { return JsonReader(text(arguments[0], location), location).run(); }

        // ---- 输入输出 ----

        // 读取一行，没有更多输入时为 none
        Value input(Arguments& arguments, Location location) {
            if (!arguments.empty()) std::cout << toText(arguments[0], location) << std::flush;
            std::string line;
            if (!std::getline(std::cin, line)) return {None{}};
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return {std::move(line)};
        }

        Value readFile(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            std::ifstream file(path, std::ios::binary);
            std::string content;
            if (file) content.assign(std::istreambuf_iterator<char>(file), {});
            if (!file) throw Error(location, "无法读取文件 '" + path + "'");
            return {std::move(content)};
        }

        template <bool append>
        Value writeFile(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            std::ofstream file(path, append ? std::ios::binary | std::ios::app : std::ios::binary);
            file << toText(arguments[1], location);
            file.close();
            if (!file) throw Error(location, "无法写入文件 '" + path + "'");
            return {None{}};
        }

        Value now(Arguments&, Location) {
            return {std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count()};
        }

        const LibraryFunction functions[] = {
            {"abs", 1, 1, true, absolute},
            {"floor", 1, 1, true, toInteger<std::floor>},
            {"ceil", 1, 1, true, toInteger<std::ceil>},
            {"round", 1, 2, true, roundTo},
            {"sqrt", 1, 1, true, apply<std::sqrt>},
            {"exp", 1, 1, true, apply<std::exp>},
            {"ln", 1, 1, true, apply<std::log>},
            {"sin", 1, 1, true, apply<std::sin>},
            {"cos", 1, 1, true, apply<std::cos>},
            {"tan", 1, 1, true, apply<std::tan>},
            {"asin", 1, 1, true, apply<std::asin>},
            {"acos", 1, 1, true, apply<std::acos>},
            {"atan", 1, 2, true, arcTangent},
            {"pi", 0, 0, true, [](Arguments&, Location) { return Value{pi}; }},
            {"gcd", 2, 2, true, greatestDivisor},
            {"max", 1, 100, false, extreme<true>},
            {"min", 1, 100, false, extreme<false>},
            {"sum", 1, 1, false, sum},
            {"random", 0, 2, true, random},
            {"seed", 1, 1, true, seed},

            {"int", 1, 1, true, toInt},
            {"float", 1, 1, true, toFloat},
            {"str", 1, 1, true, toString},
            {"type", 1, 1, true, typeOf},
            {"array", 1, 1, false, toArray},
            {"set", 1, 1, false, toSet},
            {"chr", 1, 1, true, fromCode},
            {"ord", 1, 1, true, toCode},
            {"parse", 1, 1, true, parseJson},

            {"len", 1, 1, true, length},
            {"upper", 1, 1, true, changeCase<'a', 'z'>},
            {"lower", 1, 1, true, changeCase<'A', 'Z'>},
            {"trim", 1, 1, true, trim},
            {"split", 1, 2, true, split},
            {"join", 1, 2, true, join},
            {"replace", 3, 3, true, replace},
            {"repeat", 2, 2, true, repeat},
            {"find", 2, 2, true, find},
            {"has", 2, 2, true, has},
            {"slice", 2, 3, false, slice},
            {"sort", 1, 1, false, sort},
            {"reverse", 1, 1, false, reverse},
            {"keys", 1, 1, false, members<true>},
            {"values", 1, 1, false, members<false>},
            {"range", 1, 2, true, range},

            {"input", 0, 1, true, input},
            {"read", 1, 1, true, readFile},
            {"write", 2, 2, true, writeFile<false>},
            {"append", 2, 2, true, writeFile<true>},
            {"time", 0, 0, true, now},
        };

    }  // namespace

    const LibraryFunction* findLibrary(const std::string& name) {
        for (const LibraryFunction& function : functions) {
            if (name == function.name) return &function;
        }
        return nullptr;
    }

}  // namespace rp
