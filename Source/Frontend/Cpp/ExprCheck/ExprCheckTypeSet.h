#pragma once
// 类型集基础与二元对校验（自 ExprCheckInternal.h 拆出）：TypeSet 别名与集合运算、UTF-8
// 校验、BinOpX/PairFail 与 arithPair/validatePair。
#include <algorithm>
#include <string>
#include <vector>

#include "ModuleInternal.h"

namespace rp::modules {
    namespace exprcheck {

        using TypeSet = std::vector<std::string>;   // 排序去重后的类型名集


        inline bool isIntType(const std::string& t) { return parseTypeName(t).kind == TKind::Int; }

        inline void setNormalize(TypeSet& s) {
            std::sort(s.begin(), s.end());
            s.erase(std::unique(s.begin(), s.end()), s.end());
        }
        inline TypeSet setOf1(const std::string& one) { return {one}; }
        inline bool setUnionInto(TypeSet& dst, const TypeSet& src) {
            const size_t before = dst.size();
            dst.insert(dst.end(), src.begin(), src.end());
            setNormalize(dst);
            return dst.size() != before;
        }
        inline bool setContains(const TypeSet& s, const std::string& t) {
            return std::binary_search(s.begin(), s.end(), t);
        }

        inline bool validUtf8(const std::string& s) {
            const auto* p = reinterpret_cast<const unsigned char*>(s.data());
            const size_t n = s.size();
            size_t i = 0;
            while (i < n) {
                const unsigned char c = p[i];
                if (c < 0x80) { ++i; continue; }
                size_t cont = 0;
                uint32_t cp = 0;
                if ((c & 0xE0) == 0xC0) { cont = 1; cp = c & 0x1F; if (cp < 2) return false; }
                else if ((c & 0xF0) == 0xE0) { cont = 2; cp = c & 0x0F; }
                else if ((c & 0xF8) == 0xF0) { cont = 3; cp = c & 0x07; }
                else return false;
                if (i + cont >= n) return false;
                for (size_t k = 1; k <= cont; ++k) {
                    const unsigned char cc = p[i + k];
                    if ((cc & 0xC0) != 0x80) return false;
                    cp = (cp << 6) | (cc & 0x3F);
                }
                if (cont == 2 && cp < 0x800) return false;
                if (cont == 3 && cp < 0x10000) return false;
                if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
                i += cont + 1;
            }
            return true;
        }

        // ---- 成员对校验（第 2 篇）：一对 (左类型, 右类型) 能否做 op，结果类型 ----
        enum class BinOpX : uint8_t {
            Add, Sub, Mul, DivR, DivI, Mod, Pow, ShL, ShR, Append, Remove, And, Or,
            Eq, Ne, Lt, Le, Gt, Ge, DivF, LogT, Tetr, InvTetr
        };
        enum class PairFail { None, Generic, BoolArith, BoolOrder, NoneOrder, Logical, StringDown, ShiftCount };
        struct PairRes { bool ok = false; std::string result; PairFail fail = PairFail::Generic; };

