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

    // 构建 rpc 时有没有 LLVM。没有时只能解释执行，compile 总是失败
    bool isAvailable();
    std::string version();  // LLVM 的版本和目标，如 "20.1.8 x86_64-unknown-linux-gnu"

    // IR 编译为目标文件，level 为 0 到 3
    void compile(const std::string& ir, const std::filesystem::path& object, int level);

    // IR 编译为动态库。其中 rp_ 开头的函数由执行它的程序提供，见 Compiled.h
    void buildShared(const std::string& ir, const std::filesystem::path& output, int level);
    // 编译为可以独立执行的程序，需要系统中有 C++ 编译器，与 librpruntime.a 链接
    void buildProgram(const std::string& ir, const std::filesystem::path& output, int level);

    // 编译为动态库，返回它的位置。相同的程序只编译一次，结果留在缓存目录中
    class Built {
      public:
        Built(const std::string& ir, int level);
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
