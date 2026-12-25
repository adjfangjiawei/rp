#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <string>

#include "Backend.h"
#include "CodeGenerator.h"
#include "Compiled.h"
#include "Cpp.h"
#include "Interpreter.h"
#include "LiveOutput.h"
#include "Parser.h"

namespace {

    int usage(const char* program) {
        std::cerr << "用法: " << program << " <源文件> [其他文件…]              编译为机器码后执行。其他文件是模块，不必在主程序中写 import\n"
                  << "      " << program << " <源文件> [其他文件…] -o <输出>  只编译。输出为 .ll 时是 LLVM IR，.o 是目标文件，.so 可以用\n"
                  << "                                             " << program << " 或 rprun 执行，其余是可以独立执行的程序\n"
                  << "      " << program << " <程序.so>                       执行编译好的程序\n"
                  << "      " << program << " --interpret <源文件>            不编译，由解释器执行\n"
                  << "      " << program << " --build <源文件>                只编译，结果留在缓存中，以后执行时不必再编译\n"
                  << "      " << program << " --check <源文件>                只检查语法\n"
                  << "      " << program << " --emit-llvm <源文件> [-o <输出>] 只生成 LLVM IR，默认写到标准输出\n"
                  << "      " << program << " --functions                      以 JSON 列出标准库的函数\n"
                  << "      " << program << " --version                        LLVM 的版本和目标\n"
                  << "可以加上 --live：输出不久留在缓冲区中，供其他程序读取；-O0 到 -O3：优化的程度，默认为 -O1\n";
        return 1;
    }

    int listFunctions() {
        std::string result;
        for (const rp::FunctionForm& form : rp::libraryFunctions()) {
            result += (result.empty() ? "[[\"" : ",[\"") + form.name + "\",[";
            for (size_t i = 0; i < form.inputs.size(); ++i) result += (i == 0 ? "\"" : ",\"") + form.inputs[i] + "\"";
            result += "]]";
        }
        std::cout << result << "]\n";
        return 0;
    }

    struct Options {
        std::string input;
        std::string output;
        std::vector<std::string> files;
        bool interpret = false, emit = false, build = false, check = false, live = false;
        int level = 1;
    };

    void write(const std::string& path, const std::string& content) {
        std::ofstream target(path, std::ios::binary);
        target << content;
        target.close();
        if (!target) throw std::runtime_error("无法写入文件 " + path);
    }

    // extern "cpp" 的块编入程序。宿主已经预编译的（标准库）不用再编，执行时在宿主的预编译中找
    std::vector<rp::backend::Bridge> bridgesOf(const std::vector<std::shared_ptr<const rp::CppBlock>>& blocks,
                                               const std::map<std::string, std::vector<rp::CppInstantiation>>& instantiations) {
        std::vector<rp::backend::Bridge> bridges;
        for (const auto& block : blocks) {
            if (rp::isPrebuilt(block->source)) continue;
            const auto found = instantiations.find(block->source);
            bridges.push_back({rp::bridgeSource(*block, found == instantiations.end() ? std::vector<rp::CppInstantiation>{} : found->second),
                               block->flags, block->directory});
        }
        return bridges;
    }

    void compile(const std::string& ir, const Options& options, const std::vector<std::shared_ptr<const rp::CppBlock>>& blocks,
                 const std::map<std::string, std::vector<rp::CppInstantiation>>& instantiations) {
        const std::filesystem::path output = options.output;
        const std::string kind = output.extension().string();
        if (kind == ".ll") return write(options.output, ir);
        if (kind == ".o") return rp::backend::compile(ir, output, options.level);
        if (kind == ".so") return rp::backend::buildShared(ir, output, options.level, bridgesOf(blocks, instantiations));
        rp::backend::buildProgram(ir, output, options.level, bridgesOf(blocks, instantiations));
    }

    int execute(const Options& options, rp::Sources& sources) {
        const rp::Program program = rp::parse(sources, options.files);
        if (options.check) return 0;
        std::optional<rp::LiveOutput> live;
        if (options.interpret) {
            if (options.live) live.emplace();
            rp::Interpreter(std::cout).run(program);
            return 0;
        }
        std::vector<std::shared_ptr<const rp::CppBlock>> blocks;
        std::map<std::string, std::vector<rp::CppInstantiation>> instantiations;
        const std::string ir = rp::generateIR(program, sources, &blocks, &instantiations);
        if (!options.output.empty()) {
            compile(ir, options, blocks, instantiations);
            return 0;
        }
        if (options.emit) {
            std::cout << ir;
            return 0;
        }
        const rp::backend::Built built(ir, options.level, bridgesOf(blocks, instantiations));
        if (options.build) return 0;
        if (options.live) live.emplace();
        return rp::runCompiled(built.path());
    }

}  // namespace

int main(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--emit-llvm") {
            options.emit = true;
        } else if (argument == "--interpret") {
            options.interpret = true;
        } else if (argument == "--build") {
            options.build = true;
        } else if (argument == "--check") {
            options.check = true;
        } else if (argument == "--live") {
            options.live = true;
        } else if (argument == "--functions" && argc == 2) {
            return listFunctions();
        } else if (argument == "--version" && argc == 2) {
            std::cout << "LLVM " << rp::backend::version() << '\n';
            return 0;
        } else if (argument.size() == 3 && argument.starts_with("-O") && argument[2] >= '0' && argument[2] <= '3') {
            options.level = argument[2] - '0';
        } else if (argument == "-o" && options.output.empty() && i + 1 < argc) {
            options.output = argv[++i];
        } else if (argument.starts_with("-")) {
            return usage(argv[0]);
        } else if (options.input.empty()) {
            options.input = argument;
        } else {
            options.files.push_back(argument);
        }
    }
    if (options.input.empty() || options.interpret + options.emit + options.build + options.check > 1) return usage(argv[0]);
    if (!options.output.empty() && options.interpret + options.build + options.check + options.live > 0) return usage(argv[0]);
    if (options.live && options.emit + options.build + options.check > 0) return usage(argv[0]);

    rp::Sources sources;
    try {
        if (options.input.ends_with(".so")) {
            std::optional<rp::LiveOutput> live;
            if (options.live) live.emplace();
            return rp::runCompiled(options.input.find('/') == std::string::npos ? "./" + options.input : options.input);
        }
        std::ifstream file(options.input, std::ios::binary);
        if (!file) throw std::runtime_error("无法打开文件 " + options.input);
        sources.push_back({options.input, {std::istreambuf_iterator<char>(file), {}}});
        return execute(options, sources);
    } catch (const rp::Error& error) {
        std::cout.flush();
        rp::report(std::cerr, sources, error);
    } catch (const std::exception& error) {
        std::cout.flush();
        std::cerr << "错误: " << error.what() << '\n';
    }
    return 1;
}
