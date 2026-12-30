#include "CodegenEmitter.h"

// Emitter 方法定义：格子读写与字符串/字节所有权（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void Emitter::nativeStrIncrefPtr(const std::string& p) {
            const std::string hp = fresh(), cnt = fresh(), nn = fresh();
            line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = add i64 " + cnt + ", 1");
            line("store i64 " + nn + ", ptr " + hp);
        }

        void Emitter::nativeStrDecrefPtrVal(const std::string& p) {
            const std::string hp = fresh(), cnt = fresh(), nn = fresh(), is0 = fresh();
            const std::string Lfree = freshLabel(), Ldone = freshLabel();
            line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = sub i64 " + cnt + ", 1");
            line("store i64 " + nn + ", ptr " + hp);
            line(is0 + " = icmp eq i64 " + nn + ", 0");
            brIf(is0, Lfree, Ldone);
            block(Lfree);
            line("call void @free(ptr " + hp + ")");
            br(Ldone);
            block(Ldone);
        }

        void Emitter::nativeStrIncrefPtrChecked(const std::string& p) {
            const std::string nz = fresh();
            line(nz + " = icmp ne ptr " + p + ", null");
            const std::string Ldo = freshLabel(), Ldone = freshLabel();
            brIf(nz, Ldo, Ldone);
            block(Ldo);
            nativeStrIncrefPtr(p);
            br(Ldone);
            block(Ldone);
        }

        void Emitter::nativeStrDecrefPtrValChecked(const std::string& p) {
            const std::string nz = fresh();
            line(nz + " = icmp ne ptr " + p + ", null");
            const std::string Ldo = freshLabel(), Ldone = freshLabel();
            brIf(nz, Ldo, Ldone);
            block(Ldo);
            nativeStrDecrefPtrVal(p);
            br(Ldone);
            block(Ldone);
        }

        void Emitter::nativeStrDecrefOld(const std::string& ptr) {
            if (provOf(ptr) != 1) return;
            const TVal old = loadTyped(ptr, infoForType("string"));
            const std::string p = extractField("%rp.Str", old.v, 0);
            nativeStrDecrefPtrValChecked(p);
        }

        void Emitter::freeOldBytes(const std::string& ptr) {
            const TVal old = loadTyped(ptr, infoForType("bytes"));
            const std::string own = extractField("%rp.Bytes", old.v, 3);
            const std::string c1 = fresh();
            line(c1 + " = icmp eq i64 " + own + ", 1");
            const std::string Ldo = freshLabel(), Ldone = freshLabel();
            brIf(c1, Ldo, Ldone);
            block(Ldo);
            const std::string p = extractField("%rp.Bytes", old.v, 0);
            line("call void @free(ptr " + p + ")");
            br(Ldone);
            block(Ldone);
        }

        Emitter::TVal Emitter::copyBytesNative(const TVal& t) {
            const std::string p = extractField("%rp.Bytes", t.v, 0);
            const std::string off = extractField("%rp.Bytes", t.v, 1);
            const std::string len = extractField("%rp.Bytes", t.v, 2);
            const std::string nb = fresh();
            line(nb + " = call ptr @malloc(i64 " + len + ")");
            const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
            line(nz + " = icmp ne i64 " + len + ", 0");
            brIf(nz, Lmv, Lend);
            block(Lmv);
            line("call ptr @memcpy(ptr " + nb + ", ptr " + p + ", i64 " + len + ")");
            br(Lend);
            block(Lend);
            TVal r = makeBytesFromParts(nb, off, len, "1", 1);
            freshTypedBytes.insert(r.v);
            return r;
        }

        Emitter::TVal Emitter::heapCopyStringNative(const TVal& t) {
            const std::string p = extractField("%rp.Str", t.v, 0);
            const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
            const std::string sz = fresh(), base = fresh(), bufp = fresh();
            line(sz + " = add i64 " + len + ", 8");
            line(base + " = call ptr @malloc(i64 " + sz + ")");
            line("store i64 1, ptr " + base);
            line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
            const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
            line(nz + " = icmp ne i64 " + len + ", 0");
            brIf(nz, Lmv, Lend);
            block(Lmv);
            line("call ptr @memcpy(ptr " + bufp + ", ptr " + p + ", i64 " + len + ")");
            br(Lend);
            block(Lend);
            TVal r = makeStrFromParts(bufp, len, 1);
            freshTypedStr.insert(r.v);
            return r;
        }

        Emitter::TVal Emitter::escapeCopyNative(TVal t) {
            if (t.isDyn()) return t;
            if (t.kind == CellKind::Str) {
                // 所有权类静态已知（格事实/构造点登记）：堆所有权增引用直存，静态字面量借用直存，
                // 其余（自有存储 2 / 参数借入 3 / 未知 -1）一律转堆副本（须 lenVal 可得：
                // 注解/格事实/Dyn 字段5 由调用方填充）。
                if (t.aux == 1) {
                    if (!freshTypedStr.count(t.v)) nativeStrIncrefPtrChecked(extractField("%rp.Str", t.v, 0));
                    return t;
                }
                if (t.aux == 0) return t;
                return heapCopyStringNative(t);
            }
            if (t.kind == CellKind::Bytes) {
                if (freshTypedBytes.count(t.v)) return t;
                return copyBytesNative(t);
            }
            if (t.kind == CellKind::Tuple) {
                std::vector<TVal> elems;
                for (size_t i = 0; i < t.shape.elemTypes.size(); ++i)
                    elems.push_back(escapeCopyNative(tupleElemTVal(t, t.shape, i)));
                return buildTupleT(elems, t.shape);
            }
            return t;
        }

        Emitter::TVal Emitter::loadTyped(const std::string& ptr, const CellInfo& info) {
            const std::string ty = tyForInfo(info);
            const std::string t = fresh();
            if (!((info.kind == CellKind::Str || info.kind == CellKind::Bytes) && info.inlineLen >= 0) && info.kind != CellKind::UnionCompact)
                line(t + " = load " + ty + ", ptr " + ptr);
            if (info.kind == CellKind::Str && info.inlineLen >= 0) {
                const std::string nn = std::to_string(info.inlineLen);
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal r; r.kind = CellKind::Str; r.typeName = "string"; r.ty = "%rp.Str";
                r.v = ins; r.aux = 2;
                const auto lit2 = cellLen.find(ptr);
                r.lenVal = lit2 != cellLen.end() ? std::to_string(lit2->second) : inlineScanLen(gp, info.inlineLen);
                return r;
            }
            if (info.kind == CellKind::Bytes && info.inlineLen >= 0) {
                // 内联 bytes 格读：格内只有内容字节，格宽为全部赋值最大长度，逻辑长度取读点 cellLen 事实（短写后即短长）；
                // 组成临时描述符（ptr=格地址、off=0、len=当前逻辑长度、own=0 借用）供读端按字段取数，格本身不含任何元数据
                const std::string nn = std::to_string(info.inlineLen);
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Bytes zeroinitializer, ptr " + gp + ", 0");
                const auto lit2 = cellLen.find(ptr);
                const std::string lenText = lit2 != cellLen.end() ? std::to_string(lit2->second) : std::to_string(info.inlineLen);
                const std::string ins2 = fresh();
                line(ins2 + " = insertvalue %rp.Bytes " + ins + ", i64 " + lenText + ", 2");
                TVal r; r.kind = CellKind::Bytes; r.typeName = "bytes"; r.ty = "%rp.Bytes";
                r.v = ins2; r.aux = 2;
                r.lenVal = lenText;
                return r;
            }
            if (info.kind == CellKind::UnionCompact) {
                // 紧凑并集格读：tag 尾随于 payload 之后，按成员码拼 %rp.Value（存储只有 payload+1B）
                const long long payload = info.inlineLen;
                bool hasInt = false, hasFloat = false, hasStr = false;
                { std::string rest = info.unionTypes;
                  while (!rest.empty()) {
                      const size_t cp = rest.find(',');
                      const std::string m = cp == std::string::npos ? rest : rest.substr(0, cp);
                      if (m == "string") hasStr = true;
                      else if (m == "none") {}
                      else { const TInfo tp = parseTypeName(m); if (tp.kind == TKind::Int) hasInt = true; else if (tp.kind == TKind::Float) hasFloat = true; }
                      if (cp == std::string::npos) break;
                      rest = rest.substr(cp + 1);
                  } }
                const std::string tgp = fresh();
                line(tgp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + std::to_string(payload));
                const std::string tagb = fresh();
                line(tagb + " = load i8, ptr " + tgp);
                const std::string tag = fresh();
                line(tag + " = zext i8 " + tagb + " to i64");
                const std::string pay = fresh();
                line(pay + " = load i64, ptr " + ptr);
                const auto isCode = [&](int code) {
                    const std::string c = fresh();
                    line(c + " = icmp eq i64 " + tag + ", " + std::to_string(code));
                    return c;
                };
                std::string kindVal = "0";
                std::string f1 = "0", f2 = "0", f3 = "0.000000e+00", f4 = "null", f5 = "0";
                if (hasInt) {
                    const std::string ci = isCode(3);
                    const std::string kk = fresh();
                    line(kk + " = select i1 " + ci + ", i64 3, i64 " + kindVal);
                    kindVal = kk;
                    const std::string s1 = fresh();
                    line(s1 + " = select i1 " + ci + ", i64 " + pay + ", i64 0");
                    f1 = s1;
                    const std::string hi = fresh();
                    line(hi + " = ashr i64 " + pay + ", 63");
                    const std::string s2 = fresh();
                    line(s2 + " = select i1 " + ci + ", i64 " + hi + ", i64 0");
                    f2 = s2;
                }
                if (hasFloat) {
                    const std::string cf = isCode(4);
                    const std::string kk = fresh();
                    line(kk + " = select i1 " + cf + ", i64 4, i64 " + kindVal);
                    kindVal = kk;
                    const std::string db = fresh();
                    line(db + " = bitcast i64 " + pay + " to double");
                    const std::string s3 = fresh();
                    line(s3 + " = select i1 " + cf + ", double " + db + ", double 0.000000e+00");
                    f3 = s3;
                }
                if (hasStr) {
                    const std::string cs = isCode(5);
                    const std::string kk = fresh();
                    line(kk + " = select i1 " + cs + ", i64 5, i64 " + kindVal);
                    kindVal = kk;
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                    const auto lit3 = cellLen.find(ptr);
                    const std::string slen = lit3 != cellLen.end() ? std::to_string(lit3->second) : inlineScanLen(gp, payload);
                    const std::string s4 = fresh();
                    line(s4 + " = select i1 " + cs + ", ptr " + gp + ", ptr null");
                    f4 = s4;
                    const std::string s5 = fresh();
                    line(s5 + " = select i1 " + cs + ", i64 " + slen + ", i64 0");
                    f5 = s5;
                }
                std::string v = "zeroinitializer";
                const std::pair<int, std::string> fields[6] = {{0, "i64 " + kindVal}, {1, "i64 " + f1}, {2, "i64 " + f2}, {3, "double " + f3}, {4, "ptr " + f4}, {5, "i64 " + f5}};
                for (const auto& fd : fields) {
                    const std::string ins = fresh();
                    line(ins + " = insertvalue %rp.Value " + v + ", " + fd.second + ", " + std::to_string(fd.first));
                    v = ins;
                }
                if (hasInt) intPairOf[v] = {f1, f2};
                return makeDynT(v);
            }
            if (info.kind == CellKind::Str) {
                TVal r = makeNativeT(info, t, provOf(ptr));
                const auto lit = cellLen.find(ptr);
                if (lit != cellLen.end()) r.lenVal = std::to_string(lit->second);
                return r;
            }
            return makeNativeT(info, t);
        }

        Emitter::CellInfo Emitter::infoForPtr(const std::string& ptr) {
            CellInfo info;
            if (ptr.size() >= 5 && ptr[0] == '%' && ptr[1] == 'c') {
                // 捕获参数 %c<owner>_<slot>[b|c]：归属主槽分类（slotInfoByKey）
                const size_t us = ptr.find('_', 2);
                bool ok = us != std::string::npos && us > 2;
                int ow = -1, sl = -1;
                if (ok) {
                    const std::string tail = ptr.substr(us + 1, ptr.size() - us - 1);
                    const std::string digits = (!tail.empty() && (tail.back() == 'b' || tail.back() == 'c'))
                        ? tail.substr(0, tail.size() - 1) : tail;
                    const auto allDig = [](const std::string& t) {
                        return !t.empty() && t.find_first_not_of("0123456789") == std::string::npos;
                    };
                    const std::string head = ptr.substr(2, us - 2);
                    if (allDig(head) && allDig(digits)) {
                        ow = std::stoi(head);
                        sl = std::stoi(digits);
                    } else ok = false;
                }
                if (ok && ow >= 0 && sl >= 0) {
                    const auto it = slotInfoByKey.find(std::to_string(fileId) + ":" + std::to_string(ow) + ":" + std::to_string(sl));
                    if (it != slotInfoByKey.end()) return it->second;
                }
                return info;
            }
            if (ptr.size() >= 3 && ptr[0] == '%' && (ptr[1] == 's' || ptr[1] == 'a')) {
                bool digits = true;
                for (size_t i = 2; i < ptr.size(); ++i) if (ptr[i] < '0' || ptr[i] > '9') digits = false;
                if (digits) {
                    const int idx = std::stoi(ptr.substr(2));
                    if (idx >= 0 && idx < (int)curSlotInfo.size()) return curSlotInfo[(size_t)idx];
                }
                return info;
            }
            if (!ptr.empty() && ptr[0] == '@') {
                std::string sym = ptr.substr(1);
                const size_t kp = sym.rfind("$k");
                if (kp != std::string::npos && kp + 2 < sym.size() &&
                    sym.find_first_not_of("0123456789", kp + 2) == std::string::npos)
                    sym = sym.substr(0, kp);
                const auto it = cellInfoBySym.find(sym);
                if (it != cellInfoBySym.end()) return it->second;
            }
            return info;
        }

        Emitter::TVal Emitter::copyForStoreNative(const TVal& t, const CellInfo& info) {
            if (info.kind == CellKind::Dyn) return t;
            TVal sv = convertNativeToInfo(t, info);
            if (info.kind == CellKind::Str) return escapeCopyNative(sv);
            if (info.kind == CellKind::Bytes) {
                if (freshTypedBytes.count(sv.v)) return sv;
                return copyBytesNative(sv);
            }
            if (info.kind == CellKind::Tuple) {
                std::vector<TVal> elems;
                for (size_t i = 0; i < info.shape.elemTypes.size(); ++i) {
                    TVal ev = tupleElemTVal(sv, info.shape, i);
                    elems.push_back(copyForStoreNative(ev, infoForType(info.shape.elemTypes[i])));
                }
                return buildTupleT(elems, info.shape);
            }
            return sv;
        }

        Emitter::TVal Emitter::storeInlineText(const std::string& ptr, const CellInfo& info, const std::string& text) {
            const std::string nn = std::to_string(info.inlineLen);
            // 已知文本写入内联格：字面量去重存一份全局，memcpy 实际内容、其余补零到格宽
            if (text.empty()) {
                const std::string mc = fresh();
                line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
            } else {
                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
                const std::string mc = fresh();
                line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr @" + sym + ", i64 " +
                     std::to_string(text.size()) + ")");
                if ((long long)text.size() < info.inlineLen) {
                    const std::string gp0 = fresh();
                    line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " +
                         std::to_string(text.size()));
                    const std::string ms = fresh();
                    line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " +
                         std::to_string(info.inlineLen - (long long)text.size()) + ")");
                }
            }
            cellProv[ptr] = 2;
            setCellLen(ptr, std::to_string(text.size()), -1);
            const std::string gp = fresh();
            line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
            const std::string ins = fresh();
            line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
            TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
            rv.v = ins; rv.aux = 2; rv.lenVal = std::to_string(text.size());
            return rv;
        }

        Emitter::TVal Emitter::storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow) {
            const std::string ty = tyForInfo(target);
            if (target.kind == CellKind::Dyn) {
                if (val.isDyn()) {
                    storeTo(ptr, val.v, typeNeedsCopy(valExpr), valExpr);
                    return val;
                }
                TVal sv = val;
                const bool freshB = freshTypedBytes.count(val.v) != 0;
                if ((val.kind == CellKind::Bytes || val.kind == CellKind::Tuple) && !borrow && !freshB)
                    sv = escapeCopyNative(val);
                const std::string dv = packToDyn(sv, false);
                storeTo(ptr, dv, false, valExpr);
                return makeDynT(dv);
            }
            if (target.kind == CellKind::UnionCompact) return storeUnionCompact(ptr, val, target, valExpr, borrow);
            TVal sv = convertNativeToInfo(val, target);
            if (target.kind == CellKind::Bytes && target.inlineLen >= 0) return storeBytesInline(ptr, sv, val, target, valExpr);
            if (target.kind == CellKind::Str) return storeStrTyped(ptr, sv, val, target, valExpr);
            if (target.kind == CellKind::Bytes) {
                if (borrow) {
                    const std::string nt = fresh();
                    line(nt + " = insertvalue %rp.Bytes " + sv.v + ", i64 0, 3");
                    TVal nv = makeNativeT(target, nt, 0);
                    line("store %rp.Bytes " + nv.v + ", ptr " + ptr);
                    return nv;
                }
                if (freshTypedBytes.count(sv.v)) {
                    freeOldBytes(ptr);
                    line("store %rp.Bytes " + sv.v + ", ptr " + ptr);
                    return sv;
                }
                TVal copied = copyBytesNative(sv);
                freeOldBytes(ptr);
                line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                return copied;
            }
            if (target.kind == CellKind::Tuple) {
                TVal stored = copyForStoreNative(sv, target);
                line("store " + ty + " " + stored.v + ", ptr " + ptr);
                return stored;
            }
            (void)valExpr; (void)borrow;
            line("store " + ty + " " + sv.v + ", ptr " + ptr);
            return sv;
        }

        // 紧凑并集格写（storeTyped 的 UnionCompact 分支）
        Emitter::TVal Emitter::storeUnionCompact(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow) {
            // 紧凑并集格写：payload 按成员形态写、尾随 tag 写成员码；字符串内容零填充至 payload（读端扫描定长依赖此约定）
            const long long payload = target.inlineLen;
            const std::string payS = std::to_string(payload);
            const std::string tagp = fresh();
            line(tagp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + payS);
            cellLen.erase(ptr);
            if (val.isDyn()) {
                const std::string kd = dynField(val.v, 0);
                const std::string isS = fresh();
                line(isS + " = icmp eq i64 " + kd + ", 5");
                const std::string tag8 = fresh();
                line(tag8 + " = trunc i64 " + kd + " to i8");
                const std::string Lstr = freshLabel(), Lnum = freshLabel(), Ljoin = freshLabel();
                brIf(isS, Lstr, Lnum);
                block(Lstr);
                { const std::string sp = dynField(val.v, 4);
                  const std::string ln0 = dynField(val.v, 5);
                  const std::string over = fresh();
                  line(over + " = icmp ugt i64 " + ln0 + ", " + payS);
                  const std::string ln = fresh();
                  line(ln + " = select i1 " + over + ", i64 " + payS + ", i64 " + ln0);
                  const std::string dc = fresh();
                  line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + ln + ")");
                  const std::string rem = fresh();
                  line(rem + " = sub i64 " + payS + ", " + ln);
                  const std::string zp = fresh();
                  line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + ln);
                  const std::string mc = fresh();
                  line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
                line("store i8 " + tag8 + ", ptr " + tagp);
                br(Ljoin);
                block(Lnum);
                { const std::string f1 = dynField(val.v, 1);
                  const std::string f3d = dynField(val.v, 3);
                  const std::string isF = fresh();
                  line(isF + " = icmp eq i64 " + kd + ", 4");
                  const std::string fbits = fresh();
                  line(fbits + " = bitcast double " + f3d + " to i64");
                  const std::string payv = fresh();
                  line(payv + " = select i1 " + isF + ", i64 " + fbits + ", i64 " + f1);
                  line("store i64 " + payv + ", ptr " + ptr); }
                line("store i8 " + tag8 + ", ptr " + tagp);
                br(Ljoin);
                block(Ljoin);
                cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::Str) {
                std::string text;
                std::string alen;
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str"; rv.aux = 2;
                if (valExpr >= 0 && constStringOfExpr(valExpr, text) && (long long)text.size() <= payload) {
                    std::string padded = text;
                    if ((long long)padded.size() < payload) padded.append((size_t)(payload - (long long)padded.size()), '\0');
                    line("store " + llvmBytesConstant(padded) + ", ptr " + ptr);
                    alen = std::to_string(text.size());
                    setCellLen(ptr, alen, -1);
                } else {
                    std::string sp = extractField("%rp.Str", val.v, 0);
                    alen = val.lenVal;
                    if (alen.empty() && valExpr >= 0) {
                        const long long L0 = exprStrLen(valExpr);
                        if (L0 >= 0) alen = std::to_string(L0);
                    }
                    if (alen.empty()) alen = payS;
                    long long cl = -1;
                    if (parseConstLen(alen, cl) && cl > payload) alen = payS;
                    { const std::string isNull = fresh();
                      line(isNull + " = icmp eq ptr " + sp + ", null");
                      const std::string spG = fresh();
                      line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                      sp = spG;
                      const std::string lenG = fresh();
                      line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                      const std::string over = fresh();
                      line(over + " = icmp ugt i64 " + lenG + ", " + payS);
                      const std::string lenC = fresh();
                      line(lenC + " = select i1 " + over + ", i64 " + payS + ", i64 " + lenG);
                      alen = lenC; }
                    const std::string dc = fresh();
                    line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + alen + ")");
                    if (parseConstLen(alen, cl)) {
                        if (cl < payload) {
                            const std::string zp = fresh();
                            line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                            const std::string mc = fresh();
                            line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + std::to_string(payload - cl) + ")");
                        }
                        setCellLen(ptr, alen, valExpr);
                    } else {
                        const std::string rem = fresh();
                        line(rem + " = sub i64 " + payS + ", " + alen);
                        const std::string zp = fresh();
                        line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                        const std::string mc = fresh();
                        line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")");
                    }
                }
                line("store i8 5, ptr " + tagp);
                cellProv[ptr] = 2;
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                rv.v = ins; rv.lenVal = alen;
                return rv;
            }
            if (val.kind == CellKind::None) {
                const std::string mc = fresh();
                line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + payS + ")");
                line("store i8 0, ptr " + tagp);
                cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::F64 || val.kind == CellKind::F32) {
                std::string d = val.v;
                if (val.ty == "float") {
                    d = fresh();
                    line(d + " = fpext float " + val.v + " to double");
                }
                const std::string bits = fresh();
                line(bits + " = bitcast double " + d + " to i64");
                line("store i64 " + bits + ", ptr " + ptr);
                line("store i8 4, ptr " + tagp);
                cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::I64 || val.kind == CellKind::I32 || val.kind == CellKind::I128) {
                const std::string x = castIntTo(val.v, val.ty, "i64");
                line("store i64 " + x + ", ptr " + ptr);
                line("store i8 3, ptr " + tagp);
                cellProv.erase(ptr);
                return val;
            }
            // 其它成员形态兜底：装箱后走动态分派通道
            return storeTyped(ptr, makeDynT(packToDyn(val, false)), target, valExpr, borrow);
        }

        // 字符串格写（storeTyped 的 Str 分支；sv 为已转目标形态的值）
        Emitter::TVal Emitter::storeStrTyped(const std::string& ptr, TVal sv, const TVal& val, const CellInfo& target, int valExpr) {
            if (target.inlineLen >= 0) {
                // 内容恒定已知格：按字节数直接写内容（分类器保证每次写入都是同长已知内容；
                // 求值失败兜底按已知长度 memcpy，语义不变）
                const std::string nn = std::to_string(target.inlineLen);
                if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                    cellProv[ptr] = 2;
                    setCellLen(ptr, "0", -1);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                    const std::string ins = fresh();
                    line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                    TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                    rv.v = ins; rv.aux = 2; rv.lenVal = "0";
                    return rv;
                }
                std::string text;
                std::string alen;
                if (valExpr >= 0 && constStringOfExpr(valExpr, text) && (long long)text.size() <= target.inlineLen) {
                    return storeInlineText(ptr, target, text);
                } else {
                    const std::string sp = extractField("%rp.Str", sv.v, 0);
                    alen = sv.lenVal;
                    { long long cl0 = -1;
                      if (!alen.empty() && !parseConstLen(alen, cl0)) {
                          const long long L0 = valExpr >= 0 ? exprStrLen(valExpr) : -1;
                          if (L0 >= 0) alen = std::to_string(L0);
                          else if (valExpr < 0) alen = nn;  // 入口拷贝：分类器保证实参长 == 格宽，不信装箱字段
                      } }
                    if (alen.empty() && valExpr >= 0) {
                        const long long L0 = exprStrLen(valExpr);
                        if (L0 >= 0) alen = std::to_string(L0);
                    }
                    if (alen.empty()) alen = nn;
                    const std::string alenOrig = alen;
                    const std::string isNull = fresh();
                    line(isNull + " = icmp eq ptr " + sp + ", null");
                    const std::string lenG = fresh();
                    line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                    const std::string over = fresh();
                    line(over + " = icmp ugt i64 " + lenG + ", " + nn);
                    const std::string lenC = fresh();
                    line(lenC + " = select i1 " + over + ", i64 " + nn + ", i64 " + lenG);
                    const std::string spG = fresh();
                    line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                    const std::string dc = fresh();
                    line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + spG + ", i64 " + lenC + ")");
                    { const std::string rem = fresh();
                      line(rem + " = sub i64 " + nn + ", " + lenC);
                      const std::string zp2 = fresh();
                      line(zp2 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + lenC);
                      const std::string mc = fresh();
                      line(mc + " = call ptr @memset(ptr " + zp2 + ", i32 0, i64 " + rem + ")"); }
                    alen = alenOrig;
                    long long clO = -1;
                    if (parseConstLen(alenOrig, clO) && clO > target.inlineLen) alen = nn;
                }
                cellProv[ptr] = 2;
                setCellLen(ptr, alen, valExpr);
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                rv.v = ins; rv.aux = 2; rv.lenVal = alen;
                return rv;
            }
            // 长度走编译期（sv.lenVal；空时用表达式注解补齐），所有权走格事实 cellProv：
            // aux=2 自有存储拷贝（无 companion 时转堆副本兜底）、aux=1/0 直接存（堆增引用、
            // 静态借用），aux=-1/3 按格事实/运行时 kind 字段分派（源格恒已知时编译期定案）。
            const std::string p = extractField("%rp.Str", sv.v, 0);
            std::string len = sv.lenVal;
            if (len.empty() && valExpr >= 0) {
                const long long L = exprStrLen(valExpr);
                if (L >= 0) len = std::to_string(L);
            }
            if (len.empty()) len = "0";  // 末路兜底：len 执法已保证读出点编译期可知
            sv.lenVal = len;
            if (sv.aux == 2) {
                Comp comp;
                if (compOf(ptr, comp)) {
                    nativeStrDecrefOld(ptr);
                    std::string need = len;
                    if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                    const std::string buf = emitAcquireBuf(comp, need);
                    const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
                    line(nz + " = icmp ne i64 " + len + ", 0");
                    brIf(nz, Lmv, Lend);
                    block(Lmv);
                    line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                    br(Lend);
                    block(Lend);
                    if (target.nulTerm) {
                        const std::string zp = fresh();
                        line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                        line("store i8 0, ptr " + zp);
                    }
                    TVal nv = makeStrFromParts(buf, len, 2);
                    line("store %rp.Str " + nv.v + ", ptr " + ptr);
                    cellProv[ptr] = 2;
                    setCellLen(ptr, len, valExpr);
                    return nv;
                }
                TVal copiedAux2 = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + copiedAux2.v + ", ptr " + ptr);
                cellProv[ptr] = 1;
                setCellLen(ptr, len, valExpr);
                return copiedAux2;
            }
            if (sv.aux == 1) {
                if (!freshTypedStr.count(sv.v)) nativeStrIncrefPtrChecked(p);
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + sv.v + ", ptr " + ptr);
                cellProv[ptr] = 1;
                setCellLen(ptr, len, valExpr);

                return sv;
            }
            if (sv.aux == 0 && !target.nulTerm) {
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + sv.v + ", ptr " + ptr);
                cellProv[ptr] = 0;
                setCellLen(ptr, len, valExpr);

                return sv;
            }
            // aux=-1（Dyn/未知）或 3（参数借入）：源 kind 静态已知者直行；否则按运行时 kind 字段分派
            long long cl = -1;
            parseConstLen(len, cl);
            if (sv.aux == 3) {
                // 函数参数借入：指针直存不拷贝（长度由读出点注解补齐），覆写不递减源缓冲
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + sv.v + ", ptr " + ptr);
                cellProv[ptr] = 3;
                cellLen.erase(ptr);
                return sv;
            }
            if ((sv.aux == -1 && !sv.isDyn()) || (sv.aux == 0 && target.nulTerm)) {
                // 借入源：目标有 companion 时拷入自有存储，否则按堆副本存（逃逸）；
                // 目标需要末尾 \0 时字面量借入无尾随空间（只读字面量区会越界），同样走拷贝
                Comp comp;
                if (compOf(ptr, comp)) {
                    nativeStrDecrefOld(ptr);
                    std::string need = len;
                    if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                    const std::string buf = emitAcquireBuf(comp, need);
                    const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                    line(nz + " = icmp ne i64 " + len + ", 0");
                    brIf(nz, Lmv, LmvEnd);
                    block(Lmv);
                    line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                    br(LmvEnd);
                    block(LmvEnd);
                    if (target.nulTerm) {
                        const std::string zp = fresh();
                        line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                        line("store i8 0, ptr " + zp);
                    }
                    TVal nv = makeStrFromParts(buf, len, 2);
                    line("store %rp.Str " + nv.v + ", ptr " + ptr);
                    cellProv[ptr] = 2;
                    setCellLen(ptr, len, valExpr);
                    return nv;
                }
                TVal copiedB = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + copiedB.v + ", ptr " + ptr);
                cellProv[ptr] = 1;
                setCellLen(ptr, len, valExpr);
                return copiedB;
            }
            // Dyn 运行期 kind 分派（字段2：1 堆 / 2 自有存储 / 其它静态）：2 拷贝入缓冲或转堆，
            // 1 增引用直存，其余直存；汇合后格事实失效
            const std::string k = dynField(sv.v, 2);
            Comp comp;
            const bool hasComp = compOf(ptr, comp);
            std::string res;
            int resAux = -1;
            if (hasComp) {
                const std::string c2 = fresh();
                line(c2 + " = icmp eq i64 " + k + ", 2");
                const std::string Lcp = freshLabel(), Lplain = freshLabel(), Ldone = freshLabel();
                brIf(c2, Lcp, Lplain);
                block(Lcp);
                nativeStrDecrefOld(ptr);
                std::string need = len;
                if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                const std::string buf = emitAcquireBuf(comp, need);
                const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                line(nz + " = icmp ne i64 " + len + ", 0");
                brIf(nz, Lmv, LmvEnd);
                block(Lmv);
                line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                br(LmvEnd);
                block(LmvEnd);
                if (target.nulTerm) {
                    const std::string zp = fresh();
                    line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                    line("store i8 0, ptr " + zp);
                }
                TVal nv = makeStrFromParts(buf, len, 2);
                const std::string predCp = curBlock;
                br(Ldone);
                block(Lplain);
                const std::string c1 = fresh();
                line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Linc = freshLabel(), LincDone = freshLabel();
                brIf(c1, Linc, LincDone);
                block(Linc);
                nativeStrIncrefPtr(p);
                br(LincDone);
                block(LincDone);
                nativeStrDecrefOld(ptr);
                const std::string predPlain = curBlock;
                br(Ldone);
                block(Ldone);
                res = fresh();
                line(res + " = phi %rp.Str [ " + nv.v + ", %" + predCp + " ], [ " + sv.v + ", %" + predPlain + " ]");
                resAux = -1;
            } else {
                const std::string c1 = fresh();
                line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Linc = freshLabel(), LincDone = freshLabel();
                brIf(c1, Linc, LincDone);
                block(Linc);
                nativeStrIncrefPtr(p);
                br(LincDone);
                block(LincDone);
                nativeStrDecrefOld(ptr);
                res = sv.v;
                resAux = 1;
            }
            line("store %rp.Str " + res + ", ptr " + ptr);
            cellProv.erase(ptr);
            setCellLen(ptr, len, valExpr);
            TVal rv = makeNativeT(target, res, resAux);
            rv.lenVal = len;
            return rv;
        }

        // 内联 bytes 格写：源描述符的 ptr/off/len 按格宽截断后 memcpy 进格、余量补零（分类器保证同长）。
        // 格内只有内容字节，无描述符、无堆缓冲；深拷贝语义由 memcpy 保证（源缓冲此后与格脱钩）。
        Emitter::TVal Emitter::storeBytesInline(const std::string& ptr, const TVal& sv, const TVal& val, const CellInfo& target, int valExpr) {
            const std::string nn = std::to_string(target.inlineLen);
            const std::string gp = fresh();
            line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
            if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                const std::string mc = fresh();
                line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                cellProv[ptr] = 2;
                setCellLen(ptr, "0", -1);
                return makeBytesFromParts(gp, "0", "0", "0", 2);
            }
            const std::string sp = extractField("%rp.Bytes", sv.v, 0);
            const std::string soff = extractField("%rp.Bytes", sv.v, 1);
            std::string slen = sv.lenVal;
            if (slen.empty()) slen = extractField("%rp.Bytes", sv.v, 2);
            const std::string src = fresh(), isNull = fresh(), lenG = fresh(), over = fresh(), lenC = fresh(), srcG = fresh();
            line(src + " = getelementptr inbounds i8, ptr " + sp + ", i64 " + soff);
            line(isNull + " = icmp eq ptr " + sp + ", null");
            line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + slen);
            line(over + " = icmp ugt i64 " + lenG + ", " + nn);
            line(lenC + " = select i1 " + over + ", i64 " + nn + ", i64 " + lenG);
            line(srcG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + src);
            const std::string dc = fresh();
            line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + srcG + ", i64 " + lenC + ")");
            { const std::string rem = fresh(), zp = fresh(), mc = fresh();
              line(rem + " = sub i64 " + nn + ", " + lenC);
              line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + lenC);
              line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
            cellProv[ptr] = 2;
            setCellLen(ptr, slen, valExpr);
            return makeBytesFromParts(gp, "0", lenC, "0", 2);
        }

        std::string Emitter::loadFrom(const std::string& ptr) {
            CellInfo info = infoForPtr(ptr);
            if (info.native()) {
                TVal t = loadTyped(ptr, info);
                return packToDyn(t, false);
            }
            const std::string t = fresh();
            line(t + " = load %rp.Value, ptr " + ptr);
            return t;
        }

        Emitter::TVal Emitter::loadNameTyped(const std::string& ptr) {
            CellInfo info = infoForPtr(ptr);
            if (info.native()) return loadTyped(ptr, info);
            const std::string t = fresh();
            line(t + " = load %rp.Value, ptr " + ptr);
            return makeDynT(t);
        }

        bool Emitter::mayStr(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts) if (m == "string") return true;
            return false;
        }

        void Emitter::emitStrIncref(const std::string& v) {
            const std::string tg = fresh(), f2 = fresh(), pp = fresh(), c5 = fresh(), c1 = fresh(), cor = fresh();
            const std::string Ldo = freshLabel(), Ldone = freshLabel();
            line(tg + " = extractvalue %rp.Value " + v + ", 0");
            line(f2 + " = extractvalue %rp.Value " + v + ", 2");
            line(pp + " = extractvalue %rp.Value " + v + ", 4");
            line(c5 + " = icmp eq i64 " + tg + ", 5");
            line(c1 + " = icmp eq i64 " + f2 + ", 1");
            line(cor + " = and i1 " + c5 + ", " + c1);
            brIf(cor, Ldo, Ldone);
            block(Ldo);
            const std::string hp = fresh(), cnt = fresh(), nn = fresh();
            line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = add i64 " + cnt + ", 1");
            line("store i64 " + nn + ", ptr " + hp);
            br(Ldone);
            block(Ldone);
        }

        void Emitter::emitStrDecrefVal(const std::string& v) {
            const std::string tg = fresh(), f2 = fresh(), pp = fresh(), c5 = fresh(), c1 = fresh(), cor = fresh();
            const std::string Ldo = freshLabel(), Lfree = freshLabel(), Ldone = freshLabel();
            line(tg + " = extractvalue %rp.Value " + v + ", 0");
            line(f2 + " = extractvalue %rp.Value " + v + ", 2");
            line(pp + " = extractvalue %rp.Value " + v + ", 4");
            line(c5 + " = icmp eq i64 " + tg + ", 5");
            line(c1 + " = icmp eq i64 " + f2 + ", 1");
            line(cor + " = and i1 " + c5 + ", " + c1);
            brIf(cor, Ldo, Ldone);
            block(Ldo);
            const std::string hp = fresh(), cnt = fresh(), nn = fresh(), is0 = fresh();
            line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = sub i64 " + cnt + ", 1");
            line("store i64 " + nn + ", ptr " + hp);
            line(is0 + " = icmp eq i64 " + nn + ", 0");
            brIf(is0, Lfree, Ldone);
            block(Lfree);
            line("call void @free(ptr " + hp + ")");
            br(Ldone);
            block(Ldone);
        }

        void Emitter::emitStrDecrefSlot(const std::string& ptr) { emitStrDecrefVal(loadFrom(ptr)); }

        void Emitter::ensureCompanionFor(const std::string& sym) {
            const bool owned = ownCellSyms.count(sym) != 0;
            if (declaredSyms.insert(sym + "$sb").second)
                pending += "@" + sym + "$sb = " + (owned ? "global ptr null, align 8\n" : "external global ptr\n");
            if (declaredSyms.insert(sym + "$sc").second)
                pending += "@" + sym + "$sc = " + (owned ? "global i64 0, align 8\n" : "external global i64\n");
            // 不再有静态 arena：全局 companion 缓冲的取得见 emitAcquireBuf（malloc）。
        }

        bool Emitter::compOf(const std::string& ptr, Comp& c) {
            if (ptr.size() >= 5 && ptr[0] == '%' && ptr[1] == 'c' && ptr.find('_') != std::string::npos) {
                // 捕获格的伴随缓冲经额外参数传入：buf/cap 格指针同式命名
                const size_t us = ptr.find('_', 2);
                const std::string tail = ptr.substr(us + 1);
                const std::string digits = (!tail.empty() && (tail.back() == 'b' || tail.back() == 'c'))
                    ? tail.substr(0, tail.size() - 1) : tail;
                const std::string head = ptr.substr(2, us - 2);
                const auto allDig = [](const std::string& t) {
                    return !t.empty() && t.find_first_not_of("0123456789") == std::string::npos;
                };
                if (allDig(head) && allDig(digits)) {
                    c = Comp{ptr + "b", ptr + "c", false};
                    if (!digits.empty() && (digits.back() == 'b' || digits.back() == 'c')) {}
                    return true;
                }
            }
            if (!ptr.empty() && ptr[0] == '@') {
                const std::string sym = ptr.substr(1);
                ensureCompanionFor(sym);
                c = Comp{"@" + sym + "$sb", "@" + sym + "$sc", false};
                return true;
            }
            if (ptr.size() >= 3 && ptr[0] == '%' && ptr[1] == 's') {
                bool digits = true;
                for (size_t i = 2; i < ptr.size(); ++i) if (ptr[i] < '0' || ptr[i] > '9') digits = false;
                if (digits) {
                    const int idx = std::stoi(ptr.substr(2));
                    if (idx >= 0 && idx < (int)compBufPtr.size() && !compBufPtr[(size_t)idx].empty()) {
                        c = Comp{compBufPtr[(size_t)idx], compCapPtr[(size_t)idx], true};
                        return true;
                    }
                }
            }
            return false;
        }

        std::string Emitter::emitAcquireBuf(const Comp& c, const std::string& need) {
            const std::string cap = fresh(), tight = fresh();
            const std::string Lgrow = freshLabel(), Luse = freshLabel(), Ljoin = freshLabel();
            line(cap + " = load i64, ptr " + c.cap);
            line(tight + " = icmp ugt i64 " + need + ", " + cap);
            brIf(tight, Lgrow, Luse);
            block(Lgrow);
            const std::string cap2 = fresh(), gt = fresh(), nc0 = fresh(), small = fresh(), ncap = fresh();
            line(cap2 + " = mul i64 " + cap + ", 2");
            line(gt + " = icmp ugt i64 " + need + ", " + cap2);
            line(nc0 + " = select i1 " + gt + ", i64 " + need + ", i64 " + cap2);
            line(small + " = icmp ult i64 " + nc0 + ", 16");
            line(ncap + " = select i1 " + small + ", i64 16, i64 " + nc0);
            const std::string nb = fresh();
            std::string growPred = Lgrow;
            if (c.local) {
                line(nb + " = alloca i8, i64 " + ncap);
            } else {
                // 全局普通变量的 companion 缓冲：长度编译期不可决定的全局字符串没有定长格可用，
                // 缓冲以 malloc 取得（旧缓冲不回收，与此前 arena 行为同：增长时旧块泄漏至程序结束）
                line(nb + " = call ptr @malloc(i64 " + ncap + ")");
            }
            line("store i64 " + ncap + ", ptr " + c.cap);
            line("store ptr " + nb + ", ptr " + c.buf);
            br(Ljoin);
            block(Luse);
            const std::string ob = fresh();
            line(ob + " = load ptr, ptr " + c.buf);
            br(Ljoin);
            block(Ljoin);
            const std::string res = fresh();
            line(res + " = phi ptr [ " + nb + ", %" + growPred + " ], [ " + ob + ", %" + Luse + " ]");
            return res;
        }

        std::string Emitter::emitStrBufValue(const std::string& buf, const std::string& len) {
            const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
            line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 2, 2");
            line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + buf + ", 4");
            line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
            return t3;
        }

        std::string Emitter::emitStrEscapeCopy(const std::string& v) {
            const std::string tg = fresh(), f2 = fresh(), c5 = fresh(), c2 = fresh(), cor = fresh();
            const std::string Ldo = freshLabel(), Ldone = freshLabel();
            const std::string prev = curBlock;
            line(tg + " = extractvalue %rp.Value " + v + ", 0");
            line(f2 + " = extractvalue %rp.Value " + v + ", 2");
            line(c5 + " = icmp eq i64 " + tg + ", 5");
            line(c2 + " = icmp eq i64 " + f2 + ", 2");
            line(cor + " = and i1 " + c5 + ", " + c2);
            brIf(cor, Ldo, Ldone);
            block(Ldo);
            const std::string r = callRt("deepcopy", "%rp.Value " + v);
            br(Ldone);
            block(Ldone);
            const std::string res = fresh();
            line(res + " = phi %rp.Value [ " + r + ", %" + Ldo + " ], [ " + v + ", %" + prev + " ]");
            freshStr.insert(res);
            return res;
        }

        void Emitter::storeTo(const std::string& ptr, const std::string& val, bool needCopy, int valExpr, bool noStrRef, bool compOk) {
            // 原生格（静态单类型）：动态值转换后按原生类型存储（值语义副本规则同动态格）
            {
                CellInfo tinfo = infoForPtr(ptr);
                if (tinfo.native()) {
                    TVal in = convertNativeToInfo(makeDynT(val), tinfo);
                    if (freshStr.count(val)) {
                        // 新产临时值归属权转移（同旧路径 freshTmp 移动语义）：aux=1 时 storeTyped 不增引用
                        if (tinfo.kind == CellKind::Str) { in.aux = 1; freshTypedStr.insert(in.v); }
                        if (tinfo.kind == CellKind::Bytes) {
                            // %rp.Value 无自有标志：重建 own=1 视图走移动支，覆写时基址才会被释放
                            const std::string bp = extractField("%rp.Bytes", in.v, 0);
                            const std::string bo = extractField("%rp.Bytes", in.v, 1);
                            const std::string bl = extractField("%rp.Bytes", in.v, 2);
                            in = makeBytesFromParts(bp, bo, bl, "1", 1);
                            freshTypedBytes.insert(in.v);
                        }
                    }
                    storeTyped(ptr, in, tinfo, valExpr, false);
                    return;
                }
            }
            // 数值打包值窄存储：int 只写 tag/lo/hi、float 只写 tag/double（其余字段不经 tag 分派不读），
            // 避免整结构体存储被后端拆成"逐轮 memset 常量尾部"。数值无深拷贝对象，直通等价。
            if (const auto iit = intPairOf.find(val); iit != intPairOf.end()) {
                const std::string g0 = fresh(), g1 = fresh(), g2 = fresh();
                line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                line(g1 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 1");
                line(g2 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 2");
                line("store i64 3, ptr " + g0);
                line("store i64 " + iit->second.first + ", ptr " + g1);
                line("store i64 " + iit->second.second + ", ptr " + g2);
                return;
            }
            if (const auto fit = floatDblOf.find(val); fit != floatDblOf.end()) {
                const std::string g0 = fresh(), g3 = fresh();
                line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                line(g3 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 3");
                line("store i64 4, ptr " + g0);
                line("store double " + fit->second + ", ptr " + g3);
                return;
            }
            // 数值字面量同走窄存储：整结构体存储会在优化后变成逐轮 memset 常量尾部
            // （var_div_loop 里 d=3 的重置支实测如此）；类型码字段一并写入。
            {
                long long llo = 0, lhi = 0, lcode = 0;
                if (literalIntParts(val, llo, lhi, lcode)) {
                    const std::string g0 = fresh(), g1 = fresh(), g2 = fresh(), g5 = fresh();
                    line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                    line(g1 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 1");
                    line(g2 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 2");
                    line(g5 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 5");
                    line("store i64 3, ptr " + g0);
                    line("store i64 " + std::to_string(llo) + ", ptr " + g1);
                    line("store i64 " + std::to_string(lhi) + ", ptr " + g2);
                    line("store i64 " + std::to_string(lcode) + ", ptr " + g5);
                    return;
                }
                std::string ldbl;
                long long lcode2 = 0;
                if (literalFloatParts(val, ldbl, lcode2)) {
                    const std::string g0 = fresh(), g3 = fresh(), g5 = fresh();
                    line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                    line(g3 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 3");
                    line(g5 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 5");
                    line("store i64 4, ptr " + g0);
                    line("store double " + ldbl + ", ptr " + g3);
                    line("store i64 " + std::to_string(lcode2) + ", ptr " + g5);
                    return;
                }
            }
            // 值语义：落格即副本（字节串/元组深拷贝，其余直通）；旧路径无运行时不挂钩。
            // needCopy=false：值静态类型不可能为 bytes/tuple（deepcopy 恒直通），或值为 none 零值。
            // 自有字符串落格增引用、覆写递减旧值（归零释放）；新产临时值为移动不增。
            {
                const bool freshTmp = freshStr.count(val) != 0;
                const bool strRef = !noStrRef && (freshTmp || mayStr(valExpr));
                // 常量结构体文本（字面量/布尔/tagConst）字段 2 恒 0、恒非自有：增减皆跳过；
                // 带 free 的递减分支留在循环里会毒化全局格提升与常量折叠。覆写含自有串的格
                // 至多漏释放、绝不误释放（字面量覆写路径漏释放属安全侧）。
                const bool neverOwn = val.rfind("{ i64 ", 0) == 0;
                std::string v = val;
                bool copied = false;
                if (pf->hasExprLayer() && needCopy && val != "zeroinitializer") {
                    v = callRt("deepcopy", "%rp.Value " + val);
                    copied = true;
                }
                // 带自有存储的字符串值（字段 2==2）落有存储的普通格：字符写入目标自己的
                // 存储区（扩容感知），结果仍标记字段 2==2；其余值走既有增减引用路径。
                // 增引用（仅普通路径）先于减旧值，别名自赋值安全。
                Comp comp;
                const bool compTried = compOk && !noStrRef && !copied && mayStr(valExpr) && compOf(ptr, comp);
                if (compTried) {
                    const std::string tg = fresh(), f2 = fresh(), srcp = fresh(), len = fresh();
                    const std::string c5 = fresh(), c2 = fresh(), cor = fresh();
                    const std::string Lcp = freshLabel(), Lplain = freshLabel(), Ldone = freshLabel();
                    line(tg + " = extractvalue %rp.Value " + v + ", 0");
                    line(f2 + " = extractvalue %rp.Value " + v + ", 2");
                    line(srcp + " = extractvalue %rp.Value " + v + ", 4");
                    line(len + " = extractvalue %rp.Value " + v + ", 5");
                    line(c5 + " = icmp eq i64 " + tg + ", 5");
                    line(c2 + " = icmp eq i64 " + f2 + ", 2");
                    line(cor + " = and i1 " + c5 + ", " + c2);
                    brIf(cor, Lcp, Lplain);
                    block(Lplain);
                    if (strRef) {
                        if (!copied && !freshTmp && !neverOwn) emitStrIncref(val);
                        if (!neverOwn) emitStrDecrefSlot(ptr);
                    }
                    const std::string predPlain = curBlock;
                    br(Ldone);
                    block(Lcp);
                    if (!neverOwn) emitStrDecrefSlot(ptr);
                    const std::string buf = emitAcquireBuf(comp, len);
                    const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                    line(nz + " = icmp ne i64 " + len + ", 0");
                    brIf(nz, Lmv, LmvEnd);
                    block(Lmv);
                    line("call ptr @memmove(ptr " + buf + ", ptr " + srcp + ", i64 " + len + ")");
                    br(LmvEnd);
                    block(LmvEnd);
                    const std::string nv = emitStrBufValue(buf, len);
                    const std::string predCp = curBlock;
                    br(Ldone);
                    block(Ldone);
                    const std::string res = fresh();
                    line(res + " = phi %rp.Value [ " + nv + ", %" + predCp + " ], [ " + v + ", %" + predPlain + " ]");
                    v = res;
                } else if (strRef) {
                    if (!copied && !freshTmp && !neverOwn) emitStrIncref(val);
                    if (!neverOwn) emitStrDecrefSlot(ptr);
                }
                line("store %rp.Value " + v + ", ptr " + ptr);
            }
        }

        bool Emitter::typeNeedsCopy(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts)
                if (m == "bytes" || m == "tuple") return true;
            return false;
        }

        bool Emitter::writeInlineOnly(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            std::string lit;
            if (literalStringOf(idx, lit)) return lit.size() <= 32;
            const Expr& e = pf->exprs[(size_t)idx];
            if (isStrAdd(idx)) return writeInlineOnly(e.a) && writeInlineOnly(e.b);
            if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b))
                return writeInlineOnly(e.a) && writeInlineOnly(e.b);
            if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b))
                return writeInlineOnly(e.a);
            if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) return writeInlineOnly(e.a);
            return false;
        }

        void Emitter::writeStrInto(int idx, const std::string& buf, const std::string& off) {
            const Expr& e = pf->exprs[(size_t)idx];
            if (isStrAdd(idx) || (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b))) {
                writeStrInto(e.a, buf, off);
                const std::string la = lenOfCache[e.a];
                const std::string off2 = fresh();
                line(off2 + " = add i64 " + off + ", " + la);
                writeStrInto(e.b, buf, off2);
                return;
            }
            if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b)) {
                const std::string la = lenOfCache[e.a], cnt = repCntOf[idx];
                const std::string la0 = fresh();
                const std::string Lloop = freshLabel(), Lbody = freshLabel(), Lnext = freshLabel(), Ldone = freshLabel();
                line(la0 + " = icmp eq i64 " + la + ", 0");
                brIf(la0, Ldone, Lloop);
                const std::string entryPred = curBlock;
                block(Lloop);
                const size_t phiPos = ir.size();
                const std::string iPh = fresh();
                const std::string phiLine = iPh + " = phi i64 [ 0, %" + entryPred + " ], [ 0, %PHNEXT ]\n";
                ir += "  " + phiLine;
                const std::string i = iPh, i2 = fresh(), done = fresh();
                line(done + " = icmp eq i64 " + i + ", " + cnt);
                brIf(done, Ldone, Lbody);
                block(Lbody);
                const std::string rel = fresh(), dstOff = fresh();
                line(rel + " = mul i64 " + i + ", " + la);
                line(dstOff + " = add i64 " + off + ", " + rel);
                writeStrInto(e.a, buf, dstOff);
                br(Lnext);
                block(Lnext);
                line(i2 + " = add i64 " + i + ", 1");
                br(Lloop);
                const std::string realPhi = iPh + " = phi i64 [ 0, %" + entryPred + " ], [ " + i2 + ", %" + Lnext + " ]\n";
                // phi 前驱须为实际跳转块：第二前驱为 Lnext 块（其内 br 回循环）；先占位发射后回填
                ir.replace(phiPos + 2, phiLine.size(), realPhi);
                block(Ldone);
                return;
            }
            if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) {
                const std::string la = lenOfCache[e.a];
                const std::string is0 = fresh();
                const std::string Lspace = freshLabel(), Lgo = freshLabel(), Ljoin = freshLabel();
                line(is0 + " = icmp eq i64 " + la + ", 0");
                brIf(is0, Lspace, Lgo);
                block(Lspace);
                const std::string sp = fresh();
                line(sp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                line("store i8 32, ptr " + sp);
                br(Ljoin);
                block(Lgo);
                writeStrInto(e.a, buf, off);
                const std::string offLa = fresh();
                line(offLa + " = add i64 " + off + ", " + la);
                if (writeInlineOnly(e.a)) {
                    // 操作数写入全为常量字节存储：第二份同样直写（叶子 SSA 已缓存，不重复求值），
                    // 免运行时长 memmove 调用；字节序列与补拷第一份逐字一致。
                    writeStrInto(e.a, buf, offLa);
                } else {
                    const std::string dstp = fresh();
                    line(dstp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + offLa);
                    const std::string srcOff = fresh();
                    line(srcOff + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                    line("call ptr @memmove(ptr " + dstp + ", ptr " + srcOff + ", i64 " + la + ")");
                }
                br(Ljoin);
                block(Ljoin);
                return;
            }
            {   // 字面量源段：编译期已知字节直接整宽存入目标存储（<=32B），
                // 免 memcpy 调用与长度守卫；与逐字节拷贝等价（常量字节照抄）。
                std::string lit;
                if (literalStringOf(idx, lit) && lit.size() <= 32) {
                    const std::string base = fresh();
                    line(base + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                    size_t pos = 0;
                    while (pos < lit.size()) {
                        const size_t rem = lit.size() - pos;
                        const size_t chunk = rem >= 16 ? 16 : rem >= 8 ? 8 : rem >= 4 ? 4 : rem >= 2 ? 2 : 1;
                        std::string dp = base;
                        if (pos) {
                            dp = fresh();
                            line(dp + " = getelementptr inbounds i8, ptr " + base + ", i64 " + std::to_string(pos));
                        }
                        if (chunk == 1) {
                            line("store i8 " + std::to_string((unsigned char)lit[pos]) + ", ptr " + dp);
                        } else {
                            unsigned __int128 v = 0;
                            for (size_t i = 0; i < chunk; ++i)
                                v |= (unsigned __int128)(unsigned char)lit[pos + i] << (8 * i);
                            std::string vs;
                            unsigned __int128 t = v;
                            if (t == 0) vs = "0";
                            while (t) { vs.push_back(char('0' + (int)(t % 10))); t /= 10; }
                            std::reverse(vs.begin(), vs.end());
                            line("store i" + std::to_string(chunk * 8) + " " + vs + ", ptr " + dp + ", align 1");
                        }
                        pos += chunk;
                    }
                    return;
                }
            }
            const std::string v = leafValOf[idx];
            const std::string pa = fresh(), len = fresh();
            line(pa + " = extractvalue %rp.Value " + v + ", 4");
            const std::string dstp = fresh();
            line(dstp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
            const std::string nz = fresh();
            const std::string Lmv = freshLabel(), LmvEnd = freshLabel();
            line(nz + " = icmp ne i64 " + lenOfCache[idx] + ", 0");
            brIf(nz, Lmv, LmvEnd);
            block(Lmv);
            line("call ptr @memcpy(ptr " + dstp + ", ptr " + pa + ", i64 " + lenOfCache[idx] + ")");
            br(LmvEnd);
            block(LmvEnd);
        }

        bool Emitter::tryDestStringProd(int rhs, const std::string& dst, std::string& out) {
            if (rhs < 0 || rhs >= (int)pf->exprs.size()) return false;
            Comp comp;
            if (!compOf(dst, comp)) return false;
            if (!(isStrAdd(rhs) || isStrArrow(rhs))) return false;
            const Expr& e = pf->exprs[(size_t)rhs];
            if (isStrAdd(rhs)) {
                if (exprReadsPtr(e.a, dst) || exprReadsPtr(e.b, dst)) return false;
                std::string la, lb;
                if (literalStringOf(e.a, la) && literalStringOf(e.b, lb)) return false;
            } else {
                if (e.a < 0 || !isStringTypeSet(e.a)) return false;
                if (e.b >= 0 && !isStringTypeSet(e.b) && !isInt64TypeSet(e.b)) return false;
                const Expr& le = pf->exprs[(size_t)e.a];
                if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index) return false;
                if (exprReadsPtr(e.a, dst) || (e.b >= 0 && exprReadsPtr(e.b, dst))) return false;
                std::string lb;
                if (e.b >= 0 && isStringTypeSet(e.b) && literalStringOf(e.a, lb) && literalStringOf(e.b, lb)) return false;
                long long n = 0;
                if (e.b >= 0 && isInt64TypeSet(e.b) && literalStringOf(e.a, lb) && literalInt64Of(e.b, n)) return false;
                if (e.b < 0 && literalStringOf(e.a, lb)) return false;
            }
            leafValOf.clear(); lenOfCache.clear(); repCntOf.clear();
            const std::string tot = measureStrLen(rhs);
            emitStrDecrefSlot(dst);
            const std::string buf = emitAcquireBuf(comp, tot);
            const std::string isz = fresh();
            line(isz + " = icmp ne i64 " + tot + ", 0");
            const std::string Lwr = freshLabel(), Lend = freshLabel();
            brIf(isz, Lwr, Lend);
            block(Lwr);
            writeStrInto(rhs, buf, "0");
            br(Lend);
            block(Lend);
            for (const auto& kv : leafValOf)
                if (freshStr.count(kv.second)) emitStrDecrefVal(kv.second);
            out = emitStrBufValue(buf, tot);
            {   // tag5 值窄存储：只写 tag/字段2/ptr/len（字段1/3 不经 tag 分派不读），
                // 免每轮整格存储拆出的恒零字段写；语义与整格存零一致（同 int/float 窄存储口径）。
                const std::string g0 = fresh(), g2 = fresh(), g4 = fresh(), g5 = fresh();
                line(g0 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 0");
                line(g2 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 2");
                line(g4 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 4");
                line(g5 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 5");
                line("store i64 5, ptr " + g0);
                line("store i64 2, ptr " + g2);
                line("store ptr " + buf + ", ptr " + g4);
                line("store i64 " + tot + ", ptr " + g5);
            }
            return true;
        }

        // 定长内联格的拼接/重复直写：结果直接写进格内存储，不生成临时堆/arena 缓冲
        bool Emitter::tryDestStringInline(int rhs, const std::string& dst, const CellInfo& info) {
            if (rhs < 0 || rhs >= (int)pf->exprs.size()) return false;
            if (!(isStrAdd(rhs) || isStrArrow(rhs))) return false;
            const Expr& e = pf->exprs[(size_t)rhs];
            if (exprReadsPtr(e.a, dst) || (e.b >= 0 && exprReadsPtr(e.b, dst))) return false;
            const std::string nn = std::to_string(info.inlineLen);
            leafValOf.clear(); lenOfCache.clear(); repCntOf.clear();
            const std::string tot = measureStrLen(rhs);
            const std::string buf = fresh();
            line(buf + " = getelementptr inbounds [" + nn + " x i8], ptr " + dst + ", i64 0, i64 0");
            const std::string cLe = fresh(), cNz = fresh(), Lok = freshLabel(), Lwr = freshLabel(), Lzero = freshLabel(), Lend = freshLabel();
            line(cLe + " = icmp ule i64 " + tot + ", " + nn);
            line(cNz + " = icmp ne i64 " + tot + ", 0");
            brIf(cLe, Lok, Lend);
            block(Lok);
            brIf(cNz, Lwr, Lzero);
            block(Lwr);
            writeStrInto(rhs, buf, "0");
            br(Lzero);
            block(Lzero);
            { const std::string rem = fresh(), zp = fresh(), mc = fresh();
              line(rem + " = sub i64 " + nn + ", " + tot);
              line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + tot);
              line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
            br(Lend);
            block(Lend);
            for (const auto& kv : leafValOf)
                if (freshStr.count(kv.second)) emitStrDecrefVal(kv.second);
            cellProv[dst] = 2;
            setCellLen(dst, tot, rhs);
            return true;
        }

        void Emitter::storeToExpr(int idx, const std::string& val, int valExpr) {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                const std::string ptr = addrOfName(e);
                if (!ptr.empty()) storeTo(ptr, val, typeNeedsCopy(valExpr), valExpr);
                return;
            }
            if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                if (storeNativeIndexWrite(e, makeDynT(val), valExpr)) return;
                // 静态 bytes 写下标：已知是 bytes 时不在同一静态场景里留 7/6/5 三分派。
                // 字段 1 是偏移、字段 5 是总长；越界按 02 篇：可判定越界编译期已报错，判定不了是未定义行为，不补 0 扩展。
                if (isBytesTypeSet(e.a) && isInt64TypeSet(e.b)) {
                    const std::string bptr = addrOfName(pf->exprs[(size_t)e.a]);
                    if (!bptr.empty()) {
                        const std::string baseV = emitValue(e.a);
                        const std::string idxV = emitValue(e.b);
                        const std::string pa = fresh(), la = fresh(), off = fresh(), iraw = idxRaw(idxV);
                        line(pa + " = extractvalue %rp.Value " + baseV + ", 4");
                        line(la + " = extractvalue %rp.Value " + baseV + ", 5");
                        line(off + " = extractvalue %rp.Value " + baseV + ", 1");
                        const std::string Ldone = freshLabel(), Lin = freshLabel(), Lext = freshLabel();
                        const std::string negOff = fresh(), llen = fresh();
                        line(negOff + " = sub i64 0, " + off);
                        line(llen + " = sub i64 " + la + ", " + off);
                        const std::string cLo = fresh(), cHi = fresh(), cIn = fresh();
                        line(cLo + " = icmp sge i64 " + iraw + ", " + negOff);
                        line(cHi + " = icmp slt i64 " + iraw + ", " + llen);
                        line(cIn + " = and i1 " + cLo + ", " + cHi);
                        brIf(cIn, Lin, Lext);
                        block(Lin);
                        const std::string eff = fresh(), eb = fresh(), lo = fresh(), b8 = fresh();
                        line(eff + " = add i64 " + iraw + ", " + off);
                        line(eb + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + eff);
                        line(lo + " = extractvalue %rp.Value " + val + ", 1");
                        line(b8 + " = trunc i64 " + lo + " to i8");
                        line("store i8 " + b8 + ", ptr " + eb);
                        br(Ldone);
                        block(Lext);
                        const std::string negIdx = fresh(), useNeg = fresh(), candOff = fresh(), cOff = fresh(), newOff = fresh();
                        const std::string idx1 = fresh(), cLen = fresh(), newLen = fresh(), tot = fresh();
                        line(negIdx + " = sub i64 0, " + iraw);
                        line(useNeg + " = icmp slt i64 " + iraw + ", 0");
                        line(candOff + " = select i1 " + useNeg + ", i64 " + negIdx + ", i64 " + off);
                        line(cOff + " = icmp ugt i64 " + candOff + ", " + off);
                        line(newOff + " = select i1 " + cOff + ", i64 " + candOff + ", i64 " + off);
                        line(idx1 + " = add i64 " + iraw + ", 1");
                        line(cLen + " = icmp sgt i64 " + idx1 + ", " + llen);
                        line(newLen + " = select i1 " + cLen + ", i64 " + idx1 + ", i64 " + llen);
                        line(tot + " = add i64 " + newOff + ", " + newLen);
                        const std::string nb = fresh(), zsz = fresh();
                        line(nb + " = call ptr @malloc(i64 " + tot + ")");
                        line(zsz + " = icmp ne i64 " + tot + ", 0");
                        const std::string Lz1 = freshLabel(), Lz2 = freshLabel(), Lcp = freshLabel(), Lsk = freshLabel();
                        brIf(zsz, Lz1, Lz2);
                        block(Lz1);
                        line("call ptr @memset(ptr " + nb + ", i32 0, i64 " + tot + ")");
                        br(Lz2);
                        block(Lz2);
                        const std::string dstOff = fresh(), dst = fresh(), srcOk = fresh();
                        line(dstOff + " = sub i64 " + newOff + ", " + off);
                        line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + dstOff);
                        line(srcOk + " = icmp ne i64 " + la + ", 0");
                        brIf(srcOk, Lcp, Lsk);
                        block(Lcp);
                        line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + la + ")");
                        br(Lsk);
                        block(Lsk);
                        const std::string epos = fresh(), eptr = fresh(), elo = fresh(), eb8 = fresh();
                        line(epos + " = add i64 " + iraw + ", " + newOff);
                        line(eptr + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + epos);
                        line(elo + " = extractvalue %rp.Value " + val + ", 1");
                        line(eb8 + " = trunc i64 " + elo + " to i8");
                        line("store i8 " + eb8 + ", ptr " + eptr);
                        const std::string g0 = fresh(), g1 = fresh(), g4 = fresh(), g5 = fresh();
                        line(g0 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 0");
                        line(g1 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 1");
                        line(g4 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 4");
                        line(g5 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 5");
                        line("store i64 6, ptr " + g0);
                        line("store i64 " + newOff + ", ptr " + g1);
                        line("store ptr " + nb + ", ptr " + g4);
                        line("store i64 " + tot + ", ptr " + g5);
                        br(Ldone);
                        block(Ldone);
                        return;
                    }
                }
                const std::string baseV = emitValue(e.a);
                const std::string idxV = emitValue(e.b);
                const std::string ta = fresh();
                line(ta + " = extractvalue %rp.Value " + baseV + ", 0");
                const std::string pa = fresh();
                line(pa + " = extractvalue %rp.Value " + baseV + ", 4");
                const std::string la = fresh();
                line(la + " = extractvalue %rp.Value " + baseV + ", 5");
                const std::string iraw = idxRaw(idxV);
                const std::string Ldone = freshLabel(), Ltub = freshLabel(), Lchk = freshLabel();
                const std::string Lbyt = freshLabel(), Lin = freshLabel(), Lext = freshLabel();
                const std::string Lchk5 = freshLabel(), Lstr = freshLabel();
                const std::string eq7 = fresh();
                line(eq7 + " = icmp eq i64 " + ta + ", 7");
                brIf(eq7, Ltub, Lchk);
                block(Ltub);
                const std::string ep = fresh();
                line(ep + " = getelementptr inbounds %rp.Value, ptr " + pa + ", i64 " + iraw);
                const std::string dv = callRt("deepcopy", "%rp.Value " + val);
                line("store %rp.Value " + dv + ", ptr " + ep);
                br(Ldone);
                block(Lchk);
                const std::string eq6 = fresh();
                line(eq6 + " = icmp eq i64 " + ta + ", 6");
                brIf(eq6, Lbyt, Lchk5);
                block(Lchk5);
                const std::string eq5 = fresh();
                line(eq5 + " = icmp eq i64 " + ta + ", 5");
                brIf(eq5, Lstr, Ldone);
                block(Lstr);
                {
                    const std::string cLo5 = fresh();
                    line(cLo5 + " = icmp sge i64 " + iraw + ", 0");
                    const std::string cHi5 = fresh();
                    line(cHi5 + " = icmp slt i64 " + iraw + ", " + la);
                    const std::string cIn5 = fresh();
                    line(cIn5 + " = and i1 " + cLo5 + ", " + cHi5);
                    const std::string Lin5 = freshLabel();
                    brIf(cIn5, Lin5, Ldone);
                    block(Lin5);
                    const std::string eb5 = fresh();
                    line(eb5 + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                    const std::string lo5 = fresh();
                    line(lo5 + " = extractvalue %rp.Value " + val + ", 1");
                    const std::string b85 = fresh();
                    line(b85 + " = trunc i64 " + lo5 + " to i8");
                    line("store i8 " + b85 + ", ptr " + eb5);
                }
                br(Ldone);
                block(Lbyt);
                const std::string off = fresh();
                line(off + " = extractvalue %rp.Value " + baseV + ", 1");
                const std::string negOff = fresh();
                line(negOff + " = sub i64 0, " + off);
                const std::string llen = fresh();
                line(llen + " = sub i64 " + la + ", " + off);
                const std::string cLo = fresh();
                line(cLo + " = icmp sge i64 " + iraw + ", " + negOff);
                const std::string cHi = fresh();
                line(cHi + " = icmp slt i64 " + iraw + ", " + llen);
                const std::string cIn = fresh();
                line(cIn + " = and i1 " + cLo + ", " + cHi);
                brIf(cIn, Lin, Lext);
                block(Lin);
                const std::string eff = fresh();
                line(eff + " = add i64 " + iraw + ", " + off);
                const std::string eb = fresh();
                line(eb + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + eff);
                const std::string lo = fresh();
                line(lo + " = extractvalue %rp.Value " + val + ", 1");
                const std::string b8 = fresh();
                line(b8 + " = trunc i64 " + lo + " to i8");
                line("store i8 " + b8 + ", ptr " + eb);
                br(Ldone);
                block(Lext);
                // 范围外写：未定义行为，不处理（不扩展、不落字，免得写穿缓冲）——02 篇字节
                br(Ldone);
                block(Ldone);
            }
        }

        void Emitter::decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/) {
            if (t.isDyn()) {
                if (!freshStr.count(t.v)) return;
                const std::string k = dynField(t.v, 2);
                const std::string c1 = fresh();
                line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                brIf(c1, Ldo, Ldone);
                block(Ldo);
                nativeStrDecrefPtrVal(p);
                br(Ldone);
                block(Ldone);
                return;
            }
            // 原生新鲜值恒堆所有权（aux=1 或登记在册的 phi 结果 aux=-1）；空结果 ptr 为 null，
            // 以 ptr 非空为准（kind=0 空串禁止恒减）
            if (t.aux == 1 || (t.aux < 0 && freshTypedStr.count(t.v)))
                nativeStrDecrefPtrValChecked(p);
        }

        bool Emitter::storeNativeIndexWrite(const Expr& e, const TVal& val, int valExpr) {
            if (e.kind != ExprKind::Index || e.a < 0 || e.b < 0) return false;
            const Expr& base = pf->exprs[(size_t)e.a];
            if (base.kind != ExprKind::Name && base.kind != ExprKind::DotIndex) return false;
            const std::string ptr = addrOfName(base);
            if (ptr.empty()) return false;
            CellInfo info = infoForPtr(ptr);
            if (!info.native()) return false;
            TVal idxT = emitValueT(e.b);
            const std::string iraw = int64OfT(idxT, e.b);
            if (iraw.empty()) return false;
            const auto byteOf = [&](const TVal& v) -> std::string {
                if (valExpr >= 0 && isStringTypeSet(valExpr) && !isInt64TypeSet(valExpr)) {
                    // 字符串值写下标：取首字节（空串写 0）
                    std::string p, ln;
                    if (v.kind == CellKind::Str) {
                        p = extractField("%rp.Str", v.v, 0);
                        ln = v.lenVal;
                    } else {
                        p = dynField(v.v, 4);
                        ln = dynField(v.v, 5);
                    }
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 0");
                    const std::string b0 = fresh();
                    line(b0 + " = load i8, ptr " + eb);
                    if (ln.empty()) return b0;
                    const std::string isz = fresh();
                    line(isz + " = icmp eq i64 " + ln + ", 0");
                    const std::string bz = fresh();
                    line(bz + " = select i1 " + isz + ", i8 0, i8 " + b0);
                    return bz;
                }
                std::string x = int64OfT(v, valExpr);
                if (x.empty()) x = dynField(packToDyn(v, false), 1);
                const std::string b8 = fresh();
                line(b8 + " = trunc i64 " + x + " to i8");
                return b8;
            };
            if (info.kind == CellKind::Bytes) {
                if (info.inlineLen >= 0) {
                    // 定长内联格直写（02 篇）：可判定越界已由检查器在编译期报错，判定不了时实际越界是未定义行为——
                    // 不生成界限检查、不写时拷贝、不补 0 扩展，字节直接落进格内 [L x i8] 存储
                    const std::string nn = std::to_string(info.inlineLen);
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 " + iraw);
                    line("store i8 " + byteOf(val) + ", ptr " + eb);
                    return true;
                }
                // 堆描述符形（unsafe *b 与未内联格）：借用（own!=1）时写时拷贝一份后直写堆缓冲，界内下标不查界限；
                // 越界是未定义行为，不再生成补 0 扩展分支（02 篇）
                TVal bt = loadTyped(ptr, infoForType("bytes"));
                const std::string p = extractField("%rp.Bytes", bt.v, 0);
                const std::string off = extractField("%rp.Bytes", bt.v, 1);
                const std::string own = extractField("%rp.Bytes", bt.v, 3);
                const std::string cOwn = fresh(), Lown = freshLabel(), Lcow = freshLabel(), Lwrite = freshLabel(), Ljoin = freshLabel();
                line(cOwn + " = icmp eq i64 " + own + ", 1");
                brIf(cOwn, Lown, Lcow);
                block(Lown);
                const std::string predOwn = curBlock;
                br(Lwrite);
                block(Lcow);
                TVal copied = copyBytesNative(bt);
                line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                const std::string p2 = extractField("%rp.Bytes", copied.v, 0);
                const std::string off2 = extractField("%rp.Bytes", copied.v, 1);
                const std::string predCow = curBlock;
                br(Lwrite);
                block(Lwrite);
                const std::string useP = fresh(), useOff = fresh();
                line(useP + " = phi ptr [ " + p + ", %" + predOwn + " ], [ " + p2 + ", %" + predCow + " ]");
                line(useOff + " = phi i64 [ " + off + ", %" + predOwn + " ], [ " + off2 + ", %" + predCow + " ]");
                const std::string eff = fresh(), eb = fresh();
                line(eff + " = add i64 " + iraw + ", " + useOff);
                line(eb + " = getelementptr inbounds i8, ptr " + useP + ", i64 " + eff);
                line("store i8 " + byteOf(val) + ", ptr " + eb);
                br(Ljoin);
                block(Ljoin);
                return true;
            }
            if (info.kind == CellKind::Str) {
                if (info.inlineLen >= 0) {
                    // 内联格（含池格）直写：可判定越界由检查器报错，判定不了是未定义行为（同 bytes 内联口径）
                    const std::string nn = std::to_string(info.inlineLen);
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 " + iraw);
                    line("store i8 " + byteOf(val) + ", ptr " + eb);
                    return true;
                }
                TVal bt = loadTyped(ptr, infoForType("string"));
                std::string p, len, k2;
                if (!strFieldsOf(bt, e.a, p, len, k2)) return false;
                if (len.empty()) return false;
                const std::string cLo = fresh(), cHi = fresh(), cIn = fresh();
                line(cLo + " = icmp sge i64 " + iraw + ", 0");
                line(cHi + " = icmp slt i64 " + iraw + ", " + len);
                line(cIn + " = and i1 " + cLo + ", " + cHi);
                const std::string Lin = freshLabel(), Ljoin = freshLabel();
                brIf(cIn, Lin, Ljoin);
                block(Lin);
                if (info.inlineLen >= 0 || provOf(ptr) == 2) {  // 内联格/池格原地写字节，不回填描述符
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 " + iraw);
                    line("store i8 " + byteOf(val) + ", ptr " + eb);
                    br(Ljoin);
                } else {
                    bt.lenVal = len;
                    TVal copied = heapCopyStringNative(bt);
                    nativeStrDecrefOld(ptr);
                    line("store %rp.Str " + copied.v + ", ptr " + ptr);
                    cellProv[ptr] = 1;
                    setCellLen(ptr, len, e.a);

                    const std::string p2 = extractField("%rp.Str", copied.v, 0);
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds i8, ptr " + p2 + ", i64 " + iraw);
                    line("store i8 " + byteOf(val) + ", ptr " + eb);
                    br(Ljoin);
                }
                block(Ljoin);
                return true;
            }
            if (info.kind == CellKind::Tuple) {
                long long k = 0;
                const int n = (int)info.shape.elemTypes.size();
                std::string elemPtr;
                if (constIntOf(e.b, k)) {
                    const long long adj = k < 0 ? k + n : k;
                    if (adj < 0 || adj >= n) return false;
                    elemPtr = fresh();
                    line(elemPtr + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(adj));
                    storeTyped(elemPtr, val, infoForType(info.shape.elemTypes[(size_t)adj]), valExpr);
                    return true;
                }
                const std::string adj = fresh(), neg = fresh();
                line(neg + " = icmp slt i64 " + iraw + ", 0");
                const std::string nn = fresh();
                line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                elemPtr = "";
                for (int i = 0; i < n; ++i) {
                    const std::string ep = fresh();
                    line(ep + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(i));
                    if (elemPtr.empty()) { elemPtr = ep; continue; }
                    const std::string c = fresh(), sel = fresh();
                    line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                    line(sel + " = select i1 " + c + ", ptr " + ep + ", ptr " + elemPtr);
                    elemPtr = sel;
                }
                if (elemPtr.empty()) return false;
                // 动态下标写异型元组：按元素实际类型分派不可行，退回旧路径（已发射下标表达式，改走旧写路径会重复副作用，故此处按首元素类型存）
                storeTyped(elemPtr, val, infoForType(info.shape.elemTypes[0]), valExpr);
                return true;
            }
            return false;
        }

        void Emitter::detachFreshForCellLoad(const std::string& v) {
            // 影子拷入原生格：源值仅被读引用，摘除新鲜登记免后续误判为可移动/可释放临时值
            freshStr.erase(v); freshTypedStr.erase(v); freshTypedBytes.erase(v);
        }

    }  // namespace detail
}  // namespace rp::cli
