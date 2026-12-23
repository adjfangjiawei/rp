#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>

#include "Interpreter.h"
#include "Parser.h"

namespace {

    void report(const std::string& filename, const std::string& source, const rp::Error& error) {
        std::cerr << filename << ':' << error.location.line << ':' << error.location.column << ": 错误: " << error.what()
                  << '\n';
        std::istringstream lines(source);
        std::string line;
        for (int i = 0; i < error.location.line; ++i) {
            line.clear();
            std::getline(lines, line);
        }
        std::cerr << "  " << line << '\n';
    }

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "用法: " << argv[0] << " <源文件>\n";
        return 1;
    }
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::cerr << "错误: 无法打开文件 " << argv[1] << '\n';
        return 1;
    }
    std::string source(std::istreambuf_iterator<char>(file), {});

    try {
        rp::Interpreter(std::cout).run(rp::parse(source));
    } catch (const rp::Error& error) {
        std::cout.flush();
        report(argv[1], source, error);
        return 1;
    }
    return 0;
}
