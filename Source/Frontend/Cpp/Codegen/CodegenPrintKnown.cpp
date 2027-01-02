#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>
#include <climits>
#include <cmath>
#include "CodegenPrintKnownInternal.h"

// 编译期可确定打印值求值（KnownPrintVal 助手；声明在 CodegenPrintKnownInternal.h，
// 原在 CodegenStmtPrintTyped.cpp 匿名命名空间）。

namespace rp::cli {
    namespace detail {

        bool parseKnownI64(const std::string& txt, long long& out) {
            if (txt.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (txt[0] == '-') { neg = true; i = 1; }
            if (i >= txt.size()) return false;
            const unsigned long long limit = neg ? (unsigned long long)LLONG_MAX + 1ULL : (unsigned long long)LLONG_MAX;
            unsigned __int128 mag = 0;
            for (; i < txt.size(); ++i) {
                if (txt[i] < '0' || txt[i] > '9') return false;
                mag = mag * 10 + (unsigned)(txt[i] - '0');
                if (mag > limit) return false;
            }
            if (neg) out = (mag == (unsigned long long)LLONG_MAX + 1ULL) ? LLONG_MIN : -(long long)mag;
            else out = (long long)mag;
            return true;
        }

        bool knownSetInt(KnownPrintVal& out, __int128 v) {
            if (v < (__int128)LLONG_MIN || v > (__int128)LLONG_MAX) return false;
            out.kind = 1;
            out.iv = (long long)v;
            out.intFits = true;
            out.intText = std::to_string(out.iv);
            return true;
        }

        bool knownToDouble(const KnownPrintVal& v, double& d) {
            if (v.kind == 1 && v.intFits) { d = (double)v.iv; return true; }
            if (v.kind == 2) { d = v.fv; return true; }
            return false;
        }

        bool evalKnownPrint(Emitter& em, int ei, int depth, KnownPrintVal& out) {
            if (ei < 0 || ei >= (int)em.pf->exprs.size() || depth > 100) return false;
            const Expr& e = em.pf->exprs[(size_t)ei];
            if (e.kind == ExprKind::Literal || (e.kind == ExprKind::Call && e.foldedBasic)) {
                switch (e.basicKind) {
                    case BasicKind::Int:
                        out.kind = 1; out.intText = e.intText;
                        out.intFits = parseKnownI64(e.intText, out.iv);
                        return true;
                    case BasicKind::Float: out.kind = 2; out.fv = e.floatValue; return true;
                    case BasicKind::Bool: out.kind = 3; out.bv = e.boolValue; return true;
                    case BasicKind::String: out.kind = 4; out.sv = e.textValue; return true;
                    default: return false;
                }
            }
            if (e.kind == ExprKind::Name) {
                const std::string ptr = ValueEmitter(em).addrOfName(e);
                if (!ptr.empty() && ptr[0] == '@') {
                    KindsEmitter(em).computeKinds();
                    const auto it = em.constCellBySym.find(Emitter::stripCopySuffix(ptr.substr(1)));
                    if (it != em.constCellBySym.end()) {
                        const Emitter::ConstCellVal& c = it->second;
                        switch (c.bk) {
                            case BasicKind::Int:
                                out.kind = 1; out.intText = c.intText;
                                out.intFits = parseKnownI64(c.intText, out.iv);
                                return true;
                            case BasicKind::Float: out.kind = 2; out.fv = c.floatValue; return true;
                            case BasicKind::Bool: out.kind = 3; out.bv = c.boolValue; return true;
                            case BasicKind::String: out.kind = 4; out.sv = c.text; return true;
                            default: return false;
                        }
                    }
                    return false;
                }
                const auto rk = resolveName(e, em.fileId);
                if (!rk.second.empty()) {
                    const auto it = em.constIntByKey.find(rk.second);
                    if (it != em.constIntByKey.end()) {
                        out.kind = 1; out.iv = it->second; out.intFits = true;
                        out.intText = std::to_string(out.iv);
                        return true;
                    }
                }
                return false;
            }
            if (e.kind == ExprKind::Unary) {
                KnownPrintVal a;
                if (!evalKnownPrint(em, e.a, depth + 1, a)) return false;
                const UnOp op = (UnOp)e.op;
                if (op == UnOp::Not && a.kind == 3) { out.kind = 3; out.bv = !a.bv; return true; }
                if (op == UnOp::Neg && a.kind == 1 && a.intFits) return knownSetInt(out, -(__int128)a.iv);
                if (op == UnOp::Neg && a.kind == 2) { out.kind = 2; out.fv = -a.fv; return true; }
                return false;
            }
            if (e.kind == ExprKind::Binary) {
                const BinOp op = (BinOp)e.op;
                KnownPrintVal a, b;
                if (!evalKnownPrint(em, e.a, depth + 1, a)) return false;
                long long shiftCnt = 1;
                const bool isShift = (op == BinOp::ShiftL || op == BinOp::ShiftR);
                if (isShift && e.b < 0) {
                    // 无右操作数形态：默认移 1 位
                } else {
                    if (!evalKnownPrint(em, e.b, depth + 1, b)) return false;
                    if (isShift) {
                        if (b.kind != 1 || !b.intFits || b.iv < 0 || b.iv > 62) return false;
                        shiftCnt = b.iv;
                    }
                }
                double da = 0.0, db = 0.0;
                const bool bothInt = a.kind == 1 && a.intFits && b.kind == 1 && b.intFits;
                switch (op) {
                    case BinOp::Add:
                        if (a.kind == 4 && b.kind == 4) { out.kind = 4; out.sv = a.sv + b.sv; return true; }
                        if (bothInt) return knownSetInt(out, (__int128)a.iv + b.iv);
                        if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da + db; return true; }
                        return false;
                    case BinOp::Sub:
                        if (bothInt) return knownSetInt(out, (__int128)a.iv - b.iv);
                        if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da - db; return true; }
                        return false;
                    case BinOp::Mul:
                        if (bothInt) return knownSetInt(out, (__int128)a.iv * b.iv);
                        if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da * db; return true; }
                        return false;
                    case BinOp::DivReal:
                        if (knownToDouble(a, da) && knownToDouble(b, db) && db != 0.0) { out.kind = 2; out.fv = da / db; return true; }
                        return false;
                    case BinOp::DivInt:
                        if (bothInt && b.iv != 0 && !(a.iv == LLONG_MIN && b.iv == -1)) return knownSetInt(out, (__int128)(a.iv / b.iv));
                        return false;
                    case BinOp::Mod:
                        if (bothInt && b.iv != 0 && !(a.iv == LLONG_MIN && b.iv == -1)) return knownSetInt(out, (__int128)(a.iv % b.iv));
                        return false;
                    case BinOp::Pow:
                        if (bothInt && b.iv >= 0) {
                            if (b.iv > 64 && a.iv != 0 && a.iv != 1 && a.iv != -1) return false;
                            __int128 r = 1;
                            for (long long i = 0; i < b.iv; ++i) {
                                r *= (__int128)a.iv;
                                if (r < (__int128)LLONG_MIN || r > (__int128)LLONG_MAX) return false;
                            }
                            return knownSetInt(out, r);
                        }
                        if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = std::pow(da, db); return true; }
                        return false;
                    case BinOp::ShiftL:
                        if (a.kind == 1 && a.intFits) return knownSetInt(out, (__int128)a.iv * ((__int128)1 << (unsigned)shiftCnt));
                        return false;
                    case BinOp::ShiftR:
                        if (a.kind == 1 && a.intFits) return knownSetInt(out, (__int128)(a.iv >> (unsigned)shiftCnt));
                        return false;
                    case BinOp::And:
                        if (a.kind == 3 && b.kind == 3) { out.kind = 3; out.bv = a.bv && b.bv; return true; }
                        return false;
                    case BinOp::Or:
                        if (a.kind == 3 && b.kind == 3) { out.kind = 3; out.bv = a.bv || b.bv; return true; }
                        return false;
                    default: return false;
                }
            }
            if (e.kind == ExprKind::Compare) {
                if (e.args.size() < 2 || e.ops.size() != e.args.size() - 1) return false;
                std::vector<KnownPrintVal> vs;
                for (const int ai : e.args) {
                    KnownPrintVal v;
                    if (!evalKnownPrint(em, ai, depth + 1, v)) return false;
                    vs.push_back(v);
                }
                bool all = true;
                for (size_t i = 0; i + 1 < vs.size(); ++i) {
                    const KnownPrintVal& x = vs[i];
                    const KnownPrintVal& y = vs[i + 1];
                    const CmpOp cop = (CmpOp)e.ops[i];
                    bool r = false;
                    double dx = 0.0, dy = 0.0;
                    if (knownToDouble(x, dx) && knownToDouble(y, dy) && (x.kind == 1 || x.kind == 2) && (y.kind == 1 || y.kind == 2)) {
                        const bool bothFitInt = x.kind == 1 && x.intFits && y.kind == 1 && y.intFits;
                        const int cmp = bothFitInt ? (x.iv < y.iv ? -1 : (x.iv > y.iv ? 1 : 0))
                                                   : (dx < dy ? -1 : (dx > dy ? 1 : 0));
                        // NaN 参与任一比较为假（IEEE 口径，与 IR fcmp 的默认假一致近似）
                        const bool nanCmp = bothFitInt ? false : (dx != dx || dy != dy);
                        if (nanCmp) r = false;
                        else switch (cop) {
                            case CmpOp::Eq: r = cmp == 0; break;
                            case CmpOp::Ne: r = cmp != 0; break;
                            case CmpOp::Lt: r = cmp < 0; break;
                            case CmpOp::Gt: r = cmp > 0; break;
                            case CmpOp::Le: r = cmp <= 0; break;
                            case CmpOp::Ge: r = cmp >= 0; break;
                        }
                    } else if (x.kind == 4 && y.kind == 4) {
                        const int cmp = x.sv.compare(y.sv);
                        switch (cop) {
                            case CmpOp::Eq: r = cmp == 0; break;
                            case CmpOp::Ne: r = cmp != 0; break;
                            case CmpOp::Lt: r = cmp < 0; break;
                            case CmpOp::Gt: r = cmp > 0; break;
                            case CmpOp::Le: r = cmp <= 0; break;
                            case CmpOp::Ge: r = cmp >= 0; break;
                        }
                    } else if (x.kind == 3 && y.kind == 3 && (cop == CmpOp::Eq || cop == CmpOp::Ne)) {
                        r = (cop == CmpOp::Eq) ? (x.bv == y.bv) : (x.bv != y.bv);
                    } else return false;
                    if (!r) all = false;
                }
                out.kind = 3; out.bv = all;
                return true;
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
