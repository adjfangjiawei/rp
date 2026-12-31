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

    namespace {
        double avgLenOf(const std::vector<std::string>& alts) {
            if (alts.empty()) return 0.0;
            double s = 0.0;
            for (const std::string& a : alts) s += (double)a.size();
            return s / (double)alts.size();
        }
        // Tagged 读点形态：按 tag 逐来源 select 指针+长度 = 2*(n-1) 条（n=2 时 2 条）。
        double taggedReadCost(long long nAlts) {
            return nAlts >= 2 ? 2.0 * (double)(nAlts - 1) : 0.0;
        }
    }

    PerfDecision PerfEvaluator::decideParam(const PerfParamFacts& f) const {
        PerfDecision d;
        d.maxLen = f.argMaxLen;
        d.deadOnEntry = f.deadOnEntry;
        if (f.deadOnEntry) {
            // 入口值不被读：借/物化都无意义，按物化自有格路径走（覆盖赋值定宽），
            // 实参最大长度未知也不拦传参。
            d.kind = ReprKind::Materialized;
            return d;
        }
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
            // 最大长度不可知则各形态都定不了宽。
            d.kind = f.argMaxLen >= 0 ? ReprKind::Materialized : ReprKind::Infeasible;
            return d;
        }
        if (f.argTaggedAll && f.tagAlts.size() >= 2) {
            d.tagAlts = f.tagAlts;
            d.taggedCost = taggedReadCost((long long)f.tagAlts.size()) *
                           (double)std::max(0, f.scanReads) * freq;
            if (d.taggedCost <= d.borrowCost) {
                d.kind = ReprKind::Tagged;
                return d;
            }
        }
        d.kind = d.borrowCost <= d.materializedCost ? ReprKind::BorrowTerminated
                                                    : ReprKind::Materialized;
        return d;
    }

    PerfDecision PerfEvaluator::decideCell(const PerfCellFacts& f) const {
        PerfDecision d;
        if (f.tagAlts.size() < 2 || f.writes == 0) {
            d.kind = ReprKind::Materialized;
            return d;
        }
        d.tagAlts = f.tagAlts;
        long long mx = 0;
        for (const std::string& a : f.tagAlts) mx = std::max(mx, (long long)a.size());
        d.maxLen = mx;
        const double readFreq = loopWeight(f.loopDepth);
        const double writeFreq = loopWeight(f.writeLoopDepth);
        const long long nAlts = (long long)f.tagAlts.size();
        // Tagged：写 = 来源池指针比较链选 tag + 存 1B；读 = 载 tag + 逐来源 select 池指针与长度；
        // 不拷贝、不扫描。内存 1B。
        // 物化（内联字符串格）：全部写均为已知字面量，写 = 整宽立即直存；读 = 格指针 + 编译期长度（无扫描）。内存 max+1。
        // 读写频率分别计价：循环内读点每轮都付读形态价（tag 读在重循环里逐轮载入+select），
        // 写点按各自循环深度计价，不得混用同一频率。
        const double tagWriteUnit = 2.0 + 2.0 * (double)(nAlts - 1);
        const double tagReadUnit = 2.0 + 4.0 * (double)(nAlts - 1);
        d.taggedCost = writeFreq * (double)f.writes * tagWriteUnit +
                       readFreq * (double)f.reads * tagReadUnit + kMemByteCost * 1.0;
        // 物化写 = 整宽直存基底 2 + 按平均内容字节计 memcpy 价（大字面量循环写才合算走 Tagged 的 tag 写）
        d.materializedCost = writeFreq * (double)f.writes * (2.0 + avgLenOf(f.tagAlts) / 16.0) +
                             readFreq * (double)f.reads * 1.0 + kMemByteCost * (double)(mx + 1);
        d.kind = d.taggedCost <= d.materializedCost ? ReprKind::Tagged : ReprKind::Materialized;
        return d;
    }

}  // namespace rp::modules::exprcheck
