#include "CodegenEmitter.h"

// Emitter 方法定义：写入目标格（storeTo 家族与下标写）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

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

        void Emitter::storeTo(const std::string& ptr, const std::string& val, bool needCopy, int valExpr, bool noStrRef) {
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
                // 增引用先于减旧值，别名自赋值安全。
                if (strRef) {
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
