#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "ValueEmitter.h"
#include "StrCompare.h"
#include <stdexcept>

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {



        // ---- 布尔表达式化简器 ----
        // 集中处理 &&/|| 的字面量恒等与湮灭、纯表达式重复/互补消除、布尔与字面量比较:
        // 按短路求值义务决定被化简操作数的发射——恒等类保留所取操作数的一次发射, 湮灭类先发射
        // 被丢弃侧(其副作用是语义的一部分), 短路决定类不发射被跳过的操作数; 字面量无副作用,
        // 跳过不改变快照事实。双重否定在 emitValueTUnary 就地处理(操作数本就只求值一次)。
        bool EmitterCore::boolLiteralOf(int idx, bool& out, int depth) const {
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

        bool EmitterCore::boolExprPure(int idx, int depth) const {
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

        bool EmitterCore::boolExprStructEq(int x, int y, int depth) const {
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

        TVal ValueEmitter::asBoolT(const TVal& t, int exprIdx) {
            if (t.kind == CellKind::Bool) return t;
            std::string c = truthyT(t, exprIdx);
            if (c.empty()) c = truthyExpr(exprIdx, em_.dynGone<std::string>("packToDyn"));
            return makeBoolT(c);
        }

        TVal ValueEmitter::negateBoolT(const TVal& t, int exprIdx) {
            std::string c = truthyT(t, exprIdx);
            if (c.empty()) c = truthyExpr(exprIdx, em_.dynGone<std::string>("packToDyn"));
            const std::string nc = em_.fresh();
            em_.line(nc + " = xor i1 " + c + ", true");
            return makeBoolT(nc);
        }

        bool ValueEmitter::trySimplifyBoolBinary(int idx, const Expr& e, TVal& out) {
            const BinOp op = (BinOp)e.op;
            if (op != BinOp::And && op != BinOp::Or) return false;
            if (e.a < 0 || e.b < 0) return false;
            if (em_.singleTypeOf(e.a) != "bool" || em_.singleTypeOf(e.b) != "bool" || em_.singleTypeOf(idx) != "bool") return false;
            const auto emitSide = [&](int side) -> TVal { return asBoolT(emitValueT(side), side); };
            bool lv = false, rv = false;
            const bool lLit = em_.boolLiteralOf(e.a, lv, 0);
            const bool rLit = em_.boolLiteralOf(e.b, rv, 0);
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
            if (em_.boolExprPure(e.a, 0) && em_.boolExprStructEq(e.a, e.b, 0)) { out = emitSide(e.a); return true; }
            const auto isNotOf = [&](int side, int base) -> bool {
                if (side < 0 || side >= (int)em_.pf->exprs.size()) return false;
                const Expr& se = em_.pf->exprs[(size_t)side];
                return se.kind == ExprKind::Unary && (UnOp)se.op == UnOp::Not && se.a >= 0 &&
                       em_.boolExprStructEq(se.a, base, 0);
            };
            const char* compV = op == BinOp::And ? "false" : "true";
            if (em_.boolExprPure(e.a, 0) && isNotOf(e.b, e.a)) { (void)emitValueT(e.a); out = makeBoolT(compV); return true; }
            if (em_.boolExprPure(e.b, 0) && isNotOf(e.a, e.b)) { (void)emitValueT(e.b); out = makeBoolT(compV); return true; }
            return false;
        }

        bool ValueEmitter::trySimplifyBoolCompare(int idx, const Expr& e, TVal& out) {
            if (em_.singleTypeOf(idx) != "bool") return false;
            if (e.args.size() != 2 || e.ops.size() != 1) return false;
            const int code = e.ops[0];  // CmpOp: 0=Eq, 1=Ne, 其余大小比较不化简
            if (code != 0 && code != 1) return false;
            int other = -1;
            bool lit = false;
            if (em_.boolLiteralOf(e.args[0], lit, 0) && em_.singleTypeOf(e.args[1]) == "bool") other = e.args[1];
            else if (em_.boolLiteralOf(e.args[1], lit, 0) && em_.singleTypeOf(e.args[0]) == "bool") other = e.args[0];
            else return false;
            TVal t = asBoolT(emitValueT(other), other);
            // x==true / x!=false 为恒等, x==false / x!=true 为取反(操作数同只求值一次)
            const bool wantNeg = (lit == (code == 1));
            out = wantNeg ? negateBoolT(t, other) : t;
            return true;
        }

        TVal ValueEmitter::emitBinaryT(int idx, const Expr& e) {
            const BinOp op = (BinOp)e.op;
            const std::string ta = em_.singleTypeOf(e.a);
            const std::string tb = e.b >= 0 ? em_.singleTypeOf(e.b) : std::string();
            const std::string tr = em_.singleTypeOf(idx);
            const TKind ca = parseTypeName(ta).kind, cb = parseTypeName(tb).kind, cr = parseTypeName(tr).kind;
            if ((op == BinOp::And || op == BinOp::Or) && ta == "bool" && tb == "bool") {
                TVal simp;
                if (trySimplifyBoolBinary(idx, e, simp)) return simp;
                TVal lt = emitValueT(e.a);
                std::string lc = truthyT(lt, e.a);
                if (lc.empty()) lc = truthyExpr(e.a, em_.dynGone<std::string>("packToDyn"));
                const std::string Lrhs = em_.freshLabel(), Lshort = em_.freshLabel(), Ljoin = em_.freshLabel();
                if (op == BinOp::And) em_.brIf(lc, Lrhs, Lshort);
                else em_.brIf(lc, Lshort, Lrhs);
                em_.block(Lshort);
                const std::string predShort = em_.curBlock;
                em_.br(Ljoin);
                const CellFacts snapPreRhs = em_.snapFacts();
                em_.block(Lrhs);
                TVal rt2 = emitValueT(e.b);
                std::string rc = truthyT(rt2, e.b);
                if (rc.empty()) rc = truthyExpr(e.b, em_.dynGone<std::string>("packToDyn"));
                const CellFacts snapPostRhs = em_.snapFacts();
                const std::string predRhs = em_.curBlock;
                em_.br(Ljoin);
                em_.block(Ljoin);
                em_.restoreFacts(em_.mergeFacts(snapPreRhs, snapPostRhs));
                const std::string res = em_.fresh();
                const std::string shortV = op == BinOp::And ? "false" : "true";
                em_.line(res + " = phi i1 [ " + shortV + ", %" + predShort + " ], [ " + rc + ", %" + predRhs + " ]");
                return makeBoolT(res);
            }
            long long constK = 0;
            const bool intArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                   op == BinOp::DivInt || op == BinOp::Mod) &&
                                  ca == TKind::Int && cb == TKind::Int && cr == TKind::Int && em_.isPlainNativeType(tr);
            const bool floatArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                     op == BinOp::DivReal) &&
                                    ca == TKind::Float && cb == TKind::Float && cr == TKind::Float && em_.isPlainNativeType(tr);
            const bool divRealMixed = op == BinOp::DivReal && cr == TKind::Float && em_.isPlainNativeType(tr) &&
                                      ((ca == TKind::Int || ca == TKind::Float) && (cb == TKind::Int || cb == TKind::Float)) &&
                                      !(ca == TKind::Float && cb == TKind::Float);
            const bool strConcat = op == BinOp::Add && ta == "string" && tb == "string" && tr == "string";
            const bool bytesConcat = op == BinOp::Add && ta == "bytes" && tb == "bytes" && tr == "bytes";
            const bool appendStr = op == BinOp::Append && ta == "string" && tb == "string" && tr == "string";
            const bool appendBytes = op == BinOp::Append && ta == "bytes" && tb == "bytes" && tr == "bytes";
            const bool intPow = op == BinOp::Pow && ca == TKind::Int && cb == TKind::Int && cr == TKind::Int &&
                                em_.isPlainNativeType(tr) && em_.constIntOf(e.b, constK) && constK >= 0 && constK <= 32;
            const bool shiftConst = (op == BinOp::ShiftL || op == BinOp::ShiftR) && ca == TKind::Int && cb == TKind::Int &&
                                    cr == TKind::Int && em_.isPlainNativeType(tr) && em_.isPlainNativeType(ta) &&
                                    em_.constIntOf(e.b, constK) && constK >= 0 && constK <= 18;
            if (!intArith && !floatArith && !divRealMixed && !strConcat && !bytesConcat &&
                !appendStr && !appendBytes && !intPow && !shiftConst)
                return em_.dynGone<TVal>("makeDynT");
            TVal lt = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
            TVal rt2 = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
            const auto packFallback = [&](int code) -> TVal {
                const std::string r = ValueEmitter(em_).binopCall(code, em_.dynGone<std::string>("packToDyn"), em_.dynGone<std::string>("packToDyn"), op == BinOp::ShiftL || op == BinOp::ShiftR ? em_.shiftBase(e.a) : 0);
                return em_.dynGone<TVal>("makeDynT");
            };
            if (intArith || intPow || shiftConst) {
                if (lt.isDyn() || rt2.isDyn() || parseTypeName(lt.typeName).kind != TKind::Int || parseTypeName(rt2.typeName).kind != TKind::Int)
                    return packFallback(op == BinOp::Add ? 0 : op == BinOp::Sub ? 1 : op == BinOp::Mul ? 2 : op == BinOp::DivInt ? 3 : op == BinOp::Mod ? 5 : op == BinOp::Pow ? 6 : op == BinOp::ShiftL ? 9 : 10);
                const CellInfo rinfo = em_.infoForType(tr);
                const std::string rty = KindsEmitter(em_).tyForInfo(rinfo);
                std::string res;
                if (intPow) {
                    res = "1";
                    for (long long i = 0; i < constK; ++i) {
                        const std::string m = em_.fresh();
                        em_.line(m + " = mul nsw i128 " + res + ", " + i128OfT(lt));
                        res = m;
                    }
                } else if (shiftConst) {
                    long long base10 = 1;
                    for (long long i = 0; i < constK; ++i) base10 *= 10;
                    const std::string x128 = i128OfT(lt);
                    const std::string m = em_.fresh();
                    if (op == BinOp::ShiftL) em_.line(m + " = mul nsw i128 " + x128 + ", " + std::to_string(base10));
                    else em_.line(m + " = sdiv i128 " + x128 + ", " + std::to_string(base10));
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
                    const std::string wty = KindsEmitter(em_).tyForInfo(rinfo);
                    const std::string av = castIntTo(lt.v, lt.ty, wty), bv = castIntTo(rt2.v, rt2.ty, wty);
                    res = em_.fresh();
                    em_.line(res + " = " + std::string(iop) + " " + wty + " " + av + ", " + bv);
                    TVal rtv = makeNativeT(rinfo, res);
                    // 界归约传播：左操作数已知非负（modBound 事实或非负字面量）且除数为正常量时，
                    // 取余结果 ∈[0,K)、整除结果 ∈[0,左操作数界)，登记供小整数直打判定
                    long long kK = 0;
                    const bool lhsNonNeg = lt.modBound > 0 ||
                        (!lt.v.empty() && lt.v[0] != '%' && lt.v[0] != '-');
                    if (lhsNonNeg && em_.constIntOf(e.b, kK) && kK > 0) {
                        if (op == BinOp::Mod) rtv.modBound = kK;
                        else if (lt.modBound > 0) rtv.modBound = lt.modBound;
                    }
                    // absBound 传播：|取余| < |除数| 且 <= |左值|；|整除| <= |左值|（非零整数除数）
                    if (em_.constIntOf(e.b, kK) && kK != 0 && kK >= -100000000 && kK <= 100000000) {
                        const long long kc = kK < 0 ? -kK : kK;
                        if (op == BinOp::Mod) {
                            long long cand = kc - 1;
                            if (lt.absBound > 0 && lt.absBound < cand) cand = lt.absBound;
                            rtv.absBound = cand;
                        } else {
                            rtv.absBound = lt.absBound;
                        }
                    }
                    return rtv;
                } else {
                    // 加/减/乘按操作数自身类型直算（规范：运算两侧必须同类型）。
                    if ((!lt.typeName.empty() && !rt2.typeName.empty() && lt.typeName != rt2.typeName) ||
                        (!lt.typeName.empty() && !tr.empty() && lt.typeName != tr))
                        throw std::runtime_error("类型不同");
                    const char* iop = op == BinOp::Add ? "add nsw" : op == BinOp::Sub ? "sub nsw" : "mul nsw";
                    const std::string wty = KindsEmitter(em_).tyForInfo(rinfo);
                    const std::string av = castIntTo(lt.v, lt.ty, wty), bv = castIntTo(rt2.v, rt2.ty, wty);
                    res = em_.fresh();
                    em_.line(res + " = " + std::string(iop) + " " + wty + " " + av + ", " + bv);
                    { TVal r = makeNativeT(rinfo, res);
                      // absBound 对称传播（加/减取两界和、乘取两界积；超限或任一侧未知即未知，0=未知）
                      if (lt.absBound > 0 && rt2.absBound > 0) {
                          const __int128 cand = (op == BinOp::Mul)
                              ? (__int128)lt.absBound * rt2.absBound
                              : (__int128)lt.absBound + rt2.absBound;
                          if (cand <= 99999999) r.absBound = (long long)cand;
                      }
                      // 区间传播（加/减/乘精确 [lo,hi]，__int128 中间量；结果域超 +-4e18 或任一侧未知即弃，防 nsw 溢出误证）
                      if (lt.ivKnown && rt2.ivKnown) {
                          __int128 rlo = 0, rhi = 0;
                          if (op == BinOp::Add) { rlo = (__int128)lt.ivLo + rt2.ivLo; rhi = (__int128)lt.ivHi + rt2.ivHi; }
                          else if (op == BinOp::Sub) { rlo = (__int128)lt.ivLo - rt2.ivHi; rhi = (__int128)lt.ivHi - rt2.ivLo; }
                          else {
                              const __int128 ps[4] = {(__int128)lt.ivLo * rt2.ivLo, (__int128)lt.ivLo * rt2.ivHi, (__int128)lt.ivHi * rt2.ivLo, (__int128)lt.ivHi * rt2.ivHi};
                              rlo = rhi = ps[0];
                              for (const __int128 pv : ps) { if (pv < rlo) rlo = pv; if (pv > rhi) rhi = pv; }
                          }
                          const __int128 LIM = (__int128)4000000000000000000LL;
                          if (rlo >= -LIM && rhi <= LIM) {
                              r.ivKnown = true; r.ivLo = (long long)rlo; r.ivHi = (long long)rhi;
                              if (r.ivLo >= 0) r.modBound = r.ivHi + 1;  // 非负区间同步登记 modBound（大档判定用）
                              const __int128 am = (rlo < 0 && -rlo > rhi) ? -rlo : rhi;
                              if (am <= 99999999 && (r.absBound == 0 || am < r.absBound)) r.absBound = (long long)am;  // 区间收紧对称界
                          }
                      }
                      return r; }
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
                const CellInfo rinfo = em_.infoForType(tr);
                if (KindsEmitter(em_).tyForInfo(rinfo) == "double") {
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
                                e.b >= 0 && e.b < (int)em_.pf->exprs.size() ? em_.pf->exprs[(size_t)e.b].location : e.location,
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
                const auto pow2ExpOf = [](const TVal& t, long long& e2) -> bool {
                    if (t.isDyn() || t.v.empty() || t.v[0] == '%') return false;
                    if (t.ty != "double" && t.ty != "float" && t.ty != "i32" && t.ty != "i64" && t.ty != "i128") return false;
                    char* endp = nullptr;
                    const double dv = std::strtod(t.v.c_str(), &endp);
                    if (endp != t.v.c_str() + t.v.size() || !std::isfinite(dv) || dv <= 0) return false;
                    int fe = 0;
                    if (std::frexp(dv, &fe) != 0.5) return false;
                    e2 = fe - 1;
                    return e2 >= -30 && e2 <= 30;
                };
                const auto attachFint = [](TVal& res, const TVal& base, long long dExp) {
                    if (!base.fintKnown || res.ty != "double" || res.v.empty() || res.v[0] != '%') return;
                    res.fintKnown = true;
                    res.fintExp2 = base.fintExp2 + dExp;
                    res.fintSrc = base.fintSrc;
                    res.fintSrcTy = base.fintSrcTy;
                    res.fintLo = base.fintLo;
                    res.fintHi = base.fintHi;
                };
                const char* fop = op == BinOp::Add ? "fadd" : op == BinOp::Sub ? "fsub" : op == BinOp::Mul ? "fmul" : "fdiv";
                if (floatArith && lt.typeName == rt2.typeName && lt.typeName == tr && lt.ty == rt2.ty) {
                    // 浮点同类型直算：自身宽度运算，不升宽到 double 再回截（混合 int/float 的
                    // 除法结果类型 float-64 仍走下方 double 路，属规范定义行为）。
                    const std::string r = em_.fresh();
                    em_.line(r + " = " + std::string(fop) + " " + lt.ty + " " + lt.v + ", " + rt2.v);
                    TVal res = makeNativeT(rinfo, r);
                    if (op == BinOp::Mul) { long long e2 = 0; if (pow2ExpOf(rt2, e2)) attachFint(res, lt, e2); else if (pow2ExpOf(lt, e2)) attachFint(res, rt2, e2); }
                    else if (op == BinOp::DivReal) { long long e2 = 0; if (pow2ExpOf(rt2, e2)) attachFint(res, lt, -e2); }
                    return res;
                }
                const std::string r = em_.fresh();
                em_.line(r + " = " + std::string(fop) + " double " + f64OfT(lt) + ", " + f64OfT(rt2));
                TVal res = makeNativeT(rinfo, castFloatTo(r, "double", KindsEmitter(em_).tyForInfo(rinfo)));
                if (op == BinOp::Mul) { long long e2 = 0; if (pow2ExpOf(rt2, e2)) attachFint(res, lt, e2); else if (pow2ExpOf(lt, e2)) attachFint(res, rt2, e2); }
                else if (op == BinOp::DivReal) { long long e2 = 0; if (pow2ExpOf(rt2, e2)) attachFint(res, lt, -e2); }
                return res;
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
            return em_.dynGone<TVal>("makeDynT");
        }

        TVal ValueEmitter::emitCompareT(int idx, const Expr& e) {
            TVal simp;
            if (trySimplifyBoolCompare(idx, e, simp)) return simp;
            StrCompareEmitter strCmp(em_);
            { TVal decided; if (strCmp.tryEmitDecidable(idx, e, decided)) return decided; }
            if (e.args.empty()) return em_.dynGone<TVal>("makeDynT");
            if (e.typeSet.size() != 1) return em_.dynGone<TVal>("makeDynT");
            std::vector<TVal> vals;
            for (const int ai : e.args) {
                const std::string tn = em_.singleTypeOf(ai);
                const TKind c = parseTypeName(tn).kind;
                if (tn.empty() || !(c == TKind::Int || c == TKind::Float || c == TKind::Bool || tn == "string" || tn == "bytes"))
                    return em_.dynGone<TVal>("makeDynT");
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
                    const std::string wty = KindsEmitter(em_).tyForInfo(em_.infoForType(a.typeName));
                    const std::string av = castIntTo(a.v, a.ty, wty), bv = castIntTo(b.v, b.ty, wty);
                    t = em_.fresh();
                    em_.line(t + " = icmp " + std::string(pred) + " " + wty + " " + av + ", " + bv);
                } else if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Bool && cb2 == TKind::Bool && (code == 0 || code == 1)) {
                    // 布尔等值直比 i1（大小比较 exprcheck 已报"布尔不能比大小"，不到此处）
                    const char* pred = code == 0 ? "eq" : "ne";
                    t = em_.fresh();
                    em_.line(t + " = icmp " + std::string(pred) + " i1 " + a.v + ", " + b.v);
                } else if (!a.isDyn() && !b.isDyn() && ca2 == TKind::Float && cb2 == TKind::Float) {
                    // 浮点同类型直比：同宽度同进制（异宽 exprcheck 已报错），按操作数自身宽度 fcmp，不升宽到 double。
                    if (!a.typeName.empty() && !b.typeName.empty() && a.typeName != b.typeName)
                        throw std::runtime_error("类型不同");
                    const std::string wty = KindsEmitter(em_).tyForInfo(em_.infoForType(a.typeName));
                    const std::string ad = castFloatTo(a.v, a.ty, wty), bd = castFloatTo(b.v, b.ty, wty);
                    // 单对直比，禁一律三路展开：按运算符直发单个 fcmp 谓词（与 clang 对
                    // ==/!=/</>/<=/>= 的映射一致：oeq/une/olt/ogt/ole/oge，NaN 参与时仅 != 为真）。
                    // 原三路序（olt+oeq+select 求 ord 再 icmp）在 -O0 下无优化遍回收，一次比较
                    // 膨胀为两发 fcmp+select 链（浮点除循环例每轮多 11 条指令），且 NaN 被误判为
                    // 大于一切（ord 默认取 1）。链式比较每对直发后由 acc 的 and 串联，不需 ord。
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = em_.fresh();
                    em_.line(t + " = fcmp " + std::string(fpred) + " " + wty + " " + ad + ", " + bd);
                } else if (!a.isDyn() && !b.isDyn() &&
                           (a.kind == CellKind::Str || a.kind == CellKind::Bytes) && a.kind == b.kind) {
                    if (!strCmp.emitCompare(a, e.args[i], b, e.args[i + 1], code, t)) {
                        t = em_.fresh();
                        em_.dynGone<void>("dyn-line-emit");
                    }
                } else {
                    t = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                }
                if (acc.empty()) acc = t;
                else {
                    const std::string na = em_.fresh();
                    em_.line(na + " = and i1 " + acc + ", " + t);
                    acc = na;
                }
            }
            if (acc.empty()) return makeBoolT("true");
            return makeBoolT(acc);
        }

    }  // namespace detail
}  // namespace rp::cli
