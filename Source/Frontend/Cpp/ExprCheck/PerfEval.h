#pragma once
// 前端性能评估（第 4/8 篇参数表示决策）：不看后端 IR 与目标机，
// 只根据前端事实推测最终指令形态（扫描读/拷贝构造/补零/按索引存取），
// 按形态代价在「借终止符缓冲」与「物化自有格」之间择优。
// 评估器只吃纯数据事实（ExprCheckCtx 收集后传入），不依赖 AST/Codegen，
// 权重与形态价目全部收在本文件对 .cpp 一处，后续调优只动这里。

#include <string>

namespace rp::modules::exprcheck {

    // 参数表示形态（前端决策，后端只执行）：
    // BorrowTerminated：只读参数借调用方带 \0 格，读点按终止符扫描；
    // Materialized：参数须物化自有格（写参/逃逸读点时的语义形态）；
    // Infeasible：最大长度不可知或无调用点，前端事实不足以定宽。
    enum class ReprKind { BorrowTerminated, Materialized, Infeasible };

    // 单个输入参数的前端事实（由 ExprCheckCtx 收集）：
    // written：体内有对该参数的赋值/箭头写回/下标写/delete/bind/解构；
    // demanding：体内有 len、索引读、再传参、存入变量、返回、箭头重复等
    //   需要唯一长度或值逃逸的读点（当前满足 BorrowTerminated 资格的仅打印类读点）；
    // argMaxLen：全部调用点实参的最大已知长度（任一不可知为 -1）；
    // callerTerminated：实参格是否已因其他读点带 \0 槽（借用时省 1B）。
    struct PerfParamFacts {
        bool written = false;
        bool demanding = false;
        bool anyRead = false;
        int scanReads = 0;
        long long argMaxLen = -1;
        int callSites = 0;
        int loopDepth = 0;
        bool callerTerminated = false;
    };

    struct PerfDecision {
        ReprKind kind = ReprKind::Infeasible;
        double borrowCost = 1e18;
        double materializedCost = 1e18;
        long long maxLen = -1;
    };

    class PerfEvaluator {
    public:
        PerfDecision decideParam(const PerfParamFacts& f) const;
        bool canBorrow(const PerfParamFacts& f) const {
            return decideParam(f).kind == ReprKind::BorrowTerminated;
        }

    private:
        static double loopWeight(int depth);
        static double scanCost(long long maxLen);
        static double copyCost(long long maxLen);
    };

}  // namespace rp::modules::exprcheck
