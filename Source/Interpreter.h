#pragma once

#include <memory>
#include <ostream>
#include <string>
#include <unordered_map>

#include "AST.h"

namespace rp {

    // 直接遍历 AST 执行程序。所有变量共用一个作用域，运行时错误抛出 Error
    class Interpreter {
      public:
        explicit Interpreter(std::ostream& output) : output(output) {}

        void run(const Program& program);

      private:
        std::ostream& output;
        struct Variable {
            Value value;
            // 由 bind 绑定的键值对，绑定期间 value 不使用
            std::shared_ptr<Slot> slot = nullptr;
            bool toKey = false;  // 绑定到键名还是值
            int level = 0;       // 绑定处在 JSON 中的嵌套层数
        };
        std::unordered_map<std::string, Variable> variables;

        Value evaluate(const Expr& expr);
        Value evaluateArrow(const ArrowExpr& chain);
        Value evaluateArray(const ArrayExpr& array, Location location);
        Value evaluateObject(const ObjectExpr& object, Location location);

        // 变量整体的读写；未定义时读到整数0
        Variable* findVariable(const std::string& name);
        Value readVariable(const std::string& name);
        void writeVariable(const std::string& name, Value value, Location location);

        // 路径的读写。最后一段可能指向键名而不是值，见 refersToKey
        Value read(const Path& path);
        void write(const Path& path, Value value, bool toValue);
        void bind(const BindStmt& stmt);

        // 进入容器的一段。对象中没有这个键时，create 为真则新建，否则返回空指针
        Value* descend(Value& container, const Segment& segment, Location location, bool create);
    };

}  // namespace rp
