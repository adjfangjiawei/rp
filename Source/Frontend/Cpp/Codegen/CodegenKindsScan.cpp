#include "CodegenEmitter.h"
#include "CallEmitter.h"
#include "LiteralEmitter.h"
#include "KindsScanEmitter.h"
#include "CodegenKindsScanState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void KindsScanEmitter::kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            // ---- 语句顺序扫描（格形态精化）：none 是否被读观察到、并集是否在读取前被无条件覆盖坍缩 ----
            // 只在槽/格被单一函数（顶层计一处）触碰且无 bind/delete 污点时生效：
            // 漏判至多少用紧凑形态，错判会把并集值当单类型读——故汇合/循环/输出实参一律按“可能被读”处理。
            // 性能纪律：这里的“可能被读”是形态定型的正确性下界（汇合点无单值可定型、被读观察即不可坍缩，指名来源），
            // 不是扫描可以回避的保守——单函数直线段上必须精确到逐语句，不得把整函数一律标“可能被读”。
            // 逐语句走查的状态机 ScanState（CodegenKindsScanState.cpp）与格定型分段成员函数见下。
            ScanState st(em_.sys);
            kindsScanRunAll(st);
            kindsStampCells(st, cells, slots, paramIn);
            const std::set<std::string> writtenSlotKeys = kindsCollectWrittenSlots();
            kindsBuildSignatures(slots, paramIn, writtenSlotKeys);
            kindsCompatRounds();
            kindsCaptureSets();
        }

        void KindsScanEmitter::kindsStampCells(ScanState& st, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            for (const auto& kv : cells) { em_.cellInfoBySym[kv.first] = kindsAdjustInfo(st, kv.first, kv.second, promote(kv.second), false);
                if (em_.cellInfoBySym[kv.first].kind == CellKind::Dyn && kv.first.find("rpS$") != std::string::npos) {
                    // 字面量池格：存储形态恒为定长字节内联，由 acc 类型集定型（死分支未查致 bad 时亦然）
                    bool onlyB = !kv.second.types.empty(), onlySB = !kv.second.types.empty();
                    for (const std::string& t : kv.second.types) {
                        const std::string nt = normalizeTypeName(t);
                        if (nt != "bytes") onlyB = false;
                        if (nt != "string" && nt != "bytes") onlySB = false;
                    }
                    if (onlySB && !kv.second.strInlineBad) {
                        CellInfo r = em_.infoForType(onlyB ? "bytes" : "string");
                        r.inlineLen = std::max(kv.second.inlineLen, kv.second.bytesInlineLen);
                        if (!onlyB) r.inlineTerm = kv.second.needsTerminator;
                        if (r.inlineTerm) em_.termGone("termadd:scan35-pool-inlineTerm");
                        if (r.inlineLen > 0) em_.cellInfoBySym[kv.first] = r;
                    }
                }
            }
            // 输出参数槽预加宽：初值 "none" 恒占先行 4 字节（被调体内首次赋值前可读），槽宽取赋值最大长与 4 的较大者
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                        if (!fn2.params[(size_t)pi].output) continue;
                        const std::string sk = slotKeyOf(fid, fi, pi);
                        const auto sit = slots.find(sk);
                        if (sit != slots.end() && sit->second.types.size() == 1 &&
                            normalizeTypeName(*sit->second.types.begin()) == "string" &&
                            !sit->second.strInlineBad && sit->second.inlineLen >= 0)
                            sit->second.inlineLen = std::max(sit->second.inlineLen, 4LL);
                    }
                }
            }
            for (const auto& kv : slots) {
                CellInfo ci = kindsAdjustInfo(st, kv.first, kv.second, promote(kv.second), kindsIsParamSlotKey(kv.first));
                if (paramIn.count(kv.first)) ci.nulTerm = false;  // 输入参数借入调用方缓冲，不带终止符
                em_.slotInfoByKey[kv.first] = ci;
            }
            // 前端 PerfEval 决策：只读打印类字符串参数借调用方终止符格——槽定型为
            // 内联内容宽（全部调用点最大）+ \0 槽，beginFunc 以别名指针形参直指实参格。
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                        const FuncParam& pm = fn2.params[(size_t)pi];
                        if (!pm.paramBorrowTerminated || pm.output) continue;
                        CellInfo ci;
                        ci.kind = CellKind::Str;
                        ci.typeName = "string";
                        if (pm.paramBorrowMaxLen >= 0) {
                            // 调用点最大长已知：槽宽取最大值、不带尾槽（逻辑长由读点事实给出，同 scan83 口径）
                            ci.inlineLen = pm.paramBorrowMaxLen;
                            ci.inlineTerm = false;
                        } else {
                            // 最大长不可知（运行期虚重复等）：描述符槽（快照经隐藏参数穿透，读点流式）
                            ci.inlineLen = -1;
                            ci.inlineTerm = false;
                        }
                        ci.nulTerm = false;
                        em_.slotInfoByKey[slotKeyOf(fid, fi, pi)] = ci;
                    }
                }
            }
            // 前端 PerfEval 决策：物化参数（写参/存入等）自有格按实参最大宽直接构造——
            // 内联内容宽 + \0 槽，入口按当轮长度填入、余量补零；条件写参后读自然成立，
            // 写只落被调帧自有格、不改调用方格（副本语义）。
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                        const FuncParam& pm = fn2.params[(size_t)pi];
                        if (pm.output || pm.paramOwnMaxLen < 0 || pm.paramTagged || pm.paramBorrowTerminated) continue;
                        const std::string sk = slotKeyOf(fid, fi, pi);
                        const auto pit = paramIn.find(sk);
                        const bool strParam = pit != paramIn.end() && pit->second.types.size() == 1 &&
                            normalizeTypeName(*pit->second.types.begin()) == "string";
                        if (!strParam) continue;
                        CellInfo ci;
                        ci.kind = CellKind::Str;
                        ci.typeName = "string";
                        if (pit->second.strInlineBad || pit->second.inlineLen < 0) {
                            // 调用点内容未知：唯一长不可定的物化参数仍走尾槽桩（禁裸扫描读）
                            ci.inlineLen = pm.paramOwnMaxLen;
                            ci.inlineTerm = true;
                            em_.termGone("termadd:scan83-ownparam-slot");
                        }
                        // 调用点内容全已知（长度可各异）：槽宽取最大已知长、不带尾槽，逻辑长由读点逐点事实给出
                        ci.inlineLen = std::max(pm.paramOwnMaxLen, pit->second.inlineLen);
                        ci.inlineTerm = false;
                        ci.nulTerm = false;
                        em_.slotInfoByKey[sk] = ci;
                    }
                }
            }
            // 前端 PerfEval 决策：Tagged 参数/格——槽（或全局格）只存 1B 来源选择位，
            // 字面量来源集由决策回填；读点 loadTyped 按 tag select 池格指针+长度，不构造。
            {
                const auto taggedInfo = [](const std::vector<std::string>& alts) {
                    CellInfo ci;
                    ci.kind = CellKind::Tagged;
                    ci.typeName = "string";
                    ci.tagAlts = alts;
                    ci.inlineLen = -1;
                    return ci;
                };
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                        for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                            const FuncParam& pm = fn2.params[(size_t)pi];
                            if (!pm.paramTagged || pm.output || pm.paramTagAlts.size() < 2 || pm.paramFuncStored) continue;
                            em_.slotInfoByKey[slotKeyOf(fid, fi, pi)] = taggedInfo(pm.paramTagAlts);
                        }
                    }
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.binding == VarBinding::Param || vs.taggedAlts.size() < 2 || vs.funcSlotStored) continue;
                        const CellInfo ci = taggedInfo(vs.taggedAlts);
                        if (isLocalish(vs.binding) && vs.slot >= 0) {
                            const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                            em_.slotInfoByKey[slotKeyOf(fid, ow, vs.slot)] = ci;  // ow=-1 即顶层帧
                        } else {
                            std::string sym = LiteralEmitter(em_).cellSymOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                                                        vs.cellName, vs.enclosingFunc);
                            if (!sym.empty() && sym[0] == '@') sym = sym.substr(1);
                            if (!sym.empty()) em_.cellInfoBySym[sym] = ci;
                        }
                        // tagged 格按 tag 下标直读池文本精确长度，来源池不加 \0 槽：
                        // 尾槽只许 cellTerminator 标记格（最大长已知、唯一长未知、打印/传参类读点），见下方 inlineTerm 口径
                    }
                }
                // 注：tagged 来源池不进 em_.termPoolSyms（读点按 tag 下标取精确长度，无扫描读）；
                // \0 尾槽仅许 cellTerminator 标记格（最大长已知、唯一长未知、打印/传参类读点），由下方 inlineTerm 条目进池。
            }
            for (const auto& kv : em_.cellInfoBySym)
                if (kv.second.kind == CellKind::Str && kv.second.inlineTerm &&
                    kv.first.find("rpS$") != std::string::npos)
                    { em_.termGone("termadd:scan-termPool-insert"); em_.termPoolSyms.insert(kv.first); }  // litSymFor 发射带 \0 槽的池格常量
            // 函数值存储槽（FuncAddrAnalyzer 多候选定案）：格/槽恒按 通用值盒 动态形存放
            // （tag 8 + 跳转地址字段 4），不得被类型扫描收窄为 none/tagged 等标量形——
            // 写入侧函数值构造与经槽位间接调用都按动态形读写。
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                        // 存储形态参数槽，或存储目标函数的全部参数槽（统一 通用值盒 签名）
                        if (!fn2.params[(size_t)pi].paramFuncStored && !fn2.funcAddrStoredTarget) continue;
                        const std::string sk = slotKeyOf(fid, fi, pi);
                        if (em_.slotInfoByKey.count(sk)) em_.slotInfoByKey[sk] = CellInfo{};
                    }
                }
                for (const VarStmt& vs : pf2.variables) {
                    if (!vs.funcSlotStored) continue;
                    if (isLocalish(vs.binding) && vs.slot >= 0) {
                        const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                        const std::string sk = slotKeyOf(fid, ow, vs.slot);
                        if (em_.slotInfoByKey.count(sk)) em_.slotInfoByKey[sk] = CellInfo{};
                    } else {
                        std::string sym = LiteralEmitter(em_).cellSymOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                                                    vs.cellName, vs.enclosingFunc);
                        if (!sym.empty() && sym[0] == '@') sym = sym.substr(1);
                        if (!sym.empty()) {
                            em_.cellInfoBySym.erase(sym);
                            em_.cellInfoBySym.erase("@" + sym);
                            em_.cellInfoBySym[sym] = CellInfo{};
                        }
                    }
                }
            }
        }

        std::set<std::string> KindsScanEmitter::kindsCollectWrittenSlots() {
            std::set<std::string> writtenSlotKeys;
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
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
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
                    if (cs.targetFile >= em_.filePathsSize()) continue;
                    const ParsedFile& tf = em_.sys->file(em_.sys->filePaths()[(size_t)cs.targetFile]).parsed;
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
            return writtenSlotKeys;
        }

        void KindsScanEmitter::kindsScanRunAll(ScanState& st) {
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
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
                st.curTouch = ((long long)fid << 20);
                ScanEnv envTop;
                for (const TopEv2& ev : events) {
                    if (ev.kind == 0) {
                        if (ev.idx >= 0 && ev.idx < (int)pf2.stmts.size())
                            (void)st.processStmt(pf2, fid, ev.idx, envTop, false);
                    } else if (ev.kind == 1) {
                        const CallSite& call = pf2.calls[(size_t)ev.idx];
                        if (call.exprIndex >= 0) {
                            std::set<int> seen;
                            st.walkExpr(pf2, fid, call.exprIndex, envTop, false, seen);
                        }
                    } else {
                        std::set<int> seen;
                        st.varEvent(pf2, fid, pf2.variables[(size_t)ev.idx], envTop, false, seen);
                    }
                }
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    if (fn.bodyBegin < 0 || fn.bodyEnd <= fn.bodyBegin) continue;
                    st.curTouch = ((long long)fid << 20) | (unsigned int)(fi + 1);
                    ScanEnv envFn;
                    st.walkRange(pf2, fid, fn.bodyBegin, fn.bodyEnd, envFn, false, nullptr);
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli