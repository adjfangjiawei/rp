#include "LiteralSource.h"

#include <set>
#include <utility>

// Emitter 方法定义：字面量来源跟踪（类声明在 LiteralSource.h，状态在 LiteralSourceState.h）。
// 比较读点在 StrCompare.cpp（emitCompare 的来源替代），本类只维护跟踪表与汇合纪律。

namespace rp::cli {
    namespace detail {

        void LiteralSourceEmitter::noteStoreTypedStr(const std::string& ptr, const Emitter::TVal& val, int valExpr) {
            auto& mp = em_.litSourceState.byPtr;
            mp.erase(ptr);  // 本次写入先失效，登记成功才重新入表
            if (!em_.pf || valExpr < 0 || valExpr >= (int)em_.pf->exprs.size()) return;
            std::string text;
            if (em_.constStringOfExpr(valExpr, text)) {
                if (val.kind != CellKind::Str) return;
                const std::string pp = em_.extractField("%rp.Str", val.v, 0);
                LiteralSourceState::Entry en;
                en.ptr = pp;
                en.len = (long long)text.size();
                en.syms.insert(em_.litSymFor(em_.fileId, 't', 0, text, false));  // 池符号登记（指针比较门禁）
                mp.emplace(ptr, en);
                return;
            }
            const Expr& ae = em_.pf->exprs[(size_t)valExpr];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string src = em_.addrOfName(ae);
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
                        tp = em_.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, cn, vs.enclosingFunc);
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
                        const std::string tp = em_.addrOfName(em_.pf->exprs[(size_t)tn]);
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
                                tp = em_.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, vs.cellName, vs.enclosingFunc);
                                if (tp.empty()) Emitter::dynGone<void>("slowpath-lit-loop-importbind-cell");
                            }
                        }
                        else if (vs.form == VarForm::ExternDecl) { /* 不写 */ }
                        else if (isLocalish(vs.binding)) tp = em_.ptrOfLocalish(vs.ownerFunc, vs.slot);
                        else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                 vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                            tp = em_.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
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
                            const std::string ptr = em_.addrOfName(tg);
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
                                   em_.litEligible(k) && (isLocal || !hi.blanket);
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
                    if (em_.litEligible(k)) { Emitter::dynGone<void>("slowpath-lit-head-nolazy"); em_.litNoLazy.insert(k); }  // 慢路径桩：头 phi 不可行整环强制物化（抑制集环后由 emitWhile 恢复）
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
                    const Emitter::CellInfo ci = em_.infoForPtr(ph.key);
                    const long long nn = ci.inlineLen >= 0 ? ci.inlineLen + (ci.inlineTerm ? 1 : 0) : 0;
                    backVal = em_.fresh();
                    em_.line(backVal + " = getelementptr inbounds [" + std::to_string(nn) + " x i8], ptr " + ph.key + ", i64 0, i64 0");
                }
                (void)em_.irReplaceFrom("[ @hpb" + std::to_string(ph.uid) + "@, %@hpblk" + std::to_string(ph.uid) + "@ ]",
                                        "[ " + backVal + ", %" + blkBack + " ]", ph.irFrom);
            }
        }

        bool LiteralSourceEmitter::isEligible(const std::string& ptr) { return em_.litEligible(ptr); }

        void LiteralSourceEmitter::materializeEntry(const std::string& ptr, const LiteralSourceState::Entry& en) {
            const Emitter::CellInfo ci = em_.infoForPtr(ptr);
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
                if (em_.litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

        void LiteralSourceEmitter::materializeEligibleGlobals() {
            const auto snap = em_.litSourceState.byPtr;
            for (const auto& kv : snap)
                if (!kv.first.empty() && kv.first[0] == '@' && em_.litEligible(kv.first)) materializeEntry(kv.first, kv.second);
        }

        bool Emitter::litEligible(const std::string& ptr) {
            if (!pf || ptr.empty()) return false;
            if (litEligByPf.find(pf) == litEligByPf.end()) litComputeEligible();
            const auto it = litEligByPf.find(pf);
            return it != litEligByPf.end() && it->second.count(ptr) > 0;
        }

        namespace {

            struct LitOcc {
                int seq = 0;
                int func = -1;
                int form = 2;         // 0=字面写 1=合格读 2=坏形态
                long long wlen = -1;  // 字面写长度
                int depth = 0;        // 顶层直属语句=0
            };
            struct LitWhileInfo { int thenLo = 1, thenHi = -1, condLo = 1, condHi = -1; int func = -1; bool isRange = false; };
            struct LitIfInfo { int thenLo = 1, thenHi = -1, elseLo = 1, elseHi = -1; bool hasElse = false; int func = -1; int condLo = 1, condHi = -1; };
            struct LitSwInfo { int lo = 1, hi = -1; };

            // 文件级资格扫描：按格 ptr 收集全部出现（写/读/坏形态）与控制区间，再逐格判规则。
            // 规则（任一违反即不合格——跳物化只对合格格生效，其余格走现状全物化）：
            // 全部写为同长字面量整体写；访问函数至多一个（顶层计 -1）；每函数首现为顶层直属字面写；
            // if 内写须双支齐写（单支写须条目确定到达 if 汇合点，见 entryGuaranteed）；switch 内禁写；
            // 函数内写过的格在他处禁读（被调方惰性写后调用方条目整清、缓冲陈旧；反向调用前物化保护）；
            // 写格循环：条件读与体内写前读须条目确定到达环头（头 phi 供数 / 不可行时抑制物化退缓冲），
            // 否则体内读只许首写后、条件禁读；嵌套禁写；非写循环体内读须条目确定到达。环后读禁
            // （出口丢弃条目后缓冲可陈旧）。range-for 走旧整清路径、不享确定到达放行。
            struct LitScan {
                Emitter& em;
                int seq = 0;
                bool unresolved = false;
                std::unordered_map<std::string, std::vector<LitOcc>> occ;
                std::vector<LitWhileInfo> whiles;
                std::vector<LitIfInfo> ifs;
                std::vector<LitSwInfo> sws;
                std::vector<int> callSeqs;  // 调用表达式序点（条目确定到达的杀手判定；len() 除外）

                std::string ptrOf(const Expr& e) {
                    std::string p = em.addrOfName(e);
                    // 名字表达无法归属到任何格（函数名/未绑定名）时整文件放弃资格——此处是唯一整文件放弃点，
                    // 来源=该名字本身不可归属；一切可归属的写/读一律按格记账（见 walkVarDecl/walkStmt 各路径）
                    if (p.empty()) { Emitter::dynGone<void>("slowpath-lit-name-unresolved"); unresolved = true; }  // 慢路径桩：名字不可归属到格才整文件放弃资格，命中即崩溃
                    return p;
                }
                void noteExpr(const std::string& ptr, int func, int form, long long wlen, int depth) {
                    if (ptr.empty()) return;
                    LitOcc o;
                    o.seq = seq++; o.func = func; o.form = form; o.wlen = wlen; o.depth = depth;
                    occ[ptr].push_back(o);
                }

                // 条目确定到达证明：同函数深度 0 字面写在 pos 前存在、且其后到 pos 前无杀手——
                // 全局格的调用（finishUserCall 整清；局部格调用保留）与写该格的先行循环（出口 restoreDropChanged 丢弃）。
                // 祖先循环 thenHi > pos 不算杀手。命中则头前/汇合点条目必在（mergeIf/mergeSwitch 对合格格保条目）。
                bool entryGuaranteed(const std::string& ptr, int func, int pos) {
                    const auto oit = occ.find(ptr);
                    if (oit == occ.end()) return false;
                    int best = -1;
                    for (const LitOcc& o : oit->second)
                        if (o.form == 0 && o.depth == 0 && o.func == func && o.seq < pos && o.seq > best) best = o.seq;
                    if (best < 0) return false;
                    if (!ptr.empty() && ptr[0] == '@')
                        for (int cs : callSeqs) if (cs > best && cs < pos) return false;
                    for (const LitWhileInfo& w : whiles)
                        if (w.isRange && pos >= w.thenLo && pos <= w.thenHi) return false;  // range 体入口整清条目，确定到达不跨界
                    for (const LitWhileInfo& w : whiles) {
                        if (w.thenHi <= best || w.thenHi >= pos) continue;
                        for (const LitOcc& o : oit->second)
                            if (o.form == 0 && o.seq > best && o.seq >= w.thenLo && o.seq <= w.thenHi) return false;
                    }
                    return true;
                }

                // ctx: 0=Other 1=CompareOperand 2=LenArg 3=CopyRead 4=ReturnRead（仅 direct 子节点合格）
                void walkExpr(int idx, int func, int depth, int ctx, bool direct) {
                    if (idx < 0 || idx >= (int)em.pf->exprs.size()) return;
                    const Expr& e = em.pf->exprs[(size_t)idx];
                    switch (e.kind) {
                        case ExprKind::Name:
                        case ExprKind::DotIndex: {
                            noteExpr(ptrOf(e), func, (ctx != 0 && direct) ? 1 : 2, -1, depth);
                            if (e.kind == ExprKind::DotIndex && e.a >= 0) walkExpr(e.a, func, depth, 0, false);
                            return;
                        }
                        case ExprKind::Index:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::Compare:
                            for (int ai : e.args) walkExpr(ai, func, depth, 1, true);
                            return;
                        case ExprKind::Call: {
                            if (e.parts.size() == 1 && e.parts[0] == "len" && e.args.size() == 1) {
                                walkExpr(e.args[0], func, depth, 2, true);
                                return;
                            }
                            callSeqs.push_back(seq++);
                            for (int ai : e.args) walkExpr(ai, func, depth, 0, false);
                            return;
                        }
                        case ExprKind::Binary:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::Unary:
                            walkExpr(e.a, func, depth, 0, false);
                            return;
                        case ExprKind::Assign:
                        case ExprKind::ArrowSeg:
                            walkExpr(e.a, func, depth, 0, false);
                            walkExpr(e.b, func, depth, 0, false);
                            return;
                        case ExprKind::ArrowChain:
                        case ExprKind::Tuple:
                            for (int ai : e.args) walkExpr(ai, func, depth, 0, false);
                            return;
                        default:
                            return;  // Literal
                    }
                }

                void walkRoot(int idx, int func, int depth) {
                    if (idx < 0 || idx >= (int)em.pf->exprs.size()) return;
                    const Expr& e = em.pf->exprs[(size_t)idx];
                    if (e.kind != ExprKind::Assign) { walkExpr(idx, func, depth, 0, false); return; }
                    const bool tgtName = e.a >= 0 && e.a < (int)em.pf->exprs.size() &&
                        (em.pf->exprs[(size_t)e.a].kind == ExprKind::Name || em.pf->exprs[(size_t)e.a].kind == ExprKind::DotIndex);
                    if (!tgtName) {
                        walkExpr(e.a, func, depth, 0, false);  // 下标写：基出现坏形态
                        walkExpr(e.b, func, depth, 0, false);
                        return;
                    }
                    const std::string tp = ptrOf(em.pf->exprs[(size_t)e.a]);
                    bool litWrite = false;
                    long long wl = -1;
                    if (e.b >= 0 && e.b < (int)em.pf->exprs.size()) {
                        const Expr& v = em.pf->exprs[(size_t)e.b];
                        if (v.kind == ExprKind::Literal && v.basicKind == BasicKind::String) { litWrite = true; wl = (long long)v.textValue.size(); }
                    }
                    noteExpr(tp, func, litWrite ? 0 : 2, wl, depth);
                    if (e.b >= 0) {
                        const Expr& v = em.pf->exprs[(size_t)e.b];
                        if (v.kind == ExprKind::Name || v.kind == ExprKind::DotIndex)
                            walkExpr(e.b, func, depth, 3, true);
                        else
                            walkExpr(e.b, func, depth, 0, false);
                    }
                }

                void walkVarDecl(int vi, int func, int depth, bool uniqStmt) {
                    if (vi < 0 || vi >= (int)em.pf->variables.size()) { unresolved = true; return; }
                    const VarStmt& vs = em.pf->variables[(size_t)vi];
                    const bool isUnique = uniqStmt || vs.unique || vs.heap;
                    std::string tp;
                    const bool aliased = vs.addrAliased;  // 别名绑定与源同格、声明本身不写；死初值（addrDeadInit）仍是流概念上的首次字面写，须记账
                    if (!aliased) {
                        // 性能纪律：导入绑定只写源格本身（cellName/cellScope 第二遍已回填）——按普通格路解析并记账，
                        // 不得为一个导入绑定放弃整表资格；源格身份解析不出（binding 未定/cellName 空）是唯一放弃来源
                        if (vs.form == VarForm::ImportBind) {
                            if (vs.binding == VarBinding::Unresolved || vs.cellName.empty()) unresolved = true;
                            else {
                                const std::string nm = vs.cellName;
                                tp = em.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
                                if (tp.empty()) unresolved = true;
                            }
                        }
                        else if (vs.form == VarForm::ExternDecl) { /* 不写 */ }
                        else if (isLocalish(vs.binding)) tp = em.ptrOfLocalish(vs.ownerFunc, vs.slot);
                        else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                 vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                            tp = em.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, nm, vs.enclosingFunc);
                        } else unresolved = true;
                    }
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0)
                        walkExpr(vs.exprIndex, func, depth, 0, false);
                    if (vs.addrTargetExpr >= 0)
                        walkExpr(vs.addrTargetExpr, func, depth, 0, false);
                    if (aliased || vs.form == VarForm::ExternDecl || tp.empty()) return;
                    if (isUnique || vs.addrBind) { noteExpr(tp, func, 2, -1, depth); return; }
                    if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                        noteExpr(tp, func, 0, (long long)vs.textValue.size(), depth);
                        return;
                    }
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < (int)em.pf->exprs.size()) {
                        const Expr& re = em.pf->exprs[(size_t)vs.exprIndex];
                        if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) {
                            noteExpr(tp, func, 0, (long long)re.textValue.size(), depth);
                            return;
                        }
                    }
                    noteExpr(tp, func, 2, -1, depth);
                }

                void walkStmt(int si, int depth) {
                    const Stmt& st = em.pf->stmts[(size_t)si];
                    const int func = st.enclosingFunc;
                    switch (st.kind) {
                        case StmtKind::ExprStmt:
                            walkRoot(st.expr, func, depth);
                            return;
                        case StmtKind::PrintStmt:
                            walkExpr(st.expr, func, depth, 0, false);
                            return;
                        case StmtKind::VarDeclStmt:
                        case StmtKind::UniqueStmt:
                            walkVarDecl(st.varIndex, func, depth, st.kind == StmtKind::UniqueStmt);
                            return;
                        case StmtKind::IfStmt: {
                            LitIfInfo ii;
                            ii.hasElse = st.elseBegin >= 0;
                            ii.func = func;
                            if (st.initBegin >= 0) walkStmtList(st.initBegin, st.initEnd, depth + 1);
                            ii.condLo = seq;
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            ii.condHi = seq - 1;
                            ii.thenLo = seq;
                            if (st.thenBegin >= 0) walkStmtList(st.thenBegin, st.thenEnd, depth + 1);
                            ii.thenHi = seq - 1;
                            ii.elseLo = seq;
                            if (st.elseBegin >= 0) walkStmtList(st.elseBegin, st.elseEnd, depth + 1);
                            ii.elseHi = seq - 1;
                            ifs.push_back(ii);
                            return;
                        }
                        case StmtKind::WhileStmt: {
                            LitWhileInfo wi;
                            wi.func = func;
                            wi.isRange = st.rangeEnds.size() >= 2 && !st.rangeDirs.empty();
                            if (st.initBegin >= 0) walkStmtList(st.initBegin, st.initEnd, depth + 1);
                            wi.condLo = seq;
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            wi.condHi = seq - 1;
                            for (int ri : st.rangeEnds) walkExpr(ri, func, depth, 0, false);
                            if (st.rangeVarExpr >= 0) {
                                const Expr& re = em.pf->exprs[(size_t)st.rangeVarExpr];
                                if (re.kind == ExprKind::Name || re.kind == ExprKind::DotIndex)
                                    noteExpr(ptrOf(re), func, 2, -1, depth);
                            }
                            wi.thenLo = seq;
                            if (st.thenBegin >= 0) walkStmtList(st.thenBegin, st.thenEnd, depth + 1);
                            wi.thenHi = seq - 1;
                            whiles.push_back(wi);
                            return;
                        }
                        case StmtKind::SwitchStmt: {
                            LitSwInfo sw;
                            sw.lo = seq;
                            walkExpr(st.expr, func, depth, 0, false);
                            for (const auto& cs : st.cases) {
                                for (int ci : cs.exprs) walkExpr(ci, func, depth, 0, false);
                                if (cs.begin >= 0) walkStmtList(cs.begin, cs.end, depth + 1);
                            }
                            sw.hi = seq - 1;
                            sws.push_back(sw);
                            return;
                        }
                        case StmtKind::ReturnStmt: {
                            if (st.expr >= 0 && st.expr < (int)em.pf->exprs.size()) {
                                const Expr& e = em.pf->exprs[(size_t)st.expr];
                                if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex)
                                    walkExpr(st.expr, func, depth, 4, true);
                                else
                                    walkExpr(st.expr, func, depth, 0, false);
                            }
                            return;
                        }
                        case StmtKind::DestructureStmt: {
                            walkExpr(st.expr, func, depth, 0, false);
                            for (int ni : st.destructureNames) {
                                if (ni >= 0 && ni < (int)em.pf->exprs.size()) {
                                    const Expr& e = em.pf->exprs[(size_t)ni];
                                    if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex)
                                        noteExpr(ptrOf(e), func, 2, -1, depth);
                                    else
                                        walkExpr(ni, func, depth, 0, false);
                                }
                            }
                            return;
                        }
                        case StmtKind::DeleteStmt:
                        case StmtKind::BindStmt: {
                            // 性能纪律：delete/bind 只写被指名的那一格——按目标名定位声明格记写形态；
                            // 整文件放弃不是可用做法（定位不到＝目标名字段未回填，才是唯一放弃来源）
                            const std::string& nm = st.kind == StmtKind::DeleteStmt ? st.deleteName : st.bindName;
                            std::string tp;
                            for (const VarStmt& vs : em.pf->variables) {
                                if (vs.name != nm) continue;
                                if (isLocalish(vs.binding)) tp = em.ptrOfLocalish(vs.ownerFunc, vs.slot);
                                else if (vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::BlockGlobal ||
                                         vs.binding == VarBinding::TrueGlobal || vs.binding == VarBinding::LiteralGlobal) {
                                    const std::string cn = !vs.cellName.empty() ? vs.cellName : vs.name;
                                    tp = em.cellOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock, cn, vs.enclosingFunc);
                                }
                                if (!tp.empty()) break;
                            }
                            if (tp.empty()) unresolved = true;
                            else noteExpr(tp, func, 2, -1, depth);
                            return;
                        }
                        default:
                            if (st.expr >= 0) walkExpr(st.expr, func, depth, 0, false);
                            if (st.cond >= 0) walkExpr(st.cond, func, depth, 0, false);
                            return;
                    }
                }

                void walkStmtList(int b, int e, int depth) {
                    for (int si = b; si < e && si >= 0 && si < (int)em.pf->stmts.size();) {
                        walkStmt(si, depth);
                        const int ne = stmtSpanEnd(em.pf->stmts, si);
                        si = ne > si ? ne : si + 1;
                    }
                }
            };

        }  // namespace

        void Emitter::litComputeEligible() {
            std::unordered_set<std::string> result;
            litEligByPf[pf] = result;  // 先占位防重入（扫描中 addrOfName/infoForPtr 不发射，仅作保险）
            if (!pf) return;
            computeKinds();
            LitScan sc{*this};
            const int n = (int)pf->stmts.size();
            {   // 文件级变量初值不在 stmts 表（rpInit 按变量表逐条发射）：未与语句登记关联的变量先行补记一次写形态
                std::unordered_set<int> linked;
                for (const Stmt& st2 : pf->stmts)
                    if ((st2.kind == StmtKind::VarDeclStmt || st2.kind == StmtKind::UniqueStmt) && st2.varIndex >= 0)
                        linked.insert(st2.varIndex);
                for (int vi2 = 0; vi2 < (int)pf->variables.size(); ++vi2)
                    if (!linked.count(vi2))
                        sc.walkVarDecl(vi2, pf->variables[(size_t)vi2].enclosingFunc, 0, false);
            }
            for (int si = 0; si < n;) {
                sc.walkStmt(si, 0);
                const int ne = stmtSpanEnd(pf->stmts, si);
                si = ne > si ? ne : si + 1;
            }
            if (sc.unresolved) return;
            for (const auto& kv : sc.occ) {
                const std::string& ptr = kv.first;
                const std::vector<LitOcc>& v = kv.second;
                const CellInfo ci = infoForPtr(ptr);
                if (ci.kind != CellKind::Str || ci.inlineLen < 0) continue;
                bool ok = true;
                std::set<long long> lens;
                std::set<int> funcs;
                for (const LitOcc& o : v) {
                    if (o.form == 2) { ok = false; break; }
                    funcs.insert(o.func);
                    if (o.form == 0) lens.insert(o.wlen);
                }
                if (!ok || lens.size() != 1) continue;
                int nonTop = 0;
                for (int f : funcs) if (f >= 0) ++nonTop;
                if (nonTop > 1) continue;
                {   // 函数内写 → 他处（顶层/别的函数）禁合格读点：被调方惰性直写不落缓冲，调用方条目被整清后读缓冲必陈旧
                    int writeFunc = -2;
                    for (const LitOcc& o : v) if (o.form == 0 && o.func >= 0) writeFunc = o.func;
                    if (writeFunc >= 0) {
                        for (const LitOcc& o : v)
                            if (o.form == 1 && o.func != writeFunc) { ok = false; break; }
                        if (!ok) continue;
                    }
                }
                for (int f : funcs) {
                    const LitOcc* first = nullptr;
                    for (const LitOcc& o : v) if (o.func == f && (!first || o.seq < first->seq)) first = &o;
                    if (!first || first->form != 0 || first->depth != 0) { ok = false; break; }
                }
                if (!ok) continue;
                for (const LitIfInfo& ii : sc.ifs) {
                    bool wThen = false, wElse = false;
                    for (const LitOcc& o : v) {
                        if (o.form != 0) continue;
                        if (o.seq >= ii.thenLo && o.seq <= ii.thenHi) wThen = true;
                        if (ii.hasElse && o.seq >= ii.elseLo && o.seq <= ii.elseHi) wElse = true;
                    }
                    if (wThen && !wElse) {
                        // 单支写放行：条目确定到达 then 入口（汇合时 mergeIf 以头前条目为 else 侧建 phi）；
                        // 全局格另须条件无调用（条件调用在 then 前整清全局条目、汇合侧条目缺位）
                        bool condCall = false;
                        for (int cs : sc.callSeqs)
                            if (cs >= ii.condLo && cs <= ii.condHi) { condCall = true; break; }
                        if (!sc.entryGuaranteed(ptr, ii.func, ii.thenLo) || (!ptr.empty() && ptr[0] == '@' && condCall)) { ok = false; break; }
                    }
                }
                if (!ok) continue;
                for (const LitSwInfo& sw : sc.sws) {
                    for (const LitOcc& o : v)
                        if (o.form == 0 && o.seq >= sw.lo && o.seq <= sw.hi) { ok = false; break; }
                    if (!ok) break;
                }
                if (!ok) continue;
                for (size_t wi2 = 0; wi2 < sc.whiles.size() && ok; ++wi2) {
                    const LitWhileInfo& w = sc.whiles[wi2];
                    const bool g = !w.isRange && sc.entryGuaranteed(ptr, w.func, w.condLo);  // 条目确定到达环头
                    for (const LitOcc& o : v)
                        if (!g && o.seq >= w.condLo && o.seq <= w.condHi) { ok = false; break; }
                    if (!ok) break;
                    bool writeK = false;
                    for (const LitOcc& o : v)
                        if (o.form == 0 && o.seq >= w.thenLo && o.seq <= w.thenHi) { writeK = true; break; }
                    if (writeK) {
                        for (size_t wj = 0; wj < sc.whiles.size() && ok; ++wj) {
                            if (wj == wi2) continue;
                            const LitWhileInfo& w2 = sc.whiles[wj];
                            if (w2.thenLo < w.thenLo || w2.thenHi > w.thenHi) continue;
                            for (const LitOcc& o : v)
                                if (o.form == 0 && o.seq >= w2.thenLo && o.seq <= w2.thenHi) { ok = false; break; }
                        }
                        if (!ok) break;
                        const LitOcc* firstIn = nullptr;
                        for (const LitOcc& o : v) {
                            const bool inThen = o.seq >= w.thenLo && o.seq <= w.thenHi;
                            const bool inCondG = g && o.seq >= w.condLo && o.seq <= w.condHi;  // 条件读已由 g 门放行，不算环外读
                            if (!inThen && !inCondG && o.form == 1) { ok = false; break; }
                            if (inThen && (!firstIn || o.seq < firstIn->seq)) firstIn = &o;
                        }
                        if (!ok || (!g && (!firstIn || firstIn->form != 0))) ok = false;
                    } else if (!g) {
                        for (const LitOcc& o : v)
                            if (o.form == 1 && o.seq >= w.thenLo && o.seq <= w.thenHi) { ok = false; break; }
                    }
                }
                if (!ok) continue;
                result.insert(ptr);
            }
            litEligByPf[pf] = result;
        }

    }  // namespace detail
}  // namespace rp::cli
