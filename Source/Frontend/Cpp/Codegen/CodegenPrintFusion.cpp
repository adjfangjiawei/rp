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

        int PrintEmitter::printFusionRunSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin) {
            // 连续 print 融合准入（步骤序列抽象：stepAt(p, act) 取序列第 p 步，语句序与顶层事件序共用本判定）：
            // 自 begin 起的步骤串中，print payload 全为小整数直打（名转发 modBound / random 字面量界）或静态文本
            //（字面量串 / 转发字面量串（已知文本直发同口径）/ 转发整数字面量），payload 之间的简单赋值
            //（ExprStmt 赋值 / VarDeclStmt / 顶层 VarStmt 事件）只更新 overlay 转发态后继续成段（发射期按原序
            // 原样发出，见 emitPrintFusionSteps）；至少各含一个小整数段与一个文本段、最坏总长（含 +8 过冲余量）
            // <=65536，且静态光标段逻辑游标+最坏总长不越界——返回接受步数（止于最后一个接受的 print 步）。
            // 名转发在进入本函数前尚未登记的情形（如 a=random(100) 未发射），自 begin 向前回溯连续简单赋值步
            // 预演 overlay 至 begin 处再正式判定；回溯途中遇任何非简单前步即止。
            if (begin < 0) return 0;
            KindsEmitter(em_).computeKinds();
            struct FusionOv { int kind = 3; long long bound = 0; std::string bytes; };  // 0=小整数界 1=字符串文本 2=整数字面量文本 3=未知
            std::unordered_map<std::string, FusionOv> overlay;
            const auto rhsOv = [&](int ei) -> FusionOv {
                FusionOv bad;
                if (ei < 0 || ei >= (int)em_.pf->exprs.size()) return bad;
                const Expr& re = em_.pf->exprs[(size_t)ei];
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return {1, 0, re.textValue + "\n"};
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) return {2, 0, re.intText + "\n"};
                if (re.kind == ExprKind::Call && !re.parts.empty() && re.parts.back() == "random" &&
                    re.args.size() == 1 && re.args[0] >= 0 && re.args[0] < (int)em_.pf->exprs.size()) {
                    long long bv = 0;
                    if (em_.constIntOf(re.args[0], bv) && bv >= 1 && bv <= 100000000) return {0, bv, ""};
                    return bad;
                }
                if (re.kind == ExprKind::Name) {
                    const std::string p2 = ValueEmitter(em_).addrOfName(re);
                    if (!p2.empty() && p2[0] == '@') {
                        const auto it = overlay.find(em_.stripCopySuffix(p2.substr(1)));
                        if (it != overlay.end()) return it->second;
                    }
                    return bad;
                }
                return bad;
            };
            // 简单赋值语句 -> (目标键, overlay 值) 解析（理解不了返回 false）
            const auto parseMidStmt = [&](const Stmt& s, std::string& dstKey, FusionOv& ov) -> bool {
                ov = FusionOv{};
                dstKey.clear();
                if (s.kind == StmtKind::ExprStmt && s.expr >= 0 && s.expr < (int)em_.pf->exprs.size()) {
                    const Expr& ae = em_.pf->exprs[(size_t)s.expr];
                    if (ae.kind == ExprKind::Assign && ae.a >= 0 && ae.b >= 0 &&
                        ae.a < (int)em_.pf->exprs.size() && em_.pf->exprs[(size_t)ae.a].kind == ExprKind::Name) {
                        const std::string tp = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)ae.a]);
                        if (!tp.empty() && tp[0] == '@') {
                            dstKey = em_.stripCopySuffix(tp.substr(1));
                            ov = rhsOv(ae.b);
                            return true;
                        }
                    }
                } else if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0 &&
                           s.varIndex < (int)em_.pf->variables.size()) {
                    const VarStmt& vs = em_.pf->variables[(size_t)s.varIndex];
                    const auto dk = dstOfVar(vs, em_.fileId);
                    if (dk.first && !dk.second.empty()) {
                        dstKey = em_.stripCopySuffix(dk.second);
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                            ov = {1, 0, vs.textValue + "\n"};
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            ov = {2, 0, vs.intText + "\n"};
                        else if (vs.valueKind == VarValueKind::Expr)
                            ov = rhsOv(vs.exprIndex);
                        return true;
                    }
                }
                return false;
            };
            // 顶层 VarStmt 赋值事件 -> (目标键, overlay 值) 解析（同口径）
            const auto parseMidVar = [&](int vi, std::string& dstKey, FusionOv& ov) -> bool {
                ov = FusionOv{};
                dstKey.clear();
                if (vi < 0 || vi >= (int)em_.pf->variables.size()) return false;
                const VarStmt& vs = em_.pf->variables[(size_t)vi];
                const auto dk = dstOfVar(vs, em_.fileId);
                if (!dk.first || dk.second.empty()) return false;
                dstKey = em_.stripCopySuffix(dk.second);
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                    ov = {1, 0, vs.textValue + "\n"};
                else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                    ov = {2, 0, vs.intText + "\n"};
                else if (vs.valueKind == VarValueKind::Expr)
                    ov = rhsOv(vs.exprIndex);
                return true;
            };
            const auto parseStepMid = [&](const FusionAct& act, std::string& dstKey, FusionOv& ov) -> bool {
                if (act.type == 2) return parseMidVar(act.idx, dstKey, ov);
                if (act.type == 1) return parseMidStmt(em_.pf->stmts[(size_t)act.idx], dstKey, ov);
                return false;
            };
            const auto applyOv = [&](const std::string& key, const FusionOv& ov) {
                if (ov.kind == 3) overlay.erase(key); else overlay[key] = ov;
            };
            const auto stmtStepOk = [&](int idx) -> bool {
                if (idx < 0 || idx >= (int)em_.pf->stmts.size()) return false;
                const Stmt& s = em_.pf->stmts[(size_t)idx];
                if (s.enclosingFunc != em_.curEnc || s.dead) return false;
                if (rp::modules::stmtSpanEnd(em_.pf->stmts, idx) != idx + 1) return false;
                if (idx < (int)em_.stmtDone.size() && em_.stmtDone[(size_t)idx]) return false;
                return true;
            };
            const auto varStepOk = [&](int vi) -> bool {
                if (vi < 0 || vi >= (int)em_.pf->variables.size()) return false;
                return em_.pf->variables[(size_t)vi].enclosingFunc == em_.curEnc;
            };
            // 预演：自 begin 向前回溯连续简单赋值步（上限 64），收集后正序应用累积 overlay 到 begin 处
            //（逆序应用会让更早的赋值覆盖较新的转发事实）
            {
                std::vector<std::pair<std::string, FusionOv>> prelude;
                for (int p = begin - 1, guard = 0; p >= 0 && guard < 64; --p, ++guard) {
                    FusionAct act;
                    if (!stepAt(p, act)) break;
                    if (act.type == 1 && !stmtStepOk(act.idx)) break;
                    if (act.type == 2 && !varStepOk(act.idx)) break;
                    std::string dk2; FusionOv ov2;
                    if (!parseStepMid(act, dk2, ov2)) break;
                    prelude.emplace_back(dk2, ov2);
                }
                for (auto it = prelude.rbegin(); it != prelude.rend(); ++it) applyOv(it->first, it->second);
            }
            long long worst = 8;  // 过冲余量与各送货下界同口径
            int texts = 0, ints = 0, accepted = 0;
            for (int p = begin;; ++p) {
                FusionAct act;
                if (!stepAt(p, act)) break;
                if (act.type == 9) break;
                if (act.type == 1 || act.type == 2) {
                    // 语句间简单赋值：overlay 更新后继续成段（发射期按原序原样发出）
                    if (act.type == 1 && !stmtStepOk(act.idx)) break;
                    if (act.type == 2 && !varStepOk(act.idx)) break;
                    std::string dstKey; FusionOv ov;
                    if (!parseStepMid(act, dstKey, ov)) break;
                    applyOv(dstKey, ov);
                    continue;
                }
                if (act.type != 0 || !stmtStepOk(act.idx)) break;
                const Stmt& s = em_.pf->stmts[(size_t)act.idx];
                if (s.expr < 0 || s.expr >= (int)em_.pf->exprs.size()) break;
                const Expr& pe = em_.pf->exprs[(size_t)s.expr];
                long long add = 0;
                bool isText = false;
                if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::String &&
                    em_.singleTypeOf(s.expr) == "string") {
                    isText = true;
                    add = (long long)pe.textValue.size() + 1;
                } else if (pe.kind == ExprKind::Name) {
                    TVal ovp;
                    if (em_.inlineParamOf(pe, ovp)) break;
                    const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                    if (ptr.empty() || ptr[0] != '@') break;
                    const std::string key = em_.stripCopySuffix(ptr.substr(1));
                    const auto oit = overlay.find(key);
                    if (oit != overlay.end()) {
                        const FusionOv& ov = oit->second;
                        if (ov.kind == 3) break;
                        if (ov.kind == 0) {
                            if (parseTypeName(em_.singleTypeOf(s.expr)).kind != TKind::Int) break;
                            add = tierDigitsOfBound(ov.bound) + 1;
                        } else if (ov.kind == 1) {
                            if (em_.singleTypeOf(s.expr) != "string") break;
                            isText = true;
                            add = (long long)ov.bytes.size();
                        } else {  // kind==2：转发整数字面量，打印字节即字面量文本+换行
                            if (parseTypeName(em_.singleTypeOf(s.expr)).kind != TKind::Int) break;
                            isText = true;
                            add = (long long)ov.bytes.size();
                        }
                    } else {
                        const auto fit = em_.ssaForwardBySym.find(key);
                        if (fit == em_.ssaForwardBySym.end()) break;
                        const TVal& fv = fit->second;
                        if (parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int &&
                            (fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() &&
                            fv.modBound >= 1 && fv.modBound <= 100000000) {
                            add = tierDigitsOfBound(fv.modBound) + 1;
                        } else if (em_.singleTypeOf(s.expr) == "string" && fv.ty == "%rp.Str" &&
                                   fv.litTextKnown && fv.lenVal == std::to_string(fv.litText.size())) {
                            isText = true;
                            add = (long long)fv.litText.size() + 1;
                        } else break;
                    }
                } else if (pe.kind == ExprKind::Call && !pe.parts.empty() && pe.parts.back() == "random" &&
                           pe.args.size() == 1 && pe.args[0] >= 0 && pe.args[0] < (int)em_.pf->exprs.size() &&
                           parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                    const Expr& ae = em_.pf->exprs[(size_t)pe.args[0]];
                    long long bv = 0;
                    if (ae.kind != ExprKind::Literal || ae.basicKind != BasicKind::Int ||
                        !em_.constIntOf(pe.args[0], bv) || bv < 1 || bv > 100000000) break;
                    add = tierDigitsOfBound(bv) + 1;
                } else break;
                worst += add;
                if (worst > 65536) break;
                if (isText) ++texts; else ++ints;
                accepted = p - begin + 1;
            }
            if (texts < 1 || ints < 1 || accepted < 2) return 0;
            if (em_.outPosStatic && em_.outPosStaticVal + worst > 65536) return 0;  // 静态光标超容段走合并器分段落位
            return accepted;
        }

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
            long long stackCapVal = 0;  // 栈缓冲容量（slackAfter 按最坏块尾偏移算，须含 i128 过冲余量）
            const long long entryStaticVal = em_.outPosStatic ? em_.outPosStaticVal : -1;
            if (em_.outPosStatic) {
                // 栈缓冲复核（候选上限由顶层钩子覆盖证明给出，见 Codegen.cpp）：入口逻辑游标 0、无待落位文本、
                // 最坏总长不超上限且本段在顶层入口函数——小缓冲 alloca 落位（finishScr 提升入口块），收尾整段直写
                if (em_.outStackCap > 0 && entryStaticVal == 0 && em_.curEnc < 0 && em_.outPending.empty() && em_.outPendingUnknown.empty()) {
                    long long worstLen = 0;
                    for (const auto& it : items)
                        worstLen += it.isText ? (long long)it.bytes.size() : (it.worstDigits + 1);
                    if (worstLen <= em_.outStackCap) {
                        long long cap = (worstLen + 4 + 15) / 16 * 16;  // 最坏总长后至少留 4B 余量再上取 16；具体过冲仍由 slackAfter 与融合 totW 按本 cap 复核，不足即窄写/不融合
                        if (cap < 16) cap = 16;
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
                    em_.line(one0 + " = add nsw i64 " + it.lenNum + ", 1");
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
                    // i128 过冲余量证明（slackAfter）：栈模式基址 0、静态模式基址 entryStaticVal 编译期已知，
                    // 故块尾最坏偏移 = 基址 +worstSoFar+本块长，余量 = 容量 - 之；非静态模式游标运行期未知，余量 0
                    long long slackAfter = 0;
                    if (useStack) slackAfter = stackCapVal - (worstSoFar + (long long)it.bytes.size());
                    else if (entryStaticVal >= 0) slackAfter = 65536 - entryStaticVal - (worstSoFar + (long long)it.bytes.size());
                    if (slackAfter < 0) slackAfter = 0;
                    OutEmitter(em_).emitOutImmStores(it.bytes, pos, bufPtr, bufTy, slackAfter);
                    pos = addPos(pos, std::to_string(it.bytes.size()));
                    worstSoFar += (long long)it.bytes.size();
                } else {
                    // 换行+后随文本融合：本项换行与下一文本项拼成后缀常量，左移 len*8 后与数字包 OR，
                    // 一次拆宽存储（i64+i32/i64）同时落数字/换行/后随文本，消掉单独的 store i8 10 与文本段存储。
                    // 准入：数字与后缀同入 16B 组合（worstDigits+1+S<=16；worstDigits<8 时拆 i64 双路移位，
                    // =8 时移位可达 64，以单 select 把低路贡献清零）、存储总宽（W+S 上取的存储档）在
                    // 已证明容量内（worstSoFar+totW<=cap，口径同 slackAfter）；基址未知（动态模式）不合；
                    // 两位档（storeTy i16）不合：其数字包高位字节在长度不足时是数字字符（个位/零）而非零位，
                    // 与后缀相或会污染字节（掩码清零的代价高于收益），走原数字+单独换行存储。
                    bool mergedNl = false;
                    if (ii + 1 < items.size() && items[ii + 1].isText) {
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
                    if (!mergedNl) {
                        // 尾换行前向融合：无后随文本合并时，把本项换行左移 len*8 并入数字 word，
                        // 与数字一次定宽存储（i64 档同宽不增落点，i32 档仅 worstDigits<4 时换行仍在 i32 内）。
                        // 准入：基址已知（栈/静态）且 physical 宽度在已证明容量内；数字 word 在入选档位
                        // 高位字节为零（零填充打包/右移补零），相或不污染。八位数档/两位档不入，走单独换行。
                        bool tailNl = false;
                        const long long capTail = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        const long long tailW = (it.storeTy == "i64" && it.worstDigits < 8) ? 8
                                                : (it.storeTy == "i32" && it.worstDigits < 4) ? 4 : 0;
                        if (capTail > 0 && tailW > 0 && worstSoFar + tailW <= capTail) {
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
                            const std::string one = em_.fresh();
                            em_.line(one + " = add nsw i64 " + it.lenNum + ", 1");
                            pos = addPos(pos, one);
                            worstSoFar += it.worstDigits + 1;
                            tailNl = true;
                        }
                        if (!tailNl) {
                            const std::string tw = (it.storeTy == "i64") ? it.word : em_.fresh();
                            if (tw != it.word) em_.line(tw + " = trunc i64 " + it.word + " to " + it.storeTy);
                            em_.line("store " + it.storeTy + " " + tw + ", ptr " + gepAtF(pos) + ", align 1");
                            const std::string one = em_.fresh();
                            em_.line(one + " = add nsw i64 " + it.lenNum + ", 1");
                            em_.line("store i8 10, ptr " + gepAtF(addPos(pos, it.lenNum)));
                            pos = addPos(pos, one);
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


        FusionMirror PrintEmitter::fusionMirrorRhs(const FusionMirrorMap& mirror, int ei) {
            FusionMirror bad;
            if (ei < 0 || ei >= (int)em_.pf->exprs.size()) return bad;
            const Expr& re = em_.pf->exprs[(size_t)ei];
            if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return {1, re.textValue + "\n"};
            if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) return {2, re.intText + "\n"};
            if (re.kind == ExprKind::Name) {
                const std::string p2 = ValueEmitter(em_).addrOfName(re);
                if (!p2.empty() && p2[0] == '@') {
                    const auto it = mirror.find(em_.stripCopySuffix(p2.substr(1)));
                    if (it != mirror.end()) return it->second;
                }
            }
            return bad;
        }

        void PrintEmitter::fusionMirrorApplyStmt(FusionMirrorMap& mirror, const Stmt& ms) {
            std::string dstKey;
            FusionMirror mv;
            bool understood = false;
            if (ms.kind == StmtKind::ExprStmt && ms.expr >= 0 && ms.expr < (int)em_.pf->exprs.size()) {
                const Expr& ae = em_.pf->exprs[(size_t)ms.expr];
                if (ae.kind == ExprKind::Assign && ae.a >= 0 && ae.b >= 0 &&
                    ae.a < (int)em_.pf->exprs.size() && em_.pf->exprs[(size_t)ae.a].kind == ExprKind::Name) {
                    const std::string tp = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)ae.a]);
                    if (!tp.empty() && tp[0] == '@') {
                        dstKey = em_.stripCopySuffix(tp.substr(1));
                        mv = fusionMirrorRhs(mirror, ae.b);
                        understood = true;
                    }
                }
            } else if (ms.kind == StmtKind::VarDeclStmt && ms.varIndex >= 0 &&
                       ms.varIndex < (int)em_.pf->variables.size()) {
                const VarStmt& vs = em_.pf->variables[(size_t)ms.varIndex];
                const auto dk = dstOfVar(vs, em_.fileId);
                if (dk.first && !dk.second.empty()) {
                    dstKey = em_.stripCopySuffix(dk.second);
                    if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                        mv = {1, vs.textValue + "\n"};
                    else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                        mv = {2, vs.intText + "\n"};
                    else if (vs.valueKind == VarValueKind::Expr)
                        mv = fusionMirrorRhs(mirror, vs.exprIndex);
                    understood = true;
                }
            }
            if (understood) if (mv.kind == 3) mirror.erase(dstKey); else mirror[dstKey] = mv;
        }

        void PrintEmitter::fusionMirrorApplyVar(FusionMirrorMap& mirror, int vi) {
            if (vi < 0 || vi >= (int)em_.pf->variables.size()) return;
            const VarStmt& vs = em_.pf->variables[(size_t)vi];
            const auto dk = dstOfVar(vs, em_.fileId);
            if (!dk.first || dk.second.empty()) return;
            const std::string dstKey = em_.stripCopySuffix(dk.second);
            FusionMirror mv;
            if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                mv = {1, vs.textValue + "\n"};
            else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                mv = {2, vs.intText + "\n"};
            else if (vs.valueKind == VarValueKind::Expr)
                mv = fusionMirrorRhs(mirror, vs.exprIndex);
            if (mv.kind == 3) mirror.erase(dstKey); else mirror[dstKey] = mv;
        }

        void PrintEmitter::classifyFusionItem(const Stmt& s, const FusionMirrorMap& mirror, FusionItem& it) {
            // payload 分类与 printFusionRunSteps 的 overlay 同口径：转发登记/发射期镜像/字面量直调三处，
            // 均不合即崩溃桩（禁静默降级）。
            const Expr& pe = em_.pf->exprs[(size_t)s.expr];
            if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::String) {
                it.isText = true;
                it.bytes = pe.textValue + "\n";
            } else if (pe.kind == ExprKind::Name) {
                const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                const std::string key = em_.stripCopySuffix(ptr.substr(1));
                bool classified = false;
                const auto fit = em_.ssaForwardBySym.find(key);
                if (fit != em_.ssaForwardBySym.end()) {
                    const TVal& fv = fit->second;
                    if ((fv.ty == "i32" || fv.ty == "i64") && fv.modBound >= 1 && fv.modBound <= 100000000 &&
                        parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                        computeSmallDecimal(fv.v, fv.ty, fv.modBound, it.word, it.lenNum, it.storeTy);
                    it.worstDigits = exactDigitsOfBound(fv.modBound);
                        classified = true;
                    } else if (fv.litTextKnown && fv.lenVal == std::to_string(fv.litText.size())) {
                        it.isText = true;
                        it.bytes = fv.litText + "\n";
                        classified = true;
                    } else if ((fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() && fv.v[0] != '%') {
                        it.isText = true;
                        it.bytes = fv.v + "\n";  // 转发整数字面量（立即数文本直打）
                        classified = true;
                    }
                }
                if (!classified) {
                    const auto mit = mirror.find(key);
                    if (mit != mirror.end()) {
                        it.isText = true;
                        it.bytes = mit->second.bytes;
                        classified = true;
                    }
                }
                if (!classified) em_.dynGone<void>("slowpath-printfusion-classify");  // 分类与发射状态不符：崩溃桩禁静默降级
            } else {  // random 字面量界直调：求值取界事实（与 emitPrintSingleInt 表达式路同口径）
                TVal tv = ValueEmitter(em_).emitValueT(s.expr);
                computeSmallDecimal(tv.v, tv.ty, tv.modBound, it.word, it.lenNum, it.storeTy);
                it.worstDigits = exactDigitsOfBound(tv.modBound);
            }
        }


    }  // namespace detail
}  // namespace rp::cli
