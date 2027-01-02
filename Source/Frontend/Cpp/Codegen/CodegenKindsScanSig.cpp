// Emitter 方法定义：kinds 签名构建三件（kindsBuildSignatures/kindsCompatRounds/
// kindsCaptureSets；原在 CodegenKindsScan.cpp，扫描主干在该文件）。
#include "CodegenEmitter.h"
#include "KindsScanEmitter.h"
#include "CodegenKindsScanState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void KindsScanEmitter::kindsBuildSignatures(std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn, const std::set<std::string>& writtenSlotKeys) {
            // 函数签名：输入取实参并集，输出取体内赋值并集
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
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
                                    em_.termGone("termadd:sig259-ownparam");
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
                            if (ci.kind == CellKind::UnionCompact) { em_.dynGone<void>("slowpath-promote-union-reset-out"); ci = CellInfo{}; }  // 慢路径桩：输出形参并集紧凑形态重置为空形态
                            sig.outKinds[(size_t)pi] = ci.kind;
                            sig.outTypes[(size_t)pi] = ci.typeName;
                            sig.outShapes[(size_t)pi] = ci.shape;
                        } else {
                            const auto it = paramIn.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci;
                            if (it != paramIn.end()) ci = promote(it->second);
                            else {
                                // 无调用点事实（定义后从未被调用的函数形参）：退回槽位扫描定型，免 Dyn 签名崩溃整程序
                                em_.dynGone<void>("slowpath-uncalled-func-slotscan");  // 慢路径桩：无调用点事实退回槽位扫描定型，命中即崩溃
                                const auto sit3 = em_.slotInfoByKey.find(slotKeyOf(fid, fi, pi));
                                if (sit3 != em_.slotInfoByKey.end()) ci = sit3->second;
                            }
                            if (ci.kind == CellKind::UnionCompact) { em_.dynGone<void>("slowpath-promote-union-reset-in"); ci = CellInfo{}; }  // 慢路径桩：输入形参并集紧凑形态重置为空形态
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
                    em_.fnSigByKey[key] = sig;
                    em_.fnSigBySym[functionSymbol(*em_.sys, fid, fi)] = sig;
                }
            }
        }

        void KindsScanEmitter::kindsCompatRounds() {
            for (int round = 0; round < 4; ++round) {
                bool changed = false;
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        const FunctionDecl& fnT = functionAt(*em_.sys, cs.targetFile, cs.targetFunc);
                        FnSig& sig = em_.fnSigByKey[((long long)cs.targetFile << 32) | (unsigned int)cs.targetFunc];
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
                            const std::string want = std::to_string((int)outInfo.kind) + ":" + outInfo.typeName + ":" + em_.shapeSigOf(outInfo.shape);
                            if (kindsInfoKeyOf(dk.first, dk.second) == want) continue;
                            if (outInfo.kind != CellKind::Dyn) {
                                em_.dynGone<void>("slowpath-outsig-dyn-degrade");  // 慢路径桩：输出签名不合降级 Dyn 并动态化实参格，命中即崩溃
                                sig.outKinds[(size_t)pi] = CellKind::Dyn;
                                sig.outTypes[(size_t)pi] = "";
                                sig.outShapes[(size_t)pi] = TupleShape{};
                                changed = true;
                            }
                            // 实参格与（降级后的）签名不合 → 实参格动态化
                            if (kindsInfoKeyOf(dk.first, dk.second) != want || outInfo.kind == CellKind::Dyn) {
                                CellInfo dyn;
                                if (dk.first) em_.cellInfoBySym[dk.second] = dyn;
                                else em_.slotInfoByKey[dk.second] = dyn;
                                changed = true;
                            }
                        }
                    }
                }
                if (!changed) break;
            }
        }

        void KindsScanEmitter::kindsCaptureSets() {
            std::map<long long, std::set<std::pair<int, int>>> capSets;
            const auto keyOf2 = [](int fid, int fi) { return ((long long)fid << 32) | (unsigned int)fi; };
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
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
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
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
            for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    std::vector<CaptureInfo> v;
                    for (const auto& pr : capSets[keyOf2(fid, fi)]) {
                        CaptureInfo ci;
                        ci.owner = pr.first;
                        ci.slot = pr.second;
                        const auto it = em_.slotInfoByKey.find(slotKeyOf(fid, pr.first, pr.second));
                        const CellInfo inf = it == em_.slotInfoByKey.end() ? CellInfo{} : it->second;
                        v.push_back(ci);
                    }
                    if (!v.empty()) {
                        em_.capturesByKey[keyOf2(fid, fi)] = v;
                        em_.capturesBySym[functionSymbol(*em_.sys, fid, fi)] = v;
                    }
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli
