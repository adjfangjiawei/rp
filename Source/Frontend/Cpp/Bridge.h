// extern "cpp" 中的 C++ 与 rp 之间的接口。构建时嵌入 rpc，放在每段 C++ 的前面；标准库的 C++ 部分也用它，因此只能依赖 C++ 标准库。
// 两边的 C++ 标准库可能不同（如安卓上），所以中间只有 C 的类型：值以 RpValue* 表示，操作都在 RpHost 的函数表中，异常不越过边界
#pragma once

// 内部代码（编译器自身）只用前面的 C 结构体与 rp::error：定义 RP_BRIDGE_LIGHT 时只含核心段，
// 后面的 rp::value 模板与重型标准头只供编入程序的 extern "cpp" 代码，内部每个文件不必重复解析1300多行模板
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#ifndef RP_BRIDGE_LIGHT
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
#endif

// 编译选项可能定义了一个字母的宏，如 -DN=3，不能影响这里的模板参数
#pragma push_macro("A")
#undef A
#pragma push_macro("C")
#undef C
#pragma push_macro("F")
#undef F
#pragma push_macro("I")
#undef I
#pragma push_macro("M")
#undef M
#pragma push_macro("R")
#undef R
#pragma push_macro("T")
#undef T

struct RpValue;
struct RpClass;

struct RpFailure {
    const char* text;
    std::size_t size;
    int line;
    int column;
    int file;
};

// C++ 的对象。holder 是保管 pointer 的 std::shared_ptr
struct RpObject {
    const RpClass* type;
    void* pointer;
    void* holder;
    void (*destroy)(void* holder);
};

// 由 C++ 保管内容的字节，如映射的文件
struct RpStorage {
    void* self;
    char* (*data)(void* self, std::size_t* size);
    const char* (*splice)(void* self, std::size_t position, std::size_t count, const char* data, std::size_t size);
    void (*destroy)(void* self);
};

// 类别：i 整数或枚举，d 浮点数，b 布尔值，s 字符串，y 字节，a 数组，t 元组，e 集合，o 对象，n null，u none，x 结构体，c C++ 的对象，f 函数或 meta。
// 返回 const char* 的函数出错时给出原因，否则为空
struct RpHost {
    int version;
    char (*kind)(const RpValue*);
    std::int64_t (*integer)(const RpValue*);
    double (*real)(const RpValue*);
    char* (*text)(const RpValue*, std::size_t* size);  // 字符串或字节的内容，字节可以原地修改
    const char* (*typeName)(const RpValue*, bool isExact);  // isExact 时，结构体和枚举为它们的名字
    const char* (*print)(const RpValue*, std::size_t* size);

    void (*setInteger)(RpValue*, std::int64_t);
    void (*setReal)(RpValue*, double);
    void (*setSimple)(RpValue*, char kind);  // n u 0 1，以及空的 a t e o
    const char* (*setText)(RpValue*, const char*, std::size_t);
    void (*setBytes)(RpValue*, const char*, std::size_t);
    void (*setStorage)(RpValue*, const RpStorage*);
    void* (*storage)(const RpValue*);
    void (*setObject)(RpValue*, const RpObject*);
    const RpObject* (*object)(const RpValue*);

    RpValue* (*create)();
    void (*destroy)(RpValue*);
    const char* (*assign)(RpValue* target, const RpValue* source);  // 复制，不共用其中的单元
    void (*take)(RpValue* target, RpValue* source);
    bool (*equal)(const RpValue*, const RpValue*);

    std::size_t (*size)(const RpValue*);
    std::int64_t (*first)(const RpValue*, const std::int64_t* change);  // 数组、字节的第一个下标
    RpValue* (*item)(const RpValue*, std::size_t);                      // 数组、元组、集合的一项，对象的值
    RpValue* (*key)(const RpValue*, std::size_t);
    RpValue* (*find)(const RpValue*, const char*, std::size_t);  // 对象的值、结构体的变量，没有时为空
    RpValue* (*member)(RpValue*, const char*, std::size_t);      // 同上，没有时加入
    RpValue* (*push)(RpValue*);
    const char* (*insert)(RpValue*, const RpValue*);  // 集合
    bool (*erase)(RpValue*, const char*, std::size_t);
    const char* (*splice)(RpValue*, std::size_t position, std::size_t count, const char*, std::size_t);

    // 执行函数；method 不为空时执行 function 的这个函数。出错时返回 false
    bool (*call)(const RpValue* function, const char* method, RpValue* const* arguments, std::size_t count, RpValue* result, RpFailure*);
    RpValue* (*global)(const char*, std::size_t);  // 函数外的变量，没有时为空
    const char* (*watch)(RpValue*, const RpValue* function, const RpValue* id);
    bool (*watched)(const RpValue*, RpValue* function, RpValue* id);
};

// 一次调用。flags 的第 0 位表示这个参数是变量，第 1 位由 C++ 设置，表示改变了它。
// 返回 0 有结果，1 没有结果，2 参数或结果不合适，3 C++ 的异常，4 rp::error
using RpEntry = int (*)(const RpHost*, void* self, RpValue* const* arguments, char* flags, std::size_t count, RpValue* result, RpFailure*);

// 编入程序的标准库桥在加载时把导出的函数按名字登记（见 Host.cpp），程序运行时按名字调用
extern "C" void rp_library_register(const char* name, const char* source, std::size_t size, std::size_t index, std::size_t least);

struct RpMethod {
    const char* name;
    RpEntry entry;
};
struct RpBase {
    const RpClass* type;
    void* (*cast)(void*);
};
struct RpClass {
    const char* id;    // 类型相同时文本相同
    const char* name;  // 没有导出时为空
    const RpMethod* methods;
    std::size_t methodCount;
    const RpBase* bases;
    std::size_t baseCount;
};

namespace rp_bridge {
    inline const RpHost* host = nullptr;
    struct Access;
    template <class T>
    concept Integer = std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>;
    // 开头的字符占几个字节，不是 UTF-8 时为 0（内部 Runtime.cpp 也要用，故放在核心段）
    inline std::size_t characterSize(std::string_view text) {
        const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
        const unsigned lead = byte(0);
        const std::size_t size = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : lead >= 0xE0 && lead < 0xF0 ? 3 : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
        if (size > text.size()) return 0;
        for (std::size_t k = 1; k < size; ++k) {
            if ((byte(k) & 0xC0) != 0x80) return 0;
        }
        // 过长的写法、代理对、超出范围的编码
        const bool isWrong = (lead == 0xE0 && byte(1) < 0xA0) || (lead == 0xED && byte(1) > 0x9F) || (lead == 0xF0 && byte(1) < 0x90) || (lead == 0xF4 && byte(1) > 0x8F);
        return isWrong ? 0 : size;
    }
    inline bool isText(std::string_view text) {
        while (!text.empty()) {
            const std::size_t size = characterSize(text);
            if (size == 0) return false;
            text.remove_prefix(size);
        }
        return true;
    }
}  // namespace rp_bridge

namespace rp {

    // 使 rp 程序在调用处停止并显示这个信息。rp 的函数出错时，C++ 也得到它，line 为出错的行
    class error : public std::exception {
      public:
        std::string message;
        int line = 0;
        int column = 0;
        int file = 0;

        explicit error(std::string message) : message(std::move(message)) {}
        const char* what() const noexcept override { return message.c_str(); }
    };

}  // namespace rp

