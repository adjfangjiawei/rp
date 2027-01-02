#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "StmtEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>
#include <climits>
#include <cmath>

// Emitter 方法定义：连续 print 融合判定与融合送货（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void PrintEmitter::emitPrintFusionSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin, int count) {
            // 融合送货（步数含中间简单赋值）：payload 按语句序求值（小整数取寄存器打包、静态文本为编译期字节），
            // 简单赋值按原序原样发出（转发登记随之更新，后续 payload 取发射期真实转发值）；一次容量判定（静态光标
            // 免判定直落）+ 一次游标写回贯穿整段。准入判定见 printFusionRunSteps（overlay 与发射期状态的对应由本函数
            // 同口径重导出保证，不符即崩溃桩，禁静默降级）。
            if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // 融合段自全局游标起算口径不变（段内自持偏移链）
            std::vector<FusionItem> items;
            long long staticLen = 0;
            // 发射期镜像：中间简单赋值若未在 ssaForwardBySym 登记转发事实（文本类），payload 分类退回编译期字节；
            // 与 printFusionRunSteps 的 overlay 同口径（仅本段内累积），分类仍三处不符才走崩溃桩
            FusionMirrorMap mirror;
            for (int p = begin; p < begin + count; ++p) {
                FusionAct act;
                if (!stepAt(p, act)) em_.dynGone<void>("slowpath-printfusion-steps");
                if (act.type == 1) {
                    // 语句间简单赋值：按原序发出（登记转发态供后续 payload 读取）
                    const Stmt& s = em_.pf->stmts[(size_t)act.idx];
                    if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) StmtEmitter(em_).emitVarStmtByIndex(s.varIndex);
                    else StmtEmitter(em_).emitStmt(s);
                    fusionMirrorApplyStmt(mirror, s);
                    continue;
                }
                if (act.type == 2) {
                    StmtEmitter(em_).emitVarStmtByIndex(act.idx);
                    fusionMirrorApplyVar(mirror, act.idx);
                    continue;
                }
                const Stmt& s = em_.pf->stmts[(size_t)act.idx];
                const Expr& pe = em_.pf->exprs[(size_t)s.expr];
                FusionItem it;
                classifyFusionItem(s, mirror, it);
                if (it.isText) staticLen += (long long)it.bytes.size();
                items.push_back(it);
            }
            // 相邻静态文本段合并为整块字节流（12B 一次 i64+i32 而非逐段拆分双写）
            for (size_t ii = 1; ii < items.size();) {
                if (items[ii].isText && items[ii - 1].isText) {
                    items[ii - 1].bytes += items[ii].bytes;
                    items.erase(items.begin() + (long)ii);
                } else ++ii;
            }
            std::string pos;
            std::string bufPtr = "@.rp.outbuf", bufTy = "[65536 x i8]";
            bool useStack = false;
            long long stackCapVal = 0;  // 栈缓冲容量（slackAfter 按最坏块尾偏移算，须含定宽过冲余量）
            const long long entryStaticVal = em_.outPosStatic ? em_.outPosStaticVal : -1;
            if (em_.outPosStatic) {
                // 栈缓冲复核（候选上限由顶层钩子覆盖证明给出，见 Codegen.cpp）：入口逻辑游标 0、无待落位文本、
                // 最坏总长不超上限且本段在顶层入口函数——小缓冲 alloca 落位（finishScr 提升入口块），收尾整段直写
                if (em_.outStackCap > 0 && entryStaticVal == 0 && em_.curEnc < 0 && em_.outPending.empty() && em_.outPendingUnknown.empty()) {
                    long long worstLen = 0;
                    bool anyDual = false, anyScaled = false;
                    for (const auto& it : items) {
                        worstLen += it.isText ? (long long)it.bytes.size() : (it.worstDigits + (it.isSigned ? 2 : 1));
                        if (!it.word2.empty()) anyDual = true;
                        if (it.isScaledFloat) anyScaled = true;
                    }
                    if (worstLen <= em_.outStackCap) {
                        long long cap = (worstLen + 4 + 15) / 16 * 16;  // 最坏总长后至少留 4B 余量再上取 16；具体过冲仍由 slackAfter 与融合 totW 按本 cap 复核，不足即窄写/不融合
                        if (cap < 16) cap = 16;
                        if (anyDual && cap < worstLen + 6) cap += 16;  // 双寄存器第二字定宽 i64 至多 6B 过冲（D=9 时有效仅数字 1B+换行 1B）；上取 16 余量（最小 4B）不足 6B 才补一档，余量充足不放大（worstLen=34→cap 48，余 14B）
                        if (anyScaled && cap < worstLen + 5) cap += 16;  // 缩放浮点后缀定宽 i64 至多过冲 5B（后缀实长>=3B）；余量不足才补一档
                        useStack = true;
                        stackCapVal = cap;
                        bufTy = "[" + std::to_string(cap) + " x i8]";
                        const std::string sb = em_.fresh();
                        em_.line(sb + " = alloca " + bufTy + ", align 16");
                        bufPtr = sb;
                        em_.outStackBuf = sb;
                        em_.outStackTy = bufTy;
                    }
                }
                // 静态光标直线落位：基址为编译期逻辑游标常量（首行发射先落静态 pending，二者一致），
                // 容量已由 printFusionRunSteps 准入证明（逻辑游标+最坏总长<=65536）——免 load/判定/分支，顺次直存；
                // 静态段不算总长链（无容量判定消费，免死指令）
                pos = std::to_string(entryStaticVal);
            } else {
                std::string total = std::to_string(staticLen);
                for (const auto& it : items) {
                    if (it.isText) continue;
                    const std::string one0 = em_.fresh(), tot2 = em_.fresh();
                    if (it.isSigned) {
                        const std::string osum = em_.fresh();
                        em_.line(osum + " = add nsw i64 " + it.lenNum + ", " + it.signVal);
                        em_.line(one0 + " = add nsw i64 " + osum + ", 1");
                    } else if (it.isScaledFloat) {
                        em_.line(one0 + " = add nsw i64 " + it.lenNum + ", " + it.sufLen);  // 缩放浮点整行长 = 整数部位数 + 小数后缀长（含换行）
                    } else if (it.isDynFloat) {
                        em_.line(one0 + " = add nsw i64 0, " + std::to_string(it.worstDigits + 1));  // 通用动态浮点整行最坏长 = fmt_f64 登记 24B + 换行（容量判定按最坏计，实际长送货期取调用返回）
                    } else {
                        em_.line(one0 + " = add nsw i64 " + it.lenNum + ", 1");
                    }
                    em_.line(tot2 + " = add nsw i64 " + total + ", " + one0);
                    total = tot2;
                }
                const std::string cur = em_.fresh(), sum = em_.fresh(), sum2 = em_.fresh(), fits = em_.fresh();
                em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                em_.line(sum + " = add nsw i64 " + cur + ", " + total);
                em_.line(sum2 + " = add nsw i64 " + sum + ", 8");
                em_.line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                const std::string Lf = em_.freshLabel(), Ls = em_.freshLabel(), Lstore = em_.freshLabel();
                em_.brIf(fits, Lf, Ls);
                em_.block(Lf);
                em_.br(Lstore);
                em_.block(Ls);
                em_.line("call void @rp.rt.outflush()");
                em_.br(Lstore);
                em_.block(Lstore);
                const std::string base = em_.fresh();
                em_.line(base + " = phi i64 [ " + cur + ", %" + Lf + " ], [ 0, %" + Ls + " ]");
                pos = base;
            }
            const auto gepAtF = [&](const std::string& at) {
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 " + at);
                return gp;
            };
            const auto litNumOf = [](const std::string& x, long long& v) -> bool {
                if (x.empty()) return false;
                const size_t s0 = (x[0] == '-') ? 1 : 0;
                if (s0 == x.size()) return false;
                long long acc = 0;
                for (size_t ci = s0; ci < x.size(); ++ci) {
                    if (x[ci] < '0' || x[ci] > '9') return false;
                    acc = acc * 10 + (x[ci] - '0');
                }
                v = (s0 ? -acc : acc);
                return true;
            };
            // 偏移合成：基址 0 直接取增量表达式、双字面量编译期折叠（免 add 0 与字面量常量链）
            const auto addPos = [&](const std::string& base, const std::string& delta) -> std::string {
                long long bv = 0, dv = 0;
                if (litNumOf(base, bv) && litNumOf(delta, dv)) return std::to_string(bv + dv);
                if (base == "0") return delta;
                const std::string np = em_.fresh();
                em_.line(np + " = add nsw i64 " + base + ", " + delta);
                return np;
            };
            long long worstSoFar = 0;  // 已送货项最坏累计长（运行期块尾偏移不超基址 + 本值，前缀取最坏）
            for (size_t ii = 0; ii < items.size(); ++ii) {
                const auto& it = items[ii];
                if (it.isText) {
                    // 头部合并（文本+有符号项）：文本与负号在编译期/寄存器内拼进数字包，一次 i64 加一次 i16
                    // 非重叠写入，消掉文本常数、负号字节与数字包三处重叠存储。准入：L<=6（移位量 (L+sign)*8<=56，
                    // 无 64 移位毒化）、L+worstDigits<=8（跨界字节至多 2B 由 i16 尾承载）、符号项换行已融合（sWm>0，
                    // withNl 构法同符号项送货、入选档 word 高位恒零相或不污染）、物理落点 pos+10 在已证明容量内
                    // （栈/静态基址已知；动态基址未知不合）。推进口径同符号项：dpos 已含负号位移，只加位数与换行。
                    bool mergedHead = false;
                    if (ii + 1 < items.size() && items[ii + 1].isSigned && !items[ii + 1].isBool) {
                        const FusionItem& nx = items[ii + 1];
                        const long long L = (long long)it.bytes.size();
                        const long long sWm = (nx.storeTy == "i64") ? (nx.worstDigits < 8 ? 8 : 0)
                                            : (nx.storeTy == "i32") ? (nx.worstDigits == 4 ? 8 : 4)
                                            : (nx.storeTy == "i16" && nx.worstDigits == 2) ? 4
                                            : (nx.storeTy == "i16" && nx.worstDigits == 1) ? 2 : 0;
                        const long long capM = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        if (L >= 1 && L <= 6 && sWm > 0 && L + nx.worstDigits <= 8 && capM > 0 && worstSoFar + 10 <= capM) {
                            std::string withNlM;
                            if (sWm == 2) {
                                withNlM = em_.fresh();
                                em_.line(withNlM + " = or i64 " + nx.word + ", 2560");
                            } else {
                                const std::string shM = em_.fresh();
                                em_.line(shM + " = shl i64 " + nx.lenNum + ", 3");
                                const std::string nlM = em_.fresh();
                                em_.line(nlM + " = shl i64 10, " + shM);
                                withNlM = em_.fresh();
                                em_.line(withNlM + " = or i64 " + nx.word + ", " + nlM);
                            }
                            unsigned long long packM = 0;
                            for (size_t bi = 0; bi < it.bytes.size(); ++bi)
                                packM |= (unsigned long long)(unsigned char)it.bytes[bi] << (8 * bi);
                            const std::string amt0 = em_.fresh();
                            em_.line(amt0 + " = add nsw i64 " + nx.signVal + ", " + std::to_string(L));
                            const std::string amt = em_.fresh();
                            em_.line(amt + " = shl i64 " + amt0 + ", 3");
                            const std::string shifted = em_.fresh();
                            em_.line(shifted + " = shl i64 " + withNlM + ", " + amt);
                            const std::string signTerm = em_.fresh();
                            em_.line(signTerm + " = mul i64 " + nx.signVal + ", " + i64ToString(45ULL << (8 * L)));
                            const std::string partM = em_.fresh();
                            em_.line(partM + " = or i64 " + i64ToString(packM) + ", " + signTerm);
                            const std::string mergedM = em_.fresh();
                            em_.line(mergedM + " = or i64 " + partM + ", " + shifted);
                            em_.line("store i64 " + mergedM + ", ptr " + gepAtF(pos) + ", align 1");
                            const std::string ramt = em_.fresh();
                            em_.line(ramt + " = sub nsw i64 64, " + amt);
                            const std::string hiM = em_.fresh();
                            em_.line(hiM + " = lshr i64 " + withNlM + ", " + ramt);
                            const std::string hi16 = em_.fresh();
                            em_.line(hi16 + " = trunc i64 " + hiM + " to i16");
                            em_.line("store i16 " + hi16 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                            const std::string dposM = addPos(addPos(pos, std::to_string(L)), nx.signVal);
                            long long lvM = 0;
                            if (litNumOf(nx.lenNum, lvM)) pos = addPos(dposM, std::to_string(lvM + 1));
                            else pos = addPos(addPos(dposM, nx.lenNum), "1");
                            worstSoFar += L + nx.worstDigits + 2;
                            ++ii;  // 符号项已并入本段
                            mergedHead = true;
                        }
                    }
                    if (!mergedHead) {
                        // i128 过冲余量证明（slackAfter）：栈模式基址 0、静态模式基址 entryStaticVal 编译期已知，
                        // 故块尾最坏偏移 = 基址 +worstSoFar+本块长，余量 = 容量 - 之；非静态模式游标运行期未知，余量 0
                        long long slackAfter = 0;
                        if (useStack) slackAfter = stackCapVal - (worstSoFar + (long long)it.bytes.size());
                        else if (entryStaticVal >= 0) slackAfter = 65536 - entryStaticVal - (worstSoFar + (long long)it.bytes.size());
                        if (slackAfter < 0) slackAfter = 0;
                        OutEmitter(em_).emitOutImmStores(it.bytes, pos, bufPtr, bufTy, slackAfter);
                        pos = addPos(pos, std::to_string(it.bytes.size()));
                        worstSoFar += (long long)it.bytes.size();
                    }
                } else if (it.isBool) {
                    // 动态 bool 送货：select 打包整行一次定宽存储（i64 8B；超出长度的尾字节为打包立即数零字节）。
                    // 容量证明同有符号项口径：动态模式由总量链（含本项 len+1）+8B 守卫、静态/栈模式由准入最坏长（6）证明。
                    em_.line("store i64 " + it.word + ", ptr " + gepAtF(pos) + ", align 1");
                    pos = addPos(pos, it.lenNum);
                    worstSoFar += 6;
                } else if (it.isScaledFloat) {
                    // 缩放浮点送货：整行最坏长<=8 且单字整数部时，整数部词（高位字节恒零，各数字档布局
                    // 保证）与小数后缀左移 lenNum*8 相或，一次 i64 定宽落盘——过冲<=4B（整行实际长>=4B），
                    // 短于双存后缀的至多 5B 过冲，容量证明同口径不变（动态总量链 +8B 守卫、栈 cap 余量
                    // 补档、静态准入最坏长 +8B）；其余按整数部窄存 + 后缀定宽 i64 双存。推进以数字包
                    // 起点为基：pos 与 sufLen 皆字面量时常数并入基址（36+3→39 一条 add）。
                    long long pv0 = 0, sv0 = 0;
                    const bool litAdv = litNumOf(pos, pv0) && litNumOf(it.sufLen, sv0);
                    std::string sufPos;
                    if (it.word2.empty() && it.worstDigits + 1 <= 8) {
                        long long lv0 = 0;
                        std::string amt;
                        if (litNumOf(it.lenNum, lv0)) amt = std::to_string(lv0 * 8);
                        else { amt = em_.fresh(); em_.line(amt + " = shl i64 " + it.lenNum + ", 3"); }
                        const std::string shSuf = em_.fresh();
                        em_.line(shSuf + " = shl i64 " + it.sufWord + ", " + amt);
                        const std::string fullW = em_.fresh();
                        em_.line(fullW + " = or i64 " + it.word + ", " + shSuf);
                        em_.line("store i64 " + fullW + ", ptr " + gepAtF(pos) + ", align 1");
                    } else {
                        sufPos = addPos(pos, it.lenNum);
                        const std::string tw = (it.storeTy == "i64") ? it.word : em_.fresh();
                        if (tw != it.word) em_.line(tw + " = trunc i64 " + it.word + " to " + it.storeTy);
                        em_.line("store " + it.storeTy + " " + tw + ", ptr " + gepAtF(pos) + ", align 1");
                        em_.line("store i64 " + it.sufWord + ", ptr " + gepAtF(sufPos) + ", align 1");
                    }
                    if (litAdv) pos = addPos(std::to_string(pv0 + sv0), it.lenNum);
                    else {
                        if (sufPos.empty()) sufPos = addPos(pos, it.lenNum);
                        pos = addPos(sufPos, it.sufLen);
                    }
                    worstSoFar += it.worstDigits + 1;
                } else if (it.isDynFloat) {
                    // 通用动态浮点送货: @rp.rt.fmt_f64 直接写入 buf+pos(目标位置, 零临时缓冲/零 memcpy)并返回
                    // 实际长度, 换行紧随其后单字节落位。容量证明: 栈模式 pos 前缀最坏长 worstSoFar 与本项最坏
                    // 25B 之和不超 worstLen<=cap(fmt 实写至多 24B=登记 24B); 静态模式由准入最坏长 +
                    // entryStaticVal<=65536 证明; 动态模式由全段总量链(本项按最坏 25B 计) +8B 守卫证明。
                    // pos 自此运行期化, 后随文本以 SSA 偏移送货(同缩放项口径, slackAfter 按最坏前缀计仍安全)。
                    // 换行+后随文本合并: 下一项为文本项且 '\n'+其字节(含尾换行)总长<=8 时拼成单字立即数
                    // 一次 i64 落盘(省单独换行存储与文本段存储); 容量复核同其它定宽存储口径——栈/静态
                    // 以 worstSoFar+worstDigits+8<=cap 复核物理尾界, 动态基址未知由全段总量链 +8B 守卫覆盖过冲。
                    const std::string lenF = em_.fresh();
                    em_.line(lenF + " = call i64 @rp.rt.fmt_f64(double " + it.floatVal + ", ptr " + gepAtF(pos) + ")");
                    const std::string nlPosF = addPos(pos, lenF);
                    bool mergedNext = false;
                    if (ii + 1 < items.size() && items[ii + 1].isText) {
                        const std::string& nbF = items[ii + 1].bytes;
                        const long long mergedLen = 1 + (long long)nbF.size();
                        const long long capNowF = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        if (mergedLen <= 8 && (capNowF == 0 || worstSoFar + it.worstDigits + 8 <= capNowF)) {
                            unsigned long long packF = 10ULL;
                            for (size_t bi = 0; bi < nbF.size(); ++bi)
                                packF |= (unsigned long long)(unsigned char)nbF[bi] << (8 * (bi + 1));
                            em_.line("store i64 " + i64ToString(packF) + ", ptr " + gepAtF(nlPosF) + ", align 1");
                            pos = addPos(nlPosF, std::to_string(mergedLen));
                            worstSoFar += it.worstDigits + mergedLen;
                            ++ii;  // 后随文本已并入本段
                            mergedNext = true;
                        }
                    }
                    if (!mergedNext) {
                        em_.line("store i8 10, ptr " + gepAtF(nlPosF));
                        pos = addPos(nlPosF, "1");
                        worstSoFar += it.worstDigits + 1;
                    }
                } else if (it.isSigned) {
                    // 有符号小整数送货：负号字节先落位、数字包按 isNeg 偏移直存覆盖之（正数时偏移 0 正好覆写负号位）。
                    // 容量证明：动态模式由全段总量链（含本项 len+sign+1）+8B 守卫覆盖定宽存储过冲；静态/栈模式由
                    // printFusionRunSteps 最坏长（含负号位、起始 +8 过冲余量）证明——与 worstSoFar 同步推进。
                    em_.line("store i8 45, ptr " + gepAtF(pos));
                    const std::string dpos = addPos(pos, it.signVal);
                    // 换行前向融合（有符号项）：换行相对数字包起点（dpos）左移 len*8 并入 word 一次定宽存储
                    // （负号位在包外单独落位，位移不含 signVal）。i16 档仅一位数融合（word 高字节恒零，同尾换行口径）、
                    // i32 四位数档扩宽 i64。准入：动态模式由全段总量守卫覆盖过冲；静态/栈模式复核
                    // worstSoFar+负号位+存储宽<=容量，不足走原数字+单独换行存储。
                    const long long capS = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : -1);
                    const long long sW = (it.storeTy == "i64") ? (it.worstDigits < 8 ? 8 : 0)  // 八位数档数字包已满 8B，换行无处安放（位移将达 64），不融合
                                         : (it.storeTy == "i32") ? (it.worstDigits == 4 ? 8 : 4)
                                         : (it.storeTy == "i16" && it.worstDigits == 2) ? 4  // 两位数档洁净包高位恒零，扩宽 i32 并入
                                         : (it.storeTy == "i16" && it.worstDigits == 1) ? 2 : 0;
                    const bool fuseNlS = sW > 0 && (capS < 0 || worstSoFar + 1 + sW <= capS);
                    if (fuseNlS && sW == 2) {
                        const std::string withNl = em_.fresh();
                        em_.line(withNl + " = or i64 " + it.word + ", 2560");
                        const std::string tw16 = em_.fresh();
                        em_.line(tw16 + " = trunc i64 " + withNl + " to i16");
                        em_.line("store i16 " + tw16 + ", ptr " + gepAtF(dpos) + ", align 1");
                    } else if (fuseNlS) {
                        const std::string shS = em_.fresh();
                        em_.line(shS + " = shl i64 " + it.lenNum + ", 3");
                        const std::string nlS = em_.fresh();
                        em_.line(nlS + " = shl i64 10, " + shS);
                        const std::string withNl = em_.fresh();
                        em_.line(withNl + " = or i64 " + it.word + ", " + nlS);
                        if (sW == 8) {
                            em_.line("store i64 " + withNl + ", ptr " + gepAtF(dpos) + ", align 1");
                        } else {
                            const std::string tw32 = em_.fresh();
                            em_.line(tw32 + " = trunc i64 " + withNl + " to i32");
                            em_.line("store i32 " + tw32 + ", ptr " + gepAtF(dpos) + ", align 1");
                        }
                    } else {
                        const std::string tw = (it.storeTy == "i64") ? it.word : em_.fresh();
                        if (tw != it.word) em_.line(tw + " = trunc i64 " + it.word + " to " + it.storeTy);
                        em_.line("store " + it.storeTy + " " + tw + ", ptr " + gepAtF(dpos) + ", align 1");
                        em_.line("store i8 10, ptr " + gepAtF(addPos(dpos, it.lenNum)));
                    }
                    long long lvS = 0;
                    if (litNumOf(it.lenNum, lvS)) pos = addPos(dpos, std::to_string(lvS + 1));
                    else pos = addPos(addPos(dpos, it.lenNum), "1");  // dpos 已含负号位移，推进只剩位数+换行（勿再叠加 signVal）
                    worstSoFar += it.worstDigits + 2;
                } else {
                    // 换行+后随文本融合：本项换行与下一文本项拼成后缀常量，左移 len*8 后与数字包 OR，
                    // 一次拆宽存储（i64+i32/i64）同时落数字/换行/后随文本，消掉单独的 store i8 10 与文本段存储。
                    // 准入：数字与后缀同入 16B 组合（worstDigits+1+S<=16；worstDigits<8 时拆 i64 双路移位，
                    // =8 时移位可达 64，以单 select 把低路贡献清零）、存储总宽（W+S 上取的存储档）在
                    // 已证明容量内（worstSoFar+totW<=cap，口径同 slackAfter）；基址未知（动态模式）不合；
                    // 两位档（storeTy i16）不合：其数字包高位字节在长度不足时是数字字符（个位/零）而非零位，
                    // 与后缀相或会污染字节（掩码清零的代价高于收益），走原数字+单独换行存储。
                    // 双寄存器精确位数档送货（lenNum 为常数位数 D）：首字+第二字定宽落盘；后随文本时
                    // 后缀（换行+文本）拼入第二字与尾字（跨界尾字按余长精确宽度拆写、物理尾端=逻辑块尾，
                    // 容量按块尾精确复核）；否则换行常数移位并入第二字（D<16）。
                    // 容量：动态模式由全段总量守卫覆盖双写过冲（本项逻辑长>=10，物理 16B 过冲<=6<8）；
                    // 栈模式由 cap 余量 >=6B 保证（round16(worstLen+4) 余量不足 6B 时补一档），静态模式由准入 +8 过冲界覆盖。
                    bool dualHandled = false;
                    if (!it.word2.empty()) {
                        long long Dv = 0;
                        if (litNumOf(it.lenNum, Dv) && Dv >= 9 && Dv <= 16) {
                            const long long capD = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                            bool mergedSuf = false;
                            if (ii + 1 < items.size() && items[ii + 1].isText) {
                                const std::string& nb = items[ii + 1].bytes;
                                const long long S = (long long)nb.size();
                                const long long sufTot = 1 + S;
                                const long long room2 = 16 - Dv;
                                unsigned __int128 suf = 10;
                                for (size_t bi = 0; bi < nb.size(); ++bi)
                                    suf |= (unsigned __int128)(unsigned char)nb[bi] << (8 * (bi + 1));
                                if (sufTot <= room2) {
                                    const unsigned long long sufLo = (unsigned long long)suf;
                                    const std::string with2 = em_.fresh();
                                    em_.line(with2 + " = or i64 " + it.word2 + ", " + i64ToString(sufLo << (8 * (Dv - 8))));
                                    em_.line("store i64 " + it.word + ", ptr " + gepAtF(pos) + ", align 1");
                                    em_.line("store i64 " + with2 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                    pos = addPos(pos, std::to_string(Dv + sufTot));
                                    worstSoFar += Dv + sufTot;
                                    ++ii;
                                    mergedSuf = true;
                                } else if (capD > 0 && worstSoFar + Dv + sufTot <= capD && sufTot <= room2 + 8) {
                                    const unsigned long long sufFirst = (unsigned long long)suf & ((1ULL << (8 * room2)) - 1ULL);
                                    const unsigned long long sufTail = (unsigned long long)(suf >> (8 * room2));
                                    const std::string with2 = em_.fresh();
                                    em_.line(with2 + " = or i64 " + it.word2 + ", " + i64ToString(sufFirst << (8 * (Dv - 8))));
                                    em_.line("store i64 " + it.word + ", ptr " + gepAtF(pos) + ", align 1");
                                    em_.line("store i64 " + with2 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                    // 尾字按余长精确宽度拆写（2B->i16、1B->i8、3B->i16+i8、4B->i32、5B->i32+i8、
                                    // 6B->i32+i16、7B->i32+i16+i8、8B->i64），不再整字写后被下一项覆盖（消重叠存储）。
                                    {
                                        const long long tailLen = sufTot - room2;
                                        const auto storeTail = [&](long long off, const std::string& val, const char* ty) {
                                            em_.line("store " + std::string(ty) + " " + val + ", ptr " + gepAtF(addPos(pos, std::to_string(16 + off))) + ", align 1");
                                        };
                                        if (tailLen == 8) {
                                            storeTail(0, i64ToString(sufTail), "i64");
                                        } else {
                                            long long tOff = 0, tRem = tailLen;
                                            if (tRem >= 4) { const unsigned int v32 = (unsigned int)sufTail; storeTail(0, v32 >= 0x80000000U ? std::to_string((long long)v32 - 4294967296LL) : std::to_string(v32), "i32"); tOff = 4; tRem -= 4; }
                                            if (tRem >= 2) { storeTail(tOff, std::to_string((unsigned int)((sufTail >> (8 * tOff)) & 0xffffULL)), "i16"); tOff += 2; tRem -= 2; }
                                            if (tRem == 1) storeTail(tOff, std::to_string((unsigned int)((sufTail >> (8 * tOff)) & 0xffULL)), "i8");
                                        }
                                    }
                                    pos = addPos(pos, std::to_string(Dv + sufTot));
                                    worstSoFar += Dv + sufTot;
                                    ++ii;
                                    mergedSuf = true;
                                }
                            }
                            if (!mergedSuf) {
                                em_.line("store i64 " + it.word + ", ptr " + gepAtF(pos) + ", align 1");
                                if (Dv < 16) {
                                    const std::string with2 = em_.fresh();
                                    em_.line(with2 + " = or i64 " + it.word2 + ", " + i64ToString(10ULL << (8 * (Dv - 8))));
                                    em_.line("store i64 " + with2 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                } else {
                                    em_.line("store i64 " + it.word2 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                    em_.line("store i8 10, ptr " + gepAtF(addPos(pos, "16")));
                                }
                                pos = addPos(pos, std::to_string(Dv + 1));
                                worstSoFar += Dv + 1;
                            }
                            dualHandled = true;
                        }
                    }
                    bool mergedNl = false;
                    if (!dualHandled && ii + 1 < items.size() && items[ii + 1].isText) {
                        const std::string& nb = items[ii + 1].bytes;
                        const long long S = (long long)nb.size();
                        const long long W = it.storeTy == "i64" ? 8 : it.storeTy == "i32" ? 4 : it.storeTy == "i16" ? 2 : 1;
                        const long long capNow = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        const long long needNow = W + S;
                        const long long hiNeed = it.worstDigits + 1 + S - 8;
                        const long long totW = needNow <= 8 ? (needNow <= 4 ? 4 : 8) : (hiNeed <= 0 ? 8 : 8 + (hiNeed <= 4 ? 4 : 8));
                        if (capNow > 0 && it.storeTy != "i16" && needNow <= 16 && it.worstDigits + 1 + S <= 16 && worstSoFar + totW <= capNow) {
                            unsigned __int128 suf = 10;  // 后缀：'\n' + 后随文本字节（低字节在前）
                            for (size_t bi = 0; bi < nb.size(); ++bi)
                                suf |= (unsigned __int128)(unsigned char)nb[bi] << (8 * (bi + 1));
                            if (it.worstDigits < 8) {
                                // 纯 i64 双路：len*8 恒在 [8,56]，故 64-shift 恒在 [8,56]，无 i128 变量移位、
                                // 无移位 64 的 UB。数字 word 在 i32/i64 两档高位字节为零（零填充打包/右移补零），
                                // 与移位后的后缀相或不会污染数字字节及其后的后缀字节。
                                const unsigned long long sufLo = (unsigned long long)suf;
                                const unsigned long long sufHi = (unsigned long long)(suf >> 64);
                                const std::string sh64 = em_.fresh();
                                em_.line(sh64 + " = shl i64 " + it.lenNum + ", 3");
                                const std::string sufLoShifted = em_.fresh();
                                em_.line(sufLoShifted + " = shl i64 " + i64ToString(sufLo) + ", " + sh64);
                                const std::string lo = em_.fresh();
                                em_.line(lo + " = or i64 " + it.word + ", " + sufLoShifted);
                                if (totW <= 4) {
                                    const std::string tw2 = em_.fresh();
                                    em_.line(tw2 + " = trunc i64 " + lo + " to i32");
                                    em_.line("store i32 " + tw2 + ", ptr " + gepAtF(pos) + ", align 1");
                                } else {
                                    em_.line("store i64 " + lo + ", ptr " + gepAtF(pos) + ", align 1");
                                    if (totW > 8) {
                                        const std::string hiCnt = em_.fresh();
                                        em_.line(hiCnt + " = sub nsw i64 64, " + sh64);
                                        const std::string hiPart = em_.fresh();
                                        em_.line(hiPart + " = lshr i64 " + i64ToString(sufLo) + ", " + hiCnt);
                                        std::string hi = hiPart;
                                        if (sufHi != 0) {
                                            const std::string hiShifted = em_.fresh();
                                            em_.line(hiShifted + " = shl i64 " + i64ToString(sufHi) + ", " + sh64);
                                            hi = em_.fresh();
                                            em_.line(hi + " = or i64 " + hiPart + ", " + hiShifted);
                                        }
                                        if (totW >= 16) {
                                            em_.line("store i64 " + hi + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        } else {
                                            const std::string hi32 = em_.fresh();
                                            em_.line(hi32 + " = trunc i64 " + hi + " to i32");
                                            em_.line("store i32 " + hi32 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        }
                                    }
                                }
                            } else {
                                // 八位数档：len 可为 8，shift 可达 64。左移计数先与 63 相与避免毒化，
                                // 再以单 select 在 shift==64 时把低路贡献清零；此时后缀整体落在高路，
                                // 高路右移计数 64-shift 在 [0,56] 内合法。由此融合路径不再出现 i128 变量移位。
                                const unsigned long long sufLo = (unsigned long long)suf;
                                const unsigned long long sufHi = (unsigned long long)(suf >> 64);
                                const std::string sh64 = em_.fresh();
                                em_.line(sh64 + " = shl i64 " + it.lenNum + ", 3");
                                const std::string sh63 = em_.fresh();
                                em_.line(sh63 + " = and i64 " + sh64 + ", 63");
                                const std::string keepCond = em_.fresh();
                                em_.line(keepCond + " = icmp ne i64 " + sh64 + ", 64");
                                const std::string sufLoShifted0 = em_.fresh();
                                em_.line(sufLoShifted0 + " = shl i64 " + i64ToString(sufLo) + ", " + sh63);
                                const std::string sufLoShifted = em_.fresh();
                                em_.line(sufLoShifted + " = select i1 " + keepCond + ", i64 " + sufLoShifted0 + ", i64 0");
                                const std::string lo = em_.fresh();
                                em_.line(lo + " = or i64 " + it.word + ", " + sufLoShifted);
                                if (totW <= 4) {
                                    const std::string tw2 = em_.fresh();
                                    em_.line(tw2 + " = trunc i64 " + lo + " to i32");
                                    em_.line("store i32 " + tw2 + ", ptr " + gepAtF(pos) + ", align 1");
                                } else {
                                    em_.line("store i64 " + lo + ", ptr " + gepAtF(pos) + ", align 1");
                                    if (totW > 8) {
                                        const std::string hiCnt = em_.fresh();
                                        em_.line(hiCnt + " = sub nsw i64 64, " + sh64);
                                        const std::string hiPart = em_.fresh();
                                        em_.line(hiPart + " = lshr i64 " + i64ToString(sufLo) + ", " + hiCnt);
                                        std::string hi = hiPart;
                                        if (sufHi != 0) {
                                            const std::string hiShifted0 = em_.fresh();
                                            em_.line(hiShifted0 + " = shl i64 " + i64ToString(sufHi) + ", " + sh63);
                                            const std::string hiShifted = em_.fresh();
                                            em_.line(hiShifted + " = select i1 " + keepCond + ", i64 " + hiShifted0 + ", i64 0");
                                            hi = em_.fresh();
                                            em_.line(hi + " = or i64 " + hiPart + ", " + hiShifted);
                                        }
                                        if (totW >= 16) {
                                            em_.line("store i64 " + hi + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        } else {
                                            const std::string hi32 = em_.fresh();
                                            em_.line(hi32 + " = trunc i64 " + hi + " to i32");
                                            em_.line("store i32 " + hi32 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        }
                                    }
                                }
                            }
                            pos = addPos(addPos(pos, it.lenNum), std::to_string(1 + S));
                            worstSoFar += it.worstDigits + 1 + S;
                            ++ii;  // 后随文本已并入本段
                            mergedNl = true;
                        }
                    }
                    if (!dualHandled && !mergedNl) {
                        // 尾换行前向融合：无后随文本合并时，把本项换行左移 len*8 并入数字 word，
                        // 与数字一次定宽存储（i64 档同宽不增落点，i32 档仅 worstDigits<4 时换行仍在 i32 内、
                        // worstDigits==4 时扩宽 i64 存储使换行落第 5 字节，容量仍由下方 capTail 复核）。
                        // 准入：基址已知（栈/静态）且 physical 宽度在已证明容量内；数字 word 在入选档位
                        // 高位字节为零（零填充打包/右移补零；两位档为融合洁净包，一位数时高字节恒零），
                        // 相或不污染。八位数档不入；i16 两位数档扩宽 i32（容量由 tailW 复核）。
                        bool tailNl = false;
                        const long long capTail = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        const long long tailW = (it.storeTy == "i64" && it.worstDigits < 8) ? 8
                                                : (it.storeTy == "i32" && it.worstDigits < 4) ? 4
                                                : (it.storeTy == "i32" && it.worstDigits == 4) ? 8  // i32 四位数档：换行落第 5 字节，扩宽 i64 一次并入
                                                : (it.storeTy == "i16" && it.worstDigits == 2) ? 4  // i16 两位数档：洁净包高位恒零，扩宽 i32 并入换行
                                                : (it.storeTy == "i16" && it.worstDigits == 1) ? 2 : 0;  // i16 一位数档：并入换行（len 恒 1、word 高字节恒零）
                        if (capTail > 0 && tailW > 0 && worstSoFar + tailW <= capTail) {
                            if (tailW == 2) {
                                // i16 一位数档融合：word=uv+48 仅低字节（len 恒 1），直接置换行字节，i16 一次写两字节
                                const std::string withNl = em_.fresh();
                                em_.line(withNl + " = or i64 " + it.word + ", 2560");
                                const std::string tw16 = em_.fresh();
                                em_.line(tw16 + " = trunc i64 " + withNl + " to i16");
                                em_.line("store i16 " + tw16 + ", ptr " + gepAtF(pos) + ", align 1");
                            } else {
                                const std::string shTail = em_.fresh();
                                em_.line(shTail + " = shl i64 " + it.lenNum + ", 3");
                                const std::string nlShifted = em_.fresh();
                                em_.line(nlShifted + " = shl i64 10, " + shTail);
                                const std::string withNl = em_.fresh();
                                em_.line(withNl + " = or i64 " + it.word + ", " + nlShifted);
                                if (tailW == 8) {
                                    em_.line("store i64 " + withNl + ", ptr " + gepAtF(pos) + ", align 1");
                                } else {
                                    const std::string tw32 = em_.fresh();
                                    em_.line(tw32 + " = trunc i64 " + withNl + " to i32");
                                    em_.line("store i32 " + tw32 + ", ptr " + gepAtF(pos) + ", align 1");
                                }
                            }
                            long long lvT = 0;
                            if (litNumOf(it.lenNum, lvT)) pos = addPos(pos, std::to_string(lvT + 1));
                            else { const std::string one = em_.fresh(); em_.line(one + " = add nsw i64 " + it.lenNum + ", 1"); pos = addPos(pos, one); }
                            worstSoFar += it.worstDigits + 1;
                            tailNl = true;
                        }
                        if (!tailNl) {
                            const std::string tw = (it.storeTy == "i64") ? it.word : em_.fresh();
                            if (tw != it.word) em_.line(tw + " = trunc i64 " + it.word + " to " + it.storeTy);
                            em_.line("store " + it.storeTy + " " + tw + ", ptr " + gepAtF(pos) + ", align 1");
                            em_.line("store i8 10, ptr " + gepAtF(addPos(pos, it.lenNum)));
                            long long lvN = 0;
                            if (litNumOf(it.lenNum, lvN)) pos = addPos(pos, std::to_string(lvN + 1));
                            else { const std::string one = em_.fresh(); em_.line(one + " = add nsw i64 " + it.lenNum + ", 1"); pos = addPos(pos, one); }
                            worstSoFar += it.worstDigits + 1;
                        }
                    }
                }
            }
            if (useStack) {
                em_.outStackPos = pos;  // 收尾整段直写在模块装配尾刷点以此为长度（无全局游标写回）
            } else {
                const std::string storeLine = "store i64 " + pos + ", ptr @.rp.outcur, align 8";
                em_.line(storeLine);
                if (entryStaticVal == 0 && em_.curEnc < 0) {  // entryStaticVal 为分支前捕获（写回行经 line() 后静态跟踪已失效）
                    em_.outTailPos = pos;  // 尾直写候选：入口光标 0 的顶层融合段，其后无任何发射时尾刷改整段直写并删本行
                    em_.outTailStoreLine = storeLine;
                }
            }
        }


    }  // namespace detail
}  // namespace rp::cli
