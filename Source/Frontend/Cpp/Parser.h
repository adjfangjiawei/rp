#pragma once

#include <map>
#include <vector>

#include "Lexer.h"
#include "Module.h"

// 语法分析：把 Token 流按 §12 的 import/unimport/module 声明语法递归下降解析为 ParsedFile，
// 并把 module 声明登记进命名模块表。变量、函数、结构体、枚举等声明不在此处理（出现即拒绝）。
namespace rp::modules {

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display);

}  // namespace rp::modules
