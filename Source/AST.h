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

    enum class BinaryOp { Add, Sub, Mul, Div, IntDiv, Mod, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

    struct LiteralExpr {
        Value value;
    };

    // 点号后的一段：单词 .hello、带引号的键名 ."hello"、下标 .0 或 [表达式]
    struct Segment {
        enum Kind { Word, Quoted, Index } kind;
        std::string text;
        std::shared_ptr<const Expr> index = nullptr;  // 需要求值的下标，此时 text 为空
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

    // 箭头链中的一项：依次以每个箭头修改目标，产生它的新值；amount 为空表示1
    struct ArrowStep {
        Path target;
        std::vector<BinaryOp> ops;  // ↑ 为 Add，↓ 为 Sub
        ExprPtr amount;
        Location location;
    };

    // 只有一项时结果是单个值，多项时结果是多值
    struct ArrowExpr {
        std::vector<ArrowStep> steps;
        // 紧凑写出的 a↑b 也可能是名为 "a↑b" 的变量，已定义时优先取它；name 为空表示不可能
        Path superscript;
    };

    struct ArrayExpr {
        std::vector<ExprPtr> items;
    };

    struct ObjectExpr {
        struct Entry {
            std::string key;
            bool quoted;  // 不加引号的键取同名变量的值作为键名
            bool bound;   // 写作 bind 变量，键名随变量变化
            Location location;
            ExprPtr value;
        };
        std::vector<Entry> entries;
    };

    // 只出现在数组和对象字面量中：bind 后的变量、路径与字面量内的变量都按引用放入
    struct BindExpr {
        ExprPtr source;
    };

    struct Expr {
        Location location;
        std::variant<LiteralExpr, Path, NegateExpr, BinaryExpr, ArrowExpr, ArrayExpr, ObjectExpr, BindExpr> node;
    };

    struct PrintStmt {
        ExprPtr value;
    };

    struct AssignStmt {
        Path target;
        ExprPtr value;  // 为空表示缺省赋值 a=
        bool toValue = false;  // 以 ':' 结尾：即使目标是键名，也改为修改它的值
        bool superscript = false;  // 目标是 a↑b 这样的整体名字
    };

    // 路径 bind 路径，或 路径 bind 字面量
    struct BindStmt {
        Path target;
        ExprPtr source;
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
