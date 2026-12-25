#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

// 后端：用 LLVM 把前端生成的 IR 编译成机器码。前端（Source/Frontend，有 C++ 写的和 rp 写的两个）只生成文本形式的 IR，不依赖这里
namespace rp::backend {

    // 编译或链接失败
    struct Failure : std::runtime_error {
        using std::runtime_error::runtime_error;
    };

    // 构建时有没有把 LLVM 链接进来。没有时 compile 改用外部的 clang++（环境变量 RP_CLANG 指定）编译 IR
    bool isAvailable();
    std::string version();  // LLVM 的版本和目标，如 "20.1.8 x86_64-unknown-linux-gnu"

    // IR 编译为目标文件，level 为 0 到 3。生成的目标由环境变量 RP_TARGET 指定，默认是本机；安卓上按架构和 API 等级得到
    void compile(const std::string& ir, const std::filesystem::path& object, int level);

    // 程序中一个 extern "cpp" 块的桥：source 是桥源码（见 Runtime/Cpp.h 的 bridgeSource），
    // flags 是写给编译器的选项，directory 是源文件所在目录（#include "…" 从这里查找）
    struct Bridge {
        std::string source;
        std::string flags;
        std::string directory;
    };

    // IR 编译为动态库。其中 rp_ 开头的函数由执行它的程序提供，见 Compiled.h。
    // bridges 是程序用到的 extern "cpp" 块，先编成目标文件一并链接，使编译出的程序自己带着这些 C++ 代码
    void buildShared(const std::string& ir, const std::filesystem::path& output, int level, const std::vector<Bridge>& bridges = {});
    // 编译为可以独立执行的程序，需要系统中有 C++ 编译器，与 librpruntime.a 链接
    void buildProgram(const std::string& ir, const std::filesystem::path& output, int level, const std::vector<Bridge>& bridges = {});

    // 编译为动态库，返回它的位置。相同的程序只编译一次，结果留在缓存目录中。
    // bridges 给定时编入程序（编译运行）；为空时 extern "cpp" 在运行时才编译（解释运行），两者的缓存按桥的内容分开
    class Built {
      public:
        Built(const std::string& ir, int level, const std::vector<Bridge>& bridges = {});
        ~Built();
        Built(const Built&) = delete;

        const std::filesystem::path& path() const { return file; }
        bool isCached() const { return reused; }  // 以前已经编译过

      private:
        std::filesystem::path file;
        std::filesystem::path temporary;  // 没有缓存目录时，用完删除
        bool reused = false;
    };

}  // namespace rp::backend
