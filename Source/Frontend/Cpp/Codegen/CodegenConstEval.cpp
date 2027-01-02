// ConstEvaluator 定义：数值/文本转换助手、状态记号与 evalExpr/evalVar（声明在 CodegenKindsInternal.h）。
#include "CodegenEmitter.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        bool ConstEvaluator::bitsOfText(const std::string& txt, unsigned __int128& bits) {
            uint64_t lo = 0, hi = 0;
            if (!splitI128Text(txt, lo, hi)) return false;
            bits = ((unsigned __int128)hi << 64) | lo;
            return true;
        }

        std::string ConstEvaluator::strU128(unsigned __int128 v) {
            if (v == 0) return "0";
            std::string d;
            while (v > 0) { d.push_back(char('0' + (int)(v % 10))); v /= 10; }
            std::reverse(d.begin(), d.end());
            return d;
        }

        std::string ConstEvaluator::strI128(__int128 v) {
            if (v >= 0) return strU128((unsigned __int128)v);
            return "-" + strU128((unsigned __int128)(-(v + 1)) + 1);
        }

        bool ConstEvaluator::toI128(const Rec& r, __int128& out) {
            switch (r.bk) {
                case BasicKind::Int: { unsigned __int128 b = 0; if (!bitsOfText(r.intText, b)) return false; out = (__int128)b; return true; }
                case BasicKind::Float: {
                    const double d = r.floatValue;
                    if (!std::isfinite(d) || d >= 170141183460469231731687303715884105728.0 || d < -170141183460469231731687303715884105728.0) return false;
                    out = (__int128)d; return true;
                }
                case BasicKind::Bool: out = r.boolValue ? 1 : 0; return true;
                case BasicKind::None: out = 0; return true;
                case BasicKind::String: case BasicKind::Bytes: {
                    unsigned __int128 b = 0;
                    if (bitsOfText(r.text, b)) { out = (__int128)b; return true; }
                    char* end = nullptr;
                    const double d = std::strtod(r.text.c_str(), &end);
                    if (r.text.empty() || end != r.text.c_str() + r.text.size() || !std::isfinite(d) ||
                        d >= 170141183460469231731687303715884105728.0 || d < -170141183460469231731687303715884105728.0) return false;
                    out = (__int128)d; return true;
                }
            }
            return false;
        }

        bool ConstEvaluator::toDouble(const Rec& r, double& out) {
            switch (r.bk) {
                case BasicKind::Int: { __int128 v = 0; if (!toI128(r, v)) return false; out = (double)v; return true; }
                case BasicKind::Float: out = r.floatValue; return true;
                case BasicKind::Bool: out = r.boolValue ? 1.0 : 0.0; return true;
                case BasicKind::None: out = 0.0; return true;
                case BasicKind::String: case BasicKind::Bytes: {
                    if (r.text.empty()) return false;
                    char* end = nullptr;
                    const double d = std::strtod(r.text.c_str(), &end);
                    if (end != r.text.c_str() + r.text.size() || !std::isfinite(d)) return false;
                    out = d; return true;
                }
            }
            return false;
        }

        int ConstEvaluator::digitVal(char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'z') return c - 'a' + 10;
            if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
            return -1;
        }

        bool ConstEvaluator::frombaseRec(const Rec& sr, const Rec& br, Rec& out) {
            if (sr.bk != BasicKind::String && sr.bk != BasicKind::Bytes) return false;
            __int128 bv = 0;
            if (!toI128(br, bv) || bv < 2 || bv > 36) return false;
            const int base = (int)bv;
            std::string text = sr.text;
            bool neg = false;
            if (!text.empty() && text[0] == '-') { neg = true; text.erase(text.begin()); }
            if (text.empty()) return false;
            const unsigned __int128 limit = neg ? (((unsigned __int128)1 << 127))
                                                : ~((unsigned __int128)0);
            unsigned __int128 mag = 0;
            for (char c : text) {
                const int d = digitVal(c);
                if (d < 0 || d >= base) return false;
                if (mag > (limit - (unsigned __int128)d) / (unsigned __int128)base) return false;
                mag = mag * (unsigned __int128)base + (unsigned __int128)d;
            }
            const bool fits64 = neg ? mag <= (unsigned __int128)9223372036854775808ULL
                                    : mag <= (unsigned __int128)9223372036854775807ULL;
            out = Rec{BasicKind::Int, neg ? "-" + strU128(mag) : strU128(mag), 0.0, false, "", fits64 ? "int-64" : "int-128"};
            return true;
        }

        bool ConstEvaluator::tobaseRec(const Rec& vr, const Rec& br, Rec& out) {
            __int128 v = 0, bv = 0;
            if (!toI128(vr, v) || !toI128(br, bv) || bv < 2 || bv > 36) return false;
            const unsigned base = (unsigned)bv;
            const bool neg = v < 0;
            unsigned __int128 mag = neg ? (unsigned __int128)(-(v + 1)) + 1 : (unsigned __int128)v;
            std::string digs = "0";
            if (mag != 0) {
                digs.clear();
                while (mag > 0) {
                    const unsigned d = (unsigned)(mag % base);
                    digs.push_back(d < 10 ? char('0' + d) : char('a' + d - 10));
                    mag /= base;
                }
                std::reverse(digs.begin(), digs.end());
            }
            out = Rec{BasicKind::String, "", 0.0, false, neg ? "-" + digs : digs, "string"};
            return true;
        }

        bool ConstEvaluator::convNumericRec(const Rec& r, const std::string& canon, Rec& out) {
            const TInfo ti = parseTypeName(canon);
            if (ti.kind == TKind::Float) {
                double d = 0.0;
                if (!toDouble(r, d)) return false;
                if (ti.bits == 32) d = (double)(float)d;
                out = Rec{BasicKind::Float, "", d, false, "", canon};
                return true;
            }
            if (ti.kind != TKind::Int) return false;
            __int128 v = 0;
            if (!toI128(r, v)) return false;
            if (!ti.big && ti.bits >= 1 && ti.bits < 128) {
                const unsigned __int128 lim = (unsigned __int128)1 << (ti.bits - 1);
                const unsigned __int128 mag = v >= 0 ? (unsigned __int128)v : (unsigned __int128)(-(v + 1)) + 1;
                if (v >= 0 ? (mag >= lim) : (mag > lim)) return false;
            }
            out = Rec{BasicKind::Int, strI128(v), 0.0, false, "", canon};
            return true;
        }

        void ConstEvaluator::encodeUtf8(uint32_t cp, std::string& out) {
            if (cp < 0x80) out = std::string(1, char(cp));
            else if (cp < 0x800) out = std::string() + char(0xC0 | (cp >> 6)) + char(0x80 | (cp & 63));
            else if (cp < 0x10000) out = std::string() + char(0xE0 | (cp >> 12)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
            else out = std::string() + char(0xF0 | (cp >> 18)) + char(0x80 | ((cp >> 12) & 63)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
        }

        bool ConstEvaluator::decodeFirst(const std::string& t, uint32_t& cp) {
            if (t.empty()) return false;
            const unsigned char b0 = (unsigned char)t[0];
            auto cont = [&](size_t i) -> int { return i < t.size() && (((unsigned char)t[i]) & 0xC0) == 0x80 ? ((unsigned char)t[i]) & 63 : -1; };
            if (b0 < 0x80) { cp = b0; return true; }
            if (b0 >= 0xC2 && b0 <= 0xDF) { const int c1 = cont(1); if (c1 < 0) return false; cp = ((b0 & 31) << 6) | c1; return true; }
            if (b0 >= 0xE0 && b0 <= 0xEF) { const int c1 = cont(1), c2 = cont(2); if (c1 < 0 || c2 < 0) return false; cp = ((b0 & 15) << 12) | (c1 << 6) | c2; return cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF); }
            if (b0 >= 0xF0 && b0 <= 0xF4) { const int c1 = cont(1), c2 = cont(2), c3 = cont(3); if (c1 < 0 || c2 < 0 || c3 < 0) return false; cp = ((b0 & 7) << 18) | (c1 << 12) | (c2 << 6) | c3; return cp >= 0x10000 && cp <= 0x10FFFF; }
            return false;
        }

        void ConstEvaluator::noteRead(const std::string& k, int fid2) {
            if (k.empty()) return;
            const long long sq = ++this->st.seqCtr;
            this->st.lastReadSeq[k] = sq;
            if (!this->st.firstReadSeq.count(k)) this->st.firstReadSeq[k] = sq;
            const auto fit = this->st.fwdFile.find(k);
            if (fit != this->st.fwdFile.end() && fit->second != fid2) this->st.fwdTaint.insert(k);  // 跨文件读写：直传域外
        }

        void ConstEvaluator::noteWrite(const std::string& k) { if (!k.empty()) this->st.lastWriteSeq[k] = ++this->st.seqCtr; }

        void ConstEvaluator::noteErase(const std::string& k) { if (!k.empty()) this->st.seqTaint.insert(k); }

        void ConstEvaluator::noteWriteAny(const std::string& k, int fid2) {
            if (k.empty()) return;
            const long long sq = ++this->st.seqCtr;
            if (!this->st.fwdFirstWriteSeq.count(k)) { this->st.fwdFirstWriteSeq[k] = sq; this->st.fwdFile[k] = fid2; }
            else if (this->st.fwdFile[k] != fid2) this->st.fwdTaint.insert(k);
            this->st.fwdLastWriteSeq[k] = sq;
        }

        void ConstEvaluator::noteEraseF(const std::string& k) { if (!k.empty()) this->st.fwdTaint.insert(k); }

        bool ConstEvaluator::evalExpr(const ParsedFile& pf2, int fid, int idx, Rec& out) {
            if (idx < 0 || idx >= (int)pf2.exprs.size()) return false;
            const Expr& e = pf2.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    out = Rec{e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, e.basicType};
                    return true;
                case ExprKind::Name: {
                    const auto dk = resolveName(e, fid);
                    if (!dk.first) return false;
                    const auto it = this->st.curVal.find(dk.second);
                    if (it == this->st.curVal.end()) { noteRead(dk.second, fid); noteErase(dk.second); return false; }  // 未定值读：污染该键
                    noteRead(dk.second, fid);
                    out = it->second;
                    return true;
                }
                case ExprKind::Unary: {
                    Rec a;
                    if (e.a < 0 || !evalExpr(pf2, fid, e.a, a)) return false;
                    const UnOp op = (UnOp)e.op;
                    if (op == UnOp::Not && a.bk == BasicKind::Bool) {
                        out = Rec{BasicKind::Bool, "", 0.0, !a.boolValue, "", "bool"};
                        return true;
                    }
                    if (op == UnOp::Neg && a.bk == BasicKind::Int) {
                        __int128 v = 0;
                        if (!toI128(a, v)) return false;
                        out = Rec{BasicKind::Int, strI128(-v), 0.0, false, "", a.typeName};
                        return true;
                    }
                    if (op == UnOp::Neg && a.bk == BasicKind::Float) {
                        out = Rec{BasicKind::Float, "", -a.floatValue, false, "", a.typeName};
                        return true;
                    }
                    return false;
                }
                case ExprKind::Call: {
                    if (e.foldedBasic) {
                        out = Rec{e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, e.basicType};
                        return true;
                    }
                    if (e.parts.size() != 1) return false;
                    std::vector<Rec> av;
                    for (const int ai : e.args) {
                        Rec ar;
                        if (!evalExpr(pf2, fid, ai, ar)) return false;
                        av.push_back(ar);
                    }
                    const std::string& last = e.parts.back();
                    std::string canon;
                    if (isConversionCallName(last, canon)) {
                        if (av.size() != 1) return false;
                        const int cbase = canon.rfind("hex-", 0) == 0 ? 16 : canon.rfind("binary-", 0) == 0 ? 2 : 0;
                        if (cbase) return frombaseRec(av[0], Rec{BasicKind::Int, std::to_string(cbase), 0.0, false, "", "int-64"}, out);
                        if (canon.rfind("base-", 0) == 0) {
                            const size_t d = canon.find('-', 5);
                            long long bv = 10;
                            if (d != std::string::npos && d > 5) bv = std::atoll(canon.substr(5, d - 5).c_str());
                            return frombaseRec(av[0], Rec{BasicKind::Int, std::to_string(bv), 0.0, false, "", "int-64"}, out);
                        }
                        return convNumericRec(av[0], canon, out);
                    }
                    if (!isExprBuiltinName(last)) return false;
                    if (last == "frombase" && av.size() == 2) return frombaseRec(av[0], av[1], out);
                    if (last == "tobase" && av.size() == 2) return tobaseRec(av[0], av[1], out);
                    if ((last == "hex" || last == "bin") && av.size() == 1)
                        return tobaseRec(av[0], Rec{BasicKind::Int, last == "hex" ? "16" : "2", 0.0, false, "", "int-64"}, out);
                    if (av.size() != 1) return false;
                    const Rec& a = av[0];
                    if (last == "str") {
                        std::string t;
                        switch (a.bk) {
                            case BasicKind::Int: t = a.intText; break;
                            case BasicKind::Float: t = formatDoubleIr(a.floatValue); break;
                            case BasicKind::String: case BasicKind::Bytes: t = a.text; break;
                            case BasicKind::Bool: t = a.boolValue ? "true" : "false"; break;
                            default: t = "none"; break;
                        }
                        out = Rec{BasicKind::String, "", 0.0, false, t, "string"};
                        return true;
                    }
                    if (last == "number") {
                        if (a.bk != BasicKind::String && a.bk != BasicKind::Bytes) return false;
                        unsigned __int128 b = 0;
                        if (bitsOfText(a.text, b)) {
                            const __int128 v = (__int128)b;
                            const bool f64 = v >= (__int128)LLONG_MIN && v <= (__int128)LLONG_MAX;
                            out = Rec{BasicKind::Int, strI128(v), 0.0, false, "", f64 ? "int-64" : "int-128"};
                            return true;
                        }
                        double d = 0.0;
                        if (toDouble(a, d)) { out = Rec{BasicKind::Float, "", d, false, "", "float-64"}; return true; }
                        out = Rec{BasicKind::None, "", 0.0, false, "", "none"};
                        return true;
                    }
                    if (last == "bool") {
                        switch (a.bk) {
                            case BasicKind::Int: { __int128 v = 0; if (!toI128(a, v)) return false; out = Rec{BasicKind::Bool, "", 0.0, v != 0, "", "bool"}; return true; }
                            case BasicKind::Float: out = Rec{BasicKind::Bool, "", 0.0, a.floatValue != 0.0, "", "bool"}; return true;
                            case BasicKind::Bool: out = a; return true;
                            case BasicKind::None: out = Rec{BasicKind::Bool, "", 0.0, false, "", "bool"}; return true;
                            default: return false;
                        }
                    }
                    if (last == "type") {
                        if (a.typeName.empty()) return false;
                        out = Rec{BasicKind::String, "", 0.0, false, a.typeName, "string"};
                        return true;
                    }
                    if (last == "chr") {
                        __int128 v = 0;
                        if (!toI128(a, v) || v < 0 || v > 0x10FFFF) return false;
                        const uint32_t cp = (uint32_t)v;
                        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
                        std::string t;
                        encodeUtf8(cp, t);
                        out = Rec{BasicKind::String, "", 0.0, false, t, "string"};
                        return true;
                    }
                    if (last == "ord") {
                        uint32_t cp = 0;
                        if ((a.bk != BasicKind::String && a.bk != BasicKind::Bytes) || !decodeFirst(a.text, cp)) return false;
                        out = Rec{BasicKind::Int, strI128((__int128)cp), 0.0, false, "", "int-64"};
                        return true;
                    }
                    return false;
                }
                default: return false;
            }
        }

        bool ConstEvaluator::evalVar(const VarStmt& vs, int fid, Rec& out) {
            switch (vs.valueKind) {
                case VarValueKind::BasicLit:
                    out = Rec{vs.basicKind, vs.intText, vs.floatValue, vs.boolValue, vs.textValue, vs.basicType};
                    return true;
                case VarValueKind::TrueLit: out = Rec{BasicKind::Bool, "", 0.0, true, "", "bool"}; return true;
                case VarValueKind::FalseLit: out = Rec{BasicKind::Bool, "", 0.0, false, "", "bool"}; return true;
                case VarValueKind::NoneLit: out = Rec{BasicKind::None, "", 0.0, false, "", "none"}; return true;
                case VarValueKind::Expr: {
                    if (vs.clearValue) { out = Rec{BasicKind::None, "", 0.0, false, "", "none"}; return true; }
                    const ParsedFile& pf2 = em.sys->file(em.sys->filePaths()[(size_t)fid]).parsed;
                    return evalExpr(pf2, fid, vs.exprIndex, out);
                }
                default: return false;
            }
        }

    }  // namespace detail
}  // namespace rp::cli
