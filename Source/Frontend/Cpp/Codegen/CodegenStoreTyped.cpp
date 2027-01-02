#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "LiteralSource.h"

// StoreEmitter 方法定义：强类型落格（storeInlineText/storeTyped/storeStrTyped；类声明在 StoreEmitter.h；变体格见 CodegenStoreUnion.cpp）。

namespace rp::cli {
    namespace detail {

        TVal StoreEmitter::storeInlineText(const std::string& ptr, const CellInfo& info, const std::string& text) {
            const std::string nn = std::to_string(info.inlineLen + (info.inlineTerm ? 1 : 0));
            if (info.kind == CellKind::Str) em_.litSourceState.byPtr.erase(ptr);  // 本次直写先失效旧来源，下方按文本重新登记
            if (info.inlineTerm) em_.termGone("termadd:store-storeInlineText");  // 补零覆盖 \0 槽
            // 资格格惰性直写：内容只经比较/len/拷贝读点观察（LiteralSource 文件级扫描判定），写点不物化到缓冲，
            // 读点描述符直取池指针；缓冲在条目存续期可陈旧，失效点由资格规则逐项排除。其余格现状全物化不变。
            const bool lazySkip = info.kind == CellKind::Str && !text.empty() && LiteralEmitter(em_).litEligible(ptr) && !em_.litNoLazy.count(ptr);
            std::string poolGp;
            if (lazySkip) {
                const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, text, false);
                poolGp = em_.fresh();
                em_.line(poolGp + " = getelementptr inbounds i8, ptr @" + sym + ", i64 0");
                LiteralSourceState::Entry en;
                en.ptr = poolGp;
                en.len = (long long)text.size();
                en.syms.insert(sym);
                em_.litSourceState.byPtr.emplace(ptr, en);
            }
            // 已知文本写入内联格：字面量去重存一份全局，memcpy 实际内容、其余补零到格宽
            if (!lazySkip) {
                if (text.empty()) {
                    const std::string mc = em_.fresh();
                    em_.line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                } else {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, text, false);
                    const std::string mc = em_.fresh();
                    em_.line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr @" + sym + ", i64 " +
                         std::to_string(text.size()) + ")");
                    if (info.kind == CellKind::Str) {
                        // 字面量来源登记：池首指针即本格内容来源，后续比较读点直读池（LiteralSource）
                        const std::string pp = em_.fresh();
                        em_.line(pp + " = getelementptr inbounds i8, ptr @" + sym + ", i64 0");
                        LiteralSourceState::Entry en;
                        en.ptr = pp;
                        en.len = (long long)text.size();
                        en.syms.insert(sym);
                        em_.litSourceState.byPtr.emplace(ptr, en);
                    }
                    if ((long long)text.size() < info.inlineLen) {
                        const std::string gp0 = em_.fresh();
                        em_.line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " +
                             std::to_string(text.size()));
                        const std::string ms = em_.fresh();
                        em_.line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " +
                             std::to_string(info.inlineLen - (long long)text.size()) + ")");
                    }
                }
            }
            em_.cellProv[ptr] = 2;
            KindsEmitter(em_).setCellLen(ptr, std::to_string(text.size()), -1);
            const std::string ins = em_.fresh();
            if (lazySkip) {
                // 返回值描述符直指池（即时值与格逻辑内容同源）
                em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + poolGp + ", 0");
            } else {
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
            }
            TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
            rv.v = ins; rv.aux = 2; rv.lenVal = std::to_string(text.size());
            return rv;
        }

        TVal StoreEmitter::storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow) {
            const std::string ty = KindsEmitter(em_).tyForInfo(target);
            if (target.kind != CellKind::Str) LiteralSourceEmitter(em_).erasePtr(ptr);  // 来源跟踪只属 string 格
            if (target.kind == CellKind::Dyn) {
                if (val.isDyn()) {
                    storeTo(ptr, val.v, em_.typeNeedsCopy(valExpr), valExpr);
                    return val;
                }
                TVal sv = val;
                const bool freshB = em_.freshTypedBytes.count(val.v) != 0;
                if ((val.kind == CellKind::Bytes || val.kind == CellKind::Tuple) && !borrow && !freshB)
                    sv = escapeCopyNative(val);
                const std::string dv = em_.dynGone<std::string>("packToDyn");
                storeTo(ptr, dv, false, valExpr);
                return em_.dynGone<TVal>("makeDynT");
            }
            if (target.kind == CellKind::UnionCompact) return storeUnionCompact(ptr, val, target, valExpr, borrow);
            if (target.kind == CellKind::Tagged) return storeTagged(ptr, val, target, valExpr);
            TVal sv = ValueEmitter(em_).convertNativeToInfo(val, target);
            if (target.kind == CellKind::Bytes && target.inlineLen >= 0) return storeBytesInline(ptr, sv, val, target, valExpr);
            if (target.kind == CellKind::Str) {
                LiteralSourceEmitter(em_).noteStoreTypedStr(ptr, val, valExpr);  // 字面量来源登记（写入前，三片/物化写另有清除点）
                return storeStrTyped(ptr, sv, val, target, valExpr);
            }
            if (target.kind == CellKind::Bytes) {
                if (borrow) {
                    const std::string nt = em_.fresh();
                    em_.line(nt + " = insertvalue %rp.Bytes " + sv.v + ", i64 0, 3");
                    TVal nv = ValueEmitter(em_).makeNativeT(target, nt, 0);
                    em_.line("store %rp.Bytes " + nv.v + ", ptr " + ptr);
                    return nv;
                }
                if (em_.freshTypedBytes.count(sv.v)) {
                    freeOldBytes(ptr);
                    em_.line("store %rp.Bytes " + sv.v + ", ptr " + ptr);
                    return sv;
                }
                TVal copied = copyBytesNative(sv);
                freeOldBytes(ptr);
                em_.line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                return copied;
            }
            if (target.kind == CellKind::Tuple) {
                TVal stored = copyForStoreNative(sv, target);
                em_.line("store " + ty + " " + stored.v + ", ptr " + ptr);
                return stored;
            }
            (void)valExpr; (void)borrow;
            em_.line("store " + ty + " " + sv.v + ", ptr " + ptr);
            return sv;
        }

        // 字符串格写（storeTyped 的 Str 分支；sv 为已转目标形态的值）
        TVal StoreEmitter::storeStrTyped(const std::string& ptr, TVal sv, const TVal& val, const CellInfo& target, int valExpr) {
            if (target.inlineLen >= 0) {
                // 内容恒定已知格：按字节数直接写内容（分类器保证每次写入都是同长已知内容；
                // 求值失败兜底按已知长度 memcpy，语义不变）
                const std::string nn = std::to_string(target.inlineLen);
                const std::string nnA = std::to_string(target.inlineLen + (target.inlineTerm ? 1 : 0));
                if (target.inlineTerm) em_.termGone("termadd:store-storeStrTyped-width");  // 分配宽（含 \0 槽）；拷贝钳界仍用 nn
                if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                    const std::string mc = em_.fresh();
                    em_.line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nnA + ")");
                    em_.cellProv[ptr] = 2;
                    KindsEmitter(em_).setCellLen(ptr, "0", -1);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + nnA + " x i8], ptr " + ptr + ", i64 0, i64 0");
                    const std::string ins = em_.fresh();
                    em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                    TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                    rv.v = ins; rv.aux = 2; rv.lenVal = "0";
                    return rv;
                }
                std::string text;
                std::string alen;
                if (valExpr >= 0 && ValueEmitter(em_).constStringOfExpr(valExpr, text) && (long long)text.size() <= target.inlineLen) {
                    return storeInlineText(ptr, target, text);
                } else {
                    const std::string sp = ValueEmitter(em_).extractField("%rp.Str", sv.v, 0);
                    alen = sv.lenVal;
                    { long long cl0 = -1;
                      if (!alen.empty() && !em_.parseConstLen(alen, cl0)) {
                          const long long L0 = valExpr >= 0 ? em_.exprStrLen(valExpr) : -1;
                          if (L0 >= 0) alen = std::to_string(L0);
                          else if (valExpr < 0) alen = nn;  // 入口拷贝：分类器保证实参长 == 格宽，不信装箱字段
                      } }
                    if (alen.empty() && valExpr >= 0) {
                        const long long L0 = em_.exprStrLen(valExpr);
                        if (L0 >= 0) alen = std::to_string(L0);
                    }
                    if (alen.empty()) alen = nn;
                    const std::string alenOrig = alen;
                    const std::string isNull = em_.fresh();
                    em_.line(isNull + " = icmp eq ptr " + sp + ", null");
                    const std::string lenG = em_.fresh();
                    em_.line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                    const std::string over = em_.fresh();
                    em_.line(over + " = icmp ugt i64 " + lenG + ", " + nn);
                    const std::string lenC = em_.fresh();
                    em_.line(lenC + " = select i1 " + over + ", i64 " + nn + ", i64 " + lenG);
                    const std::string spG = em_.fresh();
                    em_.line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                    const std::string dc = em_.fresh();
                    em_.line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + spG + ", i64 " + lenC + ")");
                    { const std::string rem = em_.fresh();
                      em_.line(rem + " = sub nsw i64 " + nnA + ", " + lenC);  // 补零至分配宽，终止符槽归零
                      const std::string zp2 = em_.fresh();
                      em_.line(zp2 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + lenC);
                      const std::string mc = em_.fresh();
                      em_.line(mc + " = call ptr @memset(ptr " + zp2 + ", i32 0, i64 " + rem + ")"); }
                    alen = alenOrig;
                    long long clO = -1;
                    if (em_.parseConstLen(alenOrig, clO) && clO > target.inlineLen) alen = nn;
                }
                em_.cellProv[ptr] = 2;
                KindsEmitter(em_).setCellLen(ptr, alen, valExpr);
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [" + nnA + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = em_.fresh();
                em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                rv.v = ins; rv.aux = 2; rv.lenVal = alen;
                return rv;
            }
            // 长度走编译期（sv.lenVal；空时用表达式注解补齐），所有权走格事实 cellProv：
            // aux=2 自有存储拷贝（无 companion 时转堆副本兜底）、aux=1/0 直接存（堆增引用、 非 * 开头变量永远不能持有堆存储。
            // 静态借用），aux=-1/3 按格事实/运行时 kind 字段分派（源格恒已知时编译期定案）。
            const std::string p = ValueEmitter(em_).extractField("%rp.Str", sv.v, 0);
            std::string len = sv.lenVal;
            if (len.empty() && valExpr >= 0) {
                const long long L = em_.exprStrLen(valExpr);
                if (L >= 0) len = std::to_string(L);
            }
            if (len.empty()) len = "0";  // 末路兜底：len 执法已保证读出点编译期可知
            sv.lenVal = len;
            if (sv.aux == 2) {
                // 自有存储源按堆副本落格（伴随缓冲已删） 非 * 开头变量永远不能持有堆存储。
                TVal copiedAux2 = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                em_.line("store %rp.Str " + copiedAux2.v + ", ptr " + ptr);
                em_.cellProv[ptr] = 1;
                KindsEmitter(em_).setCellLen(ptr, len, valExpr);
                return copiedAux2;
            }
            if (sv.aux == 1) {
                if (!em_.freshTypedStr.count(sv.v)) nativeStrIncrefPtrChecked(p);
                nativeStrDecrefOld(ptr);
                em_.line("store %rp.Str " + sv.v + ", ptr " + ptr);
                em_.cellProv[ptr] = 1;
                KindsEmitter(em_).setCellLen(ptr, len, valExpr);

                return sv;
            }
            if (sv.aux == 0 && !target.nulTerm) {
                nativeStrDecrefOld(ptr);
                em_.line("store %rp.Str " + sv.v + ", ptr " + ptr);
                em_.cellProv[ptr] = 0;
                KindsEmitter(em_).setCellLen(ptr, len, valExpr);

                return sv;
            }
            // aux=-1（Dyn/未知）或 3（参数借入）：源 kind 静态已知者直行；否则按运行时 kind 字段分派
            long long cl = -1;
            em_.parseConstLen(len, cl);
            if (sv.aux == 3) {
                // 函数参数借入：指针直存不拷贝（长度由读出点注解补齐），覆写不递减源缓冲
                nativeStrDecrefOld(ptr);
                em_.line("store %rp.Str " + sv.v + ", ptr " + ptr);
                em_.cellProv[ptr] = 3;
                em_.cellLen.erase(ptr);
                return sv;
            }
            if (sv.aux == 0 && target.nulTerm) em_.termGone("termadd:store-nulTerm-heapcopy");
            if ((sv.aux == -1 && !sv.isDyn()) || (sv.aux == 0 && target.nulTerm)) {
                // 借入源：目标有 companion 时拷入自有存储，否则按堆副本存（逃逸）； 非 * 开头变量永远不能持有堆存储。
                // 目标需要末尾 \0 时字面量借入无尾随空间（只读字面量区会越界），同样走拷贝
                TVal copiedB = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                em_.line("store %rp.Str " + copiedB.v + ", ptr " + ptr);
                em_.cellProv[ptr] = 1;
                KindsEmitter(em_).setCellLen(ptr, len, valExpr);
                return copiedB;
            }
            // Dyn 运行期 kind 分派（字段2：1 堆引用 / 2 自有存储 / 其它）：2 转堆副本，1 增引用直存，其余直存 非 * 开头变量永远不能持有堆存储。
            const std::string k = em_.dynGone<std::string>("dynField");
            std::string res;
            int resAux = 1;
            {
                const std::string c2 = em_.fresh();
                em_.line(c2 + " = icmp eq i64 " + k + ", 2");
                const std::string Lcp = em_.freshLabel(), Lplain = em_.freshLabel(), Ldone = em_.freshLabel();
                em_.brIf(c2, Lcp, Lplain);
                em_.block(Lcp);
                TVal copiedK2 = heapCopyStringNative(sv);
                nativeStrDecrefOld(ptr);
                const std::string predCp = em_.curBlock;
                em_.br(Ldone);
                em_.block(Lplain);
                const std::string c1 = em_.fresh();
                em_.line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Linc = em_.freshLabel(), LincDone = em_.freshLabel();
                em_.brIf(c1, Linc, LincDone);
                em_.block(Linc);
                nativeStrIncrefPtr(p);
                em_.br(LincDone);
                em_.block(LincDone);
                nativeStrDecrefOld(ptr);
                const std::string predPlain = em_.curBlock;
                em_.br(Ldone);
                em_.block(Ldone);
                res = em_.fresh();
                em_.line(res + " = phi %rp.Str [ " + copiedK2.v + ", %" + predCp + " ], [ " + sv.v + ", %" + predPlain + " ]");
            }
            em_.line("store %rp.Str " + res + ", ptr " + ptr);
            em_.cellProv.erase(ptr);
            KindsEmitter(em_).setCellLen(ptr, len, valExpr);
            TVal rv = ValueEmitter(em_).makeNativeT(target, res, resAux);
            rv.lenVal = len;
            return rv;
        }

    }  // namespace detail
}  // namespace rp::cli