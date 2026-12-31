#include "CodegenEmitter.h"
#include <cstdlib>

// Emitter 方法定义：快速路径与拼接/重复（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        // 已删路径（不得恢复）：字符串重复运行时发射旧链（fastStringRepeat/fastStringSelfRepeat，
        // malloc + 整串 memcpy 循环拼串）已整链删除，定义不复活；重复形态命中点一律走 dynGone 崩溃桩。
        // 仅存的重复相关代码为编译期已知文本/长度分析（constStringOfExpr/KnownState，非发射路径）。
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
                line(r + " = add nsw i64 " + la + ", " + lb);
            } else if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b)) {
                const std::string la = measureStrLen(e.a), lb = measureStrLen(e.b);
                r = fresh();
                line(r + " = add nsw i64 " + la + ", " + lb);
            } else {
                const std::string v = emitValue(idx);
                leafValOf[idx] = v;
                r = fresh();
                dynGone<void>("dyn-line-emit");
            }
            lenOfCache[idx] = r;
            return r;
        }

        // 超有符号 i128 的整数 (如 frombase 超界值 2^127): 按有符号位宽分 i64 块存入整数常量区——
        // 两块 i64 只够有符号 128 位 (高块位模式 >= 2^63 时该块值已超出 i64 最大值, 须进位第三块),
        // 故块数按符号位宽计 (ceil(129/64)=3), 每块都是合法 i64 值。返回由块合成的 i128 位模式 SSA
        // 供现有消费路径; 现有 print 按有符号 i128 读该位模式得负值是 print 的独立 bug, 本次不碰。
        std::string Emitter::intConstAreaValue(const std::string& intText) {
            uint64_t lo = 0, hi = 0;
            splitI128Text(intText.empty() ? "0" : intText, lo, hi);
            const bool neg = !intText.empty() && intText[0] == '-';
            const long long limb1 = (long long)hi;
            const bool three = !neg && (hi >> 63) != 0;
            const std::string ckey = std::to_string(lo) + ":" + std::to_string(hi) + (three ? ":3" : ":2");
            const std::string base = "rpCI$" + rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, std::string_view(ckey)));
            const std::string loSym = base + "$lo", hiSym = base + "$hi", topSym = base + "$top";
            if (declaredSyms.insert(loSym).second) {
                pending += "@" + loSym + " = private constant i64 " + std::to_string((long long)lo) + "\n";
                pending += "@" + hiSym + " = private constant i64 " + std::to_string(limb1) + "\n";
                if (three) pending += "@" + topSym + " = private constant i64 1\n";
            }
            const std::string l = fresh(), h = fresh(), le = fresh(), he = fresh(), hs = fresh(), r = fresh();
            line(l + " = load i64, ptr @" + loSym);
            line(h + " = load i64, ptr @" + hiSym);
            line(le + " = zext i64 " + l + " to i128");
            line(he + " = zext i64 " + h + " to i128");
            line(hs + " = shl nsw i128 " + he + ", 64");
            line(r + " = or i128 " + hs + ", " + le);
            return r;
        }

        Emitter::TVal Emitter::makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv, const std::string& text, const std::string& sym, const std::string& typeName) {
            switch (bk) {
                case BasicKind::Bool: return makeBoolT(bv ? "true" : "false");
                case BasicKind::Int: {
                    CellInfo info = infoForType(typeName.empty() ? "int-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Int)
                        return dynGone<TVal>("makeDynT");
                    const std::string ty = tyForInfo(info);
                    const std::string txt = intText.empty() ? "0" : intText;
                    // 按字面量自身类型长度直发(极其严重bug修复): 原一律先物化 i128 常量再 trunc 到目标宽度,
                    // 装不下靠截断掩盖——rp 有 int-32/64/128 之分, 长度判定应在编译期完成(解析器
                    // parseBaseNumber 的 int-64 上限与 convertToNumeric 的 fitsIntWidth 已按声明宽度
                    // 拒绝超界), 发射器按 ty 宽度直发文本常量即可, 不存在"先存 i128 再截断"。超界到达
                    // 这里是内部错误: 立即崩溃, 不得 trunc 静默截断。
                    uint64_t lo = 0, hi = 0;
                    bool fits = splitI128Text(txt, lo, hi);
                    if (fits && ty == "i64")
                        fits = hi == ((long long)lo < 0 ? ~0ULL : 0ULL);
                    else if (fits && ty == "i32") {
                        const long long sv = (long long)lo;
                        fits = hi == (sv < 0 ? ~0ULL : 0ULL) && sv >= -2147483647LL - 1 && sv <= 2147483647LL;
                    }
                    if (!fits) {
                        std::fprintf(stderr, "internal error: integer literal does not fit its declared width\n");
                        std::abort();
                    }
                    if (ty == "i128") {
                        const bool negTxt = !txt.empty() && txt[0] == '-';
                        const bool out128 = !negTxt ? (hi >> 63) != 0
                                                    : ((hi >> 63) == 0 && (hi != 0 || lo != 0));
                        if (out128) return makeNativeT(info, intConstAreaValue(txt));
                    }
                    return makeNativeT(info, txt);
                }
                case BasicKind::Float: {
                    CellInfo info = infoForType(typeName.empty() ? "float-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Float)
                        return dynGone<TVal>("makeDynT");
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

        // 编译期常量格记录 -> TVal (读点代入): 类型与值均编译期定, 不落格不读格;
        // 字符串/字节经字面量池取指针 (池格惰性发射, 无直读点时不入 IR)
        Emitter::TVal Emitter::constCellTVal(const ConstCellVal& rec) {
            switch (rec.bk) {
                case BasicKind::Int:
                    return makeLiteralT(BasicKind::Int, rec.intText, 0.0, false, "", "",
                                        rec.typeName.empty() ? "int-64" : rec.typeName);
                case BasicKind::Float:
                    return makeLiteralT(BasicKind::Float, "", rec.floatValue, false, "", "",
                                        rec.typeName.empty() ? "float-64" : rec.typeName);
                case BasicKind::Bool:
                    return makeLiteralT(BasicKind::Bool, "", 0.0, rec.boolValue, "", "", "bool");
                case BasicKind::String:
                case BasicKind::Bytes: {
                    const bool isB = rec.bk == BasicKind::Bytes;
                    const std::string sym = litSymFor(rec.fileId, isB ? 'B' : 'S', 0, rec.text, isB);
                    return makeLiteralT(rec.bk, "", 0.0, false, rec.text, sym,
                                        rec.typeName.empty() ? (isB ? "bytes" : "string") : rec.typeName);
                }
                default:
                    return makeLiteralT(BasicKind::None, "", 0.0, false, "", "", "none");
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
            line(tot + " = add nsw i64 " + la + ", " + lb);
            line(sz + " = add nsw i64 " + tot + ", 9");  // +8 堆头 + 末尾 \0（长度由运行期决定时才有）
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
            line(tot + " = add nsw i64 " + la + ", " + lb);
            line(nb + " = call ptr @malloc(i64 " + tot + ")");
            const std::string Lca = freshLabel(), Lsa = freshLabel(), Lcb = freshLabel(), Ljoin = freshLabel();
            const std::string ea2 = fresh(), srcA = fresh(), eb2 = fresh(), srcB = fresh(), za = fresh(), zb = fresh();
            line(ea2 + " = add nsw i64 " + oa + ", 0");
            line(srcA + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + ea2);
            line(za + " = icmp eq i64 " + la + ", 0");
            brIf(za, Lsa, Lca);
            block(Lca);
            line("call ptr @memcpy(ptr " + nb + ", ptr " + srcA + ", i64 " + la + ")");
            br(Lsa);
            block(Lsa);
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + la);
            line(eb2 + " = add nsw i64 " + ob + ", 0");
            line(srcB + " = getelementptr inbounds i8, ptr " + pb + ", i64 " + eb2);
            line(zb + " = icmp eq i64 " + lb + ", 0");
            brIf(zb, Ljoin, Lcb);
            block(Lcb);
            line("call ptr @memcpy(ptr " + dst + ", ptr " + srcB + ", i64 " + lb + ")");
            br(Ljoin);
            block(Ljoin);
            // 新产操作数拷贝后释放：原生临时直放；旧路径 通用值盒 bytes 临时登记于 freshStr
            // （binopCall/deepcopy 产自有缓冲，借用视图不登记），基址恒为 malloc 指针
            if (freshTypedBytes.count(a.v) || (a.isDyn() && freshStr.count(a.v)))
                line("call void @free(ptr " + pa + ")");
            if (b.v != a.v && (freshTypedBytes.count(b.v) || (b.isDyn() && freshStr.count(b.v))))
                line("call void @free(ptr " + pb + ")");
            TVal r = makeBytesFromParts(nb, "0", tot, "1", 1);
            freshTypedBytes.insert(r.v);
            return r;
        }

        // 已删路径（不得恢复）：typed 字符串重复发射旧链（repeatStrT，malloc 倍增 memcpy 循环 +
        // %rp.Str phi 拼串 + 写回格）已整链删除，定义不复活；重复值形态命中点一律走 dynGone 崩溃桩。
        // print 的编译期已知重复直打见 CodegenStmt PrintStmt P11 拦截，不经本路径。
        bool Emitter::constIntOf(int ix, long long& out) {
            if (ix < 0 || ix >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)ix];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            try { out = std::stoll(e.intText); } catch (...) { return false; }
            return true;
        }


    }  // namespace detail
}  // namespace rp::cli
