#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>

#include "Backend/Interpreter/Interpreter.h"
#include "Frontend/Parser/Parser.h"

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <source_file>" << std::endl;
        return 1;
    }

    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::cerr << "Error: 无法打开文件 " << argv[1] << std::endl;
        return 1;
    }
    std::string source(std::istreambuf_iterator<char>(file), {});

    auto diagnostics = std::make_shared<rp::frontend::DiagnosticEngine>();
    auto program = rp::frontend::Parser(source, argv[1], diagnostics).parse();
    if (!program) {
        return 1;
    }
    return rp::backend::Interpreter(std::cout, diagnostics).run(*program) ? 0 : 1;
}
