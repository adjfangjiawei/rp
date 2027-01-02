#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        bool PrintEmitter::emitPrintRepeatLit(const Stmt& s) {
            // typed print(常量字符串 ↑ 整数字面量重复): 基文本编译期已知时，同一池指针
            // 连写 count+1 份直达输出（↑n 为原文 1 份 + 重复 n 次，共 n+1 份），随后标准换行；
            // 零堆/栈/静态、无运行时重复循环与中间拷贝（P11） 非 * 开头变量永远不能持有堆存储。
            if (s.expr >= 0) {
                const Expr& rpe = em_.pf->exprs[(size_t)s.expr];
                if (rpe.kind == ExprKind::ArrowSeg && rpe.arrowRun == "\xE2\x86\x91" &&
                    rpe.a >= 0 && rpe.b >= 0 && rpe.b < (int)em_.pf->exprs.size()) {
                    const Expr& rce = em_.pf->exprs[(size_t)rpe.b];
                    if (rce.kind == ExprKind::Literal && rce.basicKind == BasicKind::Int) {
                        long long cnt = -1;
                        try { cnt = std::stoll(rce.intText); } catch (...) { cnt = -1; }
                        std::string text;
                        const Expr& rbe = em_.pf->exprs[(size_t)rpe.a];
                        if (rbe.kind == ExprKind::Literal && rbe.basicKind == BasicKind::String) text = rbe.textValue;
                        else if (rbe.kind == ExprKind::Name) {
                            TVal ovr;
                            const std::string rptr = em_.inlineParamOf(rbe, ovr) ? std::string() : ValueEmitter(em_).addrOfName(rbe);
                            if (!rptr.empty() && rptr[0] == '@') {
                                KindsEmitter(em_).computeKinds();
                                const auto cit = em_.constCellBySym.find(em_.stripCopySuffix(rptr.substr(1)));
                                if (cit != em_.constCellBySym.end() && cit->second.bk == BasicKind::String) text = cit->second.text;
                            }
                        }
                        if (cnt >= 0 && cnt < 7 && !text.empty()) {  // 总份数>=8 走下方假变长拦截的分块倍增发射
                            const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, text, false);
                            const std::string gp = em_.fresh();
                            em_.line(gp + " = getelementptr inbounds [" + std::to_string(text.size()) +
                                 " x i8], ptr @" + sym + ", i64 0, i64 0");
                            for (long long ri = 0; ri <= cnt; ++ri)
                                OutEmitter(em_).emitOutBytes(gp, std::to_string(text.size()));  // 同一池指针寄存器直参 memcpy 入缓冲（短段直拷）
                            OutEmitter(em_).emitOutTextChunk("\n");
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintRep(const Stmt& s) {
            // 假变长重复打印（规范 A2）：表达式带前端溯源（repBase）时，基字节按总份数重复直打输出缓冲区，
            // 份数运行期时以快照/寄存器为界循环；箭头形同时落写回快照（次数在 ↑ 点求值一次）
            if (s.expr >= 0) {
                const Expr& pe9 = em_.pf->exprs[(size_t)s.expr];
                if (pe9.kind == ExprKind::ArrowSeg && pe9.arrowRun == "\xE2\x86\x91" && pe9.repBase >= 0 && pe9.a >= 0) {
                    const std::string basePtr = printRepDirectPtr(pe9.a, pe9.repBase);
                    if (basePtr.empty()) em_.dynGone<void>("rep-base-ptr");
                    std::string total;
                    if (pe9.b < 0) {
                        if (pe9.repRuntime) {
                            const std::string pk = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)pe9.a]);
                            const std::string pv = pk.empty() ? std::string("1") : ValueEmitter(em_).loadSnapVal(pk);
                            const std::string t2 = em_.fresh();
                            em_.line(t2 + " = mul nsw i64 " + pv + ", 2");
                            total = t2;
                        } else total = std::to_string(pe9.repFactor);
                    } else if (pe9.repRuntime) {
                        TVal ct = ValueEmitter(em_).emitValueT(pe9.b);
                        const std::string cv = ValueEmitter(em_).int64OfT(ct, pe9.b);
                        const std::string t1 = em_.fresh();
                        em_.line(t1 + " = add nsw i64 " + cv + ", 1");
                        const std::string t2 = em_.fresh();
                        em_.line(t2 + " = icmp slt i64 " + t1 + ", 0");
                        const std::string t3 = em_.fresh();
                        em_.line(t3 + " = select i1 " + t2 + ", i64 0, i64 " + t1);
                        total = t3;
                    } else total = std::to_string(pe9.repFactor);
                    const Expr& lb9 = em_.pf->exprs[(size_t)pe9.a];
                    if (lb9.kind == ExprKind::Name) {
                        TVal ovb;
                        if (!em_.inlineParamOf(lb9, ovb)) {
                            const std::string lk = ValueEmitter(em_).addrOfName(lb9);
                            if (!lk.empty()) ValueEmitter(em_).storeSnapVal(lk, total);
                        }
                    }
                    printRepLoop(basePtr, pe9.repBase, total);
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
                if (pe9.kind == ExprKind::Name && pe9.repBase < 0) {
                    // 多调用点已知形参（注解 汇总无具体溯源）：内联帧实参携带基底长时按实参事实流式直打
                    TVal ovi;
                    if (em_.inlineParamOf(pe9, ovi) && ovi.repBase >= 0 && (ovi.ty == "%rp.Str" || ovi.ty == "%rp.Bytes")) {
                        const std::string basePtr = printRepBasePtr(ovi);
                        std::string total;
                        if (!ovi.repTotal.empty()) total = ovi.repTotal;
                        else {
                            long long tl = -1;
                            try { tl = std::stoll(ovi.lenVal); } catch (...) { tl = -1; }
                            if (tl < ovi.repBase || ovi.repBase <= 0) em_.dynGone<void>("rep-inline-factor");
                            total = std::to_string(tl / ovi.repBase);
                        }
                        printRepLoop(basePtr, ovi.repBase, total);
                        OutEmitter(em_).emitOutTextChunk("\n");
                        return true;
                    }
                }
                bool fpSlice = false;
                {   // F: 内联形参实参已是全长切片（已知文本折叠/物化值 lenVal>基底长）时不按基底重复直打
                    TVal ovx;
                    if (pe9.kind == ExprKind::Name && em_.inlineParamOf(pe9, ovx) && ovx.repBase < 0 &&
                        (ovx.ty == "%rp.Str" || ovx.ty == "%rp.Bytes")) {
                        long long ll = -1;
                        try { ll = std::stoll(ovx.lenVal); } catch (...) { ll = -1; }
                        if (ll > pe9.repBase) fpSlice = true;
                    }
                }
                if (!fpSlice && pe9.repBase >= 0 && pe9.kind == ExprKind::Name) {
                    if (pe9.repRuntime && ValueEmitter(em_).snapPtrOf(s.expr).empty()) {
                        TVal ov8;
                        if (!(em_.inlineParamOf(pe9, ov8) && !ov8.repTotal.empty())) em_.dynGone<void>("rep-snap-missing");
                    }
                    const std::string basePtr = printRepDirectPtr(s.expr, pe9.repBase);
                    if (basePtr.empty()) em_.dynGone<void>("rep-base-ptr");
                    std::string total;
                    if (pe9.repRuntime) {
                        TVal ov9;
                        if (em_.inlineParamOf(pe9, ov9) && !ov9.repTotal.empty()) total = ov9.repTotal;
                        else total = ValueEmitter(em_).loadSnapVal(ValueEmitter(em_).addrOfName(pe9));
                    }
                    else total = std::to_string(pe9.repFactor);
                    printRepLoop(basePtr, pe9.repBase, total);
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
                if (pe9.repBase >= 0 && pe9.kind == ExprKind::Call) {
                    TVal lt = ValueEmitter(em_).emitValueT(s.expr);
                    const std::string basePtr = printRepBasePtr(lt);
                    std::string total9;
                    if (pe9.repRuntime) {
                        // 运行期次数快照：调用发射时已登记于表达式寄存器表（规范 3.15），
                        // 内联形态则读结果临时格快照槽；皆无则诚实崩溃
                        const auto itr9 = em_.repTotalRegByExpr.find(s.expr);
                        if (itr9 != em_.repTotalRegByExpr.end()) total9 = itr9->second;
                        else if (!ValueEmitter(em_).snapPtrOf(s.expr).empty()) total9 = ValueEmitter(em_).loadSnapVal(ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)s.expr]));
                        else em_.dynGone<void>("rep-call-snap");
                    } else total9 = std::to_string(pe9.repFactor);
                    printRepLoop(basePtr, pe9.repBase, total9);
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
            }
            return false;
        }
        std::string PrintEmitter::printRepBasePtr(const TVal& tv) {
            if (tv.ty == "%rp.Str") return ValueEmitter(em_).extractField("%rp.Str", tv.v, 0);
            if (tv.ty == "%rp.Bytes") {
                const std::string bp = ValueEmitter(em_).extractField("%rp.Bytes", tv.v, 0);
                const std::string bo = ValueEmitter(em_).extractField("%rp.Bytes", tv.v, 1);
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds i8, ptr " + bp + ", i64 " + bo);
                return gp;
            }
            return tv.v;
        }

        std::string PrintEmitter::printRepDirectPtr(int ei, long long baseLen) {
            if (ei < 0 || ei >= (int)em_.pf->exprs.size()) return "";
            const Expr& be = em_.pf->exprs[(size_t)ei];
            if (be.kind == ExprKind::Literal && be.basicKind == BasicKind::String) {
                if ((long long)be.textValue.size() != baseLen) return "";
                const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, be.textValue, false);
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [" + std::to_string(be.textValue.size()) + " x i8], ptr @" + sym + ", i64 0, i64 0");
                return gp;
            }
            if (be.kind == ExprKind::Name) {
                {   // 参数代入内联帧下：形参基址即实参基字节指针
                    TVal ov;
                    if (em_.inlineParamOf(be, ov) && (ov.ty == "%rp.Str" || ov.ty == "%rp.Bytes"))
                        return printRepBasePtr(ov);
                }
                std::string ptr = ValueEmitter(em_).addrOfName(be);
                if (ptr.empty()) return "";
                KindsEmitter(em_).computeKinds();
                if (ptr[0] == '@') {
                    const auto cit = em_.constCellBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                    if (cit != em_.constCellBySym.end() && cit->second.bk == BasicKind::String &&
                        (long long)cit->second.text.size() == baseLen) {
                        const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, cit->second.text, false);
                        const std::string gp = em_.fresh();
                        em_.line(gp + " = getelementptr inbounds [" + std::to_string(cit->second.text.size()) + " x i8], ptr @" + sym + ", i64 0, i64 0");
                        return gp;
                    }
                }
                // 别名（Ref）变量：自身格符号未定义，直取源格（按 dstOfVar 键等值匹配声明，递归穿透别名链；
                // 顶层全局别名走格键、局部别名走槽键，两种形态统一）
                {
                    const auto dkBe = resolveName(be, em_.fileId);
                    for (const VarStmt& vs : em_.pf->variables) {
                        if (vs.valueKind != VarValueKind::Ref) continue;
                        if (dstOfVar(vs, em_.fileId) != dkBe) continue;
                        if (vs.valueSlot >= 0) {
                            const int srcFunc = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                            const std::string srcKey = slotKeyOf(em_.fileId, srcFunc, vs.valueSlot);
                            for (int xi = 0; xi < (int)em_.pf->exprs.size(); ++xi) {
                                if (xi == ei) continue;
                                const Expr& xe = em_.pf->exprs[(size_t)xi];
                                if (xe.kind != ExprKind::Name) continue;
                                const auto dkXe = resolveName(xe, em_.fileId);
                                if (!dkXe.first && dkXe.second == srcKey) {
                                    const std::string r = printRepDirectPtr(xi, baseLen);
                                    if (!r.empty()) return r;
                                }
                            }
                        } else {
                            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                            const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? em_.fileId : vs.valueCellFile;
                            const std::string sym = LiteralEmitter(em_).cellSymOf(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, vs.enclosingFunc);
                            if (!sym.empty()) {
                                bool handled = false;
                                for (int xi = 0; xi < (int)em_.pf->exprs.size(); ++xi) {
                                    if (xi == ei) continue;
                                    const Expr& xe = em_.pf->exprs[(size_t)xi];
                                    if (xe.kind != ExprKind::Name) continue;
                                    const auto dkXe = resolveName(xe, em_.fileId);
                                    if (dkXe.first && dkXe.second == sym) {
                                        const std::string r = printRepDirectPtr(xi, baseLen);
                                        if (!r.empty()) return r;
                                        handled = true;
                                        break;
                                    }
                                }
                                if (!handled) ptr = "@" + sym;
                            }
                        }
                        break;
                    }
                }
                const CellInfo ci = StoreEmitter(em_).infoForPtr(ptr);
                if ((ci.kind == CellKind::Str || ci.kind == CellKind::Bytes) && ci.inlineLen >= 0) {
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(ci.inlineLen) + " x i8], ptr " + ptr + ", i64 0, i64 0");
                    return gp;
                }
                if (ci.kind == CellKind::Tagged && !ci.tagAlts.empty()) {
                    const std::string tagb = em_.fresh();
                    em_.line(tagb + " = load i8, ptr " + ptr);
                    const std::string tag = em_.fresh();
                    em_.line(tag + " = zext i8 " + tagb + " to i64");
                    std::string selPtr;
                    for (size_t ai2 = 0; ai2 < ci.tagAlts.size(); ++ai2) {
                        const std::string& alt = ci.tagAlts[ai2];
                        if ((long long)alt.size() != baseLen) return "";
                        const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, alt, false);
                        const std::string gp = em_.fresh();
                        em_.line(gp + " = getelementptr inbounds [" + std::to_string(alt.size()) + " x i8], ptr @" + sym + ", i64 0, i64 0");
                        if (ai2 == 0) selPtr = gp;
                        else {
                            const std::string cc = em_.fresh(), sp2 = em_.fresh();
                            em_.line(cc + " = icmp eq i64 " + tag + ", " + std::to_string(ai2));
                            em_.line(sp2 + " = select i1 " + cc + ", ptr " + gp + ", ptr " + selPtr);
                            selPtr = sp2;
                        }
                    }
                    return selPtr;
                }
                return "";
            }
            TVal tv = ValueEmitter(em_).emitValueT(ei);
            if (tv.ty == "%rp.Str" || tv.ty == "%rp.Bytes") return printRepBasePtr(tv);
            return "";
        }

        void PrintEmitter::printRepLoop(const std::string& basePtr, long long baseLen, const std::string& totalOp) {
            if (baseLen <= 0 || basePtr.empty()) return;
            bool lit = !totalOp.empty() && totalOp.find_first_not_of("-0123456789") == std::string::npos;
            long long tvv = -1;
            if (lit) { try { tvv = std::stoll(totalOp); } catch (...) { lit = false; } }
            // 指数倍增分析器决策（analyzeRepeat）：小份数直打；大份数分块倍增——
            // 先在暂存块内以 O(log B) 次 memcpy 建好 B 份重复块，再整块发射（份数/块 次发射 + 余数一次），
            // 发射次数由份数 F 降为 F/B 量级；运行期份数未知时先与阈值比较，小份数回落直打循环。
            const RepPlan plan = OutEmitter(em_).analyzeRepeat(baseLen, lit ? tvv : -1);
            auto directLoop = [&]() {
                if (em_.repCtrSlot.empty()) {
                    em_.repCtrSlot = "%rpc0";
                    em_.line(em_.repCtrSlot + " = alloca i64");
                }
                em_.line("store i64 0, ptr " + em_.repCtrSlot);
                const std::string Lh = em_.freshLabel(), Lb = em_.freshLabel(), Ld = em_.freshLabel();
                em_.br(Lh);
                em_.block(Lh);
                const std::string iv = em_.fresh();
                em_.line(iv + " = load i64, ptr " + em_.repCtrSlot);
                const std::string cc = em_.fresh();
                em_.line(cc + " = icmp ult i64 " + iv + ", " + totalOp);
                em_.line("br i1 " + cc + ", label %" + Lb + ", label %" + Ld);
                em_.block(Lb);
                OutEmitter(em_).emitOutBytes(basePtr, std::to_string(baseLen));
                const std::string iv2 = em_.fresh();
                em_.line(iv2 + " = load i64, ptr " + em_.repCtrSlot);
                const std::string iv3 = em_.fresh();
                em_.line(iv3 + " = add nsw i64 " + iv2 + ", 1");
                em_.line("store i64 " + iv3 + ", ptr " + em_.repCtrSlot);
                em_.br(Lh);
                em_.block(Ld);
            };
            if (plan.mode == RepPlan::Mode::Direct) {
            if (lit && tvv >= 0 && tvv <= 4096) {
                for (long long ri = 0; ri < tvv; ++ri) OutEmitter(em_).emitOutBytes(basePtr, std::to_string(baseLen));
            } else directLoop();
            return;
            }
            // 静态已知份数只建够需要的块（份数 < B 时建块份数=总份数、一次整块发射）；
            // 运行期建满整块（前缀性质保证余数发射合法），块份数与份数无关。
            const long long buildCopies = lit ? std::min(plan.blockCopies, std::max<long long>(tvv, 1)) : plan.blockCopies;
            const long long chunkBytes = buildCopies * baseLen;
            auto chunkBody = [&]() {
            const std::string scr = em_.fresh();
            em_.line(scr + " = alloca [" + std::to_string(plan.blockBytes) + " x i8]");
            const std::string scrPtr = em_.fresh();
            em_.line(scrPtr + " = getelementptr inbounds [" + std::to_string(plan.blockBytes) + " x i8], ptr " + scr + ", i64 0, i64 0");
            // 建块（指数倍增，编译期展开）：首拷基底一份，其后每次 memcpy 已建前缀使份数翻倍
            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + scrPtr + ", ptr " + basePtr + ", i64 " + std::to_string(baseLen) + ")");
            for (long long filled = 1; filled < buildCopies; ) {
                const long long take = std::min(filled, buildCopies - filled);
                const std::string dst = em_.fresh();
                em_.line(dst + " = getelementptr inbounds [" + std::to_string(plan.blockBytes) + " x i8], ptr " + scr + ", i64 0, i64 " + std::to_string(filled * baseLen));
                em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + scrPtr + ", i64 " + std::to_string(take * baseLen) + ")");
                filled += take;
            }
            if (em_.repCtrSlot.empty()) {
                em_.repCtrSlot = "%rpc0";
                em_.line(em_.repCtrSlot + " = alloca i64");
            }
            em_.line("store i64 " + totalOp + ", ptr " + em_.repCtrSlot);
            const std::string Lh = em_.freshLabel(), Lb = em_.freshLabel(), Ld = em_.freshLabel();
            em_.br(Lh);
            em_.block(Lh);
            const std::string iv = em_.fresh();
            em_.line(iv + " = load i64, ptr " + em_.repCtrSlot);
            const std::string cc = em_.fresh();
            em_.line(cc + " = icmp uge i64 " + iv + ", " + std::to_string(buildCopies));
            em_.line("br i1 " + cc + ", label %" + Lb + ", label %" + Ld);
            em_.block(Lb);
            OutEmitter(em_).emitOutBytes(scrPtr, std::to_string(chunkBytes));
            const std::string iv2 = em_.fresh();
            em_.line(iv2 + " = load i64, ptr " + em_.repCtrSlot);
            const std::string iv3 = em_.fresh();
            em_.line(iv3 + " = sub nsw i64 " + iv2 + ", " + std::to_string(buildCopies));
            em_.line("store i64 " + iv3 + ", ptr " + em_.repCtrSlot);
            em_.br(Lh);
            em_.block(Ld);
            // 余数（<块份数）：暂存块前缀即重复串前缀，一次发射
            const std::string rv = em_.fresh();
            em_.line(rv + " = load i64, ptr " + em_.repCtrSlot);
            const std::string rc = em_.fresh();
            em_.line(rc + " = icmp ugt i64 " + rv + ", 0");
            const std::string Lr = em_.freshLabel(), Ldone2 = em_.freshLabel();
            em_.line("br i1 " + rc + ", label %" + Lr + ", label %" + Ldone2);
            em_.block(Lr);
            const std::string rl = em_.fresh();
            em_.line(rl + " = mul nsw i64 " + rv + ", " + std::to_string(baseLen));
            OutEmitter(em_).emitOutBytes(scrPtr, rl);
            em_.br(Ldone2);
            em_.block(Ldone2);
            };
            if (lit) {
            chunkBody();
            } else {
            const std::string ge = em_.fresh();
            em_.line(ge + " = icmp sge i64 " + totalOp + ", " + std::to_string(plan.minFactor));
            const std::string Lchunk = em_.freshLabel(), Ldirect = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.line("br i1 " + ge + ", label %" + Lchunk + ", label %" + Ldirect);
            em_.block(Ldirect);
            directLoop();
            em_.br(Ldone);
            em_.block(Lchunk);
            chunkBody();
            em_.br(Ldone);
            em_.block(Ldone);
            }
        }


        bool PrintEmitter::emitPrintTypeOfTag(const Stmt& s) {
            // typed print(type(寄存器 tag 变量)): tag 寄存器(选项码)直入 switch 分派打印类型名——
            // 类型名直用系统常量(零新增池字节)，值内容不物化：字符串选项不建池、整数选项不存立即数，全程无拷贝
            if (s.expr >= 0) {
                const Expr& tpe = em_.pf->exprs[(size_t)s.expr];
                if (tpe.kind == ExprKind::Call && tpe.parts.size() == 1 && tpe.parts[0] == "type" &&
                    tpe.args.size() == 1 && tpe.args[0] >= 0 && tpe.args[0] < (int)em_.pf->exprs.size()) {
                    const Expr& tae = em_.pf->exprs[(size_t)tpe.args[0]];
                    if (tae.kind == ExprKind::Name) {
                        const std::string tptr = ValueEmitter(em_).addrOfName(tae);
                        if (!tptr.empty() && tptr[0] == '@') {
                            KindsEmitter(em_).computeKinds();
                            const std::string tkey = em_.stripCopySuffix(tptr.substr(1));
                            const auto toit = em_.regTagOptions.find(tkey);
                            if (toit != em_.regTagOptions.end() && em_.regTagBySym.count(tkey)) {
                                const auto& opts = toit->second;
                                const std::string tagv = em_.regTagBySym[tkey];
                                const std::string Ljoin = em_.freshLabel(), Ldef = em_.freshLabel();
                                std::vector<std::string> optL(opts.size());
                                for (auto& x : optL) x = em_.freshLabel();
                                if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // switch 多路分派前同步全局游标（各选项自全局起算）
                                em_.line("switch i64 " + tagv + ", label %" + Ldef + " [");
                                for (size_t oi = 0; oi < opts.size(); ++oi)
                                    em_.line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
                                em_.line("]");
                                for (size_t oi = 0; oi < opts.size(); ++oi) {
                                    em_.block(optL[oi]);
                                    const auto& op = opts[oi];
                                    const char* tsym = ".rp.s.none";
                                    long long tlen = 4;
                                    if (op.kind == 1) { tsym = ".rp.s.tn.string"; tlen = 6; }
                                    else if (op.kind == 2 || op.kind == 3) { tsym = ".rp.s.tn.int"; tlen = 6; }
                                    const std::string gp = em_.fresh();
                                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(tlen) +
                                         " x i8], ptr @" + tsym + ", i64 0, i64 0");
                                    OutEmitter(em_).emitOutBytes(gp, std::to_string(tlen));
                                    em_.br(Ljoin);
                                }
                                em_.block(Ldef);
                                { const std::string gp = em_.fresh();
                                  em_.line(gp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                  OutEmitter(em_).emitOutBytes(gp, "4"); }
                                em_.br(Ljoin);
                                em_.block(Ljoin);
                                OutEmitter(em_).emitOutTextChunk("\n");
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintConcat(const Stmt& s) {
            // 字符串拼接打印分段直打：不物化拼接结果、不占额外存储（段序即求值序）
            std::vector<int> segs;
            const std::function<bool(int)> collect = [&](int ei) -> bool {
                if (ei < 0 || ei >= (int)em_.pf->exprs.size()) return false;
                const Expr& e = em_.pf->exprs[(size_t)ei];
                if (em_.singleTypeOf(ei) != "string") return false;
                if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add)
                    return collect(e.a) && collect(e.b);
                if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.b >= 0 &&
                    em_.singleTypeOf(e.b) == "string")
                    return collect(e.a) && collect(e.b);
                segs.push_back(ei);
                return true;
            };
            if (s.expr >= 0 && collect(s.expr) && segs.size() >= 2) {
                // 分段 typed 发射：先全段取字段查通（纯加载，失败则整体退回后续拦截），全通才落输出
                std::vector<std::pair<std::string, std::string>> parts;
                bool okAll = true;
                for (const int ei : segs) {
                    TVal tv = ValueEmitter(em_).emitValueT(ei);
                    std::string pp, ll, kk;
                    if (!ValueEmitter(em_).strFieldsOf(tv, ei, pp, ll, kk)) { okAll = false; break; }
                    parts.emplace_back(pp, ll);
                }
                if (!okAll) { em_.dynGone<void>("slowpath-print-segmented-fallback"); return false; }  // 慢路径桩：分段 typed 打印字段查通失败整体退回后续拦截（通用打印）
                for (const auto& pr : parts) OutEmitter(em_).emitOutBytes(pr.first, pr.second);
                { const std::string nls = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, "\n", false);
                  const std::string nlp = em_.fresh();
                  em_.line(nlp + " = getelementptr inbounds [1 x i8], ptr @" + nls + ", i64 0, i64 0");
                  const std::string nw = em_.fresh();
                  OutEmitter(em_).emitOutBytes(nlp, "1"); }
                return true;
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
