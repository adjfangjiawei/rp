#include "CodegenEmitter.h"
#include <stdexcept>

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {



        // ---- 布尔表达式化简器 ----
        // 集中处理 &&/|| 的字面量恒等与湮灭、纯表达式重复/互补消除、布尔与字面量比较:
        // 按短路求值义务决定被化简操作数的发射——恒等类保留所取操作数的一次发射, 湮灭类先发射
        // 被丢弃侧(其副作用是语义的一部分), 短路决定类不发射被跳过的操作数; 字面量无副作用,
        // 跳过不改变快照事实。双重否定在 emitValueTUnary 就地处理(操作数本就只求值一次)。
        bool Emitter::boolLiteralOf(int idx, bool& out, int depth) const {
            if (idx < 0 || idx >= (int)pf->exprs.size() || depth > 16) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) { out = e.boolValue; return true; }
            if (e.kind == ExprKind::Unary && (UnOp)e.op == UnOp::Not && e.a >= 0) {
                bool v = false;
                if (boolLiteralOf(e.a, v, depth + 1)) { out = !v; return true; }
                return false;
            }
            if (e.kind == ExprKind::Binary && ((BinOp)e.op == BinOp::And || (BinOp)e.op == BinOp::Or) && e.a >= 0 && e.b >= 0) {
                bool a = false, b = false;
                if (boolLiteralOf(e.a, a, depth + 1) && boolLiteralOf(e.b, b, depth + 1)) {
                    out = (BinOp)e.op == BinOp::And ? (a && b) : (a || b);
                    return true;
                }
            }
            return false;
        }

        bool Emitter::boolExprPure(int idx, int depth) const {
            if (idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                case ExprKind::Name:
                    return true;
                case ExprKind::Unary:
                    return e.a >= 0 && boolExprPure(e.a, depth + 1);
                case ExprKind::Binary:
                    return e.a >= 0 && e.b >= 0 && boolExprPure(e.a, depth + 1) && boolExprPure(e.b, depth + 1);
                case ExprKind::Compare:
                case ExprKind::Tuple:
                    for (const int ai : e.args)
                        if (!boolExprPure(ai, depth + 1)) return false;
                    return true;
                default:
                    return false;
            }
        }

        bool Emitter::boolExprStructEq(int x, int y, int depth) const {
            if (depth > 32 || x < 0 || y < 0 || x >= (int)pf->exprs.size() || y >= (int)pf->exprs.size()) return false;
            const Expr& a = pf->exprs[(size_t)x];
            const Expr& b = pf->exprs[(size_t)y];
            if (a.kind != b.kind || a.op != b.op || a.basicKind != b.basicKind || a.basicType != b.basicType ||
                a.boolValue != b.boolValue || a.intText != b.intText || a.textValue != b.textValue ||
                a.floatValue != b.floatValue || a.arrowRun != b.arrowRun || a.parts != b.parts || a.ops != b.ops)
                return false;
            const auto childEq = [&](int ca, int cb) -> bool {
                return ca == cb || (ca >= 0 && cb >= 0 && boolExprStructEq(ca, cb, depth + 1));
            };
            if (!childEq(a.a, b.a) || !childEq(a.b, b.b)) return false;
            if (a.args.size() != b.args.size()) return false;
            for (size_t i = 0; i < a.args.size(); ++i)
                if (!childEq(a.args[i], b.args[i])) return false;
            return true;
        }

        Emitter::TVal Emitter::asBoolT(const TVal& t, int exprIdx) {
            if (t.kind == CellKind::Bool) return t;
            std::string c = truthyT(t, exprIdx);
            if (c.empty()) c = truthyExpr(exprIdx, dynGone<std::string>("packToDyn"));
            return makeBoolT(c);
        }

        Emitter::TVal Emitter::negateBoolT(const TVal& t, int exprIdx) {
            std::string c = truthyT(t, exprIdx);
            if (c.empty()) c = truthyExpr(exprIdx, dynGone<std::string>("packToDyn"));
            const std::string nc = fresh();
            line(nc + " = xor i1 " + c + ", true");
            return makeBoolT(nc);
        }

        bool Emitter::trySimplifyBoolBinary(int idx, const Expr& e, TVal& out) {
            const BinOp op = (BinOp)e.op;
            if (op != BinOp::And && op != BinOp::Or) return false;
            if (e.a < 0 || e.b < 0) return false;
            if (singleTypeOf(e.a) != "bool" || singleTypeOf(e.b) != "bool" || singleTypeOf(idx) != "bool") return false;
            const auto emitSide = [&](int side) -> TVal { return asBoolT(emitValueT(side), side); };
            bool lv = false, rv = false;
            const bool lLit = boolLiteralOf(e.a, lv, 0);
            const bool rLit = boolLiteralOf(e.b, rv, 0);
            if (op == BinOp::And) {
                if (lLit) { out = lv ? emitSide(e.b) : makeBoolT("false"); return true; }
                if (rLit) {
                    TVal lt = emitValueT(e.a);
                    out = rv ? asBoolT(lt, e.a) : makeBoolT("false");
                    return true;
                }
            } else {
                if (lLit) { out = lv ? makeBoolT("true") : emitSide(e.b); return true; }
                if (rLit) {
                    TVal lt = emitValueT(e.a);
                    out = rv ? makeBoolT("true") : asBoolT(lt, e.a);
                    return true;
                }
            }
            // 纯表达式重复/互补: 原式短路时第二操作数本就不求值, 化简后只求值一次, 纯性保证值不变
            if (boolExprPure(e.a, 0) && boolExprStructEq(e.a, e.b, 0)) { out = emitSide(e.a); return true; }
            const auto isNotOf = [&](int side, int base) -> bool {
                if (side < 0 || side >= (int)pf->exprs.size()) return false;
                const Expr& se = pf->exprs[(size_t)side];
                return se.kind == ExprKind::Unary && (UnOp)se.op == UnOp::Not && se.a >= 0 &&
                       boolExprStructEq(se.a, base, 0);
            };
            const char* compV = op == BinOp::And ? "false" : "true";
            if (boolExprPure(e.a, 0) && isNotOf(e.b, e.a)) { (void)emitValueT(e.a); out = makeBoolT(compV); return true; }
            if (boolExprPure(e.b, 0) && isNotOf(e.a, e.b)) { (void)emitValueT(e.b); out = makeBoolT(compV); return true; }
            return false;
        }

        bool Emitter::trySimplifyBoolCompare(int idx, const Expr& e, TVal& out) {
            if (singleTypeOf(idx) != "bool") return false;
            if (e.args.size() != 2 || e.ops.size() != 1) return false;
            const int code = e.ops[0];  // CmpOp: 0=Eq, 1=Ne, 其余大小比较不化简
            if (code != 0 && code != 1) return false;
            int other = -1;
            bool lit = false;
            if (boolLiteralOf(e.args[0], lit, 0) && singleTypeOf(e.args[1]) == "bool") other = e.args[1];
            else if (boolLiteralOf(e.args[1], lit, 0) && singleTypeOf(e.args[0]) == "bool") other = e.args[0];
            else return false;
            TVal t = asBoolT(emitValueT(other), other);
            // x==true / x!=false 为恒等, x==false / x!=true 为取反(操作数同只求值一次)
            const bool wantNeg = (lit == (code == 1));
            out = wantNeg ? negateBoolT(t, other) : t;
            return true;
        }

        Emitter::TVal Emitter::emitBinaryT(int idx, const Expr& e) {
            const BinOp op = (BinOp)e.op;
            const std::string ta = singleTypeOf(e.a);
            const std::string tb = e.b >= 0 ? singleTypeOf(e.b) : std::string();
            const std::string tr = singleTypeOf(idx);
            const TKind ca = parseTypeName(ta).kind, cb = parseTypeName(tb).kind, cr = parseTypeName(tr).kind;
            if ((op == BinOp::And || op == BinOp::Or) && ta == "bool" && tb == "bool") {
                TVal simp;
                if (trySimplifyBoolBinary(idx, e, simp)) return simp;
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
                    // 整除/取余按操作数自身类型直算（规范：结果与操作数同类型；异类型 exprcheck
                    // 已报"类型不同"，此处兜底同报）：自身宽度 sdiv/srem，不升宽不回截
                    // （原 i64 除 + sext→i128→trunc 往返纯恒等噪声）。
                    if ((!lt.typeName.empty() && !rt2.typeName.empty() && lt.typeName != rt2.typeName) ||
                        (!lt.typeName.empty() && !tr.empty() && lt.typeName != tr))
                        throw std::runtime_error("类型不同");
                    // i128 除法在 x86-64 上是 __divti3 库调用（链接行不带 libgcc），保留回退桩。
                    if (lt.ty == "i128" || rt2.ty == "i128") {
                        return packFallback(op == BinOp::DivInt ? 3 : 5);
                    }
                    const char* iop = op == BinOp::DivInt ? "sdiv" : "srem";
                    const std::string wty = tyForInfo(rinfo);
                    const std::string av = castIntTo(lt.v, lt.ty, wty), bv = castIntTo(rt2.v, rt2.ty, wty);
                    res = fresh();
                    line(res + " = " + std::string(iop) + " " + wty + " " + av + ", " + bv);
                    return makeNativeT(rinfo, res);
                } else {
                    // 加/减/乘按操作数自身类型直算（规范：运算两侧必须同类型）。
                    if ((!lt.typeName.empty() && !rt2.typeName.empty() && lt.typeName != rt2.typeName) ||
                        (!lt.typeName.empty() && !tr.empty() && lt.typeName != tr))
                        throw std::runtime_error("类型不同");
                    const char* iop = op == BinOp::Add ? "add nsw" : op == BinOp::Sub ? "sub nsw" : "mul nsw";
                    const std::string wty = tyForInfo(rinfo);
                    const std::string av = castIntTo(lt.v, lt.ty, wty), bv = castIntTo(rt2.v, rt2.ty, wty);
                    res = fresh();
                    line(res + " = " + std::string(iop) + " " + wty + " " + av + ", " + bv);
                    return makeNativeT(rinfo, res);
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
                if (floatArith && lt.typeName == rt2.typeName && lt.typeName == tr && lt.ty == rt2.ty) {
                    // 浮点同类型直算：自身宽度运算，不升宽到 double 再回截（混合 int/float 的
                    // 除法结果类型 float-64 仍走下方 double 路，属规范定义行为）。
                    const std::string r = fresh();
                    line(r + " = " + std::string(fop) + " " + lt.ty + " " + lt.v + ", " + rt2.v);
                    return makeNativeT(rinfo, r);
                }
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
            TVal simp;
            if (trySimplifyBoolCompare(idx, e, simp)) return simp;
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
                if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Int && cb2 == TKind::Int) {
                    // 同类型直比：两侧类型完全一致（种类+宽度+进制，异类型 exprcheck 已报"类型不同"），
                    // 按操作数自身宽度 icmp，不升宽到 i128（原 i128OfT 升宽链全是恒等噪声）。
                    if (!a.typeName.empty() && !b.typeName.empty() && a.typeName != b.typeName)
                        throw std::runtime_error("类型不同");
                    const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                    const std::string wty = tyForInfo(infoForType(a.typeName));
                    const std::string av = castIntTo(a.v, a.ty, wty), bv = castIntTo(b.v, b.ty, wty);
                    t = fresh();
                    line(t + " = icmp " + std::string(pred) + " " + wty + " " + av + ", " + bv);
                } else if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Bool && cb2 == TKind::Bool && (code == 0 || code == 1)) {
                    // 布尔等值直比 i1（大小比较 exprcheck 已报"布尔不能比大小"，不到此处）
                    const char* pred = code == 0 ? "eq" : "ne";
                    t = fresh();
                    line(t + " = icmp " + std::string(pred) + " i1 " + a.v + ", " + b.v);
                } else if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Float && cb2 == TKind::Float) {
                    // 浮点同类型直比：同宽度同进制（异宽 exprcheck 已报错），按操作数自身宽度 fcmp，不升宽到 double。
                    if (!a.typeName.empty() && !b.typeName.empty() && a.typeName != b.typeName)
                        throw std::runtime_error("类型不同");
                    const std::string wty = tyForInfo(infoForType(a.typeName));
                    const std::string ad = castFloatTo(a.v, a.ty, wty), bd = castFloatTo(b.v, b.ty, wty);
                    // 单对直比，禁一律三路展开：按运算符直发单个 fcmp 谓词（与 clang 对
                    // ==/!=/</>/<=/>= 的映射一致：oeq/une/olt/ogt/ole/oge，NaN 参与时仅 != 为真）。
                    // 原三路序（olt+oeq+select 求 ord 再 icmp）在 -O0 下无优化遍回收，一次比较
                    // 膨胀为两发 fcmp+select 链（浮点除循环例每轮多 11 条指令），且 NaN 被误判为
                    // 大于一切（ord 默认取 1）。链式比较每对直发后由 acc 的 and 串联，不需 ord。
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = fresh();
                    line(t + " = fcmp " + std::string(fpred) + " " + wty + " " + ad + ", " + bd);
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

    }  // namespace detail
}  // namespace rp::cli
