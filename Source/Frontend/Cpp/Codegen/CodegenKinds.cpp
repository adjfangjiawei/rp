#include "CodegenEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        void Emitter::computeKinds() {
            if (kindsComputed || !sys || !pf) return;
            kindsComputed = true;
            std::map<std::string, Acc> cells, slots, paramIn;
            std::map<std::string, std::vector<std::pair<bool, std::string>>> nameKeys;
            std::set<std::pair<bool, std::string>> indexBases;
            std::vector<Edge> edges;
            kindsConstTable();
            kindsConstCells();
            kindsKnownContent(cells, slots, paramIn, nameKeys, indexBases, edges);
            kindsScanAndStamp(cells, slots, paramIn);
        }

        // 阶段二：编译期常量整数表（原 computeKinds 内联段）
        void Emitter::kindsConstTable() {
            // ---- 编译期常量整数表：唯一字面量赋值且全程无写回的格/槽 -> 常量值（内容折叠计数用） ----
            {
                std::unordered_map<std::string, int> assignCnt;
                std::unordered_map<std::string, long long> assignVal;
                std::unordered_set<std::string> written;
                const auto litIntText = [](const std::string& txt, long long& out) -> bool {
                    uint64_t lo = 0, hi = 0;
                    if (!splitI128Text(txt.empty() ? "0" : txt, lo, hi)) return false;
                    const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                    if (hi != se) return false;
                    out = (long long)lo;
                    return true;
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        long long v = 0;
                        bool isLit = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            isLit = litIntText(vs.intText, v);
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                                 vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Int)
                                isLit = litIntText(ve.intText, v);
                        }
                        const auto dk = dstOfVar(vs, fid);
                        if (dk.second.empty()) continue;
                        if (isLit) { assignCnt[dk.second]++; assignVal[dk.second] = v; }
                        else assignCnt[dk.second] += 2;
                    }
                    const auto markWrite = [&](const Expr& te, int fid2) {
                        if (te.kind != ExprKind::Name) return;
                        const auto dk = resolveName(te, fid2);
                        if (!dk.second.empty()) written.insert(dk.second);
                    };
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::Call && e.callSite >= 0) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                                for (size_t j = 0; j < e.args.size(); ++j) {
                                    const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                    if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                        e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                        markWrite(pf2.exprs[(size_t)e.args[j]], fid);
                                }
                            }
                        }
                    }
                }
                for (const auto& kv : assignVal)
                    if (assignCnt[kv.first] == 1 && !written.count(kv.first))
                        constIntByKey[kv.first] = kv.second;
            }
        }


        // 阶段二补：编译期常量格表（唯一写、无写回/逃逸、下标从不写、初值及传递转换均编译期可确定的全局格）
        // 命中格零存储：不落格声明、初始化不写、读点由 constCellTVal 代入常量（规则1/2 的发射层实现）
        void Emitter::kindsConstCells() {
            using Rec = ConstCellVal;
            std::unordered_map<std::string, int> writeCnt;
            std::unordered_set<std::string> bad, globalKeys;
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                for (const VarStmt& vs : pf2.variables) {
                    if (vs.form == VarForm::ExternDecl || vs.addrAliased || vs.addrDeadInit || vs.addrBind) continue;
                    if (vs.valueKind == VarValueKind::ImplicitNone && !vs.clearValue) continue;
                    const auto dk = dstOfVar(vs, fid);
                    if (!dk.first || dk.second.empty()) continue;
                    writeCnt[dk.second]++;
                    globalKeys.insert(dk.second);
                }
                const auto keyOf = [&](const Expr& te, int fid2) -> std::string {
                    const auto dk = resolveName(te, fid2);
                    return dk.first ? dk.second : std::string();
                };
                const auto markBad = [&](const std::string& k) { if (!k.empty()) bad.insert(k); };
                for (const Expr& e : pf2.exprs) {
                    if (e.kind == ExprKind::Name && e.encFunc >= 0) markBad(keyOf(e, fid));
                    if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        const Expr& tgt = pf2.exprs[(size_t)e.a];
                        // 简单名顶层赋值由阶段二顺序追踪按终值接管，不再整键排除；索引基与函数内赋值仍排除
                        if (!(tgt.kind == ExprKind::Name && e.encFunc < 0))
                            markBad(keyOf(tgt, fid));
                        if ((tgt.kind == ExprKind::Index || tgt.kind == ExprKind::DotIndex) && tgt.a >= 0 &&
                            tgt.a < (int)pf2.exprs.size())
                            markBad(keyOf(pf2.exprs[(size_t)tgt.a], fid));
                    }
                    if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                        markBad(keyOf(pf2.exprs[(size_t)e.a], fid));
                    if (e.kind == ExprKind::Index && e.a >= 0 && e.a < (int)pf2.exprs.size())
                        markBad(keyOf(pf2.exprs[(size_t)e.a], fid));
                    if (e.kind == ExprKind::Call && e.callSite >= 0) {
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                            const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                    e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                    markBad(keyOf(pf2.exprs[(size_t)e.args[j]], fid));
                            }
                        }
                        const std::string last = e.parts.empty() ? std::string() : e.parts.back();
                        if ((last == "address" || last == "getaddress") && !e.args.empty() &&
                            e.args[0] >= 0 && e.args[0] < (int)pf2.exprs.size())
                            markBad(keyOf(pf2.exprs[(size_t)e.args[0]], fid));
                    }
                }
            }
            // ---- 编译期求值器（纯 C++，无发射副作用） ----
            const auto bitsOfText = [](const std::string& txt, unsigned __int128& bits) -> bool {
                uint64_t lo = 0, hi = 0;
                if (!splitI128Text(txt, lo, hi)) return false;
                bits = ((unsigned __int128)hi << 64) | lo;
                return true;
            };
            const auto strU128 = [](unsigned __int128 v) -> std::string {
                if (v == 0) return "0";
                std::string d;
                while (v > 0) { d.push_back(char('0' + (int)(v % 10))); v /= 10; }
                std::reverse(d.begin(), d.end());
                return d;
            };
            const auto strI128 = [&](__int128 v) -> std::string {
                if (v >= 0) return strU128((unsigned __int128)v);
                return "-" + strU128((unsigned __int128)(-(v + 1)) + 1);
            };
            const auto toI128 = [&](const Rec& r, __int128& out) -> bool {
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
            };
            const auto toDouble = [&](const Rec& r, double& out) -> bool {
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
            };
            const auto digitVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'z') return c - 'a' + 10;
                if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
                return -1;
            };
            const auto frombaseRec = [&](const Rec& sr, const Rec& br, Rec& out) -> bool {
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
            };
            const auto tobaseRec = [&](const Rec& vr, const Rec& br, Rec& out) -> bool {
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
            };
            const auto convNumericRec = [&](const Rec& r, const std::string& canon, Rec& out) -> bool {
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
            };
            const auto encodeUtf8 = [](uint32_t cp, std::string& out) {
                if (cp < 0x80) out = std::string(1, char(cp));
                else if (cp < 0x800) out = std::string() + char(0xC0 | (cp >> 6)) + char(0x80 | (cp & 63));
                else if (cp < 0x10000) out = std::string() + char(0xE0 | (cp >> 12)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
                else out = std::string() + char(0xF0 | (cp >> 18)) + char(0x80 | ((cp >> 12) & 63)) + char(0x80 | ((cp >> 6) & 63)) + char(0x80 | (cp & 63));
            };
            const auto decodeFirst = [](const std::string& t, uint32_t& cp) -> bool {
                if (t.empty()) return false;
                const unsigned char b0 = (unsigned char)t[0];
                auto cont = [&](size_t i) -> int { return i < t.size() && (((unsigned char)t[i]) & 0xC0) == 0x80 ? ((unsigned char)t[i]) & 63 : -1; };
                if (b0 < 0x80) { cp = b0; return true; }
                if (b0 >= 0xC2 && b0 <= 0xDF) { const int c1 = cont(1); if (c1 < 0) return false; cp = ((b0 & 31) << 6) | c1; return true; }
                if (b0 >= 0xE0 && b0 <= 0xEF) { const int c1 = cont(1), c2 = cont(2); if (c1 < 0 || c2 < 0) return false; cp = ((b0 & 15) << 12) | (c1 << 6) | c2; return cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF); }
                if (b0 >= 0xF0 && b0 <= 0xF4) { const int c1 = cont(1), c2 = cont(2), c3 = cont(3); if (c1 < 0 || c2 < 0 || c3 < 0) return false; cp = ((b0 & 7) << 18) | (c1 << 12) | (c2 << 6) | c3; return cp >= 0x10000 && cp <= 0x10FFFF; }
                return false;
            };
            std::unordered_map<std::string, Rec> curVal;  // 顺序扫描中的当前值（按语句执行序, 后写覆盖前写）
            // 终值准入追踪：定写/读序号与污染集（多写顺序场景按终值零存储判定，见准入段）
            long long seqCtr = 0;
            std::unordered_map<std::string, long long> lastWriteSeq, lastReadSeq;
            std::unordered_set<std::string> seqTaint;
            std::unordered_map<std::string, long long> firstReadSeq, fwdFirstWriteSeq, fwdLastWriteSeq;
            std::unordered_set<std::string> fwdTaint;
            std::unordered_map<std::string, int> fwdFile;
            const auto noteRead = [&](const std::string& k, int fid2) {
                if (k.empty()) return;
                const long long sq = ++seqCtr;
                lastReadSeq[k] = sq;
                if (!firstReadSeq.count(k)) firstReadSeq[k] = sq;
                const auto fit = fwdFile.find(k);
                if (fit != fwdFile.end() && fit->second != fid2) fwdTaint.insert(k);  // 跨文件读写：直传域外
            };
            const auto noteWrite = [&](const std::string& k) { if (!k.empty()) lastWriteSeq[k] = ++seqCtr; };
            const auto noteErase = [&](const std::string& k) { if (!k.empty()) seqTaint.insert(k); };
            const auto noteWriteAny = [&](const std::string& k, int fid2) {
                if (k.empty()) return;
                const long long sq = ++seqCtr;
                if (!fwdFirstWriteSeq.count(k)) { fwdFirstWriteSeq[k] = sq; fwdFile[k] = fid2; }
                else if (fwdFile[k] != fid2) fwdTaint.insert(k);
                fwdLastWriteSeq[k] = sq;
            };
            const auto noteEraseF = [&](const std::string& k) { if (!k.empty()) fwdTaint.insert(k); };
            const std::function<bool(const ParsedFile&, int, int, Rec&)> evalExpr =
                [&](const ParsedFile& pf2, int fid, int idx, Rec& out) -> bool {
                if (idx < 0 || idx >= (int)pf2.exprs.size()) return false;
                const Expr& e = pf2.exprs[(size_t)idx];
                switch (e.kind) {
                    case ExprKind::Literal:
                        out = Rec{e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, e.basicType};
                        return true;
                    case ExprKind::Name: {
                        const auto dk = resolveName(e, fid);
                        if (!dk.first) return false;
                        const auto it = curVal.find(dk.second);
                        if (it == curVal.end()) { noteRead(dk.second, fid); noteErase(dk.second); return false; }  // 未定值读：污染该键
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
            };
            const auto evalVar = [&](const VarStmt& vs, int fid, Rec& out) -> bool {
                switch (vs.valueKind) {
                    case VarValueKind::BasicLit:
                        out = Rec{vs.basicKind, vs.intText, vs.floatValue, vs.boolValue, vs.textValue, vs.basicType};
                        return true;
                    case VarValueKind::TrueLit: out = Rec{BasicKind::Bool, "", 0.0, true, "", "bool"}; return true;
                    case VarValueKind::FalseLit: out = Rec{BasicKind::Bool, "", 0.0, false, "", "bool"}; return true;
                    case VarValueKind::NoneLit: out = Rec{BasicKind::None, "", 0.0, false, "", "none"}; return true;
                    case VarValueKind::Expr: {
                        if (vs.clearValue) { out = Rec{BasicKind::None, "", 0.0, false, "", "none"}; return true; }
                        const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                        return evalExpr(pf2, fid, vs.exprIndex, out);
                    }
                    default: return false;
                }
            };
            // 顺序扫描: 按顶层语句执行序求值 (后写覆盖前写), 结果存 initRec 供单写格零存储判定;
            // 条件语句体内的写一律抹除当前值, 函数体内的读写已在上文 bad 扫描中排除
            std::unordered_map<std::string, Rec> initRec;
            {
                std::function<void(const ParsedFile&, int, int, bool)> applyExpr;
                applyExpr = [&](const ParsedFile& pf2, int fid, int idx, bool definite) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size()) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Assign) {
                        applyExpr(pf2, fid, e.b, definite);
                        if (e.a < 0 || e.a >= (int)pf2.exprs.size()) return;
                        const Expr& tgt = pf2.exprs[(size_t)e.a];
                        if (tgt.kind == ExprKind::Name) {
                            const auto dk = resolveName(tgt, fid);
                            if (!dk.first || dk.second.empty()) return;
                            Rec r;
                            if (definite && evalExpr(pf2, fid, e.b, r)) { curVal[dk.second] = r; noteWrite(dk.second); noteWriteAny(dk.second, fid); }
                            else {
                                curVal.erase(dk.second); noteErase(dk.second);
                                if (definite) noteWriteAny(dk.second, fid);  // 不可评定写：运行期值存在（非常量）
                                else noteEraseF(dk.second);                   // 条件写：值不确定
                            }
                        } else if (tgt.a >= 0 && tgt.a < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                            if (dk.first && !dk.second.empty()) { curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                        }
                        return;
                    }
                    if (e.kind == ExprKind::ArrowSeg) {
                        applyExpr(pf2, fid, e.b, definite);
                        if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                            if (dk.first && !dk.second.empty()) { curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                        }
                        return;
                    }
                    if (e.kind == ExprKind::Name) {
                        const auto dk = resolveName(e, fid);
                        if (dk.first && !dk.second.empty()) {
                            if (curVal.count(dk.second)) noteRead(dk.second, fid);
                            else { noteRead(dk.second, fid); noteErase(dk.second); }  // 未定值读：污染该键
                        }
                        return;
                    }
                    applyExpr(pf2, fid, e.a, definite);
                    applyExpr(pf2, fid, e.b, definite);
                    for (const int ai : e.args) applyExpr(pf2, fid, ai, definite);
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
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
                        globalKeys.insert(dk.second);
                        if (vs.addrAliased || vs.addrDeadInit || vs.addrBind) { curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); return; }
                        Rec r;
                        if (evalVar(vs, fid, r)) {
                            r.fileId = fid;
                            curVal[dk.second] = r;
                            noteWrite(dk.second);
                            noteWriteAny(dk.second, fid);
                            if (!initRec.count(dk.second)) initRec[dk.second] = r;
                        } else { curVal.erase(dk.second); noteErase(dk.second); noteWriteAny(dk.second, fid); }
                    };
                    std::unordered_set<int> skipStmts;
                    for (const Ev& ev : evs) {
                        if (ev.kind == 2) { doVar(ev.idx); continue; }
                        const int si = ev.idx;
                        if (skipStmts.count(si)) continue;
                        const Stmt& st = pf2.stmts[(size_t)si];
                        if (st.kind == StmtKind::IfStmt || st.kind == StmtKind::WhileStmt || st.kind == StmtKind::SwitchStmt) {
                            applyExpr(pf2, fid, st.cond, false);
                            const int send = stmtSpanEnd(pf2.stmts, si);
                            for (int sj = si + 1; sj < send && sj < (int)pf2.stmts.size(); ++sj) {
                                const Stmt& ss = pf2.stmts[(size_t)sj];
                                if ((ss.kind == StmtKind::VarDeclStmt || ss.kind == StmtKind::UniqueStmt) &&
                                    ss.varIndex >= 0 && ss.varIndex < (int)pf2.variables.size()) {
                                    const auto dk = dstOfVar(pf2.variables[(size_t)ss.varIndex], fid);
                                    if (dk.first && !dk.second.empty()) { curVal.erase(dk.second); noteErase(dk.second); noteEraseF(dk.second); }
                                }
                                if (ss.expr >= 0) applyExpr(pf2, fid, ss.expr, false);
                                skipStmts.insert(sj);
                            }
                            continue;
                        }
                        if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                            st.varIndex >= 0 && st.varIndex < (int)pf2.variables.size()) {
                            doVar(st.varIndex);
                            continue;
                        }
                        if (st.kind == StmtKind::BindStmt || st.kind == StmtKind::DeleteStmt || st.kind == StmtKind::DestructureStmt) {
                            for (const auto& kv2 : curVal) { noteErase(kv2.first); noteEraseF(kv2.first); }
                            curVal.clear();
                            continue;
                        }
                        if (st.expr >= 0) applyExpr(pf2, fid, st.expr, true);
                    }
                }
            }
            // 顶层调用（emitModuleTopInit 调用事件）的实参读不走语句扫描：读到过的键一律污染（保守拒绝）
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                std::function<void(int, int)> scanReads;
                scanReads = [&](int idx, int depth) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size() || depth > 64) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Name) {
                        const auto dk = resolveName(e, fid);
                        if (dk.first && !dk.second.empty()) noteErase(dk.second);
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
            // 准入（终值口径）：顺序终值编译期可确定、无污染（条件写/不可评写/清空/未定读/顶层调用读均污染）、
            // 无早读（末读序号不早于末定写序号）、非 bad（函数内读写/索引基/取址/输出参等）→ 终值入常量格。
            // 多写顺序场景（如 a="a" 后 a=15）按终值零存储：中间写不落格、读点代入终值；单写场景与旧口径等价。
            for (const auto& kv : curVal) {
                const std::string& k = kv.first;
                if (!globalKeys.count(k)) continue;
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) continue;
                if (bad.count(k)) continue;
                if (seqTaint.count(k)) continue;
                const auto lw = lastWriteSeq.find(k);
                if (lw == lastWriteSeq.end()) continue;
                const auto lr = lastReadSeq.find(k);
                if (lr != lastReadSeq.end() && lr->second < lw->second) continue;
                constCellBySym[stripCopySuffix(k)] = kv.second;
            }
            // 重复打印常量字符串准入（P11）：全局变量声明值为已知字符串字面量、同键 VarStmt 恰一条、
            // 全程序无对该键的 Assign 写、全部读仅出现在顶层 print 的 ↑ 整数字面量重复基位置时，
            // 入常量格（零存储；箭头基读在顺序扫描中污染终值准入，此处按读点形态单独放行）。
            // print 读点按常量文本同一池指针连打 count+1 份直写输出（见 CodegenStmt PrintStmt）。
            {
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.enclosingFunc >= 0 || vs.addrBind || vs.addrAliased || vs.addrDeadInit) continue;
                        const auto dk = dstOfVar(vs, fid);
                        if (!dk.first || dk.second.empty()) continue;
                        const std::string& key = dk.second;
                        if (key.rfind("rpG$", 0) != 0 && key.rfind("rpB$", 0) != 0) continue;
                        const std::string skey = stripCopySuffix(key);
                        if (constCellBySym.count(skey)) continue;
                        int sameKey = 0;
                        for (const VarStmt& vs2 : pf2.variables) {
                            const auto dk2 = dstOfVar(vs2, fid);
                            if (dk2.first && dk2.second == key) ++sameKey;
                        }
                        if (sameKey != 1) continue;
                        std::string text;
                        bool ok = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) { text = vs.textValue; ok = true; }
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::String) { text = ve.textValue; ok = true; }
                        }
                        if (!ok) continue;
                        std::set<int> allowedNameIdx;
                        for (const Stmt& st : pf2.stmts) {
                            if (st.enclosingFunc >= 0 || st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)pf2.exprs.size()) continue;
                            const Expr& pe = pf2.exprs[(size_t)st.expr];
                            if (pe.kind != ExprKind::ArrowSeg || pe.arrowRun != "\xE2\x86\x91") continue;
                            if (pe.a < 0 || pe.b < 0 || pe.b >= (int)pf2.exprs.size()) continue;
                            const Expr& ce = pf2.exprs[(size_t)pe.b];
                            if (ce.kind != ExprKind::Literal || ce.basicKind != BasicKind::Int) continue;
                            long long cnt = -1;
                            try { cnt = std::stoll(ce.intText); } catch (...) { continue; }
                            if (cnt < 0 || cnt > 4096) continue;
                            const Expr& be = pf2.exprs[(size_t)pe.a];
                            if (be.kind == ExprKind::Name) {
                                const auto dk3 = resolveName(be, fid);
                                if (dk3.first && dk3.second == key) allowedNameIdx.insert(pe.a);
                            }
                        }
                        if (allowedNameIdx.empty()) continue;
                        bool bad2 = false;
                        for (int ei = 0; ei < (int)pf2.exprs.size() && !bad2; ++ei) {
                            const Expr& e = pf2.exprs[(size_t)ei];
                            if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                                const Expr& tgt = pf2.exprs[(size_t)e.a];
                                if (tgt.kind == ExprKind::Name) {
                                    const auto dk4 = resolveName(tgt, fid);
                                    if (dk4.first && dk4.second == key) bad2 = true;
                                }
                            }
                            if (!bad2 && e.kind == ExprKind::Name && !allowedNameIdx.count(ei)) {
                                const auto dk5 = resolveName(e, fid);
                                if (dk5.first && dk5.second == key) bad2 = true;
                            }
                        }
                        if (bad2) continue;
                        constCellBySym[skey] = ConstCellVal{BasicKind::String, "", 0.0, false, text, "string", fid};
                    }
                }
            }
            // SSA 直传准入：全局键、非 bad、非 fwdTaint（条件写/索引写/清空/别名绑/跨文件）、首写前无读
            // （firstReadSeq 不早于 fwdFirstWriteSeq）→ 写点登记 SSA、读点同函数直传，零格零存储。
            // 多写场景按写点逐次更新直传值；运行期值（如 random(10) 结果）亦然。
            for (const auto& kv : fwdFirstWriteSeq) {
                const std::string& k = kv.first;
                if (!globalKeys.count(k)) continue;
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) continue;
                if (bad.count(k)) continue;
                if (fwdTaint.count(k)) continue;
                if (constCellBySym.count(stripCopySuffix(k))) continue;
                const auto fr = firstReadSeq.find(k);
                if (fr != firstReadSeq.end() && fr->second < kv.second) continue;
                ssaForwardKeys.insert(stripCopySuffix(k));
            }
            // 寄存器 tag 准入：全局变量初值为编译期已知值（none/字符串字面量/i64 整数字面量），
            // 写为编译期已知值或运行时 int-64 表达式（kind3：tag 码与载荷 i64 寄存器各在汇合点 phi，
            // 如 if/else 一臂 a=random(10)、另一臂 a="hello" 时 1bit tag 按寄存器分派打印）、
            // 写仅在单个无穿透 switch 的 case 直属体内（switch 本身不在 if/while 跨度内），或单个顶层 if/else 的
            // 直属分支内（if 本身不嵌套于 if/while/switch 跨度、初始化段无同键写）、读仅出现在顶层 print
            // （含 print type(a) 只读选项类型、值内容不物化）、去重选项 ≤4（2bit tag 码）时入集：该变量零存储——
            // tag 码全程活在寄存器（写点直写码、汇合处 phi、无静态格无拷贝）、print 按 tag 寄存器分派。
            // switch 穷举操作数全域、或 if/else 两分支皆写时初值不可达可舍。
            {
                const auto knownFromParts = [](BasicKind bk, const std::string& text, const std::string& itext, RegTagOption& out) -> bool {
                    if (bk == BasicKind::None) { out = {0, ""}; return true; }
                    if (bk == BasicKind::String) { out = {1, text}; return true; }
                    if (bk == BasicKind::Int) {
                        if (itext.empty() || itext.find_first_not_of("0123456789-") != std::string::npos ||
                            std::count(itext.begin(), itext.end(), '-') > 1 ||
                            (itext[0] == '-' && itext.size() < 2)) return false;
                        try { (void)std::stoll(itext); } catch (...) { return false; }
                        out = {2, itext}; return true;
                    }
                    return false;
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    std::set<int> printExprs;
                    for (const Stmt& st : pf2.stmts)
                        if (st.enclosingFunc < 0 && st.kind == StmtKind::PrintStmt && st.expr >= 0) printExprs.insert(st.expr);
                    std::set<int> inSwitchSpan, inCondSpan;
                    for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                        const Stmt& st0 = pf2.stmts[(size_t)si];
                        if (st0.kind == StmtKind::SwitchStmt || st0.kind == StmtKind::IfStmt || st0.kind == StmtKind::WhileStmt) {
                            const int send = stmtSpanEnd(pf2.stmts, si);
                            for (int sj = si + 1; sj < send && sj < (int)pf2.stmts.size(); ++sj) {
                                if (st0.kind == StmtKind::SwitchStmt) inSwitchSpan.insert(sj);
                                else inCondSpan.insert(sj);
                            }
                        }
                    }
                    const auto knownLit = [&](const Expr& e, RegTagOption& out) -> bool {
                        return e.kind == ExprKind::Literal && knownFromParts(e.basicKind, e.textValue, e.intText, out);
                    };
                    const auto isRuntimeI64 = [&](int ei) -> bool {
                        // 运行时 int-64 表达式（random()/整数变量/运算式）：静态类型单成员 int-64 时作 kind3 载荷选项
                        if (ei < 0 || ei >= (int)pf2.exprs.size()) return false;
                        const auto& ts = pf2.exprs[(size_t)ei].typeSet;
                        return ts.size() == 1 && ts[0] == "int-64";
                    };
                    const std::function<bool(const VarStmt&, std::set<std::string>&, int)> refRecI64 =
                        [&](const VarStmt& rv, std::set<std::string>& seen, int depth) -> bool {
                            // 简单名引用右值（a=n，Parser 记 Ref 形态、无表达式节点）：源格全部值记录须为 int-64
                            if (depth > 8) return false;
                            VarStmt sv = rv;
                            sv.binding = rv.valueBinding; sv.cellScope = rv.valueScope;
                            sv.cellFile = rv.valueCellFile; sv.cellBlock = rv.valueCellBlock;
                            sv.cellName = rv.valueCellName; sv.slot = rv.valueSlot; sv.ownerFunc = rv.valueOwnerFunc;
                            if (sv.cellName.empty() && !rv.valueParts.empty()) sv.name = rv.valueParts.back();
                            const auto sdk = dstOfVar(sv, fid);
                            if (!sdk.first || sdk.second.empty()) return false;
                            if (!seen.insert(sdk.second).second) return false;  // 自引用/环引用拒绝
                            // 已检查 Name 读点口径：同路径同绑定的读点静态类型单成员 int-64（参数等无写记录形态入口）
                            for (const Expr& ne : pf2.exprs) {
                                if (ne.kind != ExprKind::Name || ne.parts != rv.valueParts || ne.bindKind != rv.valueBinding) continue;
                                if (isLocalish(ne.bindKind)) { if (ne.bindParam != rv.valueSlot) continue; }
                                else if (!rv.valueCellName.empty() && ne.bindCellName != rv.valueCellName) continue;
                                const auto& nts = ne.typeSet;
                                if (nts.size() == 1 && nts[0] == "int-64") return true;
                            }
                            bool any = false;
                            for (const VarStmt& r : pf2.variables) {
                                const auto dk = dstOfVar(r, fid);
                                if (!dk.first || dk.second != sdk.second) continue;
                                switch (r.valueKind) {
                                    case VarValueKind::ImplicitNone: continue;  // 裸声明记录不贡献类型
                                    case VarValueKind::BasicLit:
                                        if (r.basicKind == BasicKind::Int && normalizeTypeName(r.basicType) == "int-64") { any = true; continue; }
                                        return false;
                                    case VarValueKind::Expr:
                                        if (isRuntimeI64(r.exprIndex)) { any = true; continue; }
                                        return false;
                                    case VarValueKind::Ref:
                                        if (refRecI64(r, seen, depth + 1)) { any = true; continue; }
                                        return false;
                                    default: return false;  // TrueLit/FalseLit/NoneLit：非 int-64
                                }
                            }
                            return any;
                        };
                    const auto refIsRuntimeI64 = [&](const VarStmt& rv) -> bool {
                        std::set<std::string> seen;
                        return refRecI64(rv, seen, 0);
                    };
                    const auto targetKeyOf = [&](const Expr& assignE) -> std::string {
                        if (assignE.a < 0 || assignE.a >= (int)pf2.exprs.size()) return "";
                        const Expr& t = pf2.exprs[(size_t)assignE.a];
                        if (t.kind != ExprKind::Name) return "";
                        const auto dk = resolveName(t, fid);
                        return dk.first ? dk.second : std::string();
                    };
                    const auto stmtAssigns = [&](const Stmt& st, std::vector<int>& out) {
                        out.clear();
                        std::function<void(int)> rec = [&](int idx) {
                            if (idx < 0 || idx >= (int)pf2.exprs.size()) return;
                            const Expr& e = pf2.exprs[(size_t)idx];
                            if (e.kind == ExprKind::Assign) out.push_back(idx);
                            rec(e.a); rec(e.b);
                            for (int ai : e.args) rec(ai);
                        };
                        rec(st.expr); rec(st.cond);
                    };
                    const auto readsBadRoot = [&](int root, const std::string& key) -> bool {
                        bool bad = false;
                        const bool rootIsPrint = printExprs.count(root) > 0;  // print 根内读（含 type(a) 实参）为允许读点
                        std::function<void(int, bool)> rec = [&](int idx, bool isTarget) {
                            if (idx < 0 || idx >= (int)pf2.exprs.size() || bad) return;
                            const Expr& e = pf2.exprs[(size_t)idx];
                            if (e.kind == ExprKind::Assign) {
                                rec(e.a, true); rec(e.b, false);
                                for (int ai : e.args) rec(ai, false);
                                return;
                            }
                            if (e.kind == ExprKind::Name && !isTarget) {
                                const auto dk = resolveName(e, fid);
                                if (dk.first && dk.second == key && !printExprs.count(idx) && !rootIsPrint) bad = true;
                            }
                            rec(e.a, isTarget); rec(e.b, isTarget);
                            for (int ai : e.args) rec(ai, isTarget);
                        };
                        rec(root, false);
                        return bad;
                    };
                    const std::function<bool(int, long long&)> scrutRange = [&](int exprIdx, long long& n) -> bool {
                        if (exprIdx < 0 || exprIdx >= (int)pf2.exprs.size()) return false;
                        const Expr& e0 = pf2.exprs[(size_t)exprIdx];
                        const Expr* ce = &e0;
                        if (e0.kind == ExprKind::Name) {
                            const auto dk = resolveName(e0, fid);
                            if (!dk.first) return false;
                            const Expr* found = nullptr;
                            for (const auto& vs2 : pf2.variables) {
                                const auto dk2 = dstOfVar(vs2, fid);
                                if (dk2.first && dk2.second == dk.second && vs2.valueKind == VarValueKind::Expr &&
                                    vs2.exprIndex >= 0 && vs2.exprIndex < (int)pf2.exprs.size()) { found = &pf2.exprs[(size_t)vs2.exprIndex]; break; }
                            }
                            if (!found) return false;
                            ce = found;
                        }
                        if (ce->kind != ExprKind::Call || ce->parts.size() != 1 || ce->parts[0] != "random" || ce->args.size() != 1) return false;
                        const Expr& ae = pf2.exprs[(size_t)ce->args[0]];
                        if (ae.kind != ExprKind::Literal || ae.basicKind != BasicKind::Int) return false;
                        try { n = std::stoll(ae.intText); } catch (...) { return false; }
                        return n > 0;
                    };
                    std::set<std::string> processedRegTagKeys;
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.enclosingFunc >= 0 || vs.addrBind || vs.addrAliased) continue;  // addrDeadInit（初值未被观察）对寄存器 tag 无害：初值码仅作 phi 无匹配边，不在此过滤
                        const auto dk = dstOfVar(vs, fid);
                        if (!dk.first || dk.second.empty()) continue;
                        const std::string& key = dk.second;
                        if (key.rfind("rpG$", 0) != 0 && key.rfind("rpB$", 0) != 0) continue;
                        if (!processedRegTagKeys.insert(key).second) continue;  // 同键影子 VarStmt 只处理一次
                        // 同键可有多条 VarStmt（case 体赋值各生成影子记录）：初值以源码位置最早的那条（真声明）为准
                        int declVar = -1;
                        for (int vi2 = 0; vi2 < (int)pf2.variables.size(); ++vi2) {
                            const auto dk2 = dstOfVar(pf2.variables[(size_t)vi2], fid);
                            if (!dk2.first || dk2.second != key) continue;
                            if (declVar < 0 ||
                                pf2.variables[(size_t)vi2].location.line < pf2.variables[(size_t)declVar].location.line ||
                                (pf2.variables[(size_t)vi2].location.line == pf2.variables[(size_t)declVar].location.line &&
                                 pf2.variables[(size_t)vi2].location.col < pf2.variables[(size_t)declVar].location.col))
                                declVar = vi2;
                        }
                        if (declVar < 0) continue;
                        const VarStmt& dvs = pf2.variables[(size_t)declVar];
                        RegTagOption initOpt;
                        bool ok = true;
                        if (dvs.valueKind == VarValueKind::BasicLit) ok = knownFromParts(dvs.basicKind, dvs.textValue, dvs.intText, initOpt);
                        else if (dvs.valueKind == VarValueKind::Expr && dvs.exprIndex >= 0 && dvs.exprIndex < (int)pf2.exprs.size()) {
                            ok = knownLit(pf2.exprs[(size_t)dvs.exprIndex], initOpt);
                            if (!ok && isRuntimeI64(dvs.exprIndex)) { initOpt = {3, ""}; ok = true; }  // 运行时 int 初值 kind3（穷举不可达可舍；非穷举时载荷取初值 SSA，见 storeInit）
                        }
                        else if (dvs.valueKind == VarValueKind::Ref && refIsRuntimeI64(dvs)) { initOpt = {3, ""}; ok = true; }  // 简单名引用 int 初值 kind3
                        else if (vs.valueKind == VarValueKind::NoneLit) initOpt = {0, ""};
                        else ok = false;
                        if (!ok) continue;
                        int switchSi = -1;
                        int ifSi = -1, ifSpanEnd = -1;
                        bool ifExhaustive = false;
                        int thenWrites = 0, elseWrites = 0;
                        bool bad = false;
                        std::vector<RegTagOption> armOpts;
                        std::vector<long long> caseVals;
                        bool caseNonlit = false;
                        const std::function<void(int, int, int&)> scanIfBranch = [&](int b0, int b1, int& wcnt) {
                            for (int sj = b0; sj < b1 && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                                const Stmt& bs = pf2.stmts[(size_t)sj];
                                if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0 &&
                                    bs.varIndex < (int)pf2.variables.size()) {
                                    const auto dk2 = dstOfVar(pf2.variables[(size_t)bs.varIndex], fid);
                                    if (dk2.first && dk2.second == key) {
                                        const VarStmt& wv = pf2.variables[(size_t)bs.varIndex];
                                        RegTagOption o;
                                        bool wok = true;
                                        if (wv.valueKind == VarValueKind::BasicLit) wok = knownFromParts(wv.basicKind, wv.textValue, wv.intText, o);
                                        else if (wv.valueKind == VarValueKind::Expr && wv.exprIndex >= 0 && wv.exprIndex < (int)pf2.exprs.size()) {
                                            if (!knownLit(pf2.exprs[(size_t)wv.exprIndex], o)) {
                                                if (isRuntimeI64(wv.exprIndex)) o = {3, ""};  // 运行时 int-64 写：kind3 载荷选项
                                                else wok = false;
                                            }
                                        }
                                        else if (wv.valueKind == VarValueKind::Ref) {
                                            if (refIsRuntimeI64(wv)) o = {3, ""};  // 简单名引用 int-64 变量：kind3 载荷选项
                                            else wok = false;
                                        }
                                        else if (wv.valueKind == VarValueKind::NoneLit) o = {0, ""};
                                        else wok = false;
                                        if (!wok) bad = true;
                                        else { armOpts.push_back(o); ++wcnt; }
                                        continue;
                                    }
                                }
                                if (bs.kind == StmtKind::IfStmt || bs.kind == StmtKind::WhileStmt || bs.kind == StmtKind::SwitchStmt) {
                                    const int send2 = stmtSpanEnd(pf2.stmts, sj);
                                    for (int sk = sj; sk < send2 && sk < (int)pf2.stmts.size() && !bad; ++sk) {
                                        const Stmt& ns = pf2.stmts[(size_t)sk];
                                        if ((ns.kind == StmtKind::VarDeclStmt || ns.kind == StmtKind::UniqueStmt) && ns.varIndex >= 0 &&
                                            ns.varIndex < (int)pf2.variables.size()) {
                                            const auto dk3 = dstOfVar(pf2.variables[(size_t)ns.varIndex], fid);
                                            if (dk3.first && dk3.second == key) bad = true;
                                        }
                                        std::vector<int> tmp;
                                        stmtAssigns(ns, tmp);
                                        for (int ai : tmp)
                                            if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                                    }
                                    continue;
                                }
                                std::vector<int> assigns;
                                stmtAssigns(bs, assigns);
                                for (int ai : assigns) {
                                    const Expr& ae = pf2.exprs[(size_t)ai];
                                    if (targetKeyOf(ae) != key) continue;
                                    RegTagOption o;
                                    bool aok = false;
                                    if (ae.b >= 0 && ae.b < (int)pf2.exprs.size()) {
                                        if (knownLit(pf2.exprs[(size_t)ae.b], o)) aok = true;
                                        else if (isRuntimeI64(ae.b)) { o = {3, ""}; aok = true; }  // 运行时 int-64：kind3 载荷选项
                                    }
                                    if (!aok) bad = true;
                                    else { armOpts.push_back(o); ++wcnt; }
                                }
                            }
                        };
                        for (int si = 0; si < (int)pf2.stmts.size() && !bad; ++si) {
                            const Stmt& st = pf2.stmts[(size_t)si];
                            if (st.enclosingFunc >= 0) continue;
                            if (ifSi >= 0 && si > ifSi && si < ifSpanEnd) continue;  // 指定 if 体内语句已在分支扫描收集
                            if (st.kind == StmtKind::IfStmt) {
                                if (inSwitchSpan.count(si) || inCondSpan.count(si)) { bad = true; break; }
                                const int prevIfSi = ifSi;
                                ifSi = si;
                                ifSpanEnd = stmtSpanEnd(pf2.stmts, si);
                                for (int sj = st.initBegin; sj < st.initEnd && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                                    const Stmt& is2 = pf2.stmts[(size_t)sj];
                                    if ((is2.kind == StmtKind::VarDeclStmt || is2.kind == StmtKind::UniqueStmt) && is2.varIndex >= 0 &&
                                        is2.varIndex < (int)pf2.variables.size()) {
                                        const auto dk4 = dstOfVar(pf2.variables[(size_t)is2.varIndex], fid);
                                        if (dk4.first && dk4.second == key) bad = true;
                                    }
                                    std::vector<int> ia;
                                    stmtAssigns(is2, ia);
                                    for (int ai : ia)
                                        if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                                }
                                const int tw0 = thenWrites, ew0 = elseWrites;
                                scanIfBranch(st.thenBegin, st.thenEnd, thenWrites);
                                const bool hasElse2 = st.elseBegin >= 0 && st.elseEnd > st.elseBegin;
                                if (hasElse2) scanIfBranch(st.elseBegin, st.elseEnd, elseWrites);
                                if (!bad && thenWrites == tw0 && elseWrites == ew0) {
                                    ifSi = prevIfSi;  // 本 if 无同键写：不指定，不拦截后续 switch 准入
                                    ifSpanEnd = prevIfSi >= 0 ? stmtSpanEnd(pf2.stmts, prevIfSi) : -1;
                                } else if (!bad && (prevIfSi >= 0 || switchSi >= 0)) bad = true;
                                else if (!bad) ifExhaustive = hasElse2 && thenWrites > tw0 && elseWrites > ew0;
                                continue;
                            }
                            if (st.kind == StmtKind::SwitchStmt) {
                                for (const auto& sc : st.cases) {
                                    if (sc.fallthrough) bad = true;
                                    if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)pf2.exprs.size()) {
                                        const Expr& ce = pf2.exprs[(size_t)sc.exprs[0]];
                                        RegTagOption co;
                                        if (knownLit(ce, co) && co.kind == 2) {
                                            try { caseVals.push_back(std::stoll(co.text)); } catch (...) { caseNonlit = true; }
                                        } else caseNonlit = true;
                                    } else caseNonlit = true;
                                    for (int sj = sc.begin; sj < sc.end && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                                        const Stmt& bs = pf2.stmts[(size_t)sj];
                                        if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0 &&
                                            bs.varIndex < (int)pf2.variables.size()) {
                                            // case 体写形态之一: VarDeclStmt + 影子 VarStmt（值在变量记录上）
                                            const auto dk2 = dstOfVar(pf2.variables[(size_t)bs.varIndex], fid);
                                            if (dk2.first && dk2.second == key) {
                                                if (switchSi < 0) switchSi = si;
                                                else if (switchSi != si) bad = true;
                                                const VarStmt& wv = pf2.variables[(size_t)bs.varIndex];
                                                RegTagOption o;
                                                bool wok = true;
                                                if (wv.valueKind == VarValueKind::BasicLit) wok = knownFromParts(wv.basicKind, wv.textValue, wv.intText, o);
                                                else if (wv.valueKind == VarValueKind::Expr && wv.exprIndex >= 0 && wv.exprIndex < (int)pf2.exprs.size()) {
                                                    if (!knownLit(pf2.exprs[(size_t)wv.exprIndex], o)) {
                                                        if (isRuntimeI64(wv.exprIndex)) o = {3, ""};  // 运行时 int-64 写：kind3 载荷选项
                                                        else wok = false;
                                                    }
                                                }
                                                else if (wv.valueKind == VarValueKind::Ref) {
                                                    if (refIsRuntimeI64(wv)) o = {3, ""};  // 简单名引用 int-64 变量：kind3 载荷选项
                                                    else wok = false;
                                                }
                                                else if (wv.valueKind == VarValueKind::NoneLit) o = {0, ""};
                                                else wok = false;
                                                if (!wok) bad = true;
                                                else armOpts.push_back(o);
                                                continue;
                                            }
                                        }
                                        if (bs.kind == StmtKind::IfStmt || bs.kind == StmtKind::WhileStmt || bs.kind == StmtKind::SwitchStmt) {
                                            const int send2 = stmtSpanEnd(pf2.stmts, sj);
                                            std::vector<int> tmp;
                                            for (int sk = sj; sk < send2 && sk < (int)pf2.stmts.size() && !bad; ++sk) {
                                                stmtAssigns(pf2.stmts[(size_t)sk], tmp);
                                                for (int ai : tmp)
                                                    if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                                            }
                                            continue;
                                        }
                                        std::vector<int> assigns;
                                        stmtAssigns(bs, assigns);
                                        for (int ai : assigns) {
                                            const Expr& ae = pf2.exprs[(size_t)ai];
                                            if (targetKeyOf(ae) != key) continue;
                                            if (switchSi < 0) switchSi = si;
                                            else if (switchSi != si) bad = true;
                                            RegTagOption o;
                                            bool aok = false;
                                            if (ae.b >= 0 && ae.b < (int)pf2.exprs.size()) {
                                                if (knownLit(pf2.exprs[(size_t)ae.b], o)) aok = true;
                                                else if (isRuntimeI64(ae.b)) { o = {3, ""}; aok = true; }  // 运行时 int-64：kind3 载荷选项
                                            }
                                            if (!aok) bad = true;
                                            else armOpts.push_back(o);
                                        }
                                    }
                                }
                                continue;
                            }
                            if (inSwitchSpan.count(si)) continue;
                            if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) && st.varIndex >= 0 &&
                                st.varIndex != declVar && st.varIndex < (int)pf2.variables.size()) {
                                const auto dk2 = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                                if (dk2.first && dk2.second == key) bad = true;  // switch 外的同键声明写：不准入
                            }
                            std::vector<int> assigns;
                            stmtAssigns(st, assigns);
                            for (int ai : assigns)
                                if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                        }
                        if (bad || armOpts.empty()) continue;
                        if (switchSi >= 0 && ifSi >= 0) continue;  // 写点横跨 switch 与 if 两种汇合结构：不准入
                        if (switchSi < 0 && ifSi < 0) continue;
                        if (switchSi >= 0 && inCondSpan.count(switchSi)) continue;  // switch 嵌在 if/while 跨度内：tag 状态无汇合点，不准入
                        if (switchSi >= 0) {
                            const Stmt& sws = pf2.stmts[(size_t)switchSi];
                            const auto isI64ts = [&](int ei) -> bool {
                                if (ei < 0 || ei >= (int)pf2.exprs.size()) return false;
                                const auto& ts = pf2.exprs[(size_t)ei].typeSet;
                                return ts.size() == 1 && ts[0] == "int-64";
                            };
                            if (!isI64ts(sws.expr)) continue;  // typed switch 快路径(寄存器操作数)不可达：不准入
                            bool caseTsBad = false;
                            for (const auto& sc : sws.cases)
                                if (sc.exprs.size() != 1 || !isI64ts(sc.exprs[0])) caseTsBad = true;
                            if (caseTsBad) continue;
                        }
                        for (const Stmt& st : pf2.stmts) {
                            if (readsBadRoot(st.expr, key) || readsBadRoot(st.cond, key)) { bad = true; break; }
                            if (st.kind == StmtKind::SwitchStmt) {
                                for (const auto& sc : st.cases)
                                    for (int ei : sc.exprs)
                                        if (readsBadRoot(ei, key)) { bad = true; break; }
                            }
                        }
                        if (!bad) {
                            for (const auto& vs2 : pf2.variables)
                                if (vs2.valueKind == VarValueKind::Expr && vs2.exprIndex >= 0 && readsBadRoot(vs2.exprIndex, key)) { bad = true; break; }
                        }
                        if (bad) continue;
                        bool exhaustive = false;
                        {
                            long long rn = -1;
                            if (switchSi >= 0 && !caseNonlit && scrutRange(pf2.stmts[(size_t)switchSi].expr, rn)) {
                                std::set<long long> cs(caseVals.begin(), caseVals.end());
                                exhaustive = (long long)cs.size() == rn && (long long)caseVals.size() == rn;
                                if (exhaustive)
                                    for (long long v : cs)
                                        if (v < 0 || v >= rn) exhaustive = false;
                            }
                        }
                        if (ifSi >= 0 && ifExhaustive) exhaustive = true;  // if/else 两分支皆写：初值不可达
                        std::vector<RegTagOption> opts;
                        const auto addOpt = [&](const RegTagOption& o) {
                            for (const auto& x : opts)
                                if (x.kind == o.kind && x.text == o.text) return;
                            opts.push_back(o);
                        };
                        if (!exhaustive) addOpt(initOpt);
                        for (const auto& o : armOpts) addOpt(o);
                        if (opts.empty() || opts.size() > 4) continue;  // tag 限 2bit：至多 4 个值选项（同值写折叠为一个选项）
                        regTagKeys.insert(stripCopySuffix(key));
                        regTagOptions[stripCopySuffix(key)] = opts;
                    }
                }
            }
        }

        // 阶段三：编译期已知内容求值与参数事实传播（原 computeKinds 内联段）
        void Emitter::kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                        std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                        std::vector<Edge>& edges) {
            // ---- 编译期已知内容求值（任意文件）：字面量/拼接/单 ↑ 重复、自重复，与 constStringOfExpr 同口径 ----
            KnownState ks(&constIntByKey);
            for (int fid = 0; fid < filePathsSize(); ++fid)
                kindsKnownContentFile(ks, cells, slots, paramIn, nameKeys, indexBases, edges, fid);
            // 引用边固定点传播
            for (int iter = 0; iter < 64; ++iter) {
                bool changed = false;
                for (const Edge& ed : edges) {
                    Acc* dst = accFor(cells, slots, ed.dstCell, ed.dst);
                    Acc* src = accFor(cells, slots, ed.srcCell, ed.src);
                    if (!dst || !src || dst == src) continue;
                    for (const std::string& t : src->types)
                        if (dst->types.insert(t).second) changed = true;
                    if (src->hasAssign && !dst->hasAssign) { dst->hasAssign = true; changed = true; }
                    if (src->bad && !dst->bad) { dst->bad = true; changed = true; }
                    for (const TupleShape& sh : src->shapes) {
                        bool seen = false;
                        for (const TupleShape& ds : dst->shapes) if (shapeSigOf(ds) == shapeSigOf(sh)) seen = true;
                        if (!seen) { dst->shapes.push_back(sh); changed = true; }
                    }
                }
                if (!changed) break;
            }
            for (const auto& bk : indexBases) {
                Acc* a = accFor(cells, slots, bk.first, bk.second);
                if (a && a->types.size() == 1 && *a->types.begin() == "tuple") a->bad = true;
            }
            // 输入参数类型并入槽累积（槽内重赋值与实参同格）
            for (const auto& kv : paramIn) {
                Acc& sa = slots[kv.first];
                for (const std::string& t : kv.second.types) sa.types.insert(t);
                sa.hasAssign = sa.hasAssign || kv.second.hasAssign;
                sa.bad = sa.bad || kv.second.bad;
                for (const TupleShape& sh : kv.second.shapes) sa.shapes.push_back(sh);
                if (kv.second.strInlineBad) sa.strInlineBad = true;
                if (kv.second.inlineLen > sa.inlineLen) sa.inlineLen = kv.second.inlineLen;
            }
            for (const auto& kv : paramIn) {
                if (kv.second.strInlineBad || kv.second.inlineLen <= 0) continue;
                Acc& sa = slots[kv.first];
                // 入口按参数定长从实参缓冲拷入：实参长必须与格宽相等（不等回退指针槽+伴随）
                if (sa.inlineLen != kv.second.inlineLen) sa.strInlineBad = true;
            }
        }

        void Emitter::kindsKnownContentFile(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                            std::map<std::string, Acc>& paramIn,
                                            std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                            std::set<std::pair<bool, std::string>>& indexBases,
                                            std::vector<Edge>& edges, int fid) {
            const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
            kindsKnownVars(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownExprs(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownStmts(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
            kindsKnownDefaults(ks, cells, slots, paramIn, nameKeys, indexBases, edges, pf2, fid);
        }

        void Emitter::kindsKnownVars(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 变量记录：声明/赋值的取值类型进目标格 ----
            for (const VarStmt& vs : pf2.variables) {
                const auto dst = dstOfVar(vs, fid);
                Acc* a = accFor(cells, slots, dst.first, dst.second);
                if (!a) continue;
                if (vs.cellTerminator) a->needsTerminator = true;  // ExprCheck 标记：该格需尾随 \0 槽
                if (!vs.name.empty())
                    nameKeys[std::to_string(fid) + "|" + vs.name].push_back(dst);
                if (vs.heap) a->bad = true;  // 是否堆变量只看左侧 *（heap），不看 shared/unique/unsafe
                if (vs.binding == VarBinding::PrivateGlobal && vs.enclosingFunc >= 0 &&
                    keysFor(fid, vs.enclosingFunc).size() > 1)
                    a->bad = true;
                if (vs.form == VarForm::ImportBind && vs.valueKind == VarValueKind::NoneLit) continue;
                if (vs.form == VarForm::ExternDecl) continue;
                // 输入参数的声明记录不携带取值（实参/缺省另行汇总），隐式 none 不计入
                const bool isInParam = vs.binding == VarBinding::Param && vs.enclosingFunc >= 0 &&
                    vs.slot >= 0 && vs.slot < (int)pf2.functions[(size_t)vs.enclosingFunc].params.size() &&
                    !pf2.functions[(size_t)vs.enclosingFunc].params[(size_t)vs.slot].output;
                switch (vs.valueKind) {
                    case VarValueKind::Expr: {
                        if (vs.clearValue || vs.exprIndex < 0) { addTypes(*a, {"none"}); break; }
                        const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                        if (vs.addrBind && vs.addrTargetExpr >= 0 && vs.addrTargetExpr < (int)pf2.exprs.size()) {
                            // address(getaddress(目标))：直接字面量/变量名目标时格即目标格（RHS 地址记号不进格）；
                            // 字面量包装的临时目标（bytes("…")/str("…")）逃逸成普通格但内容编译期已知，事实照记；
                            // 其余临时目标（bytes(s) 等）不拦截，按常规取值类型处理
                            const Expr& te = pf2.exprs[(size_t)vs.addrTargetExpr];
                            int litB = -1; std::string litT;
                            if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::String) { litB = 0; litT = te.textValue; }
                            else if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::Bytes) { litB = 1; litT = te.textValue; }
                            else if (te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                     (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 &&
                                     te.args[0] >= 0 && te.args[0] < (int)pf2.exprs.size()) {
                                const Expr& ae = pf2.exprs[(size_t)te.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                    litB = te.parts[0] == "bytes" ? 1 : 0; litT = ae.textValue;
                                }
                            }
                            // 初值已死（包装/临时目标）：不记格、不计格宽，只看其后活下来的赋值；
                            // 直接字面量/变量目标仍按原口径登记（池格/源格事实）
                            if (vs.addrDeadInit && te.kind != ExprKind::Literal) break;
                            if (litB < 0 && !vs.addrAliased && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1) {
                                // 包装临时目标的实参长度编译期已知（bytes(s)/str(s)）：逃逸成自身格，格宽按已知长度定型
                                const long long L = ks.lenOfPF(pf2, fid, te.args[0], 0);
                                if (L >= 0) {
                                    if (te.parts[0] == "bytes") {
                                        addTypes(*a, {"bytes"});
                                        KnownState::noteBytesAssignLen(*a, true, L);
                                    } else {
                                        addTypes(*a, {"string"});
                                        if (L > a->inlineLen) a->inlineLen = L;
                                        ks.noteExactStrLen(dst, L);
                                    }
                                    break;
                                }
                            }
                            if (vs.addrAliased || litB >= 0) {
                                if (litB == 0) {
                                    addTypes(*a, {"string"});
                                    KnownState::noteStrAssign(*a, true, litT);
                                    ks.noteExactStrLen(dst, (long long)litT.size());
                                } else if (litB == 1) {
                                    addTypes(*a, {"bytes"});
                                    KnownState::noteBytesAssign(*a, true, litT);
                                } else if (te.kind == ExprKind::Name) {
                                    const auto src = resolveName(te, fid);
                                    if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                                    else addTypes(*a, {"none"});
                                } else addTypes(*a, {"none"});
                                break;
                            }
                        }
                        if (isInParam && vs.valueKind == VarValueKind::ImplicitNone) break;
                        if (!ve.dead) addTypes(*a, ve.typeSet);  // 死分支初值未被检查（typeSet 空），不记账
                        addShapeFrom(*a, pf2, vs.exprIndex);
                        if (!isInParam) {
                            bool hasStrT = false, hasBytesT = false;
                            for (const std::string& tt : ve.typeSet) {
                                const std::string nt2 = normalizeTypeName(tt);
                                if (nt2 == "string") hasStrT = true;
                                if (nt2 == "bytes") hasBytesT = true;
                            }
                            if (hasStrT) { std::string cs;
                                if (ks.constStrPF(pf2, fid, vs.exprIndex, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dst, (long long)cs.size()); }
                                else { const long long L = ks.lenOfPF(pf2, fid, vs.exprIndex, 0);
                                       if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dst, L); }
                                       else if (vs.strMaxLen > a->inlineLen) { a->inlineLen = vs.strMaxLen; a->needsTerminator = true; }
                                       else if (vs.strMaxLen < 0) a->strInlineBad = true;
                                       else a->needsTerminator = true; } }
                            if (hasBytesT) {
                                if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                    KnownState::noteBytesAssign(*a, true, ve.textValue);
                                else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                    std::string cs;
                                    if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                    else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                }
                                else a->strInlineBad = true;
                            }
                        }
                        if (ve.kind == ExprKind::Name) {
                            const auto src = resolveName(ve, fid);
                            if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                        }
                        break;
                    }
                    case VarValueKind::Ref: {
                        a->strInlineBad = true;
                        if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0)
                            edges.push_back({dst.first, dst.second, false, slotKeyOf(fid, vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, vs.valueSlot)});
                        else if (vs.valueBinding == VarBinding::BlockGlobal || vs.valueBinding == VarBinding::TrueGlobal ||
                                 vs.valueBinding == VarBinding::PrivateGlobal || vs.valueBinding == VarBinding::LiteralGlobal) {
                            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                            const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? fid : vs.valueCellFile;
                            const std::string sym = cellSymOf(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, vs.enclosingFunc);
                            if (!sym.empty()) edges.push_back({dst.first, dst.second, true, sym});
                        } else addTypes(*a, {"none"});
                        break;
                    }
                    case VarValueKind::ImplicitNone:
                        if (!isInParam) addTypes(*a, {"none"});
                        break;
                    default:
                        addTypes(*a, {basicTypeOfVar(vs)});
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Bytes)
                            KnownState::noteBytesAssign(*a, true, vs.textValue);
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                            KnownState::noteStrAssign(*a, true, vs.textValue);
                            ks.noteExactStrLen(dst, (long long)vs.textValue.size());
                        }
                        else if (basicTypeOfVar(vs) == "string") a->strInlineBad = true;
                        break;
                }
                if (vs.clearValue) addTypes(*a, {"none"});
            }
        }

        void Emitter::kindsKnownExprs(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 表达式：赋值目标、读取点、调用实参 ----
            for (const Expr& e : pf2.exprs) {
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                    !e.bindModule && !e.bindFuncOnly &&
                    (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                     e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                     e.bindKind == VarBinding::LiteralGlobal)) {
                    const auto rk = resolveName(e, fid);
                    Acc* ra = accFor(cells, slots, rk.first, rk.second);
                    if (ra) {
                        ra->hasRead = true;
                        if (!e.dead && e.typeSet.empty() && e.bindKind != VarBinding::LiteralGlobal) ra->bad = true;  // 死分支内未检查表达式不判坏
                        for (const std::string& t : e.typeSet) ra->readTypes.insert(t);
                        if (e.movedFrom) addTypes(*ra, {"none"});
                    }
                }
                if (e.kind == ExprKind::Assign && e.a >= 0) {
                    const Expr& tgt = pf2.exprs[(size_t)e.a];
                    if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                        const auto dk = resolveName(tgt, fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) {
                            if (e.b < 0) addTypes(*a, {"none"});
                            else {
                                const Expr& ve = pf2.exprs[(size_t)e.b];
                                if (!ve.dead) addTypes(*a, ve.typeSet);
                                addShapeFrom(*a, pf2, e.b);
                                { bool hasStrT = false, hasBytesT = false;
                                  for (const std::string& tt : ve.typeSet) {
                                      const std::string nt2 = normalizeTypeName(tt);
                                      if (nt2 == "string") hasStrT = true;
                                      if (nt2 == "bytes") hasBytesT = true;
                                  }
                                  if (hasStrT) { std::string cs;
                                      if (ks.constStrPF(pf2, fid, e.b, cs)) { KnownState::noteStrAssign(*a, true, cs); ks.noteExactStrLen(dk, (long long)cs.size()); }
                                      else { const long long L = ks.lenOfPF(pf2, fid, e.b, 0);
                                             if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; ks.noteExactStrLen(dk, L); }
                                             else if (ve.strMaxLen > a->inlineLen) { a->inlineLen = ve.strMaxLen; a->needsTerminator = true; }
                                             else if (ve.strMaxLen < 0) a->strInlineBad = true;
                                             else a->needsTerminator = true; } }
                                  if (hasBytesT) {
                                      if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                          KnownState::noteBytesAssign(*a, true, ve.textValue);
                                      else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                          std::string cs;
                                          if (ks.constStrPF(pf2, fid, ve.args[0], cs)) KnownState::noteBytesAssign(*a, true, cs);
                                          else KnownState::noteBytesAssignLen(*a, true, ks.lenOfPF(pf2, fid, ve.args[0], 0));
                                      }
                                      else a->strInlineBad = true;
                                  } }
                                if (ve.kind == ExprKind::Name) {
                                    const auto src = resolveName(ve, fid);
                                    if (!src.second.empty()) edges.push_back({dk.first, dk.second, src.first, src.second});
                                }
                            }
                        }
                    } else if (tgt.kind == ExprKind::Index && tgt.a >= 0) {
                        const Expr& base = pf2.exprs[(size_t)tgt.a];
                        if (base.kind == ExprKind::Name) indexBases.insert(resolveName(base, fid));
                    }
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    // 右操作数名字不再无条件判坏：并集只是静态分析的类型集合（02 篇），
                    // 右操作数按其静态类型原生存放。仅当左操作数写回且与右操作数同格时，
                    // 旧路径「逐步重读右边」需要动态格；左写回本身同时取消该格内容内联资格。
                    bool leftWriteback = false;
                    std::pair<bool, std::string> leftKey{false, ""};
                    if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                        const Expr& le = pf2.exprs[(size_t)e.a];
                        if (le.kind == ExprKind::Name) {
                            leftKey = resolveName(le, fid);
                            leftWriteback = !leftKey.second.empty();
                            if (leftWriteback) {
                                Acc* la = accFor(cells, slots, leftKey.first, leftKey.second);
                                // 池格写回已跳过（死写消除）：不取消池格内容内联资格、不按写回记账
                                if (la && le.bindKind != VarBinding::LiteralGlobal) {
                                    la->strInlineBad = true; la->arrowWrite = true;
                                    if (!e.typeSet.empty()) addTypes(*la, e.typeSet);
                                    if (!le.typeSet.empty()) addTypes(*la, le.typeSet);
                                    if (e.b < 0 && (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93"))
                                        la->arrowBareInt = true;
                                }
                            }
                        }
                    }
                    if (leftWriteback && e.b >= 0 && e.b < (int)pf2.exprs.size() &&
                        pf2.exprs[(size_t)e.b].kind == ExprKind::Name) {
                        const auto dk = resolveName(pf2.exprs[(size_t)e.b], fid);
                        if (dk == leftKey) {
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a && !e.dead) { a->bad = true; a->arrowSameCell = true; }
                        }
                    }
                }
                if (e.kind == ExprKind::Call && e.callSite >= 0) {
                    const CallSite& cs = pf2.calls[(size_t)e.callSite];
                    if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                    const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                    for (size_t j = 0; j < e.args.size(); ++j) {
                        const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                        if (pi < 0 || pi >= (int)fnT.params.size()) continue;
                        const int ai = e.args[j];
                        if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                        if (fnT.params[(size_t)pi].output) {
                            const Expr& ae = pf2.exprs[(size_t)ai];
                            if (ae.kind == ExprKind::Name) {
                                const auto dk = resolveName(ae, fid);
                                if (!dk.second.empty()) {
                                    Acc* oa = accFor(cells, slots, dk.first, dk.second);
                                    if (oa) oa->strInlineBad = true;
                                    edges.push_back({dk.first, dk.second, false,
                                                     slotKeyOf(cs.targetFile, cs.targetFunc, pi)});
                                }
                            }
                        } else {
                            Acc& pa = paramIn[slotKeyOf(cs.targetFile, cs.targetFunc, pi)];
                            if (!pf2.exprs[(size_t)ai].dead) addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                            addShapeFrom(pa, pf2, ai);
                            // 参数内联候选：每个调用点实参内容须编译期已知且同长（入口按定长拷贝）
                            { std::string cs;
                              if (ks.constStrPF(pf2, fid, ai, cs)) {
                                  const long long L = (long long)cs.size();
                                  if (pa.inlineLen < 0) pa.inlineLen = L;
                                  else if (pa.inlineLen != L) pa.strInlineBad = true;
                              } else pa.strInlineBad = true; }
                        }
                    }
                }
            }
        }

        void Emitter::kindsKnownStmts(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 语句：解构、删除、范围变量、影子、unique ----
            for (const Stmt& st : pf2.stmts) {
                if (st.kind == StmtKind::DestructureStmt) {
                    for (const int ni : st.destructureNames) {
                        if (ni < 0 || ni >= (int)pf2.exprs.size()) continue;
                        const auto dk = resolveName(pf2.exprs[(size_t)ni], fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a && !pf2.exprs[(size_t)ni].dead) a->bad = true;
                    }
                }
                if (st.kind == StmtKind::DeleteStmt && !st.deleteName.empty()) {
                    const auto it = nameKeys.find(std::to_string(fid) + "|" + st.deleteName);
                    if (it != nameKeys.end())
                        for (const auto& dk : it->second) {
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a) addTypes(*a, {"none"});
                        }
                }
                if (st.kind == StmtKind::WhileStmt && st.rangeVarExpr >= 0 &&
                    !st.rangeEnds.empty() && st.rangeEnds[0] >= 0 &&
                    st.rangeEnds[0] < (int)pf2.exprs.size()) {
                    const auto dk = resolveName(pf2.exprs[(size_t)st.rangeVarExpr], fid);
                    Acc* a = accFor(cells, slots, dk.first, dk.second);
                    if (a && !pf2.exprs[(size_t)st.rangeEnds[0]].dead) addTypes(*a, pf2.exprs[(size_t)st.rangeEnds[0]].typeSet);
                }
                if (st.kind == StmtKind::UniqueStmt && st.varIndex >= 0 &&
                    st.varIndex < (int)pf2.variables.size()) {
                    const auto dk = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                    Acc* a = accFor(cells, slots, dk.first, dk.second);
                    if (a) a->bad = true;
                }
                for (const InitShadowInfo& info : st.initShadows) {
                    if (info.shadowRec < 0 || info.shadowRec >= (int)pf2.variables.size()) continue;
                    const VarStmt& sv = pf2.variables[(size_t)info.shadowRec];
                    const auto dk = dstOfVar(sv, fid);
                    if (dk.second.empty()) continue;
                    if (isLocalish(info.outerKind) && info.outerRec >= 0 &&
                        info.outerRec < (int)pf2.variables.size()) {
                        const VarStmt& ov = pf2.variables[(size_t)info.outerRec];
                        if (ov.slot >= 0)
                            edges.push_back({dk.first, dk.second, false, slotKeyOf(fid, ov.enclosingFunc, ov.slot)});
                    } else if (info.outerKind == VarBinding::BlockGlobal ||
                               info.outerKind == VarBinding::TrueGlobal) {
                        const std::string sym = cellSymOf(info.outerKind, info.outerScope, info.outerFile,
                                                           info.outerBlock, info.outerCellName, st.enclosingFunc);
                        if (!sym.empty()) edges.push_back({dk.first, dk.second, true, sym});
                    } else {
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) addTypes(*a, {"none"});
                    }
                }
            }
        }

        void Emitter::kindsKnownDefaults(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid) {
            // ---- 参数缺省值 ----
            for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                const FunctionDecl& fn = pf2.functions[(size_t)fi];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                    const FuncParam& pm = fn.params[(size_t)pi];
                    if (!pm.hasDefault || pm.defaultExpr < 0) continue;
                    Acc& a = pm.output ? slots[slotKeyOf(fid, fi, pi)] : paramIn[slotKeyOf(fid, fi, pi)];
                    addTypes(a, pf2.exprs[(size_t)pm.defaultExpr].typeSet);
                    addShapeFrom(a, pf2, pm.defaultExpr);
                    if (!pm.output) {
                        std::string cs;
                        if (ks.constStrPF(pf2, fid, pm.defaultExpr, cs)) {
                            const long long L = (long long)cs.size();
                            if (a.inlineLen < 0) a.inlineLen = L;
                            else if (a.inlineLen != L) a.strInlineBad = true;
                        } else a.strInlineBad = true;
                    }
                }
            }
        }

    }  // namespace detail
}  // namespace rp::cli