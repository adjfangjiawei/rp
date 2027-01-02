#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"

// Emitter 方法定义：值构造、转换与常量折叠（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        // 已删通用值路径的唯一保留件：原生参数直转（不依赖已删通用盒），动态参数命中即崩溃。
        // 极严重（已删路径）：原实现按 tag 从通用盒拆字段再转目标格，通用盒已删后该路径不存在；
        // 此处仅保留原生直转、不发任何动态盒 IR；重写 typed 路径时删除本函数与全部调用点。
        TVal ValueEmitter::fromDynToInfo(const TVal& t, const CellInfo& info) {
            if (!t.isDyn()) return convertNativeToInfo(t, info);
            return em_.dynGone<TVal>("fromDynToInfo");
        }


        TVal ValueEmitter::makeNativeT(const CellInfo& info, const std::string& v, int aux) {
            TVal t; t.kind = info.kind; t.typeName = info.typeName; t.ty = KindsEmitter(em_).tyForInfo(info); t.v = v; t.shape = info.shape; t.aux = aux; return t;
        }

        TVal ValueEmitter::makeNoneT() { return makeNativeT(em_.infoForType("none"), "0", 0); }

        TVal ValueEmitter::makeBoolT(const std::string& v) { return makeNativeT(em_.infoForType("bool"), v); }

        std::string ValueEmitter::extractField(const std::string& ty, const std::string& v, int idx) {
            const std::string t = em_.fresh();
            em_.line(t + " = extractvalue " + ty + " " + v + ", " + std::to_string(idx));
            return t;
        }

        std::string ValueEmitter::castIntTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
            if (fromTy == toTy) return v;
            const std::string t = em_.fresh();
            if (em_.tyBits(toTy) > em_.tyBits(fromTy)) em_.line(t + " = sext " + fromTy + " " + v + " to " + toTy);
            else em_.line(t + " = trunc " + fromTy + " " + v + " to " + toTy);
            return t;
        }

        std::string ValueEmitter::castFloatTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
            if (fromTy == toTy) return v;
            const std::string t = em_.fresh();
            if (em_.tyBits(toTy) > em_.tyBits(fromTy)) em_.line(t + " = fpext " + fromTy + " " + v + " to " + toTy);
            else em_.line(t + " = fptrunc " + fromTy + " " + v + " to " + toTy);
            return t;
        }

        TVal ValueEmitter::makeStrFromParts(const std::string& p, const std::string& lenVal, int aux) {
            const std::string t0 = em_.fresh();
            em_.line(t0 + " = insertvalue %rp.Str zeroinitializer, ptr " + p + ", 0");
            TVal t = makeNativeT(em_.infoForType("string"), t0, aux);
            t.lenVal = lenVal;
            return t;
        }

        TVal ValueEmitter::makeBytesFromParts(const std::string& p, const std::string& off, const std::string& len, const std::string& ownText, int aux) {
            const std::string t0 = em_.fresh(), t1 = em_.fresh(), t2 = em_.fresh(), t3 = em_.fresh();
            em_.line(t0 + " = insertvalue %rp.Bytes zeroinitializer, ptr " + p + ", 0");
            em_.line(t1 + " = insertvalue %rp.Bytes " + t0 + ", i64 " + off + ", 1");
            em_.line(t2 + " = insertvalue %rp.Bytes " + t1 + ", i64 " + len + ", 2");
            em_.line(t3 + " = insertvalue %rp.Bytes " + t2 + ", i64 " + ownText + ", 3");
            return makeNativeT(em_.infoForType("bytes"), t3, aux);
        }

        TVal ValueEmitter::tupleElemTVal(const TVal& t, const TupleShape& sh, size_t i) {
            const std::string ev = extractField(t.ty, t.v, (int)i);
            TVal r = makeNativeT(em_.infoForType(sh.elemTypes[i]), ev);
            const auto it = em_.tupleElemFacts.find(t.v);
            if (it != em_.tupleElemFacts.end() && i < it->second.size()) {
                r.aux = it->second[i].first;
                r.lenVal = it->second[i].second;
            }
            return r;
        }

        TVal ValueEmitter::buildTupleT(const std::vector<TVal>& elems, const TupleShape& sh) {
            std::string cur = "zeroinitializer";
            for (size_t i = 0; i < elems.size(); ++i) {
                const std::string nt = em_.fresh();
                em_.line(nt + " = insertvalue " + sh.llvmTy + " " + cur + ", " + sh.elemTys[i] + " " + elems[i].v + ", " + std::to_string(i));
                cur = nt;
            }
            {
                std::vector<std::pair<int, std::string>> facts;
                for (const TVal& el : elems) facts.emplace_back(el.aux, el.lenVal);
                em_.tupleElemFacts[cur] = std::move(facts);
            }
            return makeNativeT(em_.tupleInfo(sh), cur);
        }

        TVal ValueEmitter::convertNativeToInfo(const TVal& t, const CellInfo& info) {
            if (info.kind == CellKind::Tagged) return t;  // tag 写由 storeTagged 按来源识别，值原样透传
            if (info.kind == CellKind::Dyn) return em_.dynGone<TVal>("makeDynT");
            if (t.isDyn()) return fromDynToInfo(t, info);
            const std::string ty = KindsEmitter(em_).tyForInfo(info);
            const TInfo tc = parseTypeName(t.typeName), tg = parseTypeName(info.typeName);
            if (t.ty == ty && tc.kind == tg.kind) {
                TVal r = makeNativeT(info, t.v, t.aux);
                r.lenVal = t.lenVal;
                r.fintKnown = t.fintKnown; r.fintExp2 = t.fintExp2;
                r.fintSrc = t.fintSrc; r.fintSrcTy = t.fintSrcTy; r.fintLo = t.fintLo; r.fintHi = t.fintHi;
                return r;
            }
            if ((tg.kind == TKind::String || tg.kind == TKind::Bytes) && tc.kind == tg.kind) {
                // 字符串/字节描述符存入内联格：描述符本身直通（长度走 lenVal 事实），
                // 字节拷贝由 storeStrTyped/storeBytesInline 按事实长度执行，不在此展开
                TVal r = makeNativeT(info, t.v, t.aux);
                r.lenVal = t.lenVal;
                r.repBase = t.repBase;
                r.repTotal = t.repTotal;
                return r;
            }
            if (tg.kind == TKind::Int) {
                if (tc.kind == TKind::Int) return makeNativeT(info, castIntTo(t.v, t.ty, ty), t.aux);
                if (tc.kind == TKind::Float) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = fptosi " + t.ty + " " + t.v + " to i128");
                    return makeNativeT(info, castIntTo(x, "i128", ty));
                }
                if (tc.kind == TKind::Bool) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = zext i1 " + t.v + " to " + ty);
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, "0");
            }
            if (tg.kind == TKind::Float) {
                if (tc.kind == TKind::Int) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = sitofp " + t.ty + " " + t.v + " to " + ty);
                    TVal r = makeNativeT(info, x);
                    if (t.ivKnown && (t.ty == "i32" || t.ty == "i64")) {  // sitofp 建档：值恰为源整数（准入在用点复核）
                        r.fintKnown = true; r.fintExp2 = 0;
                        r.fintSrc = t.v; r.fintSrcTy = t.ty; r.fintLo = t.ivLo; r.fintHi = t.ivHi;
                    }
                    return r;
                }
                if (tc.kind == TKind::Float) return makeNativeT(info, castFloatTo(t.v, t.ty, ty));
                if (tc.kind == TKind::Bool) {
                    const std::string x = em_.fresh(), y = em_.fresh();
                    em_.line(x + " = zext i1 " + t.v + " to i64");
                    em_.line(y + " = sitofp i64 " + x + " to " + ty);
                    return makeNativeT(info, y);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, em_.zeroTextForInfo(info));
            }
            if (tg.kind == TKind::Bool) {
                if (tc.kind == TKind::Int) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = icmp ne " + t.ty + " " + t.v + ", 0");
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::Float) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, "false");
            }
            if (tg.kind == TKind::None) return makeNativeT(info, "0", 0);
            return fromDynToInfo(em_.dynGone<TVal>("makeDynT"), info);
        }

        std::optional<TVal> ValueEmitter::nativeView(const TVal& t, int exprIdx) {
            if (!t.isDyn()) return t;
            if (exprIdx >= 0 && em_.pf && exprIdx < (int)em_.pf->exprs.size()) {
                const std::vector<std::string>& ts = em_.pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] != "tuple") {
                    CellInfo info = em_.infoForType(ts[0]);
                    if (info.native()) return fromDynToInfo(t, info);
                }
            }
            return std::nullopt;
        }

        std::string ValueEmitter::typedInt64Val(const TVal& t, int exprIdx) {
            if (auto v = nativeView(t, exprIdx)) {
                if (parseTypeName(v->typeName).kind == TKind::Int)
                    return castIntTo(v->v, v->ty, "i64");
                if (v->kind == CellKind::Bool) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = zext i1 " + v->v + " to i64");
                    return x;
                }
                if (v->kind == CellKind::None) return "0";
            }
            return "";
        }

        bool ValueEmitter::strFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& len, std::string& knd) {
            if (!t.isDyn() && t.kind == CellKind::Str) {
                p = extractField("%rp.Str", t.v, 0);
                len = t.lenVal;
                if (len.empty() && exprIdx >= 0) {
                    const long long L = em_.exprStrLen(exprIdx);
                    if (L >= 0) len = std::to_string(L);
                }
                knd = "";
                return true;
            }
            if (t.isDyn() && exprIdx >= 0 && em_.pf && exprIdx < (int)em_.pf->exprs.size()) {
                const std::vector<std::string>& ts = em_.pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] == "string") {
                    p = em_.dynGone<std::string>("dynField"); len = em_.dynGone<std::string>("dynField"); knd = em_.dynGone<std::string>("dynField");
                    return true;
                }
            }
            return false;
        }

        bool ValueEmitter::bytesFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& off, std::string& len) {
            if (!t.isDyn() && t.kind == CellKind::Bytes) {
                p = extractField("%rp.Bytes", t.v, 0);
                off = extractField("%rp.Bytes", t.v, 1);
                len = extractField("%rp.Bytes", t.v, 2);
                return true;
            }
            if (t.isDyn() && exprIdx >= 0 && em_.pf && exprIdx < (int)em_.pf->exprs.size()) {
                const std::vector<std::string>& ts = em_.pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] == "bytes") {
                    p = em_.dynGone<std::string>("dynField"); off = em_.dynGone<std::string>("dynField"); len = em_.dynGone<std::string>("dynField");
                    return true;
                }
            }
            return false;
        }

        std::string ValueEmitter::truthy(const std::string& v) {
            const std::string t = em_.dynGone<std::string>("callRt");
            const std::string tg = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            const std::string c = em_.fresh();
            em_.line(c + " = icmp eq i64 " + tg + ", 2");
            return c;
        }

        std::string ValueEmitter::boolFromCond(const std::string& c) {
            const std::string t = em_.fresh();
            em_.line(t + " = select i1 " + c + ", i64 2, i64 1");
            const std::string v = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return v;
        }

        std::string ValueEmitter::truthyExpr(int idx, const std::string& v) {
            if (idx >= 0 && idx < (int)em_.pf->exprs.size()) {
                const Expr& e = em_.pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Compare) {
                    const std::string tg = em_.fresh(), c = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (em_.isBoolTypeSet(idx)) {
                    // bool 值即标签本身（2 真 1 假），真值 = tag==2，与 rt.tobool 逐项一致
                    const std::string tg = em_.fresh(), c = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (em_.isFloat64TypeSet(idx)) {
                    const std::string d = em_.fresh(), c = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(c + " = fcmp une double " + d + ", 0.000000e+00");
                    return c;
                }
                if (em_.isInt64TypeSet(idx)) {
                    const std::string lo = em_.fresh(), hi = em_.fresh(), u = em_.fresh(), c = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(u + " = or i64 " + lo + ", " + hi);
                    em_.line(c + " = icmp ne i64 " + u + ", 0");
                    return c;
                }
            }
            return truthy(v);
        }

        std::string ValueEmitter::boolTagOf(int idx, const std::string& v) {
            if (idx >= 0 && idx < (int)em_.pf->exprs.size()) {
                const Expr& e = em_.pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Compare) {
                    const std::string tg = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    return tg;
                }
                if (em_.isBoolTypeSet(idx)) {
                    const std::string tg = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    return tg;
                }
                if (em_.isFloat64TypeSet(idx)) {
                    const std::string d = em_.fresh(), nz = em_.fresh(), tg = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(nz + " = fcmp une double " + d + ", 0.000000e+00");
                    em_.line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
                if (em_.isInt64TypeSet(idx)) {
                    const std::string lo = em_.fresh(), hi = em_.fresh(), u = em_.fresh(), nz = em_.fresh(), tg = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(u + " = or i64 " + lo + ", " + hi);
                    em_.line(nz + " = icmp ne i64 " + u + ", 0");
                    em_.line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
            }
            const std::string t = em_.dynGone<std::string>("callRt");
            const std::string tg = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return tg;
        }

        std::string ValueEmitter::binopCall(int code, const std::string& a, const std::string& b, int mode) {
            const std::string t = em_.dynGone<std::string>("callRt");
            em_.freshStr.insert(t);   // 字符串结果恒新产（concat/repeat）；数值结果登记无副作用
            return t;
        }

        std::string ValueEmitter::cmpFromOrd(int code, const std::string& ord) {
            const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
            const std::string t = em_.fresh();
            em_.line(t + " = icmp " + pred + " i64 " + ord + ", 0");
            return t;
        }

        std::string ValueEmitter::fastStringConcat(const std::string& av, const std::string& bv) {
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            em_.heapGone("heapadd:fastStringConcat");
        }

        bool EmitterCore::literalStringOf(int idx, std::string& out) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::String) return false;
            out = e.textValue;
            return true;
        }

        bool EmitterCore::literalInt64Of(int idx, long long& out) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            uint64_t lo = 0, hi = 0;
            if (!splitI128Text(e.intText.empty() ? "0" : e.intText, lo, hi)) return false;
            const unsigned long long signExt = (long long)lo < 0 ? ~0ULL : 0ULL;
            if (hi != signExt) return false;
            out = (long long)lo;
            return true;
        }

        std::string ValueEmitter::foldedStringConst(const std::string& text) {
            const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, text, false);
            return em_.dynGone<std::string>("litConst");
        }

        bool ValueEmitter::constIntOfExpr(int idx, long long& out) {
            if (idx < 0 || !em_.pf || idx >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Int) {
                uint64_t lo = 0, hi = 0;
                if (!splitI128Text(e.intText.empty() ? "0" : e.intText, lo, hi)) return false;
                const unsigned long long signExt = (long long)lo < 0 ? ~0ULL : 0ULL;
                if (hi != signExt) return false;
                out = (long long)lo;
                return true;
            }
            if (e.kind == ExprKind::Name && !e.bindModule && !e.bindFuncOnly) {
                std::string key;
                if (isLocalish(e.bindKind) && e.bindParam >= 0)
                    key = std::to_string(em_.fileId) + ":" + std::to_string(e.encFunc) + ":" + std::to_string(e.bindParam);
                else if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                         e.bindKind == VarBinding::PrivateGlobal || e.bindKind == VarBinding::LiteralGlobal) {
                    const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                        : (e.parts.empty() ? std::string() : e.parts.back());
                    const int cf = e.bindKind == VarBinding::PrivateGlobal
                        ? (e.bindFile >= 0 ? e.bindFile : em_.fileId) : e.bindFile;
                    key = LiteralEmitter(em_).cellSymOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm, e.encFunc);
                }
                if (key.empty()) return false;
                const auto it = em_.constIntByKey.find(key);
                if (it == em_.constIntByKey.end()) return false;
                out = it->second;
                return true;
            }
            return false;
        }

        bool ValueEmitter::constStringOfExpr(int idx, std::string& out) {
            if (idx < 0 || !em_.pf || idx >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                out = e.textValue;
                return true;
            }
            if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                std::string L, R;
                if (!constStringOfExpr(e.a, L) || !constStringOfExpr(e.b, R)) return false;
                if (L.size() + R.size() > Emitter::kFoldStrMax) { em_.dynGone<void>("slowpath-fold-cap-value"); return false; }  // 慢路径桩：编译期折叠超上限回退运行时路径
                out = L + R;
                return true;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                std::string base;
                if (!constStringOfExpr(e.a, base)) return false;
                if (e.b < 0) {
                    out = base.empty() ? std::string(" ") : base + base;
                    return out.size() <= Emitter::kFoldStrMax;
                }
                long long n = 0;
                if (constIntOfExpr(e.b, n)) {
                    if (n < 0) return false;
                    const __int128 tot = (__int128)base.size() * (n + 1);
                    if (tot > (__int128)Emitter::kFoldStrMax) { em_.dynGone<void>("slowpath-fold-cap-value-rep"); return false; }  // 慢路径桩：重复折叠超上限回退运行时路径
                    out.clear();
                    for (long long i = 0; i <= n; ++i) out += base;
                    return true;
                }
                std::string rhs;
                if (constStringOfExpr(e.b, rhs) && base.size() + rhs.size() <= Emitter::kFoldStrMax) {
                    out = base + rhs;
                    return true;
                }
                return false;
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
