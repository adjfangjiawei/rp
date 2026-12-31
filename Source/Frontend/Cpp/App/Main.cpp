#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Backend.h"
#include "Cli.h"
#include "Module.h"
#include "Pipeline.h"

// 前端驱动（rpc）：解析命令行并分发。输入为 IR 文件时直接交给后端编译、链接；
// 输入为 .rp 文件时先走模块系统（Lexer/Parser/Module：词法、语法分析、导入解析、
// 可见性检查、按文件预编译并按内容哈希缓存），每个模块编成目标文件后再由后端链接成
// .so 或可执行程序。两阶段管线见 Pipeline.cpp，对象缓存构建见 ObjectBuild.cpp。
using rp::cli::Options;

namespace {

    void printUsage(std::ostream& out, const char* program) {
        out << "用法: " << program << " <IR文件> -o <输出> [--link-lib <库名>] [--no-link-stdlib] [-O0|-O1|-O2|-O3] [--jobs N] [--target <三元组>]\n"
            << "      " << program << " <主程序.rp> [模块.rp…] -o <输出> [同上]\n"
            << "      " << program << " --scan <主程序.rp> [模块.rp…] > <映射文件>\n"
            << "      " << program << " --from-scan <映射文件> -o <输出> [--jobs N]\n"
            << "输出以 .o 结尾时只把 IR 编成目标文件，以 .so 结尾时链接为动态库，其余链接为可执行程序\n"
            << "--link-lib <库名> 可重复：额外链接的系统库（默认链 stdc++，--no-link-stdlib 取消默认）；-O0 到 -O3 默认 -O0（不做重度优化，显式指定才按级生效）；--target <三元组> 指定目标并与级别一起进配置/对象键（默认后端三元组，RP_TARGET 同效，代码生成接入前目标只影响键）\n"
            << "--emit-ir <文件>  把入口文件生成的 LLVM IR 写到该文件供分析（强制生成 IR，产物不变）\n";
    }

    int usage(const char* program) {
        printUsage(std::cerr, program);
        return 1;
    }

    void addLibrary(Options& options, const std::string& name) {
        if (std::find(options.libraries.begin(), options.libraries.end(), name) == options.libraries.end()) options.libraries.push_back(name);
    }

}  // namespace

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);  // --scan 大输出(边数十万行)免同步流逐次刷新; cerr tie 仍保证错误前刷新
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (argument == "--scan") {
            options.scan = true;
        } else if (argument == "--from-scan" && i + 1 < argc) {
            options.fromScan = argv[++i];
        } else if (argument.starts_with("--from-scan=") && argument.size() > 12) {
            options.fromScan = argument.substr(12);
        } else if (argument == "--jobs" && i + 1 < argc) {
            try {
                options.jobs = std::stoi(argv[++i]);
            } catch (...) {
                return usage(argv[0]);
            }
            if (options.jobs <= 0) return usage(argv[0]);
        } else if (argument.starts_with("--jobs=") && argument.size() > 7) {
            try {
                options.jobs = std::stoi(argument.substr(7));
            } catch (...) {
                return usage(argv[0]);
            }
            if (options.jobs <= 0) return usage(argv[0]);
        } else if (argument == "-o" && options.output.empty() && i + 1 < argc) {
            options.output = argv[++i];
        } else if (argument == "--no-link-stdlib") {
            std::erase(options.libraries, "stdc++");
        } else if (argument == "--link-lib" && i + 1 < argc) {
            addLibrary(options, argv[++i]);
        } else if (argument.starts_with("--link-lib=") && argument.size() > 11) {
            addLibrary(options, argument.substr(11));
        } else if (argument == "--target" && i + 1 < argc) {
            options.target = argv[++i];
        } else if (argument.starts_with("--target=") && argument.size() > 9) {
            options.target = argument.substr(9);
        } else if (argument == "--emit-ir" && i + 1 < argc) {
            options.emitIr = argv[++i];
        } else if (argument.starts_with("--emit-ir=") && argument.size() > 10) {
            options.emitIr = argument.substr(10);
        } else if (argument.size() == 3 && argument.starts_with("-O") && argument[2] >= '0' && argument[2] <= '3') {
            options.level = argument[2] - '0';
        } else if (argument.starts_with("-")) {
            return usage(argv[0]);
        } else if (options.input.empty()) {
            options.input = argument;
        } else {
            options.files.push_back(argument);
        }
    }
    if (!options.scan && options.output.empty()) return usage(argv[0]);
    if (options.fromScan.empty() && options.input.empty()) return usage(argv[0]);
    if (!options.fromScan.empty() && (!options.input.empty() || !options.files.empty())) return usage(argv[0]);

    try {
        if (!options.fromScan.empty()) return runFromScan(options);
        if (options.input.ends_with(".rp")) return runModuleProgram(options);
        if (!options.files.empty()) return usage(argv[0]);  // 多文件只用于 .rp 模块
        std::string ir;
        {
            std::ifstream file(options.input, std::ios::binary | std::ios::ate);
            if (!file) throw std::runtime_error("不能读取文件 " + options.input);
            const std::streampos end = file.tellg();
            if (end < 0) throw std::runtime_error("不能读取文件 " + options.input);
            ir.resize(static_cast<size_t>(end));
            file.seekg(0);
            if (end > 0 && !file.read(ir.data(), static_cast<std::streamsize>(end)))
                throw std::runtime_error("不能读取文件 " + options.input);
        }

        namespace fs = std::filesystem;
        if (options.output.ends_with(".o")) {  // 只编译：IR -> 目标文件
            rp::backend::compile(ir, options.output, options.level);
            return 0;
        }
        const fs::path object = fs::temp_directory_path() / ("rpc-" + std::to_string(::getpid()) + ".o");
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
    } catch (const rp::modules::Error& error) {
        std::cerr << error.location.file << ':' << error.location.line << ':' << error.location.col << ": 错误: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
