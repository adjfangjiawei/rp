#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "AST.h"
#include "Cpp.h"

namespace rp {

    // 生成文本形式的 LLVM IR（LLVM 15 及以上）。控制流和循环计数直接用 IR 表示，变量和运算调用
    // 前端生成的支持代码（SupportIR.h），因此结果与解释执行一致。入口是 main，sources 用于报告错误。
    // blocks 不为空时带出生成用到的 extern "cpp" 块（原文相同的只留一个），编译程序文件时把它们编进去
    std::string generateIR(const Program& program, const Sources& sources, std::vector<std::shared_ptr<const CppBlock>>* blocks = nullptr,
                           std::map<std::string, std::vector<CppInstantiation>>* instantiations = nullptr);

}  // namespace rp
