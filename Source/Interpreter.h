#pragma once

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
        std::unordered_map<std::string, Value> variables;

        Value evaluate(const Expr& expr);
        Value evaluateArrow(const ArrowExpr& chain);
        Value evaluateArray(const ArrayExpr& array, Location location);
        Value evaluateObject(const ObjectExpr& object, Location location);
    };

}  // namespace rp
