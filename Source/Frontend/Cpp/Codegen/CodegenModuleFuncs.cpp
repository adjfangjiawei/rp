// 模块装配自由函数：函数帧搭建（beginFunc）、遗留调用与函数体发射（emitLegacy*/emitModuleFunctions；
// 顶层覆盖记账与初始化见 CodegenModuleTop.cpp，声明在 CodegenModuleInternal.h）。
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

        void beginFunc(Emitter& em, int encFunc, const FunctionDecl* fn) {
            if (em.pf) em.stmtDone.assign(em.pf->stmts.size(), 0);
            em.curEnc = encFunc;
            em.counter = 0;
            em.snapSlotByKey.clear();
            em.repTotalRegByExpr.clear();
            em.repCtrSlot.clear();
            em.flatPiecesState = FlatPiecesState();  // F: 函数体发射入口清空跟踪（SSA 不跨体沿用）
            em.rngThreadState.clear();  // rng 线程化状态不跨函数沿用
            if (fn) em.rngThreadRemain = 0;  // 剩余计数只在顶层帧有效（moduleIr 置总数，顶层 beginFunc 不清）
            em.litSourceState = LiteralSourceState();
            if (!em.outPending.empty() || !em.outPendingUnknown.empty()) OutEmitter(em).flushOutPending();  // 安全网（重置前）：上函数收尾应已落位（各 ret 路径的 line() 均先落位）
            em.outPendingStart = 0;
            em.outPosStatic = !fn && em.outTopEntry;  // 仅入口模块 rpInit 入口光标=0（BSS 初值）可编译期判定；用户函数入口不可知
            em.outPosStaticVal = 0;
            em.outSymGuard = false;
            em.outSymDom.clear();
            em.outSymDirty = false;
            em.outSymTermPos = std::string::npos;
            if (!fn && em.outTopEntry) { em.outSymValid = true; em.outSymCur = "0"; em.outSymLo = em.outSymHi = 0; }
            else { em.outSymValid = false; em.outSymCur.clear(); em.outSymLo = em.outSymHi = 0; }
            em.outPosGuard = false;
            em.tcoLabel.clear();
            em.tcoZeroSlots.clear();
            em.stmtTailCtx = false;
            em.tailCallRootExpr = -1;
            em.labelCtr = 0;
            em.retLabel = fn ? em.freshLabel() + "R" : std::string();
            int maxSlot = 0;
            const auto it = em.slotMaxByEnc.find(encFunc + 1);
            if (it != em.slotMaxByEnc.end()) maxSlot = it->second;
            if (fn) maxSlot = std::max(maxSlot, (int)fn->params.size());
            em.slotPtr.assign((size_t)maxSlot, "");
            KindsEmitter(em).computeKinds();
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
            em.cellStrLen.clear();
            em.tupleElemFacts.clear();
            for (int i = 0; i < maxSlot; ++i) {
                Emitter::CellInfo ci;
                if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output)
                    ci = CallEmitter(em).sigInfoOf(sigKey, true, i);
                else if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && nativeAbi) {
                    ci = CallEmitter(em).sigInfoOf(sigKey, false, i);
                    // 签名只带种类/类型名：内容已知内联定长从槽分类叠加（实参同长已由分类器保证）
                    const auto sit2 = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit2 != em.slotInfoByKey.end() && ci.kind == CellKind::Str && sit2->second.inlineLen >= 0) {
                        ci.inlineLen = sit2->second.inlineLen;
                        ci.inlineTerm = sit2->second.inlineTerm;
                        if (ci.inlineTerm) em.termGone("termadd:beginFunc-copy-inlineTerm");
                        if (ci.inlineTerm) ci.nulTerm = false;
                    }
                }
                else {
                    const auto sit = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit != em.slotInfoByKey.end()) ci = sit->second;
                    if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output) { ci.inlineLen = -1; ci.nulTerm = false; }  // 输出形参写回调用方格，不内联
                    else if (fn && i < (int)fn->params.size()) ci.nulTerm = false;  // 输入形参借入缓冲，不带终止符
                    if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && ci.kind == CellKind::Dyn && (nativeAbi || isAliasParam(i)))
                        ci = CallEmitter(em).sigInfoOf(sigKey, false, i);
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
                    const std::string ty = KindsEmitter(em).tyForInfo(ci);
                    em.line(s + " = alloca " + ty);
                    em.line("store " + ty + " " + em.zeroTextForInfo(ci) + ", ptr " + s);
                } else {
                    em.dynGone<void>("slot-alloca-dyn");  // 极严重(已删路径): 动态形态槽位原用通用值盒, 已删, 命中即崩溃
                }
            }
            if (fn) {
                for (int i = 0; i < (int)fn->params.size(); ++i) {
                    if (fn->params[(size_t)i].output) {
                        // 输出参数初值：入口先写系统字面量 "none"（首次赋值前读得此值，规范 §1）；
                        // 输出槽形态随签名：描述符槽存池指针描述符，内联槽拷 4 字节
                        const Emitter::CellInfo& oci = em.curSlotInfo[(size_t)i];
                        const std::string& oslot = em.slotPtr[(size_t)i];
                        if (!oslot.empty() && (oci.kind == CellKind::Str || oci.kind == CellKind::Bytes)) {
                            const bool isBytes = oci.kind == CellKind::Bytes;
                            const std::string sym = LiteralEmitter(em).litSymFor(em.fileId, 't', 0, "none", isBytes);
                            const std::string src = em.fresh();
                            em.line(src + " = getelementptr inbounds [4 x i8], ptr @" + sym + ", i64 0, i64 0");
                            if (oci.inlineLen >= 4) {
                                const std::string dst = em.fresh();
                                em.line(dst + " = getelementptr inbounds [" + std::to_string(oci.inlineLen) + " x i8], ptr " + oslot + ", i64 0, i64 0");
                                em.line(em.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + src + ", i64 4)");
                            } else if (!isBytes) {
                                const std::string desc = em.fresh();
                                em.line(desc + " = insertvalue %rp.Str zeroinitializer, ptr " + src + ", 0");
                                em.line("store %rp.Str " + desc + ", ptr " + oslot);
                            } else {
                                const Emitter::TVal dv = ValueEmitter(em).makeBytesFromParts(src, "0", "4", "0", 0);
                                em.line("store %rp.Bytes " + dv.v + ", ptr " + oslot);
                            }
                            em.cellLen[oslot] = 4;
                        }
                        continue;
                    }
                    {
                        // 运行期虚重复形参：隐藏寄存器参数载快照总份数，落形参快照槽（规范 3.2）
                        int hr9 = 0;
                        for (int j9 = 0; j9 < i; ++j9)
                            if (!fn->params[(size_t)j9].output && fn->params[(size_t)j9].paramRepSnap) ++hr9;
                        if (fn->params[(size_t)i].paramRepSnap && !em.slotPtr[(size_t)i].empty())
                            ValueEmitter(em).storeSnapVal(em.slotPtr[(size_t)i], "%aR" + std::to_string(hr9));
                    }
                    if (isAliasParam(i)) {
                        // 别名形参：槽即调用方格指针，登记最大宽为长度事实（独立体读点折叠通道；
                        // 逐调用点精确长度在内联帧由实参值给出，与槽宽事实无关）
                        const Emitter::CellInfo& aci = em.curSlotInfo[(size_t)i];
                        if (!em.slotPtr[(size_t)i].empty() && (aci.kind == CellKind::Str || aci.kind == CellKind::Bytes) && aci.inlineLen >= 0)
                            em.cellLen[em.slotPtr[(size_t)i]] = aci.inlineLen;
                        continue;
                    }
                    if (em.slotPtr[(size_t)i].empty()) continue;  // 常量化函数值参数等未分配槽位：入参不落格
                    if (nativeAbi) {
                        Emitter::TVal av = ValueEmitter(em).makeNativeT(CallEmitter(em).sigInfoOf(sigKey, false, i), "%a" + std::to_string(i), 3);
                        const Emitter::CellInfo& pci = em.curSlotInfo[(size_t)i];
                        if ((pci.kind == CellKind::Str || pci.kind == CellKind::Bytes) && pci.inlineLen >= 0) {
                            // 形参内联定宽槽：入参描述符只传字节指针（虚重复实参指向基底），按槽宽整块拷入槽首；
                            // 逻辑长度走读点 cellLen 事实（与参数规划最大长同源），Str 描述符本身无长度字段
                            std::string srcPtr = ValueEmitter(em).extractField(av.ty == "%rp.Bytes" ? "%rp.Bytes" : "%rp.Str", av.v, 0);
                            if (av.ty == "%rp.Bytes") {
                                const std::string off = ValueEmitter(em).extractField("%rp.Bytes", av.v, 1);
                                const std::string gp2 = em.fresh();
                                em.line(gp2 + " = getelementptr inbounds i8, ptr " + srcPtr + ", i64 " + off);
                                srcPtr = gp2;
                            }
                            const std::string dst = em.fresh();
                            em.line(dst + " = getelementptr inbounds [" + std::to_string(pci.inlineLen) + " x i8], ptr " + em.slotPtr[(size_t)i] + ", i64 0, i64 0");
                            em.line(em.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + srcPtr + ", i64 " + std::to_string(pci.inlineLen) + ")");
                            em.cellLen[em.slotPtr[(size_t)i]] = pci.inlineLen;
                        } else StoreEmitter(em).storeTyped(em.slotPtr[(size_t)i], av, em.curSlotInfo[(size_t)i], -1, false);
                    } else StoreEmitter(em).storeInputParam(em.slotPtr[(size_t)i], "%a" + std::to_string(i));
                }
            }
            CallEmitter(em).setupPrivSlots(encFunc, fn);
            // TCO 回边头：纯标量原生 ABI、无输出/别名/函数值/快照形参、无私有影子格、帧槽非 SSA 直传/常量格托管时，
            // 在参数绑定之后、函数体之前落回边头标号并快照入口事实（新帧语义镜像）；尾位置自递归调用据此转回边
            // （emitCallT 门 + emitTcoRestart）。非 * 开头变量永远不能持有堆存储（本条全为帧槽/寄存器标量，无堆）。
            if (fn && encFunc >= 0 && nativeAbi && em.privPtrByBase.empty()) {
                const auto fsIt9 = em.fnSigByKey.find(sigKey);
                bool tcoOk9 = fsIt9 != em.fnSigByKey.end();
                for (int i = 0; tcoOk9 && i < (int)fn->params.size(); ++i) {
                    const FuncParam& pm9 = fn->params[(size_t)i];
                    const Emitter::CellInfo ci9 = CallEmitter(em).sigInfoOf(sigKey, false, i);
                    const bool scalar9 = ci9.kind == CellKind::I64 || ci9.kind == CellKind::F64 || ci9.kind == CellKind::Bool ||
                                         ci9.kind == CellKind::I32 || ci9.kind == CellKind::I128 || ci9.kind == CellKind::F32;
                    const std::string slot9 = i < (int)em.slotPtr.size() ? em.slotPtr[(size_t)i] : std::string();
                    const std::string key9 = slot9.size() > 1 ? Emitter::stripCopySuffix(slot9.substr(1)) : std::string();
                    const bool alias9 = i < (int)fsIt9->second.inAlias.size() && fsIt9->second.inAlias[(size_t)i];
                    if (pm9.output || pm9.paramFuncValue || pm9.paramRepSnap || !scalar9 || alias9 ||
                        slot9.size() < 3 || slot9[0] != '%' || slot9[1] != 's' ||
                        em.ssaForwardKeys.count(key9) || em.constCellBySym.count(key9))
                        tcoOk9 = false;
                }
                for (size_t i9 = (size_t)fn->params.size(); tcoOk9 && i9 < em.slotPtr.size(); ++i9) {
                    const std::string& slot9 = em.slotPtr[i9];
                    if (slot9.size() >= 3 && slot9[0] == '%' && slot9[1] == 's' &&
                        em.ssaForwardKeys.count(Emitter::stripCopySuffix(slot9.substr(1))))
                        tcoOk9 = false;
                }
                if (tcoOk9) {
                    em.tcoLabel = em.freshLabel() + "TCO";
                    em.tcoEntryFacts = em.snapFacts();
                    em.tcoEntryFp = em.flatPiecesState;
                    em.tcoEntryTag = em.regTagBySym;
                    em.tcoEntryPayload = em.regPayloadBySym;
                    em.tcoEntryTuple = em.tupleElemFacts;
                    for (size_t i9 = (size_t)fn->params.size(); i9 < em.slotPtr.size(); ++i9) {
                        const std::string& slot9 = em.slotPtr[i9];
                        if (slot9.size() >= 3 && slot9[0] == '%' && slot9[1] == 's')
                            em.tcoZeroSlots.push_back((int)i9);
                    }
                    em.line("br label %" + em.tcoLabel);
                    em.block(em.tcoLabel);
                    // 帧槽 SSA 前向在回边上失效：体内读点一律 load 槽（新实参/清零值），杜绝入口 SSA 跨迭代冒充
                    for (const std::string& slot9 : em.slotPtr)
                        if (slot9.size() >= 3 && slot9[0] == '%' && slot9[1] == 's')
                            em.ssaForwardBySym.erase(Emitter::stripCopySuffix(slot9.substr(1)));
                }
            }
        }

        void emitLegacyCall(Emitter& em, const rp::modules::System& system, const CallSite& call) {
            if (call.exprIndex >= 0) { (void)ValueEmitter(em).emitValue(call.exprIndex); return; }
            if (call.targetFunc < 0 || call.targetFile < 0) return;
            const std::string sym = em.symOf(call.targetFile, call.targetFunc);
            CallEmitter(em).ensureFnDeclare(sym, functionAt(system, call.targetFile, call.targetFunc));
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
                // 从未被引用的函数不发射定义（无直调、无存储候选、非导出、非嵌套）：其形参
                // 无任何调用点事实、签名不可定型（Dyn 桩会崩溃整程序）；死定义无运行时职责
                if (!fn.exported && fn.parentFunc < 0) {
                    // 引用扫描须跨文件：跨文件直调/函数值引用在本文件 pf.calls 中不可见（误跳过致链接未定义符号）
                    bool referenced9 = false;
                    for (int fid9 = 0; fid9 < (int)system.filePaths().size() && !referenced9; ++fid9) {
                        const ParsedFile& pf9 = system.file(system.filePaths()[(size_t)fid9]).parsed;
                        for (const CallSite& cs9 : pf9.calls) {
                            if (cs9.targetFile == pf.fileId && cs9.targetFunc == fi) { referenced9 = true; break; }
                            for (const auto& cd9 : cs9.viaFuncCands)
                                if (cd9.first == pf.fileId && cd9.second == fi) { referenced9 = true; break; }
                            if (referenced9) break;
                        }
                        if (!referenced9) {
                            for (const Expr& ex9 : pf9.exprs) {
                                if (ex9.funcRefFile == pf.fileId && ex9.funcRefFunc == fi) { referenced9 = true; break; }
                                if (ex9.funcSlotConstFile == pf.fileId && ex9.funcSlotConstFunc == fi) { referenced9 = true; break; }
                            }
                        }
                    }
                    if (!referenced9) continue;
                    // 全部调用点逐点折叠内联（规范 3.12/3.13）：定义体永不经普通调用进入，
                    // 且多候选函数值签名为 Dyn、硬发定义必崩——跳过定义，折叠站点直达被调者。
                    // 存储候选（funcAddrStoredTarget）同样适用：其全部到达站点（直调与候选穿透）
                    // 逐点折叠时定义永不被进入（fn312 形态）；任一站点不可折叠则照常发定义定型
                    if (CallEmitter(em).callSitesAllInlineFoldable(fi)) continue;
                }
                const char* linkage = fn.parentFunc >= 0 ? "define internal void @" : (fn.exported ? "define void @" : "define hidden void @");
                const long long fsigKey = ((long long)pf.fileId << 32) | (unsigned int)fi;
                const bool nativeAbi = em.sigIsNativeAbi(fsigKey, fn);
                const auto fsigIt = em.fnSigByKey.find(fsigKey);
                std::string sig;
                for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                    // 常量化函数值参数不进签名（与声明/调用同序跳过）
                    if (!fn.params[pi].output && fn.params[pi].paramFuncValue && fn.params[pi].paramFuncConstFile >= 0) continue;
                    if (!sig.empty()) sig += ", ";
                    if (!fn.params[pi].output && fsigIt != em.fnSigByKey.end() &&
                        pi < fsigIt->second.inAlias.size() && fsigIt->second.inAlias[pi])
                        sig += "ptr %a" + std::to_string(pi);
                    else if (nativeAbi) {
                        const Emitter::CellInfo ci = CallEmitter(em).sigInfoOf(fsigKey, fn.params[pi].output, (int)pi);
                        const std::string ty = KindsEmitter(em).tyForInfo(ci);
                        sig += fn.params[pi].output ? ty + "* %a" + std::to_string(pi) : ty + " %a" + std::to_string(pi);
                    } else sig += fn.params[pi].output ? "ptr %a" + std::to_string(pi) : em.dynGone<std::string>("fn-sig-dyn-param") + std::to_string(pi);
                }
                {
                    // 运行期虚重复形参：签名尾随隐藏 i64 快照参数（寄存器穿透，规范 3.2）
                    int hr9 = 0;
                    for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                        if (fn.params[pi].output) continue;
                        if (fsigIt != em.fnSigByKey.end() && pi < fsigIt->second.inRepSnap.size() && fsigIt->second.inRepSnap[pi]) {
                            if (!sig.empty()) sig += ", ";
                            sig += "i64 %aR" + std::to_string(hr9++);
                        }
                    }
                }
                for (const auto& ci : em.capturesByKey[fsigKey]) {
                    if (!sig.empty()) sig += ", ";
                    sig += "ptr %c" + std::to_string(ci.owner) + "_" + std::to_string(ci.slot);
                }
                em.ir += linkage;
                em.ir += em.symOf(pf.fileId, fi);
                em.ir += "(" + sig + ") {\nentry:\n";
                beginFunc(em, fi, &fn);
                if (fn.bodyBegin >= 0) StmtEmitter(em).emitStmtRange(fn.bodyBegin, fn.bodyEnd, true);
                else emitLegacyBody(em, system, pf, fi, callsByFunc, varsByFunc, coveredVars, coveredCalls);
                if (!em.retLabel.empty()) {
                    em.line("br label %" + em.retLabel);
                    em.ir += em.retLabel + ":\n";
                }
                OutEmitter(em).finishScr();
                em.ir += "  ret void\n}\n";
            }
        }
    }  // namespace detail
}  // namespace rp::cli
