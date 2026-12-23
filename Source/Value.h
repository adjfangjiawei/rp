#pragma once

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace rp {

    struct Value;
    struct Array;
    struct Object;
    struct Multi;

    // rp 的值。容器创建后不可变，因此复制只是共享指针；未赋值的变量为整数0
    struct Value {
        std::variant<long long,
                     double,
                     bool,
                     std::nullptr_t,
                     std::string,
                     std::shared_ptr<const Array>,
                     std::shared_ptr<const Object>,
                     std::shared_ptr<const Multi>>
            data = 0LL;

        const Multi* multi() const;
        int depth() const;  // JSON 嵌套层数，标量为0
        const char* typeName() const;
    };

    struct Array {
        std::vector<Value> items;
        int depth = 1;
    };

    // 保持键的书写顺序，键不重复
    struct Object {
        std::vector<std::pair<std::string, Value>> members;
        int depth = 1;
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
