#pragma once

#include <string>
#include <vector>

// rpc 命令行选项：Main.cpp 解析命令行填入，Pipeline（两阶段管线）与 ObjectBuild（对象构建）消费。
// 选项面与用法文本见 Main.cpp 的 printUsage；与配置键的关联（level/target）见 System.h 的 M6 说明。
namespace rp::cli {

    struct Options {
        std::string input;
        std::string output;
        std::vector<std::string> files;  // 一起编译的模块文件（第一个 .rp 是主程序）
        std::vector<std::string> libraries = {"stdc++"};  // 默认链 stdc++，--link-lib 增加、--no-link-stdlib 取消
        int level = 0;  // 默认 -O0：不做重度优化（当前 IR 只有调用，Less 级实测纯开销）；显式 -O1..-O3 按级生效
        std::string target;  // --target 目标三元组（空为后端默认/RP_TARGET），与 level 一起进配置与对象键（M6）
        int jobs = 0;       // 模块对象并行度，0 为按机器核数自动（RP_JOBS 可覆盖，上限 64）
        bool scan = false;  // 只输出依赖图与模块映射，不编译不链接
        std::string emitIr;  // --emit-ir <文件>：入口文件生成的 LLVM IR 写出（强制生成，产物不变）
        std::string fromScan;  // 第二阶段：只消费 --scan 映射文件编译，不重解析源码
    };

}  // namespace rp::cli
