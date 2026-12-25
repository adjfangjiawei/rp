#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Bridge.h"
#include "Value.h"

namespace rp {

    // C++ 源码中从 begin 起第一个多余的 '}' 的位置，没有时为 npos。字符串、注释和预处理指令中的括号不算
    size_t findCppEnd(const std::string& source, size_t begin);

    // exportrp 导出的一个函数、类或变量。类的构造和变量的读写也像函数一样调用
    struct CppFunction {
        enum Kind { Function, Class, Variable } kind = Function;
        struct Member {
            std::string name;
            bool isField = false;
            bool isOverloaded = false;
        };
        struct Parameter {
            std::string name;
            bool isType;           // class T，否则是整数等
            std::string fallback;  // 缺省的模板实参
            bool pack;             // class... T
        };
        std::vector<std::string> inputs;  // 函数的参数的名字，用于标准库
        size_t least = 0;                 // 其中没有缺省值的个数
        std::string name;       // 在 rp 中的名字
        std::string qualified;  // 在 C++ 中的名字，可以有名字空间
        bool isOverloaded = false;
        std::vector<Member> members;     // 类的公有成员
        std::vector<std::string> bases;  // 公有的基类
        bool isTemplate = false;
        bool isDeduced = false;             // 只能按实参选择：参数中有 auto，或来自头文件
        std::vector<Parameter> parameters;  // 模板参数

        bool hasPack() const;
        // 模板实参在 <> 中的写法，如 "int,3"；还没有全部给出时 complete 为假
        std::string argumentsOf(const std::vector<std::string>& types, bool& complete) const;
    };

    // extern "cpp"{…} 的内容
    struct CppBlock {
        std::string text;  // 去掉了 exportrp，补上了省略的返回类型
        std::vector<CppFunction> functions;
        std::string directory;  // #include "…" 从这里查找
        bool includes = false;  // 用到了这样的头文件，内容可能改变，编译结果不能留到下次
        bool library = false;   // 标准库的块：导出的函数按名字登记，程序调用时按名字找到
        Location location;      // 内容开始处
        int part = 0;           // 标准库的分部：1 基本，2 其余，用户块为 0
        std::string source;     // 原文
        std::string flags;      // 给编译器的选项
    };

    // 找出 exportrp 导出的函数。location 是 text 开始处的位置
    std::shared_ptr<const CppBlock> parseCpp(const std::string& text, const std::string& flags, const std::string& directory, Location location, bool library = false);

    // 导出的函数、类或变量的入口 rp_call_次序。suffix 是模板实参；deduced 是推断出的参数类型，isFixed 时不用。
    // tag 加在次序后，使同一个函数的多个实例化入口不重名（构建时的通用实例化与具体实例化）
    std::string cppEntry(const CppFunction& function, size_t position, const std::string& suffix, bool isFixed, const std::string& deduced, const std::string& tag);

    // 构建时已编译的 extern "cpp"{…}，建立后按原文查找，见 Embed.cpp。模板和参数类型不定的函数没有，为空
    struct Prebuilt {
        Prebuilt(const std::string& source, std::vector<RpEntry> entries);
    };

    // 这个块的原文是否已经由宿主预编译（标准库的）。已经预编译的块不必再编入程序
    bool isPrebuilt(const std::string& source);

    // 登记一个实例化的入口：key 为 ""（固定函数）、"S:模板实参"（已特化）、"D:推断的类型"（按实参推断）、"B"/"A"（通用实例化）。
    // 动态库只能用宿主导出的 rp_* 符号，见 Backend.h
    extern "C" void rp_prebuilt_register_ex(const char* source, std::size_t size, std::size_t index, const char* key, std::size_t keySize, RpEntry entry);

    // 编译时能定下的一次实例化：isFixed 为已特化的模板（arguments 是 <> 里的写法），否则是按字面实参推断的（deduced 是 C++ 类型列表）
    struct CppInstantiation {
        size_t function = 0;  // 在块的 functions 中的次序
        bool isFixed = false;
        std::string arguments;
        std::string deduced;
    };

