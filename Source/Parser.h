#pragma once

#include <string>

#include "AST.h"

namespace rp {

    // 语句   := print 表达式 | 路径 '=' 表达式 [':'] | 路径 绑定 | 表达式
    //         | json 变量 (对象 | 数组 | '{' 表达式 '}') | while 表达式 '{' 语句* '}' | ';' | ','
    // 绑定   := bind (路径 | 数组 | 对象)，也可作为数组元素、对象的值；对象的键可写作 bind 变量
    // 路径   := 变量 ('.' (单词 | 字符串 | ['-'] 下标) | '[' 表达式 ']')*
    // ↑链    := (路径 '↑')* 路径 '↑' [路径 | 数字 | '(' 表达式 ')']
    // 表达式 := 比较 > 加减 > 乘除模 > 取负 > 字面量、路径、↑链、括号、对象、数组
    //
    // 语法错误时抛出 Error
    Program parse(const std::string& source);

}  // namespace rp