#ifndef RP_BRIDGE_LIGHT

namespace rp {

    // 值与 C++ 类型 T 之间的转换。可以为自己的类型特化
    template <class T>
    struct codec;

    // 任意一个 rp 的值。v[i]、v["k"]、遍历得到的是其中的一项，修改它就修改了 v；复制到新的变量后互不影响
    class value {
      public:
        value() : handle(rp_bridge::host->create()), owned(true) {}
        value(const value& other) : value() {
            if (other.handle) check(rp_bridge::host->assign(handle, other.handle));
        }
        value(value&& other) noexcept : handle(other.handle), owned(other.owned) {
            if (owned) other.handle = nullptr;
        }
        template <class T>
            requires(!std::is_same_v<std::remove_cvref_t<T>, value> && !std::is_same_v<std::remove_cvref_t<T>, rp_bridge::Access>)
        value(T&& source) : value() {
            codec<std::decay_t<T>>::write(*this, source);
        }
        ~value() {
            if (owned && handle) rp_bridge::host->destroy(handle);
        }

        static value array() { return make('a'); }
        static value object() { return make('o'); }
        static value set() { return make('e'); }
        static value tuple() { return make('t'); }
        static value null() { return make('n'); }
        static value bytes(std::string_view content) {
            value result;
            rp_bridge::host->setBytes(result.handle, content.data(), content.size());
            return result;
        }

        value& operator=(const value& other) {
            if (handle == other.handle) return *this;
            if (!handle) {
                handle = rp_bridge::host->create();
                owned = true;
            }
            if (other.handle) {
                check(rp_bridge::host->assign(handle, other.handle));
            } else {
                value empty;
                check(rp_bridge::host->assign(handle, empty.handle));
            }
            return *this;
        }
        value& operator=(value&& other) {
            if (!other.owned) return *this = static_cast<const value&>(other);
            if (!handle) {  // 被移动过的空句柄直接接管对方的
                handle = other.handle;
                owned = true;
                other.handle = nullptr;
            } else {
                rp_bridge::host->take(handle, other.handle);
            }
            return *this;
        }
        template <class T>
            requires(!std::is_same_v<std::remove_cvref_t<T>, value>)
        value& operator=(T&& source) {
            codec<std::decay_t<T>>::write(*this, source);
            return *this;
        }

        char kind() const { return rp_bridge::host->kind(handle); }
        std::string type() const { return rp_bridge::host->typeName(handle, true); }  // 与 rp 的 type 相同
        bool isNone() const { return kind() == 'u'; }
        bool isInteger() const { return kind() == 'i'; }
        bool isNumber() const { return kind() == 'i' || kind() == 'd'; }
        bool isText() const { return kind() == 's'; }
        bool isBytes() const { return kind() == 'y'; }
        bool isArray() const { return kind() == 'a'; }
        bool isObject() const { return kind() == 'o'; }
        bool isSequence() const { return kind() == 'a' || kind() == 't' || kind() == 'e'; }
        bool isFunction() const { return kind() == 'f'; }

        template <class T>
        T as() const {
            return codec<T>::read(*this);
        }
        template <class T>
        explicit operator T() const {
            return codec<T>::read(*this);
        }
        std::int64_t integer() const { return rp_bridge::host->integer(handle); }  // 类别须是 i 或 b
        double real() const { return rp_bridge::host->real(handle); }              // 类别须是 i、d 或 b
        std::string_view text() const {                                            // 字符串或字节的内容
            std::size_t size = 0;
            const char* data = rp_bridge::host->text(handle, &size);
            return data ? std::string_view(data, size) : std::string_view();
        }
        char* data() {  // 字节的内容，可以修改
            std::size_t size = 0;
            return rp_bridge::host->text(handle, &size);
        }
        std::string print() const {  // print 的文字
            std::size_t size = 0;
            const char* data = rp_bridge::host->print(handle, &size);
            if (!data) throw error("嵌套过深");
            return {data, size};
        }

        std::size_t size() const { return rp_bridge::host->size(handle); }
        value operator[](std::size_t i) const {
            if (i >= size() || kind() == 's' || kind() == 'y') throw error("没有第 " + std::to_string(i) + " 项");
            return value(rp_bridge::host->item(handle, i), false);
        }
        value operator[](int i) const { return (*this)[static_cast<std::size_t>(i)]; }
        value operator[](std::string_view key) {  // 对象的值，没有时加入；结构体的变量
            RpValue* found = rp_bridge::host->member(handle, key.data(), key.size());
            if (!found) throw error(type() + "没有 '" + std::string(key) + "'");
            return value(found, false);
        }
        value operator[](std::string_view key) const { return get(key); }
        value operator[](const char* key) { return (*this)[std::string_view(key)]; }
        value operator[](const char* key) const { return get(key); }
        value get(std::string_view key) const {  // 没有时为 none
            RpValue* found = rp_bridge::host->find(handle, key.data(), key.size());
            return found ? value(found, false) : value();
        }
        bool has(std::string_view key) const { return rp_bridge::host->find(handle, key.data(), key.size()) != nullptr; }
        std::string key(std::size_t i) const { return value(rp_bridge::host->key(handle, i), false).print(); }
        value keyValue(std::size_t i) const { return value(rp_bridge::host->key(handle, i), false); }
        bool erase(std::string_view key) { return rp_bridge::host->erase(handle, key.data(), key.size()); }
        value push() { return value(rp_bridge::host->push(handle), false); }  // 在数组、元组的最后加入一项，可以给它赋值
        void push(const value& item) {  // 数组、元组、集合的最后
            if (kind() == 'e') {
                check(rp_bridge::host->insert(handle, item.handle));
            } else {
                value(rp_bridge::host->push(handle), false) = item;
            }
        }
        std::int64_t first() const { return rp_bridge::host->first(handle, nullptr); }
        void storage(const RpStorage& storage) { rp_bridge::host->setStorage(handle, &storage); }  // 成为由 C++ 保管的字节
        void* storage() const { return rp_bridge::host->storage(handle); }                         // 不是时为空
        void watch(const value& function, const value& id) { check(rp_bridge::host->watch(handle, function.handle, id.handle)); }
        bool watched(value& function, value& id) const { return rp_bridge::host->watched(handle, function.handle, id.handle); }
        void first(std::int64_t index) { rp_bridge::host->first(handle, &index); }
        void splice(std::size_t position, std::size_t count, std::string_view content) {
            check(rp_bridge::host->splice(handle, position, count, content.data(), content.size()));
        }

        struct iterator {
            const value* container;
            std::size_t index;
            value operator*() const { return (*container)[index]; }
            iterator& operator++() {
                ++index;
                return *this;
            }
            bool operator!=(const iterator& other) const { return index != other.index; }
        };
        iterator begin() const { return {this, 0}; }
        iterator end() const { return {this, size()}; }

        // 执行函数，出错时抛出 rp::error。没有输出的函数得到 none
        template <class... A>
        value operator()(const A&... arguments) const {
            return invoke(nullptr, {value(arguments)...});
        }
        template <class... A>
        value call(const std::string& method, const A&... arguments) const {  // 结构体、C++ 对象的函数
            return invoke(method.c_str(), {value(arguments)...});
        }
        value invoke(const char* method, const std::vector<value>& arguments) const {
            std::vector<RpValue*> handles;
            for (const value& item : arguments) handles.push_back(item.handle);
            value result;
            RpFailure failure{};
            std::cout.flush();
            if (rp_bridge::host->call(handle, method, handles.data(), handles.size(), result.handle, &failure)) return result;
            error thrown(std::string(failure.text, failure.size));
            thrown.line = failure.line;
            thrown.column = failure.column;
            thrown.file = failure.file;
            throw thrown;
        }

