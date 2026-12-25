#include <cstdlib>
#include <memory>

#include "Backend.h"

#ifdef RP_LLVM

#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

#if defined(__ANDROID__)
#include <android/api-level.h>
#endif

namespace rp::backend {

    namespace {

        // LLVM 分配的文字，取走后释放
        std::string take(char* text) {
            std::string result = text ? text : "原因不明";
            LLVMDisposeMessage(text);
            return result;
        }

        template <typename T, void (*Dispose)(T*)>
        struct Disposer {
            void operator()(T* item) const { Dispose(item); }
        };
        template <typename T, void (*Dispose)(T*)>
        using Owner = std::unique_ptr<T, Disposer<T, Dispose>>;

        // 把链接进来的所有目标都初始化（交叉生成其他架构时用）。
        // 只带一个架构的 libLLVM 里这些符号可能不存在，声明为弱符号，没有时就当它不存在
        extern "C" {
#if defined(__GNUC__) || defined(__clang__)
        __attribute__((weak)) void LLVMInitializeAllTargets();
        __attribute__((weak)) void LLVMInitializeAllTargetMCs();
        __attribute__((weak)) void LLVMInitializeAllAsmPrinters();
        __attribute__((weak)) void LLVMInitializeAllAsmParsers();
        __attribute__((weak)) void LLVMInitializeAllTargetInfos();
#endif
        }

        // 要生成的目标。环境变量 RP_TARGET 可以指定，如 aarch64-linux-android24；
        // 安卓上 LLVM 的默认目标不一定带 API 等级，因此按编译时的架构补上

        std::string targetTriple() {
            if (const char* value = std::getenv("RP_TARGET"); value && *value) return value;
#if defined(__ANDROID__)
            const int api = __ANDROID_API__ >= 0 ? __ANDROID_API__ : 24;
            const std::string level = std::to_string(api);
#if defined(__aarch64__)
            return "aarch64-linux-android" + level;
#elif defined(__arm__)
            return "armv7a-linux-androideabi" + level;
#elif defined(__x86_64__)
            return "x86_64-linux-android" + level;
#elif defined(__i386__)
            return "i686-linux-android" + level;
#endif
#endif
            return take(LLVMGetDefaultTargetTriple());
        }

        void initialize() {
            static const bool done = [] {
                // 还要初始化汇编解析器：对象文件发射遇到模块级 asm（如 <iostream> 的 ios_base_library_init）
                // 时，流媒体需要解析器，否则 LLVM 19 报 "Inline asm not supported by this streamer"
                bool native = !LLVMInitializeNativeTarget() && !LLVMInitializeNativeAsmPrinter() && !LLVMInitializeNativeAsmParser();
#if defined(__GNUC__) || defined(__clang__)
                // 交叉生成其他架构时（如本机生成安卓的目标文件），把链接进来的目标都初始化
                if (LLVMInitializeAllTargets) LLVMInitializeAllTargets();
                if (LLVMInitializeAllTargetMCs) LLVMInitializeAllTargetMCs();
                if (LLVMInitializeAllAsmPrinters) LLVMInitializeAllAsmPrinters();
                if (LLVMInitializeAllAsmParsers) LLVMInitializeAllAsmParsers();
                if (LLVMInitializeAllTargetInfos) LLVMInitializeAllTargetInfos();
#endif
                return native;
            }();
            if (!done) throw Failure("LLVM 不支持这台机器的处理器");
        }

    }  // namespace

    bool isAvailable() { return true; }

    std::string version() {
        unsigned major = 0, minor = 0, patch = 0;
        LLVMGetVersion(&major, &minor, &patch);
        return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch) + " " + targetTriple();
    }

    void compile(const std::string& ir, const std::filesystem::path& object, int level, bool) {
        initialize();
        const Owner<LLVMOpaqueContext, LLVMContextDispose> context(LLVMContextCreate());
        // LLVMParseIRInContext 取走 buffer。文本形式的 IR 要求末尾有 0，std::string 正好如此
        LLVMMemoryBufferRef buffer = LLVMCreateMemoryBufferWithMemoryRange(ir.c_str(), ir.size(), "rp", 1);
        LLVMModuleRef parsed = nullptr;
        char* message = nullptr;
        if (LLVMParseIRInContext(context.get(), buffer, &parsed, &message)) throw Failure("LLVM 不接受生成的 IR：" + take(message));
        const Owner<LLVMOpaqueModule, LLVMDisposeModule> module(parsed);

        const std::string triple = targetTriple();
        LLVMTargetRef target = nullptr;
        if (LLVMGetTargetFromTriple(triple.c_str(), &target, &message)) throw Failure("LLVM 不支持目标 " + triple + "：" + take(message));
        const LLVMCodeGenOptLevel levels[] = {LLVMCodeGenLevelNone, LLVMCodeGenLevelLess, LLVMCodeGenLevelDefault, LLVMCodeGenLevelAggressive};
        const Owner<LLVMOpaqueTargetMachine, LLVMDisposeTargetMachine> machine(
            LLVMCreateTargetMachine(target, triple.c_str(), "", "", levels[level < 0 ? 0 : level > 3 ? 3 : level], LLVMRelocPIC, LLVMCodeModelDefault));
        if (!machine) throw Failure("LLVM 不能为 " + triple + " 生成代码");
        LLVMSetTarget(module.get(), triple.c_str());
        const Owner<LLVMOpaqueTargetData, LLVMDisposeTargetData> layout(LLVMCreateTargetDataLayout(machine.get()));
        LLVMSetModuleDataLayout(module.get(), layout.get());
        if (LLVMTargetMachineEmitToFile(machine.get(), module.get(), const_cast<char*>(object.c_str()), LLVMObjectFile, &message)) {
            throw Failure("LLVM 编译失败：" + take(message));
        }
    }

}  // namespace rp::backend

