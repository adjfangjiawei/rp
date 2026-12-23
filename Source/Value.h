#pragma once

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace rp {

    struct Array;
    struct Object;
    struct Multi;

    // 独占的堆对象，复制时深拷贝，因此 b=a 之后修改 a 不会影响 b
    template <typename T>
    class Box {
      public:
        explicit Box(T value) : pointer(std::make_unique<T>(std::move(value))) {}
        Box(const Box& other) : pointer(std::make_unique<T>(*other)) {}
        Box(Box&&) noexcept = default;
        Box& operator=(const Box& other) { return *this = Box(other); }
        Box& operator=(Box&&) noexcept = default;

        T& operator*() { return *pointer; }
        const T& operator*() const { return *pointer; }
        T* operator->() { return pointer.get(); }
        const T* operator->() const { return pointer.get(); }

      private:
        std::unique_ptr<T> pointer;
    };

    // rp 的值，未赋值的变量为整数0
    struct Value {
        std::variant<long long, double, bool, std::nullptr_t, std::string, Box<Array>, Box<Object>, Box<Multi>> data =
            0LL;

        const Multi* multi() const;
        Array* array();
        Object* object();
        int depth() const;  // JSON 嵌套层数，标量为0
        const char* typeName() const;
    };

    struct Array {
        std::vector<Value> items;
    };

    // 对象的一个键值对。被 bind 的变量与所在对象共享它，因此修改双向可见
    struct Slot {
        std::string key;
        std::string variable;  // 不加引号的键所用的变量名，加引号的键为空
        Value value;
        Object* owner = nullptr;  // bind 时设置
        bool attached = true;     // 所在对象销毁后为 false
    };

    // 对象对键值对的持有。复制得到独立的键值对，移动则保持绑定关系
    class Member {
      public:
        Member(std::string key, std::string variable, Value value)
            : slot(std::make_shared<Slot>(Slot{std::move(key), std::move(variable), std::move(value)})) {}
        Member(const Member& other) : Member(other->key, other->variable, other->value) {}
        Member(Member&& other) noexcept = default;
        Member& operator=(Member other) noexcept {
            slot.swap(other.slot);
            return *this;
        }
        ~Member() {
            if (slot) slot->attached = false;
        }

        Slot* operator->() { return slot.get(); }
        const Slot* operator->() const { return slot.get(); }
        const std::shared_ptr<Slot>& shared() const { return slot; }

      private:
        std::shared_ptr<Slot> slot;
    };

    // 保持键的书写顺序。除匿名键 "" 外，键名不重复
    struct Object {
        std::vector<Member> members;

        Member* findVariable(const std::string& name);
        Member* findKey(const std::string& text);
    };

    // 多值，由 (b↑c↑) 这样的 ↑ 链产生；至少两个元素，元素不会再是多值
    struct Multi {
        std::vector<Value> items;
    };

    // print 的文本：顶层字符串原样输出，多值以逗号分隔，其余为紧凑 JSON
    std::string toText(const Value& value);

    // 整数与浮点数按数值比较，对象不计键的顺序
    bool equal(const Value& lhs, const Value& rhs);

}  // namespace rp