        inline PairRes arithPair(BinOpX op, const std::string& ta, const std::string& tb) {
            const TInfo A = parseTypeName(ta);
            const TInfo B = parseTypeName(tb);
            const bool same = ta == tb;
            const auto ok = [](const std::string& r) { return PairRes{true, r, PairFail::None}; };
            const auto bad = [](PairFail f) { return PairRes{false, {}, f}; };
            switch (op) {
                case BinOpX::Add:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    if (same && A.kind == TKind::String) return ok("string");
                    if (same && A.kind == TKind::Bytes) return ok("bytes");
                    if (A.kind == TKind::Bytes && B.kind == TKind::String) return ok("bytes");
                    return bad(PairFail::Generic);
                case BinOpX::Sub:
                case BinOpX::Mul:
                case BinOpX::Pow:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivR:
                    if (same && A.kind == TKind::Int) return ok("float-64");
                    if (same && A.kind == TKind::Float) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivI:
                case BinOpX::Mod:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivF:   // ↓↓ 浮点除法
                    if (A.kind == TKind::String || B.kind == TKind::String) return bad(PairFail::StringDown);
                    if (same && A.kind == TKind::Int) return ok("float-64");
                    if (same && A.kind == TKind::Float) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::LogT:   // ↓↓↓ 对数
                    if (A.kind == TKind::String || B.kind == TKind::String) return bad(PairFail::StringDown);
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(A.big ? ta : "float-64");
                    return bad(PairFail::Generic);
                case BinOpX::Tetr:   // ↑↑↑↑（四个以上）
                    if (same && A.kind == TKind::Int) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::InvTetr:   // ↓↓↓↓（四个以上）
                    if (A.kind == TKind::Int && B.kind == TKind::Int) return ok("int-64");
                    return bad(PairFail::Generic);
                case BinOpX::ShL:
                case BinOpX::ShR:
                    if (B.kind != TKind::Int) return bad(PairFail::ShiftCount);
                    if (A.kind == TKind::Int || A.kind == TKind::Float || A.kind == TKind::String || A.kind == TKind::Bytes) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::Append:
                    if (A.kind == TKind::String && (B.kind == TKind::String || B.kind == TKind::Int)) return ok("string");
                    if (A.kind == TKind::Bytes && (B.kind == TKind::Bytes || B.kind == TKind::String || B.kind == TKind::Int)) return ok("bytes");
                    return bad(PairFail::Generic);
                case BinOpX::Remove:
                    if ((A.kind == TKind::String || A.kind == TKind::Bytes) &&
                        (B.kind == TKind::String || B.kind == TKind::Bytes || B.kind == TKind::Int)) return ok(ta);
                    return bad(PairFail::Generic);
                default:
                    return bad(PairFail::Generic);
            }
        }

        inline PairRes validatePair(BinOpX op, const std::string& ta, const std::string& tb) {
            const TInfo A = parseTypeName(ta);
            const TInfo B = parseTypeName(tb);
            const auto ok = [](const std::string& r) { return PairRes{true, r, PairFail::None}; };
            const auto bad = [](PairFail f) { return PairRes{false, {}, f}; };
            const bool isOrder = op == BinOpX::Lt || op == BinOpX::Le || op == BinOpX::Gt || op == BinOpX::Ge;
            if (op == BinOpX::Eq || op == BinOpX::Ne) {
                if (A.kind == TKind::None || B.kind == TKind::None) return ok("bool");   // none 与一切相等比较放行（运行期按标签）
                if (ta != tb) return bad(PairFail::Generic);
                return ok("bool");
            }
            if (op == BinOpX::And || op == BinOpX::Or) {
                if (A.kind == TKind::Bool && B.kind == TKind::Bool) return ok("bool");
                return bad(PairFail::Logical);
            }
            if (isOrder) {
                if (A.kind == TKind::None || B.kind == TKind::None) return bad(PairFail::NoneOrder);
                if (A.kind == TKind::Bool && B.kind == TKind::Bool) return bad(PairFail::BoolOrder);
                if (ta != tb) return bad(PairFail::Generic);
                if (A.kind == TKind::Int || A.kind == TKind::Float || A.kind == TKind::String || A.kind == TKind::Bytes) return ok("bool");
                return bad(PairFail::Generic);
            }
            // 算术类
            if (A.kind == TKind::Bool || B.kind == TKind::Bool) return bad(PairFail::BoolArith);
            if (A.kind == TKind::None && B.kind == TKind::None) return arithPair(op, "int-64", "int-64");
            if (A.kind == TKind::None) {
                if (op == BinOpX::ShL || op == BinOpX::ShR) return bad(PairFail::Generic);   // none 不能作被移位对象外的计数侧（左 none 无意义）
                return arithPair(op, tb, tb);
            }
            if (B.kind == TKind::None) {
                if (op == BinOpX::ShL || op == BinOpX::ShR) return ok(ta);   // 移 0 位
                return arithPair(op, ta, ta);
            }
            return arithPair(op, ta, tb);
        }

    }  // namespace exprcheck
}  // namespace rp::modules
