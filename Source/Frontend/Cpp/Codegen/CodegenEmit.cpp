#include "CodegenEmitter.h"

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        Emitter::TVal Emitter::emitBinaryT(int idx, const Expr& e) {
            const BinOp op = (BinOp)e.op;
            const std::string ta = singleTypeOf(e.a);
            const std::string tb = e.b >= 0 ? singleTypeOf(e.b) : std::string();
            const std::string tr = singleTypeOf(idx);
            const TKind ca = parseTypeName(ta).kind, cb = parseTypeName(tb).kind, cr = parseTypeName(tr).kind;
            if ((op == BinOp::And || op == BinOp::Or) && ta == "bool" && tb == "bool") {
                TVal lt = emitValueT(e.a);
                std::string lc = truthyT(lt, e.a);
                if (lc.empty()) lc = truthyExpr(e.a, dynGone<std::string>("packToDyn"));
                const std::string Lrhs = freshLabel(), Lshort = freshLabel(), Ljoin = freshLabel();
                if (op == BinOp::And) brIf(lc, Lrhs, Lshort);
                else brIf(lc, Lshort, Lrhs);
                block(Lshort);
                const std::string predShort = curBlock;
                br(Ljoin);
                const CellFacts snapPreRhs = snapFacts();
                block(Lrhs);
                TVal rt2 = emitValueT(e.b);
                std::string rc = truthyT(rt2, e.b);
                if (rc.empty()) rc = truthyExpr(e.b, dynGone<std::string>("packToDyn"));
                const CellFacts snapPostRhs = snapFacts();
                const std::string predRhs = curBlock;
                br(Ljoin);
                block(Ljoin);
                restoreFacts(mergeFacts(snapPreRhs, snapPostRhs));
                const std::string res = fresh();
                const std::string shortV = op == BinOp::And ? "false" : "true";
                line(res + " = phi i1 [ " + shortV + ", %" + predShort + " ], [ " + rc + ", %" + predRhs + " ]");
                return makeBoolT(res);
            }
            long long constK = 0;
            const bool intArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                   op == BinOp::DivInt || op == BinOp::Mod) &&
                                  ca == TKind::Int && cb == TKind::Int && cr == TKind::Int && isPlainNativeType(tr);
            const bool floatArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                     op == BinOp::DivReal) &&
                                    ca == TKind::Float && cb == TKind::Float && cr == TKind::Float && isPlainNativeType(tr);
            const bool divRealMixed = op == BinOp::DivReal && cr == TKind::Float && isPlainNativeType(tr) &&
                                      ((ca == TKind::Int || ca == TKind::Float) && (cb == TKind::Int || cb == TKind::Float)) &&
                                      !(ca == TKind::Float && cb == TKind::Float);
            const bool strConcat = op == BinOp::Add && ta == "string" && tb == "string" && tr == "string";
            const bool bytesConcat = op == BinOp::Add && ta == "bytes" && tb == "bytes" && tr == "bytes";
            const bool appendStr = op == BinOp::Append && ta == "string" && tb == "string" && tr == "string";
            const bool appendBytes = op == BinOp::Append && ta == "bytes" && tb == "bytes" && tr == "bytes";
            const bool intPow = op == BinOp::Pow && ca == TKind::Int && cb == TKind::Int && cr == TKind::Int &&
                                isPlainNativeType(tr) && constIntOf(e.b, constK) && constK >= 0 && constK <= 32;
            const bool shiftConst = (op == BinOp::ShiftL || op == BinOp::ShiftR) && ca == TKind::Int && cb == TKind::Int &&
                                    cr == TKind::Int && isPlainNativeType(tr) && isPlainNativeType(ta) &&
                                    constIntOf(e.b, constK) && constK >= 0 && constK <= 18;
            if (!intArith && !floatArith && !divRealMixed && !strConcat && !bytesConcat &&
                !appendStr && !appendBytes && !intPow && !shiftConst)
                return dynGone<TVal>("makeDynT");
            TVal lt = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
            TVal rt2 = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
            const auto packFallback = [&](int code) -> TVal {
                const std::string r = binopCall(code, dynGone<std::string>("packToDyn"), dynGone<std::string>("packToDyn"), op == BinOp::ShiftL || op == BinOp::ShiftR ? shiftBase(e.a) : 0);
                return dynGone<TVal>("makeDynT");
            };
            if (intArith || intPow || shiftConst) {
                if (lt.isDyn() || rt2.isDyn() || parseTypeName(lt.typeName).kind != TKind::Int || parseTypeName(rt2.typeName).kind != TKind::Int)
                    return packFallback(op == BinOp::Add ? 0 : op == BinOp::Sub ? 1 : op == BinOp::Mul ? 2 : op == BinOp::DivInt ? 3 : op == BinOp::Mod ? 5 : op == BinOp::Pow ? 6 : op == BinOp::ShiftL ? 9 : 10);
                const CellInfo rinfo = infoForType(tr);
                const std::string rty = tyForInfo(rinfo);
                std::string res;
                if (intPow) {
                    res = "1";
                    for (long long i = 0; i < constK; ++i) {
                        const std::string m = fresh();
                        line(m + " = mul nsw i128 " + res + ", " + i128OfT(lt));
                        res = m;
                    }
                } else if (shiftConst) {
                    long long base10 = 1;
                    for (long long i = 0; i < constK; ++i) base10 *= 10;
                    const std::string x128 = i128OfT(lt);
                    const std::string m = fresh();
                    if (op == BinOp::ShiftL) line(m + " = mul nsw i128 " + x128 + ", " + std::to_string(base10));
                    else line(m + " = sdiv i128 " + x128 + ", " + std::to_string(base10));
                    res = m;
                } else if (op == BinOp::DivInt || op == BinOp::Mod) {
                    // i128 除法在 x86-64 上是 __divti3 库调用（链接行不带 libgcc）：结果非 i128 且
                    // 操作数均 int-32/64 型时走 i64 除法（值域内与 i128 除法等价），否则回退运行时。
                    if (rty != "i128" && lt.ty != "i128" && rt2.ty != "i128") {
                        const char* iop = op == BinOp::DivInt ? "sdiv" : "srem";
                        const std::string a64 = castIntTo(lt.v, lt.ty, "i64");
                        const std::string b64 = castIntTo(rt2.v, rt2.ty, "i64");
                        const std::string r64 = fresh();
                        line(r64 + " = " + std::string(iop) + " i64 " + a64 + ", " + b64);
                        res = castIntTo(r64, "i64", "i128");
                    } else {
                        return packFallback(op == BinOp::DivInt ? 3 : 5);
                    }
                } else {
                    const char* iop = op == BinOp::Add ? "add nsw" : op == BinOp::Sub ? "sub nsw" : "mul nsw";
                    res = fresh();
                    line(res + " = " + std::string(iop) + " i128 " + i128OfT(lt) + ", " + i128OfT(rt2));
                }
                TVal pres = makeNativeT(rinfo, castIntTo(res, "i128", rty));
                if (shiftConst) writebackT(e, pres);
                return pres;
            }
            if (floatArith || divRealMixed) {
                auto numOk = [](const TVal& t) {
                    const TKind c = parseTypeName(t.typeName).kind;
                    return !t.isDyn() && (c == TKind::Int || c == TKind::Float);
                };
                if (!numOk(lt) || !numOk(rt2)) return packFallback(op == BinOp::Add ? 0 : op == BinOp::Sub ? 1 : op == BinOp::Mul ? 2 : 4);
                const CellInfo rinfo = infoForType(tr);
                if (tyForInfo(rinfo) == "double") {
                    // 立即数浮点运算静态折叠（结果 float-64）：两侧值均为编译期立即数文本
                    // （字面量/常量格）时在编译期按 IEEE double 运算出立即数结果，不发 fdiv SSA——
                    // 打印端据此把编译期已知浮点值逐字符静态直发（如 print 7/2 的 3.5）。
                    // 任一侧为寄存器 SSA（运行时值）不折、仍发 fop（裸 fdiv = divsd 不安全除法，
                    // 无除零检查调用，结果由硬件 IEEE 语义给出，不预设有限）。编译期能定的除法
                    // 非有限结果（除数为 0、商溢出）按规范在编译期报错，不折成立即数、也不留给
                    // 运行时路径发 fdiv；其余运算的非有限结果不折、仍走运行时运算。
                    const auto immDoubleOf = [](const TVal& t, double& out) -> bool {
                        if (t.isDyn() || t.v.empty() || t.v[0] == '%') return false;
                        if (t.ty != "double" && t.ty != "float" && t.ty != "i32" && t.ty != "i64" && t.ty != "i128") return false;
                        char* endp = nullptr;
                        out = std::strtod(t.v.c_str(), &endp);
                        if (endp != t.v.c_str() + t.v.size()) return false;
                        if (t.ty == "float") out = (double)(float)out;  // 按 fpext 语义先落 float 宽
                        return true;
                    };
                    double av = 0.0, bv = 0.0;
                    if (immDoubleOf(lt, av) && immDoubleOf(rt2, bv) && std::isfinite(av) && std::isfinite(bv)) {
                        if (op == BinOp::DivReal && bv == 0.0)
                            throw rp::modules::Error(
                                e.b >= 0 && e.b < (int)pf->exprs.size() ? pf->exprs[(size_t)e.b].location : e.location,
                                "除数为 0");
                        const double res = op == BinOp::Add ? av + bv : op == BinOp::Sub ? av - bv :
                                           op == BinOp::Mul ? av * bv : av / bv;
                        if (!std::isfinite(res)) {
                            if (op == BinOp::DivReal)
                                throw rp::modules::Error(e.location, "浮点数超出范围");
                        } else {
                            return makeNativeT(rinfo, formatDoubleIr(res));
                        }
                    }
                }
                const char* fop = op == BinOp::Add ? "fadd" : op == BinOp::Sub ? "fsub" : op == BinOp::Mul ? "fmul" : "fdiv";
                const std::string r = fresh();
                line(r + " = " + std::string(fop) + " double " + f64OfT(lt) + ", " + f64OfT(rt2));
                return makeNativeT(rinfo, castFloatTo(r, "double", tyForInfo(rinfo)));
            }
            if (strConcat || appendStr) {
                TVal r = concatStrT(lt, rt2, e.a, e.b);
                if (r.isDyn()) return packFallback(0);
                if (appendStr) writebackT(e, r);
                return r;
            }
            if (bytesConcat || appendBytes) {
                TVal r = concatBytesT(lt, rt2, e.a, e.b);
                if (r.isDyn()) return packFallback(0);
                if (appendBytes) writebackT(e, r);
                return r;
            }
            // 字符串接整数的重复值形态已随旧链删除：上方守卫无其条目，命中即 dynGone(makeDynT) 崩溃桩
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitCompareT(int idx, const Expr& e) {
            if (e.args.empty()) return dynGone<TVal>("makeDynT");
            if (e.typeSet.size() != 1) return dynGone<TVal>("makeDynT");
            std::vector<TVal> vals;
            for (const int ai : e.args) {
                const std::string tn = singleTypeOf(ai);
                const TKind c = parseTypeName(tn).kind;
                if (tn.empty() || !(c == TKind::Int || c == TKind::Float || c == TKind::Bool || tn == "string" || tn == "bytes"))
                    return dynGone<TVal>("makeDynT");
                vals.push_back(emitValueT(ai));
            }
            std::string acc;
            const size_t pairs = vals.size() - 1;
            for (size_t i = 0; i < pairs; ++i) {
                const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                const TVal& a = vals[i];
                const TVal& b = vals[i + 1];
                const TKind ca2 = a.isDyn() ? TKind::Other : parseTypeName(a.typeName).kind;
                const TKind cb2 = b.isDyn() ? TKind::Other : parseTypeName(b.typeName).kind;
                std::string t;
                if (!a.isDyn() && !b.isDyn() && (ca2 == TKind::Int || ca2 == TKind::Bool) && (cb2 == TKind::Int || cb2 == TKind::Bool)) {
                    const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                    t = fresh();
                    line(t + " = icmp " + std::string(pred) + " i128 " + i128OfT(a) + ", " + i128OfT(b));
                } else if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Float && cb2 == TKind::Float) {
                    const std::string ad = f64OfT(a), bd = f64OfT(b);
                    // 单对直比，禁一律三路展开：按运算符直发单个 fcmp 谓词（与 clang 对
                    // ==/!=/</>/<=/>= 的映射一致：oeq/une/olt/ogt/ole/oge，NaN 参与时仅 != 为真）。
                    // 原三路序（olt+oeq+select 求 ord 再 icmp）在 -O0 下无优化遍回收，一次比较
                    // 膨胀为两发 fcmp+select 链（浮点除循环例每轮多 11 条指令），且 NaN 被误判为
                    // 大于一切（ord 默认取 1）。链式比较每对直发后由 acc 的 and 串联，不需 ord。
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = fresh();
                    line(t + " = fcmp " + std::string(fpred) + " double " + ad + ", " + bd);
                } else if (!a.isDyn() && !b.isDyn() &&
                           (a.kind == CellKind::Str || a.kind == CellKind::Bytes) && a.kind == b.kind) {
                    std::string pa, la, pb, lb;
                    if (a.kind == CellKind::Str) {
                        std::string ka, kb;
                        strFieldsOf(a, e.args[i], pa, la, ka);
                        strFieldsOf(b, e.args[i + 1], pb, lb, kb);
                    } else {
                        std::string oa, ob;
                        std::string pa0, pb0;
                        bytesFieldsOf(a, e.args[i], pa0, oa, la);
                        bytesFieldsOf(b, e.args[i + 1], pb0, ob, lb);
                        pa = fresh(); pb = fresh();
                        line(pa + " = getelementptr inbounds i8, ptr " + pa0 + ", i64 " + oa);
                        line(pb + " = getelementptr inbounds i8, ptr " + pb0 + ", i64 " + ob);
                    }
                    if (la.empty() || lb.empty()) {
                        t = fresh();
                        dynGone<void>("dyn-line-emit");
                    } else {
                    const std::string lalt = fresh(), minlen = fresh(), m = fresh();
                    const std::string meq = fresh(), leneq = fresh();
                    line(lalt + " = icmp ult i64 " + la + ", " + lb);
                    line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                    line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                    line(meq + " = icmp eq i32 " + m + ", 0");
                    line(leneq + " = icmp eq i64 " + la + ", " + lb);
                    if (code == 0) {
                        t = fresh();
                        line(t + " = and i1 " + meq + ", " + leneq);
                    } else if (code == 1) {
                        const std::string eq = fresh();
                        line(eq + " = and i1 " + meq + ", " + leneq);
                        t = fresh();
                        line(t + " = xor i1 " + eq + ", true");
                    } else {
                    const std::string mneg = fresh(), slt = fresh(), seq = fresh(), o1 = fresh(), ord = fresh();
                    line(mneg + " = icmp slt i32 " + m + ", 0");
                    const std::string t1 = fresh();
                    line(t1 + " = and i1 " + meq + ", " + lalt);
                    line(slt + " = or i1 " + mneg + ", " + t1);
                    line(seq + " = and i1 " + meq + ", " + leneq);
                    line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                    line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                    t = cmpFromOrd(code, ord);
                    }
                    }
                } else {
                    t = fresh();
                    dynGone<void>("dyn-line-emit");
                }
                if (acc.empty()) acc = t;
                else {
                    const std::string na = fresh();
                    line(na + " = and i1 " + acc + ", " + t);
                    acc = na;
                }
            }
            if (acc.empty()) return makeBoolT("true");
            return makeBoolT(acc);
        }

        Emitter::TVal Emitter::emitValueT(int idx) {
            TVal r = emitValueTCore(idx);
            if (!r.isDyn() && pf) {
                if (r.kind == CellKind::Str && r.lenVal.empty()) {
                    const long long L = exprStrLen(idx);
                    if (L >= 0) r.lenVal = std::to_string(L);
                } else if (r.kind == CellKind::Tuple && idx >= 0 && idx < (int)pf->exprs.size()) {
                    const Expr& ex = pf->exprs[(size_t)idx];
                    const int n = (int)r.shape.elemTypes.size();
                    if (n > 0 && (int)ex.strElemLens.size() == n) {
                        const auto fit = tupleElemFacts.find(r.v);
                        bool need = fit == tupleElemFacts.end();
                        if (!need)
                            for (int i = 0; i < n; ++i)
                                if (r.shape.elemTypes[(size_t)i] == "string" && fit->second[(size_t)i].second.empty() &&
                                    ex.strElemLens[(size_t)i] >= 0) { need = true; break; }
                        if (need) {
                            std::vector<std::pair<int, std::string>> facts;
                            for (int i = 0; i < n; ++i) {
                                int aux = -1;
                                std::string lv;
                                if (fit != tupleElemFacts.end() && i < (int)fit->second.size()) {
                                    aux = fit->second[(size_t)i].first;
                                    lv = fit->second[(size_t)i].second;
                                }
                                if (lv.empty() && ex.strElemLens[(size_t)i] >= 0)
                                    lv = std::to_string(ex.strElemLens[(size_t)i]);
                                facts.emplace_back(aux, lv);
                            }
                            tupleElemFacts[r.v] = std::move(facts);
                        }
                    }
                }
            }
            return r;
        }

        Emitter::TVal Emitter::emitValueTCore(int idx) {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return dynGone<TVal>("makeDynT");
            const Expr& e = pf->exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal: {
                    std::string sym;
                    if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                        sym = litSymFor(fileId, 'e', idx, e.textValue, e.basicKind == BasicKind::Bytes);
                    return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
                }
                case ExprKind::Name: {
                    if (e.bindModule) return dynGone<TVal>("makeDynT");
                    TVal ov;
                    if (inlineParamOf(e, ov)) return ov;  // 参数代入内联：形参读直取实参值
                    const std::string ptr = addrOfName(e);
                    if (!ptr.empty()) return loadPoolViewT(e, ptr);
                    return dynGone<TVal>("makeDynT");
                }
                case ExprKind::DotIndex:
                    return emitValueTDotIndex(idx, e);

                case ExprKind::Index:
                    return emitValueTIndex(idx, e);

                case ExprKind::Unary: {
                    if (e.op == (uint8_t)UnOp::Not) {
                        TVal at = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
                        std::string c = truthyT(at, e.a);
                        if (c.empty()) c = truthyExpr(e.a, dynGone<std::string>("packToDyn"));
                        const std::string nc = fresh();
                        line(nc + " = xor i1 " + c + ", true");
                        return makeBoolT(nc);
                    }
                    const std::string ta = singleTypeOf(e.a);
                    const std::string tr = singleTypeOf(idx);
                    const TKind ca = parseTypeName(ta).kind;
                    if ((ca == TKind::Int || ca == TKind::Float) && tr == ta && isPlainNativeType(tr)) {
                        TVal at = emitValueT(e.a);
                        if (!at.isDyn() && parseTypeName(at.typeName).kind == ca) {
                            CellInfo rinfo = infoForType(tr);
                            if (ca == TKind::Int) {
                                const std::string x = fresh();
                                line(x + " = sub nsw i128 0, " + i128OfT(at));
                                return makeNativeT(rinfo, castIntTo(x, "i128", tyForInfo(rinfo)));
                            }
                            if (tr == "float-64" && at.ty == "double" && !at.v.empty() && at.v[0] != '%') {
                                char* endp = nullptr;
                                const double fv0 = std::strtod(at.v.c_str(), &endp);
                                if (endp == at.v.c_str() + at.v.size() && std::isfinite(fv0))
                                    return makeNativeT(rinfo, formatDoubleIr(-fv0));
                            }
                            const std::string x = fresh();
                            line(x + " = fneg " + at.ty + " " + at.v);
                            return makeNativeT(rinfo, castFloatTo(x, at.ty, tyForInfo(rinfo)));
                        }
                        return dynGone<TVal>("makeDynT");
                    }
                    return dynGone<TVal>("makeDynT");
                }
                case ExprKind::Binary: return emitBinaryT(idx, e);
                case ExprKind::Compare: return emitCompareT(idx, e);
                case ExprKind::Assign: {
                    if (e.b >= 0 && e.b < (int)pf->exprs.size()) {
                        const Expr& rv = pf->exprs[(size_t)e.b];
                        if (rv.funcValue) {
                            if (e.funcSlotConstFile >= 0) return makeNoneT();  // 目标常量化：不落格
                            TVal v = rv.funcRefFile >= 0 ? funcPtrConstT(rv.funcRefFile, rv.funcRefFunc)
                                     : rv.funcSlotStored ? dynGone<TVal>("makeDynT")
                                                         : funcPtrConstT(rv.funcSlotConstFile, rv.funcSlotConstFunc);
                            if (e.a >= 0) storeToExpr(e.a, v.v, e.b);
                            return v;
                        }
                    }
                    if (e.b >= 0 && e.a >= 0) {
                        const Expr& tgt0 = pf->exprs[(size_t)e.a];
                        if (tgt0.kind == ExprKind::Name) {
                            const std::string ptr0 = addrOfName(tgt0);
                            bool tgt0Const = false;
                            if (!ptr0.empty() && ptr0[0] == '@') {
                                computeKinds();
                                tgt0Const = constCellBySym.count(stripCopySuffix(ptr0.substr(1))) > 0 ||
                                              ssaForwardKeys.count(stripCopySuffix(ptr0.substr(1))) > 0;
                            }
                            if (!ptr0.empty() && !tgt0Const) {
                                const CellInfo inf0 = infoForPtr(ptr0);
                                std::string text;
                                if (inf0.kind == CellKind::Str && inf0.inlineLen > 0 &&
                                    constStringOfExpr(e.b, text) && (long long)text.size() <= inf0.inlineLen) {
                                    return storeInlineText(ptr0, inf0, text);
                                }
                            }
                        }
                    }
                    TVal v = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
                    if (e.a >= 0) {
                        const Expr& tgt = pf->exprs[(size_t)e.a];
                        if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                            const std::string ptr = addrOfName(tgt);
                            if (!ptr.empty() && ptr[0] == '@') {
                                computeKinds();
                                const std::string skey = stripCopySuffix(ptr.substr(1));
                                if (constCellBySym.count(skey)) return v;  // 编译期常量格零存储：赋值不落格（RHS 已发射求值）
                                if (ssaForwardKeys.count(skey)) { ssaForwardBySym[skey] = v; return v; }  // SSA 直传：赋值登记寄存器值、不落格
                                if (regTagKeys.count(skey)) {
                                    // 寄存器 tag 写：字面量选项码直入寄存器、零存储（池格由右值发射建）；
                                    // 运行时 int-64 右值（kind3 选项）：tag 置 kind3 码、载荷寄存器 v 登记 regPayloadBySym，汇合处同点 phi
                                    const Expr& rve = pf->exprs[(size_t)e.b];
                                    RegTagOption io{0, ""};
                                    bool have = true;
                                    if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::String) io = {1, rve.textValue};
                                    else if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::Int) io = {2, rve.intText};
                                    else if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::None) io = {0, ""};
                                    else have = false;
                                    if (have) {
                                        int code = 0;
                                        const auto& opts = regTagOptions[skey];
                                        for (size_t oi2 = 0; oi2 < opts.size(); ++oi2)
                                            if (opts[oi2].kind == io.kind && opts[oi2].text == io.text) { code = (int)oi2; break; }
                                        regTagBySym[skey] = std::to_string(code);
                                        TVal tr; tr.kind = CellKind::I64; tr.typeName = "int-64"; tr.ty = "i64"; tr.v = std::to_string(code);
                                        return tr;
                                    }
                                    {
                                        const auto& opts = regTagOptions[skey];
                                        for (size_t oi2 = 0; oi2 < opts.size(); ++oi2) {
                                            if (opts[oi2].kind != 3) continue;
                                            if (v.ty != "i64" || v.isDyn() || v.v.empty())
                                                dynGone<void>("regtag-payload-dyn");  // 准入按静态单成员 int-64：运行时须原生 i64 SSA 载荷
                                            regTagBySym[skey] = std::to_string(oi2);
                                            regPayloadBySym[skey] = v.v;
                                            return v;  // 赋值表达式值即 int 载荷本身
                                        }
                                        dynGone<void>("regtag-opt-missing");  // 准入保证：右值形态必有对应选项（不得落格：regTag 键无静态格）
                                    }
                                }
                            }
                            if (!ptr.empty()) {
                                CellInfo info = infoForPtr(ptr);
                                if (info.native()) return storeTyped(ptr, v, info, e.b);
                                storeTo(ptr, dynGone<std::string>("packToDyn"), typeNeedsCopy(e.b), e.b);
                                return v;
                            }
                        } else if (tgt.kind == ExprKind::Index) {
                            if (storeNativeIndexWrite(tgt, v, e.b)) return v;
                        }
                        storeToExpr(e.a, dynGone<std::string>("packToDyn"), e.b);
                    }
                    return v;
                }
                case ExprKind::Tuple:
                    return emitValueTTuple(idx, e);

                case ExprKind::Call: return emitCallT(e, idx, nullptr);
                case ExprKind::ArrowChain: {
                    // 整型箭头链原生化：基为原生 i64 名、每段单 ↑/↓（右整数或缺省 1）、段右不读基格时一次载入连加减、末一次写回
                    if (!e.args.empty()) {
                        const Expr& s0 = pf->exprs[(size_t)e.args[0]];
                        if (s0.kind == ExprKind::ArrowSeg && s0.a >= 0) {
                            const Expr& be = pf->exprs[(size_t)s0.a];
                            if ((be.kind == ExprKind::Name || be.kind == ExprKind::DotIndex) &&
                                be.bindKind != VarBinding::Param &&
                                parseTypeName(singleTypeOf(s0.a)).kind == TKind::Int) {
                                const std::string basePtr = addrOfName(be);
                                bool ok = !basePtr.empty();
                                for (int si : e.args) {
                                    const Expr& sg = pf->exprs[(size_t)si];
                                    if (sg.kind != ExprKind::ArrowSeg || sg.a != s0.a ||
                                        !(sg.arrowRun == "\xE2\x86\x91" || sg.arrowRun == "\xE2\x86\x93")) { ok = false; break; }
                                    if (sg.b >= 0 && (parseTypeName(singleTypeOf(sg.b)).kind != TKind::Int ||
                                        exprReadsPtr(sg.b, basePtr))) { ok = false; break; }
                                }
                                if (ok) {
                                    TVal lt = emitValueT(s0.a);
                                    if (!lt.isDyn() && lt.ty == "i64") {
                                        std::string cur = lt.v;
                                        for (int si : e.args) {
                                            const Expr& sg = pf->exprs[(size_t)si];
                                            std::string delta = "1";
                                            if (sg.b >= 0) { TVal rt2 = emitValueT(sg.b); delta = int64OfT(rt2, sg.b); }
                                            const std::string res = fresh();
                                            line(res + " = " + std::string(sg.arrowRun == "\xE2\x86\x91" ? "add nsw" : "sub nsw") + " i64 " + cur + ", " + delta);
                                            cur = res;
                                        }
                                        TVal r = lt; r.v = cur;
                                        writebackT(s0, r);
                                        return r;
                                    }
                                }
                            }
                        }
                    }
                    TVal last = makeNoneT();
                    for (int si : e.args) last = emitValueT(si);
                    return last;
                }
                case ExprKind::ArrowSeg: {
                    // 整型单箭头原生化：原生 i64 名直加减直写格，不经通用值拆装
                    if ((e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93") && e.a >= 0 &&
                        parseTypeName(singleTypeOf(e.a)).kind == TKind::Int) {
                        const Expr& le0 = pf->exprs[(size_t)e.a];
                        if ((le0.kind == ExprKind::Name || le0.kind == ExprKind::DotIndex) && le0.bindKind != VarBinding::Param) {
                            TVal lt = emitValueT(e.a);
                            if (!lt.isDyn() && lt.ty == "i64") {
                                std::string delta = "1";
                                bool ok = true;
                                if (e.b >= 0) {
                                    if (parseTypeName(singleTypeOf(e.b)).kind != TKind::Int) ok = false;
                                    else { TVal rt2 = emitValueT(e.b); delta = int64OfT(rt2, e.b); if (delta.empty()) ok = false; }
                                }
                                if (ok) {
                                    const std::string res = fresh();
                                    line(res + " = " + std::string(e.arrowRun == "\xE2\x86\x91" ? "add nsw" : "sub nsw") + " i64 " + lt.v + ", " + delta);
                                    TVal r = lt; r.v = res;
                                    writebackT(e, r);
                                    return r;
                                }
                            }
                        }
                    }
                    // 单 ↑ 字符串拼接形态原生化：接字符串=拼接，左值为可写回名称时写回；
                    // 接整数的重复值形态旧发射链已整链删除、走崩溃桩（print 编译期已知重复直打见 PrintStmt P11 拦截）。
                    if (e.arrowRun == "\xE2\x86\x91" && e.a >= 0 && e.b >= 0 && singleTypeOf(idx) == "string") {
                        const std::string ta = singleTypeOf(e.a), tb = singleTypeOf(e.b);
                        const Expr& le = pf->exprs[(size_t)e.a];
                        if (le.kind != ExprKind::Index) {
                            const bool wb = le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex;
                            if (ta == "string" && tb == "string") {
                                TVal lt = emitValueT(e.a);
                                TVal rt2 = emitValueT(e.b);
                                TVal r = concatStrT(lt, rt2, e.a, e.b);
                                if (!r.isDyn()) { if (wb) writebackT(e, r); return r; }
                            }
                        }
                    }
                    return dynGone<TVal>("makeDynT");
                }
                default: return dynGone<TVal>("makeDynT");
            }
        }


        // 同文本池格一份存储、string/bytes 双视图：通用读按绑定编码（LITMS/LITMB）取视图，格宽取池格宽
        Emitter::TVal Emitter::loadPoolViewT(const Expr& ex, const std::string& ptr) {
            if (ex.bindKind == VarBinding::LiteralGlobal &&
                ex.bindCellName.size() >= 5 && ex.bindCellName.rfind("LITM", 0) == 0 &&
                (ex.bindCellName[4] == 'B' || ex.bindCellName[4] == 'S')) {
                CellInfo info = infoForPtr(ptr);
                if (info.kind == CellKind::Str || info.kind == CellKind::Bytes) {
                    const bool wantBytes = ex.bindCellName[4] == 'B';
                    const CellKind want = wantBytes ? CellKind::Bytes : CellKind::Str;
                    if (info.kind != want) {
                        CellInfo v = infoForType(wantBytes ? "bytes" : "string");
                        v.inlineLen = info.inlineLen;
                        return loadTyped(ptr, v);
                    }
                }
            }
            return loadNameTyped(ptr);
        }

        Emitter::TVal Emitter::emitValueTDotIndex(int idx, const Expr& e) {
            const std::string ptr = addrOfName(e);
            if (!ptr.empty()) return loadPoolViewT(e, ptr);
            const std::string& mem = e.parts.empty() ? std::string() : e.parts[0];
            const bool digits = !mem.empty() && mem.find_first_not_of("0123456789") == std::string::npos;
            if (digits && e.a >= 0 && singleTypeOf(e.a) == "tuple") {
                TVal bt = emitValueT(e.a);
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    long long k = 0;
                    try { k = std::stoll(mem); } catch (...) { k = -1; }
                    const int n = (int)bt.shape.elemTypes.size();
                    const long long adj = k < 0 ? k + n : k;
                    if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                    return makeNoneT();
                }
                return dynGone<TVal>("makeDynT");
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTIndex(int idx, const Expr& e) {
            const std::string ta = singleTypeOf(e.a);
            const std::string tb = singleTypeOf(e.b);
            if ((ta == "string" || ta == "bytes" || ta == "tuple") && parseTypeName(tb).kind == TKind::Int) {
                TVal bt = emitValueT(e.a);
                TVal it = emitValueT(e.b);
                const std::string iraw = int64OfT(it, e.b);
                auto packIdxFallback = [&]() -> TVal {
                    return dynGone<TVal>("makeDynT");
                };
                if (iraw.empty()) return packIdxFallback();
                if (ta == "string") {
                    std::string p, len, k;
                    if (!strFieldsOf(bt, e.a, p, len, k)) return packIdxFallback();
                    const std::string ep = fresh(), byte = fresh(), buf = fresh();
                    line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + iraw);
                    line(byte + " = load i8, ptr " + ep);
                    line(buf + " = call ptr @malloc(i64 1)");
                    line("store i8 " + byte + ", ptr " + buf);
                    return makeStrFromParts(buf, "1", 0);
                }
                if (ta == "bytes") {
                    std::string p, off, len;
                    if (!bytesFieldsOf(bt, e.a, p, off, len)) return packIdxFallback();
                    const std::string eff = fresh(), ep = fresh(), byte = fresh(), bz = fresh();
                    line(eff + " = add nsw i64 " + iraw + ", " + off);
                    line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + eff);
                    line(byte + " = load i8, ptr " + ep);
                    line(bz + " = zext i8 " + byte + " to i64");
                    const std::string tr2 = singleTypeOf(idx);
                    CellInfo rinfo = (parseTypeName(tr2).kind == TKind::Int && isPlainNativeType(tr2)) ? infoForType(tr2) : infoForType("int-64");
                    return makeNativeT(rinfo, castIntTo(bz, "i64", tyForInfo(rinfo)));
                }
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    const int n = (int)bt.shape.elemTypes.size();
                    long long k = 0;
                    if (constIntOf(e.b, k)) {
                        const long long adj = k < 0 ? k + n : k;
                        if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                        return makeNoneT();
                    }
                    bool sameType = n > 0;
                    for (const std::string& et : bt.shape.elemTypes)
                        if (!isPlainNativeType(et) || et == "tuple" || et != bt.shape.elemTypes[0]) sameType = false;
                    if (sameType) {
                        const std::string adj = fresh(), neg = fresh(), nn = fresh();
                        line(neg + " = icmp slt i64 " + iraw + ", 0");
                        line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                        line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                        CellInfo einfo = infoForType(bt.shape.elemTypes[0]);
                        std::string acc = tupleElemTVal(bt, bt.shape, 0).v;
                        for (int i = 1; i < n; ++i) {
                            const std::string ev = tupleElemTVal(bt, bt.shape, (size_t)i).v;
                            const std::string c = fresh(), sel = fresh();
                            const std::string ety = tyForInfo(einfo);
                            line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                            line(sel + " = select i1 " + c + ", " + ety + " " + ev + ", " + ety + " " + acc);
                            acc = sel;
                        }
                        return makeNativeT(einfo, acc);
                    }
                }
                return packIdxFallback();
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTTuple(int idx, const Expr& e) {
            bool can = singleTypeOf(idx) == "tuple" && !e.args.empty() && e.args.size() <= 64;
            if (can) {
                for (const int ai : e.args) {
                    const std::string tn = singleTypeOf(ai);
                    if (tn.empty() || tn == "tuple" || !isPlainNativeType(tn)) can = false;
                }
            }
            if (!can) return dynGone<TVal>("makeDynT");
            std::vector<TVal> elems;
            bool ok = true;
            for (const int ai : e.args) {
                TVal ev = emitValueT(ai);
                if (ev.isDyn() || ev.kind == CellKind::Tuple) { ok = false; elems.push_back(ev); continue; }
                elems.push_back(convertNativeToInfo(ev, infoForType(singleTypeOf(ai))));
            }
            if (!ok) {
                const int n = (int)elems.size();
                const std::string arr = fresh();
                dynGone<void>("dyn-line-emit");
                for (int i = 0; i < n; ++i) {
                    const std::string ep = fresh();
                    dynGone<void>("dyn-line-emit");
                    std::string dv;
                    if (elems[(size_t)i].isDyn()) dv = emitStrEscapeCopy(elems[(size_t)i].v);
                    else dv = dynGone<std::string>("packToDyn");
                    dynGone<void>("dyn-line-emit");
                }
                return dynGone<TVal>("makeDynT");
            }
            std::vector<std::string> ets;
            for (const int ai : e.args) ets.push_back(singleTypeOf(ai));
            bool sok = false;
            TupleShape sh = shapeFromElemTypes(ets, sok);
            if (!sok) return dynGone<TVal>("makeDynT");
            return buildTupleT(elems, sh);
        }

        std::string Emitter::emitValue(int idx) {
            TVal t = emitValueT(idx);
            if (t.kind == CellKind::Tuple) return dynGone<std::string>("packToDyn");
            return dynGone<std::string>("packToDyn");
        }

        std::string Emitter::emitBinary(const Expr& e) {
            const BinOp op = (BinOp)e.op;
            // 字面量串拼接/编译期已知重复在编译期折叠成只读常量（负计数得空串，语言语义一致）。
            if (op == BinOp::Add) {
                std::string la, rb;
                if (literalStringOf(e.a, la) && literalStringOf(e.b, rb) && la.size() + rb.size() <= kFoldStrMax)
                    return foldedStringConst(la + rb);
            }
            const std::string av = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
            if (op == BinOp::And || op == BinOp::Or) {
                const std::string c = truthyExpr(e.a, av);
                const std::string Lrhs = freshLabel(), Lshort = freshLabel(), Ljoin = freshLabel();
                if (op == BinOp::And) brIf(c, Lrhs, Lshort); else brIf(c, Lshort, Lrhs);
                block(Lshort);
                br(Ljoin);
                block(Lrhs);
                const std::string bv = e.b >= 0 ? emitValue(e.b) : std::string(noneVal());
                const std::string tg = boolTagOf(e.b, bv);
                br(Ljoin);
                block(Ljoin);
                const std::string tag = fresh();
                const std::string shortTag = op == BinOp::And ? "1" : "2";
                line(tag + " = phi i64 [ " + shortTag + ", %" + Lshort + " ], [ " + tg + ", %" + Lrhs + " ]");
                const std::string v = fresh();
                dynGone<void>("dyn-line-emit");
                return v;
            }
            std::string bv;
            bool hasB = e.b >= 0;
            if (hasB) bv = emitValue(e.b);
            else if (op == BinOp::ShiftL || op == BinOp::ShiftR) { bv = dynGone<std::string>("intConstText"); hasB = true; }
            else if (op == BinOp::RemoveFirst) { bv = dynGone<std::string>("intConstText"); hasB = true; }
            if (!hasB) return av;
            const bool fastInt = e.b >= 0 && isInt64TypeSet(e.a) && isInt64TypeSet(e.b);
            const bool fastFloat = e.b >= 0 && isFloat64TypeSet(e.a) && isFloat64TypeSet(e.b);
            const bool fastString = e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b);
            const bool fastStringInt = e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b);
            switch (op) {
                case BinOp::Add: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : fastString ? fastStringConcat(av, bv) : fastStringInt ? dynGone<std::string>("repeatStrT") : binopCall(0, av, bv);
                case BinOp::Sub: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : binopCall(1, av, bv);
                case BinOp::Mul: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : binopCall(2, av, bv);
                case BinOp::DivInt: return fastInt ? dynGone<std::string>("fastIntBinop") : binopCall(3, av, bv);
                case BinOp::DivReal: return fastFloat ? dynGone<std::string>("fastFloatBinop") : binopCall(4, av, bv);
                case BinOp::Mod: return fastInt ? dynGone<std::string>("fastIntBinop") : binopCall(5, av, bv);
                case BinOp::Pow: return binopCall(6, av, bv);
                case BinOp::Append: {
                    const std::string r = dynGone<std::string>("freshRt");
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::RemoveFirst: {
                    const std::string r = binopCall(8, av, bv);
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftL: {
                    const std::string r = binopCall(9, av, bv, shiftBase(e.a));
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftR: {
                    const std::string r = binopCall(10, av, bv, shiftBase(e.a));
                    shiftWriteback(e, r);
                    return r;
                }
                default: return binopCall(0, av, bv);
            }
        }

        std::string Emitter::emitCompare(const Expr& e) {
            if (e.args.empty()) return dynGone<std::string>("tagConst");
            std::vector<std::string> vals;
            for (const int ai : e.args) vals.push_back(emitValue(ai));
            std::string acc;
            const size_t pairs = vals.size() - 1;
            for (size_t i = 0; i < pairs; ++i) {
                const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                std::string t;
                if (isInt64TypeSet(e.args[i]) && isInt64TypeSet(e.args[i + 1])) {
                    // rt.cmp 码口径：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
                    const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                    const std::string alo2 = fresh(), blo2 = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    t = fresh();
                    line(t + " = icmp " + pred + " i64 " + alo2 + ", " + blo2);
                } else if (isFloat64TypeSet(e.args[i]) && isFloat64TypeSet(e.args[i + 1])) {
                    // float-64 直算：按运算符直发单个 fcmp 谓词（oeq/une/olt/ogt/ole/oge），禁三路展开（同 emitCompareT）
                    const std::string ad = fresh(), bd = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = fresh();
                    line(t + " = fcmp " + std::string(fpred) + " double " + ad + ", " + bd);
                } else if ((isStringTypeSet(e.args[i]) && isStringTypeSet(e.args[i + 1])) ||
                           (isBytesTypeSet(e.args[i]) && isBytesTypeSet(e.args[i + 1]))) {
                    // string/bytes 直算：minlen memcmp + 长度破平，与 rt.cmp strpath 逐项一致
                    const std::string pa = fresh(), pb = fresh(), la = fresh(), lb = fresh();
                    const std::string lalt = fresh(), minlen = fresh(), m = fresh();
                    const std::string meq = fresh(), mneg = fresh(), leneq = fresh();
                    const std::string slt = fresh(), seq = fresh(), o1 = fresh(), ord = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    line(lalt + " = icmp ult i64 " + la + ", " + lb);
                    line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                    line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                    line(meq + " = icmp eq i32 " + m + ", 0");
                    line(mneg + " = icmp slt i32 " + m + ", 0");
                    line(leneq + " = icmp eq i64 " + la + ", " + lb);
                    const std::string t1 = fresh(), t2 = fresh();
                    line(t1 + " = and i1 " + meq + ", " + lalt);
                    line(slt + " = or i1 " + mneg + ", " + t1);
                    line(seq + " = and i1 " + meq + ", " + leneq);
                    line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                    line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                    (void)t2;
                    t = cmpFromOrd(code, ord);
                } else {
                    t = fresh();
                    dynGone<void>("dyn-line-emit");
                }
                if (acc.empty()) acc = t;
                else {
                    const std::string na = fresh();
                    line(na + " = and i1 " + acc + ", " + t);
                    acc = na;
                }
            }
            if (acc.empty()) return dynGone<std::string>("tagConst");
            return boolFromCond(acc);
        }

    }  // namespace detail
}  // namespace rp::cli
