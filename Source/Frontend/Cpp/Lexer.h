#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "Module.h"

// 词法分析：把 .rp 源文本切成 Token 流（标识符、符号与字符串），供语法分析（Parser.h）消费。
// 本层只负责切分与定位，不判断语法；import/module 的语法在 Parser 中。
// 字符串字面量只在 import 的引号路径处被语法层使用（见 Parser），其余位置出现即由语法层拒绝；
// 数字字面量不在本任务语法内，出现即由语法层拒绝。
//
// Token 为视图：text 指向 source 内子串、file 指向 display 字符串对象，两者须在
// token 流使用期间存活（现两个调用点均在解析/peek 期间持有 source 与 display）。
// 旧实现每 token 拷贝一份文本与一份路径字符串，深/大文件下每 token 两次堆分配；
// Parser 需要落盘保存的 Location（import 记录、声明位置、错误）才在取值时拷贝。
namespace rp::modules {

    struct Token {
        enum Kind { Word, Symbol, String, End } kind = End;
        std::string_view text;
        const std::string* file = nullptr;  // 指向 display(见上, 仅解析期间有效)
        int line = 1;
        int col = 1;
        bool spaced = true;  // 与前一个 token 之间有空白/换行
        bool unterminated = false;  // String 专用：换行/文件结束前未遇到闭合引号（语法层在消费处报错，peek 等不消费字符串的路径不受影响）
    };

    std::vector<Token> tokenize(const std::string& source, const std::string& display);

}  // namespace rp::modules
