#pragma once
// 表达式检查共享类型与助手（原 ExprCheck.cpp 匿名命名空间与模块层自由助手）。
// 类型集与对校验在 ExprCheckTypeSet.h，环境/事实在 ExprCheckEnv.h，字面量与已知
// 序列在 ExprCheckLiteral.h；本头只剩栈绑定判定、签名匹配与 requireBool。
#include "ModuleInternal.h"
#include "ExprCheckTypeSet.h"
#include "ExprCheckEnv.h"
#include "ExprCheckLiteral.h"

#include <algorithm>
#include <optional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>

namespace rp::modules {
    namespace exprcheck {

        // 单名变量是否栈上绑定（第 8 篇栈纪律）：局部/参数/循环与初始化局部、块变量单元。
        // 模块真全局/专有全局单元与导入别名（bindRec>=0，落源全局格）不算栈上。
        inline bool isStackNameVar(const Expr& e) {
            if (e.kind != ExprKind::Name || e.parts.size() != 1 || e.bindModule || e.bindFuncOnly || e.bindRec >= 0)
                return false;
            switch (e.bindKind) {
                case VarBinding::Local: case VarBinding::Param: case VarBinding::LoopLocal:
                case VarBinding::InitLocal: case VarBinding::BlockGlobal:
                case VarBinding::LiteralGlobal: return true;  // 字面量池格同为静态存储，变长操作同禁
                default: return false;
            }
        }

        // 变量在某位置之后是否还有使用（同格引用/用户调用/同名变量记录/delete/bind）：
        // 变长箭头写回若目标此后不再被使用则不可观察，不算违规（第 8 篇死后变长放行）。
        inline bool nameUsedAfterLoc(const ParsedFile& pf, const Expr& self, const Location& afterLoc) {
            if (self.parts.empty()) return true;
            const std::string& nm = self.parts[0];
            const auto after = [&](const Location& l) {
                return l.line > afterLoc.line || (l.line == afterLoc.line && l.col > afterLoc.col);
            };
            const auto sameVar = [&](const Expr& x) -> bool {
                if ((x.kind != ExprKind::Name && x.kind != ExprKind::DotIndex) || x.parts.empty() || x.parts[0] != nm)
                    return false;
                if (x.bindKind != self.bindKind) return false;
                switch (x.bindKind) {
                    case VarBinding::LiteralGlobal: case VarBinding::BlockGlobal:
                    case VarBinding::TrueGlobal: case VarBinding::PrivateGlobal:
                        return x.bindCellName == self.bindCellName && x.bindFile == self.bindFile;
                    default: {
                        const int xo = x.bindOwnerFunc >= 0 ? x.bindOwnerFunc : x.encFunc;
                        const int so = self.bindOwnerFunc >= 0 ? self.bindOwnerFunc : self.encFunc;
                        return x.bindParam == self.bindParam && xo == so;
                    }
                }
            };
            for (const Expr& x : pf.exprs) {
                if (!after(x.location)) continue;
                if (x.kind == ExprKind::Call && x.callSite >= 0) return true;
                if (sameVar(x)) return true;
            }
            const bool localSelf = self.bindKind == VarBinding::Local || self.bindKind == VarBinding::Param ||
                                   self.bindKind == VarBinding::LoopLocal || self.bindKind == VarBinding::InitLocal;
            const int selfOwner = self.bindOwnerFunc >= 0 ? self.bindOwnerFunc : self.encFunc;
            for (const VarStmt& w : pf.variables) {
                if (!after(w.location)) continue;
                const std::string wn = w.lhsParts.empty() ? w.name : w.lhsParts[0];
                if (wn != nm) continue;
                if (localSelf && w.enclosingFunc != selfOwner) continue;
                return true;
            }
            for (const Stmt& s : pf.stmts) {
                if (!after(s.location)) continue;
                if (s.kind == StmtKind::DeleteStmt && s.deleteName == nm) return true;
                if (s.kind == StmtKind::BindStmt && s.bindName == nm) return true;
            }
            return false;
        }