    // 为编译出的程序准备一个块的桥源码：块的代码、固定参数函数的入口、instantiations 中编译时能定的实例化，
    // 以及每个模板函数的通用实例化（参数取 rp::value，运行期按实际值调用），并登记到宿主的预编译表中（rp_prebuilt_register_ex）。
    // 它与 rp 代码生成的 IR 一起编入程序（后端连接时编译，见 Backend.h），执行时直接用其中的函数，不必再编译；
    // 通用实例化编不出来时后端会自动去掉那一段（见 Link.cpp），运行期再按具体类型即时编译（只在解释运行时）。
    // 前面要放 Bridge.h 的内容（rp::cppBridge）和 rp_prebuilt_register_ex 的声明，编译时加上 -DRP_LIBRARY，使入口只在本翻译单元内可见
    std::string bridgeSource(const CppBlock& block, const std::vector<CppInstantiation>& instantiations);

    // rp 的值：整个 extern "cpp"{…}，其中的一个函数，或已特化的函数。只有一个函数时，前两者相同
    struct Native {
        using Entry = RpEntry;

        std::shared_ptr<const CppBlock> block;
        size_t index = 0;  // 在 functions 中的次序，whole 表示整个块
        bool specialized = false;
        std::vector<std::string> types;  // 与模板参数对应，还没有给出的为空

        static constexpr size_t whole = static_cast<size_t>(-1);

        static Value create(std::shared_ptr<const CppBlock> block);
        std::string text() const;
        std::string identity() const;  // 同一个函数、同样的特化得到相同的文本
        const CppFunction& function() const { return block->functions[index]; }
        size_t find(const std::string& name) const;  // 没有时为 whole

        // x.name()、x.form()、x.member(名)、x.specialize("T"=int)
        Value name(Location location) const;
        Value form() const;
        Value member(const Value& name, Location location) const;
        Ref& part(const std::string& name, Location location) const;  // 同上，结果保留在这里
        Value specialize(const std::vector<Value>& arguments, const std::vector<std::string>& names, Location location) const;

        // 执行函数。writable 表示各个参数是不是变量；C++ 改变了的参数放入 updates
        struct Update {
            size_t index;
            Value value;
        };
        Value call(std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult, std::vector<Update>& updates,
                   Location location) const;

        // 得到入口：标准库登记时用（Host.cpp），其余调用走 call()
        Entry compile(const std::string& types, bool isFixed, const std::string& arguments, Location location) const;

      private:
        mutable std::map<std::string, Ref> parts;
        mutable std::map<std::string, Entry> entries;  // 已编译的函数，按实参的类型区分；类型已确定时只有一项
    };

    // C++ 的对象，由 C++ 建立和释放；各处用的是同一个
    struct Foreign {
        RpObject object;

        explicit Foreign(const RpObject& object) : object(object) {}
        Foreign(const Foreign&) = delete;
        ~Foreign() { object.destroy(object.holder); }

        std::string name() const { return object.type->name ? object.type->name : isFunction() ? "C++ 函数" : "C++ 对象"; }
        bool isFunction() const {
            void* self = nullptr;
            return find("call", self);
        }
        RpEntry find(const std::string& name, void*& self) const;  // 查找成员函数，没有时为空
        Value call(const std::string& name, std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult,
                   std::vector<Native::Update>& updates, Location location) const;
    };

    // Host.cpp：执行 C++ 函数，C++ 通过 RpHost 使用 rp 的值。title 用于错误信息，为空表示标准库的函数
    Value callEntry(RpEntry entry, void* self, const std::string& title, std::vector<Value>& arguments, const std::vector<bool>& writable,
                    bool needResult, std::vector<Native::Update>* updates, Location location);

    extern const std::string cppBridge;  // Bridge.h 的内容，放在 C++ 代码前面

}  // namespace rp
