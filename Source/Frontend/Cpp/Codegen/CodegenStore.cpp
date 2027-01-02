#include "CodegenEmitter.h"
#include "LiteralSource.h"

// Emitter 方法定义：格子读写与字符串/字节所有权（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void Emitter::nativeStrIncrefPtr(const std::string& p) {
            const std::string hp = fresh(), cnt = fresh(), nn = fresh();
            line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = add nsw i64 " + cnt + ", 1");
            line("store i64 " + nn + ", ptr " + hp);
        }

        void Emitter::nativeStrDecrefPtrVal(const std::string& p) {
            const std::string hp = fresh(), cnt = fresh(), nn = fresh(), is0 = fresh();
            const std::string Lfree = freshLabel(), Ldone = freshLabel();
            line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            line(cnt + " = load i64, ptr " + hp);
            line(nn + " = sub nsw i64 " + cnt + ", 1");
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
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            heapGone("heapadd:copyBytesNative");
        }

        Emitter::TVal Emitter::heapCopyStringNative(const TVal& t) {
            const std::string p = extractField("%rp.Str", t.v, 0);
            const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            heapGone("heapadd:heapCopyString");
        }

        Emitter::TVal Emitter::escapeCopyNative(TVal t) {
            if (t.isDyn()) return t;
            if (t.kind == CellKind::Str) {
                // 所有权类静态已知（格事实/构造点登记）：堆所有权增引用直存，静态字面量借用直存，
                // 其余（自有存储 2 / 参数借入 3 / 未知 -1）一律转堆副本（须 lenVal 可得： 非 * 开头变量永远不能持有堆存储。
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
            if (info.kind == CellKind::Tagged) {
                // 来源 tag 读：载入 1B 下标，逐来源 select 池格指针+内容长（不拷贝、不扫描）。
                const std::string tagb = fresh();
                line(tagb + " = load i8, ptr " + ptr);
                const std::string tag = fresh();
                line(tag + " = zext i8 " + tagb + " to i64");
                std::string selPtr, selLen;
                for (size_t i = 0; i < info.tagAlts.size(); ++i) {
                    const std::string& alt = info.tagAlts[i];
                    const std::string sym = litSymFor(fileId, 't', 0, alt, false);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(alt.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    if (i == 0) {
                        selPtr = gp;
                        selLen = std::to_string(alt.size());
                    } else {
                        const std::string c = fresh(), sp2 = fresh(), sl2 = fresh();
                        line(c + " = icmp eq i64 " + tag + ", " + std::to_string(i));
                        line(sp2 + " = select i1 " + c + ", ptr " + gp + ", ptr " + selPtr);
                        line(sl2 + " = select i1 " + c + ", i64 " + std::to_string(alt.size()) + ", i64 " + selLen);
                        selPtr = sp2;
                        selLen = sl2;
                    }
                }
                if (selPtr.empty()) return makeStrFromParts("null", "0", 0);
                return makeStrFromParts(selPtr, selLen, 0);
            }
            if (!((info.kind == CellKind::Str || info.kind == CellKind::Bytes) && info.inlineLen >= 0) && info.kind != CellKind::UnionCompact)
                line(t + " = load " + ty + ", ptr " + ptr);
            if (info.kind == CellKind::Str && info.inlineLen >= 0) {
                const std::string nn = std::to_string(info.inlineLen + (info.inlineTerm ? 1 : 0));
                if (info.inlineTerm) termGone("termadd:store-loadTyped-gep");  // GEP 按分配宽（含 \0 槽）；扫描界仍用 inlineLen
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal r; r.kind = CellKind::Str; r.typeName = "string"; r.ty = "%rp.Str";
                r.v = ins; r.aux = 2;
                const auto lit2 = cellLen.find(ptr);
                // 字面量池格（@rpS$）不可写：内容长度即池宽（inlineLen 已扣   槽），直接常量登记，不扫描
                r.lenVal = lit2 != cellLen.end() ? std::to_string(lit2->second)
                    : (ptr.rfind("@rpS$", 0) == 0 ? std::to_string(info.inlineLen) : lenUndecidable());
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
                // 紧凑并集格读：tag 尾随于 payload 之后，按成员码拼 通用值盒（存储只有 payload+1B）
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
                    const auto lit3s = cellStrLen.find(ptr);
                    const std::string slen = lit3 != cellLen.end() ? std::to_string(lit3->second)
                        : (lit3s != cellStrLen.end() ? std::to_string(lit3s->second) : lenUndecidable());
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
                    dynGone<void>("dyn-line-emit");
                    v = ins;
                }
                if (hasInt) intPairOf[v] = {f1, f2};
                return dynGone<TVal>("makeDynT");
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
            const std::string nn = std::to_string(info.inlineLen + (info.inlineTerm ? 1 : 0));
            if (info.kind == CellKind::Str) litSourceState.byPtr.erase(ptr);  // 本次直写先失效旧来源，下方按文本重新登记
            if (info.inlineTerm) termGone("termadd:store-storeInlineText");  // 补零覆盖 \0 槽
            // 资格格惰性直写：内容只经比较/len/拷贝读点观察（LiteralSource 文件级扫描判定），写点不物化到缓冲，
            // 读点描述符直取池指针；缓冲在条目存续期可陈旧，失效点由资格规则逐项排除。其余格现状全物化不变。
            const bool lazySkip = info.kind == CellKind::Str && !text.empty() && litEligible(ptr) && !litNoLazy.count(ptr);
            std::string poolGp;
            if (lazySkip) {
                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
                poolGp = fresh();
                line(poolGp + " = getelementptr inbounds i8, ptr @" + sym + ", i64 0");
                LiteralSourceState::Entry en;
                en.ptr = poolGp;
                en.len = (long long)text.size();
                en.syms.insert(sym);
                litSourceState.byPtr.emplace(ptr, en);
            }
            // 已知文本写入内联格：字面量去重存一份全局，memcpy 实际内容、其余补零到格宽
            if (!lazySkip) {
                if (text.empty()) {
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                } else {
                    const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr @" + sym + ", i64 " +
                         std::to_string(text.size()) + ")");
                    if (info.kind == CellKind::Str) {
                        // 字面量来源登记：池首指针即本格内容来源，后续比较读点直读池（LiteralSource）
                        const std::string pp = fresh();
                        line(pp + " = getelementptr inbounds i8, ptr @" + sym + ", i64 0");
                        LiteralSourceState::Entry en;
                        en.ptr = pp;
                        en.len = (long long)text.size();
                        en.syms.insert(sym);
                        litSourceState.byPtr.emplace(ptr, en);
                    }
                    if ((long long)text.size() < info.inlineLen) {
                        const std::string gp0 = fresh();
                        line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " +
                             std::to_string(text.size()));
                        const std::string ms = fresh();
                        line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " +
                             std::to_string(info.inlineLen - (long long)text.size()) + ")");
                    }
                }
            }
            cellProv[ptr] = 2;
            setCellLen(ptr, std::to_string(text.size()), -1);
            const std::string ins = fresh();
            if (lazySkip) {
                // 返回值描述符直指池（即时值与格逻辑内容同源）
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + poolGp + ", 0");
            } else {
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
            }
            TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
            rv.v = ins; rv.aux = 2; rv.lenVal = std::to_string(text.size());
            return rv;
        }

        Emitter::TVal Emitter::storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow) {
            const std::string ty = tyForInfo(target);
            if (target.kind != CellKind::Str) LiteralSourceEmitter(*this).erasePtr(ptr);  // 来源跟踪只属 string 格
            if (target.kind == CellKind::Dyn) {
                if (val.isDyn()) {
                    storeTo(ptr, val.v, typeNeedsCopy(valExpr), valExpr);
                    return val;
                }
                TVal sv = val;
                const bool freshB = freshTypedBytes.count(val.v) != 0;
                if ((val.kind == CellKind::Bytes || val.kind == CellKind::Tuple) && !borrow && !freshB)
                    sv = escapeCopyNative(val);
                const std::string dv = dynGone<std::string>("packToDyn");
                storeTo(ptr, dv, false, valExpr);
                return dynGone<TVal>("makeDynT");
            }
            if (target.kind == CellKind::UnionCompact) return storeUnionCompact(ptr, val, target, valExpr, borrow);
            if (target.kind == CellKind::Tagged) return storeTagged(ptr, val, target, valExpr);
            TVal sv = convertNativeToInfo(val, target);
            if (target.kind == CellKind::Bytes && target.inlineLen >= 0) return storeBytesInline(ptr, sv, val, target, valExpr);
            if (target.kind == CellKind::Str) {
                LiteralSourceEmitter(*this).noteStoreTypedStr(ptr, val, valExpr);  // 字面量来源登记（写入前，三片/物化写另有清除点）
                return storeStrTyped(ptr, sv, val, target, valExpr);
            }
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
            // 紧凑并集格写：payload 按成员形态写、尾随 tag 写成员码；字符串内容零填充至 payload（读端长度只取编译期 cellLen/cellStrLen 事实，禁扫描定长）
            const long long payload = target.inlineLen;
            const std::string payS = std::to_string(payload);
            if (val.kind == CellKind::None && inTopInit && unionFreshZero.count(ptr)) {
                cellLen.erase(ptr);
                return val;  // 格仍零初始化（tag 0 = none）且顶层初始化期从未被写：none 写零指令（空命令）
            }
            unionFreshZero.erase(ptr);  // 任何真实写入后该格不再新鲜
            const std::string tagp = fresh();
            line(tagp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + payS);
            cellLen.erase(ptr);
            if (val.isDyn()) {
                const std::string kd = dynGone<std::string>("dynField");
                const std::string isS = fresh();
                line(isS + " = icmp eq i64 " + kd + ", 5");
                const std::string tag8 = fresh();
                line(tag8 + " = trunc i64 " + kd + " to i8");
                const std::string Lstr = freshLabel(), Lnum = freshLabel(), Ljoin = freshLabel();
                brIf(isS, Lstr, Lnum);
                block(Lstr);
                { const std::string sp = dynGone<std::string>("dynField");
                  const std::string ln0 = dynGone<std::string>("dynField");
                  const std::string over = fresh();
                  line(over + " = icmp ugt i64 " + ln0 + ", " + payS);
                  const std::string ln = fresh();
                  line(ln + " = select i1 " + over + ", i64 " + payS + ", i64 " + ln0);
                  const std::string dc = fresh();
                  line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + ln + ")");
                  const std::string rem = fresh();
                  line(rem + " = sub nsw i64 " + payS + ", " + ln);
                  const std::string zp = fresh();
                  line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + ln);
                  const std::string mc = fresh();
                  line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
                line("store i8 " + tag8 + ", ptr " + tagp);
                br(Ljoin);
                block(Lnum);
                { const std::string f1 = dynGone<std::string>("dynField");
                  const std::string f3d = dynGone<std::string>("dynField");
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
                cellStrLen.erase(ptr);  // dyn value: string-member length fact invalid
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
                    setCellStrLen(ptr, alen, -1);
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
                    const std::string alenFact = alen;  // compile-time length text before SSA clamp overwrites alen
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
                        setCellStrLen(ptr, alen, valExpr);
                    } else {
                        const std::string rem = fresh();
                        line(rem + " = sub nsw i64 " + payS + ", " + alen);
                        const std::string zp = fresh();
                        line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                        const std::string mc = fresh();
                        line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")");
                        if (parseConstLen(alenFact, cl)) { setCellLen(ptr, alenFact, valExpr); setCellStrLen(ptr, alenFact, valExpr); }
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
            return storeTyped(ptr, dynGone<TVal>("makeDynT"), target, valExpr, borrow);
        }

        // Tagged 格写：只存 1B 来源下标。值文本编译期已知时直写常量下标；
        // 运行期值按池格指针比对回推下标（再传链上 loadTyped 的 select 结果恒指池格）。
        Emitter::TVal Emitter::storeTagged(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr) {
            cellLen.erase(ptr);
            std::string text;
            if (valExpr >= 0 && constStringOfExpr(valExpr, text)) {
                for (size_t i = 0; i < target.tagAlts.size(); ++i) {
                    if (target.tagAlts[i] == text) {
                        line("store i8 " + std::to_string(i) + ", ptr " + ptr);
                        cellProv[ptr] = 0;
                        const std::string sym = litSymFor(fileId, 't', 0, text, false);
                        const std::string gp = fresh();
                        line(gp + " = getelementptr inbounds [" + std::to_string(text.size()) +
                             " x i8], ptr @" + sym + ", i64 0, i64 0");
                        return makeStrFromParts(gp, std::to_string(text.size()), 0);
                    }
                }
            }
            if (val.kind == CellKind::Str) {
                const std::string sp = extractField("%rp.Str", val.v, 0);
                std::string tag = "0";
                for (size_t i = 1; i < target.tagAlts.size(); ++i) {
                    const std::string sym = litSymFor(fileId, 't', 0, target.tagAlts[i], false);
                    const std::string gp = fresh(), eq = fresh(), tg = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(target.tagAlts[i].size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    line(eq + " = icmp eq ptr " + sp + ", " + gp);
                    line(tg + " = select i1 " + eq + ", i8 " + std::to_string(i) + ", i8 " + tag);
                    tag = tg;
                }
                line("store i8 " + tag + ", ptr " + ptr);
                cellProv[ptr] = 0;
                return val;
            }
            if (val.isDyn()) {
                const std::string sp = dynGone<std::string>("dynField");
                const std::string ln = dynGone<std::string>("dynField");
                std::string tag = "0";
                for (size_t i = 1; i < target.tagAlts.size(); ++i) {
                    const std::string sym = litSymFor(fileId, 't', 0, target.tagAlts[i], false);
                    const std::string gp = fresh(), eq = fresh(), tg = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(target.tagAlts[i].size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    line(eq + " = icmp eq ptr " + sp + ", " + gp);
                    line(tg + " = select i1 " + eq + ", i8 " + std::to_string(i) + ", i8 " + tag);
                    tag = tg;
                }
                line("store i8 " + tag + ", ptr " + ptr);
                cellProv[ptr] = 0;
                return makeStrFromParts(sp, ln, 0);
            }
            // none 等兜底：tag 0（首来源），与前端“全部赋值已知字面量”事实不冲突的退化写零路径。
            line("store i8 0, ptr " + ptr);
            cellProv[ptr] = 0;
            return makeStrFromParts("null", "0", 0);
        }

        // 字符串格写（storeTyped 的 Str 分支；sv 为已转目标形态的值）
        Emitter::TVal Emitter::storeStrTyped(const std::string& ptr, TVal sv, const TVal& val, const CellInfo& target, int valExpr) {
            if (target.inlineLen >= 0) {
                // 内容恒定已知格：按字节数直接写内容（分类器保证每次写入都是同长已知内容；
                // 求值失败兜底按已知长度 memcpy，语义不变）
                const std::string nn = std::to_string(target.inlineLen);
                const std::string nnA = std::to_string(target.inlineLen + (target.inlineTerm ? 1 : 0));
                if (target.inlineTerm) termGone("termadd:store-storeStrTyped-width");  // 分配宽（含 \0 槽）；拷贝钳界仍用 nn
                if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nnA + ")");
                    cellProv[ptr] = 2;
                    setCellLen(ptr, "0", -1);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + nnA + " x i8], ptr " + ptr + ", i64 0, i64 0");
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
                      line(rem + " = sub nsw i64 " + nnA + ", " + lenC);  // 补零至分配宽，终止符槽归零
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
                line(gp + " = getelementptr inbounds [" + nnA + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                rv.v = ins; rv.aux = 2; rv.lenVal = alen;
                return rv;
            }
            // 长度走编译期（sv.lenVal；空时用表达式注解补齐），所有权走格事实 cellProv：
            // aux=2 自有存储拷贝（无 companion 时转堆副本兜底）、aux=1/0 直接存（堆增引用、 非 * 开头变量永远不能持有堆存储。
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
                // 自有存储源按堆副本落格（伴随缓冲已删） 非 * 开头变量永远不能持有堆存储。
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
            if (sv.aux == 0 && target.nulTerm) termGone("termadd:store-nulTerm-heapcopy");
            if ((sv.aux == -1 && !sv.isDyn()) || (sv.aux == 0 && target.nulTerm)) {
                // 借入源：目标有 companion 时拷入自有存储，否则按堆副本存（逃逸）； 非 * 开头变量永远不能持有堆存储。
                // 目标需要末尾 \0 时字面量借入无尾随空间（只读字面量区会越界），同样走拷贝
                TVal copiedB = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                line("store %rp.Str " + copiedB.v + ", ptr " + ptr);
                cellProv[ptr] = 1;
                setCellLen(ptr, len, valExpr);
                return copiedB;
            }
            // Dyn 运行期 kind 分派（字段2：1 堆引用 / 2 自有存储 / 其它）：2 转堆副本，1 增引用直存，其余直存 非 * 开头变量永远不能持有堆存储。
            const std::string k = dynGone<std::string>("dynField");
            std::string res;
            int resAux = 1;
            {
                const std::string c2 = fresh();
                line(c2 + " = icmp eq i64 " + k + ", 2");
                const std::string Lcp = freshLabel(), Lplain = freshLabel(), Ldone = freshLabel();
                brIf(c2, Lcp, Lplain);
                block(Lcp);
                TVal copiedK2 = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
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
                line(res + " = phi %rp.Str [ " + copiedK2.v + ", %" + predCp + " ], [ " + sv.v + ", %" + predPlain + " ]");
            }
            line("store %rp.Str " + res + ", ptr " + ptr);
            cellProv.erase(ptr);
            setCellLen(ptr, len, valExpr);
            TVal rv = makeNativeT(target, res, resAux);
            rv.lenVal = len;
            return rv;
        }

    }  // namespace detail
}  // namespace rp::cli
