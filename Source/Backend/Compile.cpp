#include <memory>

#include "Backend.h"

#ifdef RP_LLVM

#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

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

        void initialize() {
            static const bool done = [] { return !LLVMInitializeNativeTarget() && !LLVMInitializeNativeAsmPrinter(); }();
            if (!done) throw Failure("LLVM 不支持这台机器的处理器");
        }

    }  // namespace

    bool isAvailable() { return true; }

    std::string version() {
        unsigned major = 0, minor = 0, patch = 0;
        LLVMGetVersion(&major, &minor, &patch);
        return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch) + " " + take(LLVMGetDefaultTargetTriple());
    }

    void compile(const std::string& ir, const std::filesystem::path& object, int level) {
        initialize();
        const Owner<LLVMOpaqueContext, LLVMContextDispose> context(LLVMContextCreate());
        // LLVMParseIRInContext 取走 buffer。文本形式的 IR 要求末尾有 0，std::string 正好如此
        LLVMMemoryBufferRef buffer = LLVMCreateMemoryBufferWithMemoryRange(ir.c_str(), ir.size(), "rp", 1);
        LLVMModuleRef parsed = nullptr;
        char* message = nullptr;
        if (LLVMParseIRInContext(context.get(), buffer, &parsed, &message)) throw Failure("LLVM 不接受生成的 IR：" + take(message));
        const Owner<LLVMOpaqueModule, LLVMDisposeModule> module(parsed);

        const std::string triple = take(LLVMGetDefaultTargetTriple());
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

namespace rp::backend {

    bool isAvailable() { return false; }
    std::string version() { return "无"; }
    void compile(const std::string&, const std::filesystem::path&, int) { throw Failure("这个 rpc 构建时没有 LLVM，不能编译"); }

}  // namespace rp::backend

#endif
