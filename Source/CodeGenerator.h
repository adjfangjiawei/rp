#pragma once

#include <string>

#include "AST.h"

namespace rp {

    // 生成文本形式的 LLVM IR（LLVM 15 及以上）。控制流和循环计数直接用 IR 表示，变量和运算调用运行时库
    // rpruntime，因此结果与解释执行一致。模块自带 main 函数，filename 和 source 用于运行时报告错误
    std::string generateIR(const Program& program, const std::string& filename, const std::string& source);

}  // namespace rp
