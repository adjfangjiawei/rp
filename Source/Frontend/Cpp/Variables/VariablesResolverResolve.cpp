#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

// VarResolver 方法定义：名字解析行走（resolveReadSingle/resolveWriteSingle/resolveArrowLeft 与 bindExpr/bindTarget；类声明在 VariablesResolver.h；自 VariablesResolverBind.cpp 拆出）。

namespace rp::modules {
    namespace variables {

        void VarResolver::resolveReadSingle(const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (!ctx.topLevel && ctx.funcIdx >= 0 && findEnclosingLocal) {
                VarBinding ek; int es = -1, eo = -1;
                const ParsedFile& pfX = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).parsed;
                if (ctx.funcIdx < (int)pfX.functions.size() &&
                    findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                    bindEnclosingHit(name, e, ctx, ek, es, eo);
                    return;
                }
            }
            // 顶层读未见名：本块/真全局无变量格、但同作用域有同名函数 → 只作函数绑定（检查期报「函数不能作值」），不建块变量
            if (ctx.topLevel && ctx.varExistsHere && !ctx.varExistsHere(name)) {
                const std::string scope = scopeKeyOf(ctx.fid, ctx.seg);
                const auto fm = sys_.scopeFuncMember(scope, name, false);
                if (fm.first >= 0) {
                    e.bindFuncOnly = true;
                    e.funcRefFile = fm.first;
                    e.funcRefFunc = fm.second;
                    return;
                }
            }
            CellRef ref;
            int rec = -1;
            bool mod = false;
            if (ctx.outer && ctx.outer(name, e.location, ref, rec, mod)) {
                e.bindKind = ref.kind;
                e.bindScope = ref.scope;
                e.bindFile = ref.fileId;
                e.bindBlock = ref.block;
                e.bindCellName = ref.cellName;
                e.bindRec = rec;
                e.bindModule = mod;
                if (!ctx.topLevel && ctx.state && ctx.snap)
                    (*ctx.state)[name] = {ref.kind, rec, ref, -1, -1, mod};   // 先读后写：外层名记入状态
                return;
            }
            if (ctx.topLevel) return;   // 顶层 outer 必成（topLookup 建块变量）
            // 函数内读未见名：只有同名函数时标 funcOnly（检查期报「函数不能作值」），否则隐式局部
            if (ctx.snap) {
                const auto fm = sys_.scopeFuncMember(ctx.snap->scope, name, false);
                if (fm.first >= 0) {
                    e.bindFuncOnly = true;
                    e.funcRefFile = fm.first;
                    e.funcRefFunc = fm.second;
                    return;
                }
            }
            if (ctx.funcIdx >= 0) {
                const ParsedFile& pfN = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).parsed;
                const auto nm2 = nestedFuncMember(pfN, ctx.fid, ctx.funcIdx, name);
                if (nm2.first >= 0) {
                    e.bindFuncOnly = true;
                    e.funcRefFile = nm2.first;
                    e.funcRefFunc = nm2.second;
                    return;
                }
            }
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {VarBinding::Local, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = VarBinding::Local;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        }

        void VarResolver::resolveWriteSingle(const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (ctx.topLevel) {
                CellRef ref;
                int rec = -1;
                bool mod = false;
                if (ctx.outer && ctx.outer(name, e.location, ref, rec, mod)) {
                    e.bindKind = ref.kind;
                    e.bindScope = ref.scope;
                    e.bindFile = ref.fileId;
                    e.bindBlock = ref.block;
                    e.bindCellName = ref.cellName;
                    e.bindRec = rec;
                    e.bindModule = mod;
                }
                return;
            }
            // 函数内先写未读：enclosing 函数的同名局部/参数按捕获绑外层槽（04 篇 4.3）；
            // 其余（外层块格可见也不绑）按 mode 新建本层局部（第 17 篇判据同 Assign 形态）
            if (ctx.funcIdx >= 0 && findEnclosingLocal) {
                VarBinding ek; int es = -1, eo = -1;
                const ParsedFile& pfX = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).parsed;
                if (ctx.funcIdx < (int)pfX.functions.size() &&
                    findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                    bindEnclosingHit(name, e, ctx, ek, es, eo);
                    return;
                }
            }
            const VarBinding kind = ctx.mode == 1 ? VarBinding::LoopLocal
                                    : ctx.mode == 2 ? VarBinding::InitLocal : VarBinding::Local;
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {kind, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = kind;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        }

