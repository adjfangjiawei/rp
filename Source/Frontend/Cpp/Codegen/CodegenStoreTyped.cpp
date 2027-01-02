// Emitter 方法定义：强类型落格族（storeTyped 家族：inline 文本/UnionCompact/Tagged/Str）。
#include "CodegenEmitter.h"
#include "LiteralSource.h"

namespace rp::cli {
    namespace detail {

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
