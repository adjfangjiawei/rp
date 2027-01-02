// 模块 IR 生成（#18 F4 + #20）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性；变量声明/赋值按绑定生成全局单元存取（块变量/真全局/专有）
// 与局部槽位存取。符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
// 跨文件引用在链接时解析；无函数文件仍返回骨架阶段的空模块文本。
#include "Codegen.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <functional>

#include "ModuleInternal.h"
#include "CodegenEmitter.h"
#include "StrCompare.h"
#include "Backend.h"  // defaultTargetTriple()：直写 syscall 门控须跟后端真实代码生成三元组

namespace rp::cli {
    namespace detail {

        inline void Emitter::emitStmtRange(int b, int e, bool tail) {
            if (b < 0) return;
            const bool savedTailCtx9 = stmtTailCtx;
            const int savedTailRoot9 = tailCallRootExpr;
            std::vector<int> direct9;
            for (int i9 = b; i9 < e && i9 < (int)pf->stmts.size();) {
                const int nx9 = rp::modules::stmtSpanEnd(pf->stmts, i9);
                if (pf->stmts[(size_t)i9].enclosingFunc == curEnc && !pf->stmts[(size_t)i9].dead) direct9.push_back(i9);
                i9 = nx9 > i9 ? nx9 : i9 + 1;
            }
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
                        stmtTailCtx = false; tailCallRootExpr = -1;  // print 直打折叠不是尾调用点
                        for (int j = i; j < i + run && j < (int)stmtDone.size(); ++j) stmtDone[(size_t)j] = 1;
                        emitPrintRegTagRun(fkey, run);
                        i += run;
                        continue;
                    }
                }
                // 连续 print 融合：小整数+静态文本段一次容量判定与一次游标写回（语句序步骤）
                if (pf->stmts[(size_t)i].kind == StmtKind::PrintStmt &&
                    !(i < (int)stmtDone.size() && stmtDone[(size_t)i])) {
                    const auto stepAtR = [&](int p, FusionAct& act) -> bool {
                        if (p < 0 || p >= e || p >= (int)pf->stmts.size()) return false;
                        act.type = pf->stmts[(size_t)p].kind == StmtKind::PrintStmt ? 0 : 1;
                        act.idx = p;
                        return true;
                    };
                    const int frun = printFusionRunSteps(stepAtR, i);
                    if (frun >= 2) {
                        stmtTailCtx = false; tailCallRootExpr = -1;  // print 融合直打不是尾调用点
                        for (int j = i; j < i + frun && j < (int)stmtDone.size(); ++j) stmtDone[(size_t)j] = 1;
                        emitPrintFusionSteps(stepAtR, i, frun);
                        i += frun;
                        continue;
                    }
                }
                if (!(i < (int)stmtDone.size() && stmtDone[(size_t)i])) {
                    if (i < (int)stmtDone.size()) stmtDone[(size_t)i] = 1;
                    // TCO 尾位置：本区间在尾部（tail）且其后直接子句仅剩裸 return（↑）时本句为函数尾位；
                    // if/switch 分支据 stmtTailCtx 向下传递；根 call 语句登记尾调根表达式（仅裸 call 语句可转回边）
                    bool effTail9 = tail;
                    if (effTail9) {
                        for (const int dj9 : direct9) {
                            if (dj9 > i && pf->stmts[(size_t)dj9].kind != StmtKind::ReturnStmt) { effTail9 = false; break; }
                        }
                    }
                    stmtTailCtx = effTail9;
                    const Stmt& st9 = pf->stmts[(size_t)i];
                    tailCallRootExpr = (effTail9 && st9.kind == StmtKind::ExprStmt && st9.expr >= 0 &&
                                        st9.expr < (int)pf->exprs.size() && pf->exprs[(size_t)st9.expr].kind == ExprKind::Call)
                                           ? st9.expr : -1;
                    emitStmt(pf->stmts[(size_t)i]);
                }
                i = nx > i ? nx : i + 1;
            }
            stmtTailCtx = savedTailCtx9;
            tailCallRootExpr = savedTailRoot9;
        }

        // 函数入口布格：输出参数格直接用入参 ptr，输入参数与局部一律新建格并清零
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
            if (!em.outPending.empty() || !em.outPendingUnknown.empty()) em.flushOutPending();  // 安全网（重置前）：上函数收尾应已落位（各 ret 路径的 line() 均先落位）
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
            em.cellStrLen.clear();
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
                    if (fn->params[(size_t)i].output) {
                        // 输出参数初值：入口先写系统字面量 "none"（首次赋值前读得此值，规范 §1）；
                        // 输出槽形态随签名：描述符槽存池指针描述符，内联槽拷 4 字节
                        const Emitter::CellInfo& oci = em.curSlotInfo[(size_t)i];
                        const std::string& oslot = em.slotPtr[(size_t)i];
                        if (!oslot.empty() && (oci.kind == CellKind::Str || oci.kind == CellKind::Bytes)) {
                            const bool isBytes = oci.kind == CellKind::Bytes;
                            const std::string sym = em.litSymFor(em.fileId, 't', 0, "none", isBytes);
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
                                const Emitter::TVal dv = em.makeBytesFromParts(src, "0", "4", "0", 0);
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
                            em.storeSnapVal(em.slotPtr[(size_t)i], "%aR" + std::to_string(hr9));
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
                        Emitter::TVal av = em.makeNativeT(em.sigInfoOf(sigKey, false, i), "%a" + std::to_string(i), 3);
                        const Emitter::CellInfo& pci = em.curSlotInfo[(size_t)i];
                        if ((pci.kind == CellKind::Str || pci.kind == CellKind::Bytes) && pci.inlineLen >= 0) {
                            // 形参内联定宽槽：入参描述符只传字节指针（虚重复实参指向基底），按槽宽整块拷入槽首；
                            // 逻辑长度走读点 cellLen 事实（与参数规划最大长同源），Str 描述符本身无长度字段
                            std::string srcPtr = em.extractField(av.ty == "%rp.Bytes" ? "%rp.Bytes" : "%rp.Str", av.v, 0);
                            if (av.ty == "%rp.Bytes") {
                                const std::string off = em.extractField("%rp.Bytes", av.v, 1);
                                const std::string gp2 = em.fresh();
                                em.line(gp2 + " = getelementptr inbounds i8, ptr " + srcPtr + ", i64 " + off);
                                srcPtr = gp2;
                            }
                            const std::string dst = em.fresh();
                            em.line(dst + " = getelementptr inbounds [" + std::to_string(pci.inlineLen) + " x i8], ptr " + em.slotPtr[(size_t)i] + ", i64 0, i64 0");
                            em.line(em.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + srcPtr + ", i64 " + std::to_string(pci.inlineLen) + ")");
                            em.cellLen[em.slotPtr[(size_t)i]] = pci.inlineLen;
                        } else em.storeTyped(em.slotPtr[(size_t)i], av, em.curSlotInfo[(size_t)i], -1, false);
                    } else em.storeInputParam(em.slotPtr[(size_t)i], "%a" + std::to_string(i));
                }
            }
            em.setupPrivSlots(encFunc, fn);
            // TCO 回边头：纯标量原生 ABI、无输出/别名/函数值/快照形参、无私有影子格、帧槽非 SSA 直传/常量格托管时，
            // 在参数绑定之后、函数体之前落回边头标号并快照入口事实（新帧语义镜像）；尾位置自递归调用据此转回边
            // （emitCallT 门 + emitTcoRestart）。非 * 开头变量永远不能持有堆存储（本条全为帧槽/寄存器标量，无堆）。
            if (fn && encFunc >= 0 && nativeAbi && em.privPtrByBase.empty()) {
                const auto fsIt9 = em.fnSigByKey.find(sigKey);
                bool tcoOk9 = fsIt9 != em.fnSigByKey.end();
                for (int i = 0; tcoOk9 && i < (int)fn->params.size(); ++i) {
                    const FuncParam& pm9 = fn->params[(size_t)i];
                    const Emitter::CellInfo ci9 = em.sigInfoOf(sigKey, false, i);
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
                    if (em.callSitesAllInlineFoldable(fi)) continue;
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
                        const Emitter::CellInfo ci = em.sigInfoOf(fsigKey, fn.params[pi].output, (int)pi);
                        const std::string ty = em.tyForInfo(ci);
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
                if (fn.bodyBegin >= 0) em.emitStmtRange(fn.bodyBegin, fn.bodyEnd, true);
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
                            const int frun = em.printFusionRunSteps(stepAtT, (int)evi);
                            if (frun >= 2) {
                                // 栈缓冲候选：融合段须覆盖其后全部事件（之后无任何发射行）、文件无函数定义
                                //（无跨函数缓冲状态）；融合内再复核入口光标 0 与最坏总长上限
                                if (em.outTopEntry && pf.functions.empty() && evi + (size_t)frun == events.size())
                                    em.outStackCap = 4096;
                                em.emitPrintFusionSteps(stepAtT, (int)evi, frun);
                                em.outStackCap = 0;
                                evi += (size_t)(frun - 1);
                                continue;
                            }
                        }
                        em.emitStmt(pf.stmts[(size_t)ev.idx]);
                    }
                    else if (ev.kind == 1) emitLegacyCall(em, system, pf.calls[(size_t)ev.idx]);
                    else em.emitVarStmtByIndex(ev.idx);
                }
                em.inTopInit = false;
                em.flushOutPending(true);  // rpInit 收尾确定点：待落位已知文本池直写（跳过缓冲搬运），其后即全缓冲尾刷
                {
                    // 尾直写：顶层静态融合段为程序唯一输出且入口光标 0 时，缓冲整段一次直写替代 outflush 调用
                    //（全局缓冲变体删游标写回行；引用消失后 @.rp.outbuf/@.rp.outcur 与 @rp.rt.outflush 定义
                    // 随运行时切片引用可达性裁剪一并消失）
                    bool globalDirect = false;
                    if (!em.outStackBuf.empty()) {
                        const std::string sb = em.outStackBuf, sty = em.outStackTy, spos = em.outStackPos;
                        em.emitDirectWrite(sb, sty, spos);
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
                        em.emitDirectWrite("@.rp.outbuf", "[65536 x i8]", tp);
                        globalDirect = true;
                    }
                    if (!globalDirect && em.ir.find("@.rp.outbuf") != std::string::npos)
                        em.ir += "  call void @rp.rt.outflush()\n";  // 程序退出前写出全缓冲尾批（全缓冲架构的收尾刷新点）；全程无输出（缓冲未被引用）时尾刷为死路径，编译期判定跳过
                }
                em.finishScr();
                if (intoMain) {
                    em.ir += "  ret i32 0\n}\n";  // @main 收尾：上方 flushOutPending(true)+尾刷已落位，直返 0
                } else {
                    em.ir += "  ret void\n}\n";
                    em.ir += "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @";
                    em.ir += initSym;
                    em.ir += ", ptr null }]\n";
                }
        }


        // 按需符号收集裁剪：删除当前模块全文未被引用的运行时声明行——外部函数 declare、
        // %rp.Str/%rp.Bytes 类型声明、@.rp.s.* 内置常量。引用按符号名全文出现次数判定
        // （声明行自身恰出现 1 次；名字后紧跟字母/数字不算同名引用：@write 不被 @writev
        // 误留存、@.rp.s.tn.int 与 .intcore 互不干扰）。未引用声明本不产代码，裁剪只省
        // 前端文本与 LLVM 解析节点；泛误留存无害。连跑两轮剥净 declare 牵连的类型声明。
        std::string pruneUnreferencedRtSyms(const std::string& text) {
            // 行视图迭代（与旧切分逐字等价：文本以 \n 结尾不产生空尾行，末行无 \n 仍为一行，
            // 输出行尾恒补 \n）；候选符号识别口径与旧版逐字一致。
            const auto identChar = [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            };
            const auto tokenChar = [&](char c) {
                return identChar(c) || c == '.' || c == '$' || c == '-';
            };
            const auto forEachLine = [&](auto&& fn) {
                const std::string_view sv(text);
                for (size_t b = 0; b < sv.size();) {
                    const size_t e = sv.find('\n', b);
                    if (e == std::string_view::npos) { fn(sv.substr(b), b); break; }
                    fn(sv.substr(b, e - b), b);
                    b = e + 1;
                }
            };
            // 候选行首字符互斥（d/%/@），先分派再比对前缀——每行 4 次前缀比较在百万行上可观
            const auto candidateOf = [](std::string_view ln) -> std::string_view {
                if (ln.empty()) return {};
                switch (ln[0]) {
                    case 'd':
                        if (ln.starts_with("declare ")) {
                            const size_t at = ln.find('@');
                            const size_t lp = at == std::string_view::npos ? at : ln.find('(', at);
                            if (at != std::string_view::npos && lp != std::string_view::npos && lp > at)
                                return ln.substr(at, lp - at);
                        }
                        return {};
                    case '%':
                        if (ln.starts_with("%rp.Str = type")) return "%rp.Str";
                        if (ln.starts_with("%rp.Bytes = type")) return "%rp.Bytes";
                        return {};
                    case '@':
                        if (ln.starts_with("@.rp.s.")) {
                            const size_t eq = ln.find(" =");
                            if (eq != std::string_view::npos) return ln.substr(0, eq);
                        }
                        return {};
                    default:
                        return {};
                }
            };
            // 候选集：视图指向 text（调用期存活），去重后计数。无候选时输出与旧重建一致
            // （仅末行缺 \n 时补一字符），免整文重建。
            std::vector<std::string_view> cand;
            std::vector<size_t> candLineStarts;
            {
                std::unordered_set<std::string_view> seen;
                forEachLine([&](std::string_view ln, size_t lineStart) {
                    const std::string_view sym = candidateOf(ln);
                    if (sym.empty()) return;
                    candLineStarts.push_back(lineStart);
                    if (seen.insert(sym).second) cand.push_back(sym);
                });
            }
            if (cand.empty()) {
                std::string out = text;
                if (!out.empty() && out.back() != '\n') out += '\n';
                return out;
            }
            // 简单名（@/% 后全为 token 字符）走下方字典树单趟计数；含引号等非 token 字符的
            // 名回退旧法逐名全量 find，语义逐字保持。
            const auto simpleName = [&](std::string_view s) {
                if (s.size() < 2 || (s[0] != '@' && s[0] != '%')) return false;
                for (size_t i = 1; i < s.size(); ++i)
                    if (!tokenChar(s[i])) return false;
                return true;
            };
            std::unordered_map<std::string_view, long long> counts;
            {
                std::vector<std::string_view> simpleCand;
                std::vector<std::string_view> complexCand;
                for (const std::string_view s : cand) {
                    if (simpleName(s)) simpleCand.push_back(s);
                    else complexCand.push_back(s);
                }
                // 简单名计数：候选名册建前缀字典树，全文仅在 @/% 起始处起步多模式匹配——
                // 模式在深度 d 处为终结节点且其后字符非 identChar（或已达文末）计一次，
                // 与旧逐名 find 计数（子串出现且后随字符非 identChar）逐次等价：每次匹配
                // 出现恰在 @(%) 起始被走出一次，长短模式在同起点可同计（与旧法同）。
                // 扫描成本与文本长度成正比、与候选数无关（路径深度 ≤ 最长候选名）。
                std::vector<long long> patCounts(simpleCand.size(), 0);
                if (!simpleCand.empty()) {
                    struct TrieNode {
                        std::vector<std::pair<char, int>> child;
                        int pat = -1;
                    };
                    std::vector<TrieNode> nodes(1);
                    for (int pi = 0; pi < (int)simpleCand.size(); ++pi) {
                        int node = 0;
                        for (const char ch : simpleCand[(size_t)pi]) {
                            int next = -1;
                            for (const auto& [c2, to] : nodes[(size_t)node].child)
                                if (c2 == ch) { next = to; break; }
                            if (next < 0) {
                                next = (int)nodes.size();
                                nodes[(size_t)node].child.emplace_back(ch, next);
                                nodes.emplace_back();
                            }
                            node = next;
                        }
                        nodes[(size_t)node].pat = pi;
                    }
                    const std::string_view sv(text);
                    for (size_t i = 0; i < sv.size(); ++i) {
                        const char c0 = sv[i];
                        if (c0 != '@' && c0 != '%') continue;
                        int node = 0;
                        for (size_t d = 0; i + d < sv.size(); ++d) {
                            const char ch = sv[i + d];
                            int next = -1;
                            for (const auto& [c2, to] : nodes[(size_t)node].child)
                                if (c2 == ch) { next = to; break; }
                            if (next < 0) break;
                            node = next;
                            const int pat = nodes[(size_t)node].pat;
                            if (pat >= 0) {
                                const size_t endPos = i + d + 1;
                                if (endPos >= sv.size() || !identChar(sv[endPos])) ++patCounts[(size_t)pat];
                            }
                        }
                    }
                }
                counts.reserve(simpleCand.size() + complexCand.size());
                for (int pi = 0; pi < (int)simpleCand.size(); ++pi)
                    counts.emplace(simpleCand[(size_t)pi], patCounts[(size_t)pi]);
                for (const std::string_view s : complexCand) {
                    long long n = 0;
                    const std::string needle(s);
                    for (size_t p = text.find(needle); p != std::string::npos; p = text.find(needle, p + 1)) {
                        const size_t after = p + needle.size();
                        if (after >= text.size() || !identChar(text[after])) ++n;
                    }
                    counts.emplace(s, n);
                }
            }
            // 输出按保留区间批量拷贝：只遍历候选行（收集趟已记行首偏移），无引用者整行
            // 切除并刷出此前保留区间；末行无 \n 且保留（尾部区间非空）时补行尾，
            // 与旧逐行重建逐字一致。
            std::string out;
            out.reserve(text.size());
            {
                const std::string_view sv(text);
                size_t segB = 0;
                for (const size_t b : candLineStarts) {
                    const size_t e = sv.find('\n', b);
                    const size_t lineEnd = e == std::string_view::npos ? sv.size() : e;
                    const std::string_view sym = candidateOf(sv.substr(b, lineEnd - b));
                    const auto it = sym.empty() ? counts.end() : counts.find(sym);
                    if (it != counts.end() && it->second <= 1) {  // 仅声明处出现：无引用，裁剪
                        out.append(sv.data() + segB, b - segB);
                        segB = e == std::string_view::npos ? sv.size() : e + 1;
                    }
                }
                out.append(sv.data() + segB, sv.size() - segB);
                if (segB < sv.size() && sv.back() != '\n') out.push_back('\n');
            }
            return out;
        }

        // 裸入口形态（极简封板：单模块程序零外部引用时，入口直接以 naked @_start 出现，
        // sys_write 后内联 sys_exit(60,0)，连 @main 与后端 _start stub 一并省去）。
        // 准入须极窄：@main 函数体无非 asm 调用、无 alloca/invoke、行数小（裸函数无栈帧
        // _setup，寄存器溢出即坏）、恰一条末尾 ret i32 0、全模块零 declare 残留（=零外部
        // 引用）、@main 全文仅定义处一现。任一不合即原样返回，@main + 后端 stub 兜底。
        void tryNakedStart(std::string& ir) {
            const std::string header = "define i32 @main() {\n";
            const size_t hp = ir.find(header);
            if (hp == std::string::npos) return;
            const size_t bodyStart = hp + header.size();
            const size_t ep = ir.find("\n}\n", bodyStart);
            if (ep == std::string::npos) return;
            const std::string body = ir.substr(bodyStart, ep - bodyStart);
            const auto countOf = [&](const char* needle) {
                long long n = 0;
                for (size_t p = body.find(needle); p != std::string::npos; p = body.find(needle, p + 1)) ++n;
                return n;
            };
            if (countOf("ret i32") != 1) return;
            const std::string tailRet = "  ret i32 0";
            if (body.size() < tailRet.size() || body.compare(body.size() - tailRet.size(), tailRet.size(), tailRet) != 0) return;
            if (body.find(" invoke") != std::string::npos ||
                body.find(" landingpad") != std::string::npos || body.find("%__exit60") != std::string::npos) return;
            // alloca 允许：正文不含真实调用（下查内联 asm / rdtsc intrinsic），栈缓冲仅 align 1 访存，
            // 裸入口 rsp 由内核对齐、LLVM 按帧布局发栈调整，正确性不依赖调用对齐约定
            if (countOf("\n") > 400) return;
            for (size_t p = body.find(" call "); p != std::string::npos; p = body.find(" call ", p + 1)) {
                const size_t lp = body.find('(', p);
                if (lp == std::string::npos) return;
                const std::string callHead = body.substr(p, lp - p);
                // 仅内联 asm 与 @llvm.readcyclecounter 入围：后者后端落 rdtsc 指令（无调用、无栈对齐需求）
                if (callHead.find(" asm ") == std::string::npos && callHead.find("@llvm.readcyclecounter") == std::string::npos) return;
            }
            for (size_t p = ir.find("\ndeclare "); p != std::string::npos; p = ir.find("\ndeclare ", p + 1)) {
                const size_t at = ir.find('@', p + 9);
                if (at == std::string::npos) return;
                if (ir.compare(at, 6, "@llvm.") != 0) return;  // 非 intrinsic 的外部声明残留 = 程序仍依赖 libc 面
            }
            long long mainRefs = 0;
            for (size_t p = ir.find("@main"); p != std::string::npos; p = ir.find("@main", p + 1)) ++mainRefs;
            if (mainRefs != 1) return;  // 别处引用 @main（保守排除）
            std::string newBody = body.substr(0, body.size() - tailRet.size());
            newBody += "  %__exit60 = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},~{rcx},~{r11}\"(i64 60, i64 0)\n  unreachable";
            ir = ir.substr(0, hp) + "define void @_start() naked {\n" + newBody + ir.substr(ep);
        }

    // random 调用点唯一性扫描（无状态播种准入）：全文件恰一个 random 调用表达式，且其所在语句为
    // 文件顶层直线段（enclosingFunc<0、嵌套深度 0、非 while 条件/范围端点、非死分支、经变量初值直发亦可）时
    // 返回 true——该调用恰执行一次，本模块 .rp.rng 播种后无任何后续读者，可整体消除（CodegenCallEmit random 分支）。
    // 调用点总数按表达式池全量计（函数体/死代码内同样计入，保守拒绝）；深度按语句跨度递归归属。
    inline int scanRngSiteDepths(const rp::modules::ParsedFile& pf, std::vector<int>& depths) {
        const int INF = 1 << 28;
        std::vector<int> stmtDepth(pf.stmts.size(), INF);
        const std::function<void(int, int, int)> walkStmts = [&](int b, int e, int depth) {
            for (int i = b; i < e;) {
                const int nx = rp::modules::stmtSpanEnd(pf.stmts, i);
                const Stmt& s = pf.stmts[(size_t)i];
                if (!s.dead && s.enclosingFunc < 0) stmtDepth[(size_t)i] = depth;
                if (!s.dead) {
                    if (s.initBegin >= 0 && s.initEnd > s.initBegin) walkStmts(s.initBegin, s.initEnd, depth + 1);
                    if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) walkStmts(s.thenBegin, s.thenEnd, depth + 1);
                    if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin) walkStmts(s.elseBegin, s.elseEnd, depth + 1);
                    for (const auto& c : s.cases)
                        if (c.begin >= 0 && c.end > c.begin) walkStmts(c.begin, c.end, depth + 1);
                }
                i = nx > i ? nx : i + 1;
            }
        };
        walkStmts(0, (int)pf.stmts.size(), 0);
        std::unordered_map<int, int> exprDepth;
        const std::function<void(int, int)> walkExpr = [&](int idx, int depth) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            const auto it = exprDepth.find(idx);
            if (it != exprDepth.end() && it->second <= depth) return;
            exprDepth[idx] = depth;
            const Expr& e = pf.exprs[(size_t)idx];
            walkExpr(e.a, depth);
            walkExpr(e.b, depth);
            for (int a2 : e.args) walkExpr(a2, depth);
        };
        for (size_t si = 0; si < pf.stmts.size(); ++si) {
            const int d = stmtDepth[si];
            if (d >= INF) continue;
            const Stmt& s = pf.stmts[si];
            const int ed = (s.kind == StmtKind::WhileStmt) ? INF : d;  // while 条件/端点逐轮求值，不算恰一次
            if (ed >= INF) continue;
            walkExpr(s.expr, ed);
            walkExpr(s.cond, ed);
            for (int re : s.rangeEnds) walkExpr(re, ed);
            for (const auto& c : s.cases)
                for (int ce : c.exprs) walkExpr(ce, ed);
            if (s.varIndex >= 0 && s.varIndex < (int)pf.variables.size())
                walkExpr(pf.variables[(size_t)s.varIndex].exprIndex, ed);
        }
        // 无语句归属的变量记录初值（文件顶层 var 事件直发）：enclosingFunc<0 计深度 0，已归属者不重复
        for (const auto& v : pf.variables) {
            if (v.exprIndex < 0 || exprDepth.count(v.exprIndex)) continue;
            walkExpr(v.exprIndex, v.enclosingFunc < 0 ? 0 : INF);
        }
        depths.clear();
        int sites = 0;
        for (size_t ei = 0; ei < pf.exprs.size(); ++ei) {
            const Expr& e = pf.exprs[ei];
            if (e.kind == ExprKind::Call && !e.parts.empty() && e.parts.back() == "random") {
                ++sites;
                const auto it = exprDepth.find((int)ei);
                depths.push_back((it == exprDepth.end()) ? INF : it->second);
            }
        }
        return sites;
    }

    // 无状态播种准入：全文件唯一位点且恰执行一次（深度 0；语义见 scanRngSiteDepths 头注释）
    inline bool scanRngOnce(const rp::modules::ParsedFile& pf) {
        std::vector<int> d;
        return scanRngSiteDepths(pf, d) == 1 && !d.empty() && d[0] == 0;
    }

    // 线程化准入：至少一个位点且全部位点顶层直线恰各执行一次（深度全 0）——状态可 SSA 接力贯穿
    // 顶层事件序（CodegenCallEmit random 分支 rngThread），@.rp.rng 无发射点引用；
    // 任一位点在函数体/循环/条件嵌套内即整体回退有状态路径。
    inline bool scanRngThread(const rp::modules::ParsedFile& pf, int& siteCount) {
        std::vector<int> d;
        siteCount = 0;
        if (scanRngSiteDepths(pf, d) < 1) return false;
        for (int x : d)
            if (x != 0) return false;
        siteCount = (int)d.size();
        return true;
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
        em.outTopEntry = isEntry && forExecutable && pf.directDeps.empty();
        em.rngOnce = scanRngOnce(pf);
        int rngThreadSites = 0;
        em.rngThread = scanRngThread(pf, rngThreadSites);
        em.rngThreadRemain = em.rngThread ? rngThreadSites : 0;  // 发射期递减：最后位点省状态加法（CodegenCallEmit）
        {   // 直写内联 syscall 门控：必须跟后端真实代码生成三元组（RP_TARGET 环境/宿主默认）——
            // --target 选项当前只进对象键、不改后端三元组（M6），若按 options.target 门控，
            // 在非 x86_64 宿主上误选 x86 约束会让 llc 直接拒绝整模块。前门控同 Pipeline 解析口径。
            const std::string bt = rp::backend::defaultTargetTriple();
            em.outSyscallInline = bt.rfind("x86_64-", 0) == 0 && bt.find("-linux") != std::string::npos;
        }  // 有导入模块时其 rpInit 可能先行打印污染起点光标，整程序单模块才可判定
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
            em.ownSyms.insert(functionSymbol(system, pf.fileId, fi));
        static const bool timingIr = std::getenv("RP_TIMING") != nullptr;
        using irClk = std::chrono::steady_clock;
        const auto irT0 = irClk::now();
        em.computeKinds();
        moduleNoteSlots(em, pf);
        const auto irT1 = irClk::now();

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
        const bool topIntoMain = isEntry && forExecutable && (hasTopCall || hasTopVar || hasTopStmt);
        if (hasTopCall || hasTopVar || hasTopStmt)
            emitModuleTopInit(em, system, pf, coveredStmt, coveredVars, coveredCalls, topIntoMain);

        const auto irT2 = irClk::now();
        std::string ir = "; rp module\n";
        ir += "%rp.Str = type { ptr }\n";
        ir += "%rp.Bytes = type { ptr, i64, i64, i64 }\n";
        em.dceDeadStrInserts();  // 死字面量聚合行先删，池修剪随后按引用回收
        const std::string livePending = pruneDeadLitPools(em.pending, em.ir);
        const auto irT3 = irClk::now();
        ir += livePending;
        ir += em.ir;
        ir += runtimeDeclsText(livePending, em.ir);  // 用户侧文本供运行时分片引用可达性裁剪（无引用慢路径不发射定义）
        const auto irT4 = irClk::now();
        if (isEntry && (forExecutable || hasTopCall) && !topIntoMain) {
            ir += "define i32 @main() {\nentry:\n  ret i32 0\n}\n";
        }
        ir = pruneUnreferencedRtSyms(pruneUnreferencedRtSyms(ir));  // 按需裁剪：模块只带真正引用的运行时声明面
        if (isEntry && forExecutable && pf.directDeps.empty() && em.outSyscallInline) tryNakedStart(ir);  // 单模块零引用极简形态转裸 _start（准入判定见 helper）
        if (timingIr) {
            const auto ms = [](irClk::time_point a, irClk::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
            std::cerr << "计时 moduleIr: kinds=" << ms(irT0, irT1) << "ms emit=" << ms(irT1, irT2) << "ms poolPrune=" << ms(irT2, irT3)
                      << "ms runtimeText=" << ms(irT3, irT4) << "ms rtPrune=" << ms(irT4, irClk::now()) << "ms\n";
        }
        dumpVerify(ir);
        return ir;
    }

}  // namespace rp::cli
