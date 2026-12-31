#include "CodegenEmitter.h"

// Emitter 方法定义：值构造、转换与常量折叠（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        // 已删通用值路径的唯一保留件：原生参数直转（不依赖已删通用盒），动态参数命中即崩溃。
        // 极严重（已删路径）：原实现按 tag 从通用盒拆字段再转目标格，通用盒已删后该路径不存在；
        // 此处仅保留原生直转、不发任何动态盒 IR；重写 typed 路径时删除本函数与全部调用点。
        Emitter::TVal Emitter::fromDynToInfo(const TVal& t, const CellInfo& info) {
            if (!t.isDyn()) return convertNativeToInfo(t, info);
            return dynGone<TVal>("fromDynToInfo");
        }


        Emitter::TVal Emitter::makeNativeT(const CellInfo& info, const std::string& v, int aux) {
            TVal t; t.kind = info.kind; t.typeName = info.typeName; t.ty = tyForInfo(info); t.v = v; t.shape = info.shape; t.aux = aux; return t;
        }

        Emitter::TVal Emitter::makeNoneT() { return makeNativeT(infoForType("none"), "0", 0); }

        Emitter::TVal Emitter::makeBoolT(const std::string& v) { return makeNativeT(infoForType("bool"), v); }

        std::string Emitter::extractField(const std::string& ty, const std::string& v, int idx) {
            const std::string t = fresh();
            line(t + " = extractvalue " + ty + " " + v + ", " + std::to_string(idx));
            return t;
        }

        std::string Emitter::castIntTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
            if (fromTy == toTy) return v;
            const std::string t = fresh();
            if (tyBits(toTy) > tyBits(fromTy)) line(t + " = sext " + fromTy + " " + v + " to " + toTy);
            else line(t + " = trunc " + fromTy + " " + v + " to " + toTy);
            return t;
        }

        std::string Emitter::castFloatTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
            if (fromTy == toTy) return v;
            const std::string t = fresh();
            if (tyBits(toTy) > tyBits(fromTy)) line(t + " = fpext " + fromTy + " " + v + " to " + toTy);
            else line(t + " = fptrunc " + fromTy + " " + v + " to " + toTy);
            return t;
        }

        Emitter::TVal Emitter::makeStrFromParts(const std::string& p, const std::string& lenVal, int aux) {
            const std::string t0 = fresh();
            line(t0 + " = insertvalue %rp.Str zeroinitializer, ptr " + p + ", 0");
            TVal t = makeNativeT(infoForType("string"), t0, aux);
            t.lenVal = lenVal;
            return t;
        }

        Emitter::TVal Emitter::makeBytesFromParts(const std::string& p, const std::string& off, const std::string& len, const std::string& ownText, int aux) {
            const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
            line(t0 + " = insertvalue %rp.Bytes zeroinitializer, ptr " + p + ", 0");
            line(t1 + " = insertvalue %rp.Bytes " + t0 + ", i64 " + off + ", 1");
            line(t2 + " = insertvalue %rp.Bytes " + t1 + ", i64 " + len + ", 2");
            line(t3 + " = insertvalue %rp.Bytes " + t2 + ", i64 " + ownText + ", 3");
            return makeNativeT(infoForType("bytes"), t3, aux);
        }

        Emitter::TVal Emitter::tupleElemTVal(const TVal& t, const TupleShape& sh, size_t i) {
            const std::string ev = extractField(t.ty, t.v, (int)i);
            TVal r = makeNativeT(infoForType(sh.elemTypes[i]), ev);
            const auto it = tupleElemFacts.find(t.v);
            if (it != tupleElemFacts.end() && i < it->second.size()) {
                r.aux = it->second[i].first;
                r.lenVal = it->second[i].second;
            }
            return r;
        }

        Emitter::TVal Emitter::buildTupleT(const std::vector<TVal>& elems, const TupleShape& sh) {
            std::string cur = "zeroinitializer";
            for (size_t i = 0; i < elems.size(); ++i) {
                const std::string nt = fresh();
                line(nt + " = insertvalue " + sh.llvmTy + " " + cur + ", " + sh.elemTys[i] + " " + elems[i].v + ", " + std::to_string(i));
                cur = nt;
            }
            {
                std::vector<std::pair<int, std::string>> facts;
                for (const TVal& el : elems) facts.emplace_back(el.aux, el.lenVal);
                tupleElemFacts[cur] = std::move(facts);
            }
            return makeNativeT(tupleInfo(sh), cur);
        }

        Emitter::TVal Emitter::convertNativeToInfo(const TVal& t, const CellInfo& info) {
            if (info.kind == CellKind::Tagged) return t;  // tag 写由 storeTagged 按来源识别，值原样透传
            if (info.kind == CellKind::Dyn) return dynGone<TVal>("makeDynT");
            if (t.isDyn()) return fromDynToInfo(t, info);
            const std::string ty = tyForInfo(info);
            const TInfo tc = parseTypeName(t.typeName), tg = parseTypeName(info.typeName);
            if (t.ty == ty && tc.kind == tg.kind) {
                TVal r = makeNativeT(info, t.v, t.aux);
                r.lenVal = t.lenVal;
                return r;
            }
            if (tg.kind == TKind::Int) {
                if (tc.kind == TKind::Int) return makeNativeT(info, castIntTo(t.v, t.ty, ty), t.aux);
                if (tc.kind == TKind::Float) {
                    const std::string x = fresh();
                    line(x + " = fptosi " + t.ty + " " + t.v + " to i128");
                    return makeNativeT(info, castIntTo(x, "i128", ty));
                }
                if (tc.kind == TKind::Bool) {
                    const std::string x = fresh();
                    line(x + " = zext i1 " + t.v + " to " + ty);
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, "0");
            }
            if (tg.kind == TKind::Float) {
                if (tc.kind == TKind::Int) {
                    const std::string x = fresh();
                    line(x + " = sitofp " + t.ty + " " + t.v + " to " + ty);
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::Float) return makeNativeT(info, castFloatTo(t.v, t.ty, ty));
                if (tc.kind == TKind::Bool) {
                    const std::string x = fresh(), y = fresh();
                    line(x + " = zext i1 " + t.v + " to i64");
                    line(y + " = sitofp i64 " + x + " to " + ty);
                    return makeNativeT(info, y);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, zeroTextForInfo(info));
            }
            if (tg.kind == TKind::Bool) {
                if (tc.kind == TKind::Int) {
                    const std::string x = fresh();
                    line(x + " = icmp ne " + t.ty + " " + t.v + ", 0");
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::Float) {
                    const std::string x = fresh();
                    line(x + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                    return makeNativeT(info, x);
                }
                if (tc.kind == TKind::None) return makeNativeT(info, "false");
            }
            if (tg.kind == TKind::None) return makeNativeT(info, "0", 0);
            return fromDynToInfo(dynGone<TVal>("makeDynT"), info);
        }

        std::optional<Emitter::TVal> Emitter::nativeView(const TVal& t, int exprIdx) {
            if (!t.isDyn()) return t;
            if (exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] != "tuple") {
                    CellInfo info = infoForType(ts[0]);
                    if (info.native()) return fromDynToInfo(t, info);
                }
            }
            return std::nullopt;
        }

        std::string Emitter::typedInt64Val(const TVal& t, int exprIdx) {
            if (auto v = nativeView(t, exprIdx)) {
                if (parseTypeName(v->typeName).kind == TKind::Int)
                    return castIntTo(v->v, v->ty, "i64");
                if (v->kind == CellKind::Bool) {
                    const std::string x = fresh();
                    line(x + " = zext i1 " + v->v + " to i64");
                    return x;
                }
                if (v->kind == CellKind::None) return "0";
            }
            return "";
        }

        bool Emitter::strFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& len, std::string& knd) {
            if (!t.isDyn() && t.kind == CellKind::Str) {
                p = extractField("%rp.Str", t.v, 0);
                len = t.lenVal;
                if (len.empty() && exprIdx >= 0) {
                    const long long L = exprStrLen(exprIdx);
                    if (L >= 0) len = std::to_string(L);
                }
                knd = "";
                return true;
            }
            if (t.isDyn() && exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] == "string") {
                    p = dynGone<std::string>("dynField"); len = dynGone<std::string>("dynField"); knd = dynGone<std::string>("dynField");
                    return true;
                }
            }
            return false;
        }

        bool Emitter::bytesFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& off, std::string& len) {
            if (!t.isDyn() && t.kind == CellKind::Bytes) {
                p = extractField("%rp.Bytes", t.v, 0);
                off = extractField("%rp.Bytes", t.v, 1);
                len = extractField("%rp.Bytes", t.v, 2);
                return true;
            }
            if (t.isDyn() && exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                if (ts.size() == 1 && ts[0] == "bytes") {
                    p = dynGone<std::string>("dynField"); off = dynGone<std::string>("dynField"); len = dynGone<std::string>("dynField");
                    return true;
                }
            }
            return false;
        }

        std::string Emitter::inlineScanLen(const std::string& base, long long maxv) {
            const std::string pred0 = curBlock;
            const std::string Lscan = freshLabel(), Lbody = freshLabel(), Ldone = freshLabel();
            line("br label %" + Lscan);
            block(Lscan);
            const std::string i = fresh(), inext = fresh();
            line(i + " = phi i64 [ 0, %" + pred0 + " ], [ " + inext + ", %" + Lbody + " ]");
            const std::string bp = fresh();
            line(bp + " = getelementptr inbounds i8, ptr " + base + ", i64 " + i);
            const std::string b = fresh();
            line(b + " = load i8, ptr " + bp);
            const std::string isz = fresh();
            line(isz + " = icmp eq i8 " + b + ", 0");
            const std::string atmax = fresh();
            line(atmax + " = icmp uge i64 " + i + ", " + std::to_string(maxv));
            const std::string either = fresh();
            line(either + " = or i1 " + isz + ", " + atmax);
            brIf(either, Ldone, Lbody);
            block(Lbody);
            line(inext + " = add nsw i64 " + i + ", 1");
            line("br label %" + Lscan);
            block(Ldone);
            const std::string r = fresh();
            line(r + " = phi i64 [ " + i + ", %" + Lscan + " ]");
            return r;
        }

        std::string Emitter::truthy(const std::string& v) {
            const std::string t = dynGone<std::string>("callRt");
            const std::string tg = fresh();
            dynGone<void>("dyn-line-emit");
            const std::string c = fresh();
            line(c + " = icmp eq i64 " + tg + ", 2");
            return c;
        }

        std::string Emitter::boolFromCond(const std::string& c) {
            const std::string t = fresh();
            line(t + " = select i1 " + c + ", i64 2, i64 1");
            const std::string v = fresh();
            dynGone<void>("dyn-line-emit");
            return v;
        }

        std::string Emitter::truthyExpr(int idx, const std::string& v) {
            if (idx >= 0 && idx < (int)pf->exprs.size()) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Compare) {
                    const std::string tg = fresh(), c = fresh();
                    dynGone<void>("dyn-line-emit");
                    line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (isBoolTypeSet(idx)) {
                    // bool 值即标签本身（2 真 1 假），真值 = tag==2，与 rt.tobool 逐项一致
                    const std::string tg = fresh(), c = fresh();
                    dynGone<void>("dyn-line-emit");
                    line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (isFloat64TypeSet(idx)) {
                    const std::string d = fresh(), c = fresh();
                    dynGone<void>("dyn-line-emit");
                    line(c + " = fcmp une double " + d + ", 0.000000e+00");
                    return c;
                }
                if (isInt64TypeSet(idx)) {
                    const std::string lo = fresh(), hi = fresh(), u = fresh(), c = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    line(u + " = or i64 " + lo + ", " + hi);
                    line(c + " = icmp ne i64 " + u + ", 0");
                    return c;
                }
            }
            return truthy(v);
        }

        std::string Emitter::boolTagOf(int idx, const std::string& v) {
            if (idx >= 0 && idx < (int)pf->exprs.size()) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Compare) {
                    const std::string tg = fresh();
                    dynGone<void>("dyn-line-emit");
                    return tg;
                }
                if (isBoolTypeSet(idx)) {
                    const std::string tg = fresh();
                    dynGone<void>("dyn-line-emit");
                    return tg;
                }
                if (isFloat64TypeSet(idx)) {
                    const std::string d = fresh(), nz = fresh(), tg = fresh();
                    dynGone<void>("dyn-line-emit");
                    line(nz + " = fcmp une double " + d + ", 0.000000e+00");
                    line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
                if (isInt64TypeSet(idx)) {
                    const std::string lo = fresh(), hi = fresh(), u = fresh(), nz = fresh(), tg = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    line(u + " = or i64 " + lo + ", " + hi);
                    line(nz + " = icmp ne i64 " + u + ", 0");
                    line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
            }
            const std::string t = dynGone<std::string>("callRt");
            const std::string tg = fresh();
            dynGone<void>("dyn-line-emit");
            return tg;
        }

        std::string Emitter::binopCall(int code, const std::string& a, const std::string& b, int mode) {
            const std::string t = dynGone<std::string>("callRt");
            freshStr.insert(t);   // 字符串结果恒新产（concat/repeat）；数值结果登记无副作用
            return t;
        }

        std::string Emitter::cmpFromOrd(int code, const std::string& ord) {
            const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
            const std::string t = fresh();
            line(t + " = icmp " + pred + " i64 " + ord + ", 0");
            return t;
        }

        std::string Emitter::fastStringConcat(const std::string& av, const std::string& bv) {
            const std::string pa = fresh(), la = fresh(), pb = fresh(), lb = fresh(), tot = fresh(), buf = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            line(tot + " = add nsw i64 " + la + ", " + lb);
            const std::string sz = fresh(), base = fresh(), bufp = fresh();
            line(sz + " = add nsw i64 " + tot + ", 8");
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            const std::string Lca = fresh(), Lsa = fresh(), Lcb = fresh(), Ljoin = fresh(), za = fresh(), zb = fresh();
            line(za + " = icmp eq i64 " + la + ", 0");
            line("br i1 " + za + ", label " + Lsa + ", label " + Lca);
            block(Lca.substr(1));
            line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + la + ")");
            line("br label " + Lsa);
            block(Lsa.substr(1));
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + la);
            line(zb + " = icmp eq i64 " + lb + ", 0");
            line("br i1 " + zb + ", label " + Ljoin + ", label " + Lcb);
            block(Lcb.substr(1));
            line("call ptr @memcpy(ptr " + dst + ", ptr " + pb + ", i64 " + lb + ")");
            line("br label " + Ljoin);
            block(Ljoin.substr(1));
            const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            const std::string t1b = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            freshStr.insert(t2);
            return t2;
        }

        bool Emitter::literalStringOf(int idx, std::string& out) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::String) return false;
            out = e.textValue;
            return true;
        }

        bool Emitter::literalInt64Of(int idx, long long& out) const {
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

        std::string Emitter::foldedStringConst(const std::string& text) {
            const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
            return dynGone<std::string>("litConst");
        }

        bool Emitter::constIntOfExpr(int idx, long long& out) {
            if (idx < 0 || !pf || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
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
                    key = std::to_string(fileId) + ":" + std::to_string(e.encFunc) + ":" + std::to_string(e.bindParam);
                else if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                         e.bindKind == VarBinding::PrivateGlobal || e.bindKind == VarBinding::LiteralGlobal) {
                    const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                        : (e.parts.empty() ? std::string() : e.parts.back());
                    const int cf = e.bindKind == VarBinding::PrivateGlobal
                        ? (e.bindFile >= 0 ? e.bindFile : fileId) : e.bindFile;
                    key = cellSymOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm, e.encFunc);
                }
                if (key.empty()) return false;
                const auto it = constIntByKey.find(key);
                if (it == constIntByKey.end()) return false;
                out = it->second;
                return true;
            }
            return false;
        }

        bool Emitter::constStringOfExpr(int idx, std::string& out) {
            if (idx < 0 || !pf || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                out = e.textValue;
                return true;
            }
            if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                std::string L, R;
                if (!constStringOfExpr(e.a, L) || !constStringOfExpr(e.b, R)) return false;
                if (L.size() + R.size() > kFoldStrMax) return false;
                out = L + R;
                return true;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                std::string base;
                if (!constStringOfExpr(e.a, base)) return false;
                if (e.b < 0) {
                    out = base.empty() ? std::string(" ") : base + base;
                    return out.size() <= kFoldStrMax;
                }
                long long n = 0;
                if (constIntOfExpr(e.b, n)) {
                    if (n < 0) return false;
                    const __int128 tot = (__int128)base.size() * (n + 1);
                    if (tot > (__int128)kFoldStrMax) return false;
                    out.clear();
                    for (long long i = 0; i <= n; ++i) out += base;
                    return true;
                }
                std::string rhs;
                if (constStringOfExpr(e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax) {
                    out = base + rhs;
                    return true;
                }
                return false;
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