        bool operator==(const value& other) const { return rp_bridge::host->equal(handle, other.handle); }

        // 以 rp::value 通用实例化模板时用得到的运算，按值本身的类型运行（见 runGeneric）
        friend std::ostream& operator<<(std::ostream& out, const value& object) { return out << object.print(); }
        explicit operator bool() const {
            switch (kind()) {
                case 'u': return false;
                case 'i': case 'b': return integer() != 0;
                case 'd': return real() != 0;
                case 's': case 'y': return size() != 0;
                default: return true;
            }
        }
        value operator+(const value& other) const { return arith(other, '+'); }
        value operator-(const value& other) const { return arith(other, '-'); }
        value operator*(const value& other) const { return arith(other, '*'); }
        value operator/(const value& other) const { return arith(other, '/'); }
        value operator%(const value& other) const { return arith(other, '%'); }
        value operator-() const {
            if (isInteger()) return value{-integer()};
            if (isNumber()) return value{-real()};
            throw error("不能对" + type() + "取负");
        }
        bool operator!=(const value& other) const { return !(*this == other); }
        bool operator<(const value& other) const { return compare(other) < 0; }
        bool operator<=(const value& other) const { return compare(other) <= 0; }
        bool operator>(const value& other) const { return compare(other) > 0; }
        bool operator>=(const value& other) const { return compare(other) >= 0; }

      private:
        friend rp_bridge::Access;
        RpValue* handle;
        bool owned;

        value(RpValue* handle, bool owned) : handle(handle), owned(owned) {}
        static value make(char kind) {
            value result;
            rp_bridge::host->setSimple(result.handle, kind);
            return result;
        }
        static void check(const char* message) {
            if (message) throw error(message);
        }
        value arith(const value& other, char op) const {
            if (isNumber() && other.isNumber()) {
                if (isInteger() && other.isInteger()) {
                    long long a = integer(), b = other.integer(), r = 0;
                    switch (op) {
                        case '+': r = a + b; break;
                        case '-': r = a - b; break;
                        case '*': r = a * b; break;
                        case '/': if (!b) throw error("除数为 0"); r = a / b; break;
                        default: if (!b) throw error("除数为 0"); r = a % b; break;
                    }
                    return value{r};
                }
                double a = real(), b = other.real();
                switch (op) {
                    case '+': return value{a + b};
                    case '-': return value{a - b};
                    case '*': return value{a * b};
                    case '/': return value{a / b};
                    default: return value{std::fmod(a, b)};
                }
            }
            if (op == '+' && (isText() || other.isText())) return value{print() + other.print()};
            throw error(std::string("不能用 '") + op + "' 运算" + type() + "和" + other.type());
        }
        int compare(const value& other) const {
            if (isNumber() && other.isNumber()) {
                double a = real(), b = other.real();
                return a < b ? -1 : a > b ? 1 : 0;
            }
            if (isText() && other.isText()) {
                std::string_view a = text(), b = other.text();
                return a < b ? -1 : a > b ? 1 : 0;
            }
            throw error("不能比较" + type() + "和" + other.type());
        }
    };

    // 函数外的变量，没有时为空
    inline std::optional<value> global(std::string_view name);

}  // namespace rp

namespace rp_bridge {

    struct Failure {
        std::string message;
        std::size_t position = static_cast<std::size_t>(-1);  // 第几个参数
    };

    struct Access {
        static rp::value alias(RpValue* handle) { return rp::value(handle, false); }
        static RpValue* handle(const rp::value& value) { return value.handle; }
        static RpValue* push(rp::value& value) { return host->push(value.handle); }
    };
    inline void checked(const char* message) {
        if (message) throw Failure{message};
    }

    inline std::string describe(const rp::value& value) { return host->typeName(Access::handle(value), false); }
    [[noreturn]] inline void reject(const std::string& expected, const rp::value& value) {
        throw Failure{"应为" + expected + "，不能是" + describe(value)};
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

    // ---- C++ 的对象 ----

    // 导出的类由生成的代码特化，列出名字、成员函数和基类
    template <class T>
    struct Members {
        static constexpr const char* name = nullptr;
        static constexpr const RpMethod* methods = nullptr;
        static constexpr std::size_t count = 0;
        static constexpr const RpBase* bases = nullptr;
        static constexpr std::size_t baseCount = 0;
    };

    template <class T>
    const RpClass* classOf();

    // 沿着基类查找，把指针转换成 id 所指的类型
    inline void* castTo(const RpClass* type, void* pointer, const char* id) {
        if (std::strcmp(type->id, id) == 0) return pointer;
        for (std::size_t i = 0; i < type->baseCount; ++i) {
            if (void* found = castTo(type->bases[i].type, type->bases[i].cast(pointer), id)) return found;
        }
        return nullptr;
    }

    template <class T>
    std::string classTitle() {
        const RpClass* type = classOf<T>();
        return std::string(" C++ 的 ") + (type->name ? type->name : type->id);
    }

    template <class T>
    T* objectPointer(const rp::value& value) {
        const RpObject* object = host->object(Access::handle(value));
        void* pointer = object ? castTo(object->type, object->pointer, classOf<T>()->id) : nullptr;
        if (!pointer) reject(classTitle<T>(), value);
        return static_cast<T*>(pointer);
    }

    template <class T>
    void putShared(rp::value& out, std::shared_ptr<T> pointer) {
        using Plain = std::remove_const_t<T>;
        if (!pointer) {
            out = rp::value();
            return;
        }
        auto* holder = new std::shared_ptr<Plain>(std::const_pointer_cast<Plain>(std::move(pointer)));
        const RpObject object{classOf<Plain>(), holder->get(), holder, [](void* self) { delete static_cast<std::shared_ptr<Plain>*>(self); }};
        host->setObject(Access::handle(out), &object);
    }

    template <class T>
    concept Object = std::is_class_v<T> || std::is_union_v<T>;

}  // namespace rp_bridge

namespace rp {

    inline std::optional<value> global(std::string_view name) {
        RpValue* found = rp_bridge::host->global(name.data(), name.size());
        if (!found) return std::nullopt;
        return rp_bridge::Access::alias(found);
    }

    template <class T>
    struct codec {
        static_assert(rp_bridge::Object<T>, "rp 的值不能与这种 C++ 类型互相转换");
        static constexpr bool isObject = true;
        static T read(const value& in) { return T(*rp_bridge::objectPointer<T>(in)); }
        template <class Source>
        static void write(value& out, Source&& source) {
            rp_bridge::putShared(out, std::make_shared<T>(std::forward<Source>(source)));
        }
    };

    template <>
    struct codec<value> {
        static value read(const value& in) { return in; }
        static void write(value& out, const value& source) { out = source; }
        static void write(value& out, value&& source) { out = std::move(source); }
    };

    template <>
    struct codec<bool> {
        static bool read(const value& in) {
            const char kind = in.kind();
            if (kind == 'b' || kind == 'i') return in.integer() != 0;
            if (kind == 'd') return in.real() != 0;
            rp_bridge::reject("布尔值", in);
        }
        static void write(value& out, bool source) { rp_bridge::host->setSimple(rp_bridge::Access::handle(out), source ? '1' : '0'); }
    };

