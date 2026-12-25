#pragma once

#include <ostream>
#include <unordered_map>

#include "AST.h"
#include "Runtime.h"

namespace rp {

    // switch 的 case 体中单独一行的 ↓ 落入下一个 case 的内部信号
    struct Fallthrough {};

    // 直接遍历 AST 执行程序
    class Interpreter {
      public:
        explicit Interpreter(std::ostream& output);

        void run(const Program& program);

      private:
        using Operand = Runtime::Operand;

        Runtime runtime;
        std::unordered_map<const void*, Runtime::Scope*> scopes;  // 以 Function 或 Header 的地址为键

        void execute(const Program& program);
        void execute(const Stmt& stmt);
        std::unordered_map<const StructDef*, Runtime::Type*> types;

        bool initialize(const Header& header);              // 返回是否需要恢复
        Runtime::Scope* scopeOf(const Function& function);
        Runtime::Type* typeOf(const StructDef& structure);
        void declare(const StructDef& structure);
        Runtime::Scope* declare(const Function& function);  // 首次声明或调用时执行其中的 global 语句
        void runRange(const WhileStmt& loop);
        void assign(const AssignStmt& stmt);
        void runSwitch(const SwitchStmt& stmt);
        void bind(const BindStmt& stmt);

        Value evaluate(const Expr& expr);
        Value view(const Expr& expr);         // 变量不作复制，只能在变量被修改之前使用
        Operand reference(const Expr& expr);  // 变量不取值，其余求值
        Operand resolve(const Path& path);    // 求出 [表达式] 形式的下标，使每个下标只求值一次
        Operand slotsOf(const Expr& expr);    // 变量、元组或配对的各项
        bool adjustInteger(const ArrowStep& step, Value* result);  // 整数变量的 a↑、a↑b、a↓、a↓b，不适用时返回 false
        Value evaluateArrow(const ArrowExpr& chain, bool needResult);
        Value evaluateCall(const Call& call);
        Value evaluateMethod(const Call& call);
        Value create(const StructDef& structure, Location location);
        Value evaluateFlow(const FlowExpr& flow, bool needResult);

        // 字面量及其元素。linking 为真时处于 bind 之内，变量按引用放入
        Value evaluateArray(const ArrayExpr& array, bool linking);
        Value evaluateObject(const ObjectExpr& object, bool linking);
        Ref evaluateItem(const Expr& expr, bool linking);
    };

}  // namespace rp
