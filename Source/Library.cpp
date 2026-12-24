#include "Library.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>

#include "Runtime.h"

namespace rp {

    namespace {

        using Arguments = std::vector<Value>;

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

        // ---- 数学 ----

        template <double (*function)(double)>
        Value apply(Arguments& arguments, Location location) {
            return real(function(number(arguments[0], location)), location);
        }

        Value arcTangent(Arguments& arguments, Location location) {
            const double y = number(arguments[0], location);
            return {arguments.size() == 1 ? std::atan(y) : std::atan2(y, number(arguments[1], location))};
        }

        std::mt19937_64& generator() {
            static std::mt19937_64 engine{std::random_device{}()};
            return engine;
        }

        Value seed(Arguments& arguments, Location location) {
            generator().seed(static_cast<unsigned long long>(integer(arguments[0], location)));
            return {None{}};
        }

        // [0,1) 的浮点数
        Value random(Arguments&, Location) { return {static_cast<double>(generator()() >> 11) / 9007199254740992.0}; }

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
            if (Array* array = arguments[0].array()) {  // 已是副本
                array->first = 0;
                return arguments[0];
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
        template <bool key>
        Value members(Arguments& arguments, Location location) {
            Object* object = arguments[0].object();
            if (!object) reject("对象", arguments[0], location);
            std::vector<Value> items;
            for (const Member& member : object->members) items.push_back((key ? member.key : member.value)->value);
            return arrayOf(items);
        }

        // 第一项的下标，用负数下标补上过元素时小于 0
        Value lowest(Arguments& arguments, Location location) {
            if (Array* array = arguments[0].array()) return {array->first};
            reject("数组", arguments[0], location);
        }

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

        [[noreturn]] Value fail(Arguments& arguments, Location location) { throw Error(location, toText(arguments[0], location)); }

        const LibraryFunction functions[] = {
            {"sqrt", 1, 1, true, apply<std::sqrt>},
            {"exp", 1, 1, true, apply<std::exp>},
            {"ln", 1, 1, true, apply<std::log>},
            {"sin", 1, 1, true, apply<std::sin>},
            {"cos", 1, 1, true, apply<std::cos>},
            {"tan", 1, 1, true, apply<std::tan>},
            {"asin", 1, 1, true, apply<std::asin>},
            {"acos", 1, 1, true, apply<std::acos>},
            {"atan", 1, 2, true, arcTangent},
            {"random", 0, 0, true, random},
            {"seed", 1, 1, true, seed},

            {"int", 1, 1, true, toInt},
            {"float", 1, 1, true, toFloat},
            {"str", 1, 1, true, toString},
            {"type", 1, 1, true, typeOf},
            {"array", 1, 1, false, toArray},
            {"set", 1, 1, false, toSet},
            {"chr", 1, 1, true, fromCode},
            {"ord", 1, 1, true, toCode},

            {"len", 1, 1, true, length},
            {"low", 1, 1, true, lowest},
            {"keys", 1, 1, false, members<true>},
            {"values", 1, 1, false, members<false>},

            {"input", 0, 1, true, input},
            {"read", 1, 1, true, readFile},
            {"write", 2, 2, true, writeFile<false>},
            {"append", 2, 2, true, writeFile<true>},
            {"time", 0, 0, true, now},
            {"error", 1, 1, true, fail},
        };

    }  // namespace

    const LibraryFunction* findLibrary(const std::string& name) {
        for (const LibraryFunction& function : functions) {
            if (name == function.name) return &function;
        }
        return nullptr;
    }

}  // namespace rp
