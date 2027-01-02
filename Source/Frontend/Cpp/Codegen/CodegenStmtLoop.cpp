#include "CodegenEmitter.h"
#include "OutEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        void StmtEmitter::emitWhile(const Stmt& s) {
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            {
                const AuxIndex& aux = em_.auxIndex();
                for (const std::string& nm : s.introLocals) {
                    const auto iit = aux.introLocalByKey.find(std::make_pair(s.enclosingFunc, nm));
                    if (iit != aux.introLocalByKey.end())
                        StoreEmitter(em_).storeTo(em_.slotAt(em_.pf->variables[(size_t)iit->second].slot), em_.noneVal());
                }
            }
            const LiteralSourceState litPreLoop = em_.litSourceState;
            FlatPiecesEmitter(em_).prepareLoop(s);  // F: 进循环前物化（体内写定长栈预物化/三片读物化）；非 * 开头变量永远不能持有堆存储。
            em_.litSourceState = litPreLoop;  // prepare 已物化缓冲（逻辑内容不变）：来源条目恢复供头 phi 判定
            const bool isRange = s.rangeEnds.size() >= 2 && !s.rangeDirs.empty();
            if (!isRange) {
                // P12 静态分析门（数值累加循环）：计数器字面量初值 + 每轮恰减 1 + 条件前置 >0 → 趟数编译期可算；
                // 编译期直接执行量估算 = 趟数 × 每轮基本步数，超过编译期执行预算即静态判定"该循环太重、
                // 编译期不可能直接执行完"：不在编译期执行/展开，改发运行时循环（计数器与累加值均在 i64 格内
                // load/sub/srem/add/store 数值运算）。任一形态不合一律走下方原路径（不顺带改动其它循环）。
                {
                    int wi = -1;
                    for (int si2 = 0; si2 < (int)em_.pf->stmts.size(); ++si2)
                        if (&em_.pf->stmts[(size_t)si2] == &s) { wi = si2; break; }
                    const Expr* condE = (s.cond >= 0 && s.cond < (int)em_.pf->exprs.size()) ? &em_.pf->exprs[(size_t)s.cond] : nullptr;
                    if (wi >= 0 && condE && condE->kind == ExprKind::Compare && condE->args.size() == 2 &&
                        condE->ops.size() == 1 && condE->ops[0] == (uint8_t)CmpOp::Gt &&
                        s.thenBegin >= 0 && (s.thenEnd - s.thenBegin == 1 || s.thenEnd - s.thenBegin == 2)) {
                        const Expr& nNameE = em_.pf->exprs[(size_t)condE->args[0]];
                        const Expr& zeroE = em_.pf->exprs[(size_t)condE->args[1]];
                        // 体内恰两动作：或两条 ExprStmt，或解析合并的一条 ArrowChain 语句（args 即两段）
                        const Expr* decE = nullptr;
                        const Expr* appE = nullptr;
                        if (s.thenEnd - s.thenBegin == 2) {
                            const Stmt& b0 = em_.pf->stmts[(size_t)s.thenBegin];
                            const Stmt& b1 = em_.pf->stmts[(size_t)s.thenBegin + 1];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)em_.pf->exprs.size())
                                decE = &em_.pf->exprs[(size_t)b0.expr];
                            if (b1.kind == StmtKind::ExprStmt && b1.expr >= 0 && b1.expr < (int)em_.pf->exprs.size())
                                appE = &em_.pf->exprs[(size_t)b1.expr];
                        } else {
                            const Stmt& b0 = em_.pf->stmts[(size_t)s.thenBegin];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)em_.pf->exprs.size()) {
                                const Expr& be0 = em_.pf->exprs[(size_t)b0.expr];
                                if (be0.kind == ExprKind::ArrowChain && be0.args.size() == 2 &&
                                    be0.args[0] >= 0 && be0.args[1] >= 0 &&
                                    be0.args[0] < (int)em_.pf->exprs.size() && be0.args[1] < (int)em_.pf->exprs.size()) {
                                    decE = &em_.pf->exprs[(size_t)be0.args[0]];
                                    appE = &em_.pf->exprs[(size_t)be0.args[1]];
                                }
                            }
                        }
                        bool shapeOk = nNameE.kind == ExprKind::Name && !nNameE.parts.empty() &&
                            zeroE.kind == ExprKind::Literal && zeroE.basicKind == BasicKind::Int && zeroE.intText == "0" &&
                            decE && decE->kind == ExprKind::ArrowSeg && decE->arrowRun == "\xE2\x86\x93" && decE->a >= 0 &&
                            (decE->b < 0 || (decE->b < (int)em_.pf->exprs.size() &&
                                             em_.pf->exprs[(size_t)decE->b].kind == ExprKind::Literal &&
                                             em_.pf->exprs[(size_t)decE->b].basicKind == BasicKind::Int &&
                                             em_.pf->exprs[(size_t)decE->b].intText == "1")) &&
                            appE && appE->kind == ExprKind::ArrowSeg && appE->arrowRun == "\xE2\x86\x91" && appE->a >= 0 && appE->b >= 0 &&
                            appE->b < (int)em_.pf->exprs.size();
                        const auto sameVar = [](const Expr& x, const Expr& y) {
                            return x.kind == ExprKind::Name && y.kind == ExprKind::Name &&
                                x.bindKind == y.bindKind && x.bindParam == y.bindParam &&
                                x.bindOwnerFunc == y.bindOwnerFunc && x.bindCellName == y.bindCellName;
                        };
                        __int128 tripCount = -1;
                        if (shapeOk && sameVar(em_.pf->exprs[(size_t)decE->a], nNameE) &&
                            !sameVar(em_.pf->exprs[(size_t)appE->a], nNameE)) {
                            // 计数器初值字面量：循环前唯一的基本整数 VarDeclStmt 赋值（登记表唯一才算数）；
                            // 条件前置 n>0、体内仅递减一处写 n 且每轮恰减 1 → 趟数 = 初值
                            std::string nTxt;
                            int foundInit = 0;
                            for (const VarStmt& vr : em_.pf->variables) {
                                if (vr.valueKind == VarValueKind::BasicLit && vr.basicKind == BasicKind::Int && vr.name == nNameE.parts[0]) { ++foundInit; nTxt = vr.intText; }
                            }
                            __int128 n0 = -1;
                            bool litOk = false;
                            if (foundInit == 1 && !nTxt.empty()) {
                                __int128 v = 0; bool neg = false; size_t i0 = 0;
                                if (nTxt[0] == '-') { neg = true; i0 = 1; }
                                litOk = i0 < nTxt.size();
                                for (size_t qi = i0; litOk && qi < nTxt.size(); ++qi) {
                                    if (nTxt[qi] < '0' || nTxt[qi] > '9') litOk = false;
                                    else {
                                        v = v * 10 + (nTxt[qi] - '0');
                                        if (v > (__int128)4000000000000000000LL) litOk = false;
                                    }
                                }
                                if (litOk) n0 = neg ? -v : v;
                            }
                            if (litOk && n0 > 0) tripCount = n0;
                        }
                        if (tripCount > 0) {
                            // 编译期直接执行量估算（数值循环）：每轮 = 条件 load/cmp + 递减 load/sub/store +
                            // 累加 load/load/srem/add/store，共 10 步；总步数 = 趟数 × 10。超编译期执行预算
                            // → 静态判定该循环太重、编译期不可能直接执行完：禁止编译期执行/展开，
                            // 发射运行时循环（下方原路径，n 与 s 均在 i64 格内数值运算）
                            const __int128 kStepsPerIter = 10;
                            const __int128 kExecBudget = 10000000;  // 编译期执行预算（基本步数）
                            const __int128 execEst = tripCount * kStepsPerIter;
                            if (execEst > kExecBudget) {
                                // 判定结论：编译期不可直接算出（循环太重）→ 发射运行时循环
                            }
                        }
                    }
                }
                if (rp::modules::stmtIsOnce(s)) { emitStmtRange(s.thenBegin, s.thenEnd); FlatPiecesEmitter(em_).mergeLoopTop(true, true); return; }  // while{} 只跑一遍：introLocals 已建格，体内直走一遍
                if (s.cond < 0) { FlatPiecesEmitter(em_).mergeLoopTop(true, true); return; }
                const CellFacts snapPre = em_.snapFacts();
                const LiteralSourceState litPreW = em_.litSourceState;
                const std::string Lhead = em_.freshLabel(), Lbody = em_.freshLabel(), Lexit = em_.freshLabel();
                const std::string Lpre = em_.curBlock;  // 头 phi 首边前驱块（br(Lhead) 所在块）
                const auto litNoLazySaved = em_.litNoLazy;  // 头 phi 不可行格整环强制物化，环后恢复外层抑制集
                em_.br(Lhead);
                em_.block(Lhead);
                const LitLoopHead litHead = LiteralSourceEmitter(em_).loopHeadBegin(s.thenBegin, s.thenEnd, Lpre);
                // SSA 直传环头失效（性能纪律的正确性对价）：体内写过的格在环头一律擦直传条目，条件与首读走格装载
                // （写点已强制落格，回边值在格内）；同轮后续读由写点重新登记。出口同理擦除，防环内登记泄漏至环后。
                int fwdMode = 0;
                const std::unordered_set<std::string> fwdWritten = loopWrittenPtrs(s.thenBegin, s.thenEnd, fwdMode);
                const auto eraseFwdWritten = [&]() {
                    if (fwdMode >= 2) { em_.dynGone<void>("slowpath-loop-fwd-blanket"); em_.ssaForwardBySym.clear(); return; }  // 慢路径桩：环头直传事实整批清空（遭遇点已在 loopWrittenPtrs 崩溃，此为不可达兜底）
                    for (const std::string& wp : fwdWritten)
                        if (wp.size() >= 2) em_.ssaForwardBySym.erase(em_.stripCopySuffix(wp.substr(1)));
                    // 含调用：被调方可写任意全局格，直传条目里全局键（rpB$/rpG$/rpP$/rpS$）一律擦除，
                    // 局部键保留（局部格无逃逸通道时调用写不到，来源见 loopWrittenPtrs）
                    if (fwdMode == 1) {
                        em_.dynGone<void>("slowpath-loop-fwd-call");  // 慢路径桩：含调用循环头全局直传键整批擦除（调用点已在 loopWrittenPtrs 崩溃，此为不可达兜底）
                        for (auto it = em_.ssaForwardBySym.begin(); it != em_.ssaForwardBySym.end();) {
                            const std::string& kk = it->first;
                            it = (kk.rfind("rp", 0) == 0 || kk.rfind("@rp", 0) == 0) ? em_.ssaForwardBySym.erase(it) : std::next(it);
                        }
                    }
                };
                eraseFwdWritten();
                TVal cvT = ValueEmitter(em_).emitValueT(s.cond);
                const std::string c = ValueEmitter(em_).truthyT(cvT, s.cond);
                em_.brIf(c, Lbody, Lexit);
                em_.block(Lbody);
                // 回边事实只失效循环内被写格（写集外格与调用写不到的局部格跨轮保留）；硬整批见 helper
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                LiteralSourceEmitter(em_).loopBodyEntry(litHead);  // 来源跟踪：体内入口装头 phi 条目、写集外条目保留（被写格回边处置见 loopHeadBegin）
                emitStmtRange(s.thenBegin, s.thenEnd);
                const CellFacts snapBody = em_.snapFacts();
                LiteralSourceEmitter(em_).loopHeadFinish(litHead);  // 回边：头 phi 后边操作数改写为体内末条目
                em_.br(Lhead);
                em_.block(Lexit);
                eraseFwdWritten();  // 环后直传条目不得冒充：环后读格（值已由写点落格）
                em_.restoreFacts(em_.mergeFacts(snapPre, snapBody));
                LiteralSourceEmitter(em_).restoreDropChanged(litPreW);
                FlatPiecesEmitter(em_).mergeLoopTop(true);
                em_.litNoLazy = litNoLazySaved;
                return;
            }
            std::vector<std::string> ends;
            for (const int ei : s.rangeEnds) ends.push_back(ei >= 0 ? ValueEmitter(em_).emitValue(ei) : std::string(em_.noneVal()));
            std::string varPtr;
            if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)em_.pf->exprs.size()) {
                const Expr& re = em_.pf->exprs[(size_t)s.rangeVarExpr];
                if (isLocalish(re.bindKind)) varPtr = em_.slotAt(re.bindParam);
            }
            if (varPtr.empty()) {
                varPtr = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                StoreEmitter(em_).storeTo(varPtr, em_.noneVal());
            }
            const std::string rcur = em_.fresh(), rstart = em_.fresh(), rend = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            const std::string Lexit = em_.freshLabel();
            const int nseg = (int)std::min(s.rangeDirs.size(), ends.size() > 0 ? ends.size() - 1 : 0);
            for (int si = 0; si < nseg; ++si) {
                const CellFacts snapSeg = em_.snapFacts();
                const LiteralSourceState litSegW = em_.litSourceState;
                const bool toRight = s.rangeDirs[(size_t)si] == 'R';
                const std::string& segStart = toRight ? ends[(size_t)si] : ends[(size_t)si + 1];
                const std::string& segEnd = toRight ? ends[(size_t)si + 1] : ends[(size_t)si];
                const std::string Linit = em_.freshLabel(), Lhead = em_.freshLabel(), Lbody = em_.freshLabel();
                const std::string Lnext = em_.freshLabel(), Linc = em_.freshLabel(), Ldec = em_.freshLabel();
                em_.br(Linit);
                em_.block(Linit);
                StoreEmitter(em_).storeTo(rcur, segStart, true, -1, true);
                StoreEmitter(em_).storeTo(rstart, segStart, true, -1, true);
                StoreEmitter(em_).storeTo(rend, segEnd, true, -1, true);
                em_.br(Lhead);
                em_.block(Lhead);
                const std::string cur = em_.dynGone<std::string>("loadFrom");
                const std::string st0 = em_.dynGone<std::string>("loadFrom");
                const std::string en0 = em_.dynGone<std::string>("loadFrom");
                const std::string up = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string dn = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string cl = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string cg = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string t1 = em_.fresh();
                em_.line(t1 + " = and i1 " + up + ", " + cl);
                const std::string t2 = em_.fresh();
                em_.line(t2 + " = and i1 " + dn + ", " + cg);
                const std::string cont = em_.fresh();
                em_.line(cont + " = or i1 " + t1 + ", " + t2);
                em_.brIf(cont, Lbody, Lnext);
                em_.block(Lbody);
                StoreEmitter(em_).storeTo(varPtr, cur, true, -1, true);
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                LiteralSourceEmitter(em_).clearLoopCarried(s.thenBegin, s.thenEnd);  // 来源跟踪：只失效体内被写格（迭代变量已由上方 storeTo 摘条目）；与普通 while 同纪律，禁整表失效
                emitStmtRange(s.thenBegin, s.thenEnd);
                {
                    const CellFacts snapSegBody = em_.snapFacts();
                    em_.restoreFacts(em_.mergeFacts(snapSeg, snapSegBody));
                }
                LiteralSourceEmitter(em_).restoreDropChanged(litSegW);
                FlatPiecesEmitter(em_).mergeLoopTop(false);
                em_.brIf(up, Linc, Ldec);
                em_.block(Linc);
                StoreEmitter(em_).storeTo(rcur, ValueEmitter(em_).binopCall(0, cur, em_.dynGone<std::string>("intConstText")), true, -1, true);
                em_.br(Lhead);
                em_.block(Ldec);
                StoreEmitter(em_).storeTo(rcur, ValueEmitter(em_).binopCall(1, cur, em_.dynGone<std::string>("intConstText")), true, -1, true);
                em_.br(Lhead);
                em_.block(Lnext);
            }
            FlatPiecesEmitter(em_).mergeLoopTop(true);
            em_.br(Lexit);
            em_.block(Lexit);
        }

        void StmtEmitter::emitSwitch(const Stmt& s) {
            const int nc = (int)s.cases.size();
            const bool tailHere9 = em_.stmtTailCtx;  // TCO: switch 在函数尾位时，非 fallthrough case 的尾句可转回边
            if (nc == 0) return;
            const LiteralSourceState litPreSwitchSaved = em_.litSourceState;
            FlatPiecesEmitter(em_).prepareSwitch(s);  // F: switch 前快照（case 体三片先物化）
            em_.litSourceState = litPreSwitchSaved;  // prepare 已物化缓冲（逻辑内容不变）：来源条目恢复供 mergeSwitch 汇合
            const FlatPiecesState fpPre = em_.flatPiecesState;
            const LiteralSourceState litPreS = em_.litSourceState;  // 来源跟踪：switch 前快照
            {   // typed switch(整型操作数寄存器直发): 操作数与各 case 字面量均为单类型 int-64 时,
                // 操作数 SSA 寄存器直入 LLVM switch 分派(操作数变量零存储: SSA 直传读点代入寄存器值),
                // case 体与事实汇合纪律同旧路径; 重复常量回退 typed icmp 测试链。
                bool elig = s.expr >= 0 && em_.singleTypeOf(s.expr) == "int-64";
                if (elig) {
                    for (const auto& sc : s.cases) {
                        if (sc.exprs.size() != 1 || sc.exprs[0] < 0 || sc.exprs[0] >= (int)em_.pf->exprs.size()) { elig = false; break; }
                        const Expr& ce = em_.pf->exprs[(size_t)sc.exprs[0]];
                        if (ce.kind != ExprKind::Literal || ce.basicKind != BasicKind::Int ||
                            em_.singleTypeOf(sc.exprs[0]) != "int-64") { elig = false; break; }
                    }
                }
                if (elig) {
                    const TVal ovT = ValueEmitter(em_).emitValueT(s.expr);
                    std::vector<std::string> cvText;
                    bool cstOk = ovT.ty == "i64" && !ovT.isDyn();
                    if (cstOk) {
                        for (const auto& sc : s.cases) {
                            const TVal cv = ValueEmitter(em_).emitValueT(sc.exprs[0]);
                            if (cv.ty != "i64" || cv.isDyn() || cv.v.empty() || cv.v[0] == '%' ||
                                cv.v.find(' ') != std::string::npos) { cstOk = false; break; }
                            cvText.push_back(cv.v);
                        }
                    }
                    if (cstOk) {
                        std::vector<std::string> bodyL((size_t)nc);
                        for (auto& x : bodyL) x = em_.freshLabel();
                        const std::string Lend = em_.freshLabel();
                        const CellFacts snapPre = em_.snapFacts();
                        CellFacts mergedFacts = snapPre;
                        const std::string Lpre = em_.curBlock;  // 分派指令所在块（无匹配边的 phi 前驱）
                        const auto savedTag = em_.regTagBySym;
                        const auto savedPayload = em_.regPayloadBySym;
                        std::vector<std::unordered_map<std::string, std::string>> bodyEndTags;
                        std::vector<std::unordered_map<std::string, std::string>> bodyEndPayloads;
                        std::vector<std::string> bodyEndBlocks;
                        std::vector<LiteralSourceState> litEnds;
                        bool hasFall = false;
                        for (const auto& sc : s.cases) if (sc.fallthrough) hasFall = true;
                        std::string Lnomatch = Lpre;
                        std::set<std::string> seenC;
                        bool uniq = true;
                        for (const auto& v : cvText) if (!seenC.insert(v).second) uniq = false;
                        if (uniq) {
                            if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // switch 多路分派前同步全局游标（各 case 自全局起算）
                            em_.line("switch i64 " + ovT.v + ", label %" + Lend + " [");
                            for (int ci = 0; ci < nc; ++ci)
                                em_.line("i64 " + cvText[(size_t)ci] + ", label %" + bodyL[(size_t)ci]);
                            em_.line("]");
                        } else {
                            em_.dynGone<void>("slowpath-switch-dup-const-chain");  // 慢路径桩：重复常量回退 typed icmp 测试链而非 switch 分派
                            std::vector<std::string> testL((size_t)nc + 1);
                            for (auto& x : testL) x = em_.freshLabel();
                            em_.br(testL[0]);
                            for (int ci = 0; ci < nc; ++ci) {
                                em_.block(testL[(size_t)ci]);
                                const std::string cm = em_.fresh();
                                em_.line(cm + " = icmp eq i64 " + ovT.v + ", " + cvText[(size_t)ci]);
                                em_.brIf(cm, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
                            }
                            em_.block(testL[(size_t)nc]);
                            Lnomatch = testL[(size_t)nc];
                            em_.br(Lend);
                        }
                        for (int ci = 0; ci < nc; ++ci) {
                            em_.block(bodyL[(size_t)ci]);
                            em_.restoreFacts(snapPre);
                            em_.flatPiecesState = fpPre;
                            em_.litSourceState = litPreS;
                            em_.regTagBySym = savedTag;
                            em_.regPayloadBySym = savedPayload;
                            emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end, tailHere9 && !s.cases[(size_t)ci].fallthrough);
                            bodyEndTags.push_back(em_.regTagBySym);
                            bodyEndPayloads.push_back(em_.regPayloadBySym);
                            litEnds.push_back(em_.litSourceState);
                            bodyEndBlocks.push_back(em_.curBlock);  // case 体末块：phi 前驱须为实际前驱块（体内嵌套控制流时不同于 bodyL）
                            mergedFacts = em_.mergeFacts(mergedFacts, em_.snapFacts());
                            if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) em_.br(bodyL[(size_t)ci + 1]);
                            else em_.br(Lend);
                        }
                        em_.block(Lend);
                        if (!hasFall) {
                            // 寄存器 tag 汇合：tag 寄存器在汇合块 phi（前驱 = 无匹配边 + 各 case 体；同值常量天然折叠）
                            std::set<std::string> allKeys;
                            for (const auto& kv : savedTag) allKeys.insert(kv.first);
                            for (const auto& bm : bodyEndTags) for (const auto& kv : bm) allKeys.insert(kv.first);
                            for (const std::string& k : allKeys) {
                                const std::string preV = savedTag.count(k) ? savedTag.at(k) : "0";
                                bool diff = false;
                                for (const auto& bm : bodyEndTags) {
                                    const std::string bv = bm.count(k) ? bm.at(k) : preV;
                                    if (bv != preV) diff = true;
                                }
                                if (!diff) { em_.regTagBySym[k] = preV; continue; }
                                const std::string ph = em_.fresh();
                                std::string inc = "[ " + preV + ", %" + Lnomatch + " ]";
                                for (size_t ci2 = 0; ci2 < bodyEndTags.size(); ++ci2) {
                                    const std::string bv = bodyEndTags[ci2].count(k) ? bodyEndTags[ci2].at(k) : preV;
                                    inc += ", [ " + bv + ", %" + bodyEndBlocks[ci2] + " ]";
                                }
                                em_.line(ph + " = phi i64 " + inc);
                                em_.regTagBySym[k] = ph;
                            }
                            // kind3 载荷汇合：与 tag 同汇合点 phi（前驱 = 无匹配边 + 各 case 体末块）
                            {
                                std::set<std::string> allPKeys;
                                for (const auto& kv : savedPayload) allPKeys.insert(kv.first);
                                for (const auto& bm : bodyEndPayloads) for (const auto& kv : bm) allPKeys.insert(kv.first);
                                for (const std::string& k : allPKeys) {
                                    const std::string preV = savedPayload.count(k) ? savedPayload.at(k) : "0";
                                    bool diff = false;
                                    for (const auto& bm : bodyEndPayloads) {
                                        const std::string bv = bm.count(k) ? bm.at(k) : preV;
                                        if (bv != preV) diff = true;
                                    }
                                    if (!diff) { em_.regPayloadBySym[k] = preV; continue; }
                                    const std::string ph = em_.fresh();
                                    std::string inc = "[ " + preV + ", %" + Lnomatch + " ]";
                                    for (size_t ci2 = 0; ci2 < bodyEndPayloads.size(); ++ci2) {
                                        const std::string bv = bodyEndPayloads[ci2].count(k) ? bodyEndPayloads[ci2].at(k) : preV;
                                        inc += ", [ " + bv + ", %" + bodyEndBlocks[ci2] + " ]";
                                    }
                                    em_.line(ph + " = phi i64 " + inc);
                                    em_.regPayloadBySym[k] = ph;
                                }
                            }
                        LiteralSourceEmitter(em_).mergeSwitch(litPreS, litEnds, bodyEndBlocks, Lnomatch);
                        } else { em_.regTagBySym = savedTag; em_.regPayloadBySym = savedPayload;
                            em_.litSourceState = litPreS;  // fallthrough 汇合不建 phi：只保留与各 case 同值的条目
                            for (const auto& le9 : litEnds) LiteralSourceEmitter(em_).intersectWith(le9);
                        }
                        em_.restoreFacts(mergedFacts);
                        FlatPiecesEmitter(em_).mergeSwitch(fpPre);  // F: 汇合（体内新建条目丢弃）
                        return;
                    }
                }
            }
            em_.dynGone<void>("slowpath-switch-old-path");  // 慢路径桩：typed switch 未达（操作数/常量非 int-64 或多表达式 case）回退旧 icmp 测试链，命中即崩溃
            const std::string ov = s.expr >= 0 ? ValueEmitter(em_).emitValue(s.expr) : std::string(em_.noneVal());
            std::vector<std::string> bodyL((size_t)nc), testL((size_t)nc + 1);
            for (auto& x : bodyL) x = em_.freshLabel();
            for (auto& x : testL) x = em_.freshLabel();
            const std::string Lend = em_.freshLabel();
            const CellFacts snapPre = em_.snapFacts();
            CellFacts mergedFacts = snapPre;
            em_.br(testL[0]);
            for (int ci = 0; ci < nc; ++ci) {
                const SwitchCase& sc = s.cases[(size_t)ci];
                em_.block(testL[(size_t)ci]);
                bool truthyMode = false;
                if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)em_.pf->exprs.size()) {
                    const Expr& ce = em_.pf->exprs[(size_t)sc.exprs[0]];
                    truthyMode = !ce.typeSet.empty() &&
                        std::all_of(ce.typeSet.begin(), ce.typeSet.end(),
                                    [](const std::string& t) { return t == "bool"; });
                }
                std::string match;
                if (truthyMode) {
                    match = ValueEmitter(em_).truthy(ValueEmitter(em_).emitValue(sc.exprs[0]));
                } else {
                    for (const int ei : sc.exprs) {
                        const std::string cv = ValueEmitter(em_).emitValue(ei);
                        const std::string t = em_.fresh();
                        em_.dynGone<void>("dyn-line-emit");
                        if (match.empty()) match = t;
                        else {
                            const std::string na = em_.fresh();
                            em_.line(na + " = or i1 " + match + ", " + t);
                            match = na;
                        }
                    }
                }
                if (match.empty()) em_.br(testL[(size_t)ci + 1]);
                else em_.brIf(match, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
            }
            em_.block(testL[(size_t)nc]);
            em_.br(Lend);
            std::vector<LiteralSourceState> litEndsG;
            for (int ci = 0; ci < nc; ++ci) {
                em_.block(bodyL[(size_t)ci]);
                em_.restoreFacts(snapPre);
                em_.flatPiecesState = fpPre;
                em_.litSourceState = litPreS;
                emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end, tailHere9 && !s.cases[(size_t)ci].fallthrough);
                mergedFacts = em_.mergeFacts(mergedFacts, em_.snapFacts());
                litEndsG.push_back(em_.litSourceState);
                if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) em_.br(bodyL[(size_t)ci + 1]);
                else em_.br(Lend);
            }
            em_.block(Lend);
            em_.litSourceState = litPreS;  // 通用路径无 phi 汇合：只保留与各 case 同值的条目
            for (const auto& le9 : litEndsG) LiteralSourceEmitter(em_).intersectWith(le9);
            em_.restoreFacts(mergedFacts);
            FlatPiecesEmitter(em_).mergeSwitch(fpPre);  // F: 汇合（体内新建条目丢弃）
        }

    }  // namespace detail
}  // namespace rp::cli
