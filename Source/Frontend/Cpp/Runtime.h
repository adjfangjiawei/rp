#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Path.h"

namespace rp {

    // 变量和各种运算的语义，由解释器和编译出的程序共用。所有变量共用一个作用域，运行时错误抛出 Error。
    // 传入的路径都已求出下标，不再含有表达式。不存在的位置读到缺省值：值为0，键名为 ""
    class Runtime {
      public:
        explicit Runtime(std::ostream& output);

        // 元组中的一项：变量，或者一个值
        struct Slot {
            std::optional<Path> path;
            Value value;
        };

        // 求值得到的操作数：变量、与元组各项绑定的多个变量，或者一个值
        struct Operand {
            const Path* path = nullptr;  // 指向语法树或常量中的路径，免去复制
            std::optional<Path> storage;
            std::vector<Slot> slots;
            Value value;

            Operand() = default;
            Operand(Value value) : value(std::move(value)) {}
            Operand(const Path* path) : path(path) {}
            Operand(Path path) : storage(std::move(path)) {}

            bool isPath() const { return path || storage; }
            const Path& ref() const { return storage ? *storage : *path; }
        };

        // 正在执行的箭头串：左侧已求值，右侧还没有
        struct Arrow {
            const int* ops = nullptr;
            size_t count = 0;
            Location location;
            Operand target;
            bool variable = false;     // 左侧是变量
            std::vector<Slot> bound;   // 左侧是元组时，与各项绑定的变量
            std::vector<size_t> sizes;  // 各项占用的个数
            Value initial;              // 求右侧之前的值
            int scratchBegin = 0;

            bool modifies(size_t begin) const;
        };

        // 正在构造的对象字面量
        struct ObjectBuilder {
            std::shared_ptr<Object> object = std::make_shared<Object>();
            std::unordered_map<std::string, size_t> index;
            bool stable = true;  // 含有绑定的键时，键名在求值过程中可能变化，不能使用 index
            Member pending;      // 已确定键名，等待它的值
            Location location;
        };

        void print(const Value& value, Location location);

        // 运算
        Value arithmetic(BinaryOp op, const Value& lhs, const Value& rhs, Location location);
        Value negate(const Value& value, Location location);
        static bool truth(const Value& value, Location location);
        // switch 匹配的相等比较：布尔与数值不合时视为不相等，而不是像 == 那样报错
        bool switchEqual(const Value& lhs, const Value& rhs, Location location);
        static long long rangeBound(const Value& value, Location location);

        // 函数调用：依次求出各个参数，enter 之后执行函数体，再用 leave 返回
        struct Argument {
            std::string name;
            bool output = false;
            Ref cell = nullptr;        // 输出参数处的变量还不存在时为空，在函数内同样不存在
            std::optional<Path> path;  // 输出到调用处的变量
            bool byte = false;         // 是一个字节，返回时总要写回
        };
        // 哪些名字不是局部变量，每个函数一份。初始化中写有 global 的 while、if 也各有一份，只用 statics
        struct Scope {
            std::unordered_set<std::string> outer;           // 即函数外的变量
            std::unordered_set<std::string> members;         // 当前实例的变量
            const StructType* type = nullptr;                // 所在的结构体，可以访问它的私有成员
            std::unordered_map<std::string, Scope*> captured;  // 外层函数专有的变量
            std::unordered_map<std::string, Ref> statics;  // 专有的变量，各次执行共用，还不存在的为空
            bool started = false;
            bool library = false;  // 标准库的函数

            // 只有第一次返回真，此时应执行其中的 global 语句
            bool start() { return !std::exchange(started, true); }
        };
        // 错误发生在标准库的函数中时，改为调用它的位置
        Location locate(Location location) const;
        Scope* newScope() { return &scopes.emplace_back(); }

        static Argument inputArgument(std::string name, Value value);
        Argument outputArgument(std::string name, const Path* path);  // path 为空表示省略
        void enter(Scope* scope, std::vector<Argument> arguments, Location location, std::shared_ptr<Struct> self = nullptr);
        Value leave(bool needResult);  // 结果为各输出参数的值，多个时是元组

