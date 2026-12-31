#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "ModuleModel.h"

// 只问名扫描（#17 第 3 节第 6 项，对应 GCC mapper 的 NameOnly 与 Clang clang-scan-deps
// 的 directives-only 模式）：给定一组模块名，只回答"名→声明文件"映射，不加载动作记录、
// 不求值绑定、不建模块图。实现复用 Lexer 的 peekTopLevelRoots 流式声明探测与接口账本
// 回退（源码不可读时按已索引接口的模块段作提示，实际加载仍由调用方校验）。
//
// 边界：只答模块名映射。成员查询（某模块是否有某变量/函数及其导出）属使用点求值，
// 在 #17 边界外，本接口不提供成员级查询。目录发现的根名表（Discovery 的
// scanDirectoryRoots/directoryRoots）即由本单元的 peek 核心实现，行为与旧版逐项一致。
namespace rp::modules {

    // 对一组已枚举的候选文件做只问名浅扫描：返回 根名→声明文件（规范路径，枚举序）。
    std::map<std::string, std::vector<std::filesystem::path>> scanDirectoryRootNames(
        const std::vector<std::filesystem::path>& entries,
        const std::map<std::string, CacheIndexEntry>& interfaceIndex);

    // 只问名查询：在给定目录中回答所问模块名的声明文件（规范路径，去重排序）。
    // 不读动作、不建图；问到名没有声明时结果中缺该键（不报错，与发现阶段同口径）。
    std::map<std::string, std::vector<std::filesystem::path>> scanModuleNames(
        const std::vector<std::string>& names,
        const std::vector<std::filesystem::path>& directories,
        const std::map<std::string, CacheIndexEntry>& interfaceIndex);

}  // namespace rp::modules
