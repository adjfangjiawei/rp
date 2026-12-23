#pragma once

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "Error.h"
#include "Value.h"

namespace rp {

    struct Expr;
    struct Stmt;
    using ExprPtr = std::unique_ptr<Expr>;
    using Program = std::vector<Stmt>;

    enum class BinaryOp { Add, Sub, Mul, Div, Mod, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

    struct LiteralExpr {
        Value value;
    };

    struct VariableExpr {
        std::string name;
    };

    struct NegateExpr {
        ExprPtr operand;
    };

    struct BinaryExpr {
        BinaryOp op;
        ExprPtr lhs;
        ExprPtr rhs;
    };

    // ↑ 链中的一项：修改一个变量并产生它的新值；amount 为空表示自增1
    struct ArrowStep {
        std::string name;
        ExprPtr amount;
        Location location;
    };

    // 只有一项时结果是单个值，多项时结果是多值
    struct ArrowExpr {
        std::vector<ArrowStep> steps;
    };

    struct ArrayExpr {
        std::vector<ExprPtr> items;
    };

    struct ObjectExpr {
        std::vector<std::pair<std::string, ExprPtr>> members;
    };

    struct Expr {
        Location location;
        std::variant<LiteralExpr, VariableExpr, NegateExpr, BinaryExpr, ArrowExpr, ArrayExpr, ObjectExpr> node;
    };

    struct PrintStmt {
        ExprPtr value;
    };

    struct AssignStmt {
        std::string name;
        ExprPtr value;
    };

    // 单独成句的 ↑ 链，只取其副作用
    struct ArrowStmt {
        ExprPtr value;
    };

    // 循环体不引入新的作用域
    struct WhileStmt {
        ExprPtr condition;
        Program body;
    };

    struct Stmt {
        std::variant<PrintStmt, AssignStmt, ArrowStmt, WhileStmt> node;
    };

}  // namespace rp