        // 结构体。code 和 declare 由使用者解释：语法树中的函数，或编译出的函数的地址
        struct Method {
            struct Parameter {
                std::string name;
                bool output;
            };
            std::string name;
            bool isPublic;
            Scope* scope;
            std::uintptr_t code;
            std::uintptr_t declare;
            std::vector<Parameter> parameters;
        };
        struct Type : StructType {
            std::vector<Method> methods;  // 不含基结构体的
            Scope* scope = nullptr;       // 为变量赋初值的函数，没有时为空
            std::uintptr_t code = 0;
            mutable std::unordered_map<std::string, std::vector<const Method*>> methodIndex;
            mutable size_t methodIndexSize = 0;  // 方法数变化时重建索引
            const std::vector<const Method*>& methodsNamed(const std::string& name) const;
        };
        Type* newType(std::string name, const Type* base);
        static void addField(Type* type, std::string name, bool isPublic);
        static std::shared_ptr<Struct> create(const Type* type);  // 各变量都是 0
        static std::vector<const Type*> initializers(const Type* type);  // 需要执行 code 的结构体，基结构体在前

        std::shared_ptr<Struct> self() const { return frames.empty() ? nullptr : frames.back().self; }

        // 带类型的声明 h j=…，值须属于这个类型
        static void checkType(const Value& value, const Type* type, Location location);
        static void checkType(const Value& value, const EnumType* type, Location location);

        Value meta(const Operand& operand, Location location);  // meta{x}

        // 调用实例的函数：begin，依次求出参数，enterMethod 之后执行函数体，再用 leave 返回。
        // meta 自己的函数没有 method，求出参数后用 reflect 得到结果
        struct Invocation {
            const Method* method;
            std::shared_ptr<Struct> self;
            Location location;
            bool omitted;     // 省略了输出参数
            size_t next = 0;  // 下一个形式参数
            std::vector<Argument> arguments;
            bool named = false;              // 有按名字传入的参数，此时 arguments 与形式参数一一对应，未传入的没有名字
            std::optional<Meta> meta;
            std::string name;           // meta 的函数
            std::vector<Value> values;  // 它的参数
            std::shared_ptr<const Native> native;  // C++ 的函数，同样用 name、values
            std::shared_ptr<const Foreign> foreign;  // C++ 的对象，name 是它的函数
            std::vector<std::string> names;        // specialize 的参数的名字
            std::vector<Operand> targets;          // 各个参数，是变量时 C++ 可能修改它
            bool needResult = false;
        };
        static constexpr size_t named = static_cast<size_t>(-1);
        // count 为 named 时表示有按名字传入的参数。base 为空表示当前实例；fixed 不为空时执行其中的函数，而不按实例的类型查找
        Invocation beginMethod(const Operand* base, const std::string& name, size_t count, const Type* fixed, bool needResult, Location location);
        void addArgument(Invocation& invocation, const Operand& operand, Location location, const std::string& name = "");
        void enterMethod(Invocation& invocation);

        // 执行已求出参数的函数。对象改变之后调用 Watch::function，以及执行重载的运算符，都要用到它
        std::function<Value(Invocation&, bool needResult)> invoke;

        // 执行 function 所指的函数，其中的错误不使程序停止，而是返回 failure；已作的修改保留。
        // mark 记下 Runtime 以外的求值过程，返回的函数在出错后恢复到那里，可以没有
        struct Outcome {
            Value value;
            std::optional<Error> failure;
        };
        Outcome attempt(const Value& function, const std::vector<Value>& arguments, bool needResult, Location location);
        std::function<std::function<void()>()> mark;
        // 改到另一个线程中执行时，函数调用最多嵌套几层、占用多少栈空间
        void useStack(size_t depth, std::intptr_t size);
        struct StackLimit {
            std::intptr_t start, size;
            size_t depth;
        };
        StackLimit stackLimit() const { return {stack, stackSize, deepest}; }
        void restoreStack(const StackLimit& limit) {
            stack = limit.start;
            stackSize = limit.size;
            deepest = limit.depth;
        }

        static Runtime* current;  // 最近建立的，供标准库的底层函数使用
        Value reflect(Invocation& invocation);

