#pragma once

#include <string>

#include "AST.h"

namespace rp {

    // JSON、括号和代码块的最大嵌套层数，防止递归耗尽栈空间
    constexpr int maxDepth = 1000;

    // 语句   := print 表达式 | 变量 '=' 表达式 | 变量 '+' 表达式 | ↑链
    //         | json 变量 (对象 | 数组 | '{' 表达式 '}') | while 表达式 '{' 语句* '}' | ';'
    // ↑链    := (变量 '↑')* 变量 '↑' [变量 | 数字 | '(' 表达式 ')']
    // 表达式 := 比较 > 加减 > 乘除模 > 取负 > 字面量、变量、↑链、括号、对象、数组
    //
    // 语法错误时抛出 Error
    Program parse(const std::string& source);

}  // namespace rp
