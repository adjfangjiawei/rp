#include <cstdlib>
#include <memory>

#include "Backend.h"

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

    void compile(const std::string& ir, const std::filesystem::path& object, int level) {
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
