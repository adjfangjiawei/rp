#pragma once

#include <string>

#include "Module.h"

// 模块代码生成（rp::cli）：按 #18 解析结果生成 LLVM IR。
// 生成范围与解析范围一致（工作边界第 7 条）：已解析的无参定义生成真实函数定义、
// 已解析的调用生成指向解析目标的 call、导出决定符号可见性；没有函数也没有顶层调用
// 的文件返回空模块文本（与骨架阶段对象字节一致）。
namespace rp::cli {

    // 为一个已解析文件生成 IR。顶层调用只生成一次的初始化在各文件以 global_ctors 挂接。
    // 入口不需要用户定义任何特殊函数：入口文件的顶层调用在启动时执行，生成器在编可执行
    // 程序时为入口文件补 C 入口符号（编 .o/.so 时仅当入口文件有顶层调用才补）。
    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable);
    std::string runtimeDeclsText(const std::string& userTextA, const std::string& userTextB);  // 运行时辅助 IR 文本（CodegenRt*.cpp 分片拼接；双串为用户侧已发射文本两段，Print 片慢路径按引用可达性裁剪）
    std::string runtimePrintText(bool keepBuf, bool keepRng, bool keepOutflush, bool keepFlushAppend, bool keepSlow, bool keepProf, bool keepCur, bool keepFmtF64);  // Print 分片按需组装（零开销准入：无引用部分不发射）

}  // namespace rp::cli
