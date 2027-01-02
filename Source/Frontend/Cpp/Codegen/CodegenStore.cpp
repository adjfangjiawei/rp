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


    }  // namespace detail
}  // namespace rp::cli
