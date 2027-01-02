// 模块装配自由函数：顶层覆盖收集/标志/槽位记账与顶层初始化事件序（emitModuleTopInit；
// 函数帧与函数体发射见 CodegenModuleFuncs.cpp，声明在 CodegenModuleInternal.h）。
#include "Codegen.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"
#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
#include "StrCompare.h"
#include "Backend.h"
#include "CodegenModuleInternal.h"

namespace rp::cli {
    namespace detail {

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

        void emitModuleTopInit(Emitter& em, const rp::modules::System& system, const ParsedFile& pf,
                               const std::vector<char>& coveredStmt,
                               const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls,
                               bool intoMain) {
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
                if (intoMain) {
                    em.ir += "define i32 @main() {\nentry:\n";  // 可执行入口模块：顶层初始化直接进 @main，免 @llvm.global_ctors 间接调用（.so/.o/依赖模块仍走 rpInit+ctors）
                } else {
                    em.ir += "define internal void @";
                    em.ir += initSym;
                    em.ir += "() {\nentry:\n";
                }
                beginFunc(em, -1, nullptr);
                em.inTopInit = true;
                for (size_t evi = 0; evi < events.size(); ++evi) {
                    const TopEv& ev = events[evi];
                    if (ev.kind == 0) {
                        // 连续 print 同一寄存器 tag 变量折叠（顶层事件序相邻同键 PrintStmt 只判一次 tag）
                        if (ev.idx >= 0 && ev.idx < (int)pf.stmts.size() &&
                            pf.stmts[(size_t)ev.idx].kind == StmtKind::PrintStmt) {
                            std::string fkey;
                            const int run = PrintEmitter(em).regTagPrintRun(ev.idx, (int)pf.stmts.size(), fkey);
                            bool evMatch = run >= 2 && evi + (size_t)run <= events.size();
                            for (int t = 1; evMatch && t < run; ++t) {
                                const TopEv& nev = events[evi + (size_t)t];
                                if (nev.kind != 0 || nev.idx != ev.idx + t) evMatch = false;
                            }
                            if (evMatch) {
                                PrintEmitter(em).emitPrintRegTagRun(fkey, run);
                                evi += (size_t)(run - 1);
                                continue;
                            }
                        }
                        // 连续 print 融合（顶层事件序：print 与变量赋值事件交错成段，一次容量判定+一次游标写回）
                        {
                            const auto stepAtT = [&](int p, Emitter::FusionAct& act) -> bool {
                                if (p < 0 || p >= (int)events.size()) return false;
                                const TopEv& ev2 = events[(size_t)p];
                                if (ev2.kind == 0) { act.type = 0; act.idx = ev2.idx; }
                                else if (ev2.kind == 2) { act.type = 2; act.idx = ev2.idx; }
                                else { act.type = 9; act.idx = -1; }
                                return true;
                            };
                            const int frun = PrintEmitter(em).printFusionRunSteps(stepAtT, (int)evi);
                            if (frun >= 2) {
                                // 栈缓冲候选：融合段须覆盖其后全部事件（之后无任何发射行）、文件无函数定义
                                //（无跨函数缓冲状态）；融合内再复核入口光标 0 与最坏总长上限
                                if (em.outTopEntry && pf.functions.empty() && evi + (size_t)frun == events.size())
                                    em.outStackCap = 4096;
                                PrintEmitter(em).emitPrintFusionSteps(stepAtT, (int)evi, frun);
                                em.outStackCap = 0;
                                evi += (size_t)(frun - 1);
                                continue;
                            }
                        }
                        StmtEmitter(em).emitStmt(pf.stmts[(size_t)ev.idx]);
                    }
                    else if (ev.kind == 1) emitLegacyCall(em, system, pf.calls[(size_t)ev.idx]);
                    else StmtEmitter(em).emitVarStmtByIndex(ev.idx);
                }
                em.inTopInit = false;
                OutEmitter(em).flushOutPending(true);  // rpInit 收尾确定点：待落位已知文本池直写（跳过缓冲搬运），其后即全缓冲尾刷
                {
                    // 尾直写：顶层静态融合段为程序唯一输出且入口光标 0 时，缓冲整段一次直写替代 outflush 调用
                    //（全局缓冲变体删游标写回行；引用消失后 @.rp.outbuf/@.rp.outcur 与 @rp.rt.outflush 定义
                    // 随运行时切片引用可达性裁剪一并消失）
                    bool globalDirect = false;
                    if (!em.outStackBuf.empty()) {
                        const std::string sb = em.outStackBuf, sty = em.outStackTy, spos = em.outStackPos;
                        OutEmitter(em).emitDirectWrite(sb, sty, spos);
                    } else if (!em.outTailPos.empty()) {
                        const std::string tp = em.outTailPos, ts = em.outTailStoreLine;
                        const size_t sp = em.ir.find(ts);
                        if (sp != std::string::npos) {
                            size_t lb = em.ir.rfind('\n', sp);
                            lb = (lb == std::string::npos) ? 0 : lb + 1;
                            size_t le = em.ir.find('\n', sp);
                            le = (le == std::string::npos) ? em.ir.size() : le + 1;
                            em.ir.erase(lb, le - lb);
                        }
                        OutEmitter(em).emitDirectWrite("@.rp.outbuf", "[65536 x i8]", tp);
                        globalDirect = true;
                    }
                    if (!globalDirect && em.ir.find("@.rp.outbuf") != std::string::npos)
                        em.ir += "  call void @rp.rt.outflush()\n";  // 程序退出前写出全缓冲尾批（全缓冲架构的收尾刷新点）；全程无输出（缓冲未被引用）时尾刷为死路径，编译期判定跳过
                }
                OutEmitter(em).finishScr();
                if (intoMain) {
                    em.ir += "  ret i32 0\n}\n";  // @main 收尾：上方 flushOutPending(true)+尾刷已落位，直返 0
                } else {
                    em.ir += "  ret void\n}\n";
                    em.ir += "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @";
                    em.ir += initSym;
                    em.ir += ", ptr null }]\n";
                }
        }
    }  // namespace detail
}  // namespace rp::cli