        // 供 C++ 使用
        static bool hasOutput(const Value& function);  // 函数的 meta 是否有输出参数，不是 meta 时为真
        Value duplicate(const Value& value, Location location);
        Value* global(const std::string& name);  // 函数外的变量，没有时为空
        Ref memberCell(Value value, bool json);  // value 是刚由 member() 得到的；是变量时返回它的单元，以供绑定
        void bindMember(const Path& target, Value value);  // target bind k.member("a")

        // 初始化改动的变量在 endLocals 之前换成副本，restoreLocals 时恢复；专有的变量除外。
        // scope 可以为空，在 restoreLocals 之前其中的变量可见；返回是否第一次执行
        bool beginLocals(Scope* scope);
        void endLocals();
        void restoreLocals();

        // 只在循环体中出现的变量，每次循环之后都清除。进入循环时已经存在的、函数中不是局部的除外
        void beginLoop() { loops.emplace_back(); }
        void addFresh(const Path& path);
        void nextTurn();
        void endLoop() { loops.pop_back(); }

        // load 的结果与变量无关；view 对变量不作复制，只能在变量被修改之前使用
        Value load(const Operand& operand);
        Value view(const Operand& operand);
        Value copyOf(const Path& path);
        Value read(const Path& path);

        // 不含下标的变量是整数时，返回它的地址，否则为空。writable 表示要修改它，此时也不能有其他需要处理的事情
        long long* integerCell(const Path& path, bool writable);

        // a←→b、a→←b 与元组
        void appendSlots(std::vector<Slot>& slots, const Operand& operand);
        void appendSwapped(std::vector<Slot>& slots, const Operand& operand);
        static void appendValue(Value& tuple, const Value& value);

        // 箭头串。ops 须在 finishArrow 之前保持有效；没有右侧时 amount 为空
        Arrow beginArrow(Operand left, const int* ops, size_t count, Location location);
        Value finishArrow(Arrow& arrow, const Operand* amount, bool needResult);
        Value insert(const Value& container, const Value& element, Location location);  // a←←←x
        Value remove(const Value& container, const Value* element, Location location);  // a→→→x，没有 x 时移除最后一个

        // 单独的 → ←。state 是当前的左侧，每一步之后变为下一步的左侧
        void flowClear(const Operand& state);
        // 没有右侧的 a→、a←，只有重载过才有别的效果
        void flowAlone(Operand& state, bool right, Location location);
        void flowAssign(Operand& state, Operand target, Location location);
        void flowTake(Operand& state, Operand source, Location location);

        // JSON 字面量
        Ref itemOf(const Operand& operand, Location location);  // 作为数组元素或对象的值
        void objectKey(ObjectBuilder& builder, const std::string& name, bool quoted, bool bound, Location location);
        void objectValue(ObjectBuilder& builder, Ref value);

        Value access(Value base, const Path& path);
        void setIndex(Segment& segment, const Value& index, Location location);

        // 赋值与绑定。toValue 为真时总是指向值而不是键名
        void write(const Path& path, Value value, bool toValue);
        void writeNative(const Path& path, Value value);  // 原生函数的输出参数写回
        static bool sameTarget(const Operand& left, const Operand& right);  // 是否指同一个变量（路径相同）
        static void shareNativeArguments(std::vector<Value>& values, const std::vector<Operand>& targets);  // 同一变量给多个输出参数时后面的共用前面的值
        void reset(const Path& path, bool toValue);                             // path=
        void assignPath(const Path& target, const Path& source, bool toValue);  // target=source，保留内部的绑定关系
        bool isFresh(const Path& target) const;  // 求右侧之前调用，结果传给 assign
        void assign(const Path& target, Value value, bool toValue, bool fresh);
        Ref link(const Path& path, bool json);  // 取得单元本身以供共用，不存在则补上。json 表示要放入数组或对象
        void bindCell(const Path& target, const Ref& cell, const Value& value);
        void bind(const Path& left, const Path& right);
        void unbind(const Path& target);  // 从此有自己的一份内容，不再与别处共用

