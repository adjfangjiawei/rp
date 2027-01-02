#pragma once

// FlatPieces 三个实现文件（Scan/Materialize/Print）共用的文件级常量。

#include <string>
#include <unordered_set>
#include <vector>

#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        constexpr long long kStackSliceMax = 64;              // 方案 A 短串物化阈值（总长字节）
        constexpr long long kKnownTextCapF = 1LL << 20;       // 与 StrCompare kKnownTextCap 同口径
        constexpr long long kStackMaterializeMaxF = 1LL << 20;  // 定长栈物化上限（与上同口径；超限拒绝跟踪）
        constexpr long long kArrowPrintCopiesMax = 256;       // print 根 ↑ 展开份数上限（超限回落旧路径）
        inline const char* kUpRun = "\xE2\x86\x91";          // ↑ 的 UTF-8

    
        // 跟随 Index/DotIndex 的 a 链找根 Name 是否为指定简单名
        inline bool rootNameIs(const ParsedFile* pf, int idx, const std::string& name) {
            if (!pf) return false;
            int guard = 0;
            while (idx >= 0 && idx < (int)pf->exprs.size() && guard++ < 64) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) {
                    idx = e.a;
                    continue;
                }
                return e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name;
            }
            return false;
        }
        // 树内是否含指定简单名 Name 节点
        inline bool treeContainsName(const ParsedFile* pf, int root, const std::string& name) {
            if (!pf || root < 0) return false;
            std::unordered_set<int> seen;
            std::vector<int> stack{root};
            while (!stack.empty()) {
                const int ei = stack.back();
                stack.pop_back();
                if (ei < 0 || ei >= (int)pf->exprs.size() || !seen.insert(ei).second) continue;
                const Expr& e = pf->exprs[(size_t)ei];
                if (e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name) return true;
                if (e.a >= 0) stack.push_back(e.a);
                if (e.b >= 0) stack.push_back(e.b);
                for (const int ai : e.args) stack.push_back(ai);
            }
            return false;
        }
        inline void walkTree(const ParsedFile* pf, int root, std::vector<int>& out) {
            if (!pf || root < 0) return;
            std::unordered_set<int> seen;
            std::vector<int> stack{root};
            while (!stack.empty()) {
                const int ei = stack.back();
                stack.pop_back();
                if (ei < 0 || ei >= (int)pf->exprs.size() || !seen.insert(ei).second) continue;
                out.push_back(ei);
                const Expr& e = pf->exprs[(size_t)ei];
                if (e.a >= 0) stack.push_back(e.a);
                if (e.b >= 0) stack.push_back(e.b);
                for (const int ai : e.args) stack.push_back(ai);
            }
        }

    }  // namespace detail
}  // namespace rp::cli
