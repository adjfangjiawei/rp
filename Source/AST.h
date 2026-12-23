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

    // 点号后的一段：单词 .hello、带引号的键名 ."hello"、下标 .0
    struct Segment {
        enum Kind { Word, Quoted, Index } kind;
        std::string text;
    };

    // 变量或其内部元素：a、a.b.0，可读可写
    struct Path {
        std::string name;
        std::vector<Segment> segments;
        Location location;
    };

    struct NegateExpr {
        ExprPtr operand;
    };

    struct BinaryExpr {
        BinaryOp op;
        ExprPtr lhs;
        ExprPtr rhs;
    };

    // ↑ 链中的一项：修改目标并产生它的新值；amount 为空表示自增1
    struct ArrowStep {
        Path target;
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
        struct Entry {
            std::string key;
            bool quoted;  // 不加引号的键取同名变量的值作为键名
            Location location;
            ExprPtr value;
        };
        std::vector<Entry> entries;
    };

    struct Expr {
        Location location;
        std::variant<LiteralExpr, Path, NegateExpr, BinaryExpr, ArrowExpr, ArrayExpr, ObjectExpr> node;
    };

    struct PrintStmt {
        ExprPtr value;
    };

    struct AssignStmt {
        Path target;
        ExprPtr value;
        bool toValue = false;  // 以 ':' 结尾：即使目标是键名，也改为修改它的值
    };

    // 键名或值 bind 变量
    struct BindStmt {
        Path target;
        std::string name;
    };

    // 单独成句的表达式，只取其中 ↑ 的副作用
    struct ExprStmt {
        ExprPtr value;
    };

    // 循环体不引入新的作用域
    struct WhileStmt {
        ExprPtr condition;
        Program body;
    };

    struct Stmt {
        std::variant<PrintStmt, AssignStmt, BindStmt, ExprStmt, WhileStmt> node;
    };

}  // namespace rp
