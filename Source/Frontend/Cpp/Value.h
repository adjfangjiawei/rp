#pragma once

#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "Bytes.h"
#include "Error.h"

namespace rp {

    // JSON、括号和代码块的最大嵌套层数，防止递归耗尽栈空间
    constexpr int maxDepth = 1000;

    struct Array;
    struct Object;
    struct Tuple;
    struct Set;
    struct Struct;
    struct Native;
    struct Foreign;

    // 对从未有过的变量作缺省赋值 a= 得到的空值
    struct None {
        bool operator==(const None&) const = default;
    };

    // 枚举 enum h{Dog,Cat}，没有名字时 name 为空
    struct EnumType {
        struct Member {
            std::string name;
            long long value;
        };
        std::string name;
        std::vector<Member> members;
    };

    // 枚举的一项，值相同的视为相等
    struct Enum {
        const EnumType* type;
        size_t index;

        long long value() const { return type->members[index].value; }
        std::string text() const { return (type->name.empty() ? "" : type->name + ".") + type->members[index].name; }
        bool operator==(const Enum& other) const { return type == other.type && value() == other.value(); }
    };

    // meta{x}：结构体的实例，或它的一个函数。副本指的是同一个实例
    struct Meta {
        std::shared_ptr<Struct> instance;
        std::string method;  // 为空时是实例本身

        std::string text() const;
        bool operator==(const Meta&) const = default;
    };

    struct Cell;
    struct Pointer;

    // rp 的值，未赋值的变量为整数0。C++ 层面的复制只共享数组和对象，深拷贝用 copyInto
    struct Value {
        std::variant<long long, double, bool, std::nullptr_t, std::string, std::shared_ptr<Array>,
                     std::shared_ptr<Object>, std::shared_ptr<Tuple>, None, std::shared_ptr<Set>, std::shared_ptr<Struct>, Enum, Meta,
                     std::shared_ptr<Bytes>, std::shared_ptr<const Native>, std::shared_ptr<const Foreign>,
                     std::shared_ptr<Pointer>>
            data = 0LL;

        Array* array() const;
        Object* object() const;
        Tuple* tuple() const;
        Set* set() const;
        Struct* instance() const;
        Bytes* bytes() const;
        bool isNone() const { return std::holds_alternative<None>(data); }
        bool isContainer() const { return array() || object() || tuple() || set() || instance() || bytes() || pointer(); }
        const Native* native() const;    // C++ 的函数
        const Foreign* foreign() const;  // C++ 的对象
        Pointer* pointer() {
            auto* found = std::get_if<std::shared_ptr<Pointer>>(&data);
            return found ? found->get() : nullptr;
        }
        const Pointer* pointer() const {
            auto* found = std::get_if<std::shared_ptr<Pointer>>(&data);
            return found ? found->get() : nullptr;
        }
        const char* typeName() const;
    };

    // 存放值的单元。变量、数组元素、对象的键名和值各占一个，bind 就是让多处共用同一个单元
    struct Cell {
        Value value;
        std::vector<Object*> owners;  // 把本单元用作键名的对象，每用一次记一项
        bool tracked = false;         // 已由 CellTracker 登记
        bool watched = false;         // 与 Object::watch 不为空的对象共用，修改时要通知它
        bool inJson = false;          // 曾放在数组或对象中，与别处共用时不能存放元组
        int borrowed = 0;             // 作为输出参数时，函数内的引用个数。它们不算与别处共用
        int ptrDepth = 0;             // 作为堆变量声明过的指针层级，0 不是指针变量
        bool ptrUnsafe = false;       // unsafe 声明：声明时立即分配
        bool ptrUnique = false;       // unique 声明：独占，赋值给别的变量时是移动
        bool ptrWeak = false;         // weak 声明：从别的指针变量赋值得到的是弱引用
    };
    using Ref = std::shared_ptr<Cell>;

    // 堆指针：target 是所指的单元（堆单元，或被 address() 取址的单元），多处共用时与 shared_ptr 相同；
    // 为空表示空指针（声明过但还没分配）。bound 为 1 表示绑定，0 是地址值
    struct Pointer {
        Ref target;
        int bound = 1;  // 0 是地址值（getaddress 的结果，只是普通值），1 是绑定（赋值后变量一体于所指单元）
        bool allocated = false;
        long long raw = 0;   // address(整数) 转换来的原始地址：没有所指单元，解引用报非法地址
        bool isRaw = false;
        std::shared_ptr<Array> array;  // 非空时是数组元素的地址，index 是其中的偏移（可用 ↑↓ 移位）
        long long index = 0;
        std::weak_ptr<Cell> weakTarget;  // isWeak 时所指的单元（弱引用，不延长寿命）
        bool isWeak = false;             // weak 声明从别的指针变量赋值得到：target 为空，实际所指在 weakTarget

