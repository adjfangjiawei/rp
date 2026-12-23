#pragma once

#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "Frontend/Diagnostic/Diagnostic.h"

namespace rp {
    namespace frontend {

        struct Expr;
        struct Stmt;
        using ExprPtr = std::unique_ptr<Expr>;
        using Program = std::vector<Stmt>;

        enum class BinaryOp {
            Add,
            Sub,
            Mul,
            Div,
            Mod,
            Equal,
            NotEqual,
            Less,
            LessEqual,
            Greater,
            GreaterEqual
        };

        // 整数字面量
        struct NumberExpr {
            long long value;
        };

        // 变量引用，未赋值过的变量值为0
        struct VariableExpr {
            std::string name;
        };

        // 取负
        struct NegateExpr {
            ExprPtr operand;
        };

        // 二元运算，比较运算的结果为0或1
        struct BinaryExpr {
            BinaryOp op;
            ExprPtr lhs;
            ExprPtr rhs;
        };

        struct Expr {
            SourceLocation location;
            std::variant<NumberExpr, VariableExpr, NegateExpr, BinaryExpr> node;
        };

        // print 表达式
        struct PrintStmt {
            ExprPtr value;
        };

        // 变量 = 表达式；↑ 也会展开成赋值
        struct AssignStmt {
            std::string name;
            ExprPtr value;
        };

        // while 条件 { 语句 }，循环体不引入新的作用域
        struct WhileStmt {
            ExprPtr condition;
            Program body;
        };

        struct Stmt {
            std::variant<PrintStmt, AssignStmt, WhileStmt> node;
        };

    }  // namespace frontend
}  // namespace rp
