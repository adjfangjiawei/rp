#pragma once

// 发射器 Emitter 的门面声明（原与发射器定义同处 Codegen.cpp）。
// 上帝结构体已按面拆分：值类型在 CodegenTypes.h，状态字段分置 EmitterCore（核心/装配）、
// EmitterOut（输出游标）、EmitterKinds（kinds/存储）、EmitterCall（内联/TCO）四基底；
// Emitter 继承四面，只保留 IR 行发射基础件（line/block/br/brIf）、类型名静态助手与崩溃桩静态件。
// 其余方法按职责成卫星类（各持 Emitter&、状态经 em_ 访问，外部调用点以临时对象形式调用）：
// KindsEmitter（静态种类/常量准入）、KindsScanEmitter（kinds 扫描管线）、StoreEmitter（格读写）、
// ValueEmitter（值发射）、CallEmitter（调用）、StmtEmitter（语句）、PrintEmitter（打印）、
// LiteralEmitter（字面量池/资格）、OutEmitter（输出送货）。模块装配 moduleIr 在 Codegen.cpp。

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <map>
#include <set>
#include <stdexcept>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"
#include "CodegenUtil.h"
#include "FlatPiecesState.h"
#include "LiteralSourceState.h"
#include "CodegenTypes.h"
#include "EmitterCore.h"
#include "EmitterOut.h"
#include "EmitterKinds.h"
#include "EmitterCall.h"

namespace rp::cli {
    namespace detail {

        // ---------- 表达式层发射器（第 2/4/6 篇） ----------
        // 值按静态可能性集以原生/最小判别形态传递；函数签名：↓ 参数按签名定形、↑ 参数 ptr（调用方变量格地址，写回直达）。
        using namespace rp::modules;

        using rp::modules::TInfo;
        using rp::modules::TKind;
        using rp::modules::normalizeTypeName;
        using rp::modules::parseTypeName;

        class ScanState;
        class KnownState;

        struct Emitter : EmitterCore, EmitterOut, EmitterKinds, EmitterCall {
            // 值类型别名（实体在 CodegenTypes.h；保持 Emitter::TVal 等原拼写）
            using ConstCellVal = ::rp::cli::detail::ConstCellVal;
            using ConstCellScan = ::rp::cli::detail::ConstCellScan;
            using TupleShape = ::rp::cli::detail::TupleShape;
            using CellInfo = ::rp::cli::detail::CellInfo;
            using Acc = ::rp::cli::detail::Acc;
            using Edge = ::rp::cli::detail::Edge;
            using FnSig = ::rp::cli::detail::FnSig;
            using CaptureInfo = ::rp::cli::detail::CaptureInfo;
            using RepPlan = ::rp::cli::detail::RepPlan;
            using TVal = ::rp::cli::detail::TVal;
            using RegTagOption = ::rp::cli::detail::RegTagOption;
            using InlineFrame = ::rp::cli::detail::InlineFrame;
            using AuxIndex = ::rp::cli::detail::AuxIndex;
            using CellFacts = ::rp::cli::detail::CellFacts;
            using FusionItem = ::rp::cli::detail::FusionItem;
            using FusionMirror = ::rp::cli::detail::FusionMirror;
            using FusionAct = ::rp::cli::detail::FusionAct;
            using FusionMirrorMap = ::rp::cli::detail::FusionMirrorMap;
            // 符号化游标（直线段区间追踪）：动态长度送货后静态精确跟踪失效，改持 SSA 游标 + 绝对区间 [lo,hi]；
            // 区间证明容纳时后续送货免 load/容量判定/写回（脏标记延迟落全局），任何逃逸（调用/刷出/块/分支）先写回。
            // 性能纪律（全局）：准入只许因真实失效来源拒绝（条件写/索引写/别名绑/跨文件/函数内读写）；
            // 确定上下文的箭头写与赋值同等准入，禁止再无条件污染——↑/↓ 计数形态是直传域的第一公民，不是例外。


