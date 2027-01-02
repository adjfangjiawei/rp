#pragma once
// 字面量解析与已知序列运算（自 ExprCheckInternal.h 拆出）：literalTypeOf/parseLit*/
// intRangeOf 与 fromBytes/concatSeqs/repeatSeq。
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

#include "ExprCheckEnv.h"

namespace rp::modules {
    namespace exprcheck {

        inline TypeSet literalTypeOf(const Expr& e) {
            if (!e.basicType.empty()) return setOf1(normalizeTypeName(e.basicType));
            switch (e.basicKind) {
                case BasicKind::Bool: return setOf1("bool");
                case BasicKind::Int: return setOf1("int-64");
                case BasicKind::Float: return setOf1("float-64");
                case BasicKind::String: return setOf1("string");
                case BasicKind::Bytes: return setOf1("bytes");
                default: return setOf1("none");
            }
        }

        inline bool isLiteralZero(const Expr& e) {
            return e.kind == ExprKind::Literal &&
                   ((e.basicKind == BasicKind::Int && e.intText == "0") ||
                    (e.basicKind == BasicKind::Float && e.floatValue == 0.0));
        }

        inline bool literalIntInRange(const Expr& e, long long lo, long long hi) {
            // intText 为规范十进制串；超出 i64 直接判界外
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return true;
            const std::string& t = e.intText;
            size_t i = 0;
            bool neg = false;
            if (!t.empty() && t[0] == '-') { neg = true; i = 1; }
            __int128 v = 0;
            for (; i < t.size(); ++i) {
                v = v * 10 + (t[i] - '0');
                if (v > (__int128)4e18) return false;
            }
            const long long sv = neg ? -(long long)v : (long long)v;
            return sv >= lo && sv <= hi;
        }

        inline bool parseLitInt(const Expr& e, long long& out) {
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            const std::string& t = e.intText;
            if (t.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (t[0] == '-') { neg = true; i = 1; if (t.size() == 1) return false; }
            unsigned long long v = 0;
            for (; i < t.size(); ++i) {
                if (t[i] < '0' || t[i] > '9') return false;
                v = v * 10 + (unsigned long long)(t[i] - '0');
                if (v > 4000000000000000000ULL) return false;
            }
            out = neg ? -(long long)v : (long long)v;
            return true;
        }

        inline bool parseLitI128(const Expr& e, __int128& out) {
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            const std::string& t = e.intText;
            if (t.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (t[0] == '-') { neg = true; i = 1; if (t.size() == 1) return false; }
            __int128 v = 0;
            for (; i < t.size(); ++i) {
                if (t[i] < '0' || t[i] > '9') return false;
                v = v * 10 + (t[i] - '0');
            }
            out = neg ? -v : v;
            return true;
        }

        inline bool intRangeOf(const TInfo& ti, __int128& mn, __int128& mx) {
            if (ti.kind != TKind::Int || ti.big || ti.bits < 1 || ti.bits >= 128) return false;
            mn = -((__int128)1 << (ti.bits - 1));
            mx = ((__int128)1 << (ti.bits - 1)) - 1;
            return true;
        }

        inline long long radixOf(const TInfo& ti) {
            if (ti.prefix == "hex-") return 16;
            if (ti.prefix == "binary-") return 2;
            if (ti.prefix.rfind("base-", 0) == 0 && ti.prefix.size() > 6) {
                const long long b = std::atoll(ti.prefix.substr(5, ti.prefix.size() - 6).c_str());
                return b >= 2 ? b : 10;
            }
            return 10;
        }

        inline bool checkedPowI128(__int128 base, long long exp, __int128& out) {
            __int128 r = 1;
            while (exp > 0) {
                if (exp & 1LL) { if (__builtin_mul_overflow(r, base, &r)) return true; }
                exp >>= 1;
                if (exp && __builtin_mul_overflow(base, base, &base)) return true;
            }
            out = r;
            return false;
        }

        inline std::optional<KnownSeq> fromBytes(const std::string& t) {
                    if (t.size() > (size_t)(1 << 20)) return std::nullopt;
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = (long long)t.size() - 1;
                    ks.hasBytes = true;
                    ks.bytes.assign(t.begin(), t.end());
                    return ks;
                }

        inline long long seqLenOf(const KnownSeq& ks) {
            return (ks.repRuntime || ks.multiKnown) ? -1 : ks.hi - ks.lo + 1; }

        // 拼接（含 ←←← 追加的运行时值）：两边皆知才知；内容皆知则内容相接，否则仅长度
        inline std::optional<KnownSeq> concatSeqs(const std::optional<KnownSeq>& a, const std::optional<KnownSeq>& b) {
            if (!a || !b) return std::nullopt;
            const long long tot = seqLenOf(*a) + seqLenOf(*b);
            if (tot < 0 || tot > (1LL << 40)) return std::nullopt;
            if (a->hasBytes && b->hasBytes && tot <= (1 << 20)) {
                KnownSeq ks;
                ks.lo = 0;
                ks.hi = tot - 1;
                ks.hasBytes = true;
                ks.bytes = a->bytes;
                ks.bytes.insert(ks.bytes.end(), b->bytes.begin(), b->bytes.end());
                return ks;
            }
            KnownSeq ks;
            ks.lo = 0;
            ks.hi = tot - 1;
            return ks;
        }

        // 重复 c 份（↑ 语第 8 篇裁定：cnt+1 份在调用处折算，此处 c 为实际份数；c<=0 得空串）
        inline std::optional<KnownSeq> repeatSeq(const KnownSeq& a, long long c) {
            if (c <= 0) {
                KnownSeq ks;
                ks.lo = 0;
                ks.hi = -1;
                ks.hasBytes = true;
                return ks;
            }
            const long long la = seqLenOf(a);
            if (la < 0 || (la > 0 && c > (1LL << 40) / la)) return std::nullopt;
            const long long tot = la * c;
            if (a.hasBytes && tot <= (1 << 20) && la == (long long)a.bytes.size()) {
                KnownSeq ks;
                ks.lo = a.lo;
                ks.hi = a.lo + tot - 1;
                ks.hasBytes = true;
                ks.bytes.reserve((size_t)tot);
                for (long long i2 = 0; i2 < c; ++i2)
                    ks.bytes.insert(ks.bytes.end(), a.bytes.begin(), a.bytes.end());
                return ks;
            }
            KnownSeq ks;
            ks.lo = 0;
            ks.hi = tot - 1;
            return ks;
        }

        inline std::string floatRepr(double v) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.15g", v);
                    std::string out = buf;
                    if (std::strtod(buf, nullptr) != v) {
                        std::snprintf(buf, sizeof(buf), "%.17g", v);
                        out = buf;
                    }
                    if (out.find_first_of(".eEin") != std::string::npos) return out;
                    return out + ".0";
                }

        inline std::optional<long long> fitLL(__int128 v) {
                if (v > (__int128)4e18 || v < -(__int128)4e18) return std::nullopt;
                return (long long)v;
            }

    }  // namespace exprcheck
}  // namespace rp::modules
