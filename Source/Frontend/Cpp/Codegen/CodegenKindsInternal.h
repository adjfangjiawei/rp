// CodegenKinds 共享：detail 助手声明（定义在 CodegenKindsType.cpp）与 ConstEvaluator
// 编译期常量求值器（kindsConstCells 用，原在 CodegenKinds.cpp）。
// CodegenKinds 三拆（Type/KnownContent 主文件/Scan）共享的 detail 助手声明（定义在 CodegenKindsType.cpp）。
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        void addTypes(Emitter::Acc& a, const std::vector<std::string>& ts);
        void addShapeFrom(Emitter::Acc& a, const ParsedFile& pf2, int exprIdx);
        std::pair<bool, std::string> resolveName(const Expr& e, int fid);
        Emitter::Acc* accFor(std::map<std::string, Emitter::Acc>& cells, std::map<std::string, Emitter::Acc>& slots,
                             bool isCell, const std::string& key);
        std::pair<bool, std::string> dstOfVar(const VarStmt& vs, int fid);
        std::string basicTypeOfVar(const VarStmt& vs);
        std::string slotKeyOf(int fid, int enc, int slot);


        // kindsConstCells 编译期求值器（纯 C++，无发射副作用）：小求值器 + 顺序扫描与状态追踪（状态在 ConstCellScan）。
        struct ConstEvaluator {
            Emitter& em;
            Emitter::ConstCellScan& st;
            using Rec = Emitter::ConstCellVal;

            static bool bitsOfText(const std::string& txt, unsigned __int128& bits) {
                uint64_t lo = 0, hi = 0;
                if (!splitI128Text(txt, lo, hi)) return false;
                bits = ((unsigned __int128)hi << 64) | lo;
                return true;
            }

            static std::string strU128(unsigned __int128 v) {
                if (v == 0) return "0";
                std::string d;
                while (v > 0) { d.push_back(char('0' + (int)(v % 10))); v /= 10; }
                std::reverse(d.begin(), d.end());
                return d;
            }

            static std::string strI128(__int128 v) {
                if (v >= 0) return strU128((unsigned __int128)v);
                return "-" + strU128((unsigned __int128)(-(v + 1)) + 1);
            }

            static bool toI128(const Rec& r, __int128& out) {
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

            static bool toDouble(const Rec& r, double& out) {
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

            static int digitVal(char c) {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'z') return c - 'a' + 10;
                if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
                return -1;
            }

            static bool frombaseRec(const Rec& sr, const Rec& br, Rec& out) {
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

            static bool tobaseRec(const Rec& vr, const Rec& br, Rec& out) {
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

            static bool convNumericRec(const Rec& r, const std::string& canon, Rec& out) {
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

            static void encodeUtf8(uint32_t cp, std::string& out) {
                if (cp < 0x80) out = std::string(1, char(cp));
                else if (cp < 0x800) out = std::string() + char(0xC0 | (cp >> 6)) + char(0x80 | (cp & 63));
                else if (cp < 0x10000) out = std::string() + char(0xE0 | (cp >> 12)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
                else out = std::string() + char(0xF0 | (cp >> 18)) + char(0x80 | ((cp >> 12) & 63)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
            }

            static bool decodeFirst(const std::string& t, uint32_t& cp) {
                if (t.empty()) return false;
                const unsigned char b0 = (unsigned char)t[0];
                auto cont = [&](size_t i) -> int { return i < t.size() && (((unsigned char)t[i]) & 0xC0) == 0x80 ? ((unsigned char)t[i]) & 63 : -1; };
                if (b0 < 0x80) { cp = b0; return true; }
                if (b0 >= 0xC2 && b0 <= 0xDF) { const int c1 = cont(1); if (c1 < 0) return false; cp = ((b0 & 31) << 6) | c1; return true; }
                if (b0 >= 0xE0 && b0 <= 0xEF) { const int c1 = cont(1), c2 = cont(2); if (c1 < 0 || c2 < 0) return false; cp = ((b0 & 15) << 12) | (c1 << 6) | c2; return cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF); }
                if (b0 >= 0xF0 && b0 <= 0xF4) { const int c1 = cont(1), c2 = cont(2), c3 = cont(3); if (c1 < 0 || c2 < 0 || c3 < 0) return false; cp = ((b0 & 7) << 18) | (c1 << 12) | (c2 << 6) | c3; return cp >= 0x10000 && cp <= 0x10FFFF; }
                return false;
            }

            void noteRead(const std::string& k, int fid2) {
                if (k.empty()) return;
                const long long sq = ++this->st.seqCtr;
                this->st.lastReadSeq[k] = sq;
                if (!this->st.firstReadSeq.count(k)) this->st.firstReadSeq[k] = sq;
                const auto fit = this->st.fwdFile.find(k);
                if (fit != this->st.fwdFile.end() && fit->second != fid2) this->st.fwdTaint.insert(k);  // 跨文件读写：直传域外
            }
            void noteWrite(const std::string& k) { if (!k.empty()) this->st.lastWriteSeq[k] = ++this->st.seqCtr; }
            void noteErase(const std::string& k) { if (!k.empty()) this->st.seqTaint.insert(k); }
            void noteWriteAny(const std::string& k, int fid2) {
                if (k.empty()) return;
                const long long sq = ++this->st.seqCtr;
                if (!this->st.fwdFirstWriteSeq.count(k)) { this->st.fwdFirstWriteSeq[k] = sq; this->st.fwdFile[k] = fid2; }
                else if (this->st.fwdFile[k] != fid2) this->st.fwdTaint.insert(k);
                this->st.fwdLastWriteSeq[k] = sq;
            }
            void noteEraseF(const std::string& k) { if (!k.empty()) this->st.fwdTaint.insert(k); }

            bool evalExpr(const ParsedFile& pf2, int fid, int idx, Rec& out) {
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
            bool evalVar(const VarStmt& vs, int fid, Rec& out) {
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

            // seqScan 顺序求值递归：原 std::function 递归 lambda 改成员函数，
            // 免逐调用类型擦除分发；函数体与调用点逐字一致（initRec 仅 doVar 用，不入本函数）。
            void seqApplyExpr(const ParsedFile& pf2, int fid, int idx, bool definite) {
                if (idx < 0 || idx >= (int)pf2.exprs.size()) return;
                if (pf2.exprs[(size_t)idx].dead) return;  // 死表达式不参与顺序求值
                const Expr& e = pf2.exprs[(size_t)idx];
                if (e.kind == ExprKind::Assign) {
                    seqApplyExpr(pf2, fid, e.b, definite);
                    if (e.a < 0 || e.a >= (int)pf2.exprs.size()) return;
                    const Expr& tgt = pf2.exprs[(size_t)e.a];
                    if (tgt.kind == ExprKind::Name) {
                        const auto dk = resolveName(tgt, fid);
                        if (!dk.first || dk.second.empty()) return;
                        Rec r;
                        if (definite && evalExpr(pf2, fid, e.b, r)) { this->st.curVal[dk.second] = r; noteWrite(dk.second); noteWriteAny(dk.second, fid); }
                        else {
                            this->st.curVal.erase(dk.second); noteErase(dk.second);
                            if (definite) noteWriteAny(dk.second, fid);  // 不可评定写：运行期值存在（非常量）
                            else noteEraseF(dk.second);                   // 条件写：值不确定
                        }
                    } else if (tgt.a >= 0 && tgt.a < (int)pf2.exprs.size()) {
                        const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                        if (dk.first && !dk.second.empty()) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                    }
                    return;
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    seqApplyExpr(pf2, fid, e.b, definite);
                    if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                        if (dk.first && !dk.second.empty()) {
                            // 性能纪律：确定上下文的箭头写与确定赋值同等准入（noteWriteAny），禁止无条件污染（旧口径一律 noteEraseF，
                            // 使 ↑/↓ 计数格永久退出直传域——已删除）；顺序值可评定时同步 ±delta，不可评定时仅顺序值失效、准入保留。
                            // 非确定上下文（条件体）仍污染：汇合点无 phi，直传值会跨臂冒充。
                            // 准入限单类型整型 Name 目标：字符串箭头的重复视图/补丁路径按格缓冲发射（GEP 基址），
                            // 直传域零存储格无缓冲可指——该形态保留污染是构成性正确下界（指名来源），与整型计数格无关
                            const Expr& te = pf2.exprs[(size_t)e.a];
                            const bool intNameTarget = te.kind == ExprKind::Name && te.typeSet.size() == 1 &&
                                te.typeSet[0].rfind("int-", 0) == 0;
                            if (!definite || !intNameTarget) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                            else {
                                bool synced = false;
                                const auto cvIt = this->st.curVal.find(dk.second);
                                if (cvIt != this->st.curVal.end() && cvIt->second.bk == BasicKind::Int &&
                                    (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93")) {
                                    __int128 dv = 1, ov = 0;
                                    bool dvOk = true;
                                    if (e.b >= 0) { Rec rv; dvOk = evalExpr(pf2, fid, e.b, rv) && rv.bk == BasicKind::Int && toI128(rv, dv); }
                                    if (dvOk && toI128(cvIt->second, ov)) {
                                        Rec nr = cvIt->second;
                                        nr.intText = strI128(e.arrowRun == "\xE2\x86\x91" ? ov + dv : ov - dv);
                                        this->st.curVal[dk.second] = nr;
                                        synced = true;
                                    }
                                }
                                if (!synced) { this->st.curVal.erase(dk.second); noteErase(dk.second); }
                                noteWrite(dk.second);
                                noteWriteAny(dk.second, fid);
                            }
                        }
                    }
                    return;
                }
                if (e.kind == ExprKind::Name) {
                    const auto dk = resolveName(e, fid);
                    if (dk.first && !dk.second.empty()) {
                        if (this->st.curVal.count(dk.second)) noteRead(dk.second, fid);
                        else { noteRead(dk.second, fid); noteErase(dk.second); }  // 未定值读：污染该键
                    }
                    return;
                }
                seqApplyExpr(pf2, fid, e.a, definite);
                seqApplyExpr(pf2, fid, e.b, definite);
                for (const int ai : e.args) seqApplyExpr(pf2, fid, ai, definite);
            }

            void seqScan() {
                // 顺序扫描: 按顶层语句执行序求值 (后写覆盖前写), 结果存 initRec 供单写格零存储判定;
                // 条件语句体内的写一律抹除当前值, 函数体内的读写已在上文 bad 扫描中排除
                std::unordered_map<std::string, Rec> initRec;
                {
                    for (int fid = 0; fid < em.filePathsSize(); ++fid) {
                        const ParsedFile& pf2 = em.sys->file(em.sys->filePaths()[(size_t)fid]).parsed;
                        // 统一事件序：与 emitModuleTopInit 同序合并顶层变量事件与顶层语句事件。
                        // 顶层变量（如 a=100）不走 pf.stmts、单独按变量事件发射，旧扫描漏之，单写常量格永不入表（initRec=0 根因）。
                        const auto keyOf = [&](int blockId) {
                            const auto it = pf2.blockPrios.find(blockId);
                            return it == pf2.blockPrios.end() ? 1e100 : it->second;
                        };
                        std::unordered_set<int> stmtVarIdx;
                        for (const Stmt& st0 : pf2.stmts)
                            if ((st0.kind == StmtKind::VarDeclStmt || st0.kind == StmtKind::UniqueStmt) && st0.varIndex >= 0)
                                stmtVarIdx.insert(st0.varIndex);
                        struct Ev { double prio; int line; int col; int kind; int idx; int seq; };
                        std::vector<Ev> evs;
                        int seq = 0;
                        for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                            const VarStmt& vs = pf2.variables[(size_t)vi];
                            if (vs.enclosingFunc >= 0 || vs.binding == VarBinding::Unresolved) continue;
                            if (stmtVarIdx.count(vi)) continue;  // 已有对应语句的变量随语句处理（含条件内抹除）
                            if (vs.form == VarForm::ImportBind && vs.binding != VarBinding::TrueGlobal &&
                                !(vs.valueKind != VarValueKind::NoneLit && vs.binding == VarBinding::BlockGlobal)) continue;
                            evs.push_back({keyOf(vs.blockId), vs.location.line, vs.location.col, 2, vi, seq++});
                        }
                        for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                            const Stmt& st = pf2.stmts[(size_t)si];
                            if (st.enclosingFunc >= 0) continue;
                            evs.push_back({keyOf(st.blockId), st.location.line, st.location.col, 0, si, seq++});
                        }
                        std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
                            if (a.prio != b.prio) return a.prio < b.prio;
                            if (a.line != b.line) return a.line < b.line;
                            if (a.col != b.col) return a.col < b.col;
                            return a.seq < b.seq;
                        });
                        const auto doVar = [&](int vi) {
                            const VarStmt& vs = pf2.variables[(size_t)vi];
                            if (vs.form == VarForm::ExternDecl) return;
                            const auto dk = dstOfVar(vs, fid);
                            if (!dk.first || dk.second.empty()) return;
                            st.globalKeys.insert(dk.second);
                            if (vs.addrDeadInit) return;  // 死初值不发射、不改格：顺序当前值保持不变
                            if (vs.addrAliased || vs.addrBind) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); return; }
                            Rec r;
                            if (evalVar(vs, fid, r)) {
                                r.fileId = fid;
                                this->st.curVal[dk.second] = r;
                                noteWrite(dk.second);
                                noteWriteAny(dk.second, fid);
                                if (!initRec.count(dk.second)) initRec[dk.second] = r;
                            } else { this->st.curVal.erase(dk.second); noteErase(dk.second); noteWriteAny(dk.second, fid); }
                        };
                        // Bind/Delete/Destructure 只写其指名目标格——按目标格定向失效（性能纪律：禁因一语句整批清空全部格的
                        // 顺序值与直传准入；目标不可分辨（名字无顶层声明记录/解构目标解析不出）时才整批失效，来源=目标不可分辨）。
                        const auto eraseNamedTargets = [&](const Stmt& st2) {
                            std::set<std::string> keys;
                            bool unresolvedT = false;
                            if (st2.kind == StmtKind::DestructureStmt) {
                                for (const int tn : st2.destructureNames) {
                                    if (tn < 0 || tn >= (int)pf2.exprs.size()) { unresolvedT = true; continue; }
                                    const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                                    if (dk.second.empty()) unresolvedT = true; else keys.insert(dk.second);
                                }
                                if (st2.destructureNames.empty()) unresolvedT = true;
                            } else {
                                const std::string& nm = st2.kind == StmtKind::DeleteStmt ? st2.deleteName : st2.bindName;
                                if (nm.empty()) unresolvedT = true;
                                for (const VarStmt& vs : pf2.variables) {
                                    if (vs.name != nm || vs.lhsParts.size() != 1 || vs.enclosingFunc >= 0) continue;
                                    const auto dk = dstOfVar(vs, fid);
                                    if (!dk.second.empty()) keys.insert(dk.second);
                                }
                                if (keys.empty()) unresolvedT = true;
                            }
                            if (unresolvedT) {
                                Emitter::dynGone<void>("slowpath-named-target-unresolved");  // 慢路径桩：Bind/Delete/Destructure 目标不可分辨才整批失效，命中即崩溃
                                for (const auto& kv2 : this->st.curVal) { noteErase(kv2.first); noteEraseF(kv2.first); }
                                this->st.curVal.clear();
                                return;
                            }
                            for (const std::string& k : keys) { this->st.curVal.erase(k); noteErase(k); noteEraseF(k); }
                        };
                        std::unordered_set<int> skipStmts;
                        for (const Ev& ev : evs) {
                            if (ev.kind == 2) { doVar(ev.idx); continue; }
                            const int si = ev.idx;
                            if (skipStmts.count(si)) continue;
                            const Stmt& st = pf2.stmts[(size_t)si];
                            if (st.dead) continue;  // 死语句不发射、不入顺序求值
                            if (st.kind == StmtKind::IfStmt || st.kind == StmtKind::WhileStmt || st.kind == StmtKind::SwitchStmt) {
                                seqApplyExpr(pf2, fid, st.cond, false);
                                const int send = stmtSpanEnd(pf2.stmts, si);
                                const bool isWhile = st.kind == StmtKind::WhileStmt;
                                // 性能纪律：While 体直属语句按确定写准入（正确性由发射侧环头/出口擦直传条目 + 环携带格写点强制落格保证），
                                // 不再整段按条件写污染；内嵌 If/Switch 体内写仍污染（汇合无 phi）；嵌套 While 体同属直属层（其自身环头擦除兜底）。
                                // 体内 VarDecl 声明格逐轮重初始化、常驻身份在直传域会跨轮冒充，该单点保留污染（指名来源的例外）。
                                const long long seqBeforeLoop = this->st.seqCtr;
                                int innerUntil = -1;
                                for (int sj = si + 1; sj < send && sj < (int)pf2.stmts.size(); ++sj) {
                                    const Stmt& ss = pf2.stmts[(size_t)sj];
                                    if (ss.dead) { skipStmts.insert(sj); continue; }  // 死语句不抹除顺序值
                                    if (ss.kind == StmtKind::IfStmt || ss.kind == StmtKind::SwitchStmt)
                                        innerUntil = std::max(innerUntil, stmtSpanEnd(pf2.stmts, sj) - 1);
                                    const bool defHere = isWhile && sj > innerUntil;
                                    if ((ss.kind == StmtKind::VarDeclStmt || ss.kind == StmtKind::UniqueStmt) &&
                                        ss.varIndex >= 0 && ss.varIndex < (int)pf2.variables.size()) {
                                        const auto dk = dstOfVar(pf2.variables[(size_t)ss.varIndex], fid);
                                        if (dk.first && !dk.second.empty()) { this->st.curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                                    }
                                    if (ss.expr >= 0) seqApplyExpr(pf2, fid, ss.expr, defHere);
                                    if (ss.kind == StmtKind::BindStmt || ss.kind == StmtKind::DeleteStmt || ss.kind == StmtKind::DestructureStmt) eraseNamedTargets(ss);
                                    skipStmts.insert(sj);
                                }
                                if (isWhile) {
                                    // 循环后顺序值不可知（趟数不定）：体内写过的格抹除顺序值，并登记环携带集供发射侧强制落格
                                    for (const auto& kv3 : this->st.fwdLastWriteSeq)
                                        if (kv3.second > seqBeforeLoop) { this->st.fwdLoopWritten.insert(kv3.first); this->st.curVal.erase(kv3.first); }
                                }
                                continue;
                            }
                            if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                                st.varIndex >= 0 && st.varIndex < (int)pf2.variables.size()) {
                                doVar(st.varIndex);
                                continue;
                            if (st.kind == StmtKind::BindStmt || st.kind == StmtKind::DeleteStmt || st.kind == StmtKind::DestructureStmt) {
                            if (st.expr >= 0) seqApplyExpr(pf2, fid, st.expr, true);
                            eraseNamedTargets(st);
                            continue;
                            }
                            }
                            if (st.expr >= 0) seqApplyExpr(pf2, fid, st.expr, true);
                        }
                    }
                }
            }

            void topCallPollution() {
                // 顶层调用（emitModuleTopInit 调用事件）的实参读不走语句扫描：读到过的键一律污染（保守拒绝）
                for (int fid = 0; fid < em.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em.sys->file(em.sys->filePaths()[(size_t)fid]).parsed;
                    std::function<void(int, int)> scanReads;
                    scanReads = [&](int idx, int depth) {
                        if (idx < 0 || idx >= (int)pf2.exprs.size() || depth > 64) return;
                        const Expr& e = pf2.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Name) {
                            const auto dk = resolveName(e, fid);
                            if (dk.first && !dk.second.empty()) { Emitter::dynGone<void>("slowpath-topcall-arg-read"); noteErase(dk.second); }  // 慢路径桩：顶层调用实参读污染常量域，命中即崩溃
                            return;
                        }
                        scanReads(e.a, depth + 1);
                        scanReads(e.b, depth + 1);
                        for (const int ai : e.args) scanReads(ai, depth + 1);
                    };
                    for (const CallSite& cs : pf2.calls) {
                        if (cs.enclosingFunc >= 0 || cs.exprIndex < 0) continue;
                        scanReads(cs.exprIndex, 0);
                    }
                }
            }
        };


    }  // namespace detail
}  // namespace rp::cli
