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
#include "Module.h"

// 前端：解析命令行。输入为 IR 文件时直接交给后端编译、链接；输入为 .rp 文件时先走模块系统
// （Lexer/Parser/Module：词法、语法分析、导入解析、可见性检查、按文件预编译并按内容哈希缓存），
// 每个模块编成目标文件后再由后端链接成 .so 或可执行程序。
namespace {

    void printUsage(std::ostream& out, const char* program) {
        out << "用法: " << program << " <IR文件> -o <输出> [--link-lib <库名>] [--no-link-stdlib] [-O0|-O1|-O2|-O3]\n"
            << "      " << program << " <主程序.rp> [模块.rp…] -o <输出> [同上]\n"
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
        std::vector<std::string> files;  // 一起编译的模块文件（第一个 .rp 是主程序）
        std::vector<std::string> libraries = {"stdc++"};  // 默认链 stdc++，--link-lib 增加、--no-link-stdlib 取消
        int level = 1;
        bool scan = false;  // 只输出依赖图与模块映射，不编译不链接
    };

    void addLibrary(Options& options, const std::string& name) {
        if (std::find(options.libraries.begin(), options.libraries.end(), name) == options.libraries.end()) options.libraries.push_back(name);
    }

    // 模块对象的 IR：本步只实现模块本身（解析/导入/预编译管线），模块代码生成待下一步接入，
    // 每个模块先编成一个只含注释的合法空模块对象。
    std::string moduleIr(const std::string& stem) { return "; rp 预编译模块 " + stem + "\n"; }

    // .rp 输入：解析全部模块、解析导入、逐个按缓存键预编译（命中缓存不重编），最后链接
    int runModuleProgram(const Options& options) {
        namespace fs = std::filesystem;
        rp::modules::System system;
        system.addArgumentFile(options.input);
        for (const std::string& file : options.files) system.addArgumentFile(file);
        system.resolve();

        const std::vector<fs::path> order = system.linkOrder();
        if (options.scan) {
            for (const fs::path& path : order) {
                std::cout << "file " << path.string() << '\n';
                std::vector<fs::path> deps = system.file(path).parsed.directDeps;
                std::sort(deps.begin(), deps.end());
                deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
                for (const fs::path& dep : deps) std::cout << "depends-on " << dep.string() << '\n';
            }
            for (const auto& [full, module] : system.namedModules()) {
                std::cout << "module " << full;
                for (const fs::path& f : module.files) std::cout << ' ' << f.string();
                std::cout << '\n';
            }
            return 0;
        }
        if (options.output.ends_with(".o")) {
            if (order.size() != 1) throw std::runtime_error("多个模块不能只编译成一个目标文件，请输出 .so 或可执行程序");
            rp::backend::compile(moduleIr(system.file(order[0]).parsed.stem), options.output, options.level);
            return 0;
        }
        const fs::path cache = rp::modules::cacheDirectory();
        std::error_code error;
        fs::create_directories(cache, error);
        std::vector<fs::path> objects;
        for (const fs::path& path : order) {
            const std::string key = system.cacheKey(path);
            const fs::path object = cache / (key + ".o");
            if (!fs::exists(object)) {
                rp::backend::compile(moduleIr(system.file(path).parsed.stem), object, options.level);
            }
            objects.push_back(object);
        }
        rp::backend::link(objects, options.output, options.libraries, options.output.ends_with(".so"));
        return 0;
    }

}  // namespace

int main(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (argument == "--scan") {
            options.scan = true;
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
            options.files.push_back(argument);
        }
    }
    if (options.input.empty() || (!options.scan && options.output.empty())) return usage(argv[0]);

    try {
        if (options.input.ends_with(".rp")) return runModuleProgram(options);
        if (!options.files.empty()) return usage(argv[0]);  // 多文件只用于 .rp 模块
        std::ifstream file(options.input, std::ios::binary);
        if (!file) throw std::runtime_error("不能读取文件 " + options.input);
        const std::string ir((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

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
