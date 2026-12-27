#pragma once

#include <map>
#include <vector>

#include "Lexer.h"
#include "Module.h"

// 语法分析：把 Token 流按 §12 的 import/unimport/module 声明语法解析为 ParsedFile，
// 并把 module 声明登记进命名模块表；按 #18 同时扫描无参函数定义与调用并登记。
// 变量、结构体、枚举等声明不在此处理（顶层出现即拒绝）；带参形态不登记（未定义行为）。
namespace rp::modules {

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display);

}  // namespace rp::modules
