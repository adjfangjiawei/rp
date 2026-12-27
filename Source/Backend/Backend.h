#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

// 后端只有两个功能：编译 LLVM IR、链接。后端绝对不编译任何源码，它只能编译 LLVM IR，且只用链接进来的 LLVM。
namespace rp::backend {

    // 编译或链接失败
    struct Failure : std::runtime_error {
        using std::runtime_error::runtime_error;
    };

    // 编译一段 LLVM IR 为目标文件，level 为 0 到 3。生成的目标由环境变量 RP_TARGET 指定，默认是本机；
    // 安卓上 LLVM 的默认目标不带 API 等级，因此按编译时的架构补上。
    void compile(const std::string& ir, const std::filesystem::path& object, int level);

    // 本进程默认目标三元组：环境变量 RP_TARGET 指定则用之，否则本机默认（安卓按架构补 API 等级），
    // 与 compile 实际用的目标一致；前端把它放进配置与对象键（M6 键维度）。
    std::string defaultTargetTriple();

    // 把目标文件链接成输出：shared 为真时链接为 .so，否则链接为可执行程序；两种都只用链接器 ld。
    // 后端不执行任何编译器，也不认识 gcc/clang：只拼 ld 的参数（目标文件、库名、输出）。
    // libraries 是要链接的系统库名（不带 -l），默认链 stdc++。
    void link(const std::vector<std::filesystem::path>& objects, const std::filesystem::path& output,
              const std::vector<std::string>& libraries = {"stdc++"}, bool shared = true);

}  // namespace rp::backend
