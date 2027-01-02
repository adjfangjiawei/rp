#include "CodegenEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        void Emitter::emitWhile(const Stmt& s) {
            copyInShadows(s);
            emitStmtRange(s.initBegin, s.initEnd);
            {
                const AuxIndex& aux = auxIndex();
                for (const std::string& nm : s.introLocals) {
                    const auto iit = aux.introLocalByKey.find(std::make_pair(s.enclosingFunc, nm));
                    if (iit != aux.introLocalByKey.end())
                        storeTo(slotAt(pf->variables[(size_t)iit->second].slot), noneVal());
                }
            }
            const LiteralSourceState litPreLoop = litSourceState;
            FlatPiecesEmitter(*this).prepareLoop(s);  // F: 进循环前物化（体内写定长栈预物化/三片读物化）；非 * 开头变量永远不能持有堆存储。
            litSourceState = litPreLoop;  // prepare 已物化缓冲（逻辑内容不变）：来源条目恢复供头 phi 判定
            const bool isRange = s.rangeEnds.size() >= 2 && !s.rangeDirs.empty();
            if (!isRange) {
                // P12 静态分析门（数值累加循环）：计数器字面量初值 + 每轮恰减 1 + 条件前置 >0 → 趟数编译期可算；
                // 编译期直接执行量估算 = 趟数 × 每轮基本步数，超过编译期执行预算即静态判定"该循环太重、
                // 编译期不可能直接执行完"：不在编译期执行/展开，改发运行时循环（计数器与累加值均在 i64 格内
                // load/sub/srem/add/store 数值运算）。任一形态不合一律走下方原路径（不顺带改动其它循环）。
                {
                    int wi = -1;
                    for (int si2 = 0; si2 < (int)pf->stmts.size(); ++si2)
                        if (&pf->stmts[(size_t)si2] == &s) { wi = si2; break; }
                    const Expr* condE = (s.cond >= 0 && s.cond < (int)pf->exprs.size()) ? &pf->exprs[(size_t)s.cond] : nullptr;
                    if (wi >= 0 && condE && condE->kind == ExprKind::Compare && condE->args.size() == 2 &&
                        condE->ops.size() == 1 && condE->ops[0] == (uint8_t)CmpOp::Gt &&
                        s.thenBegin >= 0 && (s.thenEnd - s.thenBegin == 1 || s.thenEnd - s.thenBegin == 2)) {
                        const Expr& nNameE = pf->exprs[(size_t)condE->args[0]];
                        const Expr& zeroE = pf->exprs[(size_t)condE->args[1]];
                        // 体内恰两动作：或两条 ExprStmt，或解析合并的一条 ArrowChain 语句（args 即两段）
                        const Expr* decE = nullptr;
                        const Expr* appE = nullptr;
                        if (s.thenEnd - s.thenBegin == 2) {
                            const Stmt& b0 = pf->stmts[(size_t)s.thenBegin];
                            const Stmt& b1 = pf->stmts[(size_t)s.thenBegin + 1];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)pf->exprs.size())
                                decE = &pf->exprs[(size_t)b0.expr];
                            if (b1.kind == StmtKind::ExprStmt && b1.expr >= 0 && b1.expr < (int)pf->exprs.size())
                                appE = &pf->exprs[(size_t)b1.expr];
                        } else {
                            const Stmt& b0 = pf->stmts[(size_t)s.thenBegin];
                            if (b0.kind == StmtKind::ExprStmt && b0.expr >= 0 && b0.expr < (int)pf->exprs.size()) {
                                const Expr& be0 = pf->exprs[(size_t)b0.expr];
                                if (be0.kind == ExprKind::ArrowChain && be0.args.size() == 2 &&
                                    be0.args[0] >= 0 && be0.args[1] >= 0 &&
                                    be0.args[0] < (int)pf->exprs.size() && be0.args[1] < (int)pf->exprs.size()) {
                                    decE = &pf->exprs[(size_t)be0.args[0]];
                                    appE = &pf->exprs[(size_t)be0.args[1]];
                                }
                            }
                        }
                        bool shapeOk = nNameE.kind == ExprKind::Name && !nNameE.parts.empty() &&
                            zeroE.kind == ExprKind::Literal && zeroE.basicKind == BasicKind::Int && zeroE.intText == "0" &&
                            decE && decE->kind == ExprKind::ArrowSeg && decE->arrowRun == "\xE2\x86\x93" && decE->a >= 0 &&
                            (decE->b < 0 || (decE->b < (int)pf->exprs.size() &&
                                             pf->exprs[(size_t)decE->b].kind == ExprKind::Literal &&
                                             pf->exprs[(size_t)decE->b].basicKind == BasicKind::Int &&
                                             pf->exprs[(size_t)decE->b].intText == "1")) &&
                            appE && appE->kind == ExprKind::ArrowSeg && appE->arrowRun == "\xE2\x86\x91" && appE->a >= 0 && appE->b >= 0 &&
                            appE->b < (int)pf->exprs.size();
                        const auto sameVar = [](const Expr& x, const Expr& y) {
                            return x.kind == ExprKind::Name && y.kind == ExprKind::Name &&
                                x.bindKind == y.bindKind && x.bindParam == y.bindParam &&
                                x.bindOwnerFunc == y.bindOwnerFunc && x.bindCellName == y.bindCellName;
                        };
                        __int128 tripCount = -1;
                        if (shapeOk && sameVar(pf->exprs[(size_t)decE->a], nNameE) &&
                            !sameVar(pf->exprs[(size_t)appE->a], nNameE)) {
                            // 计数器初值字面量：循环前唯一的基本整数 VarDeclStmt 赋值（登记表唯一才算数）；
                            // 条件前置 n>0、体内仅递减一处写 n 且每轮恰减 1 → 趟数 = 初值
                            std::string nTxt;
                            int foundInit = 0;
                            for (const VarStmt& vr : pf->variables) {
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
                if (rp::modules::stmtIsOnce(s)) { emitStmtRange(s.thenBegin, s.thenEnd); FlatPiecesEmitter(*this).mergeLoopTop(true, true); return; }  // while{} 只跑一遍：introLocals 已建格，体内直走一遍
                if (s.cond < 0) { FlatPiecesEmitter(*this).mergeLoopTop(true, true); return; }
                const CellFacts snapPre = snapFacts();
                const LiteralSourceState litPreW = litSourceState;
                const std::string Lhead = freshLabel(), Lbody = freshLabel(), Lexit = freshLabel();
                const std::string Lpre = curBlock;  // 头 phi 首边前驱块（br(Lhead) 所在块）
                const auto litNoLazySaved = litNoLazy;  // 头 phi 不可行格整环强制物化，环后恢复外层抑制集
                br(Lhead);
                block(Lhead);
                const LitLoopHead litHead = LiteralSourceEmitter(*this).loopHeadBegin(s.thenBegin, s.thenEnd, Lpre);
                // SSA 直传环头失效（性能纪律的正确性对价）：体内写过的格在环头一律擦直传条目，条件与首读走格装载
                // （写点已强制落格，回边值在格内）；同轮后续读由写点重新登记。出口同理擦除，防环内登记泄漏至环后。
                int fwdMode = 0;
                const std::unordered_set<std::string> fwdWritten = loopWrittenPtrs(s.thenBegin, s.thenEnd, fwdMode);
                const auto eraseFwdWritten = [&]() {
                    if (fwdMode >= 2) { Emitter::dynGone<void>("slowpath-loop-fwd-blanket"); ssaForwardBySym.clear(); return; }  // 慢路径桩：环头直传事实整批清空（遭遇点已在 loopWrittenPtrs 崩溃，此为不可达兜底）
                    for (const std::string& wp : fwdWritten)
                        if (wp.size() >= 2) ssaForwardBySym.erase(stripCopySuffix(wp.substr(1)));
                    // 含调用：被调方可写任意全局格，直传条目里全局键（rpB$/rpG$/rpP$/rpS$）一律擦除，
                    // 局部键保留（局部格无逃逸通道时调用写不到，来源见 loopWrittenPtrs）
                    if (fwdMode == 1) {
                        Emitter::dynGone<void>("slowpath-loop-fwd-call");  // 慢路径桩：含调用循环头全局直传键整批擦除（调用点已在 loopWrittenPtrs 崩溃，此为不可达兜底）
                        for (auto it = ssaForwardBySym.begin(); it != ssaForwardBySym.end();) {
                            const std::string& kk = it->first;
                            it = (kk.rfind("rp", 0) == 0 || kk.rfind("@rp", 0) == 0) ? ssaForwardBySym.erase(it) : std::next(it);
                        }
                    }
                };
                eraseFwdWritten();
                TVal cvT = emitValueT(s.cond);
                const std::string c = truthyT(cvT, s.cond);
                brIf(c, Lbody, Lexit);
                block(Lbody);
                // 回边事实只失效循环内被写格（写集外格与调用写不到的局部格跨轮保留）；硬整批见 helper
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                LiteralSourceEmitter(*this).loopBodyEntry(litHead);  // 来源跟踪：体内入口装头 phi 条目、写集外条目保留（被写格回边处置见 loopHeadBegin）
                emitStmtRange(s.thenBegin, s.thenEnd);
                const CellFacts snapBody = snapFacts();
                LiteralSourceEmitter(*this).loopHeadFinish(litHead);  // 回边：头 phi 后边操作数改写为体内末条目
                br(Lhead);
                block(Lexit);
                eraseFwdWritten();  // 环后直传条目不得冒充：环后读格（值已由写点落格）
                restoreFacts(mergeFacts(snapPre, snapBody));
                LiteralSourceEmitter(*this).restoreDropChanged(litPreW);
                FlatPiecesEmitter(*this).mergeLoopTop(true);
                litNoLazy = litNoLazySaved;
                return;
            }
            std::vector<std::string> ends;
            for (const int ei : s.rangeEnds) ends.push_back(ei >= 0 ? emitValue(ei) : std::string(noneVal()));
            std::string varPtr;
            if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf->exprs.size()) {
                const Expr& re = pf->exprs[(size_t)s.rangeVarExpr];
                if (isLocalish(re.bindKind)) varPtr = slotAt(re.bindParam);
            }
            if (varPtr.empty()) {
                varPtr = fresh();
                dynGone<void>("dyn-line-emit");
                storeTo(varPtr, noneVal());
            }
            const std::string rcur = fresh(), rstart = fresh(), rend = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            const std::string Lexit = freshLabel();
            const int nseg = (int)std::min(s.rangeDirs.size(), ends.size() > 0 ? ends.size() - 1 : 0);
            for (int si = 0; si < nseg; ++si) {
                const CellFacts snapSeg = snapFacts();
                const LiteralSourceState litSegW = litSourceState;
                const bool toRight = s.rangeDirs[(size_t)si] == 'R';
                const std::string& segStart = toRight ? ends[(size_t)si] : ends[(size_t)si + 1];
                const std::string& segEnd = toRight ? ends[(size_t)si + 1] : ends[(size_t)si];
                const std::string Linit = freshLabel(), Lhead = freshLabel(), Lbody = freshLabel();
                const std::string Lnext = freshLabel(), Linc = freshLabel(), Ldec = freshLabel();
                br(Linit);
                block(Linit);
                storeTo(rcur, segStart, true, -1, true);
                storeTo(rstart, segStart, true, -1, true);
                storeTo(rend, segEnd, true, -1, true);
                br(Lhead);
                block(Lhead);
                const std::string cur = dynGone<std::string>("loadFrom");
                const std::string st0 = dynGone<std::string>("loadFrom");
                const std::string en0 = dynGone<std::string>("loadFrom");
                const std::string up = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string dn = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string cl = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string cg = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string t1 = fresh();
                line(t1 + " = and i1 " + up + ", " + cl);
                const std::string t2 = fresh();
                line(t2 + " = and i1 " + dn + ", " + cg);
                const std::string cont = fresh();
                line(cont + " = or i1 " + t1 + ", " + t2);
                brIf(cont, Lbody, Lnext);
                block(Lbody);
                storeTo(varPtr, cur, true, -1, true);
                clearLoopCarriedFacts(s.thenBegin, s.thenEnd);
                LiteralSourceEmitter(*this).clearLoopCarried(s.thenBegin, s.thenEnd);  // 来源跟踪：只失效体内被写格（迭代变量已由上方 storeTo 摘条目）；与普通 while 同纪律，禁整表失效
                emitStmtRange(s.thenBegin, s.thenEnd);
                {
                    const CellFacts snapSegBody = snapFacts();
                    restoreFacts(mergeFacts(snapSeg, snapSegBody));
                }
                LiteralSourceEmitter(*this).restoreDropChanged(litSegW);
                FlatPiecesEmitter(*this).mergeLoopTop(false);
                brIf(up, Linc, Ldec);
                block(Linc);
                storeTo(rcur, binopCall(0, cur, dynGone<std::string>("intConstText")), true, -1, true);
                br(Lhead);
                block(Ldec);
                storeTo(rcur, binopCall(1, cur, dynGone<std::string>("intConstText")), true, -1, true);
                br(Lhead);
                block(Lnext);
            }
            FlatPiecesEmitter(*this).mergeLoopTop(true);
            br(Lexit);
            block(Lexit);
        }

        void Emitter::emitSwitch(const Stmt& s) {
            const int nc = (int)s.cases.size();
            const bool tailHere9 = stmtTailCtx;  // TCO: switch 在函数尾位时，非 fallthrough case 的尾句可转回边
            if (nc == 0) return;
            const LiteralSourceState litPreSwitchSaved = litSourceState;
            FlatPiecesEmitter(*this).prepareSwitch(s);  // F: switch 前快照（case 体三片先物化）
            litSourceState = litPreSwitchSaved;  // prepare 已物化缓冲（逻辑内容不变）：来源条目恢复供 mergeSwitch 汇合
            const FlatPiecesState fpPre = flatPiecesState;
            const LiteralSourceState litPreS = litSourceState;  // 来源跟踪：switch 前快照
            {   // typed switch(整型操作数寄存器直发): 操作数与各 case 字面量均为单类型 int-64 时,
                // 操作数 SSA 寄存器直入 LLVM switch 分派(操作数变量零存储: SSA 直传读点代入寄存器值),
                // case 体与事实汇合纪律同旧路径; 重复常量回退 typed icmp 测试链。
                bool elig = s.expr >= 0 && singleTypeOf(s.expr) == "int-64";
                if (elig) {
                    for (const auto& sc : s.cases) {
                        if (sc.exprs.size() != 1 || sc.exprs[0] < 0 || sc.exprs[0] >= (int)pf->exprs.size()) { elig = false; break; }
                        const Expr& ce = pf->exprs[(size_t)sc.exprs[0]];
                        if (ce.kind != ExprKind::Literal || ce.basicKind != BasicKind::Int ||
                            singleTypeOf(sc.exprs[0]) != "int-64") { elig = false; break; }
                    }
                }
                if (elig) {
                    const TVal ovT = emitValueT(s.expr);
                    std::vector<std::string> cvText;
                    bool cstOk = ovT.ty == "i64" && !ovT.isDyn();
                    if (cstOk) {
                        for (const auto& sc : s.cases) {
                            const TVal cv = emitValueT(sc.exprs[0]);
                            if (cv.ty != "i64" || cv.isDyn() || cv.v.empty() || cv.v[0] == '%' ||
                                cv.v.find(' ') != std::string::npos) { cstOk = false; break; }
                            cvText.push_back(cv.v);
                        }
                    }
                    if (cstOk) {
                        std::vector<std::string> bodyL((size_t)nc);
                        for (auto& x : bodyL) x = freshLabel();
                        const std::string Lend = freshLabel();
                        const CellFacts snapPre = snapFacts();
                        CellFacts mergedFacts = snapPre;
                        const std::string Lpre = curBlock;  // 分派指令所在块（无匹配边的 phi 前驱）
                        const auto savedTag = regTagBySym;
                        const auto savedPayload = regPayloadBySym;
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
                            if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }  // switch 多路分派前同步全局游标（各 case 自全局起算）
                            line("switch i64 " + ovT.v + ", label %" + Lend + " [");
                            for (int ci = 0; ci < nc; ++ci)
                                line("i64 " + cvText[(size_t)ci] + ", label %" + bodyL[(size_t)ci]);
                            line("]");
                        } else {
                            dynGone<void>("slowpath-switch-dup-const-chain");  // 慢路径桩：重复常量回退 typed icmp 测试链而非 switch 分派
                            std::vector<std::string> testL((size_t)nc + 1);
                            for (auto& x : testL) x = freshLabel();
                            br(testL[0]);
                            for (int ci = 0; ci < nc; ++ci) {
                                block(testL[(size_t)ci]);
                                const std::string cm = fresh();
                                line(cm + " = icmp eq i64 " + ovT.v + ", " + cvText[(size_t)ci]);
                                brIf(cm, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
                            }
                            block(testL[(size_t)nc]);
                            Lnomatch = testL[(size_t)nc];
                            br(Lend);
                        }
                        for (int ci = 0; ci < nc; ++ci) {
                            block(bodyL[(size_t)ci]);
                            restoreFacts(snapPre);
                            flatPiecesState = fpPre;
                            litSourceState = litPreS;
                            regTagBySym = savedTag;
                            regPayloadBySym = savedPayload;
                            emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end, tailHere9 && !s.cases[(size_t)ci].fallthrough);
                            bodyEndTags.push_back(regTagBySym);
                            bodyEndPayloads.push_back(regPayloadBySym);
                            litEnds.push_back(litSourceState);
                            bodyEndBlocks.push_back(curBlock);  // case 体末块：phi 前驱须为实际前驱块（体内嵌套控制流时不同于 bodyL）
                            mergedFacts = mergeFacts(mergedFacts, snapFacts());
                            if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) br(bodyL[(size_t)ci + 1]);
                            else br(Lend);
                        }
                        block(Lend);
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
                                if (!diff) { regTagBySym[k] = preV; continue; }
                                const std::string ph = fresh();
                                std::string inc = "[ " + preV + ", %" + Lnomatch + " ]";
                                for (size_t ci2 = 0; ci2 < bodyEndTags.size(); ++ci2) {
                                    const std::string bv = bodyEndTags[ci2].count(k) ? bodyEndTags[ci2].at(k) : preV;
                                    inc += ", [ " + bv + ", %" + bodyEndBlocks[ci2] + " ]";
                                }
                                line(ph + " = phi i64 " + inc);
                                regTagBySym[k] = ph;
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
                                    if (!diff) { regPayloadBySym[k] = preV; continue; }
                                    const std::string ph = fresh();
                                    std::string inc = "[ " + preV + ", %" + Lnomatch + " ]";
                                    for (size_t ci2 = 0; ci2 < bodyEndPayloads.size(); ++ci2) {
                                        const std::string bv = bodyEndPayloads[ci2].count(k) ? bodyEndPayloads[ci2].at(k) : preV;
                                        inc += ", [ " + bv + ", %" + bodyEndBlocks[ci2] + " ]";
                                    }
                                    line(ph + " = phi i64 " + inc);
                                    regPayloadBySym[k] = ph;
                                }
                            }
                        LiteralSourceEmitter(*this).mergeSwitch(litPreS, litEnds, bodyEndBlocks, Lnomatch);
                        } else { regTagBySym = savedTag; regPayloadBySym = savedPayload;
                            litSourceState = litPreS;  // fallthrough 汇合不建 phi：只保留与各 case 同值的条目
                            for (const auto& le9 : litEnds) LiteralSourceEmitter(*this).intersectWith(le9);
                        }
                        restoreFacts(mergedFacts);
                        FlatPiecesEmitter(*this).mergeSwitch(fpPre);  // F: 汇合（体内新建条目丢弃）
                        return;
                    }
                }
            }
            dynGone<void>("slowpath-switch-old-path");  // 慢路径桩：typed switch 未达（操作数/常量非 int-64 或多表达式 case）回退旧 icmp 测试链，命中即崩溃
            const std::string ov = s.expr >= 0 ? emitValue(s.expr) : std::string(noneVal());
            std::vector<std::string> bodyL((size_t)nc), testL((size_t)nc + 1);
            for (auto& x : bodyL) x = freshLabel();
            for (auto& x : testL) x = freshLabel();
            const std::string Lend = freshLabel();
            const CellFacts snapPre = snapFacts();
            CellFacts mergedFacts = snapPre;
            br(testL[0]);
            for (int ci = 0; ci < nc; ++ci) {
                const SwitchCase& sc = s.cases[(size_t)ci];
                block(testL[(size_t)ci]);
                bool truthyMode = false;
                if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)pf->exprs.size()) {
                    const Expr& ce = pf->exprs[(size_t)sc.exprs[0]];
                    truthyMode = !ce.typeSet.empty() &&
                        std::all_of(ce.typeSet.begin(), ce.typeSet.end(),
                                    [](const std::string& t) { return t == "bool"; });
                }
                std::string match;
                if (truthyMode) {
                    match = truthy(emitValue(sc.exprs[0]));
                } else {
                    for (const int ei : sc.exprs) {
                        const std::string cv = emitValue(ei);
                        const std::string t = fresh();
                        dynGone<void>("dyn-line-emit");
                        if (match.empty()) match = t;
                        else {
                            const std::string na = fresh();
                            line(na + " = or i1 " + match + ", " + t);
                            match = na;
                        }
                    }
                }
                if (match.empty()) br(testL[(size_t)ci + 1]);
                else brIf(match, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
            }
            block(testL[(size_t)nc]);
            br(Lend);
            std::vector<LiteralSourceState> litEndsG;
            for (int ci = 0; ci < nc; ++ci) {
                block(bodyL[(size_t)ci]);
                restoreFacts(snapPre);
                flatPiecesState = fpPre;
                litSourceState = litPreS;
                emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end, tailHere9 && !s.cases[(size_t)ci].fallthrough);
                mergedFacts = mergeFacts(mergedFacts, snapFacts());
                litEndsG.push_back(litSourceState);
                if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) br(bodyL[(size_t)ci + 1]);
                else br(Lend);
            }
            block(Lend);
            litSourceState = litPreS;  // 通用路径无 phi 汇合：只保留与各 case 同值的条目
            for (const auto& le9 : litEndsG) LiteralSourceEmitter(*this).intersectWith(le9);
            restoreFacts(mergedFacts);
            FlatPiecesEmitter(*this).mergeSwitch(fpPre);  // F: 汇合（体内新建条目丢弃）
        }

        void Emitter::emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline) {
            // 寄存器 SWAR 十进制直发（运行期整数打印唯一形态，全程无循环）：
            // 1) 绝对值仅做两次按 10^8 的 divmod 切块（b0/b1 各 8 位、b2 ≤922），是全程仅有的两处除法；
            // 2) 每块用魔数乘法平行拆位成 ASCII 打包寄存器：块内 /10000 与 /100、个位拆分全用
            //    定点乘法+逻辑右移（(x*109951163)>>40、(x*42949673)>>32、(p*103)>>10，沙箱全量域验证：
            //    x<10^8 / y<10^4 / p<100 逐值核对），移位量全为立即数——无变长位移、无除数搜索循环、
            //    无逐位串行除法依赖链；各块互不依赖、指令级并行；
            // 3) 前导零抑制：总位数由 ctlz 比特位长查表 + 一次阈值比较定出（digtab/powtab），
            //    各块位数由总量切分，打包寄存器按位数单次变长右移，低字节即首位数字；
            // 4) 送货只做一次边界判定（cur+len+8B 过冲余量(+换行)≤65536）：快路符号字节（正数时被
            //    首块覆盖）+ 按块存在性守卫整字直存（顶部块以下不存在的块零存储，常见小整数只写
            //    一个 8B 块），超冲零字节落在游标外由后续块/输出覆盖，余量保证不出界；慢路先无条件
            //    outflush 再在空缓冲同样直存。全程零栈缓冲——数字从寄存器直接拷贝到输出缓冲区。
            const std::string nv0 = fresh();
            line(nv0 + " = sub nsw " + wty + " 0, " + iv);  // 铁律：带符号运算一律保留 nsw，任何理由下都不准去掉 nsw（去 nsw 是极严重的恶性 bug 类别）；INT64_MIN 取负溢出得 poison、结果错误——允许结果出错，也绝不去 nsw 绕行
            const std::string isNeg = fresh();
            line(isNeg + " = icmp slt " + wty + " " + iv + ", 0");
            const std::string uvw = fresh();
            line(uvw + " = select i1 " + isNeg + ", " + wty + " " + nv0 + ", " + wty + " " + iv);
            std::string uv = uvw;
            if (wty == "i32") { uv = fresh(); line(uv + " = zext i32 " + uvw + " to i64"); }
            const std::string signLen = fresh();
            line(signLen + " = zext i1 " + isNeg + " to i64");
            const std::string b0 = fresh(), rest = fresh(), b1 = fresh(), b2v = fresh();
            line(b0 + " = urem i64 " + uv + ", 100000000");
            line(rest + " = udiv i64 " + uv + ", 100000000");
            line(b1 + " = urem i64 " + rest + ", 100000000");
            line(b2v + " = udiv i64 " + rest + ", 100000000");
            auto convPair = [&](const std::string& pv) -> std::string {
                // pv<100 → 两数字字符打包低 16 位（十位在前）
                const std::string q1 = fresh(), q = fresh(), tt = fresh(), r = fresh();
                const std::string a1 = fresh(), a2 = fresh(), a2s = fresh(), pk = fresh();
                line(q1 + " = mul nsw i64 " + pv + ", 103");
                line(q + " = lshr i64 " + q1 + ", 10");
                line(tt + " = mul nsw i64 " + q + ", 10");
                line(r + " = sub nsw i64 " + pv + ", " + tt);
                line(a1 + " = add nsw i64 " + q + ", 48");
                line(a2 + " = add nsw i64 " + r + ", 48");
                line(a2s + " = shl i64 " + a2 + ", 8");
                line(pk + " = or i64 " + a1 + ", " + a2s);
                return pk;
            };
            std::function<std::string(const std::string&)> conv4 = [&](const std::string& y) -> std::string {
                // y<10000 → 四数字字符打包低 32 位（千位在前）
                const std::string mp = fresh(), hi2 = fresh(), tt = fresh(), lo2 = fresh();
                const std::string pLoS = fresh(), pk = fresh();
                line(mp + " = mul nsw i64 " + y + ", 42949673");
                line(hi2 + " = lshr i64 " + mp + ", 32");
                line(tt + " = mul nsw i64 " + hi2 + ", 100");
                line(lo2 + " = sub nsw i64 " + y + ", " + tt);
                const std::string pHi = convPair(hi2);
                const std::string pLo = convPair(lo2);
                line(pLoS + " = shl i64 " + pLo + ", 16");
                line(pk + " = or i64 " + pHi + ", " + pLoS);
                return pk;
            };
            auto conv8 = [&](const std::string& x) -> std::string {
                // x<10^8 → 八数字字符打包满 64 位（最高位在最低地址字节）
                const std::string mp = fresh(), hi4 = fresh(), tt = fresh(), lo4 = fresh();
                const std::string pLoS = fresh(), pk = fresh();
                line(mp + " = mul nsw i64 " + x + ", 109951163");
                line(hi4 + " = lshr i64 " + mp + ", 40");
                line(tt + " = mul nsw i64 " + hi4 + ", 10000");
                line(lo4 + " = sub nsw i64 " + x + ", " + tt);
                const std::string pHi = conv4(hi4);
                const std::string pLo = conv4(lo4);
                line(pLoS + " = shl i64 " + pLo + ", 32");
                line(pk + " = or i64 " + pHi + ", " + pLoS);
                return pk;
            };
            const std::string pack0 = conv8(b0);
            const std::string pack1 = conv8(b1);
            const std::string pack2 = conv4(b2v);
            // 位数定出（ctlz 查表）：总位数一次定出，各块位数由总量切分（替代逐块比较累加链）
            ensureDecimalTabs();
            const std::string ctlzV = fresh(), bitsL = fresh(), digG = fresh(), dig8 = fresh(), digZ = fresh();
            line(ctlzV + " = call i64 @llvm.ctlz.i64(i64 " + uv + ", i1 false)");
            line(bitsL + " = sub nsw i64 64, " + ctlzV);  // uv=0 时 ctlz(false)=64 → bits=0
            line(digG + " = getelementptr inbounds [65 x i8], ptr @rp.digtab, i64 0, i64 " + bitsL);
            line(dig8 + " = load i8, ptr " + digG + ", align 1");
            line(digZ + " = zext i8 " + dig8 + " to i64");
            const std::string thrG = fresh(), thrL = fresh(), below = fresh(), belZ = fresh();
            line(thrG + " = getelementptr inbounds [65 x i64], ptr @rp.powtab, i64 0, i64 " + bitsL);
            line(thrL + " = load i64, ptr " + thrG + ", align 8");
            line(below + " = icmp ult i64 " + uv + ", " + thrL);
            line(belZ + " = zext i1 " + below + " to i64");
            const std::string ndigits = fresh(), lenNum = fresh();
            line(ndigits + " = sub nsw i64 " + digZ + ", " + belZ);
            line(lenNum + " = add nsw i64 " + ndigits + ", " + signLen);
            const std::string dGt16 = fresh(), dm16 = fresh(), d2 = fresh();
            const std::string t8 = fresh(), t8gt0 = fresh(), t8gt8 = fresh(), d1hi = fresh(), d1 = fresh(), d20 = fresh(), d0 = fresh();
            line(dGt16 + " = icmp sgt i64 " + ndigits + ", 16");
            line(dm16 + " = sub nsw i64 " + ndigits + ", 16");
            line(d2 + " = select i1 " + dGt16 + ", i64 " + dm16 + ", i64 0");
            line(t8 + " = sub nsw i64 " + ndigits + ", 8");
            line(t8gt0 + " = icmp sgt i64 " + t8 + ", 0");
            line(t8gt8 + " = icmp sgt i64 " + t8 + ", 8");
            line(d1hi + " = select i1 " + t8gt8 + ", i64 8, i64 " + t8);
            line(d1 + " = select i1 " + t8gt0 + ", i64 " + d1hi + ", i64 0");
            line(d20 + " = sub nsw i64 " + ndigits + ", " + d2);
            line(d0 + " = sub nsw i64 " + d20 + ", " + d1);
            auto shiftedPack = [&](const std::string& pack, const std::string& digits, int widthBytes) -> std::string {
                // 前导零抑制：按块位数变长右移一次（块不存在时位数钳到 1 档，避 lshr 满宽毒化；
                // 移位后低字节即首位数字，其后零字节由后续块/游标外覆盖，与旧 select 链同口径）
                const std::string zc = fresh(), dc = fresh(), shv = fresh(), shs = fresh(), res = fresh();
                line(zc + " = icmp eq i64 " + digits + ", 0");
                line(dc + " = select i1 " + zc + ", i64 1, i64 " + digits);
                line(shv + " = sub nsw i64 " + std::to_string(widthBytes) + ", " + dc);
                line(shs + " = shl i64 " + shv + ", 3");
                line(res + " = lshr i64 " + pack + ", " + shs);
                return res;
            };
            const std::string pack2s = shiftedPack(pack2, d2, 4);
            const std::string pack1s = shiftedPack(pack1, d1, 8);
            const std::string pack0s = shiftedPack(pack0, d0, 8);
            // 符号游标分流：区间证明容纳（最坏 20B（19 位数字+符号）+换行 + 8B 定宽过冲余量，同旧 sum2 口径）
            // 时免 load/判定/phi，基址直取符号表达式；不可证则同步写回失效回退旧送货（旧路径逐字节不变）。
            const long long symWorstP = 20 + (withNewline ? 1 : 0);
            const long long symBestP = 1 + (withNewline ? 1 : 0);
            std::string base;
            bool symFastP = false;
            {
                std::string sc; long long slo = 0, shi = 0;
                if (!outPosGuard && !outSymGuard && outPending.empty() && outPendingUnknown.empty() &&
                    outSymAcquire(sc, slo, shi) && shi + symWorstP + 8 <= 65536) {
                    symFastP = true;
                    base = sc;
                    outSymGuard = true;  // 块内数字块分支全程豁免逃逸处理，提交点在尾部统一登记
                } else {
                    if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }
                    const std::string cur = fresh(), sum = fresh(), sum2 = fresh(), fits = fresh();
                    line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    line(sum + " = add nsw i64 " + cur + ", " + lenNum);
                    line(sum2 + " = add nsw i64 " + sum + ", " + std::to_string(8 + (withNewline ? 1 : 0)));
                    line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                    const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ldeliver = freshLabel();
                    brIf(fits, Lfast, Lslow);
                    block(Lfast);
                    br(Ldeliver);
                    block(Lslow);
                    line("call void @rp.rt.outflush()");
                    br(Ldeliver);
                    block(Ldeliver);
                    base = fresh();
                    line(base + " = phi i64 [ " + cur + ", %" + Lfast + " ], [ 0, %" + Lslow + " ]");
                }
            }
            auto gepAt = [&](const std::string& at) {
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + at);
                return gp;
            };
            line("store i8 45, ptr " + gepAt(base));  // '-' 先落位：正数时随即被首块覆盖
            const std::string pos1 = fresh(), pos2 = fresh(), pos3 = fresh();
            line(pos1 + " = add nsw i64 " + base + ", " + signLen);
            const std::string c2n = fresh(), c1n = fresh();
            line(c2n + " = icmp ne i64 " + d2 + ", 0");
            const std::string Ls2 = freshLabel(), La1 = freshLabel(), Ls1 = freshLabel(), La0 = freshLabel();
            brIf(c2n, Ls2, La1);
            block(Ls2);
            const std::string pk2t = fresh();
            line(pk2t + " = trunc i64 " + pack2s + " to i32");
            line("store i32 " + pk2t + ", ptr " + gepAt(pos1) + ", align 1");  // 运行期偏移：显式 align 1（假定对齐在严格架构可致 SIGBUS）
            br(La1);
            block(La1);
            line(pos2 + " = add nsw i64 " + pos1 + ", " + d2);
            line(c1n + " = icmp ne i64 " + d1 + ", 0");
            brIf(c1n, Ls1, La0);
            block(Ls1);
            line("store i64 " + pack1s + ", ptr " + gepAt(pos2) + ", align 1");
            br(La0);
            block(La0);
            line(pos3 + " = add nsw i64 " + pos2 + ", " + d1);
            line("store i64 " + pack0s + ", ptr " + gepAt(pos3) + ", align 1");
            std::string lenTot = lenNum;
            if (withNewline) {
                const std::string posN = fresh(), lenTot1 = fresh();
                line(posN + " = add nsw i64 " + base + ", " + lenNum);
                line("store i8 10, ptr " + gepAt(posN));
                line(lenTot1 + " = add nsw i64 " + lenNum + ", 1");
                lenTot = lenTot1;
            }
            const std::string newCur = fresh();
            line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastP) {
                br(Lexit);  // 守卫内终止（钩子跳过）：出口块支配由下方登记（Lexit 唯一前驱即定 newCur 的块）
                outSymGuard = false;
                outSymCommit(newCur, symBestP, symWorstP);
                outSymDom = {Lexit};
                return;
            }
            line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            br(Lexit);
        }

        void Emitter::computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound,
                                          std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut) {
            // 小整数拆位计算段（emitDecimalSmall 与连续 print 融合送货共用）：值域 0<=v<bound<=100000000 由调用方
            // modBound 事实保证；bound<=100 两位数、<=10000 四位数、<=100000 五位数（万位+零填充四位数）、
            // 余八位数（高低双四位数零填充打包 + icmp 树定长，零查表）。
            // 输出数字字节打包寄存器（低字节=首位数字）、位数 SSA 与定宽存储类型名，送货由调用方负责。
            std::string uv = iv0;
            if (wty == "i32") { uv = fresh(); line(uv + " = zext i32 " + iv0 + " to i64"); }
            std::string lenNum, word, storeTy;
            if (bound <= 100) {
                const std::string q1 = fresh(), tens = fresh(), t10 = fresh(), ones = fresh();
                const std::string hc1 = fresh(), hc0 = fresh(), hc0s = fresh(), is2 = fresh(), fc = fresh(), z2 = fresh(), ln1 = fresh();
                line(q1 + " = mul nsw i64 " + uv + ", 103");
                line(tens + " = lshr i64 " + q1 + ", 10");
                line(t10 + " = mul nsw i64 " + tens + ", 10");
                line(ones + " = sub nsw i64 " + uv + ", " + t10);
                line(hc1 + " = add nsw i64 " + tens + ", 48");
                line(hc0 + " = add nsw i64 " + ones + ", 48");
                line(is2 + " = icmp ne i64 " + tens + ", 0");
                line(fc + " = select i1 " + is2 + ", i64 " + hc1 + ", i64 " + hc0);  // 一位数时首字节是个数字符
                line(hc0s + " = shl i64 " + hc0 + ", 8");
                word = fresh();
                line(word + " = or i64 " + fc + ", " + hc0s);
                line(z2 + " = zext i1 " + is2 + " to i64");
                line(ln1 + " = add nsw i64 " + z2 + ", 1");
                lenNum = ln1;
                storeTy = "i16";  // 一位数时第二字节落游标外（零字节），后续输出/换行覆盖
            } else if (bound <= 100000) {
                const bool five = bound > 10000;
                std::string uv4 = uv, hiD, hiNz;
                if (five) {
                    // v<100000：万位 (v*429497)>>32（穷举 0..99999 验证）、其余为零填充四位数
                    const std::string mq = fresh(), hi5 = fresh(), t5 = fresh(), lo5 = fresh();
                    line(mq + " = mul nsw i64 " + uv + ", 429497");
                    line(hi5 + " = lshr i64 " + mq + ", 32");
                    line(t5 + " = mul nsw i64 " + hi5 + ", 10000");
                    line(lo5 + " = sub nsw i64 " + uv + ", " + t5);
                    uv4 = lo5;
                    hiD = hi5;
                    hiNz = fresh();
                    line(hiNz + " = icmp ne i64 " + hi5 + ", 0");
                }
                const std::string mp = fresh(), hun100 = fresh(), t100 = fresh(), lo2 = fresh();
                const std::string m1 = fresh(), th = fresh(), t10a = fresh(), hu = fresh();
                const std::string m2 = fresh(), te = fresh(), t10b = fresh(), on = fresh();
                line(mp + " = mul nsw i64 " + uv4 + ", 42949673");
                line(hun100 + " = lshr i64 " + mp + ", 32");
                line(t100 + " = mul nsw i64 " + hun100 + ", 100");
                line(lo2 + " = sub nsw i64 " + uv4 + ", " + t100);
                line(m1 + " = mul nsw i64 " + hun100 + ", 103");
                line(th + " = lshr i64 " + m1 + ", 10");
                line(t10a + " = mul nsw i64 " + th + ", 10");
                line(hu + " = sub nsw i64 " + hun100 + ", " + t10a);
                line(m2 + " = mul nsw i64 " + lo2 + ", 103");
                line(te + " = lshr i64 " + m2 + ", 10");
                line(t10b + " = mul nsw i64 " + te + ", 10");
                line(on + " = sub nsw i64 " + lo2 + ", " + t10b);
                const std::string c3 = fresh(), c2 = fresh(), c1 = fresh(), c0 = fresh();
                const std::string s2 = fresh(), s3 = fresh(), s4 = fresh(), packW = fresh();
                line(c3 + " = add nsw i64 " + th + ", 48");
                line(c2 + " = add nsw i64 " + hu + ", 48");
                line(c1 + " = add nsw i64 " + te + ", 48");
                line(c0 + " = add nsw i64 " + on + ", 48");
                line(s2 + " = shl i64 " + c2 + ", 8");
                line(s3 + " = shl i64 " + c1 + ", 16");
                line(s4 + " = shl i64 " + c0 + ", 24");
                line(packW + " = or i64 " + c3 + ", " + s2);
                const std::string p2v = fresh(), p3v = fresh();
                line(p2v + " = or i64 " + packW + ", " + s3);
                line(p3v + " = or i64 " + p2v + ", " + s4);
                const std::string g2 = fresh(), g1 = fresh(), w1 = fresh(), w2 = fresh();
                std::string wdt;
                line(g2 + " = icmp uge i64 " + uv4 + ", 100");
                line(g1 + " = icmp uge i64 " + uv4 + ", 10");
                line(w1 + " = select i1 " + g1 + ", i64 2, i64 1");
                line(w2 + " = select i1 " + g2 + ", i64 3, i64 " + w1);
                if (bound > 1000) {  // bound<=1000 时 uv4<1000 恒成立，>=1000 比较与最高位选择整级裁剪
                    const std::string g3 = fresh(), w4 = fresh();
                    line(g3 + " = icmp uge i64 " + uv4 + ", 1000");
                    line(w4 + " = select i1 " + g3 + ", i64 4, i64 " + w2);
                    wdt = w4;
                } else {
                    wdt = w2;
                }
                const std::string sh0 = fresh(), shs = fresh();
                line(sh0 + " = sub nsw i64 4, " + wdt);
                line(shs + " = shl i64 " + sh0 + ", 3");
                word = fresh();
                line(word + " = lshr i64 " + p3v + ", " + shs);  // 低字节对齐首位数字
                lenNum = wdt;
                storeTy = "i32";  // 不足四位时高字节落游标外（零字节），后续输出/换行覆盖
                if (five) {
                    // 五位数整打包：万位字符 | （零填充四位数 << 8）；万位为 0 时退上文变长四位打包
                    const std::string hc5 = fresh(), p5s = fresh(), w5 = fresh(), wsel = fresh(), ln5 = fresh();
                    line(hc5 + " = add nsw i64 " + hiD + ", 48");
                    line(p5s + " = shl i64 " + p3v + ", 8");
                    line(w5 + " = or i64 " + p5s + ", " + hc5);
                    line(wsel + " = select i1 " + hiNz + ", i64 " + w5 + ", i64 " + word);
                    word = wsel;
                    line(ln5 + " = select i1 " + hiNz + ", i64 5, i64 " + wdt);
                    lenNum = ln5;
                    storeTy = "i64";  // 五字节整字存（高三字节零，落送货 +8 余量内）
                }
            } else {
                // ≤8 位数档（bound<=100000000）：(v*109951163)>>40 取万位以上四位数（与通用路径
                // 10^8 分块同魔数）、双四位数零填充打包、icmp 树定长（零查表零分支）、lshr 对齐首位单字存
                const std::string mq = fresh(), hi4 = fresh(), t4 = fresh(), lo4 = fresh();
                line(mq + " = mul nsw i64 " + uv + ", 109951163");
                line(hi4 + " = lshr i64 " + mq + ", 40");
                line(t4 + " = mul nsw i64 " + hi4 + ", 10000");
                line(lo4 + " = sub nsw i64 " + uv + ", " + t4);
                const auto pack4 = [&](const std::string& x) -> std::string {
                    const std::string mp = fresh(), hun = fresh(), t100 = fresh(), lo2 = fresh();
                    const std::string m1 = fresh(), th = fresh(), t10a = fresh(), hu = fresh();
                    const std::string m2 = fresh(), te = fresh(), t10b = fresh(), on = fresh();
                    line(mp + " = mul nsw i64 " + x + ", 42949673");
                    line(hun + " = lshr i64 " + mp + ", 32");
                    line(t100 + " = mul nsw i64 " + hun + ", 100");
                    line(lo2 + " = sub nsw i64 " + x + ", " + t100);
                    line(m1 + " = mul nsw i64 " + hun + ", 103");
                    line(th + " = lshr i64 " + m1 + ", 10");
                    line(t10a + " = mul nsw i64 " + th + ", 10");
                    line(hu + " = sub nsw i64 " + hun + ", " + t10a);
                    line(m2 + " = mul nsw i64 " + lo2 + ", 103");
                    line(te + " = lshr i64 " + m2 + ", 10");
                    line(t10b + " = mul nsw i64 " + te + ", 10");
                    line(on + " = sub nsw i64 " + lo2 + ", " + t10b);
                    const std::string c3 = fresh(), c2 = fresh(), c1 = fresh(), c0 = fresh();
                    const std::string s2 = fresh(), s3 = fresh(), s4 = fresh(), pw = fresh(), p2v = fresh(), p3v = fresh();
                    line(c3 + " = add nsw i64 " + th + ", 48");
                    line(c2 + " = add nsw i64 " + hu + ", 48");
                    line(c1 + " = add nsw i64 " + te + ", 48");
                    line(c0 + " = add nsw i64 " + on + ", 48");
                    line(s2 + " = shl i64 " + c2 + ", 8");
                    line(s3 + " = shl i64 " + c1 + ", 16");
                    line(s4 + " = shl i64 " + c0 + ", 24");
                    line(pw + " = or i64 " + c3 + ", " + s2);
                    line(p2v + " = or i64 " + pw + ", " + s3);
                    line(p3v + " = or i64 " + p2v + ", " + s4);
                    return p3v;
                };
                const std::string pLo = pack4(lo4), pHi = pack4(hi4);
                const std::string pLoS = fresh(), pack8 = fresh();
                line(pLoS + " = shl i64 " + pLo + ", 32");
                line(pack8 + " = or i64 " + pHi + ", " + pLoS);  // 低字节=首位数字：高四位组在前、低四位组在后
                const std::string g7 = fresh(), g6 = fresh(), g5 = fresh(), g4v = fresh(), g3 = fresh(), g2 = fresh(), g1 = fresh();
                line(g7 + " = icmp uge i64 " + uv + ", 10000000");
                line(g6 + " = icmp uge i64 " + uv + ", 1000000");
                line(g5 + " = icmp uge i64 " + uv + ", 100000");
                line(g4v + " = icmp uge i64 " + uv + ", 10000");
                line(g3 + " = icmp uge i64 " + uv + ", 1000");
                line(g2 + " = icmp uge i64 " + uv + ", 100");
                line(g1 + " = icmp uge i64 " + uv + ", 10");
                const std::string w1 = fresh(), w2 = fresh(), w3 = fresh(), w4 = fresh(), w5 = fresh(), w6 = fresh(), w7 = fresh();
                line(w1 + " = select i1 " + g1 + ", i64 2, i64 1");
                line(w2 + " = select i1 " + g2 + ", i64 3, i64 " + w1);
                line(w3 + " = select i1 " + g3 + ", i64 4, i64 " + w2);
                line(w4 + " = select i1 " + g4v + ", i64 5, i64 " + w3);
                line(w5 + " = select i1 " + g5 + ", i64 6, i64 " + w4);
                line(w6 + " = select i1 " + g6 + ", i64 7, i64 " + w5);
                line(w7 + " = select i1 " + g7 + ", i64 8, i64 " + w6);
                lenNum = w7;
                const std::string shb = fresh(), shs = fresh();
                line(shb + " = sub nsw i64 8, " + w7);
                line(shs + " = shl i64 " + shb + ", 3");
                word = fresh();
                line(word + " = lshr i64 " + pack8 + ", " + shs);  // 低字节对齐首位数字
                storeTy = "i64";  // 八字节整字存（不足八位时高字节零，落送货 +8 余量内）
            }
            wordOut = word;
            lenNumOut = lenNum;
            storeTyOut = storeTy;
        }

        void Emitter::emitDecimalSmall(const std::string& iv0, const std::string& wty, long long bound,
                                       const std::string& Lexit, bool withNewline) {
            // 值域已知非负小整数直打（调用方以 modBound 事实保证 0<=v<bound<=100000000）：拆位计算见 computeSmallDecimal，
            // 本函数只做一次边界判定送货（缓冲协议与 emitDecimalPacked 同口径，慢路先 outflush 再直存）。
            std::string word, lenNum, storeTy;
            computeSmallDecimal(iv0, wty, bound, word, lenNum, storeTy);
            std::string lenTot = lenNum;
            if (withNewline) {
                lenTot = fresh();
                line(lenTot + " = add nsw i64 " + lenNum + ", 1");
            }
            // 符号游标分流：界内最坏位数+换行+8B 定宽过冲余量可证明容纳时免 load/判定/phi（同 Packed 口径）。
            const long long symWorstS = (bound <= 100 ? 2 : (bound <= 10000 ? 4 : (bound <= 100000 ? 5 : 8))) + (withNewline ? 1 : 0);
            const long long symBestS = 1 + (withNewline ? 1 : 0);
            std::string base;
            bool symFastS = false;
            {
                std::string sc; long long slo = 0, shi = 0;
                if (!outPosGuard && !outSymGuard && outPending.empty() && outPendingUnknown.empty() &&
                    outSymAcquire(sc, slo, shi) && shi + symWorstS + 8 <= 65536) {
                    symFastS = true;
                    base = sc;
                    outSymGuard = true;
                } else {
                    if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }
                    const std::string cur = fresh(), sum = fresh(), sum2 = fresh(), fits = fresh();
                    line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    line(sum + " = add nsw i64 " + cur + ", " + lenTot);
                    line(sum2 + " = add nsw i64 " + sum + ", 8");
                    line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                    const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ldeliver = freshLabel();
                    brIf(fits, Lfast, Lslow);
                    block(Lfast);
                    br(Ldeliver);
                    block(Lslow);
                    line("call void @rp.rt.outflush()");
                    br(Ldeliver);
                    block(Ldeliver);
                    base = fresh();
                    line(base + " = phi i64 [ " + cur + ", %" + Lfast + " ], [ 0, %" + Lslow + " ]");
                }
            }
            auto gepAtS = [&](const std::string& at) {
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + at);
                return gp;
            };
            const std::string tw = (storeTy == "i64") ? word : fresh();
            if (tw != word) line(tw + " = trunc i64 " + word + " to " + storeTy);
            line("store " + storeTy + " " + tw + ", ptr " + gepAtS(base) + ", align 1");  // 运行期偏移：显式 align 1
            if (withNewline) {
                const std::string posN = fresh();
                line(posN + " = add nsw i64 " + base + ", " + lenNum);
                line("store i8 10, ptr " + gepAtS(posN));
            }
            const std::string newCur = fresh();
            line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastS) {
                br(Lexit);  // 守卫内终止（同 Packed 登记口径）：出口块唯一前驱即本块
                outSymGuard = false;
                outSymCommit(newCur, symBestS, symWorstS);
                outSymDom = {Lexit};
                return;
            }
            line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            br(Lexit);
        }

        void Emitter::ensureDecimalTabs() {
            // 十进制位数查表（emitDecimalPacked 专用，惰性发射一份）：
            // digtab[bits] = 2^bits-1 的十进制位数（bits=0 哨兵 1）；
            // powtab[bits] = 该位数下限阈值 10^(位数-1)（bits=0 哨兵 0）——
            // uv 的位数 = digtab[bits] - (uv < powtab[bits])，投票一次比较即精确。
            if (declaredSyms.insert("rp.digtab").second) {
                std::string dig;
                dig.reserve(65);
                for (int b = 0; b <= 64; ++b) {
                    unsigned __int128 t = (b == 0) ? 0 : (((unsigned __int128)1 << b) - 1);
                    int d = 1;
                    if (t != 0) { d = 0; while (t != 0) { ++d; t /= 10; } }
                    dig.push_back((char)d);
                }
                pending += "@rp.digtab = private unnamed_addr constant " + llvmBytesConstant(dig) + "\n";
            }
            if (declaredSyms.insert("rp.powtab").second) {
                std::string s = "@rp.powtab = private unnamed_addr constant [65 x i64] [";
                for (int b = 0; b <= 64; ++b) {
                    unsigned long long thr = 0;
                    if (b > 0) {
                        unsigned __int128 t = ((unsigned __int128)1 << b) - 1;
                        int d = 0;
                        while (t != 0) { ++d; t /= 10; }
                        thr = 1;
                        for (int i = 1; i < d; ++i) thr *= 10ULL;
                    }
                    if (b > 0) s += ", ";
                    s += "i64 " + std::to_string((long long)thr);
                }
                s += "]\n";
                pending += s;
            }
        }

        void Emitter::emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline) {
            emitDecimalPacked(iv, "i64", Lexit, withNewline);
        }

        int Emitter::regTagPrintRun(int i, int e, std::string& keyOut) {
            const auto keyOfPrint = [&](int si) -> std::string {
                const Stmt& st = pf->stmts[(size_t)si];
                if (st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)pf->exprs.size()) return "";
                const Expr& pe = pf->exprs[(size_t)st.expr];
                if (pe.kind != ExprKind::Name) return "";
                { TVal ovr; if (inlineParamOf(pe, ovr)) return ""; }  // 内联形参无格键、快检跳过（addrOfName 空槽会污染 %scr）
                const std::string ptr = addrOfName(pe);
                if (ptr.empty() || ptr[0] != '@') return "";
                const std::string key = stripCopySuffix(ptr.substr(1));
                if (!regTagOptions.count(key) || !regTagBySym.count(key)) return "";
                return key;
            };
            const std::string k0 = keyOfPrint(i);
            if (k0.empty()) return 0;
            int run = 1;
            for (int j = i + 1; j < e && j < (int)pf->stmts.size(); ++j) {
                if (rp::modules::stmtSpanEnd(pf->stmts, j) != j + 1) break;  // 仅单语句跨度的直属 PrintStmt 可连折
                if (keyOfPrint(j) != k0) break;
                ++run;
            }
            if (run < 2) return 0;
            keyOut = k0;
            return run;
        }

        void Emitter::emitPrintRegTagRun(const std::string& key, int count) {
            // 寄存器 tag 连打分派（与 PrintStmt 单次分派同形）：tag 只判一次，各选项块内值连打 count 遍（每遍带换行）
            if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }  // 分派块内送货自全局起算（switch 多路汇合不沿用符号）
            const auto& opts = regTagOptions[key];
            const std::string tagv = regTagBySym[key];
            const std::string pvI = regPayloadBySym.count(key) ? regPayloadBySym[key] : "0";  // kind3 int 载荷寄存器
            const std::string Ljoin = freshLabel(), Ldef = freshLabel();
            std::vector<std::string> optL(opts.size());
            for (auto& x : optL) x = freshLabel();
            line("switch i64 " + tagv + ", label %" + Ldef + " [");
            for (size_t oi = 0; oi < opts.size(); ++oi)
                line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
            line("]");
            const auto emitOnce = [&](const RegTagOption& op) {
                if (op.kind == 1) {
                    const std::string sym = litSymFor(fileId, 't', 0, op.text, false);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    emitOutBytes(gp, std::to_string(op.text.size()));
                } else if (op.kind == 2) {
                    emitOutTextChunk(op.text);
                } else if (op.kind == 3) {
                    const std::string Lcont = freshLabel();
                    emitI64Decimal(pvI, Lcont, true);
                    block(Lcont);  // 换行已随打包送货落位，下一遍连打在出口块继续
                } else {
                    const std::string ngp = fresh();
                    line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                    emitOutBytes(ngp, "4");
                }
                if (op.kind != 3) emitOutTextChunk("\n");  // kind3 换行已并入打包送货
            };
            for (size_t oi = 0; oi < opts.size(); ++oi) {
                block(optL[oi]);
                for (int k = 0; k < count; ++k) emitOnce(opts[oi]);
                br(Ljoin);
            }
            block(Ldef);
            { const RegTagOption noneOpt{0, ""};
              for (int k = 0; k < count; ++k) emitOnce(noneOpt); }
            br(Ljoin);
            block(Ljoin);
        }

    }  // namespace detail
}  // namespace rp::cli
