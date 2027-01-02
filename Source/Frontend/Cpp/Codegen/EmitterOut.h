#pragma once

// Emitter 输出状态面：@.rp.outcur 静态/符号游标、合并器缓冲、尾直写与栈缓冲候选、
// rng 线程化状态（Emitter 输出子系统，见 CodegenEmitter.cpp 的 outSym*/flushOutPending 等）。

#include <cstddef>
#include <string>
#include <vector>

namespace rp::cli {
    namespace detail {

        struct EmitterOut {
            bool outPosStatic = false;        // 当前直线段 @.rp.outcur 编译期已知（仅 rpInit 入口帧置位，直线累加）
            long long outPosStaticVal = 0;    // 已知光标值（0..65536）
            bool outPosGuard = false;         // emitOutKnownText 自身发射期间豁免 line() 失效扫描
            // 符号化游标（直线段区间追踪）：动态长度送货后静态精确跟踪失效，改持 SSA 游标 + 绝对区间 [lo,hi]；
            // 区间证明容纳时后续送货免 load/容量判定/写回（脏标记延迟落全局），任何逃逸（调用/刷出/块/分支）先写回。
            bool outSymValid = false;         // 符号游标有效（当前块可达其表达式，支配关系由 outSymDom 佐证）
            std::string outSymCur;            // 游标表达式（%tN 或十进制常量）；outPosStatic 时由 outPosStaticVal 刷新决定
            long long outSymLo = 0;           // 游标区间下界（绝对偏移，恒 lo<=真实游标<=hi）
            long long outSymHi = 0;           // 游标区间上界（hi+worst<=65536 时方可证明容纳并免判定）
            bool outSymDirty = false;         // 全局 @.rp.outcur 落后于符号游标（为真时逃逸点必须先写回）
            bool outSymGuard = false;         // 符号化送货自身发射期间豁免逃逸处理（内部块/分支不触发写回失效）
            std::vector<std::string> outSymDom;  // 当前游标表达式已证明支配入口的块名（block() 命中才保留）
            size_t outSymTermPos = std::string::npos;  // 最近块终止行在 ir 中的字节位（迟到写回插回其前；switch 续行保持首行位）
            std::string outPending;             // 编译期已知待落位文本（连续 print 合并器缓冲）
            long long outPendingStart = 0;    // outPending[0] 在 @.rp.outbuf 中的落位偏移（物理已写前缀之后）
            std::string outPendingUnknown;      // 光标未知时的已知文本缓冲（与静态段互斥；落位时整段一次池追加）
            bool outSyscallInline = false;      // 直写走内联 syscall（x86_64-linux 门控，Codegen.cpp 按后端三元组置位）；否则回退 libc @write
            bool outTopEntry = false;         // 本模块为可执行入口模块（rpInit 起点光标=0 的前提）
            bool rngOnce = false;             // 本文件唯一 random 调用点且顶层直线恰执行一次（scanRngOnce 判定）：种子无状态直取
            bool rngThread = false;           // 全部 random 位点顶层直线各恰一次（scanRngThread 判定）：状态 SSA 接力，无全局访存
            std::string rngThreadState;       // 线程化状态接力 SSA（最近位点的状态值；beginFunc 清空）
            int rngThreadRemain = 0;          // 线程化剩余位点数（含当前位点；最后位点只发哈希步、省状态加法）
            std::string outTailPos;           // 顶层静态融合段收尾游标表达式（入口光标 0 时记录；其后任何发射行经 line() 即失效，尾刷改整段直写）
            std::string outTailStoreLine;     // outTailPos 对应的 @.rp.outcur 写回行原文（尾直写时删除）
            long long outStackCap = 0;        // 栈缓冲候选上限（顶层钩子覆盖证明后置位，融合内复核后由钩子清零）
            std::string outStackBuf;          // 栈缓冲 alloca SSA 名（栈模式融合落位后记录，收尾直写）
            std::string outStackTy;           // 栈缓冲数组类型文本（与 alloca 同）
            std::string outStackPos;          // 栈模式融合段最终游标表达式（SSA 名或字面量）
            bool inTopInit = false;  // emitModuleTopInit 事件期（rpInit 发射中）

            void outSymInvalidate();  // 同步后失效符号游标（全局游标已最新，后续送货从全局重建/走旧路径）

            bool outSymAcquire(std::string& curExpr, long long& lo, long long& hi);  // 取当前符号游标（静态模式刷新为精确常量）；无效返回 false
            void outSymCommit(const std::string& newCur, long long addLo, long long addHi);  // 动态送货登记：区间按 [addLo,addHi] 推进、置脏、静态精确跟踪转动态
        };

    }  // namespace detail
}  // namespace rp::cli
