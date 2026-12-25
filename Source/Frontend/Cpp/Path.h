#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "Error.h"
#include "Value.h"

// 运行时使用的变量路径、运算符和箭头，编译出的程序也用到其中的编号
namespace rp {

    struct Expr;  // 只有解释器用到

    enum class BinaryOp { Add, Sub, Mul, Div, IntDiv, Mod, Pow, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, And, Or };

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
        int derefDepth = 0;  // 前面的 * 个数：*p 为 1，**pp 为 2
        bool unsafe = false;  // unsafe *p：与 *p; 相同，只登记层级，分配等到用时
        bool unique = false;  // unique *p：独占指针变量；h=p 是移动（所有权转移，p 变为 none）
        bool weak = false;    // weak *p：弱引用；从别的指针变量赋值时不延长所指单元的寿命

        // 运行时查到的变量，epoch 相符时有效，免去再次按名字查找
        mutable Ref* cached = nullptr;
        mutable unsigned long long epoch = 0;

        bool hasComputedIndex() const {
            return std::any_of(segments.begin(), segments.end(), [](const Segment& s) { return s.index != nullptr; });
        }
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

}  // namespace rp
