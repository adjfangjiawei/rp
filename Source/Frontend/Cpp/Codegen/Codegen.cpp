// 模块 IR 生成（#18 F4 + #20）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性；变量声明/赋值按绑定生成全局单元存取（块变量/真全局/专有）
// 与局部槽位存取。帧搭建/函数发射/顶层初始化在 CodegenModuleFuncs.cpp，收尾裁剪与
// rng 准入扫描在 CodegenPrune.cpp（声明见 CodegenModuleInternal.h）。
// 符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
// 跨文件引用在链接时解析；无函数文件仍返回骨架阶段的空模块文本。
#include "Codegen.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <functional>

#include "ModuleInternal.h"
#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "StrCompare.h"
#include "Backend.h"  // defaultTargetTriple()：直写 syscall 门控须跟后端真实代码生成三元组
#include "CodegenModuleInternal.h"  // 模块装配自由函数（实现在 CodegenModuleFuncs.cpp / CodegenPrune.cpp）

namespace rp::cli {
    namespace detail {

    }  // namespace detail
    using namespace detail;


    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable) {
        using namespace rp::modules;
        // RP_DUMP_IR=<路径>: 调试用, 把最终 IR 写到该路径(正常运行零开销的 getenv)}
        static const bool dumpIrOn = std::getenv("RP_DUMP_IR") != nullptr;
        const auto dumpVerify = [](const std::string& irText) {
            if (!dumpIrOn) return;
            const char* dp = std::getenv("RP_DUMP_IR");
            if (!dp) return;
            std::ofstream out(dp);
            out << irText;
        };
        const ParsedFile& pf = file.parsed;
        std::vector<char> coveredStmt(pf.stmts.size(), 0);
        std::unordered_set<int> coveredVars, coveredCalls;
        collectCovered(pf, coveredStmt, coveredVars, coveredCalls);
        bool hasTopCall = false, hasTopVar = false, hasTopStmt = false;
        moduleTopFlags(pf, coveredStmt, hasTopCall, hasTopVar, hasTopStmt);
        if (pf.functions.empty() && !hasTopCall && !hasTopVar && !hasTopStmt) return "; rp 预编译模块\n";

        Emitter em;
        em.sys = &system;
        em.pf = &pf;
        em.fileId = pf.fileId;
        em.outTopEntry = isEntry && forExecutable && pf.directDeps.empty();
        em.rngOnce = scanRngOnce(pf);
        int rngThreadSites = 0;
        em.rngThread = scanRngThread(pf, rngThreadSites);
        em.rngThreadRemain = em.rngThread ? rngThreadSites : 0;  // 发射期递减：最后位点省状态加法（CodegenCallEmit）
        {   // 直写内联 syscall 门控：必须跟后端真实代码生成三元组（RP_TARGET 环境/宿主默认）——
            // --target 选项当前只进对象键、不改后端三元组（M6），若按 options.target 门控，
            // 在非 x86_64 宿主上误选 x86 约束会让 llc 直接拒绝整模块。前门控同 Pipeline 解析口径。
            const std::string bt = rp::backend::defaultTargetTriple();
            em.outSyscallInline = bt.rfind("x86_64-", 0) == 0 && bt.find("-linux") != std::string::npos;
        }  // 有导入模块时其 rpInit 可能先行打印污染起点光标，整程序单模块才可判定
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
            em.ownSyms.insert(functionSymbol(system, pf.fileId, fi));
        static const bool timingIr = std::getenv("RP_TIMING") != nullptr;
        using irClk = std::chrono::steady_clock;
        const auto irT0 = irClk::now();
        KindsEmitter(em).computeKinds();
        moduleNoteSlots(em, pf);
        const auto irT1 = irClk::now();

        std::vector<std::vector<int>> callsByFunc(pf.functions.size()), varsByFunc(pf.functions.size());
        for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
            const int enc = pf.calls[(size_t)ci].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) callsByFunc[(size_t)enc].push_back(ci);
        }
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const int enc = pf.variables[(size_t)vi].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) varsByFunc[(size_t)enc].push_back(vi);
        }
        emitModuleFunctions(em, system, pf, callsByFunc, varsByFunc, coveredVars, coveredCalls);
        const bool topIntoMain = isEntry && forExecutable && (hasTopCall || hasTopVar || hasTopStmt);
        if (hasTopCall || hasTopVar || hasTopStmt)
            emitModuleTopInit(em, system, pf, coveredStmt, coveredVars, coveredCalls, topIntoMain);

        const auto irT2 = irClk::now();
        std::string ir = "; rp module\n";
        ir += "%rp.Str = type { ptr }\n";
        ir += "%rp.Bytes = type { ptr, i64, i64, i64 }\n";
        em.dceDeadStrInserts();  // 死字面量聚合行先删，池修剪随后按引用回收
        em.dceDeadPureOps();     // 死纯运算行消除（无引用纯运算链整行删除，同上池修剪随后）
        const std::string livePending = pruneDeadLitPools(em.pending, em.ir);
        const auto irT3 = irClk::now();
        ir += livePending;
        ir += em.ir;
        ir += runtimeDeclsText(livePending, em.ir);  // 用户侧文本供运行时分片引用可达性裁剪（无引用慢路径不发射定义）
        const auto irT4 = irClk::now();
        if (isEntry && (forExecutable || hasTopCall) && !topIntoMain) {
            ir += "define i32 @main() {\nentry:\n  ret i32 0\n}\n";
        }
        ir = pruneUnreferencedRtSyms(pruneUnreferencedRtSyms(ir));  // 按需裁剪：模块只带真正引用的运行时声明面
        if (isEntry && forExecutable && pf.directDeps.empty() && em.outSyscallInline) tryNakedStart(ir);  // 单模块零引用极简形态转裸 _start（准入判定见 helper）
        if (timingIr) {
            const auto ms = [](irClk::time_point a, irClk::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
            std::cerr << "计时 moduleIr: kinds=" << ms(irT0, irT1) << "ms emit=" << ms(irT1, irT2) << "ms poolPrune=" << ms(irT2, irT3)
                      << "ms runtimeText=" << ms(irT3, irT4) << "ms rtPrune=" << ms(irT4, irClk::now()) << "ms\n";
        }
        dumpVerify(ir);
        return ir;
    }

}  // namespace rp::cli