        // 箭头左目标（s↑/s↓ 的左名）按写解析：已有状态（先读/extern/先声明/形参）照状态（外层名记入状态
        // 后写回随状态走）；外层块变量仅 global 标记或 ↑ 导出（定义点快照内）时直绑外层；其余在函数内
        // 新建隐式局部（如 s=0 在外层、inc 里只有 s↑ 时 inc 的 s 是本次调用的局部，04 篇 4.1）。
        void VarResolver::resolveArrowLeft(const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (ctx.snap) {
                const VisRef vis = visibleBinding(*ctx.snap, name, true);
                if (vis.ref.kind != VarBinding::Unresolved) {
                    e.bindKind = vis.ref.kind;
                    e.bindScope = vis.ref.scope;
                    e.bindFile = vis.ref.fileId;
                    e.bindBlock = vis.ref.block;
                    e.bindCellName = vis.ref.cellName;
                    e.bindRec = vis.rec;
                    if (ctx.state) (*ctx.state)[name] = {vis.ref.kind, vis.rec, vis.ref, -1, -1, false};
                    return;
                }
                // enclosing 函数同名局部/参数捕获（箭头穿透直达外层槽，04 篇 4.3）
                if (ctx.funcIdx >= 0 && findEnclosingLocal) {
                    VarBinding ek; int es = -1, eo = -1;
                    const ParsedFile& pfX = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).parsed;
                    if (ctx.funcIdx < (int)pfX.functions.size() &&
                        findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                        bindEnclosingHit(name, e, ctx, ek, es, eo);
                        return;
                    }
                }
                // 纯 import M 不建 VarStmt、快照里看不见：回退 Resolve 绑定表（如读路径 outer 的模块回退）
                const Binding* bnd = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).bindings.find({ctx.seg, name});
                if (bnd != nullptr && !bnd->isFunction) {
                    const CellRef ref{VarBinding::BlockGlobal, ctx.fid, ctx.blockId, scopeKeyOf(ctx.fid, ctx.seg), name};
                    e.bindKind = ref.kind;
                    e.bindScope = ref.scope;
                    e.bindFile = ref.fileId;
                    e.bindBlock = ref.block;
                    e.bindCellName = ref.cellName;
                    e.bindModule = true;
                    if (ctx.state) (*ctx.state)[name] = {ref.kind, -1, ref, -1, -1, true};
                    return;
                }
                {
                    const auto fm = sys_.scopeFuncMember(ctx.snap->scope, name, false);
                    if (fm.first >= 0) {
                        e.bindFuncOnly = true;
                        e.funcRefFile = fm.first;
                        e.funcRefFunc = fm.second;
                        return;
                    }
                    if (ctx.funcIdx >= 0) {
                        const ParsedFile& pfN = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).parsed;
                        const auto nm2 = nestedFuncMember(pfN, ctx.fid, ctx.funcIdx, name);
                        if (nm2.first >= 0) {
                            e.bindFuncOnly = true;
                            e.funcRefFile = nm2.first;
                            e.funcRefFunc = nm2.second;
                            return;
                        }
                    }
                }
            }
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {VarBinding::Local, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = VarBinding::Local;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        }

        void VarResolver::bindExpr(ParsedFile& pf, int idx, BindCtx& ctx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    break;
                case ExprKind::Name:
                    if (e.parts.size() != 1)
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, e.parts});
                    else
                        resolveReadSingle(e.parts[0], e, ctx);
                    break;
                case ExprKind::DotIndex: {
                    bindExpr(pf, e.a, ctx);
                    int root = e.a;
                    while (root >= 0 && root < (int)pf.exprs.size() && pf.exprs[(size_t)root].kind == ExprKind::DotIndex)
                        root = pf.exprs[(size_t)root].a;
                    if (root >= 0 && root < (int)pf.exprs.size() && pf.exprs[(size_t)root].bindModule) {
                        std::vector<std::string> parts;
                        if (flattenDotted(pf, idx, parts))
                            deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, std::move(parts)});
                    }
                    break;
                }
                case ExprKind::Index:
                    bindExpr(pf, e.a, ctx);
                    bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Unary:
                    bindExpr(pf, e.a, ctx);
                    break;
                case ExprKind::Binary:
                    bindExpr(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Compare:
                case ExprKind::ArrowChain:
                case ExprKind::Tuple:
                    for (const int ai : e.args) bindExpr(pf, ai, ctx);
                    break;
                case ExprKind::ArrowSeg: {
                    bool leftDone = false;
                    if (!ctx.topLevel && e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        Expr& le = pf.exprs[(size_t)e.a];
                        if (le.kind == ExprKind::Name && le.parts.size() == 1) {
                            resolveArrowLeft(le.parts[0], le, ctx);
                            leftDone = true;
                        }
                    }
                    if (!leftDone && e.a >= 0) bindExpr(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
                }
                case ExprKind::Call:
                    for (const int ai : e.args) bindExpr(pf, ai, ctx);
                    break;
                case ExprKind::Assign:
                    bindTarget(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
            }
        }

        void VarResolver::bindTarget(ParsedFile& pf, int idx, BindCtx& ctx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Name:
                    if (e.parts.size() != 1)
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, e.parts});
                    else
                        resolveWriteSingle(e.parts[0], e, ctx);
                    break;
                case ExprKind::DotIndex: {
                    std::vector<std::string> parts;
                    if (flattenDotted(pf, idx, parts))
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, std::move(parts)});
                    else
                        bindExpr(pf, idx, ctx);
                    break;
                }
                case ExprKind::Index:
                    bindExpr(pf, e.a, ctx);
                    bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Tuple:
                    for (const int ai : e.args) bindTarget(pf, ai, ctx);
                    break;
                default:
                    bindExpr(pf, idx, ctx);
                    break;
            }
        }

    }  // namespace variables
}  // namespace rp::modules
