#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
// 字面量来源跟踪表维护（LiteralSourceEmitter）：写点登记、分支/循环汇合、头 phi 与物化。
// 资格判定（Emitter::litEligible/litComputeEligible）在 LiteralSource.cpp。
#include "LiteralSource.h"

#include <set>
#include <utility>

namespace rp::cli {
    namespace detail {

        void LiteralSourceEmitter::noteStoreTypedStr(const std::string& ptr, const Emitter::TVal& val, int valExpr) {
            auto& mp = em_.litSourceState.byPtr;
            mp.erase(ptr);  // 本次写入先失效，登记成功才重新入表
            if (!em_.pf || valExpr < 0 || valExpr >= (int)em_.pf->exprs.size()) return;
            std::string text;
            if (ValueEmitter(em_).constStringOfExpr(valExpr, text)) {
                if (val.kind != CellKind::Str) return;
                const std::string pp = ValueEmitter(em_).extractField("%rp.Str", val.v, 0);
                LiteralSourceState::Entry en;
                en.ptr = pp;
                en.len = (long long)text.size();
                en.syms.insert(LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, text, false));  // 池符号登记（指针比较门禁）
                mp.emplace(ptr, en);
                return;
            }
            const Expr& ae = em_.pf->exprs[(size_t)valExpr];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string src = ValueEmitter(em_).addrOfName(ae);
                const auto it = mp.find(src);
                if (it != mp.end()) mp.emplace(ptr, it->second);  // 同内容拷贝：来源同指针有效
            }
        }

        void LiteralSourceEmitter::erasePtr(const std::string& ptr) { em_.litSourceState.byPtr.erase(ptr); }

        void LiteralSourceEmitter::clearAll() { em_.litSourceState.byPtr.clear(); }

        namespace {
            const LiteralSourceState::Entry* findEntry(const LiteralSourceState& s, const std::string& k) {
                const auto it = s.byPtr.find(k);
                return it == s.byPtr.end() ? nullptr : &it->second;
            }
        }  // namespace

        void LiteralSourceEmitter::mergeIf(const LiteralSourceState& pre, const LiteralSourceState& thenSt,
                                           const LiteralSourceState* elseSt, const std::string& blkThenEnd,
                                           const std::string& blkElseEnd, const std::string& blkPre) {
            const bool hasElse = elseSt != nullptr;
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& kv : thenSt.byPtr) keys.insert(kv.first);
            if (elseSt) for (const auto& kv : elseSt->byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                const LiteralSourceState::Entry* thE = findEntry(thenSt, k);
                if (!thE) thE = preE;
                const LiteralSourceState::Entry* elE = preE;
                if (hasElse) {
                    elE = findEntry(*elseSt, k);
                    if (!elE) elE = preE;
                }
                if (thE && elE && thE->same(*elE)) { out.byPtr.emplace(k, *thE); continue; }
                if (thE && elE && thE->len == elE->len && thE->len >= 0) {
                    const std::string ph = em_.fresh();
                    if (hasElse)
                        em_.line(ph + " = phi ptr [ " + thE->ptr + ", %" + blkThenEnd + " ], [ " + elE->ptr + ", %" + blkElseEnd + " ]");
                    else
                        em_.line(ph + " = phi ptr [ " + preE->ptr + ", %" + blkPre + " ], [ " + thE->ptr + ", %" + blkThenEnd + " ]");
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = thE->len;
                    en.syms = thE->syms;
                    en.syms.insert(elE->syms.begin(), elE->syms.end());
                    out.byPtr.emplace(k, en);
                } else { Emitter::dynGone<void>("slowpath-lit-merge-if-drop"); }  // 慢路径桩：分支汇合条目不一致/长度不一致丢弃来源登记
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::mergeSwitch(const LiteralSourceState& pre,
                                               const std::vector<LiteralSourceState>& ends,
                                               const std::vector<std::string>& endBlocks,
                                               const std::string& blkNoMatch) {
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& st : ends) for (const auto& kv : st.byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                bool allSame = preE != nullptr;
                bool allLen = preE != nullptr;
                const LiteralSourceState::Entry* firstE = preE;
                std::vector<const LiteralSourceState::Entry*> vals;
                vals.reserve(ends.size());
                for (const auto& st : ends) {
                    const LiteralSourceState::Entry* e = findEntry(st, k);
                    if (!e) e = preE;
                    vals.push_back(e);
                    if (!e) { allSame = false; allLen = false; continue; }
                    if (!firstE) firstE = e;
                    if (!e->same(*firstE)) allSame = false;
                    if (e->len != firstE->len || e->len < 0) allLen = false;
                }
                if (allSame && firstE) { out.byPtr.emplace(k, *firstE); continue; }
                if (allLen && preE && firstE) {
                    const std::string ph = em_.fresh();
                    std::string inc = "[ " + preE->ptr + ", %" + blkNoMatch + " ]";
                    for (size_t i = 0; i < vals.size(); ++i)
                        inc += ", [ " + vals[i]->ptr + ", %" + endBlocks[i] + " ]";
                    em_.line(ph + " = phi ptr " + inc);
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = firstE->len;
                    for (const LiteralSourceState::Entry* ve : vals) en.syms.insert(ve->syms.begin(), ve->syms.end());
                    out.byPtr.emplace(k, en);
                } else { Emitter::dynGone<void>("slowpath-lit-merge-switch-drop"); }  // 慢路径桩：switch 汇合条目不一致/长度不一致丢弃来源登记
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::restoreDropChanged(const LiteralSourceState& saved) {
            const LiteralSourceState cur = em_.litSourceState;
            em_.litSourceState = saved;
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto cit = cur.byPtr.find(it->first);
                if (cit == cur.byPtr.end() || !cit->second.same(it->second)) { Emitter::dynGone<void>("slowpath-lit-inline-dropchanged"); it = mp.erase(it); }  // 慢路径桩：内联体改变/缺失的来源条目恢复调用方状态时丢弃
                else ++it;
            }
        }

        void LiteralSourceEmitter::intersectWith(const LiteralSourceState& o) {
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto oit = o.byPtr.find(it->first);
                if (oit == o.byPtr.end() || !oit->second.same(it->second)) { Emitter::dynGone<void>("slowpath-lit-intersect-drop"); it = mp.erase(it); }  // 慢路径桩：switch 汇合取交丢弃不一致来源条目
                else ++it;
            }
        }


        void LiteralSourceEmitter::scanLoopWritten(int begin, int end, std::unordered_set<std::string>& written, bool& blanket) {
            written.clear();
            blanket = false;
            if (!em_.pf || begin < 0 || end <= begin) { Emitter::dynGone<void>("slowpath-lit-loop-range"); return; }
            std::unordered_set<int> seen;
            std::vector<int> stack;
            // delete/bind 按目标名定位声明格计入写集（同名多记录全部入集，过近似安全）；解构按目标表达式归属。
            // blanket 只剩两类指名来源：体内调用（可写任意全局格）与目标无法归属到格的写入。
            const auto resolveNamePtrs = [&](const std::string& nm, std::unordered_set<std::string>& out) -> bool {
                bool any = false;
                for (const VarStmt& vs : em_.pf->variables) {
                    if (vs.name != nm || vs.lhsParts.size() != 1) continue;
                    std::string tp;
                    if (isLocalish(vs.binding)) tp = em_.ptrOfLocalish(vs.ownerFunc, vs.slot);
                    else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                             vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                        const std::string cn = !vs.cellName.empty() ? vs.cellName : vs.name;
                        tp = LiteralEmitter(em_).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, cn, vs.enclosingFunc);
                    }
                    if (!tp.empty()) { out.insert(tp); any = true; }
                }
                return any;
            };
            for (int si = begin; si < end && si < (int)em_.pf->stmts.size(); ++si) {
                const Stmt& st = em_.pf->stmts[(size_t)si];
                if (st.kind == StmtKind::DeleteStmt) { if (!resolveNamePtrs(st.deleteName, written)) Emitter::dynGone<void>("slowpath-lit-loop-delete-target"); }
                else if (st.kind == StmtKind::BindStmt) { if (!resolveNamePtrs(st.bindName, written)) Emitter::dynGone<void>("slowpath-lit-loop-bind-target"); }
                else if (st.kind == StmtKind::DestructureStmt) {
                    for (const int tn : st.destructureNames) {
                        if (tn < 0 || tn >= (int)em_.pf->exprs.size()) { Emitter::dynGone<void>("slowpath-lit-loop-destructure-range"); continue; }
                        const std::string tp = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)tn]);
                        if (!tp.empty()) written.insert(tp); else Emitter::dynGone<void>("slowpath-lit-loop-destructure-target");
                    }
                }
                if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) && st.varIndex >= 0 && st.varIndex < (int)em_.pf->variables.size()) {
                    // 声明写（全局赋值语句即声明形态）：目标格计入写集，初值表达式入走查栈（目标格解析同资格扫描 walkVarDecl）
                    const VarStmt& vs = em_.pf->variables[(size_t)st.varIndex];
                    const bool isUnique = vs.unique || vs.heap;
                    std::string tp;
                    if (!vs.addrAliased) {
                        if (vs.form == VarForm::ImportBind) {
                            // 导入绑定目标即源格，按普通全局格路解析（同资格扫描）；源格身份不出才是 blanket 来源
                            if (vs.binding == VarBinding::Unresolved || vs.cellName.empty()) Emitter::dynGone<void>("slowpath-lit-loop-importbind-unresolved");
                            else {
                                tp = LiteralEmitter(em_).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, vs.cellName, vs.enclosingFunc);
                                if (tp.empty()) Emitter::dynGone<void>("slowpath-lit-loop-importbind-cell");
                            }
                        }
                        else if (vs.form == VarForm::ExternDecl) { /* 不写 */ }
                        else if (isLocalish(vs.binding)) tp = em_.ptrOfLocalish(vs.ownerFunc, vs.slot);
                        else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                 vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                            tp = LiteralEmitter(em_).cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
                        } else Emitter::dynGone<void>("slowpath-lit-loop-decl-binding");
                    }
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) stack.push_back(vs.exprIndex);
                    if (vs.addrTargetExpr >= 0) stack.push_back(vs.addrTargetExpr);
                    if (vs.addrAliased || vs.form == VarForm::ExternDecl) { /* 别名绑定/外部声明不写目标格 */ }
                    else if (isUnique || vs.addrBind) { if (!tp.empty()) written.insert(tp); else Emitter::dynGone<void>("slowpath-lit-loop-unique-target"); }
                    else if (!tp.empty()) written.insert(tp);
                    else Emitter::dynGone<void>("slowpath-lit-loop-decl-target");
                }
                if (st.expr >= 0) stack.push_back(st.expr);
                if (st.cond >= 0) stack.push_back(st.cond);
                while (!stack.empty()) {
                    int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= (int)em_.pf->exprs.size() || !seen.insert(ei).second) continue;
                    const Expr& e = em_.pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Call) Emitter::dynGone<void>("slowpath-lit-loop-call");  // 调用可能写全局：只标记不中断（写集须走完整体供抑制集/头 phi 判定）
                    auto noteTarget = [&](int tIdx) {
                        if (tIdx < 0 || tIdx >= (int)em_.pf->exprs.size()) { Emitter::dynGone<void>("slowpath-lit-loop-target-range"); return; }
                        const Expr& tg = em_.pf->exprs[(size_t)tIdx];
                        if (tg.kind == ExprKind::Name || tg.kind == ExprKind::DotIndex) {
                            const std::string ptr = ValueEmitter(em_).addrOfName(tg);
                            if (!ptr.empty()) written.insert(ptr); else Emitter::dynGone<void>("slowpath-lit-loop-target-unresolved");
                        } else Emitter::dynGone<void>("slowpath-lit-loop-target-form");
                    };
                    if (e.kind == ExprKind::Assign) noteTarget(e.a);
                    else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteTarget(e.a);
                    else if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Append && e.a >= 0) noteTarget(e.a);
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (int ai : e.args) stack.push_back(ai);
                }
            }
        }

        void LiteralSourceEmitter::clearLoopCarried(int begin, int end) {
            std::unordered_set<std::string> written;
            bool blanket = false;
            scanLoopWritten(begin, end, written, blanket);
            auto& mp = em_.litSourceState.byPtr;
            for (const auto& ptr : written) mp.erase(ptr);
            // blanket（体内调用）只清全局键：局部格条目调用写不到（finishUserCall 同口径只清全局），禁整表清空连坐
            if (blanket)
                for (auto it = mp.begin(); it != mp.end();)
                    it = (!it->first.empty() && it->first[0] == '@') ? mp.erase(it) : std::next(it);
        }

        LitLoopHead LiteralSourceEmitter::loopHeadBegin(int begin, int end, const std::string& blkPre) {
            LitLoopHead hi;
            std::unordered_set<std::string> written;
            scanLoopWritten(begin, end, written, hi.blanket);
            auto& mp = em_.litSourceState.byPtr;
            if (hi.blanket) { Emitter::dynGone<void>("slowpath-lit-head-blanket-materialize"); materializeEligible(); }  // 慢路径桩：整环 blanket 先全量物化资格条目（条件/体内缓冲读点取新鲜值）
            std::unordered_map<std::string, LiteralSourceState::Entry> preKeep;
            for (const std::string& k : written) {
                const auto it = mp.find(k);
                if (it != mp.end()) preKeep.emplace(k, it->second);
            }
            if (hi.blanket) { Emitter::dynGone<void>("slowpath-lit-head-blanket-clear"); mp.clear(); }  // 慢路径桩：整环 blanket 整表清空来源登记
            for (const std::string& k : written) {
                const bool isLocal = k.empty() || k[0] != '@';
                const auto pit = preKeep.find(k);
                const bool phiOk = pit != preKeep.end() && pit->second.len >= 0 && !pit->second.ptr.empty() &&
                                   LiteralEmitter(em_).litEligible(k) && (isLocal || !hi.blanket);
                if (phiOk) {
                    LitLoopHead::Phi ph;
                    ph.key = k;
                    ph.head = em_.fresh();
                    ph.uid = em_.litHeadPhiCtr++;
                    ph.irFrom = em_.ir.size();
                    ph.pre = pit->second;
                    em_.line(ph.head + " = phi ptr [ " + ph.pre.ptr + ", %" + blkPre + " ], [ @hpb" +
                             std::to_string(ph.uid) + "@, %@hpblk" + std::to_string(ph.uid) + "@ ]");
                    LiteralSourceState::Entry en;
                    en.ptr = ph.head;
                    en.len = ph.pre.len;
                    en.syms = ph.pre.syms;
                    mp[k] = en;  // 头前旧条目须被头 phi 条目覆盖（emplace 不覆盖已存在键）
                    hi.phis.push_back(std::move(ph));
                } else {
                    if (pit != preKeep.end()) { Emitter::dynGone<void>("slowpath-lit-head-phi-degraded"); }  // 慢路径桩：头前条目存在但不可成头 phi 而丢弃
                    mp.erase(k);
                    if (LiteralEmitter(em_).litEligible(k)) { Emitter::dynGone<void>("slowpath-lit-head-nolazy"); em_.litNoLazy.insert(k); }  // 慢路径桩：头 phi 不可行整环强制物化（抑制集环后由 emitWhile 恢复）
                }
            }
            return hi;
        }

        void LiteralSourceEmitter::loopBodyEntry(const LitLoopHead& hi) {
            auto& mp = em_.litSourceState.byPtr;
            if (hi.blanket) {
                Emitter::dynGone<void>("slowpath-lit-body-blanket");  // 慢路径桩：整环 blanket 体内入口整表清空重装
                mp.clear();
                for (const auto& ph : hi.phis) {  // blanket 时 phi 只含局部格（全局已退物化路径），整清后重装
                    LiteralSourceState::Entry en;
                    en.ptr = ph.head;
                    en.len = ph.pre.len;
                    en.syms = ph.pre.syms;
                    mp[ph.key] = en;
                }
                return;
            }
            // 非 blanket：头装入的 phi 条目若在条件求值期被调用失效（全局格 finishUserCall 整清），不重装、退缓冲
            for (const auto& ph : hi.phis) {
                const auto it = mp.find(ph.key);
                if (it != mp.end() && it->second.ptr != ph.head) { Emitter::dynGone<void>("slowpath-lit-body-phi-invalidated"); mp.erase(it); }  // 慢路径桩：头 phi 条目在条件期被调用失效退缓冲
            }
        }

        void LiteralSourceEmitter::loopHeadFinish(const LitLoopHead& hi) {
            const std::string blkBack = em_.curBlock;  // 回边发射前所在块（头 phi 后边前驱）
            auto& mp = em_.litSourceState.byPtr;
            for (const auto& ph : hi.phis) {
                std::string backVal;
                const auto it = mp.find(ph.key);
                if (it != mp.end() && it->second.len == ph.pre.len && !it->second.ptr.empty()) {
                    backVal = it->second.ptr;
                } else { Emitter::dynGone<void>("slowpath-lit-headback-buffer");  // 慢路径桩：资格扫描保证不发生（体内末条目同长必在）：退格缓冲指针保 IR 合法
                    const Emitter::CellInfo ci = StoreEmitter(em_).infoForPtr(ph.key);
                    const long long nn = ci.inlineLen >= 0 ? ci.inlineLen + (ci.inlineTerm ? 1 : 0) : 0;
                    backVal = em_.fresh();
                    em_.line(backVal + " = getelementptr inbounds [" + std::to_string(nn) + " x i8], ptr " + ph.key + ", i64 0, i64 0");
                }
                (void)em_.irReplaceFrom("[ @hpb" + std::to_string(ph.uid) + "@, %@hpblk" + std::to_string(ph.uid) + "@ ]",
                                        "[ " + backVal + ", %" + blkBack + " ]", ph.irFrom);
            }
        }

        bool LiteralSourceEmitter::isEligible(const std::string& ptr) { return LiteralEmitter(em_).litEligible(ptr); }

        void LiteralSourceEmitter::materializeEntry(const std::string& ptr, const LiteralSourceState::Entry& en) {
            const Emitter::CellInfo ci = StoreEmitter(em_).infoForPtr(ptr);
            if (ci.inlineLen < 0 || en.ptr.empty() || en.len < 0) { Emitter::dynGone<void>("slowpath-lit-materialize-skip"); return; }  // 慢路径桩：来源条目物化被静默跳过，缓冲与来源不一致
            if (en.len > 0) {
                const std::string mc = em_.fresh();
                em_.line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + en.ptr + ", i64 " + std::to_string(en.len) + ")");
            }
            if (en.len < ci.inlineLen) {
                const std::string gp0 = em_.fresh();
                em_.line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + std::to_string(en.len));
                const std::string ms = em_.fresh();
                em_.line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " + std::to_string(ci.inlineLen - en.len) + ")");
            }
        }

        void LiteralSourceEmitter::materializeEligible() {
            const auto snap = em_.litSourceState.byPtr;
            for (const auto& kv : snap)
                if (LiteralEmitter(em_).litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

        void LiteralSourceEmitter::materializeEligibleGlobals() {
            const auto snap = em_.litSourceState.byPtr;
            for (const auto& kv : snap)
                if (!kv.first.empty() && kv.first[0] == '@' && LiteralEmitter(em_).litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

    }  // namespace detail
}  // namespace rp::cli
