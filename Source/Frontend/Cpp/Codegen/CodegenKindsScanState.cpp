#include "CodegenKindsScanState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void ScanState::touch(const std::string& key) {
            if (!key.empty()) touched[key].insert(curTouch);
        }

        void ScanState::read(ScanEnv& env, const std::string& key) {
            if (key.empty()) return;
            touch(key);
            ScanSlot& sl = env[key];
            if (sl.mayNone) noneObs[key] = true;
            if (sl.lenState != 1) lenUncertainRead[key] = true;
            if (sl.state == 2) sl.state = 3;  // 并集被读到：坍缩作废（此后不再记）
        }

        void ScanState::assignTypes(ScanEnv& env, const std::string& key,
                                    const std::vector<std::string>& types, bool conditional, long long assignLen) {
            if (key.empty()) return;
            touch(key);
            ScanSlot& sl = env[key];
            if (types.size() != 1) {
                sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
                collapsedType.erase(key);
                return;
            }
            const std::string& T = types[0];
            if (conditional) {
                if (sl.state == 1 && sl.singleType != T) {
                    sl.state = 2;
                    collapsedType.erase(key);
                } else if (sl.state == 0) {
                    sl.state = 1; sl.singleType = T;
                }
                if (assignLen < 0) sl.lenState = 2;
                else if (sl.lenState == 1 && sl.lenVal != assignLen) sl.lenState = 2;
                else if (sl.lenState == 0) { sl.lenState = 1; sl.lenVal = assignLen; }
            } else {
                if (sl.state == 2) collapsedType[key] = T;  // 并集尚未被读即被覆盖：坍缩为单类型格
                sl.state = 1; sl.singleType = T;
                if (assignLen >= 0) { sl.lenState = 1; sl.lenVal = assignLen; }
                else sl.lenState = 2;
            }
            sl.mayNone = (T == "none");
        }

        void ScanState::assignUnknown(ScanEnv& env, const std::string& key) {
            if (key.empty()) return;
            touch(key);
            ScanSlot& sl = env[key];
            sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
            collapsedType.erase(key);
        }

        ScanEnv ScanState::join(const ScanEnv& a, const ScanEnv& b) {
            ScanEnv r = a;
            for (const auto& kv : b) {
                const auto it = r.find(kv.first);
                if (it == r.end()) { r.emplace(kv.first, kv.second); continue; }
                ScanSlot& x = it->second;
                const ScanSlot& y = kv.second;
                x.mayNone = x.mayNone || y.mayNone;
                if (x.state == 3 || y.state == 3) { x.state = 3; x.singleType.clear(); }
                else if (x.state == y.state && (x.state != 1 || x.singleType == y.singleType)) { /* 同态保持 */ }
                else { Emitter::dynGone<void>("slowpath-scanstate-join-conflate"); x.state = 2; x.singleType.clear(); }  // 慢路径桩：汇合侧扫描状态/类型不一致 conflated 为多态
                if (x.lenState == 1 && y.lenState == 1 && x.lenVal == y.lenVal) { /* 同长保持定长 */ }
                else if (x.lenState == 0 && y.lenState == 0) { x.lenVal = -1; }
                else { Emitter::dynGone<void>("slowpath-scanstate-join-len-unknown"); x.lenState = 2; x.lenVal = -1; }  // 慢路径桩：汇合侧长度状态不一致 conflated 为未知长
            }
            return r;
        }

        long long ScanState::lenOf(const ParsedFile& pf2, int idx, int depth) {
            if (idx < 0 || depth > 16 || idx >= (int)pf2.exprs.size()) return -1;
            const Expr& e = pf2.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes))
                return (long long)e.textValue.size();
            if (e.kind == ExprKind::Call && e.parts.size() == 1 && e.args.size() == 1 &&
                (e.parts[0] == "bytes" || e.parts[0] == "str" || e.parts[0] == "getaddress" || e.parts[0] == "address"))
                return lenOf(pf2, e.args[0], depth + 1);
            return -1;
        }

        void ScanState::walkExpr(const ParsedFile& pf2, int fid, int idx, ScanEnv& env, bool conditional, std::set<int>& seen) {
            if (idx < 0 || idx >= (int)pf2.exprs.size() || !seen.insert(idx).second) return;
            const Expr& e = pf2.exprs[(size_t)idx];
            const auto normOf = [&](const Expr& ex) {
                std::vector<std::string> ts;
                for (const std::string& t : ex.typeSet) {
                    const std::string nt = normalizeTypeName(t);
                    if (std::find(ts.begin(), ts.end(), nt) == ts.end()) ts.push_back(nt);
                }
                return ts;
            };
            if (e.kind == ExprKind::Assign && e.b >= 0 && e.a >= 0) {
                walkExpr(pf2, fid, e.b, env, conditional, seen);
                const Expr& tgt = pf2.exprs[(size_t)e.a];
                if (tgt.kind == ExprKind::Name) {
                    const auto dk = resolveName(tgt, fid);
                    if (!dk.second.empty())
                        assignTypes(env, dk.second, normOf(pf2.exprs[(size_t)e.b]), conditional, lenOf(pf2, e.b, 0));
                } else if (tgt.kind == ExprKind::DotIndex) {
                    walkExpr(pf2, fid, e.a, env, conditional, seen);
                    const auto dk = resolveName(tgt, fid);
                    if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-dotindex-assign"); assignUnknown(env, dk.second); }  // 慢路径桩：字段写使扫描格状态落未知
                } else {
                    walkExpr(pf2, fid, e.a, env, conditional, seen);
                    if (tgt.kind == ExprKind::Index && tgt.a >= 0 &&
                        pf2.exprs[(size_t)tgt.a].kind == ExprKind::Name) {
                        const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                        if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-indexbase-assign"); assignUnknown(env, dk.second); }  // 慢路径桩：索引写基底使扫描格状态落未知
                    }
                }
                return;
            }
            if (e.kind == ExprKind::ArrowSeg) {
                if (e.b >= 0) walkExpr(pf2, fid, e.b, env, conditional, seen);
                if (e.a >= 0 && pf2.exprs[(size_t)e.a].kind == ExprKind::Name) {
                    const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                    if (!dk.second.empty()) {
                        // 池格写回消除：按读观察（写回结果不可达，语义写但无观察者）
                        if (pf2.exprs[(size_t)e.a].bindKind == VarBinding::LiteralGlobal) read(env, dk.second);
                        else { Emitter::dynGone<void>("slowpath-scanstate-arrow-assign"); assignUnknown(env, dk.second); }  // 慢路径桩：箭头写回使扫描格状态落未知（池格写回消除除外）
                    }
                } else if (e.a >= 0) walkExpr(pf2, fid, e.a, env, conditional, seen);
                for (const int ai : e.args) walkExpr(pf2, fid, ai, env, conditional, seen);
                return;
            }
            if (e.kind == ExprKind::Call) {
                for (const int ai : e.args) walkExpr(pf2, fid, ai, env, conditional, seen);
                if (e.callSite >= 0 && e.callSite < (int)pf2.calls.size()) {
                    const CallSite& cs = pf2.calls[(size_t)e.callSite];
                    if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                        const FunctionDecl& fnT = functionAt(*sys_, cs.targetFile, cs.targetFunc);
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                            if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size() &&
                                pf2.exprs[(size_t)e.args[j]].kind == ExprKind::Name) {
                                const auto dk = resolveName(pf2.exprs[(size_t)e.args[j]], fid);
                                if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-outparam-arg"); assignUnknown(env, dk.second); }  // 慢路径桩：输出实参使扫描格状态落未知
                            }
                        }
                    }
                }
                return;
            }
            if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && !e.bindModule && !e.bindFuncOnly &&
                (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                 e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                 e.bindKind == VarBinding::LiteralGlobal)) {
                const auto rk = resolveName(e, fid);
                if (!rk.second.empty()) read(env, rk.second);
            }
            if (e.a >= 0) walkExpr(pf2, fid, e.a, env, conditional, seen);
            if (e.b >= 0) walkExpr(pf2, fid, e.b, env, conditional, seen);
            for (const int ai : e.args) walkExpr(pf2, fid, ai, env, conditional, seen);
        }

        void ScanState::varEvent(const ParsedFile& pf2, int fid, const VarStmt& vs, ScanEnv& env, bool conditional, std::set<int>& seen) {
            const auto dst = dstOfVar(vs, fid);
            std::vector<std::string> types;
            bool known = true;
            long long assignLen = -1;
            if (vs.clearValue) types = {"none"};
            else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                     vs.exprIndex < (int)pf2.exprs.size()) {
                assignLen = lenOf(pf2, vs.exprIndex, 0);
                walkExpr(pf2, fid, vs.exprIndex, env, conditional, seen);
                for (const std::string& t : pf2.exprs[(size_t)vs.exprIndex].typeSet) {
                    const std::string nt = normalizeTypeName(t);
                    if (std::find(types.begin(), types.end(), nt) == types.end()) types.push_back(nt);
                }
            } else if (vs.valueKind == VarValueKind::ImplicitNone) types = {"none"};
            else if (vs.valueKind == VarValueKind::BasicLit ||
                     vs.valueKind == VarValueKind::TrueLit || vs.valueKind == VarValueKind::FalseLit ||
                     vs.valueKind == VarValueKind::NoneLit) {
                types = {basicTypeOfVar(vs)};
                if (vs.valueKind == VarValueKind::BasicLit &&
                    (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes))
                    assignLen = (long long)vs.textValue.size();
            }
            else known = false;
            if (!dst.second.empty()) {
                if (known && types.size() == 1)
                    assignTypes(env, dst.second, types, conditional, assignLen);
                else
                    { Emitter::dynGone<void>("slowpath-scanstate-var-unknown"); assignUnknown(env, dst.second); }  // 慢路径桩：声明值形态/类型不可知使扫描格状态落未知
            }
        }

        int ScanState::processStmt(const ParsedFile& pf2, int fid, int i, ScanEnv& env, bool conditional) {
            const Stmt& s = pf2.stmts[(size_t)i];
            std::set<int> seen;
            const auto walkIdx = [&](int ei) {
                if (ei >= 0) walkExpr(pf2, fid, ei, env, conditional, seen);
            };
            // delete/bind 只写其指名格：按格 assignUnknown（局部格限定同函数命名域，全局格按格键去重），
            // 禁因一语句让整个函数失去形态精化；目标不可分辨才退回整函数污点（来源=目标不可分辨）。
            const auto assignNamedUnknown = [&](const std::string& nm) -> bool {
                if (nm.empty()) return false;
                bool any = false;
                for (const VarStmt& vs : pf2.variables) {
                    if (vs.name != nm || vs.lhsParts.size() != 1) continue;
                    if (isLocalish(vs.binding) && vs.enclosingFunc != s.enclosingFunc) continue;
                    const auto dk = dstOfVar(vs, fid);
                    if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-deletebind-cell"); assignUnknown(env, dk.second); any = true; }  // 慢路径桩：delete/bind 已分辨目标格扫描状态落未知
                }
                return any;
            };
            switch (s.kind) {
                case StmtKind::IfStmt: {
                    walkIdx(s.cond);
                    if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                        walkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                    ScanEnv envT = env, envE = env;
                    if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                        walkRange(pf2, fid, s.thenBegin, s.thenEnd, envT, true, nullptr);
                    if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin)
                        walkRange(pf2, fid, s.elseBegin, s.elseEnd, envE, true, nullptr);
                    env = join(envT, envE);
                    return stmtSpanEnd(pf2.stmts, i);
                }
                case StmtKind::WhileStmt: {
                    walkIdx(s.cond);
                    for (const int ri : s.rangeEnds) walkIdx(ri);
                    if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf2.exprs.size()) {
                        const auto dk = resolveName(pf2.exprs[(size_t)s.rangeVarExpr], fid);
                        if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-range-var"); assignUnknown(env, dk.second); }  // 慢路径桩：范围变量使扫描格状态落未知
                    }
                    if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                        walkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                    if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) {
                        ScanEnv envB = env;
                        walkRange(pf2, fid, s.thenBegin, s.thenEnd, envB, true, nullptr);
                        ScanEnv joined = join(env, envB);
                        ScanEnv envB2 = joined;  // 第二轮：补读“上一轮写入、本轮读到”的污点（none/并集读观察）
                        walkRange(pf2, fid, s.thenBegin, s.thenEnd, envB2, true, nullptr);
                        env = joined;
                    }
                    return stmtSpanEnd(pf2.stmts, i);
                }
                case StmtKind::SwitchStmt: {
                    walkIdx(s.expr);
                    ScanEnv joined = env;
                    for (const SwitchCase& cs : s.cases) {
                        for (const int ei : cs.exprs) walkIdx(ei);
                        ScanEnv envC = env;
                        if (cs.begin >= 0 && cs.end > cs.begin)
                            walkRange(pf2, fid, cs.begin, cs.end, envC, true, nullptr);
                        joined = join(joined, envC);
                    }
                    env = joined;
                    return stmtSpanEnd(pf2.stmts, i);
                }
                case StmtKind::VarDeclStmt:
                case StmtKind::UniqueStmt: {
                    if (s.varIndex >= 0 && s.varIndex < (int)pf2.variables.size())
                        varEvent(pf2, fid, pf2.variables[(size_t)s.varIndex], env, conditional, seen);
                    break;
                }
                case StmtKind::DestructureStmt: {
                    walkIdx(s.expr);
                    for (const int tn : s.destructureNames)
                        if (tn >= 0 && tn < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                            if (!dk.second.empty()) { Emitter::dynGone<void>("slowpath-scanstate-destructure"); assignUnknown(env, dk.second); }  // 慢路径桩：解构目标使扫描格状态落未知
                        }
                    break;
                }
                case StmtKind::DeleteStmt:
                    walkIdx(s.expr);
                    if (!assignNamedUnknown(s.deleteName)) { Emitter::dynGone<void>("slowpath-form-scan-delete-target"); taintedFuncs.insert(curTouch); }  // 慢路径桩：删除目标不可分辨才整函数污点
                    break;
                case StmtKind::BindStmt:
                    walkIdx(s.expr);
                    if (!assignNamedUnknown(s.bindName)) { Emitter::dynGone<void>("slowpath-form-scan-bind-target"); taintedFuncs.insert(curTouch); }  // 慢路径桩：绑定目标不可分辨才整函数污点
                    break;
                default:
                    walkIdx(s.expr);
                    break;
            }
            return i + 1;
        }

        void ScanState::walkRange(const ParsedFile& pf2, int fid, int begin, int end, ScanEnv& env, bool conditional,
                                     const std::vector<std::pair<int, int>>* skipRanges) {
            for (int i = begin; i < end; ) {
                if (skipRanges) {
                    bool skipped = false;
                    for (const auto& r : *skipRanges)
                        if (i >= r.first && i < r.second) { i = r.second; skipped = true; break; }
                    if (skipped) continue;
                }
                if (i < 0 || i >= (int)pf2.stmts.size()) break;
                i = processStmt(pf2, fid, i, env, conditional);
            }
        }
    }  // namespace detail
}  // namespace rp::cli
