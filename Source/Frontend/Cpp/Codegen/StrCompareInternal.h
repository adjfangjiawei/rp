#pragma once

// StrCompare 文件级助手（原 StrCompare.cpp 匿名命名空间）：表达式树名字查询，
// 已知文本解析组与比较发射组共用（单 TU 定义改为 inline 头内定义，语义不变）。
#include <string>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        constexpr size_t kKnownTextCap = 1u << 20;  // 可决定内容物化上限（防编译期爆炸）

        // 表达式子树是否含对 name 的简单名读（取址逃逸判定用）
            inline bool containsName(const ParsedFile* pf, int idx, const std::string& name, int depth) {
            if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name) return true;
            if (containsName(pf, e.a, name, depth + 1) || containsName(pf, e.b, name, depth + 1)) return true;
            for (const int ai : e.args)
                if (containsName(pf, ai, name, depth + 1)) return true;
            return false;
        }

        // 写目标的基名：沿 Index/DotIndex 的基链下探（s[0]=… 这类就地改写也算写 s）
            inline std::string baseNameOf(const ParsedFile* pf, int idx, int depth) {
            if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return {};
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name)
                return e.parts.size() == 1 ? e.parts[0] : std::string();
            if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex)
                return baseNameOf(pf, e.a, depth + 1);
            return {};
        }
        // 子树是否含以 name 为根的 ↑/↑链（作实参时可能经形参写回，保守判写）
            inline bool containsArrowOn(const ParsedFile* pf, int idx, const std::string& name, int depth) {
            if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
            if (e.kind == ExprKind::ArrowChain && !e.args.empty() && baseNameOf(pf, e.args[0], 0) == name) return true;
            if (containsArrowOn(pf, e.a, name, depth + 1) || containsArrowOn(pf, e.b, name, depth + 1)) return true;
            for (const int ai : e.args)
                if (containsArrowOn(pf, ai, name, depth + 1)) return true;
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
