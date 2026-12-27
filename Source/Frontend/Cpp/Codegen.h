#pragma once

#include <string>

// 模块代码生成（rp::cli）：声明层产物 → LLVM IR 的生成点。
// 当前仅为空模块桩（见 Codegen.cpp）：声明层骨架阶段不生成任何变量/函数/结构体语义的 IR
// （语言特性实现属本骨架边界外，见 #17 与 Cpp 目录 README 的边界说明）；
// 真实代码生成接入后本文件按声明记录（.bnd 动作）生成 IR，对象内容去重自然按 IR 进行。
namespace rp::cli {

    std::string moduleIr();

}  // namespace rp::cli
