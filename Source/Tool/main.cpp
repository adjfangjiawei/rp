#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "CodeGenerator.h"
#include "Frontend.h"
#include "Interpreter.h"
#include "Parser.h"

namespace {

    int usage(const char* program) {
        std::cerr << "用法: " << program << " <源文件> [其他文件…]              直接执行。其他文件是模块，不必在主程序中写 import\n"
                  << "      " << program << " --live <源文件>                   直接执行，输出不久留在缓冲区中，供其他程序读取\n"
                  << "      " << program << " --check <源文件>                  只检查语法\n"
                  << "      " << program << " --emit-llvm <源文件> [-o <输出>]  编译为 LLVM IR，默认写到标准输出\n"
                  << "      " << program << " --functions                         以 JSON 列出标准库的函数\n"
                  << "加上 --rp-frontend 时，用 rp 写的前端解析，见 Source/Frontend/Rp\n";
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

    // 输出到管道时，每隔一小段时间送出缓冲区中的内容，使读取的一方及时看到
    class LiveOutput {
      public:
        LiveOutput() : worker([this] {
            std::unique_lock lock(mutex);
            while (!ended.wait_for(lock, std::chrono::milliseconds(50), [this] { return done; })) std::fflush(stdout);
        }) {}
        ~LiveOutput() {
            {
                std::lock_guard lock(mutex);
                done = true;
            }
            ended.notify_one();
            worker.join();
        }

      private:
        std::mutex mutex;
        std::condition_variable ended;
        bool done = false;
        std::thread worker;
    };

}  // namespace

int main(int argc, char* argv[]) {
    std::string input;
    std::string output;
    std::vector<std::string> files;
    bool compile = false;
    bool check = false;
    bool live = false;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--emit-llvm") {
            compile = true;
        } else if (argument == "--check") {
            check = true;
        } else if (argument == "--live") {
            live = true;
        } else if (argument == "--rp-frontend") {
            rp::useRpFrontend = true;
        } else if (argument == "--functions" && argc == 2) {
            return listFunctions();
        } else if (argument == "-o" && output.empty() && i + 1 < argc) {
            output = argv[++i];
        } else if (input.empty() && !argument.starts_with("-")) {
            input = argument;
        } else if (!argument.starts_with("-")) {
            files.push_back(argument);
        } else {
            return usage(argv[0]);
        }
    }
    if (input.empty() || (!output.empty() && !compile) || compile + check + live > 1) return usage(argv[0]);

    std::ifstream file(input, std::ios::binary);
    if (!file) {
        std::cerr << "错误: 无法打开文件 " << input << '\n';
        return 1;
    }
    rp::Sources sources{{input, {std::istreambuf_iterator<char>(file), {}}}};

    try {
        rp::Program program = rp::parse(sources, files);
        if (check) return 0;
        if (!compile) {
            std::optional<LiveOutput> output;
            if (live) output.emplace();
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
