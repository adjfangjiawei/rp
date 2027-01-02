#pragma once

// 打印发射卫星类（自 Emitter 拆出）：emitPrint* 全部形态、重复打印三件、寄存器 tag
// 连打、连续 print 融合（printFusionRunSteps/emitPrintFusionSteps 与镜像登记）与
// 十进制小整数打包发射（emitDecimal*/computeSmallDecimal*/packFourDigits）。
// 状态经 Emitter& 访问；外部调用点以 PrintEmitter(*this).method(...) 临时对象形式调用。
#include <functional>
#include <string>

#include "CodegenTypes.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct PrintEmitter {
            explicit PrintEmitter(Emitter& em) : em_(em) {}

            bool emitPrintRepeatLit(const Stmt& s);
            bool emitPrintRep(const Stmt& s);
            std::string printRepBasePtr(const TVal& tv);
            std::string printRepDirectPtr(int ei, long long baseLen);
            void printRepLoop(const std::string& basePtr, long long baseLen, const std::string& totalOp);
            bool emitPrintTypeOfTag(const Stmt& s);
            bool emitPrintConcat(const Stmt& s);
            bool emitPrintSingleString(const Stmt& s);
            bool emitPrintKnownText(const Stmt& s);
            bool emitPrintKnownInt(const Stmt& s);
            bool emitPrintRegTag(const Stmt& s);
            bool emitPrintUnionCell(const Stmt& s);
            bool emitPrintSingleInt(const Stmt& s);
            bool emitPrintBool(const Stmt& s);
            bool emitPrintKnownFloat(const Stmt& s);
            void emitPrintRegTagRun(const std::string& key, int count);  // 寄存器 tag 连打分派：tag 只判一次，各选项块内连打 count 遍（单次 print 走 PrintStmt 同形分派）
            int regTagPrintRun(int i, int e, std::string& keyOut);  // 连续 print 同一寄存器 tag 变量的折叠游程（<2 返回 0）
            int printFusionRunSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin);  // 连续 print 融合判定（步骤序列抽象，语句序/顶层事件序共用）
            void emitPrintFusionSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin, int count);  // 融合送货：一次容量判定+一次游标写回贯穿整段
            void classifyFusionItem(const Stmt& s, const FusionMirrorMap& mirror, FusionItem& it);
            FusionMirror fusionMirrorRhs(const FusionMirrorMap& mirror, int ei);
            void fusionMirrorApplyStmt(FusionMirrorMap& mirror, const Stmt& ms);
            void fusionMirrorApplyVar(FusionMirrorMap& mirror, int vi);
            void emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline = false);  // i64 十进制：寄存器打包直发（见 emitDecimalPacked）
            void emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline);
            void emitDecimalSmall(const std::string& iv, const std::string& wty, long long bound, const std::string& Lexit, bool withNewline);
            void emitDecimalSmallSigned(const std::string& iv, const std::string& wty, long long absBound, const std::string& Lexit, bool withNewline);  // 有符号窄界直打：|v|<=absBound<=99999999，绝对值拆位+负号覆盖位
            void computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound, std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut, bool cleanTwo = false);  // 小整数拆位计算段（两/四位数打包+位数）；cleanTwo=融合专用洁净两位数包
            void computeSmallDecimal2(const std::string& uv, std::string& word, std::string& lenNum, bool cleanTwo);  // bound<=100 两位数档（storeTy 由分派填 i16）
            void computeSmallDecimal45(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy);  // bound<=100000 四/五位数档
            void computeSmallDecimal8(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy);  // bound<=100000000 八位数档
            void computeSmallDecimalDual(const std::string& iv0, const std::string& wty, long long bound, long long loBound, std::string& wordOut, std::string& word2Out, std::string& lenNumOut, std::string& storeTyOut);  // 9~16 位双寄存器档（hi/lo 各八位包）
            void computeScaledFloatPayload(const std::string& srcV, const std::string& srcTy, long long lo, long long hi, long long exp2,
                                           std::string& wordOut, std::string& word2Out, std::string& lenNumOut, std::string& storeTyOut,
                                           std::string& sufWordOut, std::string& sufLenOut);  // 缩放整数浮点载荷：整数部数字包 + 小数后缀 select 包（准入由调用方以 fintFactUsable 保证）
            void emitDecimalSmallDual(const std::string& iv0, const std::string& wty, long long bound, long long loBound, const std::string& Lexit, bool withNewline);  // 双寄存器档独立送货（0<=v<bound<=10^16）
            std::string packFourDigits(const std::string& x);  // 四位数字零填充打包（低字节=首位数字，≤8 位档与四/五位档共用）

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