            // 内层函数捕获（04 篇 4.3）：静态判定的最小捕获集，签名尾部以 ptr 参数传入
            // 表达式值：静态单类型时为原生 LLVM 值（无 tag）。
            // aux：string 所有权（0=字面量/共享 1=堆引用计数 2=变量自有存储 3=参数借入）/ bytes own
            // （0=借入 1=堆自有）；未知 -1。%rp.Str 只存指针（第 8 篇）：长度不入格， 非 * 开头变量永远不能持有堆存储。
            // 由 lenVal 携带（常量文本 = 编译期已知长度，SSA = 动态值字段5），ExprCheck 注解兜底。
            void line(const std::string& s);
            void block(const std::string& name);
            void br(const std::string& target);
            void brIf(const std::string& cond, const std::string& t, const std::string& f);

            // ---- 原生值辅助（静态单类型：只有值本身）----
            static std::string llvmTyForType(const std::string& name, const TupleShape& shape);
            static TupleShape shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok);
            // 已删除的通用值发射点：到达即编译器内部错误，立即崩溃（极严重：原路径把值塞进已删通用盒）
            template<typename T = void> [[noreturn]] static T dynGone(const char* what) {
                std::fprintf(stderr, "internal error: deleted generic-value path reached: %s\n", what);
                std::abort();
            }
            // 尾槽探针：任何给用户字符串预留尾随 \0 槽的落点到达即崩溃并报站点名；逐个放行某落点时删对应 termGone 调用
            [[noreturn]] static void termGone(const char* what) {
                std::fprintf(stderr, "internal error: string terminator slot requested: %s\n", what);
                std::abort();
            }
            // 堆分配探针：任何发射堆分配(malloc)的落点到达即崩溃并报站点名；修复/放行某落点时删对应 heapGone 调用 非 * 开头变量永远不能持有堆存储。
            [[noreturn]] static void heapGone(const char* what) {
                std::fprintf(stderr, "internal error: heap allocation emission requested: %s\n", what);
                std::abort();
            }
            // 栈上字符串长度严格 O(0)、必须编译期可判定：不可决定即正式编译错误（main 打印并返回 1，非崩溃桩）
            [[noreturn]] static std::string lenUndecidable() {
                throw std::runtime_error("字符串长度编译期不可决定");
            }
            // 字符串长度严格 O(0)：内联格/并集格读点只取编译期长度事实（cellLen/cellStrLen，KindsEmitter 登记），
            // 无事实即 lenUndecidable 正式编译错误；运行期扫 \0 定长路径已彻底删除。
            // TCO（尾位置自递归转回边循环）：tcoLabel 非空当且仅当当前函数已在 beginFunc 备回边头（纯标量原生 ABI）；
            // stmtTailCtx/tailCallRootExpr 由 StmtEmitter::emitStmtRange 逐句设置并在嵌套区间存恢复，调用点门见 emitCallT（CodegenCallEmit.cpp）。
            // 静态类型集只活在静态分析里（KindsEmitter::computeKinds 汇总赋值/读取来源并集定格形态），不进运行时。
            // ---- 字面量常量文本 ----
            static const char* noneVal() { return "zeroinitializer"; }
            // ---- 卫星类索引（声明在各卫星头，定义在对应 Codegen*.cpp）----
            // KindsEmitter.h：computeKinds 与常量准入/已知内容扫描；KindsScanEmitter.h：kinds 扫描管线；
            // StoreEmitter.h：loadTyped/storeTyped/storeTo 格读写；ValueEmitter.h：emitValueT 家族与值构造；
            // CallEmitter.h：emitCallT 四路调用与内联/TCO；StmtEmitter.h：emitStmt 分派与变量语句存储链；
            // PrintEmitter.h：emitPrint 全形态与融合送货；LiteralEmitter.h：字面量池与来源资格；
            // OutEmitter.h：emitOut* 光标送货与合并器落位。
            // 字面量字符串折叠上限：超限回退运行时路径（不改变语义）；防编译期爆炸。
            static constexpr size_t kFoldStrMax = 1u << 20;
            // （原 emitter 方法分面说明已随各卫星类迁入对应头文件；dynGone/termGone/heapGone 崩溃桩
            //  与 lenUndecidable 为全发射器共用静态件，保留门面。）
        };
    }  // namespace detail
}  // namespace rp::cli
