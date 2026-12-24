#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Value.h"

namespace rp {

    // C++ 源码中从 begin 起第一个多余的 '}' 的位置，没有时为 npos。字符串、注释和预处理指令中的括号不算
    size_t findCppEnd(const std::string& source, size_t begin);

    // exportrp 导出的一个函数
    struct CppFunction {
        struct Parameter {
            std::string name;
            bool isType;           // class T，否则是整数等
            std::string fallback;  // 缺省的模板实参
            bool pack;             // class... T
        };
        std::string name;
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
        Location location;      // 内容开始处
        std::string source;     // 原文
    };

    // 找出 exportrp 导出的函数。location 是 text 开始处的位置
    std::shared_ptr<const CppBlock> parseCpp(const std::string& text, const std::string& directory, Location location);

    // rp 的值：整个 extern "cpp"{…}，其中的一个函数，或已特化的函数。只有一个函数时，前两者相同
    struct Native {
        using Entry = const char* (*)(const char* data, size_t size, size_t* resultSize);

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
        Value specialize(const std::vector<Value>& arguments, const std::vector<std::string>& names, Location location) const;

        // 执行函数。writable 表示各个参数是不是变量；C++ 改变了的参数放入 updates
        struct Update {
            size_t index;
            Value value;
        };
        Value call(const std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult, std::vector<Update>& updates,
                   Location location) const;

      private:
        mutable std::map<std::string, Entry> entries;  // 已编译的函数，按实参的类型区分；类型已确定时只有一项

        Entry compile(const std::string& types, bool isFixed, const std::string& arguments, Location location) const;
    };

    extern const char* const cppBridge;  // 放在 C++ 代码前面，在 rp 与 C++ 的值之间转换

}  // namespace rp
