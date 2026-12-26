#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

#include "Backend.h"
#include "CodeGenerator.h"
#include "Compiled.h"
#include "Cpp.h"
#include "Interpreter.h"
#include "LiveOutput.h"
#include "Parser.h"
#include "Process.h"
#include "SupportIR.h"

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

    // 把一个桥的 C++ 源码生成 LLVM IR（前端的工作）。找不到能生成 IR 的编译器时返回假；
    // 后端只编译 IR，没有 IR 的桥到不了后端。某一类实例化编不出来时去掉那一段重试
    bool bridgeIr(rp::backend::Bridge& bridge) {
        std::vector<std::vector<std::string>> commands;
        if (const char* chosen = std::getenv("RP_CXX"); chosen && *chosen) {
            std::vector<std::string> command = rp::splitWords(chosen);
            if (!command.empty() && command[0].find("clang") != std::string::npos) commands.push_back(command);
        }
        if (commands.empty()) commands = {{"clang++"}, {"clang"}};
        static std::atomic<int> number = 0;  // 桥并行编译时各线程各用一个目录，计数须原子
        std::error_code error;
        const std::filesystem::path directory =
            std::filesystem::temp_directory_path(error) / ("rp-bridge-" + std::to_string(::getpid()) + "-" + std::to_string(number.fetch_add(1)));
        if (error) return false;
        std::filesystem::create_directories(directory, error);
        if (error) return false;
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(path, ignored);
            }
        } cleanup{directory};
        write(directory / "bridge.h", rp::cppBridge);
        std::string text = "#include \"bridge.h\"\n"
                           "extern \"C\" void rp_prebuilt_register(const char* source, std::size_t size, const RpEntry* entries, std::size_t count);\n"
                           "extern \"C\" void rp_prebuilt_register_ex(const char* source, std::size_t size, std::size_t index, const char* key, std::size_t keySize, RpEntry entry);\n"
                           "#if !defined(_WIN32)\n"
                           "extern \"C\" __attribute__((weak, visibility(\"hidden\"))) void* __dso_handle = nullptr;\n"
                           "#endif\n" +
                           bridge.source;
        const auto strip = [](std::string& target, const std::string& begin, const std::string& end) {
            const size_t at = target.find(begin);
            if (at == std::string::npos) return false;
            const size_t stop = target.find(end, at);
            if (stop == std::string::npos) return false;
            target.erase(at, stop + end.size() - at);
            return true;
        };
        std::vector<std::string> options;
        for (const std::string& flag : rp::splitWords(bridge.flags.c_str())) {
            if (flag.starts_with("-l") || flag.starts_with("-L") || flag.starts_with("-Wl,")) continue;
            options.push_back(flag);
        }
        const std::filesystem::path source = directory / "bridge.cpp";
        const std::filesystem::path ir = directory / "bridge.ll";
        const std::string log = (directory / "log").string();
        for (;;) {
            write(source, text);
            bool found = false;
            for (std::vector<std::string> command : commands) {
                command.insert(command.end(), {"-std=c++20", "-O0", "-w", "-emit-llvm", "-S", "-DRP_LIBRARY", "-fPIC", "-I" + directory.string()});
                if (!bridge.directory.empty()) command.insert(command.end(), {"-iquote", bridge.directory});
                command.insert(command.end(), options.begin(), options.end());
                command.insert(command.end(), {"-c", source.string(), "-o", ir.string()});
                const int status = rp::runProgram(command, log);
                if (status == 127) continue;
                found = true;
                if (status == 0) {
                    bridge.ir = rp::readFile(ir);
                    return !bridge.ir.empty();
                }
                break;
            }
            if (!found) return false;
            if (!strip(text, "//[[rp-generic-b]]\n", "//[[rp-generic-b-end]]\n") &&
                !strip(text, "//[[rp-common]]\n", "//[[rp-common-end]]\n") &&
                !strip(text, "//[[rp-inst]]\n", "//[[rp-inst-end]]\n"))
                return false;
        }
    }

    // extern "cpp" 的块编入程序。标准库的块也一样（内容在 Library/，随程序编译），没有预编译的库
    std::vector<rp::backend::Bridge> bridgesOf(const std::vector<std::shared_ptr<const rp::CppBlock>>& blocks,
                                               const std::map<std::string, std::vector<rp::CppInstantiation>>& instantiations) {
        // 先去重并生成源码（顺序不变），再并行把每个桥编成 IR：每块要启一个 clang++ 子进程，
        // 各自独立，原来串行是整程序编译最慢的一段（demo 约六块、每块约一秒）。线程只做分发，
        // 任一线程的异常在汇合后重新抛出，与原来串行时抛出的效果一致
        std::vector<rp::backend::Bridge> bridges;
        std::set<std::string> seen;
        const auto add = [&](const std::shared_ptr<const rp::CppBlock>& block) {
            if (!seen.insert(block->source).second) return;
            const auto found = instantiations.find(block->source);
            bridges.push_back(rp::backend::Bridge{rp::bridgeSource(*block, found == instantiations.end() ? std::vector<rp::CppInstantiation>{} : found->second),
                                                  block->flags, block->directory, ""});
        };
        for (const auto& block : rp::libraryBlocks()) add(block);
        for (const auto& block : blocks) add(block);
        std::atomic<size_t> next = 0;
        std::exception_ptr failure;
        std::mutex failureMutex;
        const auto work = [&] {
            try {
                for (;;) {
                    const size_t at = next.fetch_add(1);
                    if (at >= bridges.size()) return;
                    if (!bridgeIr(bridges[at])) throw std::runtime_error("桥的 IR 未能生成：需要能生成 IR 的编译器（clang++），或用环境变量 RP_CXX 指定");
                }
            } catch (...) {
                std::lock_guard<std::mutex> lock(failureMutex);
                if (!failure) failure = std::current_exception();
            }
        };
        const size_t workers = bridges.size() > 1 ? std::min<size_t>(4, std::max(1u, std::thread::hardware_concurrency())) : 1;
        if (workers > 1) {
            std::vector<std::thread> pool;
            for (size_t i = 1; i < workers; ++i) pool.emplace_back(work);
            work();
            for (auto& thread : pool) thread.join();
        } else {
            work();
        }
        if (failure) std::rethrow_exception(failure);
        return bridges;
    }

    void compile(const std::string& ir, const Options& options, const std::vector<std::shared_ptr<const rp::CppBlock>>& blocks,
                 const std::map<std::string, std::vector<rp::CppInstantiation>>& instantiations) {
        const std::filesystem::path output = options.output;
        const std::string kind = output.extension().string();
        if (kind == ".ll") return write(options.output, ir);
        if (kind == ".o") return rp::backend::compile(ir, output, options.level);
        if (kind == ".so") return rp::backend::buildShared(ir, output, options.level, bridgesOf(blocks, instantiations), rp::cppSupportIr);
        throw std::runtime_error("后端只把 IR 编成 .so：输出请用 .so 后缀（看 IR 用 .ll，目标文件用 .o）");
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
        const rp::backend::Built built(ir, options.level, bridgesOf(blocks, instantiations), rp::cppSupportIr);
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