    template <rp_bridge::Integer T>
    struct codec<T> {
        static T read(const value& in) {
            const char kind = in.kind();
            std::int64_t number = 0;
            if (kind == 'i' || kind == 'b') {
                number = in.integer();
            } else if (kind == 'd') {
                const double real = in.real();
                if (!(real >= -9.2e18 && real <= 9.2e18) || real != std::floor(real)) {
                    throw rp_bridge::Failure{"应为整数，不能是 " + in.print()};
                }
                number = static_cast<std::int64_t>(real);
            } else {
                rp_bridge::reject("整数", in);
            }
            const T result = static_cast<T>(number);
            if (static_cast<std::int64_t>(result) != number || (number < 0) != (result < T(0))) {
                throw rp_bridge::Failure{"应为 " + std::to_string(std::numeric_limits<T>::min()) + " 到 " + std::to_string(std::numeric_limits<T>::max()) +
                                         " 的整数，不能是 " + std::to_string(number)};
            }
            return result;
        }
        static void write(value& out, T source) {
            if (sizeof(T) == 8 && std::is_unsigned_v<T> && static_cast<std::int64_t>(source) < 0) {
                throw rp_bridge::Failure{"结果 " + std::to_string(source) + " 超出64位整数"};
            }
            rp_bridge::host->setInteger(rp_bridge::Access::handle(out), static_cast<std::int64_t>(source));
        }
    };

    template <class T>
        requires std::is_floating_point_v<T>
    struct codec<T> {
        static T read(const value& in) {
            const char kind = in.kind();
            if (kind == 'd' || kind == 'i' || kind == 'b') return static_cast<T>(in.real());
            rp_bridge::reject("数字", in);
        }
        static void write(value& out, T source) {
            if (!std::isfinite(static_cast<double>(source))) throw rp_bridge::Failure{"结果不是有限的实数"};
            rp_bridge::host->setReal(rp_bridge::Access::handle(out), static_cast<double>(source));
        }
    };

    template <class T>
        requires std::is_enum_v<T>
    struct codec<T> {
        using Number = std::underlying_type_t<T>;
        using Wide = std::conditional_t<std::is_signed_v<Number>, long long, unsigned long long>;
        static T read(const value& in) { return static_cast<T>(codec<Wide>::read(in)); }
        static void write(value& out, T source) { codec<Wide>::write(out, static_cast<Wide>(source)); }
    };
    template <>
    struct codec<std::byte> {
        static std::byte read(const value& in) { return static_cast<std::byte>(codec<unsigned char>::read(in)); }
        static void write(value& out, std::byte source) { codec<int>::write(out, static_cast<int>(source)); }
    };

    template <>
    struct codec<std::string_view> {
        static void write(value& out, std::string_view source) {
            rp_bridge::checked(rp_bridge::host->setText(rp_bridge::Access::handle(out), source.data(), source.size()));
        }
    };
    template <>
    struct codec<std::string> : codec<std::string_view> {
        static std::string read(const value& in) {
            if (!in.isText() && !in.isBytes()) rp_bridge::reject("字符串", in);
            return std::string(in.text());
        }
    };
    template <>
    struct codec<const char*> {
        static void write(value& out, const char* source) {
            if (!source) {
                out = value();
            } else {
                codec<std::string_view>::write(out, source);
            }
        }
    };
    template <>
    struct codec<char*> : codec<const char*> {};
    template <>
    struct codec<char> {
        static char read(const value& in) {
            if (!in.isText()) rp_bridge::reject("一个字节的字符", in);
            const std::string_view text = in.text();
            if (text.size() != 1) throw rp_bridge::Failure{"应为一个字节的字符，不能是 \"" + std::string(text) + "\""};
            return text[0];
        }
        static void write(value& out, char source) { codec<std::string_view>::write(out, {&source, 1}); }
    };

    template <>
    struct codec<std::nullptr_t> {
        static std::nullptr_t read(const value& in) {
            if (in.kind() != 'n') rp_bridge::reject("null", in);
            return nullptr;
        }
        static void write(value& out, std::nullptr_t) { rp_bridge::host->setSimple(rp_bridge::Access::handle(out), 'n'); }
    };
    template <>
    struct codec<std::monostate> {
        static std::monostate read(const value& in) {
            if (!in.isNone() && in.kind() != 'n') rp_bridge::reject("none", in);
            return {};
        }
        static void write(value& out, std::monostate) { out = value(); }
    };

    template <class T>
    struct codec<std::optional<T>> {
        static std::optional<T> read(const value& in) {
            if (in.isNone() || in.kind() == 'n') return std::nullopt;
            return codec<T>::read(in);
        }
        static void write(value& out, const std::optional<T>& source) {
            if (source) {
                codec<T>::write(out, *source);
            } else {
                out = value();
            }
        }
    };

    // 依次尝试各个类型。整数优先放入整数的类型，因此先排除不恰当的
    template <class... T>
    struct codec<std::variant<T...>> {
        static std::variant<T...> read(const value& in) {
            std::optional<std::variant<T...>> result;
            for (const bool strict : {true, false}) (attempt<T>(in, strict, result), ...);
            if (!result) throw rp_bridge::Failure{"不能是" + in.type()};
            return std::move(*result);
        }
        static void write(value& out, const std::variant<T...>& source) {
            std::visit([&](const auto& item) { codec<std::remove_cvref_t<decltype(item)>>::write(out, item); }, source);
        }

      private:
        template <class Item>
        static void attempt(const value& in, bool strict, std::optional<std::variant<T...>>& result) {
            const char kind = in.kind();
            const bool fits = std::is_same_v<Item, bool>          ? kind == 'b'
                              : std::is_integral_v<Item>          ? kind == 'i'
                              : std::is_floating_point_v<Item>    ? kind == 'd'
                              : std::is_same_v<Item, std::string> ? kind == 's'
                                                                  : true;
            if (result || (strict && !fits)) return;
            try {
                result.emplace(std::in_place_type<Item>, codec<Item>::read(in));
            } catch (const rp_bridge::Failure&) {
            }
        }
    };

    template <rp_bridge::List T>
    struct codec<T> {
        using Item = typename T::value_type;
        static T read(const value& in) {
            T list;
            if constexpr (rp_bridge::Byte<Item>) {
                if (in.isBytes()) {
                    for (const char c : in.text()) list.push_back(static_cast<Item>(c));
                    return list;
                }
            }
            if (!in.isSequence()) rp_bridge::reject("数组", in);
            const std::size_t count = in.size();
            for (std::size_t i = 0; i < count; ++i) list.push_back(codec<Item>::read(in[i]));
            return list;
        }
        static void write(value& out, const T& list) {
            if constexpr (std::is_same_v<Item, unsigned char> || std::is_same_v<Item, std::byte>) {
                std::string content;
                for (const Item item : list) content += static_cast<char>(item);
                out = value::bytes(content);
            } else {
                writeItems(out, 'a', list);
            }
        }
        template <class Items>
        static void writeItems(value& out, char kind, const Items& list) {
            value result;  // 可能就来自 out
            rp_bridge::host->setSimple(rp_bridge::Access::handle(result), kind);
            for (const auto& item : list) {
                value slot = rp_bridge::Access::alias(rp_bridge::Access::push(result));
                codec<Item>::write(slot, item);
            }
            out = std::move(result);
        }
    };

