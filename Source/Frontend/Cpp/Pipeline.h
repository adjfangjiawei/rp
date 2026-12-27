#pragma once

#include "Cli.h"

// 两阶段编译管线（rp::cli）：
// - runModuleProgram：.rp 输入总入口——模块系统解析/求值后，按模式输出扫描图（--scan）
//   或逐模块建缓存对象再链接（普通编译）；
// - runFromScan：第二阶段，只消费 --scan 映射文件（不重解析源码）建对象并链接。
// 对象构建细节在 ObjectBuild.h，模块 IR 生成在 Codegen.h，后端编译/链接在 Backend.h。
namespace rp::cli {

    int runModuleProgram(const Options& options);
    int runFromScan(const Options& options);

}  // namespace rp::cli
