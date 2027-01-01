#pragma once

#include <string>
#include <vector>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        // 字面量来源跟踪发射器（独立类，与 FlatPiecesEmitter/StrCompareEmitter 同构）：
        // - storeTyped 的 string 分支登记：源为编译期已知文本时取描述符池指针为来源；
        //   源为名字且源格有来源时传播同一条目；其余写入失效；
        // - storeTo 无类型写入一律失效（保守兜底）；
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
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