    template <class T, std::size_t length>
    struct codec<std::array<T, length>> {
        static std::array<T, length> read(const value& in) {
            if (!in.isSequence()) rp_bridge::reject("数组", in);
            if (in.size() != length) {
                throw rp_bridge::Failure{"应有 " + std::to_string(length) + " 项，不能是 " + std::to_string(in.size()) + " 项"};
            }
            std::array<T, length> list{};
            for (std::size_t i = 0; i < length; ++i) list[i] = codec<T>::read(in[i]);
            return list;
        }
        static void write(value& out, const std::array<T, length>& list) { codec<std::vector<T>>::writeItems(out, 'a', list); }
    };

    template <rp_bridge::Set T>
    struct codec<T> {
        using Item = typename T::value_type;
        static T read(const value& in) {
            if (!in.isSequence()) rp_bridge::reject("集合", in);
            T set;
            for (const value& item : in) set.insert(codec<Item>::read(item));
            return set;
        }
        static void write(value& out, const T& set) {
            value result = value::set();
            for (const Item& item : set) result.push(value(item));
            out = std::move(result);
        }
    };

    // 对象的键总是文本
    template <rp_bridge::Map T>
    struct codec<T> {
        using Key = typename T::key_type;
        static Key keyFrom(const std::string& text) {
            if constexpr (std::is_same_v<Key, std::string>) {
                return text;
            } else {
                static_assert(std::is_integral_v<Key>, "rp 的对象只能与键为字符串或整数的 map 互相转换");
                std::size_t used = 0;
                long long number = 0;
                try {
                    number = std::stoll(text, &used);
                } catch (const std::exception&) {
                }
                if (used == 0 || used != text.size() || static_cast<long long>(static_cast<Key>(number)) != number) {
                    throw rp_bridge::Failure{"键应为整数，不能是 \"" + text + "\""};
                }
                return static_cast<Key>(number);
            }
        }
        static T read(const value& in) {
            if (!in.isObject()) rp_bridge::reject("对象", in);
            T map;
            const std::size_t count = in.size();
            for (std::size_t i = 0; i < count; ++i) map.insert_or_assign(keyFrom(in.key(i)), codec<typename T::mapped_type>::read(in[i]));
            return map;
        }
        static void write(value& out, const T& map) {
            value result = value::object();
            for (const auto& [key, item] : map) {
                std::string name;
                if constexpr (std::is_integral_v<Key>) {
                    name = std::to_string(key);
                } else {
                    name = key;
                }
                value slot = result[std::string_view(name)];
                codec<typename T::mapped_type>::write(slot, item);
            }
            out = std::move(result);
        }
    };

}  // namespace rp

namespace rp_bridge {

    template <class T, class... Items>
    struct TupleCodec {
        static T read(const rp::value& in) {
            if (!in.isSequence()) reject("元组", in);
            if (in.size() != sizeof...(Items)) {
                throw Failure{"应有 " + std::to_string(sizeof...(Items)) + " 项，不能是 " + std::to_string(in.size()) + " 项"};
            }
            std::size_t next = 0;
            return T{rp::codec<Items>::read(in[next++])...};  // 花括号中依次求值
        }
        static void write(rp::value& out, const T& tuple) {
            rp::value result = rp::value::tuple();
            const auto add = [&]<class Item>(const Item& item) {
                rp::value slot = Access::alias(Access::push(result));
                rp::codec<std::remove_cvref_t<Item>>::write(slot, item);
            };
            std::apply([&](const Items&... items) { (add(items), ...); }, tuple);
            out = std::move(result);
        }
    };

    template <class R, class... A>
    struct FunctionCodec {
        static std::function<R(A...)> read(const rp::value& in) {
            if (in.isNone() || in.kind() == 'n') return {};
            if (!in.isFunction() && in.kind() != 'c') reject("函数", in);
            return [function = std::make_shared<rp::value>(in)](A... arguments) -> R {
                rp::value result = (*function)(std::remove_cvref_t<A>(arguments)...);
                if constexpr (!std::is_void_v<R>) return result.template as<std::remove_cvref_t<R>>();
            };
        }
        static void write(rp::value& out, const std::function<R(A...)>& function) {
            if (function) {
                putShared(out, std::make_shared<std::function<R(A...)>>(function));
            } else {
                out = rp::value();
            }
        }
    };

}  // namespace rp_bridge

namespace rp {
    template <class... Items>
    struct codec<std::tuple<Items...>> : rp_bridge::TupleCodec<std::tuple<Items...>, Items...> {};
    template <class First, class Second>
    struct codec<std::pair<First, Second>> : rp_bridge::TupleCodec<std::pair<First, Second>, First, Second> {};
    template <class R, class... A>
    struct codec<std::function<R(A...)>> : rp_bridge::FunctionCodec<R, A...> {};

    template <class T>
    struct codec<std::shared_ptr<T>> {
        static std::shared_ptr<T> read(const value& in) {
            if (in.isNone() || in.kind() == 'n') return nullptr;
            T* pointer = rp_bridge::objectPointer<T>(in);
            return std::shared_ptr<T>(std::make_shared<value>(in), pointer);  // 值保管着这个对象
        }
        static void write(value& out, std::shared_ptr<T> source) { rp_bridge::putShared(out, std::move(source)); }
    };
    template <class T, class Deleter>
    struct codec<std::unique_ptr<T, Deleter>> {
        static void write(value& out, std::unique_ptr<T, Deleter>&& source) { rp_bridge::putShared(out, std::shared_ptr<T>(std::move(source))); }
        static void write(value& out, std::unique_ptr<T, Deleter>& source) { write(out, std::move(source)); }
    };
    // 指针：rp 只记下它，不负责释放
    template <class T>
        requires(rp_bridge::Object<T> || std::is_void_v<T>)
    struct codec<T*> {
        using Plain = std::conditional_t<std::is_void_v<T>, std::monostate, std::remove_const_t<T>>;
        static T* read(const value& in) {
            if (in.isNone() || in.kind() == 'n') return nullptr;
            if constexpr (std::is_void_v<T>) {
                const RpObject* object = rp_bridge::host->object(rp_bridge::Access::handle(in));
                if (!object) rp_bridge::reject("C++ 的指针", in);
                return object->pointer;
            } else {
                return rp_bridge::objectPointer<Plain>(in);
            }
        }
        static void write(value& out, T* source) {
            auto* pointer = static_cast<Plain*>(const_cast<std::remove_const_t<T>*>(source));
            rp_bridge::putShared(out, std::shared_ptr<Plain>(pointer, [](Plain*) {}));
        }
    };
}  // namespace rp

namespace rp_bridge {

    template <class T>
    concept Opaque = requires { rp::codec<T>::isObject; };

    // ---- 调用 ----

    struct Call {
        RpValue* const* values;
        char* flags;
        std::size_t count;
        RpValue* result;

        rp::value at(std::size_t i) const { return Access::alias(values[i]); }
        bool isVariable(std::size_t i) const { return (flags[i] & 1) != 0; }
        void change(std::size_t i) const { flags[i] |= 2; }
    };

    // 一个形式参数。A 为它的类型，可以是引用；省略的参数有缺省值时用缺省值，否则为类型的初值
    template <class A>
    struct Holder {
        using T = std::remove_cvref_t<A>;
        static constexpr bool isOutput = std::is_lvalue_reference_v<A> && !std::is_const_v<std::remove_reference_t<A>>;
        std::optional<T> value;

