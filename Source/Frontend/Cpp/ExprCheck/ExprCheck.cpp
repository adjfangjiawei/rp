// 表达式层静态检查（第 1、2、4、6 篇）：类型集推断与使用点逐成员对校验。
// 变量的类型集随流跟踪（赋值坍缩、分支汇合叠加、type(a)== 守卫收窄）；
// 函数参数类型由全部调用点实参并集迭代求得（无标注参数的必然结果，见第 4 篇）。
// 未知类型（空集）全程宽容：放行使用点，留待运行期标签分派；
// 已知成员有一不通过即编译期报错（有一成员不通过就报错，第 2 篇）。
#include "ModuleInternal.h"
#include "ExprCheckInternal.h"
#include "ExprCheckCtx.h"
#include "FuncAddrAnalyzer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <map>
#include <unordered_set>


namespace rp::modules {

    using namespace exprcheck;

    void System::checkExpressions() {
        bool anyExpr = false;
        for (const auto& path : filePaths_)
            if (resolvedFiles.at(path).parsed.hasExprLayer()) anyExpr = true;
        if (!anyExpr) return;
        // RP_TIMING=1: 本检查分段计时（pre/roots/rounds/warn），热点分析用
        static const bool timing = std::getenv("RP_TIMING") != nullptr;
        using clk = std::chrono::steady_clock;
        const auto tP0 = clk::now();
        auto tP1 = tP0, tP2 = tP0, tP3 = tP0;

        ExprCheckCtx ectx(filePaths_, resolvedFiles);
        ectx.refineCallTargets();
        {   // 函数值槽位分析（专用分析器）：决定跳转地址存与不存并改写经槽位调用
            FuncAddrAnalyzer funcAddrAnalyzer(ectx);
            funcAddrAnalyzer.analyze();
        }
        ectx.checkRecursionForm();

        tP1 = clk::now();
        const ExprCheckCtx::RootEvents rootEvents = ectx.buildRootEvents();
        ectx.collectHeapKeys();
        tP2 = clk::now();
        ectx.runCheckIterations(rootEvents);
        if (ectx.pendingLenErr) throw *ectx.pendingLenErr;
        ectx.applyDeadWrites();  // 死写消除（先于 tag 决策：死写不入来源集与计价）
        ectx.applyTaggedDecisions();  // 格级表示决策（PerfEval 计价后回填 taggedAlts，后端只执行）

        tP3 = clk::now();
        ectx.scanUnsafeWarnings();
        if (timing)
            std::cerr << "计时 exprcheck: pre=" << msOf(tP0, tP1) << "ms roots=" << msOf(tP1, tP2)
                      << "ms rounds=" << msOf(tP2, tP3) << "ms warn="
                      << msOf(tP3, clk::now()) << "ms iters=" << ectx.iterRounds << "\n";
    }

}  // namespace rp::modules
