#include "Library.h"

#include "Cpp.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string_view>
#include <system_error>

#include "Network.h"
#include "Pixels.h"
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

        Bytes& bytes(const Value& value, Location location) {
            if (Bytes* bytes = value.bytes()) return *bytes;
            reject("字节", value, location);
        }

        // 字节，或字符串的 UTF-8 编码
        std::string_view content(const Value& value, Location location) {
            if (Bytes* bytes = value.bytes()) return bytes->view();
            if (auto* text = std::get_if<std::string>(&value.data)) return *text;
            reject("字节或字符串", value, location);
        }

        Value bytesOf(std::string content) { return {std::make_shared<Bytes>(std::move(content))}; }

        // arguments[i] 是位置，没有时为 missing；限制在 0 到 size 之间
        size_t position(const Arguments& arguments, size_t i, size_t missing, size_t size, Location location) {
            if (i >= arguments.size()) return missing;
            return static_cast<size_t>(std::clamp(integer(arguments[i], location), 0LL, static_cast<long long>(size)));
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

        // 不是数字的文字得到 none
        Value parsed(Arguments& arguments, Location location) {
            Value result;
            if (auto* source = std::get_if<std::string>(&arguments[0].data)) return parseNumber(trimmed(*source), result) ? result : Value{None{}};
            return toNumber(arguments[0], location);
        }

        Value toInt(Arguments& arguments, Location location) {
            const Value value = toNumber(arguments[0], location);
            if (auto* fraction = std::get_if<double>(&value.data)) return truncated(std::trunc(*fraction), location);
            return value;
        }

        Value toFloat(Arguments& arguments, Location location) { return {number(toNumber(arguments[0], location), location)}; }

        // 字节按 UTF-8 解码
        Value toString(Arguments& arguments, Location location) {
            Bytes* source = arguments[0].bytes();
            if (!source) return {toText(arguments[0], location)};
            if (!isUtf8(source->view())) throw Error(location, "这些字节不是 UTF-8 编码的文本");
            return {std::string(source->view())};
        }

        // 字符串编码为 UTF-8；整数是个数，内容都是 0；其他的每一项是一个字节
        Value toBytes(Arguments& arguments, Location location) {
            const Value& value = arguments[0];
            if (auto* count = std::get_if<long long>(&value.data)) {
                if (*count < 0) throw Error(location, "字节的个数不能是负数");
                if (*count > (sizeof(size_t) > 4 ? 1LL << 32 : 1LL << 30)) throw Error(location, "字节过多");
                return bytesOf(std::string(static_cast<size_t>(*count), '\0'));
            }
            if (!isSequence(value)) return bytesOf(std::string(content(value, location)));
            std::string result;
            for (const Value& item : itemsOf(value, location)) {
                const long long byte = integer(item, location);
                if (byte < 0 || byte > 255) throw Error(location, "字节应为 0 到 255 的整数，不能是 " + std::to_string(byte));
                result += static_cast<char>(byte);
            }
            return bytesOf(std::move(result));
        }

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
            if (Bytes* source = arguments[0].bytes()) {
                std::vector<Value> items;
                for (const char byte : source->view()) items.push_back({static_cast<long long>(static_cast<unsigned char>(byte))});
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
                size = static_cast<size_t>(std::count_if(source->begin(), source->end(), [](char c) { return (c & 0xC0) != 0x80; }));
            } else if (value.bytes()) {
                size = value.bytes()->size();
            } else if (value.object()) {
                size = value.object()->members.size();
            } else if (isSequence(value)) {
                size = value.array() ? value.array()->items.size() : value.tuple() ? value.tuple()->items.size() : value.set()->items.size();
            } else {
                reject("字符串、字节、数组、对象、元组或集合", value, location);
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

        Value hasKey(Arguments& arguments, Location location) {
            Object* object = arguments[0].object();
            if (!object) reject("对象", arguments[0], location);
            return {static_cast<long long>(object->findKey(text(arguments[1], location)) != nullptr)};
        }

        // 第一项的下标，用负数下标补上过元素时小于 0
        Value lowest(Arguments& arguments, Location location) {
            if (Array* array = arguments[0].array()) return {array->first};
            if (Bytes* source = arguments[0].bytes()) return {source->first};
            reject("数组或字节", arguments[0], location);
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

        [[noreturn]] void failFile(const char* action, const std::string& path, const std::string& reason, Location location) {
            throw Error(location, std::string("无法") + action + " '" + path + "'" + (reason.empty() ? "" : "：" + reason));
        }

        void splice(Bytes& target, size_t position, size_t count, std::string_view content, Location location) {
            try {
                target.splice(position, count, content);
            } catch (const std::runtime_error& error) {
                throw Error(location, std::string("无法写入映射的文件：") + error.what());
            }
        }

        // 读取从 begin 开始的最多 count 个字节，文件不够长时只有实际的内容
        std::string contentOf(const std::string& path, long long begin, long long count, Location location) {
            std::error_code error;
            if (std::filesystem::is_directory(path, error)) failFile("读取文件", path, "这是一个目录", location);
            std::ifstream file(path, std::ios::binary);
            std::string content;
            if (file && begin > 0) {
                const auto size = std::filesystem::file_size(path, error);
                if (!error && static_cast<unsigned long long>(begin) >= size) return content;
                file.seekg(begin);
            }
            if (file && count < 0) {
                content.assign(std::istreambuf_iterator<char>(file), {});
            } else if (file) {
                constexpr long long block = 1 << 20;  // count 可能远大于文件
                for (long long left = count; left > 0;) {
                    const long long size = std::min(left, block);
                    const size_t old = content.size();
                    content.resize(old + static_cast<size_t>(size));
                    file.read(content.data() + old, size);
                    content.resize(old + static_cast<size_t>(file.gcount()));
                    if (file.gcount() < size) break;
                    left -= size;
                }
                if (file.eof()) file.clear();
            }
            if (!file) failFile("读取文件", path, "", location);
            return content;
        }

        Value readFile(Arguments& arguments, Location location) { return {contentOf(text(arguments[0], location), 0, -1, location)}; }

        // readbytes(path,begin,count)
        Value readBytes(Arguments& arguments, Location location) {
            const long long begin = arguments.size() > 1 ? integer(arguments[1], location) : 0;
            const long long count = arguments.size() > 2 ? integer(arguments[2], location) : -1;
            if (begin < 0 || (arguments.size() > 2 && count < 0)) throw Error(location, "读取的位置和个数不能是负数");
            return bytesOf(contentOf(text(arguments[0], location), begin, count, location));
        }

        template <bool append>
        Value writeFile(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            const std::string content = arguments[1].bytes() ? std::string(arguments[1].bytes()->view()) : toText(arguments[1], location);
            // 正在映射的文件要经过映射来修改，否则映射的长度与文件不符
            if (const auto mapped = Bytes::mapped(path)) {
                splice(*mapped, append ? mapped->size() : 0, append ? 0 : mapped->size(), content, location);
                return {None{}};
            }
            std::ofstream file(path, append ? std::ios::binary | std::ios::app : std::ios::binary);
            file << content;
            file.close();
            if (!file) failFile("写入文件", path, "", location);
            return {None{}};
        }

        // ---- 文件系统 ----

        void check(const std::error_code& error, const char* action, const std::string& path, Location location) {
            if (error) failFile(action, path, std::strerror(error.default_error_condition().value()), location);
        }

        // 不存在时为 none
        Value status(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            std::error_code error;
            const auto type = std::filesystem::status(path, error).type();
            if (type == std::filesystem::file_type::not_found) return {None{}};
            check(error, "查看", path, location);
            const bool regular = type == std::filesystem::file_type::regular;
            const auto time = std::chrono::file_clock::to_sys(std::filesystem::last_write_time(path, error)).time_since_epoch();
            auto result = std::make_shared<Object>();
            auto add = [&](const char* name, Value value) { result->add({makeCell({std::string(name)}), "", makeCell(std::move(value))}); };
            add("type", {std::string(regular ? "文件" : type == std::filesystem::file_type::directory ? "目录" : "其他")});
            add("size", {regular ? static_cast<long long>(std::filesystem::file_size(path, error)) : 0LL});
            add("time", {std::chrono::duration<double>(time).count()});
            return {std::move(result)};
        }

        // 目录中的各个名字，按编码的次序
        Value names(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            std::error_code error;
            std::vector<std::string> result;
            std::filesystem::directory_iterator it(path, error);
            for (; !error && it != std::filesystem::directory_iterator(); it.increment(error)) result.push_back(it->path().filename().string());
            check(error, "列出目录", path, location);
            std::sort(result.begin(), result.end());
            std::vector<Value> items;
            for (std::string& name : result) items.push_back({std::move(name)});
            return arrayOf(items);
        }

        // 目录须是空的
        Value removeFile(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            std::error_code error;
            const bool removed = std::filesystem::remove(path, error);
            check(error, "删除", path, location);
            if (!removed) failFile("删除", path, "不存在", location);
            return {None{}};
        }

        Value moveFile(Arguments& arguments, Location location) {
            std::error_code error;
            std::filesystem::rename(text(arguments[0], location), text(arguments[1], location), error);
            check(error, "移动", text(arguments[0], location), location);
            return {None{}};
        }

        // 连同各级上层目录，已存在时没有效果
        Value makeDirectory(Arguments& arguments, Location location) {
            std::error_code error;
            std::filesystem::create_directories(text(arguments[0], location), error);
            check(error, "建立目录", text(arguments[0], location), location);
            return {None{}};
        }

        // ---- 字节 ----

        Value sliceBytes(Arguments& arguments, Location location) {
            const std::string_view source = bytes(arguments[0], location).view();
            const size_t begin = position(arguments, 1, 0, source.size(), location);
            const size_t end = std::max(begin, position(arguments, 2, source.size(), source.size(), location));
            return bytesOf(std::string(source.substr(begin, end - begin)));
        }

        // 在 arguments[2] 到 arguments[3] 之间查找，没有时为 none
        Value findBytes(Arguments& arguments, Location location) {
            const std::string_view source = bytes(arguments[0], location).view();
            const size_t begin = position(arguments, 2, 0, source.size(), location);
            const size_t end = std::max(begin, position(arguments, 3, source.size(), source.size(), location));
            const size_t found = source.substr(0, end).find(content(arguments[1], location), begin);
            return found == std::string_view::npos ? Value{None{}} : Value{static_cast<long long>(found)};
        }

        // 直接修改 arguments[0]，把从 arguments[1] 开始的 arguments[2] 个字节换成 arguments[3]
        Value spliceBytes(Arguments& arguments, Location location) {
            Bytes& target = bytes(arguments[0], location);
            const size_t begin = position(arguments, 1, 0, target.size(), location);
            splice(target, begin, position(arguments, 2, 0, target.size() - begin, location), content(arguments[3], location), location);
            return {None{}};
        }

        // crc32(x,begin,end,seed)，seed 是前面内容的结果，由此可以分段计算
        Value checksum(Arguments& arguments, Location location) {
            const std::string_view source = content(arguments[0], location);
            const size_t begin = position(arguments, 1, 0, source.size(), location);
            const size_t end = std::max(begin, position(arguments, 2, source.size(), source.size(), location));
            const auto seed = arguments.size() > 3 ? static_cast<std::uint32_t>(integer(arguments[3], location)) : 0U;
            return {static_cast<long long>(crc32(source.substr(begin, end - begin), seed))};
        }

        Value compress(Arguments& arguments, Location location) { return bytesOf(deflate(content(arguments[0], location))); }

        Value decompress(Arguments& arguments, Location location) {
            auto result = inflate(bytes(arguments[0], location).view());
            if (!result) throw Error(location, "压缩的内容已损坏");
            return bytesOf(std::move(*result));
        }

        Value mapFile(Arguments& arguments, Location location) {
            const std::string& path = text(arguments[0], location);
            auto result = Bytes::map(path);
            if (!result) failFile("映射文件", path, std::strerror(errno), location);
            return {std::move(result)};
        }

        Value identity(Arguments& arguments, Location location) { return {fileIdentity(text(arguments[0], location))}; }

        // ---- 活动对象 ----

        // _watch(x,f,id)：此后 x 每次改变，都调用 f.call(x,id,键名)
        Value watch(Arguments& arguments, Location location) {
            Object* object = arguments[0].object();
            auto* function = std::get_if<Meta>(&arguments[1].data);
            if (!object) reject("对象", arguments[0], location);
            if (!function) reject("函数的 meta", arguments[1], location);
            object->watch = std::make_unique<Watch>(Watch{*function, arguments[2]});
            return {None{}};
        }

        // [f,id]，不是活动对象时为 none
        Value watched(Arguments& arguments, Location) {
            Object* object = arguments[0].object();
            if (!object || !object->watch) return {None{}};
            return arrayOf({{object->watch->function}, object->watch->id});
        }

        // _try(f,[参数,...],has)：执行 f，has 不为 0 时取它的结果。得到 [结果]；出错时是 [none,错误信息,行]，程序继续执行
        Value tryCall(Arguments& arguments, Location location) {
            const bool callable = std::holds_alternative<Meta>(arguments[0].data) || std::holds_alternative<std::shared_ptr<const Native>>(arguments[0].data);
            if (!callable) reject("函数的 meta", arguments[0], location);
            std::vector<Value> values;
            if (!arguments[1].array()) reject("数组", arguments[1], location);
            for (const Ref& item : arguments[1].array()->items) values.push_back(item->value);
            const Runtime::Outcome outcome = Runtime::current->attempt(arguments[0], values, integer(arguments[2], location) != 0, location);
            if (!outcome.failure) return arrayOf({outcome.value});
            std::cout.flush();
            return arrayOf({{None{}}, {std::string(outcome.failure->what())}, {static_cast<long long>(outcome.failure->location.line)}});
        }

        // C++ 代码在第几个字符处遇到没有配对的 }，没有时为 none
        Value cppEnd(Arguments& arguments, Location location) {
            const std::string source = text(arguments[0], location);
            const size_t end = findCppEnd(source, 0);
            if (end == std::string::npos) return {None{}};
            return {static_cast<long long>(std::count_if(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(end), [](char c) { return (c & 0xC0) != 0x80; }))};
        }

        // 字节变成字符串，不是 UTF-8 的部分成为 �，用于从网络来的内容
        Value decode(Arguments& arguments, Location location) {
            const std::string_view source = bytes(arguments[0], location).view();
            if (isUtf8(source)) return {std::string(source)};
            std::string result;
            for (size_t i = 0; i < source.size();) {
                size_t size = 1;
                while (size <= 4 && !isUtf8(source.substr(i, size))) ++size;
                if (size > 4 || i + size > source.size()) {
                    result += "\xEF\xBF\xBD";
                    ++i;
                } else {
                    result += source.substr(i, size);
                    i += size;
                }
            }
            return {std::move(result)};
        }

        // ---- 网络 ----

        int portOf(const Value& value, Location location) {
            const long long port = integer(value, location);
            if (port < 0 || port > 65535) throw Error(location, "端口应为 0 到 65535 的整数，不能是 " + std::to_string(port));
            return static_cast<int>(port);
        }

        // [编号,对方的地址,端口]，失败时为说明原因的字符串
        Value opened(network::Opened result) {
            if (!result.error.empty()) return {std::move(result.error)};
            return arrayOf({{result.id}, {std::move(result.peer)}, {static_cast<long long>(result.port)}});
        }

        // _dial(host,port,secure,timeout)
        Value dial(Arguments& arguments, Location location) {
            return opened(network::dial(text(arguments[0], location), portOf(arguments[1], location), integer(arguments[2], location) != 0,
                                        number(arguments[3], location)));
        }

        Value listenAt(Arguments& arguments, Location location) {
            return opened(network::listen(text(arguments[0], location), portOf(arguments[1], location)));
        }

        // _accept(id,timeout)，没有连接时为 none
        Value acceptFrom(Arguments& arguments, Location location) {
            auto result = network::accept(integer(arguments[0], location), number(arguments[1], location));
            return result.id == 0 ? Value{None{}} : opened(std::move(result));
        }

        // _receive(id,most,timeout)：已断开时为 none，超时为 0
        Value receive(Arguments& arguments, Location location) {
            const long long most = integer(arguments[1], location);
            std::string data;
            const auto status = network::receive(integer(arguments[0], location), static_cast<size_t>(std::clamp(most, 1LL, 1LL << 20)),
                                                 number(arguments[2], location), data);
            if (status == network::Status::Closed) return {None{}};
            return status == network::Status::Timeout ? Value{0LL} : bytesOf(std::move(data));
        }

        Value unread(Arguments& arguments, Location location) {
            network::unread(integer(arguments[0], location), content(arguments[1], location));
            return {None{}};
        }

        // _send(id,x,timeout)，是否成功
        Value send(Arguments& arguments, Location location) {
            return {static_cast<long long>(network::send(integer(arguments[0], location), content(arguments[1], location), number(arguments[2], location)))};
        }

        // _wait(ids,timeout)，其中可以读取的
        Value waitFor(Arguments& arguments, Location location) {
            std::vector<long long> ids;
            if (!arguments[0].array()) reject("数组", arguments[0], location);
            for (const Ref& item : arguments[0].array()->items) ids.push_back(integer(item->value, location));
            std::vector<Value> ready;
            std::cout.flush();
            for (long long id : network::wait(ids, number(arguments[1], location))) ready.push_back({id});
            return arrayOf(ready);
        }

        Value closeConnection(Arguments& arguments, Location location) {
            network::close(integer(arguments[0], location));
            return {None{}};
        }

        Value browse(Arguments& arguments, Location location) {
            network::browse(text(arguments[0], location));
            return {None{}};
        }

        // ---- 像素 ----

        std::vector<double> numbers(const Value& value, size_t count, Location location) {
            const Array* array = value.array();
            if (!array || array->items.size() != count) throw Error(location, "应为 " + std::to_string(count) + " 个数字的数组");
            std::vector<double> result;
            for (const Ref& item : array->items) result.push_back(number(item->value, location));
            return result;
        }

        // 宽、高和它们的像素数，不能过大
        std::pair<long long, long long> sizeOf(const Value& width, const Value& height, Location location) {
            const long long w = integer(width, location);
            const long long h = integer(height, location);
            if (w < 1 || h < 1) throw Error(location, "图像的宽和高应为正整数");
            if (w > 100000000 / h) throw Error(location, "图像过大");
            return {w, h};
        }

        std::string_view pixelsOf(const Value& value, std::pair<long long, long long> size, Location location) {
            const std::string_view source = bytes(value, location).view();
            if (source.size() != static_cast<size_t>(4 * size.first * size.second)) throw Error(location, "像素的个数与图像的大小不符");
            return source;
        }

        // _cover(mask,begin,end,weight)
        Value cover(Arguments& arguments, Location location) {
            Bytes& mask = bytes(arguments[0], location);
            pixels::cover(mask.data(), mask.size(), number(arguments[1], location), number(arguments[2], location),
                          static_cast<int>(std::clamp(integer(arguments[3], location), 0LL, 255LL)));
            return {None{}};
        }

        // _ink(pixels,position,mask,[r,g,b,a])，position 是第几个像素
        Value ink(Arguments& arguments, Location location) {
            Bytes& target = bytes(arguments[0], location);
            const long long start = integer(arguments[1], location);
            const std::string_view mask = bytes(arguments[2], location).view();
            if (start < 0 || static_cast<size_t>(start) + mask.size() > target.size() / 4) throw Error(location, "超出了图像的范围");
            pixels::Color color{};
            const std::vector<double> parts = numbers(arguments[3], 4, location);
            for (size_t i = 0; i < 4; ++i) color[i] = static_cast<unsigned char>(std::clamp(parts[i], 0.0, 255.0));
            pixels::ink(target.data() + 4 * start, mask, color);
            return {None{}};
        }

        // _blit(pixels,w,h,source,sw,sh,x,y)
        Value blit(Arguments& arguments, Location location) {
            const auto size = sizeOf(arguments[1], arguments[2], location);
            const auto sourceSize = sizeOf(arguments[4], arguments[5], location);
            pixelsOf(arguments[0], size, location);
            const std::string source(pixelsOf(arguments[3], sourceSize, location));  // 可能就是自己
            pixels::blit(bytes(arguments[0], location).data(), size.first, size.second, source, sourceSize.first, sourceSize.second,
                         integer(arguments[6], location), integer(arguments[7], location));
            return {None{}};
        }

        // _warp(source,w,h,nw,nh,[a,b,c,d,e,f])
        Value warp(Arguments& arguments, Location location) {
            const auto size = sizeOf(arguments[1], arguments[2], location);
            const auto newSize = sizeOf(arguments[3], arguments[4], location);
            std::array<double, 6> map{};
            const std::vector<double> parts = numbers(arguments[5], 6, location);
            std::copy(parts.begin(), parts.end(), map.begin());
            return bytesOf(pixels::warp(pixelsOf(arguments[0], size, location), size.first, size.second, newSize.first, newSize.second, map));
        }

        Value mix(Arguments& arguments, Location location) {
            std::array<double, 20> matrix{};
            const std::vector<double> parts = numbers(arguments[1], 20, location);
            std::copy(parts.begin(), parts.end(), matrix.begin());
            return bytesOf(pixels::mix(bytes(arguments[0], location).view(), matrix));
        }

        // _convolve(source,w,h,kernel,n)
        Value convolve(Arguments& arguments, Location location) {
            const auto size = sizeOf(arguments[1], arguments[2], location);
            const long long side = integer(arguments[4], location);
            if (side < 1 || side > 1001) throw Error(location, "范围过大");
            const std::vector<double> kernel = numbers(arguments[3], static_cast<size_t>(side * side), location);
            return bytesOf(pixels::convolve(pixelsOf(arguments[0], size, location), size.first, size.second, kernel, side));
        }

        // _png(data,w,h,depth,type,palette,transparency)，数据不完整时为 none
        Value png(Arguments& arguments, Location location) {
            const auto size = sizeOf(arguments[1], arguments[2], location);
            auto result = pixels::decodePng(bytes(arguments[0], location).view(), static_cast<size_t>(size.first), static_cast<size_t>(size.second),
                                            static_cast<int>(integer(arguments[3], location)), static_cast<int>(integer(arguments[4], location)),
                                            bytes(arguments[5], location).view(), bytes(arguments[6], location).view());
            return result ? bytesOf(std::move(*result)) : Value{None{}};
        }

        Value adler(Arguments& arguments, Location location) {
            return {static_cast<long long>(pixels::adler32(content(arguments[0], location)))};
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
            {"number", 1, 1, true, parsed},
            {"str", 1, 1, true, toString},
            {"bytes", 1, 1, true, toBytes},
            {"type", 1, 1, true, typeOf},
            {"array", 1, 1, false, toArray},
            {"set", 1, 1, false, toSet},
            {"chr", 1, 1, true, fromCode},
            {"ord", 1, 1, true, toCode},

            {"len", 1, 1, true, length},
            {"low", 1, 1, true, lowest},
            {"_has", 2, 2, true, hasKey},
            {"keys", 1, 1, false, members<true>},
            {"values", 1, 1, false, members<false>},

            {"input", 0, 1, true, input},
            {"read", 1, 1, true, readFile},
            {"write", 2, 2, true, writeFile<false>},
            {"append", 2, 2, true, writeFile<true>},
            {"readbytes", 1, 3, true, readBytes},
            {"stat", 1, 1, true, status},
            {"files", 1, 1, true, names},
            {"delete", 1, 1, true, removeFile},
            {"move", 2, 2, true, moveFile},
            {"mkdir", 1, 1, true, makeDirectory},
            {"_map", 1, 1, true, mapFile},
            {"_identity", 1, 1, true, identity},

            {"_slice", 2, 3, true, sliceBytes},
            {"_find", 2, 4, true, findBytes},
            {"_splice", 4, 4, true, spliceBytes},
            {"crc32", 1, 4, true, checksum},
            {"deflate", 1, 1, true, compress},
            {"inflate", 1, 1, true, decompress},
            {"_watch", 3, 3, true, watch},
            {"_watched", 1, 1, true, watched},

            {"_try", 3, 3, false, tryCall},
            {"_cppend", 1, 1, true, cppEnd},
            {"_decode", 1, 1, true, decode},

            {"_dial", 4, 4, true, dial},
            {"_listen", 2, 2, true, listenAt},
            {"_accept", 2, 2, true, acceptFrom},
            {"_receive", 3, 3, true, receive},
            {"_unread", 2, 2, true, unread},
            {"_send", 3, 3, true, send},
            {"_wait", 2, 2, true, waitFor},
            {"_close", 1, 1, true, closeConnection},
            {"_browse", 1, 1, true, browse},

            {"_cover", 4, 4, true, cover},
            {"_ink", 4, 4, true, ink},
            {"_blit", 8, 8, true, blit},
            {"_warp", 6, 6, true, warp},
            {"_mix", 2, 2, true, mix},
            {"_convolve", 5, 5, true, convolve},
            {"_png", 7, 7, true, png},
            {"_adler", 1, 1, true, adler},

            {"time", 0, 0, true, now},
            {"error", 1, 1, true, fail},
        };

    }  // namespace

    bool isUtf8(std::string_view text) {
        auto byte = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
        for (size_t i = 0; i < text.size();) {
            const unsigned char lead = byte(i);
            const size_t size = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : lead >= 0xE0 && lead < 0xF0 ? 3 : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
            if (size == 0 || size > text.size() - i) return false;
            for (size_t k = 1; k < size; ++k) {
                if ((byte(i + k) & 0xC0) != 0x80) return false;
            }
            // 过长的写法、代理对、超出范围的编码
            if ((lead == 0xE0 && byte(i + 1) < 0xA0) || (lead == 0xED && byte(i + 1) > 0x9F) || (lead == 0xF0 && byte(i + 1) < 0x90) ||
                (lead == 0xF4 && byte(i + 1) > 0x8F)) {
                return false;
            }
            i += size;
        }
        return true;
    }

    const LibraryFunction* findLibrary(const std::string& name) {
        for (const LibraryFunction& function : functions) {
            if (name == function.name) return &function;
        }
        return nullptr;
    }

}  // namespace rp
