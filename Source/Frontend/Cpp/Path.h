#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <cstddef>
#include <new>
#include <utility>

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
        long long number = 0;                          // kind 为 Index 且下标已求值时直接放整数，免去 text 的转换
        bool numbered = false;
        std::string shown() const { return numbered ? std::to_string(number) : text; }  // 报错时显示的下标
        // 结构体字段查找缓存：该段在某类型中的字段序号，避免每次按名字哈希查找；text 改变时由 setIndex 清掉
        mutable const StructType* fieldType = nullptr;
        mutable size_t fieldIndex = 0;
    };

    // 路径的段。段数不超过 4 时放在对象内，避免每次访问变量复制 Path 时分配，超过时与 vector 相同
    struct Segments {
        static constexpr size_t inlineCapacity = 4;
        Segment* heap = nullptr;
        size_t count = 0;
        size_t cap = inlineCapacity;
        alignas(Segment) unsigned char buffer[inlineCapacity * sizeof(Segment)];

        Segments() = default;
        Segments(const Segments& other) { copyFrom(other); }
        Segments(Segments&& other) noexcept { moveFrom(other); }
        Segments& operator=(const Segments& other) {
            if (this != &other) { destroy(); copyFrom(other); }
            return *this;
        }
        Segments& operator=(Segments&& other) noexcept {
            if (this != &other) { destroy(); moveFrom(other); }
            return *this;
        }
        ~Segments() { destroy(); }

        Segment* data() { return heap ? heap : reinterpret_cast<Segment*>(buffer); }
        const Segment* data() const { return heap ? heap : reinterpret_cast<const Segment*>(buffer); }
        bool empty() const { return count == 0; }
        size_t size() const { return count; }
        Segment& operator[](size_t i) { return data()[i]; }
        const Segment& operator[](size_t i) const { return data()[i]; }
        Segment& back() { return data()[count - 1]; }
        const Segment& back() const { return data()[count - 1]; }
        Segment& front() { return data()[0]; }
        const Segment& front() const { return data()[0]; }
        Segment* begin() { return data(); }
        const Segment* begin() const { return data(); }
        Segment* end() { return data() + count; }
        const Segment* end() const { return data() + count; }
        void push_back(const Segment& segment) { growIfFull(); new (data() + count) Segment(segment); ++count; }
        void push_back(Segment&& segment) { growIfFull(); new (data() + count) Segment(std::move(segment)); ++count; }
        template <typename... Args> Segment& emplace_back(Args&&... args) {
            growIfFull();
            new (data() + count) Segment{std::forward<Args>(args)...};
            return data()[count++];
        }
        void pop_back() { data()[--count].~Segment(); }
        void clear() { destroyElements(); count = 0; }

    private:
        void destroyElements() {
            Segment* p = data();
            for (size_t i = 0; i < count; ++i) p[i].~Segment();
        }
        void destroy() {
            destroyElements();
            if (heap) { ::operator delete(heap); heap = nullptr; }
            count = 0;
            cap = inlineCapacity;
        }
        void growIfFull() {
            if (count < cap) return;
            size_t next = cap * 2;
            Segment* fresh = static_cast<Segment*>(::operator new(next * sizeof(Segment)));
            Segment* old = data();
            for (size_t i = 0; i < count; ++i) new (fresh + i) Segment(std::move(old[i]));
            destroyElements();
            if (heap) ::operator delete(heap);
            heap = fresh;
            cap = next;
        }
        void copyFrom(const Segments& other) {
            if (other.count > inlineCapacity) {
                heap = static_cast<Segment*>(::operator new(other.count * sizeof(Segment)));
                cap = other.count;
            }
            const Segment* p = other.data();
            Segment* q = data();
            for (size_t i = 0; i < other.count; ++i) new (q + i) Segment(p[i]);
            count = other.count;
        }
        void moveFrom(Segments& other) noexcept {
            if (other.heap) {
                heap = other.heap;
                cap = other.cap;
                count = other.count;
                other.heap = nullptr;
                other.count = 0;
                other.cap = inlineCapacity;
            } else {
                Segment* p = other.data();
                Segment* q = data();
                for (size_t i = 0; i < other.count; ++i) new (q + i) Segment(std::move(p[i]));
                other.destroyElements();
                count = other.count;
                other.count = 0;
            }
        }
    };

    // 变量或其内部元素：a、a.b.0，可读可写
    struct Path {
        std::string name;
        Segments segments;
        Location location;
        int stars = 0;  // 前面的 * 个数：*p 为 1，**pp 为 2（写几个都一样，运行时只看是否为 0）
        bool unsafe = false;  // unsafe *p：与 *p; 相同，只登记，分配等到用时
        bool unique = false;  // unique *p：独占指针变量；h=p 是移动（所有权转移，p 变为 none）
        bool weak = false;    // weak *p：弱引用；从别的指针变量赋值时不延长所指单元的寿命

        // 运行时查到的变量，epoch 相符时有效，免去再次按名字查找
        mutable Ref* cached = nullptr;
        mutable unsigned long long epoch = 0;
        // 跨 epoch 的缓存：解析到全局/静态/字段时记下当时的 scope（字段还记 self），
        // 后来在同一 scope（与 self）里仍有效，不必每次调用都重新按名字查找。
        // 1 全局，2 静态（含捕获），3 字段，4 以 # 结尾必是全局，5 本次激活的局部变量
        mutable unsigned long long cachedFrame = 0;
        mutable const void* cachedScope = nullptr;
        mutable std::weak_ptr<Struct> cachedSelf;  // 字段的宿主可能先没了，用弱引用持有
        mutable int cachedKind = 0;
        // cachedKind==6（负缓存）时解析到的作用域类别：1 全局，2 静态表，3 字段，4 必全局，5 局部；2 时表在 cachedNegativeMap
        mutable int cachedNegativeKind = 0;
        mutable const void* cachedNegativeMap = nullptr;
        mutable unsigned long long savedVersion = 0;  // 上次确认没有被语句静态挡住时的 savedVersion 与帧深，两者不变时跳过检查
        mutable unsigned long long cachedGeneration = 0;  // 缓存属于哪个 Runtime（标准库的 AST 跨程序共用，换 Runtime 后缓存作废）
        mutable unsigned long long savedDepth = 0;
        mutable Path* cacheOrigin = nullptr;  // 本路径是副本(rp_variable_copy)时指向源槽位，解析结果回写过去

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
