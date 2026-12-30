#include "CodegenEmitter.h"

// Emitter 方法定义：快速路径与拼接/重复（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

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
