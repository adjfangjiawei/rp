#include "CodegenEmitter.h"
#include "CodegenKindsScanState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void Emitter::kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            // ---- 语句顺序扫描（格形态精化）：none 是否被读观察到、并集是否在读取前被无条件覆盖坍缩 ----
            // 只在槽/格被单一函数（顶层计一处）触碰且无 bind/delete 污点时生效：
            // 漏判至多少用紧凑形态，错判会把并集值当单类型读——故汇合/循环/输出实参一律按“可能被读”处理。
            // 性能纪律：这里的“可能被读”是形态定型的正确性下界（汇合点无单值可定型、被读观察即不可坍缩，指名来源），
            // 不是扫描可以回避的保守——单函数直线段上必须精确到逐语句，不得把整函数一律标“可能被读”。
            // 逐语句走查的状态机 ScanState（CodegenKindsScanState.cpp）与格定型分段成员函数见下。
            ScanState st(sys);
            kindsScanRunAll(st);
            kindsStampCells(st, cells, slots, paramIn);
            const std::set<std::string> writtenSlotKeys = kindsCollectWrittenSlots();
            kindsBuildSignatures(slots, paramIn, writtenSlotKeys);
            kindsCompatRounds();
            kindsCaptureSets();
        }

        void Emitter::kindsStampCells(ScanState& st, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            for (const auto& kv : cells) { cellInfoBySym[kv.first] = kindsAdjustInfo(st, kv.first, kv.second, promote(kv.second), false);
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
                        if (!onlyB) r.inlineTerm = kv.second.needsTerminator;
                        if (r.inlineTerm) termGone("termadd:scan35-pool-inlineTerm");
                        if (r.inlineLen > 0) cellInfoBySym[kv.first] = r;
                    }
                }
            }
            // 输出参数槽预加宽：初值 "none" 恒占先行 4 字节（被调体内首次赋值前可读），槽宽取赋值最大长与 4 的较大者
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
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
                slotInfoByKey[kv.first] = ci;
            }
            // 前端 PerfEval 决策：只读打印类字符串参数借调用方终止符格——槽定型为
            // 内联内容宽（全部调用点最大）+ \0 槽，beginFunc 以别名指针形参直指实参格。
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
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
                        slotInfoByKey[slotKeyOf(fid, fi, pi)] = ci;
                    }
                }
            }
            // 前端 PerfEval 决策：物化参数（写参/存入等）自有格按实参最大宽直接构造——
            // 内联内容宽 + \0 槽，入口按当轮长度填入、余量补零；条件写参后读自然成立，
            // 写只落被调帧自有格、不改调用方格（副本语义）。
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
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
                            termGone("termadd:scan83-ownparam-slot");
                        }
                        // 调用点内容全已知（长度可各异）：槽宽取最大已知长、不带尾槽，逻辑长由读点逐点事实给出
                        ci.inlineLen = std::max(pm.paramOwnMaxLen, pit->second.inlineLen);
                        ci.inlineTerm = false;
                        ci.nulTerm = false;
                        slotInfoByKey[sk] = ci;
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
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                        for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                            const FuncParam& pm = fn2.params[(size_t)pi];
                            if (!pm.paramTagged || pm.output || pm.paramTagAlts.size() < 2 || pm.paramFuncStored) continue;
                            slotInfoByKey[slotKeyOf(fid, fi, pi)] = taggedInfo(pm.paramTagAlts);
                        }
                    }
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.binding == VarBinding::Param || vs.taggedAlts.size() < 2 || vs.funcSlotStored) continue;
                        const CellInfo ci = taggedInfo(vs.taggedAlts);
                        if (isLocalish(vs.binding) && vs.slot >= 0) {
                            const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                            slotInfoByKey[slotKeyOf(fid, ow, vs.slot)] = ci;  // ow=-1 即顶层帧
                        } else {
                            std::string sym = cellSymOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                                                        vs.cellName, vs.enclosingFunc);
                            if (!sym.empty() && sym[0] == '@') sym = sym.substr(1);
                            if (!sym.empty()) cellInfoBySym[sym] = ci;
                        }
                        // tagged 格按 tag 下标直读池文本精确长度，来源池不加 \0 槽：
                        // 尾槽只许 cellTerminator 标记格（最大长已知、唯一长未知、打印/传参类读点），见下方 inlineTerm 口径
                    }
                }
                // 注：tagged 来源池不进 termPoolSyms（读点按 tag 下标取精确长度，无扫描读）；
                // \0 尾槽仅许 cellTerminator 标记格（最大长已知、唯一长未知、打印/传参类读点），由下方 inlineTerm 条目进池。
            }
            for (const auto& kv : cellInfoBySym)
                if (kv.second.kind == CellKind::Str && kv.second.inlineTerm &&
                    kv.first.find("rpS$") != std::string::npos)
                    { termGone("termadd:scan-termPool-insert"); termPoolSyms.insert(kv.first); }  // litSymFor 发射带 \0 槽的池格常量
            // 函数值存储槽（FuncAddrAnalyzer 多候选定案）：格/槽恒按 通用值盒 动态形存放
            // （tag 8 + 跳转地址字段 4），不得被类型扫描收窄为 none/tagged 等标量形——
            // 写入侧函数值构造与经槽位间接调用都按动态形读写。
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn2.params.size(); ++pi) {
                        // 存储形态参数槽，或存储目标函数的全部参数槽（统一 通用值盒 签名）
                        if (!fn2.params[(size_t)pi].paramFuncStored && !fn2.funcAddrStoredTarget) continue;
                        const std::string sk = slotKeyOf(fid, fi, pi);
                        if (slotInfoByKey.count(sk)) slotInfoByKey[sk] = CellInfo{};
                    }
                }
                for (const VarStmt& vs : pf2.variables) {
                    if (!vs.funcSlotStored) continue;
                    if (isLocalish(vs.binding) && vs.slot >= 0) {
                        const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                        const std::string sk = slotKeyOf(fid, ow, vs.slot);
                        if (slotInfoByKey.count(sk)) slotInfoByKey[sk] = CellInfo{};
                    } else {
                        std::string sym = cellSymOf(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                                                    vs.cellName, vs.enclosingFunc);
                        if (!sym.empty() && sym[0] == '@') sym = sym.substr(1);
                        if (!sym.empty()) {
                            cellInfoBySym.erase(sym);
                            cellInfoBySym.erase("@" + sym);
                            cellInfoBySym[sym] = CellInfo{};
                        }
                    }
                }
            }
        }

        std::set<std::string> Emitter::kindsCollectWrittenSlots() {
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
            return writtenSlotKeys;
        }

        void Emitter::kindsBuildSignatures(std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn, const std::set<std::string>& writtenSlotKeys) {
            // 函数签名：输入取实参并集，输出取体内赋值并集
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    // 无嵌套子函数守卫：有嵌套定义才可能捕获本函数形参（捕获写路径不在 writtenSlotKeys 内）
                    bool hasNested9 = false;
                    for (const FunctionDecl& gf9 : pf2.functions)
                        if (gf9.parentFunc == fi) { hasNested9 = true; break; }
                    FnSig sig;
                    const int np = (int)fn.params.size();
                    sig.inKinds.assign((size_t)np, CellKind::Dyn);
                    sig.inAlias.assign((size_t)np, 0);
                    sig.inInlineLens.assign((size_t)np, -1);
                    sig.inInlineTerms.assign((size_t)np, 0);
                    sig.inTagAlts.assign((size_t)np, {});
                    sig.inRepSnap.assign((size_t)np, 0);
                    for (int pi = 0; pi < np; ++pi) {
                        if (fn.params[(size_t)pi].output) continue;
                        if (fn.params[(size_t)pi].paramRepSnap) sig.inRepSnap[(size_t)pi] = 1;
                        const auto it2 = paramIn.find(slotKeyOf(fid, fi, pi));
                        const CellInfo ci2 = it2 == paramIn.end() ? CellInfo{} : promote(it2->second);
                        // 前端 PerfEval 决策（Tagged）：只传 1B 来源选择位——以别名指针
                        // 直指实参 tag 格（实参本身 tagged 时直传其格；其余落 1B 临时格定 tag）。
                        {
                            const FuncParam& pm = fn.params[(size_t)pi];
                            if (pm.paramTagged && pm.paramTagAlts.size() >= 2) {
                                sig.inAlias[(size_t)pi] = 1;
                                sig.inTagAlts[(size_t)pi] = pm.paramTagAlts;
                                continue;
                            }
                        }
                        // 前端 PerfEval 决策（物化参数）：自有格按最大宽构造——签名带内联宽+
                        // 终止符槽并走别名指针 ABI，buildUserCallSig 对该类参数强制落调用方
                        // 临时格（当轮长度在调用方已知），被调帧写只落临时格、不改实参格。
                        {
                            const FuncParam& pm = fn.params[(size_t)pi];
                            const bool strParamOwn = it2 != paramIn.end() && it2->second.types.size() == 1 &&
                                normalizeTypeName(*it2->second.types.begin()) == "string";
                            if (pm.paramOwnMaxLen >= 0 && !pm.paramTagged && !pm.paramBorrowTerminated && strParamOwn) {
                                sig.inAlias[(size_t)pi] = 1;
                                if (it2->second.strInlineBad || it2->second.inlineLen < 0) {
                                    sig.inInlineLens[(size_t)pi] = pm.paramOwnMaxLen;
                                    sig.inInlineTerms[(size_t)pi] = 1;
                                    termGone("termadd:sig259-ownparam");
                                }
                                // 调用点全已知（长度可各异）：签名宽取最大已知长、不带尾槽（逻辑长走读点事实），
                                // 调用方临时格由 paramOwnMaxLen 独立强制构造，与尾槽标志无关
                                sig.inInlineLens[(size_t)pi] = std::max(pm.paramOwnMaxLen, it2->second.inlineLen);
                                sig.inInlineTerms[(size_t)pi] = 0;
                                continue;
                            }
                        }
                        // 前端 PerfEval 决策（只读打印类、全部实参最大长度已知）：字符串参数
                        // 借调用方终止符格，以别名指针形参传入，内容宽取全部调用点最大值。
                        {
                            const FuncParam& pm = fn.params[(size_t)pi];
                            const bool borrowTerm = pm.paramBorrowTerminated;
                            const long long borrowMax = pm.paramBorrowMaxLen;
                            const bool strParam = it2 != paramIn.end() && it2->second.types.size() == 1 &&
                                normalizeTypeName(*it2->second.types.begin()) == "string";
                            if (borrowTerm && strParam && borrowMax >= 0 && !writtenSlotKeys.count(slotKeyOf(fid, fi, pi))) {
                                // 调用点最大长已知：别名借格、格宽取最大值、不带尾槽（逻辑长走读点事实，同 sig259 口径）
                                sig.inAlias[(size_t)pi] = 1;
                                sig.inInlineLens[(size_t)pi] = borrowMax;
                                sig.inInlineTerms[(size_t)pi] = 0;
                                continue;
                            }
                        }
                        // 字符串/字节参数格内无唯一长度时借入读需内联定长信息，暂不别名（见 beginFunc 信息叠加面）
                        if (ci2.kind != CellKind::I64 && ci2.kind != CellKind::F64 && ci2.kind != CellKind::Bool &&
                            ci2.kind != CellKind::I32 && ci2.kind != CellKind::I128 && ci2.kind != CellKind::F32 &&
                            ci2.kind != CellKind::Tuple) continue;
                        if (writtenSlotKeys.count(slotKeyOf(fid, fi, pi))) continue;
                        {
                            // 纯标量寄存器值传放行（2026-12-29）：未写、无嵌套捕获时走原生 ABI
                            // 寄存器签名（签名 ty %aN + 调用点寄存器值），不再默认指针别名 ABI。
                            // 非* 开头变量永远不能持有堆存储（本条为栈/寄存器标量，无堆）。
                            const bool scalarReg9 = ci2.kind == CellKind::I64 || ci2.kind == CellKind::F64 ||
                                                    ci2.kind == CellKind::Bool || ci2.kind == CellKind::I32 ||
                                                    ci2.kind == CellKind::I128 || ci2.kind == CellKind::F32;
                            if (scalarReg9 && !hasNested9) continue;
                        }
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
                            if (ci.kind == CellKind::UnionCompact) { dynGone<void>("slowpath-promote-union-reset-out"); ci = CellInfo{}; }  // 慢路径桩：输出形参并集紧凑形态重置为空形态
                            sig.outKinds[(size_t)pi] = ci.kind;
                            sig.outTypes[(size_t)pi] = ci.typeName;
                            sig.outShapes[(size_t)pi] = ci.shape;
                        } else {
                            const auto it = paramIn.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci;
                            if (it != paramIn.end()) ci = promote(it->second);
                            else {
                                // 无调用点事实（定义后从未被调用的函数形参）：退回槽位扫描定型，免 Dyn 签名崩溃整程序
                                dynGone<void>("slowpath-uncalled-func-slotscan");  // 慢路径桩：无调用点事实退回槽位扫描定型，命中即崩溃
                                const auto sit3 = slotInfoByKey.find(slotKeyOf(fid, fi, pi));
                                if (sit3 != slotInfoByKey.end()) ci = sit3->second;
                            }
                            if (ci.kind == CellKind::UnionCompact) { dynGone<void>("slowpath-promote-union-reset-in"); ci = CellInfo{}; }  // 慢路径桩：输入形参并集紧凑形态重置为空形态
                            sig.inKinds[(size_t)pi] = ci.kind;
                            sig.inTypes[(size_t)pi] = ci.typeName;
                            sig.inShapes[(size_t)pi] = ci.shape;
                            if (pi < (int)sig.inInlineTerms.size() && sig.inInlineTerms[(size_t)pi]) {
                                sig.inKinds[(size_t)pi] = CellKind::Str;
                                sig.inTypes[(size_t)pi] = "string";
                            }
                            if (pi < (int)sig.inTagAlts.size() && sig.inTagAlts[(size_t)pi].size() >= 2) {
                                sig.inKinds[(size_t)pi] = CellKind::Tagged;
                                sig.inTypes[(size_t)pi] = "string";
                            }
                        }
                    }
                    // 函数值存储目标（多候选，FuncAddrAnalyzer 定案）：签名恒统一 通用值盒 形——
                    // 调用方按此分配输出格/输入格，被调帧槽位同用动态形，禁止按声明类型收窄
                    // （否则输出格按 Str 描述符写、调用方按 通用值盒 读，布局不一致）。
                    if (fn.funcAddrStoredTarget) {
                        sig.inKinds.assign((size_t)np, CellKind::Dyn);
                        sig.outKinds.assign((size_t)np, CellKind::Dyn);
                        sig.inTypes.assign((size_t)np, "");
                        sig.outTypes.assign((size_t)np, "");
                        sig.inShapes.assign((size_t)np, TupleShape{});
                        sig.outShapes.assign((size_t)np, TupleShape{});
                        sig.inAlias.assign((size_t)np, 0);
                        sig.inInlineTerms.assign((size_t)np, 0);
                        sig.inTagAlts.assign((size_t)np, {});
                    }
                    const long long key = ((long long)fid << 32) | (unsigned int)fi;
                    fnSigByKey[key] = sig;
                    fnSigBySym[functionSymbol(*sys, fid, fi)] = sig;
                }
            }
        }

        void Emitter::kindsCompatRounds() {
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
                            if (kindsInfoKeyOf(dk.first, dk.second) == want) continue;
                            if (outInfo.kind != CellKind::Dyn) {
                                dynGone<void>("slowpath-outsig-dyn-degrade");  // 慢路径桩：输出签名不合降级 Dyn 并动态化实参格，命中即崩溃
                                sig.outKinds[(size_t)pi] = CellKind::Dyn;
                                sig.outTypes[(size_t)pi] = "";
                                sig.outShapes[(size_t)pi] = TupleShape{};
                                changed = true;
                            }
                            // 实参格与（降级后的）签名不合 → 实参格动态化
                            if (kindsInfoKeyOf(dk.first, dk.second) != want || outInfo.kind == CellKind::Dyn) {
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
        }

        void Emitter::kindsCaptureSets() {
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

        void Emitter::kindsScanRunAll(ScanState& st) {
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

        Emitter::CellInfo Emitter::kindsAdjustInfo(ScanState& st, const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot) {
            // 箭头写回格：只被本函数触碰、结果类型为单一原生数值时按原生格定型；
            // 类型集为空但只有裸单箭头写回（隐式局部 s↑/s↓）时按检查期规则（none 裸箭头得 int-64）定型 8B。
            // 右操作数与左目标同格须逐步重读，不在此提升。
            if (!isParamSlot && a.arrowWrite && !a.arrowSameCell && a.shapes.empty()) {
                const auto tit0 = st.touched.find(key);
                if (tit0 != st.touched.end() && tit0->second.size() == 1 &&
                    !st.taintedFuncs.count(*tit0->second.begin())) {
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
                if (ci.kind == CellKind::UnionCompact) { Emitter::dynGone<void>("slowpath-promote-union-reset-stamp"); ci = CellInfo{}; }  // 慢路径桩：形参槽并集紧凑形态重置为空形态
                return ci;
            }
            if (a.bad || !a.hasAssign) return ci;
            const auto tit = st.touched.find(key);
            if (tit == st.touched.end() || tit->second.size() != 1) return ci;
            if (st.taintedFuncs.count(*tit->second.begin())) return ci;
            if (a.bytesLenVaries && ci.kind == CellKind::Bytes && st.lenUncertainRead.count(key) &&
                key.find("rpS$") == std::string::npos) {  // 池格（rpS$）恒内联：字面量存储单元不回退描述符
                // 变长 bytes 且有读点长度不定：内联格无长度元数据，回退描述符格带运行时长度
                dynGone<void>("slowpath-bytes-descriptor");  // 慢路径桩：变长 bytes 回退描述符格，命中即崩溃
                return infoForType("bytes");
            }
            const auto colIt = st.collapsedType.find(key);
            if (colIt != st.collapsedType.end()) {
                const std::string& ft = colIt->second;
                if (ft == "string") {
                    if (!a.strInlineBad && a.inlineLen > 0) {
                        CellInfo r = infoForType("string");
                        r.inlineLen = a.inlineLen;
                        r.inlineTerm = a.needsTerminator;
                        if (r.inlineTerm) termGone("termadd:scan565-collapsed-inlineTerm");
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
                    !st.noneObs[key]) {
                    CellInfo r = infoForType("string");
                    r.inlineLen = a.inlineLen;
                    r.inlineTerm = a.needsTerminator;
                    if (r.inlineTerm) termGone("termadd:scan595-onlySB-inlineTerm");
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
        }

        bool Emitter::kindsIsParamSlotKey(const std::string& key) {
            int f1 = -1, e1 = -1, s1 = -1;
            if (std::sscanf(key.c_str(), "%d:%d:%d", &f1, &e1, &s1) != 3) return false;
            if (f1 < 0 || f1 >= filePathsSize() || e1 < 0 || s1 < 0) return false;
            const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)f1]).parsed;
            if (e1 >= (int)pf2.functions.size()) return false;
            return s1 < (int)pf2.functions[(size_t)e1].params.size();
        }

        std::string Emitter::kindsInfoKeyOf(bool isCell, const std::string& key) {
            if (key.empty()) return "?";
            if (isCell) {
                const auto it = cellInfoBySym.find(key);
                if (it == cellInfoBySym.end()) return "dyn";
                return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
            }
            const auto it = slotInfoByKey.find(key);
            if (it == slotInfoByKey.end()) return "dyn";
            return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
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
                if (tn == "string" && !a.strInlineBad && a.inlineLen > 0) { info.inlineLen = a.inlineLen; info.inlineTerm = a.needsTerminator; if (info.inlineTerm) termGone("termadd:scan676-acc-inlineTerm"); }
                else if (tn == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) info.inlineLen = a.bytesInlineLen;
                else if (tn == "string") { info.nulTerm = true; termGone("termadd:scan678-nulTerm-stamp"); }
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
                if (pi < (int)s.inInlineLens.size()) info.inlineLen = s.inInlineLens[(size_t)pi];
                if (pi < (int)s.inInlineTerms.size() && s.inInlineTerms[(size_t)pi]) {
                    info.inlineTerm = true;
                    termGone("termadd:scan-sigInfoOf-inlineTerm");
                    info.nulTerm = false;
                }
                if (pi < (int)s.inTagAlts.size()) info.tagAlts = s.inTagAlts[(size_t)pi];
            }
            return info;
        }

        bool Emitter::sigIsNativeAbi(const long long key, const FunctionDecl& fn) {
            // 存储形态目标（funcAddrStoredTarget）按其 FnSig 定型：逐点常量折叠后经直调进入，
            // 统一值盒签名已删不再复活；折叠不了的间接调用在发射点落旧路径桩，与此处无关
            if (fn.params.empty()) return false;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return false;
            const FnSig& s = it->second;
            for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                // 常量化函数值参数不进签名（不落格、不传操作数），不参与原生 ABI 判定
                if (!fn.params[pi].output && fn.params[pi].paramFuncValue && fn.params[pi].paramFuncConstFile >= 0) continue;
                const CellKind k = fn.params[pi].output ? s.outKinds[pi] : s.inKinds[pi];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool Emitter::sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn) {
            // 同 sigIsNativeAbi：存储目标按 FnSig 定型（折叠直调），不复活值盒签名
            if (fn.params.empty()) return false;
            const auto it = fnSigBySym.find(sym);
            if (it == fnSigBySym.end()) return false;
            const FnSig& sg = it->second;
            if (sg.inKinds.size() != fn.params.size()) return false;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                // 常量化函数值参数不进签名（不落格、不传操作数），不参与原生 ABI 判定
                if (!fn.params[i].output && fn.params[i].paramFuncValue && fn.params[i].paramFuncConstFile >= 0) continue;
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
