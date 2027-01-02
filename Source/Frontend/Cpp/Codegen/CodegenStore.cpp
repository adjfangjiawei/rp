#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "LiteralSource.h"

// Emitter 方法定义：格子读写与字符串/字节所有权（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void StoreEmitter::nativeStrIncrefPtr(const std::string& p) {
            const std::string hp = em_.fresh(), cnt = em_.fresh(), nn = em_.fresh();
            em_.line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            em_.line(cnt + " = load i64, ptr " + hp);
            em_.line(nn + " = add nsw i64 " + cnt + ", 1");
            em_.line("store i64 " + nn + ", ptr " + hp);
        }

        void StoreEmitter::nativeStrDecrefPtrVal(const std::string& p) {
            const std::string hp = em_.fresh(), cnt = em_.fresh(), nn = em_.fresh(), is0 = em_.fresh();
            const std::string Lfree = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
            em_.line(cnt + " = load i64, ptr " + hp);
            em_.line(nn + " = sub nsw i64 " + cnt + ", 1");
            em_.line("store i64 " + nn + ", ptr " + hp);
            em_.line(is0 + " = icmp eq i64 " + nn + ", 0");
            em_.brIf(is0, Lfree, Ldone);
            em_.block(Lfree);
            em_.line("call void @free(ptr " + hp + ")");
            em_.br(Ldone);
            em_.block(Ldone);
        }

        void StoreEmitter::nativeStrIncrefPtrChecked(const std::string& p) {
            const std::string nz = em_.fresh();
            em_.line(nz + " = icmp ne ptr " + p + ", null");
            const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.brIf(nz, Ldo, Ldone);
            em_.block(Ldo);
            nativeStrIncrefPtr(p);
            em_.br(Ldone);
            em_.block(Ldone);
        }

        void StoreEmitter::nativeStrDecrefPtrValChecked(const std::string& p) {
            const std::string nz = em_.fresh();
            em_.line(nz + " = icmp ne ptr " + p + ", null");
            const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.brIf(nz, Ldo, Ldone);
            em_.block(Ldo);
            nativeStrDecrefPtrVal(p);
            em_.br(Ldone);
            em_.block(Ldone);
        }

        void StoreEmitter::nativeStrDecrefOld(const std::string& ptr) {
            if (em_.provOf(ptr) != 1) return;
            const TVal old = loadTyped(ptr, em_.infoForType("string"));
            const std::string p = ValueEmitter(em_).extractField("%rp.Str", old.v, 0);
            nativeStrDecrefPtrValChecked(p);
        }

        void StoreEmitter::freeOldBytes(const std::string& ptr) {
            const TVal old = loadTyped(ptr, em_.infoForType("bytes"));
            const std::string own = ValueEmitter(em_).extractField("%rp.Bytes", old.v, 3);
            const std::string c1 = em_.fresh();
            em_.line(c1 + " = icmp eq i64 " + own + ", 1");
            const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.brIf(c1, Ldo, Ldone);
            em_.block(Ldo);
            const std::string p = ValueEmitter(em_).extractField("%rp.Bytes", old.v, 0);
            em_.line("call void @free(ptr " + p + ")");
            em_.br(Ldone);
            em_.block(Ldone);
        }

        TVal StoreEmitter::copyBytesNative(const TVal& t) {
            const std::string p = ValueEmitter(em_).extractField("%rp.Bytes", t.v, 0);
            const std::string off = ValueEmitter(em_).extractField("%rp.Bytes", t.v, 1);
            const std::string len = ValueEmitter(em_).extractField("%rp.Bytes", t.v, 2);
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            em_.heapGone("heapadd:copyBytesNative");
        }

        TVal StoreEmitter::heapCopyStringNative(const TVal& t) {
            const std::string p = ValueEmitter(em_).extractField("%rp.Str", t.v, 0);
            const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            em_.heapGone("heapadd:heapCopyString");
        }

        TVal StoreEmitter::escapeCopyNative(TVal t) {
            if (t.isDyn()) return t;
            if (t.kind == CellKind::Str) {
                // 所有权类静态已知（格事实/构造点登记）：堆所有权增引用直存，静态字面量借用直存，
                // 其余（自有存储 2 / 参数借入 3 / 未知 -1）一律转堆副本（须 lenVal 可得： 非 * 开头变量永远不能持有堆存储。
                // 注解/格事实/Dyn 字段5 由调用方填充）。
                if (t.aux == 1) {
                    if (!em_.freshTypedStr.count(t.v)) nativeStrIncrefPtrChecked(ValueEmitter(em_).extractField("%rp.Str", t.v, 0));
                    return t;
                }
                if (t.aux == 0) return t;
                return heapCopyStringNative(t);
            }
            if (t.kind == CellKind::Bytes) {
                if (em_.freshTypedBytes.count(t.v)) return t;
                return copyBytesNative(t);
            }
            if (t.kind == CellKind::Tuple) {
                std::vector<TVal> elems;
                for (size_t i = 0; i < t.shape.elemTypes.size(); ++i)
                    elems.push_back(escapeCopyNative(ValueEmitter(em_).tupleElemTVal(t, t.shape, i)));
                return ValueEmitter(em_).buildTupleT(elems, t.shape);
            }
            return t;
        }

        TVal StoreEmitter::loadTyped(const std::string& ptr, const CellInfo& info) {
            const std::string ty = KindsEmitter(em_).tyForInfo(info);
            const std::string t = em_.fresh();
            if (info.kind == CellKind::Tagged) {
                // 来源 tag 读：载入 1B 下标，逐来源 select 池格指针+内容长（不拷贝、不扫描）。
                const std::string tagb = em_.fresh();
                em_.line(tagb + " = load i8, ptr " + ptr);
                const std::string tag = em_.fresh();
                em_.line(tag + " = zext i8 " + tagb + " to i64");
                std::string selPtr, selLen;
                for (size_t i = 0; i < info.tagAlts.size(); ++i) {
                    const std::string& alt = info.tagAlts[i];
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, alt, false);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(alt.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    if (i == 0) {
                        selPtr = gp;
                        selLen = std::to_string(alt.size());
                    } else {
                        const std::string c = em_.fresh(), sp2 = em_.fresh(), sl2 = em_.fresh();
                        em_.line(c + " = icmp eq i64 " + tag + ", " + std::to_string(i));
                        em_.line(sp2 + " = select i1 " + c + ", ptr " + gp + ", ptr " + selPtr);
                        em_.line(sl2 + " = select i1 " + c + ", i64 " + std::to_string(alt.size()) + ", i64 " + selLen);
                        selPtr = sp2;
                        selLen = sl2;
                    }
                }
                if (selPtr.empty()) return ValueEmitter(em_).makeStrFromParts("null", "0", 0);
                return ValueEmitter(em_).makeStrFromParts(selPtr, selLen, 0);
            }
            if (!((info.kind == CellKind::Str || info.kind == CellKind::Bytes) && info.inlineLen >= 0) && info.kind != CellKind::UnionCompact)
                em_.line(t + " = load " + ty + ", ptr " + ptr);
            if (info.kind == CellKind::Str && info.inlineLen >= 0) {
                const std::string nn = std::to_string(info.inlineLen + (info.inlineTerm ? 1 : 0));
                if (info.inlineTerm) em_.termGone("termadd:store-loadTyped-gep");  // GEP 按分配宽（含 \0 槽）；扫描界仍用 inlineLen
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = em_.fresh();
                em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal r; r.kind = CellKind::Str; r.typeName = "string"; r.ty = "%rp.Str";
                r.v = ins; r.aux = 2;
                const auto lit2 = em_.cellLen.find(ptr);
                // 字面量池格（@rpS$）不可写：内容长度即池宽（inlineLen 已扣   槽），直接常量登记，不扫描
                r.lenVal = lit2 != em_.cellLen.end() ? std::to_string(lit2->second)
                    : (ptr.rfind("@rpS$", 0) == 0 ? std::to_string(info.inlineLen) : em_.lenUndecidable());
                return r;
            }
            if (info.kind == CellKind::Bytes && info.inlineLen >= 0) {
                // 内联 bytes 格读：格内只有内容字节，格宽为全部赋值最大长度，逻辑长度取读点 cellLen 事实（短写后即短长）；
                // 组成临时描述符（ptr=格地址、off=0、len=当前逻辑长度、own=0 借用）供读端按字段取数，格本身不含任何元数据
                const std::string nn = std::to_string(info.inlineLen);
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = em_.fresh();
                em_.line(ins + " = insertvalue %rp.Bytes zeroinitializer, ptr " + gp + ", 0");
                const auto lit2 = em_.cellLen.find(ptr);
                const std::string lenText = lit2 != em_.cellLen.end() ? std::to_string(lit2->second) : std::to_string(info.inlineLen);
                const std::string ins2 = em_.fresh();
                em_.line(ins2 + " = insertvalue %rp.Bytes " + ins + ", i64 " + lenText + ", 2");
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
                const std::string tgp = em_.fresh();
                em_.line(tgp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + std::to_string(payload));
                const std::string tagb = em_.fresh();
                em_.line(tagb + " = load i8, ptr " + tgp);
                const std::string tag = em_.fresh();
                em_.line(tag + " = zext i8 " + tagb + " to i64");
                const std::string pay = em_.fresh();
                em_.line(pay + " = load i64, ptr " + ptr);
                const auto isCode = [&](int code) {
                    const std::string c = em_.fresh();
                    em_.line(c + " = icmp eq i64 " + tag + ", " + std::to_string(code));
                    return c;
                };
                std::string kindVal = "0";
                std::string f1 = "0", f2 = "0", f3 = "0.000000e+00", f4 = "null", f5 = "0";
                if (hasInt) {
                    const std::string ci = isCode(3);
                    const std::string kk = em_.fresh();
                    em_.line(kk + " = select i1 " + ci + ", i64 3, i64 " + kindVal);
                    kindVal = kk;
                    const std::string s1 = em_.fresh();
                    em_.line(s1 + " = select i1 " + ci + ", i64 " + pay + ", i64 0");
                    f1 = s1;
                    const std::string hi = em_.fresh();
                    em_.line(hi + " = ashr i64 " + pay + ", 63");
                    const std::string s2 = em_.fresh();
                    em_.line(s2 + " = select i1 " + ci + ", i64 " + hi + ", i64 0");
                    f2 = s2;
                }
                if (hasFloat) {
                    const std::string cf = isCode(4);
                    const std::string kk = em_.fresh();
                    em_.line(kk + " = select i1 " + cf + ", i64 4, i64 " + kindVal);
                    kindVal = kk;
                    const std::string db = em_.fresh();
                    em_.line(db + " = bitcast i64 " + pay + " to double");
                    const std::string s3 = em_.fresh();
                    em_.line(s3 + " = select i1 " + cf + ", double " + db + ", double 0.000000e+00");
                    f3 = s3;
                }
                if (hasStr) {
                    const std::string cs = isCode(5);
                    const std::string kk = em_.fresh();
                    em_.line(kk + " = select i1 " + cs + ", i64 5, i64 " + kindVal);
                    kindVal = kk;
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                    const auto lit3 = em_.cellLen.find(ptr);
                    const auto lit3s = em_.cellStrLen.find(ptr);
                    const std::string slen = lit3 != em_.cellLen.end() ? std::to_string(lit3->second)
                        : (lit3s != em_.cellStrLen.end() ? std::to_string(lit3s->second) : em_.lenUndecidable());
                    const std::string s4 = em_.fresh();
                    em_.line(s4 + " = select i1 " + cs + ", ptr " + gp + ", ptr null");
                    f4 = s4;
                    const std::string s5 = em_.fresh();
                    em_.line(s5 + " = select i1 " + cs + ", i64 " + slen + ", i64 0");
                    f5 = s5;
                }
                std::string v = "zeroinitializer";
                const std::pair<int, std::string> fields[6] = {{0, "i64 " + kindVal}, {1, "i64 " + f1}, {2, "i64 " + f2}, {3, "double " + f3}, {4, "ptr " + f4}, {5, "i64 " + f5}};
                for (const auto& fd : fields) {
                    const std::string ins = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    v = ins;
                }
                if (hasInt) em_.intPairOf[v] = {f1, f2};
                return em_.dynGone<TVal>("makeDynT");
            }
            if (info.kind == CellKind::Str) {
                TVal r = ValueEmitter(em_).makeNativeT(info, t, em_.provOf(ptr));
                const auto lit = em_.cellLen.find(ptr);
                if (lit != em_.cellLen.end()) r.lenVal = std::to_string(lit->second);
                return r;
            }
            return ValueEmitter(em_).makeNativeT(info, t);
        }

        CellInfo StoreEmitter::infoForPtr(const std::string& ptr) {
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
                    const auto it = em_.slotInfoByKey.find(std::to_string(em_.fileId) + ":" + std::to_string(ow) + ":" + std::to_string(sl));
                    if (it != em_.slotInfoByKey.end()) return it->second;
                }
                return info;
            }
            if (ptr.size() >= 3 && ptr[0] == '%' && (ptr[1] == 's' || ptr[1] == 'a')) {
                bool digits = true;
                for (size_t i = 2; i < ptr.size(); ++i) if (ptr[i] < '0' || ptr[i] > '9') digits = false;
                if (digits) {
                    const int idx = std::stoi(ptr.substr(2));
                    if (idx >= 0 && idx < (int)em_.curSlotInfo.size()) return em_.curSlotInfo[(size_t)idx];
                }
                return info;
            }
            if (!ptr.empty() && ptr[0] == '@') {
                std::string sym = ptr.substr(1);
                const size_t kp = sym.rfind("$k");
                if (kp != std::string::npos && kp + 2 < sym.size() &&
                    sym.find_first_not_of("0123456789", kp + 2) == std::string::npos)
                    sym = sym.substr(0, kp);
                const auto it = em_.cellInfoBySym.find(sym);
                if (it != em_.cellInfoBySym.end()) return it->second;
            }
            return info;
        }

        TVal StoreEmitter::copyForStoreNative(const TVal& t, const CellInfo& info) {
            if (info.kind == CellKind::Dyn) return t;
            TVal sv = ValueEmitter(em_).convertNativeToInfo(t, info);
            if (info.kind == CellKind::Str) return escapeCopyNative(sv);
            if (info.kind == CellKind::Bytes) {
                if (em_.freshTypedBytes.count(sv.v)) return sv;
                return copyBytesNative(sv);
            }
            if (info.kind == CellKind::Tuple) {
                std::vector<TVal> elems;
                for (size_t i = 0; i < info.shape.elemTypes.size(); ++i) {
                    TVal ev = ValueEmitter(em_).tupleElemTVal(sv, info.shape, i);
                    elems.push_back(copyForStoreNative(ev, em_.infoForType(info.shape.elemTypes[i])));
                }
                return ValueEmitter(em_).buildTupleT(elems, info.shape);
            }
            return sv;
        }


    }  // namespace detail
}  // namespace rp::cli
