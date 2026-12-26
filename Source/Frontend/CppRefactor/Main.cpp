#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Backend.h"

// 前端只解析命令行并调用后端：读入 IR 文件，用后端的 compile 编成目标文件，
// 再用后端的 link 按 libraries 链接成 .so 或可执行程序。前端不做其他事：不生成 IR，不编译源码。
namespace {

    void printUsage(std::ostream& out, const char* program) {
        out << "用法: " << program << " <IR文件> -o <输出> [--link-lib <库名>] [--no-link-stdlib] [-O0|-O1|-O2|-O3]\n"
            << "输出以 .o 结尾时只把 IR 编成目标文件，以 .so 结尾时链接为动态库，其余链接为可执行程序\n"
            << "--link-lib <库名> 可重复：额外链接的系统库（默认链 stdc++，--no-link-stdlib 取消默认）；-O0 到 -O3 默认为 -O1\n";
    }

    int usage(const char* program) {
        printUsage(std::cerr, program);
        return 1;
    }

    struct Options {
        std::string input;
        std::string output;
        std::vector<std::string> libraries = {"stdc++"};  // 默认链 stdc++，--link-lib 增加、--no-link-stdlib 取消
        int level = 1;
    };

    void addLibrary(Options& options, const std::string& name) {
        if (std::find(options.libraries.begin(), options.libraries.end(), name) == options.libraries.end()) options.libraries.push_back(name);
    }

}  // namespace

int main(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (argument == "-o" && options.output.empty() && i + 1 < argc) {
            options.output = argv[++i];
        } else if (argument == "--no-link-stdlib") {
            std::erase(options.libraries, "stdc++");
        } else if (argument == "--link-lib" && i + 1 < argc) {
            addLibrary(options, argv[++i]);
        } else if (argument.starts_with("--link-lib=") && argument.size() > 11) {
            addLibrary(options, argument.substr(11));
        } else if (argument.size() == 3 && argument.starts_with("-O") && argument[2] >= '0' && argument[2] <= '3') {
            options.level = argument[2] - '0';
        } else if (argument.starts_with("-")) {
            return usage(argv[0]);
        } else if (options.input.empty()) {
            options.input = argument;
        } else {
            return usage(argv[0]);
        }
    }
    if (options.input.empty() || options.output.empty()) return usage(argv[0]);

    try {
        std::ifstream file(options.input, std::ios::binary);
        if (!file) throw std::runtime_error("不能读取文件 " + options.input);
        const std::string ir((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

        namespace fs = std::filesystem;
        if (options.output.ends_with(".o")) {  // 只编译：IR -> 目标文件
            rp::backend::compile(ir, options.output, options.level);
            return 0;
        }
        const fs::path object = fs::temp_directory_path() / ("rp-refactor-" + std::to_string(::getpid()) + ".o");
        try {
            rp::backend::compile(ir, object, options.level);
            // 输出以 .so 结尾链接为动态库，其余链接为可执行程序
            rp::backend::link({object}, options.output, options.libraries, options.output.ends_with(".so"));
        } catch (...) {
            std::error_code ignored;
            fs::remove(object, ignored);
            throw;
        }
        std::error_code ignored;
        fs::remove(object, ignored);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