#else

#include <cstdlib>
#include <fstream>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "Process.h"

namespace rp::backend {

    namespace {

        // 没有把 LLVM 链接进来时，用外部的 clang++（也是 LLVM）编译 IR。
        // 本机交叉编译时构建 rpc-rp 就靠它，手机上没有 clang++，仍然需要链接进来的 LLVM
        void compileWithClang(const std::string& ir, const std::filesystem::path& object, int level, bool keep) {
#ifdef _WIN32
            (void)ir;
            (void)object;
            (void)level;
            throw Failure("这个 rpc 构建时没有链接 LLVM，不能编译");
#else
            std::vector<std::vector<std::string>> commands;
            if (const char* chosen = std::getenv("RP_CLANG"); chosen && *chosen) {
                commands = {splitWords(chosen)};
            } else {
                commands = {{"clang++"}, {"clang"}};
            }
            const std::string optimization = "-O" + std::to_string(level < 0 ? 0 : level > 3 ? 3 : level);
            const char* chosenTarget = std::getenv("RP_TARGET");
            const std::string triple = chosenTarget && *chosenTarget ? chosenTarget : "";
            // 内容不变的 IR（如支持代码）编一次存进缓存目录：文件名由 IR 内容、优化等级、目标和编译器命令定，
            // 与 Built 的整程序缓存用同一个目录，trim 一起管。0.5 秒的哈希省掉每次十几秒的重复编译
            std::filesystem::path cached;
            if (keep && std::getenv("RP_NO_CACHE") == nullptr) {
                if (const std::filesystem::path cache = cacheDirectory(); !cache.empty()) {
                    std::string material = optimization + "|" + triple;
                    for (const std::string& word : commands[0]) material += "|" + word;
                    cached = cache / ("支持-" + std::to_string(hashOf(ir)) + "-" + std::to_string(hashOf(material)) + ".o");
                    std::error_code ignored;
                    if (std::filesystem::exists(cached, ignored) && std::filesystem::file_size(cached, ignored) > 0) {
                        std::filesystem::last_write_time(cached, std::filesystem::file_time_type::clock::now(), ignored);
                        if (std::filesystem::copy_file(cached, object, std::filesystem::copy_options::overwrite_existing, ignored)) return;
                    }
                }
            }
            struct Directory {
                std::filesystem::path path;
                ~Directory() {
                    std::error_code ignored;
                    std::filesystem::remove_all(path, ignored);
                }
            };
            std::error_code error;
            std::string name = (std::filesystem::temp_directory_path(error) / "rp-clang-XXXXXX").string();
            if (error || !::mkdtemp(name.data())) throw Failure("不能建立临时目录");
            Directory directory{name};
            const std::filesystem::path input = directory.path / "program.ll";
            {
                std::ofstream file(input, std::ios::binary);
                file << ir;
                if (!file) throw Failure("不能写入临时文件来编译 IR");
            }
            const std::string log = (directory.path / "log").string();
            for (std::vector<std::string>& command : commands) {
                command.insert(command.end(), {"-w", optimization, "-fPIC"});
                if (!triple.empty()) command.push_back(std::string("--target=") + triple);
                command.insert(command.end(), {"-c", input.string(), "-o", object.string()});
                const int status = runProgram(command, log);
                if (status == 127) continue;
                if (status == 0) {
                    if (!cached.empty()) {
                        // 先写到别的名字再改名，其他程序不会读到一半
                        const std::filesystem::path partial = cached.string() + "." + std::to_string(::getpid());
                        std::error_code ignored;
                        if (std::filesystem::copy_file(object, partial, std::filesystem::copy_options::overwrite_existing, ignored)) {
                            std::filesystem::rename(partial, cached, ignored);
                        }
                    }
                    return;
                }
                std::string output = readFile(log);
                while (!output.empty() && output.back() == '\n') output.pop_back();
                throw Failure("LLVM 编译失败（" + command[0] + "）：" + output);
            }
            throw Failure("这个 rpc 构建时没有链接 LLVM，也没有找到 clang++，可以用环境变量 RP_CLANG 指定");
#endif
        }

    }  // namespace

    bool isAvailable() { return false; }
    std::string version() { return "无"; }
    void compile(const std::string& ir, const std::filesystem::path& object, int level, bool keep) { compileWithClang(ir, object, level, keep); }

}  // namespace rp::backend

#endif
