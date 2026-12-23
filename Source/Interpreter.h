#pragma once

#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AST.h"

namespace rp {

    // 直接遍历 AST 执行程序。所有变量共用一个作用域，运行时错误抛出 Error
    class Interpreter {
      public:
        explicit Interpreter(std::ostream& output) : output(output) {}

        void run(const Program& program);

      private:
        // 路径所指的单元；ref 为空表示不存在。key 表示指向的是键名而不是值
        struct Place {
            Ref* ref = nullptr;
            bool key = false;
        };

        std::ostream& output;
        CellTracker tracker;
        std::unordered_map<std::string, Ref> variables;
        int scratchCount = 0;  // 正在使用的临时变量个数，见 evaluateArrow

        void runRange(const WhileStmt& loop);

        // 被初始化改动的变量及其原来的单元，原来没有时为空
        using Locals = std::vector<std::pair<std::string, Ref>>;
        Locals* locals = nullptr;  // 只在执行初始化时有值

        Locals initialize(const Program& init);
        void restore(Locals& saved);
        void localize(const std::string& name);  // 初始化改动变量之前，先换成一份副本

        // evaluate 的结果与变量无关；view 对路径不作复制，只能在变量被修改之前使用
        Value evaluate(const Expr& expr);
        Value view(const Expr& expr);
        Value copyOf(const Path& path);
        Value evaluateCompare(const CompareExpr& compare);
        Value evaluateArrow(const ArrowExpr& chain, bool needResult = true);
        Value insert(const Value& container, const Value& element, Location location);        // a→→→x
        Value remove(const Value& container, const Value* element, Location location);  // a←←←x，没有 x 时移除最后一个
        Value evaluateFlow(const FlowExpr& flow, bool needResult);

        // 元组中的一项：变量，或者一个值
        struct Slot {
            std::optional<Path> path;
            Value value;
        };
        std::vector<Slot> evaluatePair(const PairExpr& pair);  // 执行其中的交换
        std::vector<Slot> slotsOf(const Expr& expr);           // 元组或配对的各项
        Value tupleOf(const std::vector<Slot>& slots);
        // 逐项赋值，单个值赋给每一项。sizes 为各项占用的个数，默认都是1
        void spread(const Value& value, const std::vector<Slot>& targets, Location location, const std::vector<size_t>& sizes = {});
        Value evaluateAccess(const AccessExpr& access);

        // 字面量及其元素。linking 为真时处于 bind 之内，变量按引用放入
        Value evaluateArray(const ArrayExpr& array, bool linking);
        Value evaluateObject(const ObjectExpr& object, bool linking);
        Ref evaluateItem(const Expr& expr, bool linking);
        Ref evaluateKey(const ObjectExpr::Entry& entry, bool link);

        // 求出 [表达式] 形式的下标，使每个下标只求值一次。没有时返回 path 本身，否则结果存于 storage
        const Path& resolve(const Path& path, std::optional<Path>& storage);

        // 以下的路径须先经 resolve 处理。不存在的位置读到缺省值：值为0，键名为 ""
        Value read(const Path& path);
        static Value valueAt(const Place& place, const Path& path);
        void write(const Path& path, Value value, bool toValue);
        void assign(const AssignStmt& stmt);
        void assignPath(const Path& target, const Path& source, bool toValue);  // target=source，保留内部的绑定关系
        void reset(const Path& path, bool toValue);                             // path=
        void swap(const Path& left, const Path& right);
        Value detach(const Value& value, Location location);  // 与原值不共用单元的副本
        void bind(const BindStmt& stmt);

        // create 为真时补上缺少的变量、键和数组元素；toValue 为真时总是指向值
        Place locate(const Path& path, bool create, bool toValue = false);
        // 从 place 开始逐段进入；created 表示 place 是刚补上的
        Place walk(Place place, bool created, const Path& path, bool create, bool toValue);
        long long indexOf(const Segment& segment, Location location);
        Place descend(Value& container, const Segment& segment, Location location, bool create);
        Ref link(const Path& path);
    };

}  // namespace rp
