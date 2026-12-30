#include "CodegenEmitter.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void Emitter::kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            // ---- 语句顺序扫描（格形态精化）：none 是否被读观察到、并集是否在读取前被无条件覆盖坍缩 ----
            // 只在槽/格被单一函数（顶层计一处）触碰且无 bind/delete 污点时生效，保守优先：
            // 漏判至多少用紧凑形态，错判会把并集值当单类型读——故汇合/循环/输出实参一律按“可能被读”处理。
            struct ScanSlot { bool mayNone = false; int state = 0; std::string singleType; int lenState = 0; long long lenVal = -1; };  // lenState：0 未知 1 定长 2 不定
            using ScanEnv = std::map<std::string, ScanSlot>;
            std::map<std::string, bool> scanNoneObs;
            std::map<std::string, bool> scanLenUncertainRead;  // 某读点处长度不定时记下（变长 bytes 内联回退判据）
            std::map<std::string, std::string> scanCollapsedType;
            std::map<std::string, std::set<long long>> scanTouched;
            std::set<long long> scanTaintedFuncs;
            long long scanCurTouch = 0;
            const auto scanTouch = [&](const std::string& key) {
                if (!key.empty()) scanTouched[key].insert(scanCurTouch);
            };
            const auto scanRead = [&](ScanEnv& env, const std::string& key) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                if (sl.mayNone) scanNoneObs[key] = true;
                if (sl.lenState != 1) scanLenUncertainRead[key] = true;
                if (sl.state == 2) sl.state = 3;  // 并集被读到：坍缩作废（此后不再记）
            };
            const auto scanAssignTypes = [&](ScanEnv& env, const std::string& key,
                                             const std::vector<std::string>& types, bool conditional, long long assignLen = -1) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                if (types.size() != 1) {
                    sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
                    scanCollapsedType.erase(key);
                    return;
                }
                const std::string& T = types[0];
                if (conditional) {
                    if (sl.state == 1 && sl.singleType != T) {
                        sl.state = 2;
                        scanCollapsedType.erase(key);
                    } else if (sl.state == 0) {
                        sl.state = 1; sl.singleType = T;
                    }
                    if (assignLen < 0) sl.lenState = 2;
                    else if (sl.lenState == 1 && sl.lenVal != assignLen) sl.lenState = 2;
                    else if (sl.lenState == 0) { sl.lenState = 1; sl.lenVal = assignLen; }
                } else {
                    if (sl.state == 2) scanCollapsedType[key] = T;  // 并集尚未被读即被覆盖：坍缩为单类型格
                    sl.state = 1; sl.singleType = T;
                    if (assignLen >= 0) { sl.lenState = 1; sl.lenVal = assignLen; }
                    else sl.lenState = 2;
                }
                sl.mayNone = (T == "none");
            };
            const auto scanAssignUnknown = [&](ScanEnv& env, const std::string& key) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
                scanCollapsedType.erase(key);
            };
            const auto scanJoin = [](const ScanEnv& a, const ScanEnv& b) {
                ScanEnv r = a;
                for (const auto& kv : b) {
                    const auto it = r.find(kv.first);
                    if (it == r.end()) { r.emplace(kv.first, kv.second); continue; }
                    ScanSlot& x = it->second;
                    const ScanSlot& y = kv.second;
                    x.mayNone = x.mayNone || y.mayNone;
                    if (x.state == 3 || y.state == 3) { x.state = 3; x.singleType.clear(); }
                    else if (x.state == y.state && (x.state != 1 || x.singleType == y.singleType)) { /* 同态保持 */ }
                    else { x.state = 2; x.singleType.clear(); }
                    if (x.lenState == 1 && y.lenState == 1 && x.lenVal == y.lenVal) { /* 同长保持定长 */ }
                    else if (x.lenState == 0 && y.lenState == 0) { x.lenVal = -1; }
                    else { x.lenState = 2; x.lenVal = -1; }
                }
                return r;
            };
            const std::function<long long(const ParsedFile&, int, int)> scanLenOf =
                [&](const ParsedFile& pf2, int idx, int depth) -> long long {
                if (idx < 0 || depth > 16 || idx >= (int)pf2.exprs.size()) return -1;
                const Expr& e = pf2.exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes))
                    return (long long)e.textValue.size();
                if (e.kind == ExprKind::Call && e.parts.size() == 1 && e.args.size() == 1 &&
                    (e.parts[0] == "bytes" || e.parts[0] == "str" || e.parts[0] == "getaddress" || e.parts[0] == "address"))
                    return scanLenOf(pf2, e.args[0], depth + 1);
                return -1;
            };
            const std::function<void(const ParsedFile&, int, int, ScanEnv&, bool, std::set<int>&)> scanWalkExpr =
                [&](const ParsedFile& pf2, int fid, int idx, ScanEnv& env, bool conditional, std::set<int>& seen) {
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
                    scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                    const Expr& tgt = pf2.exprs[(size_t)e.a];
                    if (tgt.kind == ExprKind::Name) {
                        const auto dk = resolveName(tgt, fid);
                        if (!dk.second.empty())
                            scanAssignTypes(env, dk.second, normOf(pf2.exprs[(size_t)e.b]), conditional, scanLenOf(pf2, e.b, 0));
                    } else if (tgt.kind == ExprKind::DotIndex) {
                        scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                        const auto dk = resolveName(tgt, fid);
                        if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                    } else {
                        scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                        if (tgt.kind == ExprKind::Index && tgt.a >= 0 &&
                            pf2.exprs[(size_t)tgt.a].kind == ExprKind::Name) {
                            const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        }
                    }
                    return;
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                    if (e.a >= 0 && pf2.exprs[(size_t)e.a].kind == ExprKind::Name) {
                        const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                        if (!dk.second.empty()) {
                            // 池格写回消除：按读观察（写回结果不可达，语义写但无观察者）
                            if (pf2.exprs[(size_t)e.a].bindKind == VarBinding::LiteralGlobal) scanRead(env, dk.second);
                            else scanAssignUnknown(env, dk.second);
                        }
                    } else if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                    for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                    return;
                }
                if (e.kind == ExprKind::Call) {
                    for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                    if (e.callSite >= 0 && e.callSite < (int)pf2.calls.size()) {
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                            const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                                if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                    e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size() &&
                                    pf2.exprs[(size_t)e.args[j]].kind == ExprKind::Name) {
                                    const auto dk = resolveName(pf2.exprs[(size_t)e.args[j]], fid);
                                    if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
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
                    if (!rk.second.empty()) scanRead(env, rk.second);
                }
                if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
            };
            std::function<int(const ParsedFile&, int, int, ScanEnv&, bool)> scanProcessStmt;
            std::function<void(const ParsedFile&, int, int, int, ScanEnv&, bool,
                                     const std::vector<std::pair<int, int>>*)> scanWalkRange;
            const auto scanVarEvent = [&](const ParsedFile& pf2, int fid, const VarStmt& vs,
                                          ScanEnv& env, bool conditional, std::set<int>& seen) {
                const auto dst = dstOfVar(vs, fid);
                std::vector<std::string> types;
                bool known = true;
                long long assignLen = -1;
                if (vs.clearValue) types = {"none"};
                else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                         vs.exprIndex < (int)pf2.exprs.size()) {
                    assignLen = scanLenOf(pf2, vs.exprIndex, 0);
                    scanWalkExpr(pf2, fid, vs.exprIndex, env, conditional, seen);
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
                        scanAssignTypes(env, dst.second, types, conditional, assignLen);
                    else
                        scanAssignUnknown(env, dst.second);
                }
            };
            scanProcessStmt = [&](const ParsedFile& pf2, int fid, int i, ScanEnv& env, bool conditional) -> int {
                const Stmt& s = pf2.stmts[(size_t)i];
                std::set<int> seen;
                const auto walkIdx = [&](int ei) {
                    if (ei >= 0) scanWalkExpr(pf2, fid, ei, env, conditional, seen);
                };
                switch (s.kind) {
                    case StmtKind::IfStmt: {
                        walkIdx(s.cond);
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                            scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                        ScanEnv envT = env, envE = env;
                        if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envT, true, nullptr);
                        if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin)
                            scanWalkRange(pf2, fid, s.elseBegin, s.elseEnd, envE, true, nullptr);
                        env = scanJoin(envT, envE);
                        return stmtSpanEnd(pf2.stmts, i);
                    }
                    case StmtKind::WhileStmt: {
                        walkIdx(s.cond);
                        for (const int ri : s.rangeEnds) walkIdx(ri);
                        if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)s.rangeVarExpr], fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        }
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                            scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                        if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) {
                            ScanEnv envB = env;
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB, true, nullptr);
                            ScanEnv joined = scanJoin(env, envB);
                            ScanEnv envB2 = joined;  // 第二轮：补读“上一轮写入、本轮读到”的污点（none/并集读观察）
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB2, true, nullptr);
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
                                scanWalkRange(pf2, fid, cs.begin, cs.end, envC, true, nullptr);
                            joined = scanJoin(joined, envC);
                        }
                        env = joined;
                        return stmtSpanEnd(pf2.stmts, i);
                    }
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt: {
                        if (s.varIndex >= 0 && s.varIndex < (int)pf2.variables.size())
                            scanVarEvent(pf2, fid, pf2.variables[(size_t)s.varIndex], env, conditional, seen);
                        break;
                    }
                    case StmtKind::DestructureStmt: {
                        walkIdx(s.expr);
                        for (const int tn : s.destructureNames)
                            if (tn >= 0 && tn < (int)pf2.exprs.size()) {
                                const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                                if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                            }
                        break;
                    }
                    case StmtKind::DeleteStmt:
                        scanTaintedFuncs.insert(scanCurTouch);
                        break;
                    case StmtKind::BindStmt:
                        walkIdx(s.expr);
                        scanTaintedFuncs.insert(scanCurTouch);
                        break;
                    default:
                        walkIdx(s.expr);
                        break;
                }
                return i + 1;
            };
            scanWalkRange = [&](const ParsedFile& pf2, int fid, int begin, int end, ScanEnv& env, bool conditional,
                                const std::vector<std::pair<int, int>>* skipRanges) {
                for (int i = begin; i < end; ) {
                    if (skipRanges) {
                        bool skipped = false;
                        for (const auto& r : *skipRanges)
                            if (i >= r.first && i < r.second) { i = r.second; skipped = true; break; }
                        if (skipped) continue;
                    }
                    if (i < 0 || i >= (int)pf2.stmts.size()) break;
                    i = scanProcessStmt(pf2, fid, i, env, conditional);
                }
            };
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                // 顶层执行序与发射一致：语句/未覆盖变量记录/裸调用按 (块优先级, 源码位置) 合并事件走
                std::vector<char> coveredStmt(pf2.stmts.size(), 0);
                const auto coverRange = [&](int b, int e) {
                    if (b < 0) return;
                    for (int i2 = b; i2 < e && i2 < (int)coveredStmt.size(); ++i2) coveredStmt[(size_t)i2] = 1;
                };
                std::set<int> coveredVars2, coveredCalls2;
                for (const Stmt& s : pf2.stmts) {
                    coverRange(s.initBegin, s.initEnd);
                    coverRange(s.thenBegin, s.thenEnd);
                    coverRange(s.elseBegin, s.elseEnd);
                    for (const SwitchCase& c : s.cases) coverRange(c.begin, c.end);
                    if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0)
                        coveredVars2.insert(s.varIndex);
                }
                for (const Expr& e : pf2.exprs)
                    if (e.callSite >= 0) coveredCalls2.insert(e.callSite);
                struct TopEv2 { double prio; int line, col, kind, idx, seq; };
                std::vector<TopEv2> events;
                int seq = 0;
                const auto prioOf = [&](int blockId) {
                    const auto it = pf2.blockPrios.find(blockId);
                    return it == pf2.blockPrios.end() ? 1e100 : it->second;
                };
                for (int ci = 0; ci < (int)pf2.calls.size(); ++ci) {
                    const CallSite& call = pf2.calls[(size_t)ci];
                    if (call.enclosingFunc >= 0 || coveredCalls2.count(ci)) continue;
                    if (call.targetFunc < 0 && call.exprIndex < 0) continue;
                    events.push_back({prioOf(call.blockId), call.location.line, call.location.col, 1, ci, seq++});
                }
                for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                    const VarStmt& vs = pf2.variables[(size_t)vi];
                    if (vs.enclosingFunc >= 0 || vs.binding == VarBinding::Unresolved) continue;
                    if (coveredVars2.count(vi)) continue;
                    if (vs.form == VarForm::ImportBind && vs.binding != VarBinding::TrueGlobal &&
                        !(vs.valueKind != VarValueKind::NoneLit && vs.binding == VarBinding::BlockGlobal)) continue;
                    events.push_back({prioOf(vs.blockId), vs.location.line, vs.location.col, 2, vi, seq++});
                }
                for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                    const Stmt& s = pf2.stmts[(size_t)si];
                    if (s.enclosingFunc >= 0 || coveredStmt[(size_t)si]) continue;
                    events.push_back({prioOf(s.blockId), s.location.line, s.location.col, 0, si, seq++});
                }
                std::stable_sort(events.begin(), events.end(), [](const TopEv2& a, const TopEv2& b) {
                    if (a.prio != b.prio) return a.prio < b.prio;
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.seq < b.seq;
                });
                scanCurTouch = ((long long)fid << 20);
                ScanEnv envTop;
                for (const TopEv2& ev : events) {
                    if (ev.kind == 0) {
                        if (ev.idx >= 0 && ev.idx < (int)pf2.stmts.size())
                            (void)scanProcessStmt(pf2, fid, ev.idx, envTop, false);
                    } else if (ev.kind == 1) {
                        const CallSite& call = pf2.calls[(size_t)ev.idx];
                        if (call.exprIndex >= 0) {
                            std::set<int> seen;
                            scanWalkExpr(pf2, fid, call.exprIndex, envTop, false, seen);
                        }
                    } else {
                        std::set<int> seen;
                        scanVarEvent(pf2, fid, pf2.variables[(size_t)ev.idx], envTop, false, seen);
                    }
                }
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    if (fn.bodyBegin < 0 || fn.bodyEnd <= fn.bodyBegin) continue;
                    scanCurTouch = ((long long)fid << 20) | (unsigned int)(fi + 1);
                    ScanEnv envFn;
                    scanWalkRange(pf2, fid, fn.bodyBegin, fn.bodyEnd, envFn, false, nullptr);
                }
            }
            const auto adjustInfo = [&](const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot) -> CellInfo {
                // 箭头写回格：只被本函数触碰、结果类型为单一原生数值时按原生格定型；
                // 类型集为空但只有裸单箭头写回（隐式局部 s↑/s↓）时按检查期规则（none 裸箭头得 int-64）定型 8B。
                // 右操作数与左目标同格须逐步重读，不在此提升。
                if (!isParamSlot && a.arrowWrite && !a.arrowSameCell && a.shapes.empty()) {
                    const auto tit0 = scanTouched.find(key);
                    if (tit0 != scanTouched.end() && tit0->second.size() == 1 &&
                        !scanTaintedFuncs.count(*tit0->second.begin())) {
                        if (a.types.size() == 1 && !a.bad) {
                            const std::string tn0 = normalizeTypeName(*a.types.begin());
                            if (tn0 == "int-64" || tn0 == "float-64" || tn0 == "bool")
                                return infoForType(tn0);
                        } else if (a.types.empty() && a.arrowBareInt) {
                            return infoForType("int-64");
                        }
                    }
                }
                if (isParamSlot) {
                    if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                    return ci;
                }
                if (a.bad || !a.hasAssign) return ci;
                const auto tit = scanTouched.find(key);
                if (tit == scanTouched.end() || tit->second.size() != 1) return ci;
                if (scanTaintedFuncs.count(*tit->second.begin())) return ci;
                if (a.bytesLenVaries && ci.kind == CellKind::Bytes && scanLenUncertainRead.count(key) &&
                    key.find("rpS$") == std::string::npos) {  // 池格（rpS$）恒内联：字面量存储单元不回退描述符
                    // 变长 bytes 且有读点长度不定：内联格无长度元数据，回退描述符格带运行时长度
                    return infoForType("bytes");
                }
                const auto colIt = scanCollapsedType.find(key);
                if (colIt != scanCollapsedType.end()) {
                    const std::string& ft = colIt->second;
                    if (ft == "string") {
                        if (!a.strInlineBad && a.inlineLen > 0) {
                            CellInfo r = infoForType("string");
                            r.inlineLen = a.inlineLen;
                            return r;
                        }
                        return ci;
                    }
                    if (ft == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) {
                        CellInfo r = infoForType("bytes");
                        r.inlineLen = a.bytesInlineLen;
                        return r;
                    }
                    if (isPlainNativeType(ft)) return infoForType(ft);
                    return ci;
                }
                if (ci.kind != CellKind::Dyn) return ci;
                {   // 实型只有 string（或 string/bytes 混合，赋值内容全部编译期已知）且 none 从不被读观察：
                    // 内容字节格按最大赋值内容长度一次定型（string 与 bytes 同为字节序列载荷，格宽不带 tag）
                    std::set<std::string> real;
                    for (const std::string& t : a.types) {
                        const std::string nt = normalizeTypeName(t);
                        if (nt != "none") real.insert(nt);
                    }
                    bool onlySB = !real.empty(), hasStrR = false;
                    for (const std::string& nt : real) {
                        if (nt == "string") hasStrR = true;
                        else if (nt != "bytes") onlySB = false;
                    }
                    if (onlySB && hasStrR && !a.strInlineBad && a.inlineLen > 0 &&
                        !scanNoneObs[key]) {
                        CellInfo r = infoForType("string");
                        r.inlineLen = a.inlineLen;
                        return r;
                    }
                }
                if (a.shapes.empty()) {  // 紧凑并集：最大成员载荷 + 1B tag
                    long long payload = 0;
                    std::set<std::string> members;
                    bool ok = true, hasStr = false;
                    for (const std::string& t : a.types) {
                        const std::string nt = normalizeTypeName(t);
                        members.insert(nt);
                        if (nt == "none") {}
                        else if (nt == "string") {
                            hasStr = true;
                            if (a.strInlineBad || a.inlineLen < 0) ok = false;
                            else payload = std::max(payload, a.inlineLen);
                        } else {
                            const TInfo tp = parseTypeName(nt);
                            if (tp.kind == TKind::Int && tp.bits == 64 && !tp.big) payload = std::max(payload, 8LL);
                            else if (tp.kind == TKind::Float && tp.bits == 64) payload = std::max(payload, 8LL);
                            else ok = false;
                        }
                    }
                    (void)hasStr;
                    if (ok && members.size() >= 2 && payload > 0) {
                        CellInfo r;
                        r.kind = CellKind::UnionCompact;
                        r.inlineLen = payload;
                        for (const std::string& m : members) {
                            if (!r.unionTypes.empty()) r.unionTypes += ",";
                            r.unionTypes += m;
                        }
                        return r;
                    }
                }
                return ci;
            };
            const auto isParamSlotKey = [&](const std::string& key) {
                int f1 = -1, e1 = -1, s1 = -1;
                if (std::sscanf(key.c_str(), "%d:%d:%d", &f1, &e1, &s1) != 3) return false;
                if (f1 < 0 || f1 >= filePathsSize() || e1 < 0 || s1 < 0) return false;
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)f1]).parsed;
                if (e1 >= (int)pf2.functions.size()) return false;
                return s1 < (int)pf2.functions[(size_t)e1].params.size();
            };
            for (const auto& kv : cells) { cellInfoBySym[kv.first] = adjustInfo(kv.first, kv.second, promote(kv.second), false);
                if (cellInfoBySym[kv.first].kind == CellKind::Dyn && kv.first.find("rpS$") != std::string::npos) {
                    // 字面量池格：存储形态恒为定长字节内联，由 acc 类型集定型（死分支未查致 bad 时亦然）
                    bool onlyB = !kv.second.types.empty(), onlySB = !kv.second.types.empty();
                    for (const std::string& t : kv.second.types) {
                        const std::string nt = normalizeTypeName(t);
                        if (nt != "bytes") onlyB = false;
                        if (nt != "string" && nt != "bytes") onlySB = false;
                    }
                    if (onlySB && !kv.second.strInlineBad) {
                        CellInfo r = infoForType(onlyB ? "bytes" : "string");
                        r.inlineLen = std::max(kv.second.inlineLen, kv.second.bytesInlineLen);
                        if (r.inlineLen > 0) cellInfoBySym[kv.first] = r;
                    }
                }
            }
            for (const auto& kv : slots) {
                CellInfo ci = adjustInfo(kv.first, kv.second, promote(kv.second), isParamSlotKey(kv.first));
                if (paramIn.count(kv.first)) ci.nulTerm = false;  // 输入参数借入调用方缓冲，不带终止符
                slotInfoByKey[kv.first] = ci;
            }

            // 只读输入参数别名（04 篇）：收集一切写目标槽键，一趟全扫；
            // 输入参数未被任何写形态命中、签名种类原生时，调用方以指针直传原格（无拷贝槽）。
            std::set<std::string> writtenSlotKeys;
            {
                const auto rootIdxOf = [](const ParsedFile& p2, int idx) {
                    int guard = 0;
                    while (idx >= 0 && idx < (int)p2.exprs.size() && ++guard <= 64) {
                        const Expr& e = p2.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) { idx = e.a; continue; }
                        break;
                    }
                    return idx;
                };
                const auto noteWrittenExpr = [&](const ParsedFile& p2, int fid, int idx) {
                    const int r = rootIdxOf(p2, idx);
                    if (r < 0 || r >= (int)p2.exprs.size()) return;
                    const auto dk = resolveName(p2.exprs[(size_t)r], fid);
                    if (!dk.first && !dk.second.empty()) writtenSlotKeys.insert(dk.second);
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        if (isLocalish(vs.binding) && vs.slot >= 0) {
                            const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                            if (ow >= 0) writtenSlotKeys.insert(slotKeyOf(fid, ow, vs.slot));
                        }
                    }
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0) noteWrittenExpr(pf2, fid, e.a);
                        else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteWrittenExpr(pf2, fid, e.a);
                    }
                    for (const CallSite& cs : pf2.calls) {
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        if (cs.targetFile >= filePathsSize()) continue;
                        const ParsedFile& tf = sys->file(sys->filePaths()[(size_t)cs.targetFile]).parsed;
                        if (cs.targetFunc >= (int)tf.functions.size()) continue;
                        const FunctionDecl& fnT2 = tf.functions[(size_t)cs.targetFunc];
                        // 出参写：调用点实参解析（exprIndex 形态在 exprs 中另行覆盖）
                        if (cs.exprIndex >= 0 && cs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ce = pf2.exprs[(size_t)cs.exprIndex];
                            for (size_t j = 0; j < ce.args.size(); ++j) {
                                const int pi = j < ce.callArgParams.size() ? ce.callArgParams[j] : -1;
                                if (pi >= 0 && pi < (int)fnT2.params.size() && fnT2.params[(size_t)pi].output)
                                    noteWrittenExpr(pf2, fid, ce.args[j]);
                            }
                        }
                    }
                    for (const Stmt& st : pf2.stmts) {
                        if (st.kind == StmtKind::DestructureStmt)
                            for (const int ni : st.destructureNames) noteWrittenExpr(pf2, fid, ni);
                        else if (st.kind == StmtKind::DeleteStmt || st.kind == StmtKind::BindStmt)
                            noteWrittenExpr(pf2, fid, st.expr);
                    }
                }
            }
            // 函数签名：输入取实参并集，输出取体内赋值并集
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    FnSig sig;
                    const int np = (int)fn.params.size();
                    sig.inKinds.assign((size_t)np, CellKind::Dyn);
                    sig.inAlias.assign((size_t)np, 0);
                    for (int pi = 0; pi < np; ++pi) {
                        if (fn.params[(size_t)pi].output) continue;
                        const auto it2 = paramIn.find(slotKeyOf(fid, fi, pi));
                        const CellInfo ci2 = it2 == paramIn.end() ? CellInfo{} : promote(it2->second);
                        // 字符串/字节参数格内无长度元数据时借入读需内联定长信息，暂不别名（见 beginFunc 信息叠加面）
                        if (ci2.kind != CellKind::I64 && ci2.kind != CellKind::F64 && ci2.kind != CellKind::Bool &&
                            ci2.kind != CellKind::I32 && ci2.kind != CellKind::I128 && ci2.kind != CellKind::F32 &&
                            ci2.kind != CellKind::Tuple) continue;
                        if (writtenSlotKeys.count(slotKeyOf(fid, fi, pi))) continue;
                        sig.inAlias[(size_t)pi] = 1;
                    }
                    sig.outKinds.assign((size_t)np, CellKind::Dyn);
                    sig.inTypes.assign((size_t)np, "");
                    sig.outTypes.assign((size_t)np, "");
                    sig.inShapes.assign((size_t)np, TupleShape{});
                    sig.outShapes.assign((size_t)np, TupleShape{});
                    for (int pi = 0; pi < np; ++pi) {
                        if (fn.params[(size_t)pi].output) {
                            const auto it = slots.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci = it == slots.end() ? CellInfo{} : promote(it->second);
                            if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                            sig.outKinds[(size_t)pi] = ci.kind;
                            sig.outTypes[(size_t)pi] = ci.typeName;
                            sig.outShapes[(size_t)pi] = ci.shape;
                        } else {
                            const auto it = paramIn.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci = it == paramIn.end() ? CellInfo{} : promote(it->second);
                            if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                            sig.inKinds[(size_t)pi] = ci.kind;
                            sig.inTypes[(size_t)pi] = ci.typeName;
                            sig.inShapes[(size_t)pi] = ci.shape;
                        }
                    }
                    const long long key = ((long long)fid << 32) | (unsigned int)fi;
                    fnSigByKey[key] = sig;
                    fnSigBySym[functionSymbol(*sys, fid, fi)] = sig;
                }
            }
            // 输出参数格相容性：签名原生输出与实参格必须同型，不合者降级动态格/签名
            const auto infoKeyOf = [this](bool isCell, const std::string& key) -> std::string {
                if (key.empty()) return "?";
                if (isCell) {
                    const auto it = cellInfoBySym.find(key);
                    if (it == cellInfoBySym.end()) return "dyn";
                    return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
                }
                const auto it = slotInfoByKey.find(key);
                if (it == slotInfoByKey.end()) return "dyn";
                return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
            };
            for (int round = 0; round < 4; ++round) {
                bool changed = false;
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                        FnSig& sig = fnSigByKey[((long long)cs.targetFile << 32) | (unsigned int)cs.targetFunc];
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                            if (pi < 0 || pi >= (int)fnT.params.size() || !fnT.params[(size_t)pi].output) continue;
                            const int ai = e.args[j];
                            if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                            const Expr& ae = pf2.exprs[(size_t)ai];
                            if (ae.kind != ExprKind::Name) continue;
                            const auto dk = resolveName(ae, fid);
                            if (dk.second.empty()) continue;
                            CellInfo outInfo;
                            outInfo.kind = sig.outKinds[(size_t)pi];
                            outInfo.typeName = sig.outTypes[(size_t)pi];
                            outInfo.shape = sig.outShapes[(size_t)pi];
                            const std::string want = std::to_string((int)outInfo.kind) + ":" + outInfo.typeName + ":" + shapeSigOf(outInfo.shape);
                            if (infoKeyOf(dk.first, dk.second) == want) continue;
                            if (outInfo.kind != CellKind::Dyn) {
                                sig.outKinds[(size_t)pi] = CellKind::Dyn;
                                sig.outTypes[(size_t)pi] = "";
                                sig.outShapes[(size_t)pi] = TupleShape{};
                                changed = true;
                            }
                            // 实参格与（降级后的）签名不合 → 实参格动态化
                            if (infoKeyOf(dk.first, dk.second) != want || outInfo.kind == CellKind::Dyn) {
                                CellInfo dyn;
                                if (dk.first) cellInfoBySym[dk.second] = dyn;
                                else slotInfoByKey[dk.second] = dyn;
                                changed = true;
                            }
                        }
                    }
                }
                if (!changed) break;
            }
            // 捕获集（04 篇 4.3）：内层函数实际引用到的外层槽（属主 != 自身）为直接捕获；
            // 调用边固定点上传：F 调 G 时，G 的捕获中属主位于 F 的 enclosing 链上的槽并入 F（转发）。
            {
                std::map<long long, std::set<std::pair<int, int>>> capSets;
                const auto keyOf2 = [](int fid, int fi) { return ((long long)fid << 32) | (unsigned int)fi; };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        auto& set = capSets[keyOf2(fid, fi)];
                        for (const Expr& e : pf2.exprs) {
                            if (e.encFunc != fi || e.bindParam < 0 || !isLocalish(e.bindKind)) continue;
                            const int ow = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                            if (ow >= 0 && ow != fi) set.insert({ow, e.bindParam});
                        }
                        for (const VarStmt& vs : pf2.variables) {
                            if (vs.enclosingFunc != fi) continue;
                            if (isLocalish(vs.binding) && vs.slot >= 0) {
                                const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                                if (ow >= 0 && ow != fi) set.insert({ow, vs.slot});
                            }
                            if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0) {
                                const int vo = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                                if (vo >= 0 && vo != fi) set.insert({vo, vs.valueSlot});
                            }
                        }
                    }
                }
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (int fid = 0; fid < filePathsSize(); ++fid) {
                        const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                        for (const CallSite& cs : pf2.calls) {
                            if (cs.targetFile != fid || cs.targetFunc < 0 || cs.enclosingFunc < 0) continue;
                            if (cs.targetFunc >= (int)pf2.functions.size() || cs.enclosingFunc >= (int)pf2.functions.size()) continue;
                            const int F = cs.enclosingFunc;
                            auto& dst = capSets[keyOf2(fid, F)];
                            for (const auto& pr : capSets[keyOf2(fid, cs.targetFunc)]) {
                                const int A = pr.first;
                                if (A == F) continue;
                                bool onChain = false;
                                for (int x = pf2.functions[(size_t)F].parentFunc; x >= 0 && x < (int)pf2.functions.size();
                                     x = pf2.functions[(size_t)x].parentFunc)
                                    if (x == A) { onChain = true; break; }
                                if (onChain && dst.insert(pr).second) grew = true;
                            }
                        }
                    }
                }
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        std::vector<CaptureInfo> v;
                        for (const auto& pr : capSets[keyOf2(fid, fi)]) {
                            CaptureInfo ci;
                            ci.owner = pr.first;
                            ci.slot = pr.second;
                            const auto it = slotInfoByKey.find(slotKeyOf(fid, pr.first, pr.second));
                            const CellInfo inf = it == slotInfoByKey.end() ? CellInfo{} : it->second;
                            v.push_back(ci);
                        }
                        if (!v.empty()) {
                            capturesByKey[keyOf2(fid, fi)] = v;
                            capturesBySym[functionSymbol(*sys, fid, fi)] = v;
                        }
                    }
                }
            }

        }

        Emitter::CellInfo Emitter::promote(const Acc& a) {
                CellInfo info;
                if (a.bad || !a.hasAssign || a.types.size() != 1) return info;
                const std::string tn = normalizeTypeName(*a.types.begin());
                for (const std::string& rt : a.readTypes)
                    if (normalizeTypeName(rt) != tn) return info;
                if (tn == "tuple") {
                    std::set<std::string> sigs;
                    TupleShape one;
                    for (const TupleShape& sh : a.shapes) {
                        if (sigs.insert(shapeSigOf(sh)).second) one = sh;
                    }
                    if (sigs.size() != 1) return info;
                    for (const std::string& et : one.elemTypes)
                        if (!isPlainNativeType(et) || et == "tuple") return info;
                    return tupleInfo(one);
                }
                if (!isPlainNativeType(tn)) return info;
                info = infoForType(tn);
                // 内容恒定已知字符串按字节数内联存放、末尾无 \0（08 篇：编译期已知字面量长度
                // 非运行时元数据）；长度编译期不可决定者末尾必带 \0——包括末尾变量，
                // 不得靠栈底/RSP 位置定长（后端优化与寄存器溢出会破坏位置假设）
                if (tn == "string" && !a.strInlineBad && a.inlineLen > 0) info.inlineLen = a.inlineLen;
                else if (tn == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) info.inlineLen = a.bytesInlineLen;
                else if (tn == "string") info.nulTerm = true;
                return info;
            }


        Emitter::CellInfo Emitter::sigInfoOf(const long long key, bool output, int pi) {
            CellInfo info;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return info;
            const FnSig& s = it->second;
            if (output) {
                if (pi < 0 || pi >= (int)s.outKinds.size()) return info;
                info.kind = s.outKinds[(size_t)pi]; info.typeName = s.outTypes[(size_t)pi]; info.shape = s.outShapes[(size_t)pi];
            } else {
                if (pi < 0 || pi >= (int)s.inKinds.size()) return info;
                info.kind = s.inKinds[(size_t)pi]; info.typeName = s.inTypes[(size_t)pi]; info.shape = s.inShapes[(size_t)pi];
            }
            return info;
        }

        bool Emitter::sigIsNativeAbi(const long long key, const FunctionDecl& fn) {
            if (fn.params.empty()) return false;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return false;
            const FnSig& s = it->second;
            for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                const CellKind k = fn.params[pi].output ? s.outKinds[pi] : s.inKinds[pi];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool Emitter::sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn) {
            if (fn.params.empty()) return false;
            const auto it = fnSigBySym.find(sym);
            if (it == fnSigBySym.end()) return false;
            const FnSig& sg = it->second;
            if (sg.inKinds.size() != fn.params.size()) return false;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                const CellKind k = fn.params[i].output ? sg.outKinds[i] : sg.inKinds[i];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool Emitter::isInt64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "int-64";
        }

        bool Emitter::isFloat64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "float-64";
        }

        bool Emitter::isStringTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "string";
        }

        bool Emitter::isBytesTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bytes";
        }

        bool Emitter::isBoolTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bool";
        }

        std::string Emitter::singleTypeOf(int ix) const {
            if (!pf || ix < 0 || ix >= (int)pf->exprs.size()) return "";
            const std::vector<std::string>& ts = pf->exprs[(size_t)ix].typeSet;
            return ts.size() == 1 ? normalizeTypeName(ts[0]) : std::string();
        }

    }  // namespace detail
}  // namespace rp::cli