        // 当前所指的单元：强指针是 target，弱引用是 weakTarget 锁定的（已过期时为空）
        Ref locked() const { return isWeak ? weakTarget.lock() : target; }
        bool isNull() const { return !isRaw && !locked(); }
        bool operator==(const Pointer& other) const {
            return target == other.target && weakTarget.lock() == other.weakTarget.lock() &&
                   bound == other.bound && allocated == other.allocated && raw == other.raw &&
                   isRaw == other.isRaw && array == other.array && index == other.index && isWeak == other.isWeak;
        }
        bool operator!=(const Pointer& other) const { return !(*this == other); }
    };

    Ref makeCell(Value value = {});

    // 下标从 first 到 first+个数-1 连续。在前面补元素时 first 减小，已有元素的下标不变
    struct Array {
        std::deque<Ref> items;
        long long first = 0;
        bool visiting = false;  // 正在打印，用于识别循环引用

        Array() = default;
        Array(const Array&) = delete;
        ~Array();
    };

    struct Member {
        Ref key;
        std::string variable;  // 不加引号的键所用的变量名，加引号的键为空
        Ref value;
        bool linked = false;  // 键名绑定到 variable，此时 a.hello 指键名而不是值
    };

    // 对象改变之后调用 function(对象,id,键名)，键名为 none 时表示可能有多处改变
    struct Watch {
        Meta function;
        Value id;
    };

    // 保持键的书写顺序。除匿名键 "" 外，键名不重复
    struct Object {
        std::vector<Member> members;
        bool visiting = false;
        std::unique_ptr<Watch> watch;  // 不为空时，赋值不复制这个对象，各处用的是同一个

        Object() = default;
        Object(const Object&) = delete;
        ~Object();

        Member& add(Member member);
        void replace(Member& old, Member member);
        void remove(Member& member);
        Member* findVariable(const std::string& name);
        Member* findKey(const std::string& text);
        void forget() { index = nullptr; }  // 键名将要改变

      private:
        std::unique_ptr<std::unordered_map<std::string, size_t>> index;  // 键较多时，各个键名的位置
        size_t variables = 0;                                            // 有几个键的 variable 不为空
    };

    // 元组 @1,3@，也由 a→←b 和 (b↑c↑) 产生。至少两项，项数固定，各项不会再是元组；放入数组或对象时成为数组，在结构体中仍是元组
    struct Tuple {
        std::vector<Ref> items;
    };

    // 集合 {1,2}，空集 {,}。元素不重复，保持加入的顺序；元素不能单独修改或绑定，因此副本之间可以共享
    struct Set {
        std::vector<Value> items;

        bool add(Value value, Location location);  // 已有相等的元素时返回 false
        bool remove(const Value& value, Location location);
        void removeLast(Location location);
        bool has(const Value& value, Location location) const;
        bool contains(const Set& other) const;

      private:
        std::unordered_set<std::string> identities;  // 每个元素的 identityOf
    };

    struct StructType {
        struct Field {
            std::string name;
            bool isPublic;
            const StructType* owner;  // 声明它的结构体，私有时只有其中的函数可以访问
        };
        std::string name;
        const StructType* base = nullptr;
        std::vector<Field> fields;  // 基结构体的在前，名字不重复
        mutable std::unordered_map<std::string, const Field*> fieldIndex;
        mutable size_t fieldIndexSize = 0;  // 字段数变化时重建索引

        const Field* findField(const std::string& name) const;
    };

    // 结构体的一个实例，变量的个数固定
    struct Struct {
        const StructType* type;
        std::unordered_map<std::string, Ref> fields;
        bool visiting = false;

        explicit Struct(const StructType* type) : type(type) {}
        Struct(const Struct&) = delete;
        ~Struct();
    };

    // 登记可能构成循环引用的单元，析构时断开它们，否则引用计数无法释放
    class CellTracker {
      public:
        CellTracker() = default;
        CellTracker(const CellTracker&) = delete;
        ~CellTracker();
        void track(const Ref& cell);

      private:
        std::vector<std::weak_ptr<Cell>> cells;
        size_t limit = 1024;  // 登记数达到它时清理已释放的单元
    };

    // 把 source 的值深拷贝到 target。内部共用的单元在副本中仍共用，指向 source 自身的引用改为指向 target
    void copyInto(const Ref& target, const Ref& source, CellTracker& tracker, Location location);

    // print 的文本：顶层字符串原样输出，元组以逗号分隔，其余为紧凑 JSON；
    // 循环引用回到外层时写作 {...} 或 [...]
    std::string toText(const Value& value, Location location = {});

    // 整数与浮点数按数值比较，对象不计键的顺序
    bool equal(const Value& lhs, const Value& rhs, Location location);

}  // namespace rp