        // 指针：* 号个数不影响含义，访问指针变量一律落到最终单元；层级只登记在 Cell::ptrDepth（0/1）
        void declare(const Path& path);                         // *p、unsafe *p：只登记层级，不分配
        void release(const Path& path);                         // delete p;：释放指针，层级保留；变量不存在时无事发生
        Value makeNew(Value value, Location location);          // new 操作数：在堆上建单元装入它，得到指针
        Value addressOf(const Path& path);                      // getaddress(变量)：指向变量自身单元（写不写 * 都一样）
        Value addressOfValue(Value value, Location location);   // getaddress(其他表达式)：指向一个临时单元
        Value castAddress(const Value& value, Location location);  // address(值)：地址转绑定，整数成为原始地址
        Value castAddressPath(const Path& path);                   // address(变量)：堆变量取它存的地址转绑定，栈变量取其值

      private:
        // 路径所指的单元；ref 为空表示不存在。key 表示指向的是键名而不是值
        struct Place {
            Ref* ref = nullptr;
            bool key = false;
            bool json = false;  // 直接在数组、对象或元组中，不能存放元组
            bool byte = false;  // 指的是 ref 中的一个字节，它没有自己的单元；下标在 position
            long long position = 0;
        };

        std::ostream& output;
        CellTracker tracker;
        std::vector<std::weak_ptr<Pointer>> weakCaches;   // 所有登记过的弱指针缓存（见 ensureWeakCache）
        void 清除弱缓存();
        using Variables = std::unordered_map<std::string, Ref>;
        Variables globals;
        std::vector<std::vector<Ref*>> loops;  // 正在执行的各个循环，变量在 globals 或 Frame::locals 中的地址不变
        unsigned long long epoch;    // 移除变量或进出函数时更换，使各路径中的缓存失效
        unsigned long long generation;  // 构造时定下、终身不变，与 epoch 取自同一个全局计数，各 Runtime 互不相同
        unsigned long long removals = 0;
        unsigned long long savedVersion = 0;  // 语句静态层的变化次数，路径缓存据此跳过已确认过的检查  // 移除变量的次数

        Ref reflected;             // 刚由 member() 取得的变量

        std::deque<Scope> scopes;  // 地址不变
        std::deque<Type> types;    // 同上

        // 正在执行的函数，只有最内层的变量可见
        struct Frame {
            Scope* scope;
            Variables locals;  // 参数和局部变量，还不存在的为空
            std::vector<Argument> outputs;
            Location location;
            unsigned long long epoch;  // 调用者的，返回时若没有移除过变量就恢复
            unsigned long long removals;
            std::shared_ptr<Struct> self;  // 结构体的函数的当前实例
            unsigned long long id = 0;     // 这次激活的编号，路径的局部变量缓存按它认激活
        };
        std::deque<Frame> frames;  // 地址不变
        std::intptr_t stack;       // 建立时的栈位置
        std::intptr_t stackSize = 5 << 20;  // 函数调用最多占用的栈空间，默认的栈是 8 MB，其余留给最内层的求值
        size_t deepest = maxDepth;
        int scratchCount = 0;  // 正在使用的临时变量个数

        // 各层初始化改动的变量及其原来的单元，原来没有时为空
        struct Locals {
            struct Entry {
                Variables* scope;
                std::string name;
                Ref cell;
            };
            std::vector<Entry> entries;
            size_t depth;        // 所在的函数层数
            Scope* scope;        // 这条语句专有的变量，可以为空
            bool active = true;  // 初始化还没有结束
        };
        std::vector<Locals> saved;
        int localizing = 0;  // active 的层数

        static unsigned long long nextEpoch();
        void invalidate();  // 移除变量之后调用
        Variables& scopeOf(const std::string& name);
        const Variables& scopeOf(const std::string& name) const;
        bool exists(const std::string& name) const;
        void erase(Variables& scope, const std::string& name);
        Ref* findVariable(const Path& path);  // 只看变量名，不存在时为空
        const StructType* currentType() const { return frames.empty() ? nullptr : frames.back().scope->type; }
        // 不能存放元组：在 JSON 中，或与 JSON 中的单元共用。extra 为调用处另外持有的次数
        static bool isInside(const Place& place, long extra = 0);
        Value callNative(Invocation& invocation);
        static void addMethodForm(Object& members, const Method& method);
        void localize(const std::string& name);
        void unwind(size_t depth, size_t levels, int scratch);  // 出错后，放弃这之后的函数、初始化和临时变量
        void useScratch(Arrow& arrow, Value value);
        void writeBack(const Arrow& arrow);
        Value tupleOf(const std::vector<Slot>& slots);
        // 元组和项数相同的数组逐项赋值，其他的值赋给每一项。sizes 为各项占用的个数，默认都是1
        void spread(const Value& value, const std::vector<Slot>& targets, Location location, const std::vector<size_t>& sizes = {});
        void swap(const Path& left, const Path& right);

