#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace rp::modules {
    namespace variables {


        void VarResolver::resolveFuncBody(int fid, int fi, const FuncSnap& snap) {
                ParsedFile& pf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                NameStateMap state;
                int nextSlot = (int)fn.params.size();
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    state[fn.params[(size_t)pi].name] = {VarBinding::Param, -1, {}, -1, pi, false};
                FuncBodyCtx ctx{fid, fi, &pf, &snap, nextSlot};
                struct Ev { int rank; int idx; int line; int col; };   // 0 独立变量记录 / 1 语句根 / 2 嵌套函数
                std::vector<Ev> events;
                const FuncBuckets& buckets = bucketsOf(fid);
                std::unordered_set<int> ownedVars;
                if (fn.bodyBegin >= 0) {
                    const int bb = fn.bodyBegin;
                    const int be = fn.bodyEnd;
                    std::vector<char> covered((size_t)std::max(0, be - bb), 0);
                    const auto markRange = [&](int b2, int e2) {
                        if (b2 < 0) return;
                        for (int i = std::max(b2, bb); i < std::min(e2, be); ++i) covered[(size_t)(i - bb)] = 1;
                    };
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        markRange(s2.initBegin, s2.initEnd);
                        markRange(s2.thenBegin, s2.thenEnd);
                        markRange(s2.elseBegin, s2.elseEnd);
                        for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            ownedVars.insert(s2.varIndex);
                    }
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        if (covered[(size_t)(i - bb)]) continue;
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        if (s2.enclosingFunc != fi) continue;   // 嵌套函数体语句不是本函数根
                        events.push_back({1, i, s2.location.line, s2.location.col});
                    }
                }
                for (const int vi : buckets.varsByFunc[(size_t)fi])
                    if (!ownedVars.count(vi))
                        events.push_back({0, vi, pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col});
                for (const int ni : buckets.childrenByParent[(size_t)fi])
                    events.push_back({2, ni, pf.functions[(size_t)ni].location.line, pf.functions[(size_t)ni].location.col});
                // 输入序与旧稳定序一致：同位置变量在前、其后语句、其后函数；下标升序平局
                std::sort(events.begin(), events.end(), [](const Ev& a, const Ev& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    if (a.rank != b.rank) return a.rank < b.rank;
                    return a.idx < b.idx;
                });
                for (const Ev& ev : events) {
                    if (ev.rank == 2) {   // 嵌套函数继承外层定义点的块快照（外层局部不捕获）
                        resolveFuncBody(fid, ev.idx, snap);
                        continue;
                    }
                    if (ev.rank == 1) {
                        walkFuncOne(ctx, ev.idx, state, 0);
                        continue;
                    }
                    bindFuncVar(ctx, pf.variables[(size_t)ev.idx], ev.idx, state, 0);
                }
        }

        bool VarResolver::funcOuter(FuncBodyCtx& ctx, const std::string& name, const Location& loc,
                                    CellRef& refOut, int& recOut, bool& modOut) {
            (void)loc;
            const FunctionDecl& fn = ctx.pf->functions[(size_t)ctx.fi];
                const VisRef vis = visibleBinding(*ctx.snap, name, false);
                // 纯 import M 不建 VarStmt、快照里看不见：回退 Resolve 绑定表（非函数绑定即整模块名）
                const Binding* bnd = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)ctx.fid]).bindings.find({fn.segment, name});
                const bool isMod = bnd != nullptr && !bnd->isFunction;
                if (vis.ref.kind == VarBinding::Unresolved) {
                    if (!isMod) return false;
                    refOut = {VarBinding::BlockGlobal, ctx.fid, fn.blockId, scopeKeyOf(ctx.fid, fn.segment), name};
                    recOut = -1;
                    modOut = true;
                    return true;
                }
                refOut = vis.ref;
                recOut = vis.rec;
                modOut = isMod;
                return true;
        }

        void VarResolver::setOuterCells(VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                        std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
            bindOut = ref.kind;
            scopeOut = ref.scope;
            fileOut = ref.fileId;
            blockOut = ref.block;
            cellNameOut = ref.cellName;
            recOut = rec;
        }

        BindCtx VarResolver::makeFuncCtx(FuncBodyCtx& ctx, NameStateMap& st, int mode, const std::string& seg) {
            BindCtx c;
            c.fid = ctx.fid;
            c.funcIdx = ctx.fi;
            c.snap = ctx.snap;
            c.state = &st;
            c.nextSlot = &ctx.nextSlot;
            c.mode = mode;
            c.seg = seg;
            c.outer = [this, &ctx](const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& modOut) {
                return funcOuter(ctx, name, loc, refOut, recOut, modOut);
            };
            return c;
        }

        void VarResolver::walkFuncList(FuncBodyCtx& ctx, int b, int e2, NameStateMap& st, int mode) {
            ParsedFile& pf = *ctx.pf;
                // 直接子节点迭代：区间内的嵌套语句由其父语句行走负责，扁平逐个访问会随深度指数重复
                for (int i = b; i < e2;) {
                    walkFuncOne(ctx, i, st, mode);
                    const int nx = stmtSpanEnd(pf.stmts, i);
                    i = nx > i ? nx : i + 1;
                }
        }

        // 语句行走（函数体语句树；分支/循环体用状态副本，声明种类随 mode）
        void VarResolver::walkFuncOne(FuncBodyCtx& ctx, int sidx, NameStateMap& st, int mode) {
            ParsedFile& pf = *ctx.pf;
            if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
            Stmt& s = pf.stmts[(size_t)sidx];
            const auto bindE2 = [&, this](int ei, NameStateMap& m, int md) {
                if (ei < 0) return;
                BindCtx c = makeFuncCtx(ctx, m, md, s.segment);
                bindExpr(pf, ei, c);
            };
            switch (s.kind) {
                case StmtKind::ExprStmt:
                case StmtKind::PrintStmt:
                case StmtKind::BindStmt:
                    bindE2(s.expr, st, mode);
                    break;
                case StmtKind::DestructureStmt: {
                    bindE2(s.expr, st, mode);
                    for (const int ni : s.destructureNames) {
                        BindCtx c = makeFuncCtx(ctx, st, mode, s.segment);
                        bindTarget(pf, ni, c);
                    }
                    break;
                }
                case StmtKind::ReturnStmt:
                    break;
                case StmtKind::DeleteStmt:
                    bindE2(s.expr, st, mode);
                    break;
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt:
                    if (s.varIndex >= 0) bindFuncVar(ctx, pf.variables[(size_t)s.varIndex], s.varIndex, st, mode);
                    break;
                case StmtKind::IfStmt: {
                    // else-if 链：前链 init 累积进后续 else 条件的状态（第 6 篇）
                    NameStateMap chain;
                    chain.parent = &st;   // 覆盖层链：本语句内行走的累积 env 皆子层（原整表拷贝多分支×多局部为平方）
                    int cur = sidx;
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (;;) {
                        Stmt& cs = pf.stmts[(size_t)cur];
                        NameStateMap s2;
                        s2.parent = &chain;
                        if (cs.initBegin >= 0) walkFuncList(ctx, cs.initBegin, cs.initEnd, s2, 2);
                        recordInitShadows(pf, cs, cs.initBegin, cs.initEnd, chain,
                                          "sh$f" + std::to_string(ctx.fid) + "v" + std::to_string(ctx.fi) + "s" + std::to_string(cur));
                        bindE2(cs.cond, s2, 2);
                        { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, cs.thenBegin, cs.thenEnd, sb, branchMode); }
                        bool chained = false;
                        if (cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                            cs.elseBegin < (int)pf.stmts.size() &&
                            pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt) {
                            chain = std::move(s2);
                            cur = cs.elseBegin;
                            chained = true;
                        }
                        if (chained) continue;
                        if (cs.elseBegin >= 0) { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, cs.elseBegin, cs.elseEnd, sb, branchMode); }
                        break;
                    }
                    break;
                }
                case StmtKind::WhileStmt: {
                    NameStateMap s2;
                    s2.parent = &st;   // 覆盖层：init/条件写只进本层，体子 env 再子层（原整表拷贝多循环×多局部为平方）
                    if (s.initBegin >= 0) walkFuncList(ctx, s.initBegin, s.initEnd, s2, 2);
                    recordInitShadows(pf, s, s.initBegin, s.initEnd, st,
                                      "sh$f" + std::to_string(ctx.fid) + "v" + std::to_string(ctx.fi) + "s" + std::to_string(sidx));
                    if (!s.rangeVar.empty()) {
                        for (const int ei : s.rangeEnds) bindE2(ei, s2, 2);
                        const int slot = ctx.nextSlot++;
                        s2[s.rangeVar] = {VarBinding::LoopLocal, -1, {}, -1, slot, false};
                        if (s.rangeVarExpr >= 0) {
                            Expr& re = pf.exprs[(size_t)s.rangeVarExpr];
                            re.bindKind = VarBinding::LoopLocal;
                            re.bindParam = slot;
                            re.bindOwnerFunc = ctx.fi;
                            re.bindScope = "F";
                        }
                    } else {
                        bindE2(s.cond, s2, 2);
                    }
                    { NameStateMap sb; sb.parent = &s2; walkFuncList(ctx, s.thenBegin, s.thenEnd, sb, 1); }
                    for (int i = s.thenBegin; i < s.thenEnd && i >= 0 && i < (int)pf.stmts.size(); ++i) {
                        const Stmt& bs = pf.stmts[(size_t)i];
                        if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0) {
                            const VarStmt& vs = pf.variables[(size_t)bs.varIndex];
                            if (vs.binding == VarBinding::LoopLocal && vs.enclosingFunc == ctx.fi)
                                s.introLocals.push_back(vs.name);
                        }
                    }
                    break;
                }
                case StmtKind::SwitchStmt: {
                    bindE2(s.expr, st, mode);
                    const int branchMode = mode == 1 ? 1 : 2;
                    for (auto& cs2 : s.cases) {
                        for (const int ei : cs2.exprs) bindE2(ei, st, mode);
                        NameStateMap sb;   // 覆盖层子 env：读回退 st、写只进本层，case 绑定不外泄（原整表拷贝多 case×多局部为平方）
                        sb.parent = &st;
                        walkFuncList(ctx, cs2.begin, cs2.end, sb, branchMode);
                    }
                    break;
                }
            }
        }


        // ---- address 绑定识别（第 8 篇）----
        // address(getaddress(目标)) / address(p)（p 唯一定义为 getaddress(目标) 且全程无其他写）：
        // 回填 addrBind/addrTargetExpr。直接位置目标（变量/字面量）永不逃逸、直绑该位置
        // （字面量即静态池格，写入穿透进池）；转换等临时目标由绑定层放行普通格（逃逸成自身存储）。

    }  // namespace variables
}  // namespace rp::modules