        void read(const rp::value& in) { value.emplace(rp::codec<T>::read(in)); }
        void omit() { value.emplace(T{}); }
        A&& pass() { return static_cast<A&&>(*value); }
        void write(rp::value& out) const { rp::codec<T>::write(out, *value); }
    };
    // 文字直接指向 rp 的值，不必复制
    template <class A>
        requires std::is_same_v<std::remove_cvref_t<A>, const char*> || std::is_same_v<std::remove_cvref_t<A>, std::string_view>
    struct Holder<A> {
        using T = std::remove_cvref_t<A>;
        static constexpr bool isOutput = false;
        std::string copy;
        T value{};

        void read(const rp::value& in) {
            if (!in.isText() && !in.isBytes()) reject("字符串", in);
            if constexpr (std::is_same_v<T, std::string_view>) {
                value = in.text();
            } else {
                copy = in.text();
                value = copy.c_str();
            }
        }
        void omit() {
            if constexpr (!std::is_same_v<T, std::string_view>) value = "";
        }
        A&& pass() { return static_cast<A&&>(value); }
        void write(rp::value&) const {}
    };
    // rp::value 就是那个值本身
    template <class A>
        requires std::is_same_v<std::remove_cvref_t<A>, rp::value>
    struct Holder<A> {
        static constexpr bool isOutput = std::is_lvalue_reference_v<A> && !std::is_const_v<std::remove_reference_t<A>>;
        std::optional<rp::value> value;

        void read(const rp::value& in) { value.emplace(Access::alias(Access::handle(in))); }
        void omit() { value.emplace(); }
        A&& pass() { return static_cast<A&&>(*value); }
        void write(rp::value&) const {}
    };
    // C++ 的对象，直接使用它而不复制
    template <class A>
        requires Opaque<std::remove_cvref_t<A>>
    struct Holder<A> {
        using T = std::remove_cvref_t<A>;
        static constexpr bool isOutput = false;
        T* pointer = nullptr;
        std::shared_ptr<T> made;

        void read(const rp::value& in) { pointer = objectPointer<T>(in); }
        void omit() {
            if constexpr (std::is_default_constructible_v<T>) {
                made = std::make_shared<T>();
                pointer = made.get();
            } else {
                throw Failure{"缺少" + classTitle<T>()};
            }
        }
        A&& pass() {
            if constexpr (std::is_rvalue_reference_v<A&&> && !std::is_reference_v<A>) {
                if constexpr (std::is_copy_constructible_v<T>) {  // 按值传递的是副本
                    if (!made) made = std::make_shared<T>(*pointer);
                    return static_cast<A&&>(*made);
                }
            }
            return static_cast<A&&>(*pointer);
        }
        void write(rp::value&) const {}
    };
    // int* 等：指向变量的内容，C++ 修改后写回；rp 的 none 是空指针
    template <class A>
        requires(std::is_pointer_v<std::remove_cvref_t<A>> && !std::is_same_v<std::remove_cvref_t<A>, const char*> &&
                 std::is_arithmetic_v<std::remove_pointer_t<std::remove_cvref_t<A>>>)
    struct Holder<A> {
        using T = std::remove_cv_t<std::remove_pointer_t<std::remove_cvref_t<A>>>;
        static constexpr bool isOutput = !std::is_const_v<std::remove_pointer_t<std::remove_cvref_t<A>>>;
        std::remove_cvref_t<A> pointer = nullptr;
        std::vector<T> items;
        bool isArray = false;

        void read(const rp::value& in) {
            if (in.isNone() || in.kind() == 'n') return;
            isArray = in.isSequence() || in.isBytes();
            if (isArray) {
                items = rp::codec<std::vector<T>>::read(in);
            } else {
                items.push_back(rp::codec<T>::read(in));
            }
            pointer = items.data();
        }
        void omit() {}
        A&& pass() { return static_cast<A&&>(pointer); }
        void write(rp::value& out) const {
            if (isArray) {
                rp::codec<std::vector<T>>::write(out, items);
            } else if (pointer) {
                rp::codec<T>::write(out, items[0]);
            }
        }
    };

    template <class Make>
    int writeResult(const Call& call, Make make) {
        using Result = decltype(make());
        using T = std::remove_cvref_t<Result>;
        if constexpr (std::is_void_v<Result>) {
            make();
            return 1;
        } else {
            rp::value out = Access::alias(call.result);
            if constexpr (Opaque<T> && std::is_lvalue_reference_v<Result> &&
                          (!std::is_const_v<std::remove_reference_t<Result>> || !std::is_copy_constructible_v<T>)) {
                rp::codec<T*>::write(out, const_cast<T*>(&make()));  // 引用指的仍是原来的对象
            } else {
                decltype(auto) result = make();
                if constexpr (std::is_lvalue_reference_v<Result>) {
                    rp::codec<T>::write(out, result);
                } else {
                    rp::codec<T>::write(out, std::move(result));
                }
            }
            return 0;
        }
    }

    template <class Read>
    void readArgument(std::size_t position, Read read) {
        try {
            read();
        } catch (Failure& failure) {
            failure.position = position;
            throw;
        }
    }

    // 从 M 个参数开始，找出可以调用的个数
    template <class F, std::size_t M, class... A>
    constexpr bool isCallable = []<std::size_t... I>(std::index_sequence<I...>) {
        return requires(F function) { function(std::get<I>(std::declval<std::tuple<Holder<A>...>&>()).pass()...); };
    }(std::make_index_sequence<M>());

    template <class F, std::size_t M, class... A>
    constexpr std::size_t leastOf() {
        if constexpr (M >= sizeof...(A) || isCallable<F, M, A...>) {
            return M;
        } else {
            return leastOf<F, M + 1, A...>();
        }
    }

    template <class F, std::size_t M, class... A>
    int callWith(F& function, const Call& call, std::tuple<Holder<A>...>& holders) {
        static_assert(isCallable<F, M, A...> || M < sizeof...(A), "不能调用这个函数");
        if constexpr (isCallable<F, M, A...>) {
            if (M >= call.count) {
                return [&]<std::size_t... I>(std::index_sequence<I...>) {
                    ((I >= call.count ? readArgument(I, [&] { std::get<I>(holders).omit(); }) : void()), ...);
                    return writeResult(call, [&]() -> decltype(auto) { return function(std::get<I>(holders).pass()...); });
                }(std::make_index_sequence<M>());
            }
        }
        if constexpr (M < sizeof...(A)) return callWith<F, M + 1, A...>(function, call, holders);
        return 1;
    }

    // 参数的类型已确定
    template <class... A>
    struct Fixed {
        template <class F>
        static int run(F function, const Call& call) {
            if (call.count > sizeof...(A)) throw Failure{"最多有 " + std::to_string(sizeof...(A)) + " 个参数"};
            std::tuple<Holder<A>...> holders;
            return [&]<std::size_t... I>(std::index_sequence<I...>) {
                [[maybe_unused]] const auto read = [&](std::size_t position, auto& holder) {
                    if (position >= call.count) return;
                    const rp::value in = call.at(position);
                    if (holder.isOutput && !call.isVariable(position)) throw Failure{"可能被修改，必须是变量", position};
                    readArgument(position, [&] { holder.read(in); });
                };
                (read(I, std::get<I>(holders)), ...);
                const int status = callWith<F, 0, A...>(function, call, holders);
                [[maybe_unused]] const auto update = [&](std::size_t position, const auto& holder) {
                    if (position >= call.count || !holder.isOutput) return;
                    rp::value out = call.at(position);
                    holder.write(out);
                    call.change(position);
                };
                (update(I, std::get<I>(holders)), ...);
                return status;
            }(std::index_sequence_for<A...>());
        }
        template <class F>
        static constexpr std::size_t least = leastOf<F, 0, A...>();
        static constexpr std::size_t most = sizeof...(A);
    };

