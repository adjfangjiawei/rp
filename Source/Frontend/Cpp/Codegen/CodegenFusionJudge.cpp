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

// PrintEmitter 方法定义：连续 print 融合运行判定与镜像分类（类声明在 PrintEmitter.h；自 CodegenPrintFusion.cpp 拆出）。


namespace rp::cli {
    namespace detail {

        int PrintEmitter::printFusionRunSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin) {
            // 连续 print 融合准入（步骤序列抽象：stepAt(p, act) 取序列第 p 步，语句序与顶层事件序共用本判定）：
            // 自 begin 起的步骤串中，print payload 全为小整数直打（名转发 modBound / random 字面量界 / 有符号窄界 absBound 与区间 overlay）或静态文本
            //（字面量串 / 转发字面量串（已知文本直发同口径）/ 转发整数字面量），payload 之间的简单赋值
            //（ExprStmt 赋值 / VarDeclStmt / 顶层 VarStmt 事件）只更新 overlay 转发态后继续成段（发射期按原序
            // 原样发出，见 emitPrintFusionSteps）；至少各含一个小整数段与一个文本段、最坏总长（含 +8 过冲余量）
            // <=65536，且静态光标段逻辑游标+最坏总长不越界——返回接受步数（止于最后一个接受的 print 步）。
            // 名转发在进入本函数前尚未登记的情形（如 a=random(100) 未发射），自 begin 向前回溯连续简单赋值步
            // 预演 overlay 至 begin 处再正式判定；回溯途中遇任何非简单前步即止。
            if (begin < 0) return 0;
            KindsEmitter(em_).computeKinds();
            struct FusionOv { int kind = 3; long long bound = 0; std::string bytes; long long lo = 0; long long exp2 = 0; };  // 0=小整数界 1=字符串文本 2=整数字面量文本 3=未知 4=有符号小整数界（bound=absBound）5=动态bool 6=缩放浮点（bound=源区间上界+1，exp2 缩放指数）；8=通用动态浮点（fmt_f64 最坏 24B，bound 不用）；lo=kind0 区间下界（双寄存器精确位数档）/kind6 源区间下界
            std::unordered_map<std::string, FusionOv> overlay;
            // 区间求值（有符号窄界 overlay 用）：整数字面量/random 界/overlay 名/加减乘/取负，界域 |v|<=100000000；
            // 任一环节越界或不可解即未知（保守拒绝，与 rhsOv 既有准入叠加、不放松）
            const std::function<bool(int, int, long long&, long long&)> evalIv =
                [&](int ei, int depth, long long& lo, long long& hi) -> bool {
                if (ei < 0 || ei >= (int)em_.pf->exprs.size() || depth > 32) return false;
                const Expr& e = em_.pf->exprs[(size_t)ei];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Int) {
                    long long v = 0;
                    if (!em_.constIntOf(ei, v)) return false;
                    lo = hi = v;
                    return true;
                }
                if (e.kind == ExprKind::Call && !e.parts.empty() && e.parts.back() == "random" &&
                    e.args.size() == 1 && e.args[0] >= 0 && e.args[0] < (int)em_.pf->exprs.size()) {
                    long long bv = 0;
                    if (!em_.constIntOf(e.args[0], bv) || bv < 1 || bv > 10000000000000000LL) return false;
                    lo = 0; hi = bv - 1;
                    return true;
                }
                if (e.kind == ExprKind::Name) {
                    const std::string p2 = ValueEmitter(em_).addrOfName(e);
                    if (!p2.empty() && p2[0] == '@') {
                        const auto it = overlay.find(em_.stripCopySuffix(p2.substr(1)));
                        if (it != overlay.end()) {
                            const FusionOv& ov = it->second;
                            if (ov.kind == 0) { lo = ov.lo; hi = ov.bound - 1; return hi >= ov.lo; }
                            if (ov.kind == 4) { lo = -ov.bound; hi = ov.bound; return ov.bound >= 1; }
                        }
                    }
                    return false;
                }
                if (e.kind == ExprKind::Unary && e.op == (uint8_t)UnOp::Neg) {
                    long long alo = 0, ahi = 0;
                    if (!evalIv(e.a, depth + 1, alo, ahi)) return false;
                    lo = -ahi; hi = -alo;
                    return true;
                }
                if (e.kind == ExprKind::Binary && (e.op == (uint8_t)BinOp::Add || e.op == (uint8_t)BinOp::Sub || e.op == (uint8_t)BinOp::Mul)) {
                    long long alo = 0, ahi = 0, blo = 0, bhi = 0;
                    if (!evalIv(e.a, depth + 1, alo, ahi) || !evalIv(e.b, depth + 1, blo, bhi)) return false;
                    const BinOp bop = (BinOp)e.op;
                    __int128 rlo = 0, rhi = 0;
                    if (bop == BinOp::Add) { rlo = (__int128)alo + blo; rhi = (__int128)ahi + bhi; }
                    else if (bop == BinOp::Sub) { rlo = (__int128)alo - bhi; rhi = (__int128)ahi - blo; }
                    else {
                        const __int128 ps[4] = {(__int128)alo * blo, (__int128)alo * bhi, (__int128)ahi * blo, (__int128)ahi * bhi};
                        rlo = rhi = ps[0];
                        for (const __int128 pv : ps) { if (pv < rlo) rlo = pv; if (pv > rhi) rhi = pv; }
                    }
                    if (rlo < -10000000000000000LL || rhi > 10000000000000000LL) return false;
                    lo = (long long)rlo; hi = (long long)rhi;
                    return true;
                }
                return false;
            };
            const std::function<bool(int, int, long long&, long long&, long long&)> evalScaled =
                [&](int ei, int depth, long long& lo, long long& hi, long long& exp2) -> bool {
                // 缩放浮点语法求值（与 TVal fint 事实传播同口径）：float-64(整数表达式) 建档、乘除 2 的幂字面量移指。
                if (ei < 0 || ei >= (int)em_.pf->exprs.size() || depth > 32) return false;
                const Expr& e = em_.pf->exprs[(size_t)ei];
                if (e.kind == ExprKind::Call && !e.parts.empty() && e.parts.back() == "float-64" && e.args.size() == 1 &&
                    e.args[0] >= 0 && e.args[0] < (int)em_.pf->exprs.size()) {
                    if (!evalIv(e.args[0], depth + 1, lo, hi)) return false;
                    exp2 = 0;
                    return true;
                }
                if (e.kind == ExprKind::Name) {
                    const std::string p2 = ValueEmitter(em_).addrOfName(e);
                    if (!p2.empty() && p2[0] == '@') {
                        const auto it = overlay.find(em_.stripCopySuffix(p2.substr(1)));
                        if (it != overlay.end() && it->second.kind == 6) {
                            lo = it->second.lo; hi = it->second.bound - 1; exp2 = it->second.exp2;
                            return true;
                        }
                    }
                    return false;
                }
                if (e.kind == ExprKind::Binary && ((BinOp)e.op == BinOp::Mul || (BinOp)e.op == BinOp::DivReal)) {
                    const auto pow2Lit = [&](int xi, long long& pe) -> bool {
                        if (xi < 0 || xi >= (int)em_.pf->exprs.size()) return false;
                        const Expr& xe = em_.pf->exprs[(size_t)xi];
                        if (xe.kind != ExprKind::Literal || xe.basicKind != BasicKind::Float) return false;
                        const double dv = xe.floatValue;
                        if (!std::isfinite(dv) || dv <= 0) return false;
                        int fe = 0;
                        if (std::frexp(dv, &fe) != 0.5) return false;
                        pe = fe - 1;
                        return pe >= -30 && pe <= 30;
                    };
                    long long pe = 0;
                    if ((BinOp)e.op == BinOp::Mul) {
                        if (evalScaled(e.a, depth + 1, lo, hi, exp2) && pow2Lit(e.b, pe)) { exp2 += pe; return true; }
                        if (evalScaled(e.b, depth + 1, lo, hi, exp2) && pow2Lit(e.a, pe)) { exp2 += pe; return true; }
                        return false;
                    }
                    if (evalScaled(e.a, depth + 1, lo, hi, exp2) && pow2Lit(e.b, pe)) { exp2 -= pe; return true; }
                    return false;
                }
                return false;
            };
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
                if (em_.singleTypeOf(ei) == "bool") return {5, 0, ""};  // 动态 bool 转发（长度封顶 6B）
                {   // 双寄存器精确位数档（9~16 位、lo 与 hi 同位数）：kind0（bound=hi+1，lo 记下界）
                    long long lo = 0, hi = 0;
                    if (evalIv(ei, 0, lo, hi) && lo >= 0 && hi >= 100000000 && hi < 10000000000000000LL &&
                        exactDigitsOfValue(lo) == exactDigitsOfValue(hi))
                        return {0, hi + 1, "", lo};
                }
                {   // 有符号窄界区间（random±常量等复合表达式）：非负归既有 kind0、跨零归 kind4（bound=absBound）
                    long long lo = 0, hi = 0;
                    if (evalIv(ei, 0, lo, hi) && lo >= -99999999 && hi <= 99999999) {
                        if (lo >= 0) return {0, hi + 1, ""};
                        const long long ab = (-lo > hi) ? -lo : hi;
                        if (ab >= 1) return {4, ab, ""};
                    }
                }
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Float) {
                    // 浮点字面量文本（formatDoubleDisplay 编译期显示口径，与 print-typed 立即数支同）
                    return {7, 0, formatDoubleDisplay(re.floatValue) + "\n"};
                }
                {   // 缩放浮点（kind6：bound=源区间上界+1，lo=源区间下界，exp2 缩放指数）
                    long long slo = 0, shi = 0, sexp = 0;
                    if (em_.singleTypeOf(ei) == "float-64" && evalScaled(ei, 0, slo, shi, sexp) &&
                        fintFactUsable(slo, shi, sexp) && fintQBound(shi, sexp) <= 100000000)
                        return {6, shi + 1, "", slo, sexp};
                }
                if (em_.singleTypeOf(ei) == "float-64") return {8, 0, ""};  // 通用动态浮点: 任意 float-64 表达式按 fmt_f64 最坏长 24B 登记预算(容量证明见判定主循环)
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
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Float)
                            ov = {7, 0, formatDoubleDisplay(vs.floatValue) + "\n"};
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
                else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Float)
                    ov = {7, 0, formatDoubleDisplay(vs.floatValue) + "\n"};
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
                } else if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::Float &&
                           em_.singleTypeOf(s.expr) == "float-64") {
                    isText = true;
                    add = (long long)formatDoubleDisplay(pe.floatValue).size() + 1;  // 浮点字面量文本（与 print-typed 立即数支同口径）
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
                            add = (ov.bound > 100000000 ? exactDigitsOfBound(ov.bound) : tierDigitsOfBound(ov.bound)) + 1;
                        } else if (ov.kind == 5) {
                            if (em_.singleTypeOf(s.expr) != "bool") break;
                            add = 6;  // 动态 bool：select 打包整行（最长 "false\n"）
                        } else if (ov.kind == 4) {
                            if (parseTypeName(em_.singleTypeOf(s.expr)).kind != TKind::Int) break;
                            add = tierDigitsOfBound(ov.bound + 1) + 2;  // 绝对值位数档 + 负号 + 换行
                        } else if (ov.kind == 1) {
                            if (em_.singleTypeOf(s.expr) != "string") break;
                            isText = true;
                            add = (long long)ov.bytes.size();
                        } else if (ov.kind == 7) {
                            if (em_.singleTypeOf(s.expr) != "float-64") break;
                            isText = true;
                            add = (long long)ov.bytes.size();  // 浮点字面量文本（字节已含尾换行）
                        } else if (ov.kind == 6) {
                            if (em_.singleTypeOf(s.expr) != "float-64") break;
                            add = tierDigitsOfBound(fintQBound(ov.bound - 1, ov.exp2)) + fintSufMax(ov.exp2);  // 缩放浮点：整数部位数档+小数后缀（见分类同口径）
                        } else if (ov.kind == 8) {
                            if (em_.singleTypeOf(s.expr) != "float-64") break;
                            add = 25;  // 通用动态浮点: fmt_f64 最坏 24B + 换行(栈降级/静态光标总长证明按此计)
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
                        } else if (parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int &&
                            (fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() &&
                            fv.ivKnown && fv.ivLo >= 0 && fv.modBound > 100000000 && fv.modBound <= 10000000000000000LL &&
                            exactDigitsOfValue(fv.ivLo) == exactDigitsOfBound(fv.modBound)) {
                            add = exactDigitsOfBound(fv.modBound) + 1;  // 双寄存器精确位数档
                        } else if (em_.singleTypeOf(s.expr) == "bool" && fv.ty == "i1" &&
                                   !fv.v.empty() && fv.v[0] == '%') {
                            add = 6;  // 动态 bool：select 打包整行（最长 "false\n"）
                        } else if (parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int &&
                                   (fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() && fv.v[0] == '%' &&
                                   fv.absBound >= 1 && fv.absBound <= 99999999) {
                            add = tierDigitsOfBound(fv.absBound + 1) + 2;  // 有符号窄界：绝对值位数档 + 负号 + 换行
                        } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" &&
                                   !fv.v.empty() && fv.v[0] != '%') {
                            isText = true;
                            add = (long long)formatDoubleDisplay(std::strtod(fv.v.c_str(), nullptr)).size() + 1;  // 转发浮点字面量（%.17g 往返精确）
                        } else if (em_.singleTypeOf(s.expr) == "string" && fv.ty == "%rp.Str" &&
                                   fv.litTextKnown && fv.lenVal == std::to_string(fv.litText.size())) {
                            isText = true;
                            add = (long long)fv.litText.size() + 1;
                        } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" && fv.fintKnown &&
                                   fintFactUsable(fv.fintLo, fv.fintHi, fv.fintExp2) &&
                                   fintQBound(fv.fintHi, fv.fintExp2) <= 100000000) {
                            add = tierDigitsOfBound(fintQBound(fv.fintHi, fv.fintExp2)) + fintSufMax(fv.fintExp2);  // 缩放浮点转发
                        } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" &&
                                   !fv.v.empty() && fv.v[0] == '%') {
                            add = 25;  // 通用动态浮点转发: fmt_f64 最坏 24B + 换行(与 overlay kind8 同口径)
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
                } else if (pe.kind == ExprKind::Call && pe.parts.size() == 1 && pe.parts[0] == "type" &&
                           pe.args.size() == 1 && pe.args[0] >= 0 && pe.args[0] < (int)em_.pf->exprs.size()) {
                    // type(纯读点) 静态类型名折叠为文本项（与 emitBuiltinTypeT 同口径；实参限名/字面量无副作用形态，其余不合保原路）
                    const Expr& tae = em_.pf->exprs[(size_t)pe.args[0]];
                    std::string tn;
                    if (tae.kind == ExprKind::Name && tae.bindModule) tn = "module";
                    else if (tae.typeSet.size() == 1 && (tae.kind == ExprKind::Name || tae.kind == ExprKind::Literal)) tn = tae.typeSet[0];
                    if (tn.empty()) break;
                    isText = true;
                    add = (long long)tn.size() + 1;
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

        FusionMirror PrintEmitter::fusionMirrorRhs(const FusionMirrorMap& mirror, int ei) {
            FusionMirror bad;
            if (ei < 0 || ei >= (int)em_.pf->exprs.size()) return bad;
            const Expr& re = em_.pf->exprs[(size_t)ei];
            if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return {1, re.textValue + "\n"};
            if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) return {2, re.intText + "\n"};
            if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Float) return {7, formatDoubleDisplay(re.floatValue) + "\n"};  // 浮点字面量文本镜像
            if (em_.singleTypeOf(ei) == "bool") return {5, ""};  // 动态 bool 镜像（分类期按值 select 打包）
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
                    else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Float)
                        mv = {7, formatDoubleDisplay(vs.floatValue) + "\n"};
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
            else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Float)
                mv = {7, formatDoubleDisplay(vs.floatValue) + "\n"};
            else if (vs.valueKind == VarValueKind::Expr)
                mv = fusionMirrorRhs(mirror, vs.exprIndex);
            if (mv.kind == 3) mirror.erase(dstKey); else mirror[dstKey] = mv;
        }

        void PrintEmitter::classifyFusionItem(const Stmt& s, const FusionMirrorMap& mirror, FusionItem& it) {
            // payload 分类与 printFusionRunSteps 的 overlay 同口径：转发登记/发射期镜像/字面量直调三处，
            // 均不合即崩溃桩（禁静默降级）。
            const Expr& pe = em_.pf->exprs[(size_t)s.expr];
            const auto makeBoolItem = [&](const std::string& cond) {
                it.word = em_.fresh();
                em_.line(it.word + " = select i1 " + cond + ", i64 44651868788, i64 11430844457318");  // true/false packed with newline (little-endian)
                it.lenNum = em_.fresh();
                em_.line(it.lenNum + " = select i1 " + cond + ", i64 5, i64 6");
                it.storeTy = "i64";
                it.worstDigits = 5;
                it.isBool = true;
            };
            if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::String) {
                it.isText = true;
                it.bytes = pe.textValue + "\n";
            } else if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::Float) {
                it.isText = true;
                it.bytes = formatDoubleDisplay(pe.floatValue) + "\n";  // 浮点字面量文本（与判定同口径）
            } else if (pe.kind == ExprKind::Name) {
                const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                const std::string key = em_.stripCopySuffix(ptr.substr(1));
                bool classified = false;
                const auto fit = em_.ssaForwardBySym.find(key);
                if (fit != em_.ssaForwardBySym.end()) {
                    const TVal& fv = fit->second;
                    if ((fv.ty == "i32" || fv.ty == "i64") && fv.modBound >= 1 && fv.modBound <= 100000000 &&
                        parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                        computeSmallDecimal(fv.v, fv.ty, fv.modBound, it.word, it.lenNum, it.storeTy, true);  // cleanTwo：融合洁净包（尾换行扩宽并入）
                    it.worstDigits = exactDigitsOfBound(fv.modBound);
                        classified = true;
                    } else if ((fv.ty == "i32" || fv.ty == "i64") && fv.ivKnown && fv.ivLo >= 0 &&
                               fv.modBound > 100000000 && fv.modBound <= 10000000000000000LL &&
                               exactDigitsOfValue(fv.ivLo) == exactDigitsOfBound(fv.modBound) &&
                               parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                        computeSmallDecimalDual(fv.v, fv.ty, fv.modBound, fv.ivLo, it.word, it.word2, it.lenNum, it.storeTy);
                        it.worstDigits = exactDigitsOfBound(fv.modBound);
                        classified = true;
                    } else if ((fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() && fv.v[0] == '%' &&
                               fv.absBound >= 1 && fv.absBound <= 99999999 &&
                               parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                        // 有符号窄界：绝对值拆位（computeSmallDecimal 同口径）+ 负号覆盖位（送货期按 signVal 偏移）
                        std::string ivv = fv.v;
                        if (fv.ty == "i32") { ivv = em_.fresh(); em_.line(ivv + " = zext i32 " + fv.v + " to i64"); }
                        const std::string nv0 = em_.fresh(), isn = em_.fresh(), av0 = em_.fresh(), sgn = em_.fresh();
                        em_.line(nv0 + " = sub nsw i64 0, " + ivv);
                        em_.line(isn + " = icmp slt i64 " + ivv + ", 0");
                        em_.line(av0 + " = select i1 " + isn + ", i64 " + nv0 + ", i64 " + ivv);
                        em_.line(sgn + " = zext i1 " + isn + " to i64");
                        computeSmallDecimal(av0, "i64", fv.absBound + 1, it.word, it.lenNum, it.storeTy, true);
                        it.worstDigits = exactDigitsOfBound(fv.absBound + 1);
                        it.isSigned = true;
                        it.signVal = sgn;
                        classified = true;
                    } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" && fv.fintKnown &&
                               fintFactUsable(fv.fintLo, fv.fintHi, fv.fintExp2) &&
                               fintQBound(fv.fintHi, fv.fintExp2) <= 100000000) {
                        computeScaledFloatPayload(fv.fintSrc, fv.fintSrcTy, fv.fintLo, fv.fintHi, fv.fintExp2,
                                                  it.word, it.word2, it.lenNum, it.storeTy, it.sufWord, it.sufLen);
                        it.isScaledFloat = true;
                        it.sufMax = fintSufMax(fv.fintExp2);
                        it.worstDigits = tierDigitsOfBound(fintQBound(fv.fintHi, fv.fintExp2)) + it.sufMax - 1;
                        classified = true;
                    } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" &&
                               !fv.v.empty() && fv.v[0] == '%') {
                        it.isDynFloat = true;
                        it.floatVal = fv.v;
                        it.worstDigits = 24;  // fmt_f64 最坏长 24B(%.17g 至多 24B; 补 .0 仅整数形至多 20B); 换行由容量/送货公式 +1
                        classified = true;
                    } else if (em_.singleTypeOf(s.expr) == "bool") {
                        // 动态 bool（转发 i1 优先、其余取格载荷值）：整行打包立即数 select（同独立路口径）
                        TVal bv = fit->second;
                        if (!(bv.ty == "i1" && !bv.v.empty() && bv.v[0] == '%'))
                            bv = ValueEmitter(em_).emitValueT(s.expr);
                        if (bv.ty == "i1" && !bv.v.empty()) { makeBoolItem(bv.v); classified = true; }
                    } else if (em_.singleTypeOf(s.expr) == "float-64" && fv.ty == "double" &&
                               !fv.v.empty() && fv.v[0] != '%') {
                        it.isText = true;
                        it.bytes = formatDoubleDisplay(std::strtod(fv.v.c_str(), nullptr)) + "\n";  // 转发浮点字面量（与判定同口径）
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
                        if (mit->second.kind == 5) {
                            TVal bv = ValueEmitter(em_).emitValueT(s.expr);
                            if (bv.ty == "i1" && !bv.v.empty()) { makeBoolItem(bv.v); classified = true; }
                        } else {
                            it.isText = true;
                            it.bytes = mit->second.bytes;
                            classified = true;
                        }
                    }
                }
                if (!classified) {  // 转发未登记时按值再查（与判定 overlay 同口径，仍不合走下方崩溃桩）
                    TVal tv = ValueEmitter(em_).emitValueT(s.expr);
                    if (em_.singleTypeOf(s.expr) == "float-64" && tv.ty == "double" &&
                        !tv.v.empty() && tv.v[0] != '%') {
                        it.isText = true;
                        it.bytes = formatDoubleDisplay(std::strtod(tv.v.c_str(), nullptr)) + "\n";  // 常量格浮点字面量值（%.17g 往返精确，与判定同口径）
                        classified = true;
                    } else if (em_.singleTypeOf(s.expr) == "float-64" && tv.ty == "double" && tv.fintKnown &&
                        fintFactUsable(tv.fintLo, tv.fintHi, tv.fintExp2) &&
                        fintQBound(tv.fintHi, tv.fintExp2) <= 100000000) {
                        computeScaledFloatPayload(tv.fintSrc, tv.fintSrcTy, tv.fintLo, tv.fintHi, tv.fintExp2,
                                                  it.word, it.word2, it.lenNum, it.storeTy, it.sufWord, it.sufLen);
                        it.isScaledFloat = true;
                        it.sufMax = fintSufMax(tv.fintExp2);
                        it.worstDigits = tierDigitsOfBound(fintQBound(tv.fintHi, tv.fintExp2)) + it.sufMax - 1;
                        classified = true;
                    } else if (em_.singleTypeOf(s.expr) == "float-64" && tv.ty == "double" &&
                               !tv.v.empty() && tv.v[0] == '%') {
                        it.isDynFloat = true;
                        it.floatVal = tv.v;
                        it.worstDigits = 24;  // 通用动态浮点(与转发支同口径)
                        classified = true;
                    }
                }
                if (!classified) em_.dynGone<void>("slowpath-printfusion-classify");  // 分类与发射状态不符：崩溃桩禁静默降级
            } else if (pe.kind == ExprKind::Call && pe.parts.size() == 1 && pe.parts[0] == "type" &&
                       pe.args.size() == 1 && pe.args[0] >= 0 && pe.args[0] < (int)em_.pf->exprs.size()) {
                // type(纯读点) 折叠为静态文本项（与判定同口径；与 emitBuiltinTypeT 同名同源）
                const Expr& tae = em_.pf->exprs[(size_t)pe.args[0]];
                std::string tn;
                if (tae.kind == ExprKind::Name && tae.bindModule) tn = "module";
                else if (tae.typeSet.size() == 1 && (tae.kind == ExprKind::Name || tae.kind == ExprKind::Literal)) tn = tae.typeSet[0];
                if (tn.empty()) em_.dynGone<void>("slowpath-printfusion-classify");
                it.isText = true;
                it.bytes = tn + "\n";
            } else {  // random 字面量界直调：求值取界事实（与 emitPrintSingleInt 表达式路同口径）
                TVal tv = ValueEmitter(em_).emitValueT(s.expr);
                if (tv.ivKnown && tv.ivLo >= 0 && tv.modBound > 100000000 && tv.modBound <= 10000000000000000LL &&
                    exactDigitsOfValue(tv.ivLo) == exactDigitsOfBound(tv.modBound)) {
                    computeSmallDecimalDual(tv.v, tv.ty, tv.modBound, tv.ivLo, it.word, it.word2, it.lenNum, it.storeTy);
                    it.worstDigits = exactDigitsOfBound(tv.modBound);
                } else {
                    computeSmallDecimal(tv.v, tv.ty, tv.modBound, it.word, it.lenNum, it.storeTy, true);
                    it.worstDigits = exactDigitsOfBound(tv.modBound);
                }
            }
        }


    }  // namespace detail
}  // namespace rp::cli
