#include "Cpp.h"

// 值的格式：一个字节的类别，然后是内容。i 整数，d 浮点数，b 布尔值，s 字符串，y 字节，a 数组，t 元组，e 集合，o 对象，n null，u none。
// 参数：个数，然后每个参数一个字节（是不是变量）和值。结果：0、值（v 表示没有）、各个被改变的参数（1、次序、值）、0；出错时为 1 或 2 和信息
const char* const rp::cppBridge = R"bridge(
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rp_bridge {

    struct Failure {
        std::string message;
    };

    inline std::string describe(char kind) {
        switch (kind) {
            case 'i': return "整数";
            case 'd': return "浮点数";
            case 'b': return "布尔值";
            case 's': return "字符串";
            case 'y': return "字节";
            case 'a': return "数组";
            case 't': return "元组";
            case 'e': return "集合";
            case 'o': return "对象";
            case 'n': return "null";
        }
        return "none";
    }

    [[noreturn]] inline void reject(const std::string& expected, char kind) { throw Failure{"应为" + expected + "，不能是" + describe(kind)}; }

    struct Reader {
        const char* at;

        template <class T>
        T raw() {
            T value;
            std::memcpy(&value, at, sizeof value);
            at += sizeof value;
            return value;
        }
        std::string text() {
            const auto size = raw<std::uint64_t>();
            std::string value(at, size);
            at += size;
            return value;
        }
    };

    template <class T>
    void put(std::string& out, T value) {
        char bytes[sizeof value];
        std::memcpy(bytes, &value, sizeof value);
        out.append(bytes, sizeof value);
    }
    inline void putText(std::string& out, std::string_view text) {
        put<std::uint64_t>(out, text.size());
        out += text;
    }

    template <class T>
    concept Byte = std::is_same_v<T, unsigned char> || std::is_same_v<T, signed char> || std::is_same_v<T, std::byte>;
    template <class T>
    concept Map = requires { typename T::mapped_type; typename T::key_type; };
    template <class T>
    concept Set = !Map<T> && requires { typename T::key_type; typename T::value_type; };
    template <class T>
    concept List = !Set<T> && requires(T list, typename T::value_type item) { list.push_back(item); list.begin(); list.size(); };

    template <class T>
    inline constexpr bool unsupported = false;

    template <class T>
    struct Codec {
        static_assert(unsupported<T>, "rp 的值不能与这种 C++ 类型互相转换");
        static T read(Reader&);
        static void write(std::string&, const T&);
    };

    template <>
    struct Codec<bool> {
        static bool read(Reader& in) {
            const char kind = in.raw<char>();
            if (kind == 'b') return in.raw<char>() != 0;
            if (kind == 'i') return in.raw<std::int64_t>() != 0;
            if (kind == 'd') return in.raw<double>() != 0;
            reject("布尔值", kind);
        }
        static void write(std::string& out, bool value) {
            out += 'b';
            out += static_cast<char>(value);
        }
    };

    template <class T>
        requires std::is_integral_v<T>
    struct Codec<T> {
        static T read(Reader& in) {
            const char kind = in.raw<char>();
            std::int64_t value = 0;
            if (kind == 'i') {
                value = in.raw<std::int64_t>();
            } else if (kind == 'b') {
                value = in.raw<char>();
            } else if (kind == 'd') {
                const double real = in.raw<double>();
                if (!(real >= -9.2e18 && real <= 9.2e18) || real != std::floor(real)) throw Failure{"应为整数，不能是 " + std::to_string(real)};
                value = static_cast<std::int64_t>(real);
            } else {
                reject("整数", kind);
            }
            const T result = static_cast<T>(value);
            if (static_cast<std::int64_t>(result) != value || (value < 0) != (result < T(0))) {
                throw Failure{"应为 " + std::to_string(std::numeric_limits<T>::min()) + " 到 " + std::to_string(std::numeric_limits<T>::max()) +
                              " 的整数，不能是 " + std::to_string(value)};
            }
            return result;
        }
        static void write(std::string& out, T value) {
            if (sizeof(T) == 8 && std::is_unsigned_v<T> && static_cast<std::int64_t>(value) < 0) {
                throw Failure{"结果 " + std::to_string(value) + " 超出64位整数"};
            }
            out += 'i';
            put<std::int64_t>(out, static_cast<std::int64_t>(value));
        }
    };

    template <>
    struct Codec<char> {
        static char read(Reader& in) {
            const char kind = in.raw<char>();
            if (kind != 's') reject("一个字节的字符", kind);
            const std::string text = in.text();
            if (text.size() != 1) throw Failure{"应为一个字节的字符，不能是 \"" + text + "\""};
            return text[0];
        }
        static void write(std::string& out, char value) {
            out += 's';
            putText(out, {&value, 1});
        }
    };

    template <class T>
        requires std::is_floating_point_v<T>
    struct Codec<T> {
        static T read(Reader& in) {
            const char kind = in.raw<char>();
            if (kind == 'd') return static_cast<T>(in.raw<double>());
            if (kind == 'i') return static_cast<T>(in.raw<std::int64_t>());
            if (kind == 'b') return static_cast<T>(in.raw<char>());
            reject("数", kind);
        }
        static void write(std::string& out, T value) {
            if (!std::isfinite(static_cast<double>(value))) throw Failure{"结果不是有限的数"};
            out += 'd';
            put<double>(out, static_cast<double>(value));
        }
    };

    template <class T>
        requires std::is_enum_v<T>
    struct Codec<T> {
        using Number = std::underlying_type_t<T>;
        using Wide = std::conditional_t<std::is_signed_v<Number>, long long, unsigned long long>;
        static T read(Reader& in) { return static_cast<T>(Codec<Wide>::read(in)); }
        static void write(std::string& out, T value) { Codec<Wide>::write(out, static_cast<Wide>(value)); }
    };

    template <>
    struct Codec<std::string> {
        static std::string read(Reader& in) {
            const char kind = in.raw<char>();
            if (kind != 's' && kind != 'y') reject("字符串", kind);
            return in.text();
        }
        static void write(std::string& out, const std::string& value) {
            out += 's';
            putText(out, value);
        }
    };

    template <>
    struct Codec<std::string_view> {
        static void write(std::string& out, std::string_view value) {
            out += 's';
            putText(out, value);
        }
    };

    template <>
    struct Codec<const char*> {
        static void write(std::string& out, const char* value) {
            if (!value) {
                out += 'u';
                return;
            }
            out += 's';
            putText(out, value);
        }
    };
    template <>
    struct Codec<char*> : Codec<const char*> {};

    template <>
    struct Codec<std::nullptr_t> {
        static std::nullptr_t read(Reader& in) {
            const char kind = in.raw<char>();
            if (kind != 'n') reject("null", kind);
            return nullptr;
        }
        static void write(std::string& out, std::nullptr_t) { out += 'n'; }
    };

    template <class T>
    struct Codec<std::optional<T>> {
        static std::optional<T> read(Reader& in) {
            if (*in.at == 'n' || *in.at == 'u') {
                ++in.at;
                return std::nullopt;
            }
            return Codec<T>::read(in);
        }
        static void write(std::string& out, const std::optional<T>& value) {
            if (value) {
                Codec<T>::write(out, *value);
            } else {
                out += 'u';
            }
        }
    };

    inline std::uint64_t readCount(Reader& in, const char* expected) {
        const char kind = in.raw<char>();
        if (kind != 'a' && kind != 't' && kind != 'e') reject(expected, kind);
        return in.raw<std::uint64_t>();
    }

    template <class T, class List>
    void writeItems(std::string& out, char kind, const List& list) {
        out += kind;
        put<std::uint64_t>(out, list.size());
        for (const auto& item : list) Codec<T>::write(out, item);
    }

    template <List T>
    struct Codec<T> {
        using Item = typename T::value_type;
        static T read(Reader& in) {
            T list;
            if constexpr (Byte<Item>) {
                if (*in.at == 'y') {
                    ++in.at;
                    for (const char c : in.text()) list.push_back(static_cast<Item>(c));
                    return list;
                }
            }
            for (auto count = readCount(in, "数组"); count > 0; --count) list.push_back(Codec<Item>::read(in));
            return list;
        }
        static void write(std::string& out, const T& list) {
            if constexpr (std::is_same_v<Item, unsigned char> || std::is_same_v<Item, std::byte>) {
                out += 'y';
                put<std::uint64_t>(out, list.size());
                for (const Item item : list) out += static_cast<char>(item);
            } else {
                writeItems<Item>(out, 'a', list);
            }
        }
    };

    template <class T, std::size_t size>
    struct Codec<std::array<T, size>> {
        static std::array<T, size> read(Reader& in) {
            const auto count = readCount(in, "数组");
            if (count != size) throw Failure{"应有 " + std::to_string(size) + " 项，不能是 " + std::to_string(count) + " 项"};
            std::array<T, size> list{};
            for (T& item : list) item = Codec<T>::read(in);
            return list;
        }
        static void write(std::string& out, const std::array<T, size>& list) { writeItems<T>(out, 'a', list); }
    };

    template <Set T>
    struct Codec<T> {
        using Item = typename T::value_type;
        static T read(Reader& in) {
            T set;
            for (auto count = readCount(in, "集合"); count > 0; --count) set.insert(Codec<Item>::read(in));
            return set;
        }
        static void write(std::string& out, const T& set) { writeItems<Item>(out, 'e', set); }
    };

    // 对象的键总是文本
    template <class T>
    T keyFrom(const std::string& text) {
        if constexpr (std::is_same_v<T, std::string>) {
            return text;
        } else {
            static_assert(std::is_integral_v<T>, "rp 的对象只能与键为字符串或整数的 map 互相转换");
            std::size_t used = 0;
            long long value = 0;
            try {
                value = std::stoll(text, &used);
            } catch (const std::exception&) {
            }
            if (used == 0 || used != text.size() || static_cast<long long>(static_cast<T>(value)) != value) {
                throw Failure{"键应为整数，不能是 \"" + text + "\""};
            }
            return static_cast<T>(value);
        }
    }

    template <Map T>
    struct Codec<T> {
        static T read(Reader& in) {
            T map;
            const char kind = in.raw<char>();
            if (kind != 'o') reject("对象", kind);
            for (auto count = in.raw<std::uint64_t>(); count > 0; --count) {
                auto key = keyFrom<typename T::key_type>(in.text());
                map.insert_or_assign(std::move(key), Codec<typename T::mapped_type>::read(in));
            }
            return map;
        }
        static void write(std::string& out, const T& map) {
            out += 'o';
            put<std::uint64_t>(out, map.size());
            for (const auto& [key, value] : map) {
                if constexpr (std::is_integral_v<typename T::key_type>) {
                    putText(out, std::to_string(key));
                } else {
                    putText(out, key);
                }
                Codec<typename T::mapped_type>::write(out, value);
            }
        }
    };

    template <class T, class... Items>
    struct TupleCodec {
        static T read(Reader& in) {
            const auto count = readCount(in, "元组");
            if (count != sizeof...(Items)) {
                throw Failure{"应有 " + std::to_string(sizeof...(Items)) + " 项，不能是 " + std::to_string(count) + " 项"};
            }
            return T{Codec<Items>::read(in)...};  // 花括号中依次求值
        }
        static void write(std::string& out, const T& tuple) {
            out += 't';
            put<std::uint64_t>(out, sizeof...(Items));
            std::apply([&](const Items&... items) { (Codec<std::remove_cvref_t<Items>>::write(out, items), ...); }, tuple);
        }
    };
    template <class... Items>
    struct Codec<std::tuple<Items...>> : TupleCodec<std::tuple<Items...>, Items...> {};
    template <class First, class Second>
    struct Codec<std::pair<First, Second>> : TupleCodec<std::pair<First, Second>, First, Second> {};

    // 一个形式参数。A 为它的类型，可以是引用
    template <class A>
    struct Holder {
        using T = std::remove_cvref_t<A>;
        static constexpr bool isOutput = std::is_lvalue_reference_v<A> && !std::is_const_v<std::remove_reference_t<A>>;
        std::optional<T> value;

        void read(Reader& in) { value.emplace(Codec<T>::read(in)); }
        void omit() { value.emplace(T{}); }
        A&& pass() { return static_cast<A&&>(*value); }
        void write(std::string& out) const { Codec<T>::write(out, *value); }
    };
    template <class A>
        requires std::is_same_v<std::remove_cvref_t<A>, const char*> || std::is_same_v<std::remove_cvref_t<A>, std::string_view>
    struct Holder<A> {
        using T = std::remove_cvref_t<A>;
        static constexpr bool isOutput = false;
        std::string text;
        T value{};

        void read(Reader& in) {
            text = Codec<std::string>::read(in);
            omit();
        }
        void omit() {
            if constexpr (std::is_same_v<T, std::string_view>) {
                value = text;
            } else {
                value = text.c_str();
            }
        }
        A&& pass() { return static_cast<A&&>(value); }
        void write(std::string&) const {}
    };

    template <class Call>
    void writeResult(std::string& out, Call call) {
        using Result = decltype(call());
        if constexpr (std::is_void_v<Result>) {
            call();
            out += 'v';
        } else {
            decltype(auto) result = call();
            Codec<std::remove_cvref_t<Result>>::write(out, result);
        }
    }
)bridge"
R"bridge(
    // 从 M 个参数开始，找出可以调用的个数：省略的参数有缺省值时用缺省值，否则为 0
    template <class F, std::size_t M, class... A>
    void callWith(std::size_t count, std::tuple<Holder<A>...>& holders, std::string& out) {
        constexpr bool callable = []<std::size_t... I>(std::index_sequence<I...>) {
            return requires { F{}(std::get<I>(std::declval<std::tuple<Holder<A>...>&>()).pass()...); };
        }(std::make_index_sequence<M>());
        static_assert(callable || M < sizeof...(A), "不能调用这个函数");
        if constexpr (callable) {
            if (M >= count) {
                [&]<std::size_t... I>(std::index_sequence<I...>) {
                    ((I >= count ? std::get<I>(holders).omit() : void()), ...);
                    writeResult(out, [&]() -> decltype(auto) { return F{}(std::get<I>(holders).pass()...); });
                }(std::make_index_sequence<M>());
                return;
            }
        }
        if constexpr (M < sizeof...(A)) callWith<F, M + 1, A...>(count, holders, out);
    }

    inline std::string ordinal(std::size_t position) { return "第 " + std::to_string(position + 1) + " 个参数"; }

    template <class Read>
    void readArgument(std::size_t position, Read read) {
        try {
            read();
        } catch (const Failure& failure) {
            throw Failure{ordinal(position) + failure.message};
        }
    }

    inline void putUpdate(std::string& out, std::size_t position) {
        out += '\1';
        put<std::uint64_t>(out, position);
    }

    // 参数的类型已确定
    template <class F, class R, class... A>
    void run(R (*)(A...), Reader in, std::string& out) {
        const auto count = static_cast<std::size_t>(in.raw<std::uint64_t>());
        if (count > sizeof...(A)) throw Failure{"最多有 " + std::to_string(sizeof...(A)) + " 个参数"};
        std::tuple<Holder<A>...> holders;
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            const auto read = [&](std::size_t position, auto& holder) {
                if (position >= count) return;
                const bool isVariable = in.raw<char>() != 0;
                if (holder.isOutput && !isVariable) throw Failure{ordinal(position) + "可能被修改，必须是变量"};
                readArgument(position, [&] { holder.read(in); });
            };
            (read(I, std::get<I>(holders)), ...);
            callWith<F, 0, A...>(count, holders, out);
            const auto update = [&](std::size_t position, const auto& holder) {
                if (position >= count || !holder.isOutput) return;
                putUpdate(out, position);
                holder.write(out);
            };
            (update(I, std::get<I>(holders)), ...);
        }(std::index_sequence_for<A...>());
        out += '\0';
    }

    // 按实参的类型推断
    template <class F, class... T>
    void runDeduced(Reader in, std::string& out) {
        static_assert(std::is_invocable_v<F, T&...>, "函数不能接受这些参数，或不能由它们推断模板参数");
        in.raw<std::uint64_t>();
        std::tuple<std::optional<T>...> values;
        bool isVariable[sizeof...(T) + 1]{};
        std::string before[sizeof...(T) + 1];
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            const auto read = [&](std::size_t position, auto& value) {
                using Item = typename std::remove_cvref_t<decltype(value)>::value_type;
                isVariable[position] = in.raw<char>() != 0;
                readArgument(position, [&] { value.emplace(Codec<Item>::read(in)); });
                Codec<Item>::write(before[position], *value);
            };
            (read(I, std::get<I>(values)), ...);
            writeResult(out, [&]() -> decltype(auto) { return F{}(*std::get<I>(values)...); });
            const auto update = [&](std::size_t position, const auto& value) {
                using Item = typename std::remove_cvref_t<decltype(value)>::value_type;
                std::string after;
                Codec<Item>::write(after, *value);
                if (after == before[position]) return;
                if (!isVariable[position]) throw Failure{ordinal(position) + "被修改，必须是变量"};
                putUpdate(out, position);
                out += after;
            };
            (update(I, std::get<I>(values)), ...);
        }(std::index_sequence_for<T...>());
        out += '\0';
    }

    template <class Body>
    const char* guard(std::string& out, std::size_t* size, Body body) {
        out.assign(1, '\0');
        try {
            body();
        } catch (const Failure& failure) {
            out = '\1' + failure.message;
        } catch (const std::exception& error) {
            out = '\2' + std::string(error.what());
        } catch (...) {
            out = '\2' + std::string("不是 std::exception 的异常");
        }
        std::cout.flush();
        std::fflush(stdout);
        *size = out.size();
        return out.data();
    }

}  // namespace rp_bridge

#define RP_EXPORT extern "C" __attribute__((visibility("default")))
)bridge";
