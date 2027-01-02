#pragma once

#include <string>
#include <vector>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        // 循环头 phi 台账（loopHeadBegin/loopBodyEntry/loopHeadFinish 三段共用）：
        // 头 phi 在头块发射时回边操作数未知，先以占位符 @hpb<uid>@ 占位，体内发射完在回边处改写。
        struct LitLoopHead {
            struct Phi {
                std::string key;                  // 格指针
                std::string head;                 // 头 phi SSA 名
                int uid = 0;                      // 占位符编号
                size_t irFrom = 0;                // ir 中占位符搜索起点
                LiteralSourceState::Entry pre;    // 头前条目（len/syms 供装入）
            };
            std::vector<Phi> phis;
            bool blanket = false;
        };

        // 字面量来源跟踪发射器（独立类，与 FlatPiecesEmitter/StrCompareEmitter 同构）：
        // - storeTyped 的 string 分支登记：源为编译期已知文本时取描述符池指针为来源；
        //   源为名字且源格有来源时传播同一条目；其余写入失效；
        // - storeTo 无类型写入只失效被写格条目（erasePtr 指名 ptr，来源=类型未知的写入点本身）；
        // - 分支/switch 汇合与循环回边、内联边界：同值保留、异值同长建 ptr phi、
        //   其余丢弃（纪律同 regTag 汇合）；循环体入口整表清空（回边携带值不可信）；
        // - 用户调用收尾（finishUserCall）整表清空：别名/输出形参可能改写实参格。
        // 跟踪状态住 Emitter::litSourceState，函数入口（beginFunc）清空。
        // 非 * 开头变量永远不能持有堆存储（本条全为帧格/字面量池指针，无堆）。
        class LiteralSourceEmitter {
          public:
            explicit LiteralSourceEmitter(Emitter& em) : em_(em) {}

            // storeTyped string 分支登记（写入前调用）：先失效目标格，再按源登记。
            void noteStoreTypedStr(const std::string& ptr, const Emitter::TVal& val, int valExpr);
            void erasePtr(const std::string& ptr);
            void clearAll();
            // if 汇合：pre/then/(else) 三态同值保留、异值同长 phi，其余丢弃（须在汇合块发射 phi）
            void mergeIf(const LiteralSourceState& pre, const LiteralSourceState& thenSt,
                         const LiteralSourceState* elseSt, const std::string& blkThenEnd,
                         const std::string& blkElseEnd, const std::string& blkPre);
            // typed switch 无 fallthrough 汇合：各 case 末态+无匹配边全同值保留、异值同长 phi
            void mergeSwitch(const LiteralSourceState& pre, const std::vector<LiteralSourceState>& ends,
                             const std::vector<std::string>& endBlocks, const std::string& blkNoMatch);
            // 回到 saved 并丢弃其后被改动的条目（循环出口/内联边界纪律）
            void restoreDropChanged(const LiteralSourceState& saved);
            // 循环头失效：体内被写格的条目在条件求值期不可信（回边值≠循环前值），镜像 clearLoopCarriedFacts
            void clearLoopCarried(int begin, int end);
            // 循环头处置（普通 while）：算体内写集（scanLoopWritten）；blanket 时先物化资格条目再整清；
            // 合格且头前有条目的被写格建头 phi（局部格恒可、全局格 blanket 时不行）并装入条目；
            // 不可行者整环抑制惰性（litNoLazy：体内写全物化，条件/体内读退回新鲜缓冲）。须在头块开头调用。
            LitLoopHead loopHeadBegin(int begin, int end, const std::string& blkPre);
            // 体内入口：装入头 phi 条目（blanket 整清后重装；非 blanket 时条件调用已失效者不重装、退缓冲），
            // 写集外条目保留（非 blanket）。替代旧 byPtr.clear()。
            void loopBodyEntry(const LitLoopHead& hi);
            // 回边收束：头 phi 后边操作数改写为体内末条目指针（缺失/异长时退格缓冲指针，扫描保证不发生）
            void loopHeadFinish(const LitLoopHead& hi);
            // 资格查：该格全部访问形态合规（文件级预扫描判定，见 LiteralSource.cpp litComputeEligible）
            bool isEligible(const std::string& ptr);
            // 物化一条登记到格缓冲（memcpy 池→缓冲 + 补零到格宽）
            void materializeEntry(const std::string& ptr, const LiteralSourceState::Entry& en);
            // 物化当前图中全部资格格（FlatPieces 写入点整清前调用）
            void materializeEligible();
            // 物化资格全局格（用户调用发射前调用：被调方可能读到缓冲）
            void materializeEligibleGlobals();
            // 只保留与 o 同值的条目（fallthrough/通用 switch 保守汇合）
            void intersectWith(const LiteralSourceState& o);

          private:
            // 体内写集扫描（clearLoopCarried 与 loopHeadBegin 共用）：收集被写格指针与 blanket 标志
            void scanLoopWritten(int begin, int end, std::unordered_set<std::string>& written, bool& blanket);
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
