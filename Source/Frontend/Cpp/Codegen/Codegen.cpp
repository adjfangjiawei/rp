// 模块 IR 生成（#18 F4 + #20）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性；变量声明/赋值按绑定生成全局单元存取（块变量/真全局/专有）
// 与局部槽位存取。符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
// 跨文件引用在链接时解析；无函数文件仍返回骨架阶段的空模块文本。
#include "Codegen.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        inline void Emitter::emitStmtRange(int b, int e) {
            if (b < 0) return;
            // 直接子节点迭代：嵌套语句由父语句发射负责，扁平逐个访问随深度指数重复（stmtDone 守卫仍保留）
            for (int i = b; i < e && i < (int)pf->stmts.size();) {
                const int nx = rp::modules::stmtSpanEnd(pf->stmts, i);
                if (pf->stmts[(size_t)i].enclosingFunc != curEnc) { i = nx > i ? nx : i + 1; continue; }  // 嵌套函数体语句：只在本函数被调时发射
                if (pf->stmts[(size_t)i].dead) { i = nx > i ? nx : i + 1; continue; }  // 编译期可决定死分支：不发射（表达式未被检查）
                // 连续 print 同一寄存器 tag 变量折叠：只对 tag 寄存器判一次（各选项块内连打多遍）
                if (pf->stmts[(size_t)i].kind == StmtKind::PrintStmt &&
                    !(i < (int)stmtDone.size() && stmtDone[(size_t)i])) {
                    std::string fkey;
                    const int run = regTagPrintRun(i, e, fkey);
                    if (run >= 2) {
                        for (int j = i; j < i + run && j < (int)stmtDone.size(); ++j) stmtDone[(size_t)j] = 1;
                        emitPrintRegTagRun(fkey, run);
                        i += run;
                        continue;
                    }
                }
                if (!(i < (int)stmtDone.size() && stmtDone[(size_t)i])) {
                    if (i < (int)stmtDone.size()) stmtDone[(size_t)i] = 1;
                    emitStmt(pf->stmts[(size_t)i]);
                }
                i = nx > i ? nx : i + 1;
            }
        }

        // 函数入口布格：输出参数格直接用入参 ptr，输入参数与局部一律新建格并清零
        void beginFunc(Emitter& em, int encFunc, const FunctionDecl* fn) {
            if (em.pf) em.stmtDone.assign(em.pf->stmts.size(), 0);
            em.curEnc = encFunc;
            em.counter = 0;
            em.labelCtr = 0;
            em.retLabel = fn ? em.freshLabel() + "R" : std::string();
            int maxSlot = 0;
            const auto it = em.slotMaxByEnc.find(encFunc + 1);
            if (it != em.slotMaxByEnc.end()) maxSlot = it->second;
            if (fn) maxSlot = std::max(maxSlot, (int)fn->params.size());
            em.slotPtr.assign((size_t)maxSlot, "");
            em.computeKinds();
            const long long sigKey = ((long long)em.fileId << 32) | (unsigned int)encFunc;
            const bool nativeAbi = fn && encFunc >= 0 && em.sigIsNativeAbi(sigKey, *fn);
            const auto isAliasParam = [&](int i) {
                if (!fn || i < 0 || i >= (int)fn->params.size() || fn->params[(size_t)i].output) return false;
                const auto itA = em.fnSigByKey.find(sigKey);
                return itA != em.fnSigByKey.end() && i < (int)itA->second.inAlias.size() && itA->second.inAlias[(size_t)i];
            };
            em.curSlotInfo.assign((size_t)maxSlot, Emitter::CellInfo{});
            em.cellProv.clear();
            em.cellLen.clear();
            em.tupleElemFacts.clear();
            for (int i = 0; i < maxSlot; ++i) {
                Emitter::CellInfo ci;
                if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output)
                    ci = em.sigInfoOf(sigKey, true, i);
                else if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && nativeAbi) {
                    ci = em.sigInfoOf(sigKey, false, i);
                    // 签名只带种类/类型名：内容已知内联定长从槽分类叠加（实参同长已由分类器保证）
                    const auto sit2 = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit2 != em.slotInfoByKey.end() && ci.kind == CellKind::Str && sit2->second.inlineLen >= 0) {
                        ci.inlineLen = sit2->second.inlineLen;
                        ci.inlineTerm = sit2->second.inlineTerm;
                        if (ci.inlineTerm) ci.nulTerm = false;
                    }
                }
                else {
                    const auto sit = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit != em.slotInfoByKey.end()) ci = sit->second;
                    if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output) { ci.inlineLen = -1; ci.nulTerm = false; }  // 输出形参写回调用方格，不内联
                    else if (fn && i < (int)fn->params.size()) ci.nulTerm = false;  // 输入形参借入缓冲，不带终止符
                    if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && ci.kind == CellKind::Dyn && (nativeAbi || isAliasParam(i)))
                        ci = em.sigInfoOf(sigKey, false, i);
                }
                em.curSlotInfo[(size_t)i] = ci;
            }
            em.curBlock = "entry";
            // %scr 仅在确有回退引用时补（slotAt 置位、finishScr 回填入口块），未用则零占用
            em.scrUsed = false;
            em.scrPos = em.ir.size();
            std::vector<char> ownedSlot((size_t)maxSlot, 0);
            if (fn) for (int i = 0; i < maxSlot && i < (int)fn->params.size(); ++i) {
                // 函数值常量化参数不落格：槽位仅在被值读引用时才分配（合法程序中只有调用头引用，不成槽）
                if (fn->params[(size_t)i].paramFuncValue && fn->params[(size_t)i].paramFuncConstFile >= 0) continue;
                ownedSlot[(size_t)i] = 1;
            }
            if (em.pf) {
                for (const VarStmt& vs : em.pf->variables)
                    if (vs.enclosingFunc == encFunc && vs.slot >= 0 && vs.slot < maxSlot &&
                        (vs.ownerFunc < 0 || vs.ownerFunc == encFunc)) ownedSlot[(size_t)vs.slot] = 1;
                for (const Expr& e : em.pf->exprs)
                    if (e.encFunc == encFunc && isLocalish(e.bindKind) && e.bindParam >= 0 && e.bindParam < maxSlot &&
                        (e.bindOwnerFunc < 0 || e.bindOwnerFunc == encFunc))
                        ownedSlot[(size_t)e.bindParam] = 1;
            }
            for (int i = 0; i < maxSlot; ++i) {
                if (fn && i < (int)fn->params.size() && (fn->params[(size_t)i].output || isAliasParam(i))) {
                    em.slotPtr[(size_t)i] = "%a" + std::to_string(i);
                    continue;
                }
                if (fn && em.pf && !ownedSlot[(size_t)i]) {
                    // 未被任何变量/表达式引用的编号空洞（如 extern 声明占号但直绑外层格）：不分配帧槽
                    em.slotPtr[(size_t)i] = "";
                    continue;
                }
                const std::string s = "%s" + std::to_string(i);
                em.slotPtr[(size_t)i] = s;
                const Emitter::CellInfo& ci = em.curSlotInfo[(size_t)i];
                if (ci.native()) {
                    const std::string ty = em.tyForInfo(ci);
                    em.line(s + " = alloca " + ty);
                    em.line("store " + ty + " " + em.zeroTextForInfo(ci) + ", ptr " + s);
                } else {
                    em.dynGone<void>("slot-alloca-dyn");  // 极严重(已删路径): 动态形态槽位原用通用值盒, 已删, 命中即崩溃
                }
            }
            if (fn) {
                for (int i = 0; i < (int)fn->params.size(); ++i) {
                    if (fn->params[(size_t)i].output || isAliasParam(i)) continue;
                    if (em.slotPtr[(size_t)i].empty()) continue;  // 常量化函数值参数等未分配槽位：入参不落格
                    if (nativeAbi) {
                        Emitter::TVal av = em.makeNativeT(em.sigInfoOf(sigKey, false, i), "%a" + std::to_string(i), 3);
                        em.storeTyped(em.slotPtr[(size_t)i], av, em.curSlotInfo[(size_t)i], -1, false);
                    } else em.storeInputParam(em.slotPtr[(size_t)i], "%a" + std::to_string(i));
                }
            }
            em.setupPrivSlots(encFunc, fn);
        }

        void collectCovered(const ParsedFile& pf, std::vector<char>& coveredStmt,
                            std::unordered_set<int>& coveredVars, std::unordered_set<int>& coveredCalls) {
            const auto coverRange = [&](int b, int e) {
                if (b < 0) return;
                for (int i = b; i < e && i < (int)coveredStmt.size(); ++i) coveredStmt[(size_t)i] = 1;
            };
            for (const Stmt& s : pf.stmts) {
                coverRange(s.initBegin, s.initEnd);
                coverRange(s.thenBegin, s.thenEnd);
                coverRange(s.elseBegin, s.elseEnd);
                for (const SwitchCase& c : s.cases) coverRange(c.begin, c.end);
                if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0)
                    coveredVars.insert(s.varIndex);
            }
            for (const Expr& e : pf.exprs)
                if (e.callSite >= 0) coveredCalls.insert(e.callSite);
        }

        void moduleTopFlags(const ParsedFile& pf, const std::vector<char>& coveredStmt,
                            bool& hasTopCall, bool& hasTopVar, bool& hasTopStmt) {
            for (const CallSite& call : pf.calls)
                if (call.enclosingFunc < 0 && call.targetFunc >= 0) hasTopCall = true;
            for (const VarStmt& var : pf.variables)
                if (var.enclosingFunc < 0 && var.binding != VarBinding::Unresolved &&
                    (var.form != VarForm::ImportBind ||
                     (var.valueKind != VarValueKind::NoneLit && var.binding == VarBinding::BlockGlobal))) { hasTopVar = true; break; }
            for (size_t i = 0; i < pf.stmts.size(); ++i)
                if (pf.stmts[i].enclosingFunc < 0 && !coveredStmt[i]) { hasTopStmt = true; break; }
        }

        void moduleNoteSlots(Emitter& em, const ParsedFile& pf) {
            const auto noteSlot = [&](int enc, int slot) {
                if (slot < 0) return;
                int& m = em.slotMaxByEnc[enc + 1];
                if (slot + 1 > m) m = slot + 1;
            };
            for (const VarStmt& vs : pf.variables)
                if (vs.ownerFunc < 0 || vs.ownerFunc == vs.enclosingFunc) noteSlot(vs.enclosingFunc, vs.slot);
            for (const Expr& e : pf.exprs)
                if (isLocalish(e.bindKind) && (e.bindOwnerFunc < 0 || e.bindOwnerFunc == e.encFunc)) noteSlot(e.encFunc, e.bindParam);
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
                noteSlot(fi, (int)pf.functions[(size_t)fi].params.size() - 1);
        }

        void emitLegacyCall(Emitter& em, const rp::modules::System& system, const CallSite& call) {
            if (call.exprIndex >= 0) { (void)em.emitValue(call.exprIndex); return; }
            if (call.targetFunc < 0 || call.targetFile < 0) return;
            const std::string sym = em.symOf(call.targetFile, call.targetFunc);
            em.ensureFnDeclare(sym, functionAt(system, call.targetFile, call.targetFunc));
            std::string args;
            const long long tkey = ((long long)call.targetFile << 32) | (unsigned int)call.targetFunc;
            const auto cit = em.capturesByKey.find(tkey);
            if (cit != em.capturesByKey.end())
                for (const auto& ci : cit->second) {
                    if (!args.empty()) args += ", ";
                    args += "ptr " + em.captureArgOf(ci, 0);
                }
            em.line("call void @" + sym + "(" + args + ")");
        }

        void emitLegacyBody(Emitter& em, const rp::modules::System& system, const ParsedFile& pf, int fi,
                            const std::vector<std::vector<int>>& callsByFunc, const std::vector<std::vector<int>>& varsByFunc,
                            const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls) {
        }

        void emitModuleFunctions(Emitter& em, const rp::modules::System& system, const ParsedFile& pf,
                                 const std::vector<std::vector<int>>& callsByFunc, const std::vector<std::vector<int>>& varsByFunc,
                                 const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls) {
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                const char* linkage = fn.parentFunc >= 0 ? "define internal void @" : (fn.exported ? "define void @" : "define hidden void @");
                const long long fsigKey = ((long long)pf.fileId << 32) | (unsigned int)fi;
                const bool nativeAbi = em.sigIsNativeAbi(fsigKey, fn);
                const auto fsigIt = em.fnSigByKey.find(fsigKey);
                std::string sig;
                for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                    if (pi) sig += ", ";
                    if (!fn.params[pi].output && fsigIt != em.fnSigByKey.end() &&
                        pi < fsigIt->second.inAlias.size() && fsigIt->second.inAlias[pi])
                        sig += "ptr %a" + std::to_string(pi);
                    else if (nativeAbi) {
                        const Emitter::CellInfo ci = em.sigInfoOf(fsigKey, fn.params[pi].output, (int)pi);
                        const std::string ty = em.tyForInfo(ci);
                        sig += fn.params[pi].output ? ty + "* %a" + std::to_string(pi) : ty + " %a" + std::to_string(pi);
                    } else sig += fn.params[pi].output ? "ptr %a" + std::to_string(pi) : em.dynGone<std::string>("fn-sig-dyn-param") + std::to_string(pi);
                }
                for (const auto& ci : em.capturesByKey[fsigKey]) {
                    if (!sig.empty()) sig += ", ";
                    sig += "ptr %c" + std::to_string(ci.owner) + "_" + std::to_string(ci.slot);
                }
                em.ir += linkage;
                em.ir += em.symOf(pf.fileId, fi);
                em.ir += "(" + sig + ") {\nentry:\n";
                beginFunc(em, fi, &fn);
                if (fn.bodyBegin >= 0) em.emitStmtRange(fn.bodyBegin, fn.bodyEnd);
                else emitLegacyBody(em, system, pf, fi, callsByFunc, varsByFunc, coveredVars, coveredCalls);
                if (!em.retLabel.empty()) {
                    em.line("br label %" + em.retLabel);
                    em.ir += em.retLabel + ":\n";
                }
                em.finishScr();
                em.ir += "  ret void\n}\n";
            }
        }

        void emitModuleTopInit(Emitter& em, const rp::modules::System& system, const ParsedFile& pf,
                               const std::vector<char>& coveredStmt,
                               const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls) {
                const std::string initSym = "rpInit$" + escapeSymbol(pf.stem) + "$h" + pathTag(pf.path);
                const auto keyOf = [&](int blockId) {
                    const auto it = pf.blockPrios.find(blockId);
                    return it == pf.blockPrios.end() ? 1e100 : it->second;
                };
                struct TopEv { double prio; int line; int col; int kind; int idx; int seq; };
                std::vector<TopEv> events;
                int seq = 0;
                for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
                    const CallSite& call = pf.calls[(size_t)ci];
                    if (call.enclosingFunc >= 0 || coveredCalls.count(ci)) continue;
                    if (call.targetFunc < 0 && call.exprIndex < 0) continue;
                    events.push_back({keyOf(call.blockId), call.location.line, call.location.col, 1, ci, seq++});
                }
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    const VarStmt& stmt = pf.variables[(size_t)vi];
                    if (stmt.enclosingFunc >= 0 || stmt.binding == VarBinding::Unresolved ||
                        coveredVars.count(vi)) continue;
                    if (stmt.form == VarForm::ImportBind && stmt.binding != VarBinding::TrueGlobal &&
                        !(stmt.valueKind != VarValueKind::NoneLit && stmt.binding == VarBinding::BlockGlobal)) continue;
                    events.push_back({keyOf(stmt.blockId), stmt.location.line, stmt.location.col, 2, vi, seq++});
                }
                for (int si = 0; si < (int)pf.stmts.size(); ++si) {
                    const Stmt& s = pf.stmts[(size_t)si];
                    if (s.enclosingFunc >= 0 || coveredStmt[(size_t)si]) continue;
                    events.push_back({keyOf(s.blockId), s.location.line, s.location.col, 0, si, seq++});
                }
                std::stable_sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
                    if (a.prio != b.prio) return a.prio < b.prio;
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.seq < b.seq;
                });
                em.ir += "define internal void @";
                em.ir += initSym;
                em.ir += "() {\nentry:\n";
                beginFunc(em, -1, nullptr);
                em.inTopInit = true;
                for (size_t evi = 0; evi < events.size(); ++evi) {
                    const TopEv& ev = events[evi];
                    if (ev.kind == 0) {
                        // 连续 print 同一寄存器 tag 变量折叠（顶层事件序相邻同键 PrintStmt 只判一次 tag）
                        if (ev.idx >= 0 && ev.idx < (int)pf.stmts.size() &&
                            pf.stmts[(size_t)ev.idx].kind == StmtKind::PrintStmt) {
                            std::string fkey;
                            const int run = em.regTagPrintRun(ev.idx, (int)pf.stmts.size(), fkey);
                            bool evMatch = run >= 2 && evi + (size_t)run <= events.size();
                            for (int t = 1; evMatch && t < run; ++t) {
                                const TopEv& nev = events[evi + (size_t)t];
                                if (nev.kind != 0 || nev.idx != ev.idx + t) evMatch = false;
                            }
                            if (evMatch) {
                                em.emitPrintRegTagRun(fkey, run);
                                evi += (size_t)(run - 1);
                                continue;
                            }
                        }
                        em.emitStmt(pf.stmts[(size_t)ev.idx]);
                    }
                    else if (ev.kind == 1) emitLegacyCall(em, system, pf.calls[(size_t)ev.idx]);
                    else em.emitVarStmtByIndex(ev.idx);
                }
                em.inTopInit = false;
                if (em.ir.find("@.rp.outbuf") != std::string::npos)
                    em.ir += "  call void @rp.rt.outflush()\n";  // 程序退出前写出全缓冲尾批（全缓冲架构的收尾刷新点）；全程无输出（缓冲未被引用）时尾刷为死路径，编译期判定跳过
                em.finishScr();
                em.ir += "  ret void\n}\n";
                em.ir += "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @";
                em.ir += initSym;
                em.ir += ", ptr null }]\n";
        }


    }  // namespace detail
    using namespace detail;


    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable) {
        using namespace rp::modules;
        // RP_DUMP_IR=<路径>: 调试用, 把最终 IR 写到该路径(正常运行零开销的 getenv)}
        static const bool dumpIrOn = std::getenv("RP_DUMP_IR") != nullptr;
        const auto dumpVerify = [](const std::string& irText) {
            if (!dumpIrOn) return;
            const char* dp = std::getenv("RP_DUMP_IR");
            if (!dp) return;
            std::ofstream out(dp);
            out << irText;
        };
        const ParsedFile& pf = file.parsed;
        std::vector<char> coveredStmt(pf.stmts.size(), 0);
        std::unordered_set<int> coveredVars, coveredCalls;
        collectCovered(pf, coveredStmt, coveredVars, coveredCalls);
        bool hasTopCall = false, hasTopVar = false, hasTopStmt = false;
        moduleTopFlags(pf, coveredStmt, hasTopCall, hasTopVar, hasTopStmt);
        if (pf.functions.empty() && !hasTopCall && !hasTopVar && !hasTopStmt) return "; rp 预编译模块\n";

        Emitter em;
        em.sys = &system;
        em.pf = &pf;
        em.fileId = pf.fileId;
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
            em.ownSyms.insert(functionSymbol(system, pf.fileId, fi));
        em.computeKinds();
        moduleNoteSlots(em, pf);

        std::vector<std::vector<int>> callsByFunc(pf.functions.size()), varsByFunc(pf.functions.size());
        for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
            const int enc = pf.calls[(size_t)ci].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) callsByFunc[(size_t)enc].push_back(ci);
        }
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const int enc = pf.variables[(size_t)vi].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) varsByFunc[(size_t)enc].push_back(vi);
        }
        emitModuleFunctions(em, system, pf, callsByFunc, varsByFunc, coveredVars, coveredCalls);
        if (hasTopCall || hasTopVar || hasTopStmt)
            emitModuleTopInit(em, system, pf, coveredStmt, coveredVars, coveredCalls);

        std::string ir = "; rp module\n";
        ir += "%rp.Str = type { ptr }\n";
        ir += "%rp.Bytes = type { ptr, i64, i64, i64 }\n";
        ir += em.pending;
        ir += em.ir;
        ir += runtimeDeclsText(em.pending + em.ir);  // 用户侧文本供运行时分片引用可达性裁剪（无引用慢路径不发射定义）
        if (isEntry && (forExecutable || hasTopCall)) {
            ir += "define i32 @main() {\nentry:\n  ret i32 0\n}\n";
        }
        dumpVerify(ir);
        return ir;
    }

}  // namespace rp::cli
