#pragma once

// Emitter 调用状态面：内联帧栈与资格缓存、TCO 回边循环的入口快照
// （tcoEntry* 全组由 emitStmtRange 逐句存/恢复，见 CodegenCallInline.cpp）。

#include <string>
#include <unordered_map>
#include <vector>

#include "CodegenTypes.h"
#include "FlatPiecesState.h"

namespace rp::cli {
    namespace detail {

        struct EmitterCall {
            std::vector<InlineFrame> inlineStack;
            std::unordered_map<long long, char> inlineEligCache;  // (fid<<32|fi) -> 内联资格（0/1）
            // TCO（尾位置自递归转回边循环）：tcoLabel 非空当且仅当当前函数已在 beginFunc 备回边头（纯标量原生 ABI）；
            // stmtTailCtx/tailCallRootExpr 由 emitStmtRange 逐句设置并在嵌套区间存恢复，调用点门见 emitCallT（CodegenCallEmit.cpp）
            std::string tcoLabel;
            std::vector<int> tcoZeroSlots;
            CellFacts tcoEntryFacts;
            FlatPiecesState tcoEntryFp;
            std::unordered_map<std::string, std::string> tcoEntryTag, tcoEntryPayload;
            std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> tcoEntryTuple;
            bool stmtTailCtx = false;
            int tailCallRootExpr = -1;

            bool inlineFuncConstOf(const Expr& e, std::pair<int, int>& out) const;
            bool inlineParamOf(const Expr& e, TVal& out) const;
        };

    }  // namespace detail
}  // namespace rp::cli
