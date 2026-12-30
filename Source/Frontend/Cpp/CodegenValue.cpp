#include "CodegenEmitter.h"

// Emitter 方法定义：值构造、转换与快速路径（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        Emitter::TVal Emitter::makeDynT(const std::string& v) {
            TVal t; t.kind = CellKind::Dyn; t.ty = "%rp.Value"; t.v = v; return t;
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

        std::string Emitter::dynField(const std::string& d, int idx) { return extractField("%rp.Value", d, idx); }

        std::string Emitter::dynI128Of(const std::string& d) {
            const std::string lo = dynField(d, 1), hi = dynField(d, 2);
            const std::string hx = fresh(), hs = fresh(), lx = fresh(), r = fresh();
            line(hx + " = zext i64 " + hi + " to i128");
            line(hs + " = shl i128 " + hx + ", 64");
            line(lx + " = zext i64 " + lo + " to i128");
            line(r + " = or i128 " + hs + ", " + lx);
            return r;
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

        std::string Emitter::packToDyn(const TVal& tIn, bool escape) {
            TVal t = tIn;
            if (t.isDyn()) return t.v;
            if (escape) t = escapeCopyNative(t);
            switch (t.kind) {
                case CellKind::None: return "zeroinitializer";
                case CellKind::Bool: {
                    if (t.v == "true") return tagConst(2);
                    if (t.v == "false") return tagConst(1);
                    const std::string tg = fresh(), v1 = fresh();
                    line(tg + " = select i1 " + t.v + ", i64 2, i64 1");
                    line(v1 + " = insertvalue %rp.Value zeroinitializer, i64 " + tg + ", 0");
                    return v1;
                }
                case CellKind::I32: {
                    const std::string x = castIntTo(t.v, "i32", "i64");
                    return packInt64(x);
                }
                case CellKind::I64: return packInt64(t.v);
                case CellKind::I128: return packInt128(t.v);
                case CellKind::F32: case CellKind::F64: {
                    std::string d = t.v;
                    if (t.ty == "float") {
                        d = fresh();
                        line(d + " = fpext float " + t.v + " to double");
                    }
                    const std::string t0 = fresh(), t1 = fresh();
                    line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 4, 0");
                    line(t1 + " = insertvalue %rp.Value " + t0 + ", double " + d + ", 3");
                    floatDblOf[t1] = d;
                    return t1;
                }
                case CellKind::Str: {
                    const std::string p = extractField("%rp.Str", t.v, 0);
                    const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
                    const std::string k = t.aux == 1 ? "1" : t.aux == 2 ? "2" : "0";
                    const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
                    line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                    line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + k + ", 2");
                    line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + p + ", 4");
                    line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
                    if (freshTypedStr.count(t.v)) freshStr.insert(t3);
                    return t3;
                }
                case CellKind::Bytes: {
                    const std::string p = extractField("%rp.Bytes", t.v, 0);
                    const std::string off = extractField("%rp.Bytes", t.v, 1);
                    const std::string len = extractField("%rp.Bytes", t.v, 2);
                    const std::string t0 = fresh(), t1 = fresh(), t3 = fresh();
                    std::string t2;
                    line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 6, 0");
                    line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + off + ", 1");
                    t2 = fresh();
                    line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + p + ", 4");
                    line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
                    if (freshTypedBytes.count(t.v)) freshStr.insert(t3);
                    return t3;
                }
                case CellKind::Tuple: {
                    const size_t n = t.shape.elemTypes.size();
                    const std::string arr = fresh();
                    line(arr + " = alloca [" + std::to_string(n ? n : 1) + " x %rp.Value]");
                    for (size_t i = 0; i < n; ++i) {
                        TVal ev = tupleElemTVal(t, t.shape, i);
                        const std::string ed = packToDyn(ev, escape);
                        const std::string ep = fresh();
                        line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(i));
                        line("store %rp.Value " + ed + ", ptr " + ep);
                    }
                    return callRt("pack", "ptr " + arr + ", i64 " + std::to_string(n));
                }
                default: return "zeroinitializer";
            }
        }

        Emitter::TVal Emitter::fromDynToInfo(const TVal& t, const CellInfo& info) {
            if (!t.isDyn()) return convertNativeToInfo(t, info);
            if (info.kind == CellKind::Dyn) return t;
            const std::string d = t.v;
            const std::string ty = tyForInfo(info);
            switch (info.kind) {
                case CellKind::None: return makeNativeT(info, "0", 0);
                case CellKind::Bool: {
                    const std::string tg = dynField(d, 0), c = fresh();
                    line(c + " = icmp eq i64 " + tg + ", 2");
                    return makeNativeT(info, c);
                }
                case CellKind::I32: case CellKind::I64: case CellKind::I128: {
                    const std::string v128 = dynI128Of(d);
                    return makeNativeT(info, castIntTo(v128, "i128", ty));
                }
                case CellKind::F32: case CellKind::F64: {
                    const std::string dv = dynField(d, 3);
                    if (ty == "float") {
                        const std::string f = fresh();
                        line(f + " = fptrunc double " + dv + " to float");
                        return makeNativeT(info, f);
                    }
                    return makeNativeT(info, dv);
                }
                case CellKind::Str: {
                    const std::string p = dynField(d, 4), len = dynField(d, 5);
                    return makeStrFromParts(p, len, -1);
                }
                case CellKind::Bytes: {
                    const std::string p = dynField(d, 4), off = dynField(d, 1), len = dynField(d, 5);
                    return makeBytesFromParts(p, off, len, "0", 0);
                }
                case CellKind::Tuple: {
                    const std::string p = dynField(d, 4);
                    std::string cur = "zeroinitializer";
                    std::vector<std::pair<int, std::string>> facts;
                    for (size_t i = 0; i < info.shape.elemTypes.size(); ++i) {
                        const std::string ep = fresh(), ev = fresh();
                        line(ep + " = getelementptr inbounds %rp.Value, ptr " + p + ", i64 " + std::to_string(i));
                        line(ev + " = load %rp.Value, ptr " + ep);
                        TVal et = fromDynToInfo(makeDynT(ev), infoForType(info.shape.elemTypes[i]));
                        facts.emplace_back(et.aux, et.lenVal);
                        const std::string nt = fresh();
                        line(nt + " = insertvalue " + info.shape.llvmTy + " " + cur + ", " + et.ty + " " + et.v + ", " + std::to_string(i));
                        cur = nt;
                    }
                    if (!facts.empty()) tupleElemFacts[cur] = std::move(facts);
                    return makeNativeT(info, cur);
                }
                default: return t;
            }
        }

        Emitter::TVal Emitter::convertNativeToInfo(const TVal& t, const CellInfo& info) {
            if (info.kind == CellKind::Dyn) return makeDynT(packToDyn(t, false));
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
            return fromDynToInfo(makeDynT(packToDyn(t, false)), info);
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
                    p = dynField(t.v, 4); len = dynField(t.v, 5); knd = dynField(t.v, 2);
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
                    p = dynField(t.v, 4); off = dynField(t.v, 1); len = dynField(t.v, 5);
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
            line(inext + " = add i64 " + i + ", 1");
            line("br label %" + Lscan);
            block(Ldone);
            const std::string r = fresh();
            line(r + " = phi i64 [ " + i + ", %" + Lscan + " ]");
            return r;
        }

        std::string Emitter::truthy(const std::string& v) {
            const std::string t = callRt("tobool", "%rp.Value " + v);
            const std::string tg = fresh();
            line(tg + " = extractvalue %rp.Value " + t + ", 0");
            const std::string c = fresh();
            line(c + " = icmp eq i64 " + tg + ", 2");
            return c;
        }

        std::string Emitter::boolFromCond(const std::string& c) {
            const std::string t = fresh();
            line(t + " = select i1 " + c + ", i64 2, i64 1");
            const std::string v = fresh();
            line(v + " = insertvalue %rp.Value zeroinitializer, i64 " + t + ", 0");
            return v;
        }

        std::string Emitter::truthyExpr(int idx, const std::string& v) {
            if (idx >= 0 && idx < (int)pf->exprs.size()) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Compare) {
                    const std::string tg = fresh(), c = fresh();
                    line(tg + " = extractvalue %rp.Value " + v + ", 0");
                    line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (isBoolTypeSet(idx)) {
                    // bool 值即标签本身（2 真 1 假），真值 = tag==2，与 rt.tobool 逐项一致
                    const std::string tg = fresh(), c = fresh();
                    line(tg + " = extractvalue %rp.Value " + v + ", 0");
                    line(c + " = icmp eq i64 " + tg + ", 2");
                    return c;
                }
                if (isFloat64TypeSet(idx)) {
                    const std::string d = fresh(), c = fresh();
                    line(d + " = extractvalue %rp.Value " + v + ", 3");
                    line(c + " = fcmp une double " + d + ", 0.000000e+00");
                    return c;
                }
                if (isInt64TypeSet(idx)) {
                    const std::string lo = fresh(), hi = fresh(), u = fresh(), c = fresh();
                    line(lo + " = extractvalue %rp.Value " + v + ", 1");
                    line(hi + " = extractvalue %rp.Value " + v + ", 2");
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
                    line(tg + " = extractvalue %rp.Value " + v + ", 0");
                    return tg;
                }
                if (isBoolTypeSet(idx)) {
                    const std::string tg = fresh();
                    line(tg + " = extractvalue %rp.Value " + v + ", 0");
                    return tg;
                }
                if (isFloat64TypeSet(idx)) {
                    const std::string d = fresh(), nz = fresh(), tg = fresh();
                    line(d + " = extractvalue %rp.Value " + v + ", 3");
                    line(nz + " = fcmp une double " + d + ", 0.000000e+00");
                    line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
                if (isInt64TypeSet(idx)) {
                    const std::string lo = fresh(), hi = fresh(), u = fresh(), nz = fresh(), tg = fresh();
                    line(lo + " = extractvalue %rp.Value " + v + ", 1");
                    line(hi + " = extractvalue %rp.Value " + v + ", 2");
                    line(u + " = or i64 " + lo + ", " + hi);
                    line(nz + " = icmp ne i64 " + u + ", 0");
                    line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                    return tg;
                }
            }
            const std::string t = callRt("tobool", "%rp.Value " + v);
            const std::string tg = fresh();
            line(tg + " = extractvalue %rp.Value " + t + ", 0");
            return tg;
        }

        std::string Emitter::binopCall(int code, const std::string& a, const std::string& b, int mode) {
            const std::string t = callRt("binop", "i64 " + std::to_string(code) + ", %rp.Value " + a + ", %rp.Value " + b + ", i64 " + std::to_string(mode));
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
            line(pa + " = extractvalue %rp.Value " + av + ", 4");
            line(la + " = extractvalue %rp.Value " + av + ", 5");
            line(pb + " = extractvalue %rp.Value " + bv + ", 4");
            line(lb + " = extractvalue %rp.Value " + bv + ", 5");
            line(tot + " = add i64 " + la + ", " + lb);
            const std::string sz = fresh(), base = fresh(), bufp = fresh();
            line(sz + " = add i64 " + tot + ", 8");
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
            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            line(t1 + " = insertvalue %rp.Value " + t0 + ", ptr " + bufp + ", 4");
            const std::string t1b = fresh();
            line(t1b + " = insertvalue %rp.Value " + t1 + ", i64 1, 2");
            line(t2 + " = insertvalue %rp.Value " + t1b + ", i64 " + tot + ", 5");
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
            return litConst(BasicKind::String, "", 0.0, false, text, sym);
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

        std::string Emitter::fastStringRepeat(const std::string& av, const std::string& cntVal, bool addOne) {
            const std::string pa = fresh(), la = fresh(), cnt0 = fresh();
            line(pa + " = extractvalue %rp.Value " + av + ", 4");
            line(la + " = extractvalue %rp.Value " + av + ", 5");
            line(cnt0 + " = extractvalue %rp.Value " + cntVal + ", 1");
            std::string cnt = cnt0;
            if (addOne) {
                cnt = fresh();
                line(cnt + " = add i64 " + cnt0 + ", 1");
            }
            const std::string Lzero = freshLabel(), Lgo = freshLabel();
            const std::string Lloop = freshLabel(), Lbody = freshLabel(), Lcopy = freshLabel(), Lnext = freshLabel();
            const std::string Ldone = freshLabel(), Ljoin = freshLabel();
            const std::string neg = fresh();
            line(neg + " = icmp slt i64 " + cnt + ", 0");
            brIf(neg, Lzero, Lgo);
            block(Lzero);
            const std::string vz = fresh();
            line(vz + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            br(Ljoin);
            block(Lgo);
            const std::string tot = fresh(), buf = fresh();
            const std::string sz = fresh(), base = fresh(), bufp = fresh();
            line(tot + " = mul i64 " + la + ", " + cnt);
            line(sz + " = add i64 " + tot + ", 8");
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            br(Lloop);
            block(Lloop);
            const std::string i = fresh(), i2 = fresh(), done = fresh();
            line(i + " = phi i64 [ 0, %" + Lgo + " ], [ " + i2 + ", %" + Lnext + " ]");
            line(done + " = icmp eq i64 " + i + ", " + cnt);
            brIf(done, Ldone, Lbody);
            block(Lbody);
            const std::string off = fresh(), dst = fresh(), la0 = fresh();
            line(off + " = mul i64 " + i + ", " + la);
            line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + off);
            line(la0 + " = icmp eq i64 " + la + ", 0");
            brIf(la0, Lnext, Lcopy);
            block(Lcopy);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + la + ")");
            br(Lnext);
            block(Lnext);
            line(i2 + " = add i64 " + i + ", 1");
            br(Lloop);
            block(Ldone);
            const std::string v0 = fresh(), v1 = fresh(), v2 = fresh();
            line(v0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            line(v1 + " = insertvalue %rp.Value " + v0 + ", ptr " + bufp + ", 4");
            const std::string v1b = fresh();
            line(v1b + " = insertvalue %rp.Value " + v1 + ", i64 1, 2");
            line(v2 + " = insertvalue %rp.Value " + v1b + ", i64 " + tot + ", 5");
            br(Ljoin);
            block(Ljoin);
            const std::string res = fresh();
            line(res + " = phi %rp.Value [ " + vz + ", %" + Lzero + " ], [ " + v2 + ", %" + Ldone + " ]");
            freshStr.insert(res);
            return res;
        }

        std::string Emitter::fastStringSelfRepeat(const std::string& av) {
            const std::string pa = fresh(), len = fresh(), is0 = fresh();
            const std::string Lspace = freshLabel(), Lgo = freshLabel(), Ljoin = freshLabel();
            line(pa + " = extractvalue %rp.Value " + av + ", 4");
            line(len + " = extractvalue %rp.Value " + av + ", 5");
            line(is0 + " = icmp eq i64 " + len + ", 0");
            brIf(is0, Lspace, Lgo);
            block(Lspace);
            const std::string sp = fresh(), s0 = fresh(), s1 = fresh(), s2 = fresh();
            line(sp + " = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0");
            line(s0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            line(s1 + " = insertvalue %rp.Value " + s0 + ", ptr " + sp + ", 4");
            line(s2 + " = insertvalue %rp.Value " + s1 + ", i64 1, 5");
            br(Ljoin);
            block(Lgo);
            const std::string buf = fresh(), tot = fresh(), dst = fresh();
            const std::string v0 = fresh(), v1 = fresh(), v2 = fresh();
            line(tot + " = mul i64 " + len + ", 2");
            const std::string sz = fresh(), base = fresh(), bufp = fresh();
            line(sz + " = add i64 " + tot + ", 8");
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + len + ")");
            line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + len);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + len + ")");
            line(v0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            line(v1 + " = insertvalue %rp.Value " + v0 + ", ptr " + bufp + ", 4");
            const std::string v1b = fresh();
            line(v1b + " = insertvalue %rp.Value " + v1 + ", i64 1, 2");
            line(v2 + " = insertvalue %rp.Value " + v1b + ", i64 " + tot + ", 5");
            br(Ljoin);
            block(Ljoin);
            const std::string res = fresh();
            line(res + " = phi %rp.Value [ " + s2 + ", %" + Lspace + " ], [ " + v2 + ", %" + Lgo + " ]");
            freshStr.insert(res);
            return res;
        }

        std::string Emitter::fastFloatBinop(int code, const std::string& av, const std::string& bv) {
            const char* iop = code == 0 ? "fadd" : code == 1 ? "fsub" : code == 2 ? "fmul" : "fdiv";
            const std::string ad = fresh(), bd = fresh(), r = fresh(), t0 = fresh(), t1 = fresh();
            line(ad + " = extractvalue %rp.Value " + av + ", 3");
            line(bd + " = extractvalue %rp.Value " + bv + ", 3");
            line(r + " = " + iop + " double " + ad + ", " + bd);
            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 4, 0");
            line(t1 + " = insertvalue %rp.Value " + t0 + ", double " + r + ", 3");
            floatDblOf[t1] = r;
            return t1;
        }

        std::string Emitter::packInt128(const std::string& v128) {
            const std::string hiT = fresh(), lo = fresh(), hi = fresh(), t0 = fresh(), t1 = fresh(), t2 = fresh();
            line(hiT + " = ashr i128 " + v128 + ", 64");
            line(lo + " = trunc i128 " + v128 + " to i64");
            line(hi + " = trunc i128 " + hiT + " to i64");
            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 3, 0");
            line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + lo + ", 1");
            line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 " + hi + ", 2");
            intPairOf[t2] = {lo, hi};
            return t2;
        }

        std::string Emitter::packInt64(const std::string& lo64) {
            const std::string hi = fresh(), t0 = fresh(), t1 = fresh(), t2 = fresh();
            line(hi + " = ashr i64 " + lo64 + ", 63");
            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 3, 0");
            line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + lo64 + ", 1");
            line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 " + hi + ", 2");
            intPairOf[t2] = {lo64, hi};
            return t2;
        }

        std::string Emitter::fastIntBinop(int code, const std::string& av, const std::string& bv) {
            const std::string alo = fresh(), blo = fresh(), r = fresh();
            line(alo + " = extractvalue %rp.Value " + av + ", 1");
            line(blo + " = extractvalue %rp.Value " + bv + ", 1");
            const char* iop = code == 0 ? "add" : code == 1 ? "sub" : code == 2 ? "mul" : code == 3 ? "sdiv" : "srem";
            line(r + " = " + iop + " i64 " + alo + ", " + blo);
            return packInt64(r);
        }

        int Emitter::shiftBase(int exprIdx) const {
            if (exprIdx < 0 || exprIdx >= (int)pf->exprs.size()) return 10;
            int result = -1;
            for (const std::string& m : pf->exprs[(size_t)exprIdx].typeSet) {
                int b = 10;
                if (m.rfind("hex-", 0) == 0) b = 16;
                else if (m.rfind("binary-", 0) == 0) b = 2;
                else if (m.rfind("base-", 0) == 0) {
                    int v = 0;
                    for (size_t i = 5; i < m.size() && m[i] >= '0' && m[i] <= '9'; ++i) v = v * 10 + (m[i] - '0');
                    if (v > 0) b = v;
                }
                if (result < 0) result = b;
                else if (result != b) return 10;
            }
            return result < 0 ? 10 : result;
        }

        bool Emitter::isStrAdd(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            return e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && isStringTypeSet(e.a) && isStringTypeSet(e.b);
        }

        bool Emitter::isStrArrow(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)idx];
            return e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91";
        }

        std::string Emitter::measureStrLen(int idx) {
            const auto cit = lenOfCache.find(idx);
            if (cit != lenOfCache.end()) return cit->second;
            const Expr& e = pf->exprs[(size_t)idx];
            std::string r;
            if (isStrAdd(idx)) {
                const std::string la = measureStrLen(e.a), lb = measureStrLen(e.b);
                r = fresh();
                line(r + " = add i64 " + la + ", " + lb);
            } else if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b)) {
                const std::string la = measureStrLen(e.a), lb = measureStrLen(e.b);
                r = fresh();
                line(r + " = add i64 " + la + ", " + lb);
            } else if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b)) {
                const std::string la = measureStrLen(e.a);
                const std::string bv = emitValue(e.b);
                const std::string cnt0 = fresh(), cnt = fresh(), neg = fresh(), eff = fresh();
                line(cnt0 + " = extractvalue %rp.Value " + bv + ", 1");
                line(cnt + " = add i64 " + cnt0 + ", 1");
                line(neg + " = icmp slt i64 " + cnt + ", 0");
                line(eff + " = select i1 " + neg + ", i64 0, i64 " + cnt);
                repCntOf[idx] = eff;
                r = fresh();
                line(r + " = mul i64 " + la + ", " + eff);
            } else if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) {
                const std::string la = measureStrLen(e.a);
                const std::string is0 = fresh(), two = fresh();
                line(is0 + " = icmp eq i64 " + la + ", 0");
                line(two + " = mul i64 " + la + ", 2");
                r = fresh();
                line(r + " = select i1 " + is0 + ", i64 1, i64 " + two);
            } else {
                const std::string v = emitValue(idx);
                leafValOf[idx] = v;
                r = fresh();
                line(r + " = extractvalue %rp.Value " + v + ", 5");
            }
            lenOfCache[idx] = r;
            return r;
        }

        Emitter::TVal Emitter::makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv, const std::string& text, const std::string& sym, const std::string& typeName) {
            switch (bk) {
                case BasicKind::Bool: return makeBoolT(bv ? "true" : "false");
                case BasicKind::Int: {
                    CellInfo info = infoForType(typeName.empty() ? "int-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Int)
                        return makeDynT(intConstText(intText, typeCodeOf(typeName)));
                    const std::string ty = tyForInfo(info);
                    const std::string txt = intText.empty() ? "0" : intText;
                    std::string v = txt;
                    if (ty != "i128") {
                        v = fresh();
                        line(v + " = trunc i128 " + txt + " to " + ty);
                    }
                    return makeNativeT(info, v);
                }
                case BasicKind::Float: {
                    CellInfo info = infoForType(typeName.empty() ? "float-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Float)
                        return makeDynT(litConst(BasicKind::Float, intText, fv, bv, text, sym, typeName));
                    const std::string ty = tyForInfo(info);
                    std::string v = formatDoubleIr(fv);
                    if (ty == "float") {
                        v = fresh();
                        line(v + " = fptrunc double " + formatDoubleIr(fv) + " to float");
                    }
                    return makeNativeT(info, v);
                }
                case BasicKind::String: {
                    std::string p = "null";
                    if (!sym.empty())
                        p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                            " x i8], ptr @" + sym + ", i64 0, i64 0)";
                    return makeStrFromParts(p, std::to_string(text.size()), 0);
                }
                case BasicKind::Bytes: {
                    std::string p = "null";
                    if (!sym.empty())
                        p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                            " x i8], ptr @" + sym + ", i64 0, i64 0)";
                    return makeBytesFromParts(p, "0", std::to_string(text.size()), "0", 0);
                }
                default: return makeNoneT();
            }
        }

        std::string Emitter::truthyT(const TVal& t, int exprIdx) {
            if (!t.isDyn()) {
                switch (t.kind) {
                    case CellKind::Bool: return t.v;
                    case CellKind::None: return "false";
                    case CellKind::I32: case CellKind::I64: case CellKind::I128: {
                        const std::string c = fresh();
                        line(c + " = icmp ne " + t.ty + " " + t.v + ", 0");
                        return c;
                    }
                    case CellKind::F32: case CellKind::F64: {
                        const std::string c = fresh();
                        line(c + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                        return c;
                    }
                    case CellKind::Str: {
                        std::string len = t.lenVal;
                        if (len.empty() && exprIdx >= 0) {
                            const long long L = exprStrLen(exprIdx);
                            if (L >= 0) len = std::to_string(L);
                        }
                        if (!len.empty()) {
                            const std::string c = fresh();
                            line(c + " = icmp ne i64 " + len + ", 0");
                            return c;
                        }
                        // 末路兜底（编译期长度执法下不应到达）：以首字节判空
                        const std::string p = extractField("%rp.Str", t.v, 0);
                        const std::string nz = fresh();
                        line(nz + " = icmp ne ptr " + p + ", null");
                        const std::string pred0 = curBlock;
                        const std::string Lb = freshLabel(), Ld = freshLabel();
                        brIf(nz, Lb, Ld);
                        block(Lb);
                        const std::string ep = fresh(), byte = fresh(), nb = fresh();
                        line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 0");
                        line(byte + " = load i8, ptr " + ep);
                        line(nb + " = icmp ne i8 " + byte + ", 0");
                        const std::string predB = curBlock;
                        br(Ld);
                        block(Ld);
                        const std::string res = fresh();
                        line(res + " = phi i1 [ " + nb + ", %" + predB + " ], [ false, %" + pred0 + " ]");
                        return res;
                    }
                    case CellKind::Bytes: {
                        const std::string len = extractField("%rp.Bytes", t.v, 2);
                        const std::string c = fresh();
                        line(c + " = icmp ne i64 " + len + ", 0");
                        return c;
                    }
                    default: return "";
                }
            }
            return truthyExpr(exprIdx, t.v);
        }

        std::string Emitter::int64OfT(const TVal& t, int exprIdx) {
            if (!t.isDyn()) {
                if (parseTypeName(t.typeName).kind == TKind::Int) return castIntTo(t.v, t.ty, "i64");
                if (t.kind == CellKind::Bool) {
                    const std::string x = fresh();
                    line(x + " = zext i1 " + t.v + " to i64");
                    return x;
                }
                if (t.kind == CellKind::None) return "0";
                return "";
            }
            return typedInt64Val(t, exprIdx);
        }

        std::string Emitter::i128OfT(const TVal& t) {
            if (t.ty == "i128") return t.v;
            if (t.ty == "i1") {
                const std::string x = fresh();
                line(x + " = zext i1 " + t.v + " to i128");
                return x;
            }
            return castIntTo(t.v, t.ty, "i128");
        }

        std::string Emitter::f64OfT(const TVal& t) {
            if (t.ty == "double") return t.v;
            if (t.ty == "float") {
                const std::string x = fresh();
                line(x + " = fpext float " + t.v + " to double");
                return x;
            }
            const std::string x = fresh();
            line(x + " = sitofp " + t.ty + " " + t.v + " to double");
            return x;
        }

        Emitter::TVal Emitter::concatStrT(const TVal& a, const TVal& b, int ea, int eb) {
            std::string pa, la, ka, pb, lb, kb;
            if (!strFieldsOf(a, ea, pa, la, ka) || !strFieldsOf(b, eb, pb, lb, kb)) return TVal{};
            const std::string tot = fresh(), sz = fresh(), base = fresh(), bufp = fresh();
            line(tot + " = add i64 " + la + ", " + lb);
            line(sz + " = add i64 " + tot + ", 9");  // +8 堆头 + 末尾 \0（长度由运行期决定时才有）
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            const std::string Lca = freshLabel(), Lsa = freshLabel(), Lcb = freshLabel(), Ljoin = freshLabel();
            const std::string za = fresh(), zb = fresh();
            line(za + " = icmp eq i64 " + la + ", 0");
            brIf(za, Lsa, Lca);
            block(Lca);
            line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + la + ")");
            br(Lsa);
            block(Lsa);
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + la);
            line(zb + " = icmp eq i64 " + lb + ", 0");
            brIf(zb, Ljoin, Lcb);
            block(Lcb);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + pb + ", i64 " + lb + ")");
            br(Ljoin);
            block(Ljoin);
            { const std::string zp = fresh(); line(zp + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + tot); line("store i8 0, ptr " + zp); }
            // 新产操作数临时值在拷贝后释放（所有权不滞留为泄漏）
            decrefFreshStrOperand(a, pa, ka);
            if (b.v != a.v) decrefFreshStrOperand(b, pb, kb);
            TVal r = makeStrFromParts(bufp, tot, 1);
            freshTypedStr.insert(r.v);
            return r;
        }

        Emitter::TVal Emitter::concatBytesT(const TVal& a, const TVal& b, int ea, int eb) {
            std::string pa, oa, la, pb, ob, lb;
            if (!bytesFieldsOf(a, ea, pa, oa, la) || !bytesFieldsOf(b, eb, pb, ob, lb)) return TVal{};
            const std::string tot = fresh(), nb = fresh();
            line(tot + " = add i64 " + la + ", " + lb);
            line(nb + " = call ptr @malloc(i64 " + tot + ")");
            const std::string Lca = freshLabel(), Lsa = freshLabel(), Lcb = freshLabel(), Ljoin = freshLabel();
            const std::string ea2 = fresh(), srcA = fresh(), eb2 = fresh(), srcB = fresh(), za = fresh(), zb = fresh();
            line(ea2 + " = add i64 " + oa + ", 0");
            line(srcA + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + ea2);
            line(za + " = icmp eq i64 " + la + ", 0");
            brIf(za, Lsa, Lca);
            block(Lca);
            line("call ptr @memcpy(ptr " + nb + ", ptr " + srcA + ", i64 " + la + ")");
            br(Lsa);
            block(Lsa);
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + la);
            line(eb2 + " = add i64 " + ob + ", 0");
            line(srcB + " = getelementptr inbounds i8, ptr " + pb + ", i64 " + eb2);
            line(zb + " = icmp eq i64 " + lb + ", 0");
            brIf(zb, Ljoin, Lcb);
            block(Lcb);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + srcB + ", i64 " + lb + ")");
            br(Ljoin);
            block(Ljoin);
            // 新产操作数拷贝后释放：原生临时直放；旧路径 %rp.Value bytes 临时登记于 freshStr
            // （binopCall/deepcopy 产自有缓冲，借用视图不登记），基址恒为 malloc 指针
            if (freshTypedBytes.count(a.v) || (a.isDyn() && freshStr.count(a.v)))
                line("call void @free(ptr " + pa + ")");
            if (b.v != a.v && (freshTypedBytes.count(b.v) || (b.isDyn() && freshStr.count(b.v))))
                line("call void @free(ptr " + pb + ")");
            TVal r = makeBytesFromParts(nb, "0", tot, "1", 1);
            freshTypedBytes.insert(r.v);
            return r;
        }

        Emitter::TVal Emitter::repeatStrT(const TVal& a, const std::string& cnt, int ea, bool plusOne) {
            std::string p, len, k;
            if (!strFieldsOf(a, ea, p, len, k)) return TVal{};
            std::string c = cnt;
            if (plusOne) {
                c = fresh();
                line(c + " = add i64 " + cnt + ", 1");
            }
            const std::string neg = fresh(), tot = fresh(), sz = fresh(), base = fresh(), bufp = fresh();
            const std::string Lzero = freshLabel(), Lgo = freshLabel();
            line(neg + " = icmp slt i64 " + c + ", 0");
            brIf(neg, Lzero, Lgo);
            block(Lzero);
            TVal vz = makeStrFromParts("null", "0", 0);
            const std::string predZero = curBlock;
            const std::string Ldone0 = freshLabel();
            br(Ldone0);
            block(Lgo);
            line(tot + " = mul i64 " + len + ", " + c);
            line(sz + " = add i64 " + tot + ", 9");  // +8 堆头 + 末尾 \0（长度由运行期计数决定时才有）
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            // 倍增拷贝：先放一份源串，再整段自拷贝翻倍至满（与旧直写目标缓冲同一总量级）
            const std::string Lfirst = freshLabel(), Lloop = freshLabel(), Lbody = freshLabel(), Lnext = freshLabel(), Ldone = freshLabel();
            const std::string zl = fresh();
            line(zl + " = icmp eq i64 " + len + ", 0");
            brIf(zl, Ldone, Lfirst);
            block(Lfirst);
            line("call ptr @memcpy(ptr " + bufp + ", ptr " + p + ", i64 " + len + ")");
            const std::string predFirst = curBlock;
            br(Lloop);
            block(Lloop);
            const std::string cur = fresh(), cur2 = fresh(), more = fresh();
            line(cur + " = phi i64 [ " + len + ", %" + predFirst + " ], [ " + cur2 + ", %" + Lnext + " ]");
            line(more + " = icmp ult i64 " + cur + ", " + tot);
            brIf(more, Lbody, Ldone);
            block(Lbody);
            const std::string rem = fresh(), chunk = fresh(), clt = fresh(), dst = fresh();
            line(rem + " = sub i64 " + tot + ", " + cur);
            line(clt + " = icmp ult i64 " + cur + ", " + rem);
            line(chunk + " = select i1 " + clt + ", i64 " + cur + ", i64 " + rem);
            line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + cur);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + bufp + ", i64 " + chunk + ")");
            br(Lnext);
            block(Lnext);
            line(cur2 + " = add i64 " + cur + ", " + chunk);
            br(Lloop);
            block(Ldone);
            { const std::string zp = fresh(); line(zp + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + tot); line("store i8 0, ptr " + zp); }
            TVal vd = makeStrFromParts(bufp, tot, 1);
            freshTypedStr.insert(vd.v);
            const std::string predDone = curBlock;
            br(Ldone0);
            block(Ldone0);
            const std::string res = fresh();
            line(res + " = phi %rp.Str [ " + vz.v + ", %" + predZero + " ], [ " + vd.v + ", %" + predDone + " ]");
            const std::string lenRes = fresh();
            line(lenRes + " = phi i64 [ 0, %" + predZero + " ], [ " + tot + ", %" + predDone + " ]");
            decrefFreshStrOperand(a, p, k);
            TVal out = makeNativeT(infoForType("string"), res);
            out.lenVal = lenRes;
            freshTypedStr.insert(out.v);
            return out;
        }

        bool Emitter::constIntOf(int ix, long long& out) {
            if (ix < 0 || ix >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)ix];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            try { out = std::stoll(e.intText); } catch (...) { return false; }
            return true;
        }

    }  // namespace detail
}  // namespace rp::cli
