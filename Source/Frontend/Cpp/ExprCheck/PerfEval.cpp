#include "PerfEval.h"

#include <algorithm>
#include <cmath>

namespace rp::modules::exprcheck {

    // 形态价目（前端推测的指令形态，IR 级相对计数；全部权重收在一处便于调优）：
    // 扫描读：逐字节 load+cmp 上界 = 2/字节；拷贝构造：整字拷贝 + 填充 + 固定开销；
    // 静态内存：1B 按 4 条一次性指令计（常驻成本高于一次性指令）。
    namespace {
        constexpr double kMemByteCost = 4.0;
        constexpr double kCallFixedCost = 4.0;
    }

    double PerfEvaluator::loopWeight(int depth) {
        // 无运行画像：循环层数作量级估计（每层约 ×16，封顶 3 层）。
        const int d = std::clamp(depth, 0, 3);
        double w = 1.0;
        for (int i = 0; i < d; ++i) w *= 16.0;
        return w;
    }

    double PerfEvaluator::scanCost(long long maxLen) {
        return maxLen > 0 ? 2.0 * (double)maxLen : 0.0;
    }

    double PerfEvaluator::copyCost(long long maxLen) {
        if (maxLen < 0) return 0.0;
        const double words = std::ceil((double)(maxLen + 1) / 8.0);
        return kCallFixedCost + 2.0 * words;
    }

    PerfDecision PerfEvaluator::decideParam(const PerfParamFacts& f) const {
        PerfDecision d;
        d.maxLen = f.argMaxLen;
        const double freq = loopWeight(f.loopDepth) * (double)std::max(1, f.callSites);
        const double scan = scanCost(f.argMaxLen) * (double)std::max(0, f.scanReads) * freq;
        // 借终止符格：无拷贝；调用方格若尚未带 \0 槽则多 1B（各调用点格独立，
        // callerTerminated 为合取事实：已带槽才记 0，未带槽按 1B 上界计）。
        const double borrowMem = f.callerTerminated ? 0.0 : 1.0;
        d.borrowCost = scan + kMemByteCost * borrowMem;
        // 物化自有格：入口逐调用拷贝+补零，参数格宽 max+1 常驻一帧。
        const double matMem = f.argMaxLen >= 0 ? (double)(f.argMaxLen + 1) : 0.0;
        d.materializedCost = copyCost(f.argMaxLen) * (double)std::max(1, f.callSites) + scan +
                             kMemByteCost * matMem;
        if (f.written || f.demanding || f.argMaxLen < 0 || f.callSites == 0) {
            // 写参/逃逸读点不能借（借指针会改调用方格或读不到唯一长度）；
            // 最大长度不可知则两种形态都定不了宽。
            d.kind = f.argMaxLen >= 0 ? ReprKind::Materialized : ReprKind::Infeasible;
            return d;
        }
        d.kind = d.borrowCost <= d.materializedCost ? ReprKind::BorrowTerminated
                                                    : ReprKind::Materialized;
        return d;
    }

}  // namespace rp::modules::exprcheck