    // 函数指针、成员函数指针、有 operator() 的对象的参数类型，不能确定时为 void
    template <class T>
    struct Signature {
        using type = void;
    };
    template <class R, class... A>
    struct Signature<R (*)(A...)> {
        using type = Fixed<A...>;
    };
    template <class R, class... A>
    struct Signature<R (*)(A...) noexcept> : Signature<R (*)(A...)> {};
#define RP_MEMBER(...)                                                       \
    template <class R, class C, class... A>                                  \
    struct Signature<R (C::*)(A...) __VA_ARGS__> : Signature<R (*)(A...)> {}; \
    template <class R, class C, class... A>                                  \
    struct Signature<R (C::*)(A...) __VA_ARGS__ noexcept> : Signature<R (*)(A...)> {};
    RP_MEMBER()
    RP_MEMBER(const)
    RP_MEMBER(&)
    RP_MEMBER(const&)
#undef RP_MEMBER
    template <class T>
        requires requires { &T::operator(); }
    struct Signature<T*> : Signature<decltype(&T::operator())> {};
    template <class T>
        requires requires { &T::operator(); }
    struct Signature<const T*> : Signature<decltype(&T::operator())> {};

    // 参数的类型由被调用的函数决定。返回引用，因此不能用于 T&& 参数
    template <class Except = void>
    struct AnyOf {
        const Call* call;
        std::size_t position;
        std::shared_ptr<void>* storage;
        std::function<void()>* finish;

        template <class T>
            requires(!std::is_same_v<std::remove_cv_t<T>, Except>)
        operator T&() const {
            using Kept = Holder<T&>;
            auto holder = std::make_shared<Kept>();
            const rp::value in = call->at(position);
            readArgument(position, [&] { holder->read(in); });
            *storage = holder;
            if (Kept::isOutput) {
                *finish = [holder, call = call, position = position] {
                    if (!call->isVariable(position)) return;
                    rp::value out = call->at(position);
                    holder->write(out);
                    call->change(position);
                };
            }
            return holder->pass();
        }
    };

    template <std::size_t, class Except>
    using AnyAt = AnyOf<Except>;

    template <class F, class... T>
    int runTyped(F& function, const Call& call) {
        std::tuple<Holder<T>...> holders;
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            (readArgument(I, [&] { std::get<I>(holders).read(call.at(I)); }), ...);
            return writeResult(call, [&]() -> decltype(auto) { return function(std::get<I>(holders).pass()...); });
        }(std::index_sequence_for<T...>());
    }

    // 有重载的函数：先按实参的类型查找恰当的一个，再由 C++ 按个数选择
    template <class F, std::size_t arity, class... T>
    bool runByKind(F& function, const Call& call, int& status) {
        if constexpr (sizeof...(T) == arity) {
            if constexpr (std::is_invocable_v<F&, T...>) {
                status = runTyped<F, T...>(function, call);
                return true;
            }
            return false;
        } else {
            const char kind = call.at(sizeof...(T)).kind();
            if (kind == 'i') {
                return runByKind<F, arity, T..., long long>(function, call, status) || runByKind<F, arity, T..., int>(function, call, status) ||
                       runByKind<F, arity, T..., double>(function, call, status);
            }
            if (kind == 'd') return runByKind<F, arity, T..., double>(function, call, status);
            if (kind == 'b') return runByKind<F, arity, T..., bool>(function, call, status);
            if (kind == 's') return runByKind<F, arity, T..., std::string>(function, call, status);
            return false;
        }
    }

    template <class Except = void, std::size_t arity = 0, class F>
    int runAny(F& function, const Call& call) {
        if constexpr (arity > 8) {
            throw Failure{"不能用 " + std::to_string(call.count) + " 个这样的参数调用"};
        } else {
            if (call.count != arity) return runAny<Except, arity + 1>(function, call);
            int status = 0;
            if constexpr (arity <= 2) {
                if (runByKind<F, arity>(function, call, status)) return status;
            }
            return [&]<std::size_t... I>(std::index_sequence<I...>) -> int {
                if constexpr (std::is_invocable_v<F&, AnyAt<I, Except>...>) {
                    std::shared_ptr<void> storage[arity + 1];
                    std::function<void()> finish[arity + 1];
                    status = writeResult(call, [&]() -> decltype(auto) { return function(AnyOf<Except>{&call, I, &storage[I], &finish[I]}...); });
                    for (const auto& step : finish) {
                        if (step) step();
                    }
                    return status;
                } else {
                    throw Failure{"不能用 " + std::to_string(arity) + " 个这样的参数调用"};
                }
            }(std::make_index_sequence<arity>());
        }
    }

    // Pointer 是函数、成员函数的指针的类型，或 void
    template <class Pointer, class F>
    int runKnown(F function, const Call& call) {
        using Parameters = typename Signature<Pointer>::type;
        if constexpr (std::is_void_v<Parameters>) {
            return runAny(function, call);
        } else {
            return Parameters::run(std::move(function), call);
        }
    }

    // 建立对象：参数由构造函数决定，没有构造函数时依次是各个变量。抽象类不能建立对象，调用时报错，而不是编不出来
    template <class T>
    int construct(const Call& call) {
        if constexpr (std::is_abstract_v<T>) {
            throw Failure{"不能建立抽象类 " + std::string(classOf<T>()->name ? classOf<T>()->name : typeid(T).name()) + " 的对象"};
        } else {
            const auto function = [](auto&&... x) -> decltype(T(static_cast<decltype(x)&&>(x)...), std::shared_ptr<T>()) {
                return std::shared_ptr<T>(new T(static_cast<decltype(x)&&>(x)...));
            };
            if constexpr (std::is_copy_constructible_v<T>) {
                const RpObject* object = call.count == 1 ? host->object(call.values[0]) : nullptr;
                if (object && castTo(object->type, object->pointer, classOf<T>()->id)) {
                    return writeResult(call, [&] { return std::make_shared<T>(*objectPointer<T>(call.at(0))); });
                }
            }
            return runAny<T>(function, call);
        }
    }

    template <class T>
    using Kept = std::optional<std::conditional_t<Holder<T&>::isOutput, T, char>>;