        // 修改 Object::watch 不为空的对象时先用 note 记下，每次写入完成后由 sync 依次通知。通知过程中的修改不再通知
        struct Change {
            std::shared_ptr<Object> object;
            std::optional<std::string> key;  // 为空时表示可能有多处改变
            Location location;
        };
        std::vector<Change> changes;
        bool notifying = false;
        std::shared_ptr<Object> live;  // walk 最近进入的这种对象，以及其中的键
        std::string liveKey;
        std::unordered_map<const Cell*, std::pair<std::weak_ptr<Object>, std::string>> watched;  // 与这种对象共用的单元
        void note(const std::shared_ptr<Object>& object, std::optional<std::string> key, Location location);
        void touch(const Cell& cell, Location location);
        void share(const Place& place);  // place 刚由 locate 得到，它的单元将与别处共用
        void sync();
        void store(Cell& cell, Value value, Location location);
        void storeValue(Cell& cell, Value value, Location location);  // 与 write 相同的存入方式
        // 从 cell 沿指针走 steps 步到达的单元：空指针分配新单元，普通值包到一个新单元里
        Ref followPointer(const Ref& cell, int steps, Location location = {});
        // 单元是不是指针变量（声明过层级或装着指针值）；层级只分 0 与 1，写几个 * 都一样
        static int pointerDepthOf(const Cell& cell);
        // 沿指针链落到最终单元的 Ref：返回的指针指向链上最后一个 Ref 字段（或根单元本身），调用期间稳定
        Ref* ultimateRef(Ref* ref, bool makePointer, Location location);
        // 只跟绑定（stars>0 的指针）落到的单元：存着地址值的单元停下，返回该单元本身
        Ref* followBindings(Ref* ref, bool makePointer, Location location);
        // 直接的堆单元（只跟一层绑定；没有时包一个）：地址值写进堆单元时用
        Ref* directHeapRef(Ref* ref, Location location);
        // 把路径上的声明标志（unique/weak/unsafe，写几个 * 都一样）记到单元上；unique 与 unsafe 不能同单元
        void markPtr(const Path& path, Cell& cell);
        // 给单元赋值：层级为 0 时普通存入（指针值使它成为指针变量）；指针值重新绑定，普通值写到最里层
        void assignCell(const Ref& cell, Value value, Location location);
        // 跟到终点单元得到普通值，空指针得到 none（升等时用）
        Value plainValue(const Value& value, Location location);
        // 用箭头修改映射到文件的字节时，改的是文件，而不是换成另一个值
        Value keepMapping(const Path& target, Value value, Location location);

        // 重载的运算符是名字为 "(+)" 的函数。这几个函数的结果为空时表示没有重载
        std::optional<Value> overload(BinaryOp op, const Value& lhs, const Value& rhs, Location location);
        // 箭头原地修改 value 中的实例，target 指向它；没有右侧时 amount 为空。结果是输出参数，没有时是实例本身
        std::optional<Value> overloadArrow(int op, const Operand& target, const Value& value, const Value* amount, Location location);
        Value callOperator(const Operand& target, const Method& method, const Value* argument, Location location);

        Value detach(const Value& value, Location location);  // 与原值不共用单元的副本
        Ref keyOf(const std::string& name, bool quoted, bool link, Location location);

        // create 为真时补上缺少的变量、键和数组元素
        Place locate(const Path& path, bool create, bool toValue = false);
        // 从 place 开始逐段进入；created 表示 place 是刚补上的
        Place walk(Place place, bool created, const Path& path, bool create, bool toValue);
        long long indexOf(const Segment& segment, Location location);
        Place descend(Value& container, const Segment& segment, Location location, bool create);
        static Value valueAt(const Place& place, const Path& path);
    };

}  // namespace rp