        inline bool matchSignature(const FunctionDecl& fn, const std::vector<std::string>& argNames,
                                       int argCount, std::vector<int>& mapping) {
            // 调用只写输入参数（第 4 篇）：位置与具名实参只填输入参数，输出参数由左边落格。
            mapping.assign((size_t)argCount, -1);
            std::vector<char> taken(fn.params.size(), 0);
            int posNext = 0;
            static const std::string emptyStr;
            for (int ai = 0; ai < argCount; ++ai) {
                const std::string& an = ai < (int)argNames.size() ? argNames[(size_t)ai] : emptyStr;
                if (!an.empty()) {
                    int found = -1;
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                        if (fn.params[(size_t)pi].name == an && !taken[(size_t)pi] && !fn.params[(size_t)pi].output) { found = pi; break; }
                    if (found < 0) return false;
                    mapping[(size_t)ai] = found;
                    taken[(size_t)found] = 1;
                } else {
                    while (posNext < (int)fn.params.size() && (taken[(size_t)posNext] || fn.params[(size_t)posNext].output)) ++posNext;
                    if (posNext >= (int)fn.params.size()) return false;
                    const int pi = posNext++;
                    mapping[(size_t)ai] = pi;
                    taken[(size_t)pi] = 1;
                }
            }
            for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                if (!taken[(size_t)pi] && !fn.params[(size_t)pi].output && !fn.params[(size_t)pi].hasDefault) return false;
            return true;
        }

        // 调用头是参数名（沿 encFunc 链）：参数遮蔽同名函数，该调用是经函数值槽位的调用
        // （FuncAddrAnalyzer 按绑定处理；此处只作 refine 阶段的不判定标记共用）。
        inline bool callHeadIsParamName(const ParsedFile& pf, const Expr& e) {
            if (e.parts.size() != 1) return false;
            const std::string& nm = e.parts[0];
            for (int anc = e.encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                for (const FuncParam& pm : pf.functions[(size_t)anc].params)
                    if (pm.name == nm) return true;
                anc = pf.functions[(size_t)anc].parentFunc;
            }
            return false;
        }

        // 调用头名宽松地可能是函数值槽位（参数链命中，或同文件有右值 Ref 形态的同名变量记录）：
        // refineCallTargets 据此把顶层无函数匹配的调用留待 FuncAddrAnalyzer 判定（函数解析已同口径放行）。
        inline bool callHeadMayBeFuncSlot(const ParsedFile& pf, const Expr& e) {
            if (callHeadIsParamName(pf, e)) return true;
            if (e.parts.size() != 1) return false;
            const std::string& nm = e.parts[0];
            const auto inChain = [&](int anc) {
                for (int a = e.encFunc; a >= 0 && a < (int)pf.functions.size(); a = pf.functions[(size_t)a].parentFunc)
                    if (a == anc) return true;
                return false;
            };
            for (const VarStmt& vs : pf.variables) {
                if (vs.lhsParts.size() != 1 || vs.name != nm || vs.valueKind != VarValueKind::Ref) continue;
                if (vs.enclosingFunc < 0) {
                    if (vs.segment == e.seg) return true;
                } else if (inChain(vs.enclosingFunc)) {
                    return true;
                }
            }
            return false;
        }

        inline void failPair(PairFail f, const Expr* L, const Expr* R, const std::string& ta, const std::string& tb,
                                 size_t laSize, size_t rbSize, const Location& loc) {
            switch (f) {
                case PairFail::BoolArith: throw Error(loc, "布尔不能参与算术");
                case PairFail::BoolOrder: throw Error(loc, "布尔不能比大小");
                case PairFail::NoneOrder: throw Error(loc, "none 不能比大小");
                case PairFail::Logical: throw Error(loc, "逻辑运算两侧必须是布尔值");
                case PairFail::StringDown: throw Error(loc, "字符串没有 ↓ 运算");
                case PairFail::ShiftCount: throw Error(loc, "位数必须是非负整数");
                case PairFail::Generic:
                case PairFail::None: break;
            }
            const auto nameOf = [](const Expr* e) -> std::string {
                return (e && e->kind == ExprKind::Name && e->parts.size() == 1) ? e->parts[0] : std::string{};
            };
            const std::string ln = nameOf(L), rn = nameOf(R);
            if (!ln.empty() && laSize > 1) throw Error(loc, ln + " 可能是 " + ta);
            if (!rn.empty() && rbSize > 1) throw Error(loc, rn + " 可能是 " + tb);
            throw Error(loc, "类型不同");
        }

        inline std::string nameOf(const Expr* e) {
                return (e && e->kind == ExprKind::Name && e->parts.size() == 1) ? e->parts[0] : std::string{};
            }

        inline void requireBool(ParsedFile& pf, int condIdx, const TypeSet& s, const Location& loc) {
            for (const std::string& m : s)
                if (m != "bool") throw Error(loc, "条件必须是布尔值");
            if (s.empty() && condIdx >= 0 && condIdx < (int)pf.exprs.size() &&
                pf.exprs[(size_t)condIdx].kind == ExprKind::Name)
                throw Error(loc, "条件必须是布尔值");
        }

        inline int clsOf(int enc) {
            return enc < 0 ? -1 : enc; }


    }  // namespace exprcheck
}  // namespace rp::modules
