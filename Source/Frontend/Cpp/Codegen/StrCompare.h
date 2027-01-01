#pragma once

#include <string>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {
        using namespace rp::modules;

        // 字符串/字节比较发射器（独立处理 string/bytes 的 ==、!= 与序比较）：
        // 1) 编译期可决定：操作数纯且编译期字节内容已知（字面量直绑、单次字面量初始化
        //    变量、纯拼接）时，比较在前端折成布尔常量，操作数不发射、字面量池无引用；
        // 2) 运行期等值快路径：长度检查 + 同指针短路（自比/同池免 memcmp），已知短长
        //    (<=16) 内联宽读比较（8..16 首尾重叠、1..7 逐字节，绝不越界读），其余回退
        //    bcmp 库调用（只问相等、免大小符号，优于 memcmp；本机 LLVM 20 的
        //    @llvm.bcmp 内建在 SDAG 不降级会留未定义符号，实测 llc-20，故用库调用形态）；
        // 3) 序比较保留 memcmp 三路序语义（需大小符号，bcmp 不可替代）。
        // 虚拟重复视图（x↑n，描述符基底可能短于逻辑长度）单独处理：基底与总份数
        // 静态已知时与已知内容折叠（0 运行期指令）；单侧虚拟对运行期串走图案内联
        // （基底已知且总长<=16）或自周期 bcmp（只读对侧与基底首块，永不物化展开）；
        // 双侧虚拟走 Fine-Wilf 前缀周期比对（基底内下标取模读，永不越界基底）。
        class StrCompareEmitter {
          public:
            explicit StrCompareEmitter(Emitter& em) : em_(em) {}

            // 可决定比较（emitCompareT 发射操作数之前调用）：单对比较、两侧静态类型同为
            // string/bytes，且字节内容编译期可决定（或同一纯变量自比）时返回 true 并给出常量结果。
            bool tryEmitDecidable(int cmpIdx, const Expr& e, Emitter::TVal& out);
            // 运行期比较：按 code（CmpOp 0..5）发射，out 为 i1 SSA 名（或 "true"/"false"）；字段不可得返回 false。
            bool emitCompare(const Emitter::TVal& a, int ai, const Emitter::TVal& b, int bi, int code, std::string& out);
            // 静态下标读折叠（emitValueTIndex 发射操作数之前调用）：基底字节内容与下标
            // 编译期已知时，string 折成单字符字面量（print "h" 形态）、bytes 折成
            // 整数字面量（print 98 形态），不发射操作数、不物化。
            // 静态越界由 ExprCheck 先行拒绝（下标超出范围），此处不折仅作兜底。
            bool tryEmitConstIndex(const Expr& indexExpr, Emitter::TVal& out);
            // 已知文本值折叠：表达式字节内容编译期可决定（resolveKnownText）时发池字面量 TVal，
            // 操作数不发射。string/bytes 均可（类型由表达式静态类型定）。供值分发/拼接挂钩复用。
            bool tryEmitKnownString(int exprIdx, Emitter::TVal& out);
            bool knownTextOf(int idx, std::string& out);

          private:
            Emitter& em_;
            bool resolveKnownText(int idx, int depth, std::string& out);
            bool resolveVarByName(const std::string& name, const Expr& read, int depth, std::string& out);
            bool varWrittenElsewhere(const std::string& name) const;
            bool samePureVarRead(int x, int y) const;
            // 常量下标求值：整数字面量与 +-*/% 常量表达式（溢出 i64 / 除零不折）
            bool evalConstIndex(int idx, long long& out, int depth);
            static int knownOrd(const std::string& a, const std::string& b);
            std::string emitInlineShortEq(const std::string& pa, const std::string& pb, long long len);
            std::string emitBcmpEq(const std::string& pa, const std::string& pb, const std::string& n);
            std::string emitEq(const std::string& pa, const std::string& la, const std::string& pb,
                               const std::string& lb, bool allowInline);
            struct RepFacts {
                bool virt = false;          // 虚拟重复视图（repBase>=0）
                long long baseLen = -1;     // 基底逻辑长度（编译期）
                bool baseKnown = false;     // 基底字节内容编译期已知
                std::string baseText;       // baseKnown 时的基底内容
            };
            bool resolveRepBaseText(int idx, int depth, std::string& out);
            RepFacts repFactsOf(const Emitter::TVal& t, int exprIdx);
            std::string emitPatternEq(const std::string& p, const std::string& pattern);
            bool emitVirtVsDynEq(const std::string& repPtr, const std::string& repLen,
                                 const std::string& dynPtr, const std::string& dynLen,
                                 const RepFacts& fr, std::string& eq);
            bool emitBothVirtualEq(const std::string& pa, const std::string& la,
                                   const std::string& pb, const std::string& lb,
                                   const RepFacts& ra, const RepFacts& rb, std::string& eq);
            void ensureBcmpDecl();
        };

        // 模块程序集死池裁剪：pending 中未被本体引用的字面量池全局（@rpS$…）整行删除
        // （可决定比较折叠后其字面量成为死代码；池为 private 全局，逐文件裁剪安全）。
        std::string pruneDeadLitPools(const std::string& pending, const std::string& body);
    }  // namespace detail
}  // namespace rp::cli
