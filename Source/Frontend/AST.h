#pragma once

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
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

    enum class BinaryOp { Add, Sub, Mul, Div, IntDiv, Mod, Pow, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

    struct LiteralExpr {
        Value value;
    };

    // 点号后的一段：单词 .hello、带引号的键名 ."hello"、下标 .0 或 [表达式]
    struct Segment {
        enum Kind { Word, Quoted, Index, Key } kind;  // Key 是 [表达式] 求得的字符串，指这个键的值
        std::string text;
        std::shared_ptr<const Expr> index = nullptr;  // 需要求值的下标，此时 text 为空
    };

    // 变量或其内部元素：a、a.b.0，可读可写
    struct Path {
        std::string name;
        std::vector<Segment> segments;
        Location location;

        // 运行时查到的变量，epoch 相符时有效，免去再次按名字查找
        mutable Ref* cached = nullptr;
        mutable unsigned long long epoch = 0;

        bool hasComputedIndex() const {
            return std::any_of(segments.begin(), segments.end(), [](const Segment& s) { return s.index != nullptr; });
        }
    };

    struct NegateExpr {
        ExprPtr operand;
    };

    struct BinaryExpr {
        BinaryOp op;
        ExprPtr lhs;
        ExprPtr rhs;

        // 右侧可能用箭头修改左侧的变量，只有确定不会时，左侧才免去复制
        inline bool canViewLeft() const;
    };

    // 连续的大小比较 a>b>c，即 a>b 且 b>c，每个操作数只求值一次
    struct CompareExpr {
        std::vector<ExprPtr> operands;
        std::vector<BinaryOp> ops;  // 比 operands 少一项
    };

    // 箭头串中的一步。正数 n 为连续 n 个 ↑：1 加、2 乘、3 乘方、4 以上为逐层迭代；
    // fall+n 为连续 n 个 ↓：2 除、3 对数、4 以上为迭代的次数
    namespace arrow {
        constexpr int down = 0;         // ↓    a=a-b
        constexpr int fall = 1000;
        constexpr int right = -1;       // →    b=a
        constexpr int left = -2;        // ←    a=b，没有右侧时清空 a
        constexpr int shiftRight = -3;  // →→   右移
        constexpr int shiftLeft = -4;   // ←←   左移
        constexpr int swap = -5;        // ←→   交换
        constexpr int join = -6;        // →←   组成元组，以后的各步作用于元组，其中的变量随之改变
        constexpr int insert = -8;      // ←←←  加入元素
        constexpr int remove = -9;      // →→→  移除元素，没有右侧时移除最后一个
        constexpr int clear = -7;       // 链首的 →a  先清空 a
    }  // namespace arrow

    // 箭头链中的一项：依次执行 ops 修改目标，产生它的新值。
    // amount 只用于末尾的一段竖直箭头或移位，其余的加减1、移1位，两个以上的 ↑ 则保持原值
    struct ArrowStep {
        Path target;
        ExprPtr base;  // 左侧是值或配对而不是变量时使用，此时没有 target
        std::vector<int> ops;
        ExprPtr amount;
        Location location;
    };

    // 只有一项时结果是单个值，多项时结果是元组
    struct ArrowExpr {
        std::vector<ArrowStep> steps;
    };

    // 箭头优先于点号：a↑b.x 是从 a↑b 的结果中取 x
    struct AccessExpr {
        ExprPtr base;
        Path path;  // 只使用 segments
    };

    // a←→b 交换，a→←b 不变，优先级最高。两者组成元组，其中的变量与元组的各项绑定，修改元组就会修改它们
    struct PairExpr {
        struct Step {
            bool swap;
            ExprPtr operand;
        };
        ExprPtr first;
        std::vector<Step> steps;
    };

    // 单独的 → ← 从左到右依次执行，每一步以右侧的变量（或元组）作为下一步的左侧
    struct FlowStep {
        enum Kind {
            Nothing,  // a→    空操作
            Assign,   // a→b   b=a，右侧有多个变量时逐项赋值
            Take,     // a←b   a=b，左侧有多个变量时逐项赋值
            Clear     // a←    清空 a
        } kind;
        ExprPtr operand;
        Location location = {};  // 没有右侧时箭头的位置
    };

    struct FlowExpr {
        ExprPtr first;
        bool clear;  // →a：先清空 a
        std::vector<FlowStep> steps;

        // 左侧的元组或配对是一组变量，而不只是一个值
        inline bool startsWithTargets() const;
    };

    // 元组 @1,3@
    struct TupleExpr {
        std::vector<ExprPtr> items;
    };

    struct ArrayExpr {
        std::vector<ExprPtr> items;
    };

    // 集合 {1,2}
    struct SetExpr {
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

    // h j=h.Dog 右侧的值，须属于声明的类型：枚举，或结构体及其派生的结构体
    struct StructDef;
    // meta{x}，x 是结构体的实例；写结构体的名字时，解析为新建一个实例
    struct MetaExpr {
        ExprPtr value;
    };

    struct TypedExpr {
        ExprPtr value;
        const StructDef* structure;
        const EnumType* enumeration;
    };

    struct Function;
    struct LibraryFunction;

    // 函数调用 dog(x,5,y)、x.dog(5)，或建立结构体的实例 j()。省略全部输出参数时，它们从 0 开始，只用来产生结果
    struct Call {
        std::string name;
        Location location;
        std::vector<ExprPtr> args;
        std::vector<std::string> names;      // f.call("j"=5) 中各参数的名字，按位置传入的为空；都没有名字时没有内容
        bool statement = false;              // 单独成句，不需要结果
        const Function* function = nullptr;  // 全部解析完后填入，因此可以先调用后定义
        const LibraryFunction* library = nullptr;  // 标准库中不用 rp 写成的函数

        const StructDef* inside = nullptr;     // 写在哪个结构体的函数中
        const StructDef* structure = nullptr;  // 要建立的结构体，同样在最后填入
        bool method = false;                   // 结构体的函数，执行时按实例的类型查找
        ExprPtr base;                          // x.dog() 中的 x，为空时是当前实例
        const StructDef* fixed = nullptr;      // j.dog()：执行 j 中的函数，不管它是否已被重写

        inline bool omitsOutputs() const;
    };

    struct CallExpr {
        std::shared_ptr<Call> call;
    };

    struct Expr {
        Location location;
        std::variant<LiteralExpr, Path, NegateExpr, BinaryExpr, CompareExpr, ArrowExpr, AccessExpr, PairExpr, FlowExpr, TupleExpr, ArrayExpr, SetExpr, ObjectExpr, BindExpr, CallExpr, TypedExpr, MetaExpr> node;
    };

    // k.member("a")：取得的可以是变量本身，因此能用在 bind 之后
    inline bool isMember(const Expr& expr) {
        auto* call = std::get_if<CallExpr>(&expr.node);
        return call && call->call->method && call->call->base && call->call->name == "member";
    }

    inline bool BinaryExpr::canViewLeft() const {
        auto* path = std::get_if<Path>(&rhs->node);
        return path ? !path->hasComputedIndex() : std::holds_alternative<LiteralExpr>(rhs->node);
    }

    inline bool FlowExpr::startsWithTargets() const {
        bool modified = !steps.empty() && (steps[0].kind == FlowStep::Take || steps[0].kind == FlowStep::Clear);
        return modified || std::holds_alternative<PairExpr>(first->node);
    }

    struct PrintStmt {
        ExprPtr value;
    };

    struct AssignStmt {
        Path target;
        ExprPtr value;  // 为空表示缺省赋值 a=
        bool toValue = false;  // 以 ':' 结尾：即使目标是键名，也改为修改它的值
    };

    // 路径 bind 路径，或 路径 bind 字面量；unbind 路径 没有 source
    struct BindStmt {
        Path target;
        ExprPtr source;
    };

    // 单独成句的表达式，只取其中 ↑ 的副作用
    struct ExprStmt {
        ExprPtr value;
    };

    // 范围循环 a:x→y←z。连续同向的箭头合为一段，每段从箭尾到箭头，不含箭头一端
    struct Range {
        std::optional<Path> name;
        std::vector<ExprPtr> bounds;
        std::vector<bool> forward;  // 相邻两个边界之间是 → 还是 ←，比 bounds 少一项

        struct Segment {
            size_t from, to;  // bounds 的下标
        };

        std::vector<Segment> segments() const {
            std::vector<Segment> result;
            for (size_t begin = 0; begin < forward.size();) {
                size_t end = begin + 1;
                while (end < forward.size() && forward[end] == forward[begin]) ++end;
                result.push_back(forward[begin] ? Segment{begin, end} : Segment{end, begin});
                begin = end;
            }
            return result;
        }
    };

    // while、if 与 '{' 之间的部分：[初始化;] 条件。初始化改动的变量只在这条语句内有效
    struct Header {
        Program init;
        std::vector<bool> once;         // init 中写有 global 的语句，只在第一次执行到时执行
        std::set<std::string> statics;  // 写有 global、由这条语句专有的变量，下次执行时仍保留
        ExprPtr condition;  // 范围循环没有条件
        Range range;
    };

    struct WhileStmt {
        Header header;
        Program body;
        std::vector<Path> fresh;  // 只在循环体中出现的变量，每次循环都是新的
    };

    struct IfStmt {
        // 执行第一个条件成立的分支；不带条件的 else 没有 header.condition，只能在最后
        struct Branch {
            Header header;
            Program body;
        };
        std::vector<Branch> branches;
    };

    // 函数定义 dog a ↑,b ↓{...}。参数和其他变量都只在一次调用内有效，outer 和 statics 中的除外
    struct Function {
        struct Parameter {
            std::string name;
            bool output;  // a↑ 与调用处的变量是同一个；a↓ 是副本
            bool viewed = false;  // 标准库的函数只读取这个输入参数，不必复制
        };
        std::string name;
        Location location;
        std::vector<Parameter> parameters;
        std::set<std::string> outer;    // 定义之前写过 global，与外面共用的变量
        std::set<std::string> members;  // 结构体的函数中，指当前实例的变量
        std::map<std::string, const Function*> captured;  // 定义在函数内时，外层函数在此之前写过 global 的变量及其所属函数
        const StructDef* owner = nullptr;                 // 在结构体的函数中，包括其中定义的函数
        std::set<std::string> statics;  // 函数内写有 global，函数专有、各次调用共用的变量
        Program init;                   // 函数内写有 global 的语句，只在声明函数时执行一次
        Program body;
        bool isPublic = false;  // 只用于结构体的函数
        bool library = false;   // 标准库的函数，其中的错误算在调用处
        bool nested = false;    // 定义在另一个函数中

        size_t outputs() const {
            return static_cast<size_t>(std::count_if(parameters.begin(), parameters.end(), [](const Parameter& p) { return p.output; }));
        }
    };

    struct FunctionStmt {
        std::shared_ptr<Function> function;
    };

    // 结构体 struct p↑j{a ↑;b ↓=5;↑ get r ↑{r=b}}
    struct StructDef {
        struct Field {
            std::string name;
            bool isPublic;
        };
        std::string name;
        std::shared_ptr<StructDef> base;
        std::vector<Field> fields;                       // 不含基结构体的
        std::vector<std::shared_ptr<Function>> methods;  // 同上
        std::vector<std::shared_ptr<StructDef>> structs;  // 定义在其中的结构体和枚举
        std::vector<std::shared_ptr<EnumType>> enums;
        bool complete = false;                           // 已解析完
        bool library = false;                            // 标准库中的结构体
        Function init;                                   // 依次为 fields 赋初值，建立实例时执行

        const Function* findOwn(const std::string& name) const {
            for (const auto& method : methods) {
                if (method->name == name) return method.get();
            }
            return nullptr;
        }
    };

    struct StructStmt {
        std::shared_ptr<StructDef> structure;
    };

    // 只用来保存类型，各项在解析时就换成了值
    struct EnumStmt {
        std::shared_ptr<EnumType> type;
    };

    struct Stmt {
        std::variant<PrintStmt, AssignStmt, BindStmt, ExprStmt, WhileStmt, IfStmt, FunctionStmt, StructStmt, EnumStmt> node;
    };

    inline bool Call::omitsOutputs() const { return args.size() != function->parameters.size(); }

}  // namespace rp