    // 按实参的类型推断
    template <class F, class... T>
    int runDeduced(F function, const Call& call) {
        static_assert(std::is_invocable_v<F, T&...>, "函数不能接受这些参数，或不能由它们推断模板参数");
        std::tuple<Holder<T&>...> holders;
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            std::tuple<Kept<T>...> before;
            const auto read = [&](std::size_t position, auto& holder, auto& old) {
                readArgument(position, [&] { holder.read(call.at(position)); });
                if constexpr (std::remove_reference_t<decltype(holder)>::isOutput) old.emplace(holder.pass());
            };
            (read(I, std::get<I>(holders), std::get<I>(before)), ...);
            const int status = writeResult(call, [&]() -> decltype(auto) { return function(std::get<I>(holders).pass()...); });
            const auto update = [&](std::size_t position, auto& holder, const auto& old) {
                if constexpr (std::remove_reference_t<decltype(holder)>::isOutput) {
                    if (holder.pass() == *old) return;
                    if (!call.isVariable(position)) throw Failure{"被修改，必须是变量", position};
                    rp::value out = call.at(position);
                    holder.write(out);
                    call.change(position);
                }
            };
            (update(I, std::get<I>(holders), std::get<I>(before)), ...);
            return status;
        }(std::index_sequence_for<T...>());
    }

    template <std::size_t>
    struct GenericValue {
        using type = rp::value;
    };

    // 运行期特化：实参都按 rp::value 传给转发的函数（模板参数取 rp::value，或由实参推断），
    // 函数体不能接受这样的参数时是运行期错误而不是编译错误
    template <class F, std::size_t arity>
    int runGenericArity(F& function, const Call& call) {
        if constexpr (arity > 8) {
            throw Failure{"不能用 " + std::to_string(call.count) + " 个这样的参数调用"};
        } else if (call.count != arity) {
            return runGenericArity<F, arity + 1>(function, call);
        } else {
            return [&]<std::size_t... I>(std::index_sequence<I...>) -> int {
                if constexpr (std::is_invocable_v<F&, typename GenericValue<I>::type&...>) {
                    return runDeduced<F, typename GenericValue<I>::type...>(function, call);
                } else {
                    throw Failure{"这个模板不能用运行期的通用方式调用，要在编译时代入具体的类型"};
                }
            }(std::make_index_sequence<arity>());
        }
    }

    template <class F>
    int runGeneric(F function, const Call& call) {
        return runGenericArity<F, 0>(function, call);
    }

    // 变量：没有参数时读取，有一个参数时赋值；有 operator() 时是函数
    template <class T>
    int runVariable(T& variable, const Call& call) {
        using Plain = std::remove_cv_t<T>;
        if constexpr (!std::is_void_v<typename Signature<Plain*>::type> || requires { typename Plain::result_type; }) {
            const auto function = [&](auto&&... x) -> decltype(variable(static_cast<decltype(x)&&>(x)...)) { return variable(static_cast<decltype(x)&&>(x)...); };
            return runKnown<Plain*>(function, call);
        } else {
            if (call.count > 1) throw Failure{"是变量，最多有 1 个参数"};
            if (call.count == 0) return writeResult(call, [&]() -> T& { return variable; });
            if constexpr (std::is_const_v<T> || !std::is_copy_assignable_v<Plain>) {
                throw Failure{"不能修改"};
            } else {
                readArgument(0, [&] { variable = rp::codec<Plain>::read(call.at(0)); });
                return 1;
            }
        }
    }

    inline std::string lastFailure;  // 在下一次调用之前有效

    template <class Body>
    int guard(const RpHost* table, RpValue* const* values, char* flags, std::size_t count, RpValue* result, RpFailure* failure, Body body) {
        host = table;
        const auto fail = [&](int status, std::string message) {
            lastFailure = std::move(message);
            *failure = {lastFailure.data(), lastFailure.size(), failure->line, failure->column, failure->file};
            return status;
        };
        int status = 0;
        failure->line = 0;
        try {
            status = body(Call{values, flags, count, result});
        } catch (const Failure& problem) {
            failure->column = problem.position == static_cast<std::size_t>(-1) ? 0 : static_cast<int>(problem.position) + 1;
            status = fail(2, problem.message);
        } catch (const rp::error& problem) {
            *failure = {nullptr, 0, problem.line, problem.column, problem.file};
            status = fail(4, problem.message);
        } catch (const std::exception& problem) {
            status = fail(3, problem.what());
        } catch (...) {
            status = fail(3, "不是 std::exception 的异常");
        }
#ifndef RP_LIBRARY  // 标准库与 rp 共用缓冲区
        std::cout.flush();
        std::fflush(stdout);
#endif
        return status;
    }

    template <class T>
    int callObject(const RpHost* table, void* self, RpValue* const* values, char* flags, std::size_t count, RpValue* result, RpFailure* failure) {
        return guard(table, values, flags, count, result, failure, [&](const Call& call) {
            T& object = *static_cast<T*>(self);
            const auto function = [&](auto&&... x) -> decltype(object(static_cast<decltype(x)&&>(x)...)) { return object(static_cast<decltype(x)&&>(x)...); };
            return runKnown<T*>(function, call);
        });
    }

    template <class T>
    const RpClass* classOf() {
        // 没有导出的类，有 operator() 时可以调用
        static constexpr RpMethod only{"call", [] {
                                           if constexpr (!std::is_void_v<typename Signature<T*>::type> || requires { typename T::result_type; }) {
                                               return static_cast<RpEntry>(&callObject<T>);
                                           } else {
                                               return static_cast<RpEntry>(nullptr);
                                           }
                                       }()};
        using Own = Members<T>;
        static const RpClass type{typeid(T).name(), Own::name, Own::name ? Own::methods : &only, Own::name ? Own::count : only.entry ? 1U : 0U,
                                  Own::bases, Own::baseCount};
        return &type;
    }


    // 标准库各文件共用的助手：各块单独编译后互相看不见对方的定义，故放在这里，
    // 并在下面的 library 名字空间里以 using 引进来（原在基础.rp）
    // 字节的内容；字符串为它的 UTF-8 编码
    inline std::string_view bytesIn(const rp::value& x) {
        if (!x.isBytes()) throw rp::error("参数应为字节，不能是" + describe(x));
        return x.text();
    }
    inline std::string_view contentOf(const rp::value& x) {
        if (!x.isBytes() && !x.isText()) throw rp::error("参数应为字节或字符串，不能是" + describe(x));
        return x.text();
    }
    inline std::size_t position(std::optional<std::int64_t> index, std::size_t missing, std::size_t size) {
        return index ? static_cast<std::size_t>(std::clamp<std::int64_t>(*index, 0, static_cast<std::int64_t>(size))) : missing;
    }
    inline void append(rp::value&) {}
    template <class First, class... Rest>
    inline void append(rp::value& list, const First& first, const Rest&... rest) {
        list.push(rp::value(first));
        append(list, rest...);
    }
    template <class... Items>
    inline rp::value list(const Items&... items) {
        rp::value result = rp::value::array();
        append(result, items...);
        return result;
    }
}  // namespace rp_bridge

namespace library {
    using rp_bridge::bytesIn;
    using rp_bridge::characterSize;
    using rp_bridge::contentOf;
    using rp_bridge::append;
    using rp_bridge::isText;
    using rp_bridge::list;
    using rp_bridge::position;
}

#endif  // RP_BRIDGE_LIGHT

#pragma pop_macro("A")
#pragma pop_macro("C")
#pragma pop_macro("F")
#pragma pop_macro("I")
#pragma pop_macro("M")
#pragma pop_macro("R")
#pragma pop_macro("T")

#ifdef RP_LIBRARY
#define RP_EXPORT static
#else
#define RP_EXPORT extern "C" __attribute__((visibility("default")))
#endif
#define RP_PARAMETERS \
    const RpHost *host, [[maybe_unused]] void *self, RpValue *const *values, char *flags, std::size_t count, RpValue *result, RpFailure *failure
#define RP_GUARD(...) \
    ::rp_bridge::guard(host, values, flags, count, result, failure, [&]([[maybe_unused]] const ::rp_bridge::Call& call) -> int { __VA_ARGS__ })
