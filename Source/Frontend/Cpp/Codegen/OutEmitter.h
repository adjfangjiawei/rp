#pragma once

// 输出送货卫星类（自 Emitter 拆出）：emitOut* 光标送货全族（单字节/整段/已知文本）、
// 合并器落位（flushOutPending/emitOutPendingStores/emitOutImmStores/emitDirectWrite）、符号游标同步与重复倍增分析。
// 状态经 Emitter& 访问；外部调用点以 OutEmitter(*this).method(...) 临时对象形式调用。
#include <string>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct OutEmitter {
            explicit OutEmitter(Emitter& em) : em_(em) {}

            void emitOutAppendI8(const std::string& v8);
            void emitOutAppendByte(const std::string& v8);  // 单运行期字节（长度 1 已知）：光标编译期已知直落位，否则一次满界判定  // 字节（i8 名/字面量文本）寄存器直拷 .bss 输出缓冲槽，光标满 65536 即调 @rp.rt.outflush 写出
            void emitOutFlush();  // 调 @rp.rt.outflush 写出缓冲尾批并清零光标（空缓冲时函数内自判）
            void emitOutBytes(const std::string& ptrVal, const std::string& lenVal);  // 冷热分离：调用点仅内联快路径 memcpy，溢出/超长转冷慢路径运行时函数（零 alloca）
            bool emitOutKnownText(const std::string& text);  // 编译期已知文本入合并器缓冲（连续输出整段一次落位，65536 边界编译期切段），光标未知返回 false
            void flushOutPending(bool directFinal = false);  // 合并器落位：整段立即数存储+末尾一次写回游标；directFinal（rpInit 收尾确定点）改走池直写跳过缓冲
            void emitOutPendingStores(long long take);  // 合并器落位发射：前 take 字节立即数存储（显式对齐按已知偏移算）
            void emitOutImmStores(const std::string& bytes, const std::string& baseExpr, const std::string& bufPtr = "@.rp.outbuf", const std::string& bufTy = "[65536 x i8]", long long slackAfter = 0);  // 已知字节立即数整字写入 bufPtr[baseExpr..]（slackAfter：块尾已证明可覆写余量，准许 9..15B 块 i128 过冲写）
            void emitDirectWrite(const std::string& bufPtr, const std::string& bufTy, const std::string& lenExpr);  // 缓冲整段一次直写（内联 syscall 门控同 flushOutPending 直写口径）
            void emitOutTextChunk(const std::string& text);  // 已知文本整段送货：光标已知直发，不知走 emitOutBytes 单次判定（禁逐字节）
            void outSymSync();  // 符号游标脏则直写一条 store 回 @.rp.outcur 并清脏（不走 line()：调用方须处于目标块文本位置）
            void finishScr();
            RepPlan analyzeRepeat(long long baseLen, long long staticFactor) const;  // staticFactor<0=运行期未知

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
