#pragma once

#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "Module.h"

// 词法分析：把 .rp 源文本切成 Token 流（标识符、符号与字符串），供语法分析（Parser.h）消费。
// 本层只负责切分与定位，不判断语法；import/module 的语法在 Parser 中。
// 字符串与数字字面量切成 String/Number token；合法性由语法层判定：字符串在 import
// 路径与变量值处使用，数字只在变量值与 module priority 处使用，其余位置由语法层拒绝或忽略。
//
// Token 为视图：text 指向 source 内子串，须在 token 流使用期间存活（现调用点均在解析期间持有 source）。
// 文件显示名整文件同一、由 Parser 持有，不再每 token 存一份指针（深文件 token 数百万级时省 8B/token）。
// 旧实现每 token 拷贝一份文本与一份路径字符串，深/大文件下每 token 两次堆分配；
// Parser 需要落盘保存的 Location（import 记录、声明位置、错误）才在取值时拷贝。
namespace rp::modules {

    struct Token {
        enum Kind { Word, Symbol, String, Number, End } kind = End;
        std::string_view text;
        int line = 1;
        int col = 1;
        bool spaced = true;  // 与前一个 token 之间有空白/换行
        bool unterminated = false;  // String 专用：文件结束前未遇到闭合引号（语法层在消费处报错，peek 等不消费字符串的路径不受影响）
    };

    std::vector<Token> tokenize(const std::string& source);

    // 只 peek 顶层 module 声明的名字（嵌套 module 的取最外层根名）：
    // 与 tokenize 逐项同一分词规则的单遍流式扫描，不物化 token 流、不做语法解析。
    std::set<std::string> peekTopLevelRoots(const std::string& source);

}  // namespace rp::modules
