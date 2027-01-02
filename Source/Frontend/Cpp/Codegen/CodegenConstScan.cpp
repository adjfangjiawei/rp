// ConstEvaluator 定义：顺序扫描（seqApplyExpr/seqScan/topCallPollution；声明在 CodegenKindsInternal.h）。
#include "CodegenEmitter.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        // seqScan 顺序求值递归：原 std::function 递归 lambda 改成员函数，
        // 免逐调用类型擦除分发；函数体与调用点逐字一致（initRec 仅 doVar 用，不入本函数）。
        void ConstEvaluator::seqApplyExpr(const ParsedFile& pf2, int fid, int idx, bool definite) {
            if (idx < 0 || idx >= (int)pf2.exprs.size()) return;
            if (pf2.exprs[(size_t)idx].dead) return;  // 死表达式不参与顺序求值
            const Expr& e = pf2.exprs[(size_t)idx];
            if (e.kind == ExprKind::Assign) {
                seqApplyExpr(pf2, fid, e.b, definite);
                if (e.a < 0 || e.a >= (int)pf2.exprs.size()) return;
                const Expr& tgt = pf2.exprs[(size_t)e.a];
                if (tgt.kind == ExprKind::Name) {
                    const auto dk = resolveName(tgt, fid);
                    if (!dk.first || dk.second.empty()) return;
                    Rec r;
                    if (definite && evalExpr(pf2, fid, e.b, r)) { this->st.curVal[dk.second] = r; noteWrite(dk.second); noteWriteAny(dk.second, fid); }
                    else {
                        this->st.curVal.erase(dk.second); noteErase(dk.second);
                        if (definite) noteWriteAny(dk.second, fid);  // 不可评定写：运行期值存在（非常量）
                        else noteEraseF(dk.second);                   // 条件写：值不确定
                    }
                } else if (tgt.a >= 0 && tgt.a < (int)pf2.exprs.size()) {
                    const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                    if (dk.first && !dk.second.empty()) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                }
                return;
            }
            if (e.kind == ExprKind::ArrowSeg) {
                seqApplyExpr(pf2, fid, e.b, definite);
                if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                    const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                    if (dk.first && !dk.second.empty()) {
                        // 性能纪律：确定上下文的箭头写与确定赋值同等准入（noteWriteAny），禁止无条件污染（旧口径一律 noteEraseF，
                        // 使 ↑/↓ 计数格永久退出直传域——已删除）；顺序值可评定时同步 ±delta，不可评定时仅顺序值失效、准入保留。
                        // 非确定上下文（条件体）仍污染：汇合点无 phi，直传值会跨臂冒充。
                        // 准入限单类型整型 Name 目标：字符串箭头的重复视图/补丁路径按格缓冲发射（GEP 基址），
                        // 直传域零存储格无缓冲可指——该形态保留污染是构成性正确下界（指名来源），与整型计数格无关
                        const Expr& te = pf2.exprs[(size_t)e.a];
                        const bool intNameTarget = te.kind == ExprKind::Name && te.typeSet.size() == 1 &&
                            te.typeSet[0].rfind("int-", 0) == 0;
                        if (!definite || !intNameTarget) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                        else {
                            bool synced = false;
                            const auto cvIt = this->st.curVal.find(dk.second);
                            if (cvIt != this->st.curVal.end() && cvIt->second.bk == BasicKind::Int &&
                                (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93")) {
                                __int128 dv = 1, ov = 0;
                                bool dvOk = true;
                                if (e.b >= 0) { Rec rv; dvOk = evalExpr(pf2, fid, e.b, rv) && rv.bk == BasicKind::Int && toI128(rv, dv); }
                                if (dvOk && toI128(cvIt->second, ov)) {
                                    Rec nr = cvIt->second;
                                    nr.intText = strI128(e.arrowRun == "\xE2\x86\x91" ? ov + dv : ov - dv);
                                    this->st.curVal[dk.second] = nr;
                                    synced = true;
                                }
                            }
                            if (!synced) { this->st.curVal.erase(dk.second); noteErase(dk.second); }
                            noteWrite(dk.second);
                            noteWriteAny(dk.second, fid);
                        }
                    }
                }
                return;
            }
            if (e.kind == ExprKind::Name) {
                const auto dk = resolveName(e, fid);
                if (dk.first && !dk.second.empty()) {
                    if (this->st.curVal.count(dk.second)) noteRead(dk.second, fid);
                    else { noteRead(dk.second, fid); noteErase(dk.second); }  // 未定值读：污染该键
                }
                return;
            }
            seqApplyExpr(pf2, fid, e.a, definite);
            seqApplyExpr(pf2, fid, e.b, definite);
            for (const int ai : e.args) seqApplyExpr(pf2, fid, ai, definite);
        }

        void ConstEvaluator::seqScan() {
            // 顺序扫描: 按顶层语句执行序求值 (后写覆盖前写), 结果存 initRec 供单写格零存储判定;
            // 条件语句体内的写一律抹除当前值, 函数体内的读写已在上文 bad 扫描中排除
            std::unordered_map<std::string, Rec> initRec;
            {
                for (int fid = 0; fid < em.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em.sys->file(em.sys->filePaths()[(size_t)fid]).parsed;
                    // 统一事件序：与 emitModuleTopInit 同序合并顶层变量事件与顶层语句事件。
                    // 顶层变量（如 a=100）不走 pf.stmts、单独按变量事件发射，旧扫描漏之，单写常量格永不入表（initRec=0 根因）。
                    const auto keyOf = [&](int blockId) {
                        const auto it = pf2.blockPrios.find(blockId);
                        return it == pf2.blockPrios.end() ? 1e100 : it->second;
                    };
                    std::unordered_set<int> stmtVarIdx;
                    for (const Stmt& st0 : pf2.stmts)
                        if ((st0.kind == StmtKind::VarDeclStmt || st0.kind == StmtKind::UniqueStmt) && st0.varIndex >= 0)
                            stmtVarIdx.insert(st0.varIndex);
                    struct Ev { double prio; int line; int col; int kind; int idx; int seq; };
                    std::vector<Ev> evs;
                    int seq = 0;
                    for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                        const VarStmt& vs = pf2.variables[(size_t)vi];
                        if (vs.enclosingFunc >= 0 || vs.binding == VarBinding::Unresolved) continue;
                        if (stmtVarIdx.count(vi)) continue;  // 已有对应语句的变量随语句处理（含条件内抹除）
                        if (vs.form == VarForm::ImportBind && vs.binding != VarBinding::TrueGlobal &&
                            !(vs.valueKind != VarValueKind::NoneLit && vs.binding == VarBinding::BlockGlobal)) continue;
                        evs.push_back({keyOf(vs.blockId), vs.location.line, vs.location.col, 2, vi, seq++});
                    }
                    for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                        const Stmt& st = pf2.stmts[(size_t)si];
                        if (st.enclosingFunc >= 0) continue;
                        evs.push_back({keyOf(st.blockId), st.location.line, st.location.col, 0, si, seq++});
                    }
                    std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
                        if (a.prio != b.prio) return a.prio < b.prio;
                        if (a.line != b.line) return a.line < b.line;
                        if (a.col != b.col) return a.col < b.col;
                        return a.seq < b.seq;
                    });
                    const auto doVar = [&](int vi) {
                        const VarStmt& vs = pf2.variables[(size_t)vi];
                        if (vs.form == VarForm::ExternDecl) return;
                        const auto dk = dstOfVar(vs, fid);
                        if (!dk.first || dk.second.empty()) return;
                        st.globalKeys.insert(dk.second);
                        if (vs.addrDeadInit) return;  // 死初值不发射、不改格：顺序当前值保持不变
                        if (vs.addrAliased || vs.addrBind) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); return; }
                        Rec r;
                        if (evalVar(vs, fid, r)) {
                            r.fileId = fid;
                            this->st.curVal[dk.second] = r;
                            noteWrite(dk.second);
                            noteWriteAny(dk.second, fid);
                            if (!initRec.count(dk.second)) initRec[dk.second] = r;
                        } else { this->st.curVal.erase(dk.second); noteErase(dk.second); noteWriteAny(dk.second, fid); }
                    };
                    // Bind/Delete/Destructure 只写其指名目标格——按目标格定向失效（性能纪律：禁因一语句整批清空全部格的
                    // 顺序值与直传准入；目标不可分辨（名字无顶层声明记录/解构目标解析不出）时才整批失效，来源=目标不可分辨）。
                    const auto eraseNamedTargets = [&](const Stmt& st2) {
                        std::set<std::string> keys;
                        bool unresolvedT = false;
                        if (st2.kind == StmtKind::DestructureStmt) {
                            for (const int tn : st2.destructureNames) {
                                if (tn < 0 || tn >= (int)pf2.exprs.size()) { unresolvedT = true; continue; }
                                const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                                if (dk.second.empty()) unresolvedT = true; else keys.insert(dk.second);
                            }
                            if (st2.destructureNames.empty()) unresolvedT = true;
                        } else {
                            const std::string& nm = st2.kind == StmtKind::DeleteStmt ? st2.deleteName : st2.bindName;
                            if (nm.empty()) unresolvedT = true;
                            for (const VarStmt& vs : pf2.variables) {
                                if (vs.name != nm || vs.lhsParts.size() != 1 || vs.enclosingFunc >= 0) continue;
                                const auto dk = dstOfVar(vs, fid);
                                if (!dk.second.empty()) keys.insert(dk.second);
                            }
                            if (keys.empty()) unresolvedT = true;
                        }
                        if (unresolvedT) {
                            Emitter::dynGone<void>("slowpath-named-target-unresolved");  // 慢路径桩：Bind/Delete/Destructure 目标不可分辨才整批失效，命中即崩溃
                            for (const auto& kv2 : this->st.curVal) { noteErase(kv2.first); noteEraseF(kv2.first); }
                            this->st.curVal.clear();
                            return;
                        }
                        for (const std::string& k : keys) { this->st.curVal.erase(k); noteErase(k); noteEraseF(k); }
                    };
                    std::unordered_set<int> skipStmts;
                    for (const Ev& ev : evs) {
                        if (ev.kind == 2) { doVar(ev.idx); continue; }
                        const int si = ev.idx;
                        if (skipStmts.count(si)) continue;
                        const Stmt& st = pf2.stmts[(size_t)si];
                        if (st.dead) continue;  // 死语句不发射、不入顺序求值
                        if (st.kind == StmtKind::IfStmt || st.kind == StmtKind::WhileStmt || st.kind == StmtKind::SwitchStmt) {
                            seqApplyExpr(pf2, fid, st.cond, false);
                            const int send = stmtSpanEnd(pf2.stmts, si);
                            const bool isWhile = st.kind == StmtKind::WhileStmt;
                            // 性能纪律：While 体直属语句按确定写准入（正确性由发射侧环头/出口擦直传条目 + 环携带格写点强制落格保证），
                            // 不再整段按条件写污染；内嵌 If/Switch 体内写仍污染（汇合无 phi）；嵌套 While 体同属直属层（其自身环头擦除兜底）。
                            // 体内 VarDecl 声明格逐轮重初始化、常驻身份在直传域会跨轮冒充，该单点保留污染（指名来源的例外）。
                            const long long seqBeforeLoop = this->st.seqCtr;
                            int innerUntil = -1;
                            for (int sj = si + 1; sj < send && sj < (int)pf2.stmts.size(); ++sj) {
                                const Stmt& ss = pf2.stmts[(size_t)sj];
                                if (ss.dead) { skipStmts.insert(sj); continue; }  // 死语句不抹除顺序值
                                if (ss.kind == StmtKind::IfStmt || ss.kind == StmtKind::SwitchStmt)
                                    innerUntil = std::max(innerUntil, stmtSpanEnd(pf2.stmts, sj) - 1);
                                const bool defHere = isWhile && sj > innerUntil;
                                if ((ss.kind == StmtKind::VarDeclStmt || ss.kind == StmtKind::UniqueStmt) &&
                                    ss.varIndex >= 0 && ss.varIndex < (int)pf2.variables.size()) {
                                    const auto dk = dstOfVar(pf2.variables[(size_t)ss.varIndex], fid);
                                    if (dk.first && !dk.second.empty()) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                                }
                                if (ss.expr >= 0) seqApplyExpr(pf2, fid, ss.expr, defHere);
                                if (ss.kind == StmtKind::BindStmt || ss.kind == StmtKind::DeleteStmt || ss.kind == StmtKind::DestructureStmt) eraseNamedTargets(ss);
                                skipStmts.insert(sj);
                            }
                            if (isWhile) {
                                // 循环后顺序值不可知（趟数不定）：体内写过的格抹除顺序值，并登记环携带集供发射侧强制落格
                                for (const auto& kv3 : this->st.fwdLastWriteSeq)
                                    if (kv3.second > seqBeforeLoop) { this->st.fwdLoopWritten.insert(kv3.first); this->st.curVal.erase(kv3.first); }
                            }
                            continue;
                        }
                        if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                            st.varIndex >= 0 && st.varIndex < (int)pf2.variables.size()) {
                            doVar(st.varIndex);
                            continue;
                        if (st.kind == StmtKind::BindStmt || st.kind == StmtKind::DeleteStmt || st.kind == StmtKind::DestructureStmt) {
                        if (st.expr >= 0) seqApplyExpr(pf2, fid, st.expr, true);
                        eraseNamedTargets(st);
                        continue;
                        }
                        }
                        if (st.expr >= 0) seqApplyExpr(pf2, fid, st.expr, true);
                    }
                }
            }
        }

        void ConstEvaluator::topCallPollution() {
            // 顶层调用（emitModuleTopInit 调用事件）的实参读不走语句扫描：读到过的键一律污染（保守拒绝）
            for (int fid = 0; fid < em.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em.sys->file(em.sys->filePaths()[(size_t)fid]).parsed;
                std::function<void(int, int)> scanReads;
                scanReads = [&](int idx, int depth) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size() || depth > 64) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Name) {
                        const auto dk = resolveName(e, fid);
                        if (dk.first && !dk.second.empty()) { Emitter::dynGone<void>("slowpath-topcall-arg-read"); noteErase(dk.second); }  // 慢路径桩：顶层调用实参读污染常量域，命中即崩溃
                        return;
                    }
                    scanReads(e.a, depth + 1);
                    scanReads(e.b, depth + 1);
                    for (const int ai : e.args) scanReads(ai, depth + 1);
                };
                for (const CallSite& cs : pf2.calls) {
                    if (cs.enclosingFunc >= 0 || cs.exprIndex < 0) continue;
                    scanReads(cs.exprIndex, 0);
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli
