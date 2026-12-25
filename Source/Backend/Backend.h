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

    // IR 编译为目标文件，level 为 0 到 3。生成的目标由环境变量 RP_TARGET 指定，默认是本机；安卓上按架构和 API 等级得到。
    // keep 为真时（支持代码等内容不变的 IR），没有链接 LLVM 时编成的目标文件按内容缓存在缓存目录里供以后复用，RP_NO_CACHE 可关掉
    void compile(const std::string& ir, const std::filesystem::path& object, int level, bool keep = false);

    // 程序中一个 extern "cpp" 块的桥：source 是桥源码（见 Cpp.h 的 bridgeSource），
    // flags 是写给编译器的选项，directory 是源文件所在目录（#include "…" 从这里查找）。
    // ir 不为空时是前端已经生成好的 LLVM IR，后端只编译它；为空时后端才编译 source（没有 clang++ 的环境）
    struct Bridge {
        std::string source;
        std::string flags;
        std::string directory;
        std::string ir;
    };

    // IR 编译为动态库。后端只做这一件事：把前端生成的 IR（程序本身、supportIr 中的支持模块、
    // bridges 中的桥 IR）编译成目标文件并链接成 .so，不编译任何核心源码，也不链接任何核心库。
    // bridges 是程序用到的 extern "cpp" 块的 IR；supportIr 是前端随程序生成的支持代码 IR
    void buildShared(const std::string& ir, const std::filesystem::path& output, int level, const std::vector<Bridge>& bridges = {},
                     const std::vector<std::string>& supportIr = {});
    // 编译为可以独立执行的程序，需要系统中有 C++ 编译器
    void buildProgram(const std::string& ir, const std::filesystem::path& output, int level, const std::vector<Bridge>& bridges = {},
                      const std::vector<std::string>& supportIr = {});

    // 编译为动态库，返回它的位置。相同的程序只编译一次，结果留在缓存目录中。
    // bridges 给定时编入程序（编译运行）；为空时 extern "cpp" 在运行时才编译（解释运行），两者的缓存按桥的内容分开
    class Built {
      public:
        Built(const std::string& ir, int level, const std::vector<Bridge>& bridges = {}, const std::vector<std::string>& supportIr = {});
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
