#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "CodeGenerator.h"
#include "Interpreter.h"
#include "Parser.h"

namespace {

    int usage(const char* program) {
        std::cerr << "用法: " << program << " <源文件>                          直接执行\n"
                  << "      " << program << " --emit-llvm <源文件> [-o <输出>]  编译为 LLVM IR，默认写到标准输出\n";
        return 1;
    }

}  // namespace

int main(int argc, char* argv[]) {
    std::string input;
    std::string output;
    bool compile = false;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--emit-llvm") {
            compile = true;
        } else if (argument == "-o" && output.empty() && i + 1 < argc) {
            output = argv[++i];
        } else if (input.empty() && !argument.starts_with("-")) {
            input = argument;
        } else {
            return usage(argv[0]);
        }
    }
    if (input.empty() || (!output.empty() && !compile)) return usage(argv[0]);

    std::ifstream file(input, std::ios::binary);
    if (!file) {
        std::cerr << "错误: 无法打开文件 " << input << '\n';
        return 1;
    }
    rp::Sources sources{{input, {std::istreambuf_iterator<char>(file), {}}}};

    try {
        rp::Program program = rp::parse(sources);
        if (!compile) {
            rp::Interpreter(std::cout).run(program);
            return 0;
        }
        std::string code = rp::generateIR(program, sources);
        if (output.empty()) {
            std::cout << code;
            return 0;
        }
        std::ofstream target(output, std::ios::binary);
        target << code;
        target.close();
        if (!target) {
            std::cerr << "错误: 无法写入文件 " << output << '\n';
            return 1;
        }
    } catch (const rp::Error& error) {
        std::cout.flush();
        rp::report(std::cerr, sources, error);
        return 1;
    }
    return 0;
}
