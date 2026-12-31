#pragma once
// 前端性能评估（第 4/8 篇参数表示决策）：不看后端 IR 与目标机，
// 只根据前端事实推测最终指令形态（扫描读/拷贝构造/补零/按索引存取），
// 按形态代价在「借终止符缓冲」与「物化自有格」之间择优。
// 评估器只吃纯数据事实（ExprCheckCtx 收集后传入），不依赖 AST/Codegen，
// 权重与形态价目全部收在本文件对 .cpp 一处，后续调优只动这里。

#include <string>
#include <vector>

namespace rp::modules::exprcheck {

    // 表示形态（前端决策，后端只执行；逐格/逐参按形态代价择优，非固定选择）：
    // Tagged：值是若干已知字面量格的来源选择，只存 tag（1B），读点按 tag 选指针+长度；
    // BorrowTerminated：只读参数借调用方带 \0 格，读点按终止符扫描；
    // Materialized：须物化自有格（写参/逃逸读点或代价更优时的语义形态）；
    // Infeasible：最大长度不可知或无调用点，前端事实不足以定宽。
    enum class ReprKind { Tagged, BorrowTerminated, Materialized, Infeasible };

    // 单个输入参数的前端事实（由 ExprCheckCtx 收集）：
    // written：体内有对该参数的赋值/箭头写回/下标写/delete/bind/解构；
    // demanding：体内有 len、再传参、存入变量、返回、箭头重复等
    //   需要唯一长度或值逃逸的读点（打印类读点与索引读可借：索引按扫描长度运行期取数）；
    // argMaxLen：全部调用点实参的最大已知长度（任一不可知为 -1）；
    // callerTerminated：实参格是否已因其他读点带 \0 槽（借用时省 1B）。
    struct PerfParamFacts {
        bool written = false;
        bool deadOnEntry = false;  // 任何读之前已被无条件覆盖：入口实参值不被读，长度无关
        bool demanding = false;
        bool anyRead = false;
        int scanReads = 0;
        long long argMaxLen = -1;
        long long argIntMax = -1;             // 全部调用点实参的整数上界（maxKnownIntOfExpr 非负口径；任一调用点不可知则 -1）：
                                              // 重复计数 `"a"↑n` 与 `str(n)` 位数上界由此定（多调用点取最大值，与字符串参数同理）
        long long argIntMaxPart = -1;         // 已知调用点上界的最大值（部分值）：跨轮不动点的迭代候选（driver 维护，见 ExprCheckCtx）
        bool argIntAllKnown = false;          // 存活调用点是否全部已知（callSites>0 且无不可知调用点）
        int callSites = 0;
        int loopDepth = 0;
        bool callerTerminated = false;
        bool argTaggedAll = false;              // 全部实参为同一组字面量来源（可走 Tagged）
        std::vector<std::string> tagAlts;       // Tagged 候选字面量（按 tag 下标）
    };

    // 单个字符串格的前端事实（格级决策）：全部赋值是否为已知字面量、读写次数。
    struct PerfCellFacts {
        std::vector<std::string> tagAlts;  // 合格的字面量来源集（空 = 不合格）
        int reads = 0;
        int writes = 0;
        int loopDepth = 0;       // 读点最大循环嵌套深度（0 = 不在循环）
        int writeLoopDepth = 0;  // 写点最大循环嵌套深度
    };

    struct PerfDecision {
        ReprKind kind = ReprKind::Infeasible;
        bool deadOnEntry = false;
        double borrowCost = 1e18;
        double materializedCost = 1e18;
        double taggedCost = 1e18;
        long long maxLen = -1;
        std::vector<std::string> tagAlts;
    };

    class PerfEvaluator {
    public:
        PerfDecision decideParam(const PerfParamFacts& f) const;
        PerfDecision decideCell(const PerfCellFacts& f) const;
        bool canBorrow(const PerfParamFacts& f) const {
            const ReprKind k = decideParam(f).kind;
            return k == ReprKind::BorrowTerminated || k == ReprKind::Tagged;
        }

    private:
        static double loopWeight(int depth);
        static double scanCost(long long maxLen);
        static double copyCost(long long maxLen);
    };

}  // namespace rp::modules::exprcheck
