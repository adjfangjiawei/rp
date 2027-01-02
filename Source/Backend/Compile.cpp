#include <cstdlib>
#include <memory>

#include "Backend.h"

#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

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

        // 目标机 CPU 名：与 clang 驱动在「无 -march/-mcpu/-mtune」时的默认选择一致
        // （clang/lib/Driver/ToolChains/CommonArgs.cpp 的 getCPUName 按架构分派，
        //  各 Arch 助手（X86/ARM/AArch64/RISCV/SystemZ 等）给出无选项时的默认 CPU，下方逐项对应）。
        // 传 "" 时 TTI 拿不到具体子目标模型，代码生成阶段 SDAG 的除法窄化等成本判定一律
        // 保守不触发（var_div_loop 的 i64 除法无法窄化为 i32 div 快路径即此故，实测 22ms 对 9ms）。
        // features 维持 ""：x86/ppc/s390x/wasm 的 clang 默认即空；arm/aarch64/riscv 等 clang 由
        // arch 串派生特征列表，多数已含于所选 CPU 的 LLVM 处理器默认特征，完整派生不在此列。
        // tune 经 C API TargetMachineOptions 无入口（clang 靠前端函数属性传 x86 的 generic），
        // 所选默认 CPU 的内建 tune 即 generic，门控条件已满足。
        std::string targetCpu(const std::string& triple) {
            const std::string arch = triple.substr(0, triple.find('-'));
            auto has = [&triple](const char* needle) {
                return triple.find(needle) != std::string::npos;
            };
            auto startsWith = [&arch](const char* prefix) {
                return arch.rfind(prefix, 0) == 0;
            };
            // x86 家族（x86::getX86TargetCPU 的无 -march 默认分支）
            if (arch == "x86_64" || arch == "x86_64h" || arch == "i386" || arch == "i486" ||
                arch == "i586" || arch == "i686") {
                const bool is64 = arch == "x86_64" || arch == "x86_64h";
                if (has("-darwin") || has("macosx") || has("driverkit")) {
                    if (arch == "x86_64h") return "core-avx2";
                    // macosx>=10.12 或 darwin>=16（macOS 10.12）对应 clang 的 !isOSVersionLT(10,12)
                    const size_t mpos = triple.find("macosx");
                    const size_t dpos = triple.find("darwin");
                    if (mpos != std::string::npos) {
                        const long major = std::atoi(triple.c_str() + mpos + 6);
                        const size_t dot = triple.find('.', mpos + 6);
                        const long minor = dot == std::string::npos ? 0 : std::atoi(triple.c_str() + dot + 1);
                        if (major > 10 || (major == 10 && minor >= 12)) return "penryn";
                    } else if (dpos != std::string::npos) {
                        if (std::atoi(triple.c_str() + dpos + 6) >= 16) return "penryn";
                    }
                    if (has("driverkit")) return "nehalem";
                    return is64 ? "core2" : "yonah";
                }
                if (has("-ps4")) return "btver2";
                if (has("-ps5")) return "znver2";
                if (has("android")) return is64 ? "x86-64" : "i686";
                if (is64) return "x86-64";
                if (has("netbsd")) return "i486";
                if (has("haiku") || has("openbsd")) return "i586";
                if (has("freebsd")) return "i686";
                if (has("linux")) return "i686"; // 本机 clang 20.1.8 实测：linux 32 位默认即 i686
                return "pentium4"; // clang 代码的 default 分支
            }
            // AArch64 家族（aarch64::getAArch64TargetCPU 的无 -mcpu 默认分支）
            if (arch == "aarch64" || arch == "aarch64_be" || arch == "arm64" || arch == "arm64e" ||
                arch == "aarch64_32") {
                const bool macLike = has("-darwin") || has("macosx"); // isTargetMachineMac 近似：不含 ios/tvos/watchos
                const bool darwinOS = macLike || has("-ios") || has("-tvos") || has("-watchos") || has("-visionos");
                if (macLike && arch != "aarch64_be" && arch != "aarch64_32") return "apple-m1";
                if (has("xros")) return "apple-a12";
                if (arch == "arm64e" && darwinOS) return "apple-a12";
                if (darwinOS) return arch == "aarch64_32" ? "apple-s4" : "apple-a7";
                return "generic";
            }
            // 32 位 ARM（arm::getARMTargetCPU → getARMCPUForArch 的常见 arch 串结果）
            if (startsWith("arm") || startsWith("thumb")) {
                if (arch == "armv6m" || arch == "thumbv6m") return "cortex-m0";
                if (arch == "armv7m" || arch == "thumbv7m") return "cortex-m3";
                if (arch == "armv7em" || arch == "thumbv7em") return "cortex-m4";
                if (arch == "armv6") return "arm1136jf-s";
                return "generic";
            }
            if (startsWith("riscv64")) return "generic-rv64"; // riscv::getRISCVTargetCPU
            if (startsWith("riscv32")) return "generic-rv32";
            if (arch == "ppc64le") return "ppc64le"; // PPC::getNormalizedPPCTargetCPU(T)
            if (arch == "ppc64") return "ppc64";
            if (arch == "ppc" || arch == "ppcle") return "ppc";
            if (arch == "s390x") return has("zos") ? "zEC12" : "z13"; // systemz::getSystemZTargetCPU（默认 arch 随 clang 构建配置，本机为 z13）
            if (arch == "mips64" || arch == "mips64el") return "mips64r2"; // mips::getMipsCPUAndABI 默认
            if (arch == "mips" || arch == "mipsel") return "mips32r2";
            if (arch == "sparc") return "v9"; // sparc::getSparcTargetCPU 默认（sparcv9/sparc64/sparcel 为 ""）
            if (arch == "csky") return "ck810";
            if (arch == "wasm32" || arch == "wasm64") return "generic";
            if (arch == "loongarch64") return "loongarch64"; // loongarch32 为 ""
            if (arch == "hexagon") return "hexagonv68"; // 驱动默认版本
            return ""; // avr/m68k/nvptx/bpf/r600/amdgcn/xtensa/lanai 及未列架构：clang 同样传 ""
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

    std::string defaultTargetTriple() { return targetTriple(); }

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
        const int optLevel = level < 0 ? 0 : level > 3 ? 3 : level;
        // TargetMachine 创建昂贵且与模块无关: 按 (三元组, 优化级) 每线程缓存一份机器与布局(CPU 由三元组唯一决定, 无需进键),
        // 并行编译时各线程各用自己的实例(同实例并发 emit 非线程安全, 故不能共享单例)。
        struct MachineCache {
            std::string triple;
            int level = -1;
            Owner<LLVMOpaqueTargetMachine, LLVMDisposeTargetMachine> machine;
            Owner<LLVMOpaqueTargetData, LLVMDisposeTargetData> layout;
        };
        thread_local MachineCache cache;
        if (cache.level != optLevel || cache.triple != triple || !cache.machine) {
            LLVMTargetRef target = nullptr;
            if (LLVMGetTargetFromTriple(triple.c_str(), &target, &message)) throw Failure("LLVM 不支持目标 " + triple + "：" + take(message));
            // 级别由命令行 -O 选择（默认 -O0 不跑优化管线，保编译速度）；-O1..-O3 在发射前跑
            // PassBuilder 标准管线（mem2reg/SROA/内联/GVN/循环加载消除等），级别同时映射代码生成档。
            const LLVMCodeGenOptLevel levels[] = {LLVMCodeGenLevelNone, LLVMCodeGenLevelLess, LLVMCodeGenLevelDefault, LLVMCodeGenLevelAggressive};
            const std::string cpu = targetCpu(triple);
            cache.machine = Owner<LLVMOpaqueTargetMachine, LLVMDisposeTargetMachine>(
                LLVMCreateTargetMachine(target, triple.c_str(), cpu.c_str(), "", levels[optLevel], LLVMRelocPIC, LLVMCodeModelDefault));
            if (!cache.machine) throw Failure("LLVM 不能为 " + triple + " 生成代码");
            cache.layout = Owner<LLVMOpaqueTargetData, LLVMDisposeTargetData>(LLVMCreateTargetDataLayout(cache.machine.get()));
            cache.triple = triple;
            cache.level = optLevel;
        }
        LLVMSetTarget(module.get(), triple.c_str());
        LLVMSetModuleDataLayout(module.get(), cache.layout.get());
        if (optLevel > 0) {
            const char* pipeline = optLevel == 1 ? "default<O1>" : optLevel == 2 ? "default<O2>" : "default<O3>";
            LLVMPassBuilderOptionsRef passOptions = LLVMCreatePassBuilderOptions();
            // 性能纪律：关循环展开。RP 发射为格内存形态，展开在提升后制造大量并行活值+栈溢出（int_loop 实测展开版慢于不展开版，
            // 与 GCC -O2 不展开的形态同级）；禁止以"标准管线默认"为由保留负收益优化——需要展开的形态由前端形态本身给出（如已展开的打印直打）
            LLVMPassBuilderOptionsSetLoopUnrolling(passOptions, 0);
            LLVMErrorRef error = LLVMRunPasses(module.get(), pipeline, cache.machine.get(), passOptions);
            LLVMDisposePassBuilderOptions(passOptions);
            if (error)
                throw Failure("LLVM 优化管线失败：" + take(LLVMGetErrorMessage(error)));
        }
        if (LLVMTargetMachineEmitToFile(cache.machine.get(), module.get(), const_cast<char*>(object.c_str()), LLVMObjectFile, &message)) {
            throw Failure("LLVM 编译失败：" + take(message));
        }
    }

}  // namespace rp::backend
