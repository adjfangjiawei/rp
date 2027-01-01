#include "CodegenEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        bool Emitter::emitPrintSingleString(const Stmt& s) {
            bool unionCellPrint = false;
            if (s.expr >= 0 && pf->exprs[(size_t)s.expr].kind == ExprKind::Name) {
                TVal ovp9;
                if (!inlineParamOf(pf->exprs[(size_t)s.expr], ovp9)) {
                computeKinds();
                const std::string sptr = addrOfName(pf->exprs[(size_t)s.expr]);
                unionCellPrint = !sptr.empty() && infoForPtr(sptr).kind == CellKind::UnionCompact;
                if (unionCellPrint && !sptr.empty() && sptr[0] == '@') {
                    // SSA 直传零存储：格型为流不敏感并集分类（旧写类型入集），当前值已在寄存器表登记时
                    // 不按并集格打印——登记值为已知长字符串则走下方单类型字符串路径直取字段0（载荷无 tag、无实际格）
                    const auto sfit = ssaForwardBySym.find(stripCopySuffix(sptr.substr(1)));
                    if (sfit != ssaForwardBySym.end() && sfit->second.ty == "%rp.Str" && !sfit->second.lenVal.empty())
                        unionCellPrint = false;
                }
                }  // 内联帧形参无自身格：addrOfName 落 %scr 兜底必毒化 scrUsed（finishScr 崩溃），跳过取格、走单类型路径直取帧值
            }
            if (!unionCellPrint && s.expr >= 0 && singleTypeOf(s.expr) == "string") {
                // typed print(单静态 string): 指针取 %rp.Str 字段 0, 长度编译期已知直发（无栈无堆无其它存储）; 非 * 开头变量永远不能持有堆存储。
                // 超 4096B 走 writev 直通（已攒缓冲与源串一次发齐、零硬塞拷贝）, 余走单次 write;
                // 换行以立即数 10 调 putchar, 不物化换行常量与临时格。
                const TVal tv = emitValueT(s.expr);
                if (!tv.lenVal.empty()) {
                    const std::string pp = extractField("%rp.Str", tv.v, 0);
                    emitOutBytes(pp, tv.lenVal);  // <=4096B memcpy 入全缓冲、>4096B writev 直通，统一架构
                    emitOutAppendI8("10");
                    return true;
                }
            }
            return false;
        }

        bool Emitter::emitPrintKnownInt(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(编译期已知整数): 整数字面量或常量格名 → 十进制文本逐字符 putchar 立即数直发（零存储, 等价 print <字面量>）;
                // 运行时整数值（非常量）不在此列，仍走下方崩溃桩待后续逐例重写。
                std::string dec;
                const Expr& pe = pf->exprs[(size_t)s.expr];
                if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::Int) dec = pe.intText;
                else if (pe.kind == ExprKind::Name) {
                    const std::string ptr = addrOfName(pe);
                    if (!ptr.empty() && ptr[0] == '@') {
                        computeKinds();
                        const auto cit = constCellBySym.find(stripCopySuffix(ptr.substr(1)));
                        if (cit != constCellBySym.end() && cit->second.bk == BasicKind::Int) dec = cit->second.intText;
                        if (dec.empty()) {
                            const auto fit = ssaForwardBySym.find(stripCopySuffix(ptr.substr(1)));
                            if (fit != ssaForwardBySym.end() && fit->second.ty == "i64" &&
                                fit->second.modBound >= 1 && fit->second.modBound <= 10) {
                                // 运行期小整数直写：值已界归约 <10，截 i32 加 '0' 经 putchar 直写输出缓冲（零中间拷贝）
                                const std::string t32 = fresh();
                                line(t32 + " = trunc i64 " + fit->second.v + " to i32");
                                const std::string dc = fresh();
                                line(dc + " = add nsw i32 " + t32 + ", 48");
                                emitOutAppendI32(dc);  // 寄存器字节直拷缓冲槽
                                emitOutAppendI8("10");
                                return true;
                            }
                        }
                    }
                }
                if (!dec.empty()) {
                    for (const char ch : dec)
                        emitOutAppendI8(std::to_string((unsigned char)ch));
                    emitOutAppendI8("10");
                    return true;
                }
            }
            return false;
        }

        bool Emitter::emitPrintRegTag(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(寄存器 tag 变量): tag 寄存器(值选项码, ≤2bit)直入 LLVM switch 分派——
                // 字符串选项直打字面量池(池文本即值, 无载荷寄存器)、整数选项立即数逐字符直打、none 打系统常量; 零静态存储
                const Expr& pe3 = pf->exprs[(size_t)s.expr];
                if (pe3.kind == ExprKind::Name) {
                    const std::string tptr = addrOfName(pe3);
                    if (!tptr.empty() && tptr[0] == '@') {
                        computeKinds();
                        const std::string tkey = stripCopySuffix(tptr.substr(1));
                        const auto toit = regTagOptions.find(tkey);
                        if (toit != regTagOptions.end() && regTagBySym.count(tkey)) {
                            const auto& opts = toit->second;
                            const std::string tagv = regTagBySym[tkey];
                            const std::string pvI = regPayloadBySym.count(tkey) ? regPayloadBySym[tkey] : "0";  // kind3 int 载荷寄存器（无运行时写点为 "0"）
                            const std::string Ljoin = freshLabel(), Ldef = freshLabel();
                            std::vector<std::string> optL(opts.size());
                            for (auto& x : optL) x = freshLabel();
                            line("switch i64 " + tagv + ", label %" + Ldef + " [");
                            for (size_t oi = 0; oi < opts.size(); ++oi)
                                line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
                            line("]");
                            for (size_t oi = 0; oi < opts.size(); ++oi) {
                                block(optL[oi]);
                                const auto& op = opts[oi];
                                if (op.kind == 1) {
                                    const std::string sym = litSymFor(fileId, 't', 0, op.text, false);
                                    const std::string gp = fresh();
                                    line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                                    emitOutBytes(gp, std::to_string(op.text.size()));
                                    br(Ljoin);
                                } else if (op.kind == 2) {
                                    for (const char ch : op.text)
                                        emitOutAppendI8(std::to_string((unsigned char)ch));
                                    br(Ljoin);
                                } else if (op.kind == 3) {
                                    emitI64Decimal(pvI, Ljoin);  // 运行时 int 载荷寄存器直打：数字循环出口即汇合块 Ljoin（各数字块已终止，无需 br）
                                } else {
                                    const std::string ngp = fresh();
                                    line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                    emitOutBytes(ngp, "4");
                                    br(Ljoin);
                                }
                            }
                            block(Ldef);
                            { const std::string ngp = fresh();
                              line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                              emitOutBytes(ngp, "4"); }
                            br(Ljoin);
                            block(Ljoin);
                            emitOutAppendI8("10");
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        bool Emitter::emitPrintUnionCell(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(紧凑并集格 none/string/int-64): 读尾随 1B tag 分派——成员码 5(string) 直打 payload(零填充至 payload，长度只取编译期事实)、3(int) 载 payload i64 十进制直打、其余(none)打系统常量 "none"; 直打无堆无拷贝 非 * 开头变量永远不能持有堆存储。
                const Expr& pe2 = pf->exprs[(size_t)s.expr];
                if (pe2.kind == ExprKind::Name) {
                    const std::string uptr = addrOfName(pe2);
                    if (!uptr.empty() && uptr[0] == '@') {
                        computeKinds();
                        const std::string ukey = stripCopySuffix(uptr.substr(1));
                        const auto uit = cellInfoBySym.find(ukey);
                        if (uit != cellInfoBySym.end() && uit->second.kind == CellKind::UnionCompact &&
                            !constCellBySym.count(ukey) && !ssaForwardBySym.count(ukey)) {
                            bool onlyNS = true, hasS = false, hasN = false, hasI = false;
                            { std::string rest = uit->second.unionTypes;
                              while (!rest.empty()) {
                                  const size_t cp = rest.find(',');
                                  const std::string m = cp == std::string::npos ? rest : rest.substr(0, cp);
                                  if (m == "string") hasS = true;
                                  else if (m == "none") hasN = true;
                                  else if (m == "int-64") hasI = true;  // payload 8B i64 成员: tag 码 3
                                  else onlyNS = false;
                                  if (cp == std::string::npos) break;
                                  rest = rest.substr(cp + 1);
                              } }
                            if (onlyNS && hasS && (hasN || hasI)) {  // 无 none 成员的 string/int 并集同样走 tag 分派（none 臂不可达）；旧门仅 hasN 致 print-dyn abort
                                const long long payload = uit->second.inlineLen;
                                const std::string tagp = fresh();
                                line(tagp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 " + std::to_string(payload));
                                const std::string tagb = fresh();
                                line(tagb + " = load i8, ptr " + tagp);
                                const std::string isStr = fresh();
                                line(isStr + " = icmp eq i8 " + tagb + ", 5");
                                const std::string Lstr = freshLabel(), Lnone = freshLabel(), Ljoin = freshLabel();
                                const std::string Ltest = freshLabel(), Lint = freshLabel();
                                if (hasI) {
                                    brIf(isStr, Lstr, Ltest);
                                    block(Ltest);
                                    const std::string isInt = fresh();
                                    line(isInt + " = icmp eq i8 " + tagb + ", 3");
                                    brIf(isInt, Lint, Lnone);
                                } else brIf(isStr, Lstr, Lnone);
                                block(Lstr);
                                const std::string gp = fresh();
                                line(gp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 0");
                                const auto cl = cellLen.find(uptr);
                                const auto cls = cellStrLen.find(uptr);
                                const std::string slen = cl != cellLen.end() ? std::to_string(cl->second)
                                    : (cls != cellStrLen.end() ? std::to_string(cls->second) : lenUndecidable());
                                emitOutBytes(gp, slen);
                                br(Ljoin);
                                if (hasI) {
                                    block(Lint);
                                    // 整数成员(tag 3): payload i64 十进制直打——寄存器除数循环(先定最高位十进制倍数再逐位取商、数字寄存器直拷输出缓冲槽位), 堆 0; 负数先拼 '-' 非 * 开头变量永远不能持有堆存储。
                                    const std::string iv = fresh();
                                    line(iv + " = load i64, ptr " + uptr);
                                    const std::string nv0 = fresh();
                                    line(nv0 + " = sub nsw i64 0, " + iv);
                                    const std::string isNeg = fresh();
                                    line(isNeg + " = icmp slt i64 " + iv + ", 0");
                                    const std::string uv = fresh();
                                    line(uv + " = select i1 " + isNeg + ", i64 " + nv0 + ", i64 " + iv);
                                    const std::string Lminus = freshLabel(), Lpos = freshLabel();
                                    brIf(isNeg, Lminus, Lpos);
                                    block(Lminus);
                                    emitOutAppendI8("45");  // '-' 字节直拷缓冲区槽
                                    br(Lpos);
                                    block(Lpos);
                                    const std::string Lgrow = freshLabel(), LgrowB = freshLabel(), Ldig0 = freshLabel();
                                    const std::string Ldig = freshLabel(), LdigB = freshLabel();
                                    br(Lgrow);
                                    block(Lgrow);
                                    const std::string dd = fresh(), dn = fresh(), dle = fresh();
                                    line(dd + " = phi i64 [ 1, %" + Lpos + " ], [ " + dn + ", %" + LgrowB + " ]");
                                    line(dn + " = mul nsw i64 " + dd + ", 10");
                                    line(dle + " = icmp ule i64 " + dn + ", " + uv);
                                    brIf(dle, LgrowB, Ldig0);
                                    block(LgrowB);
                                    br(Lgrow);
                                    block(Ldig0);
                                    const std::string d0 = fresh();
                                    line(d0 + " = phi i64 [ " + dd + ", %" + Lgrow + " ]");
                                    br(Ldig);
                                    const std::string remN = fresh(), dnextN = fresh();
                                    block(Ldig);
                                    const std::string duv = fresh(), dcur = fresh();
                                    line(duv + " = phi i64 [ " + uv + ", %" + Ldig0 + " ], [ " + remN + ", %" + LdigB + " ]");
                                    line(dcur + " = phi i64 [ " + d0 + ", %" + Ldig0 + " ], [ " + dnextN + ", %" + LdigB + " ]");
                                    const std::string qq = fresh(), ch = fresh();
                                    line(qq + " = udiv i64 " + duv + ", " + dcur);
                                    line(ch + " = add nsw i64 " + qq + ", 48");
                                    emitOutAppendI64(ch);  // 数字寄存器直拷输出缓冲槽（攒满才一次 write，不再逐字 putchar）
                                    line(remN + " = urem i64 " + duv + ", " + dcur);
                                    line(dnextN + " = udiv i64 " + dcur + ", 10");
                                    const std::string nz = fresh();
                                    line(nz + " = icmp ne i64 " + dnextN + ", 0");
                                    brIf(nz, LdigB, Ljoin);
                                    block(LdigB);
                                    br(Ldig);
                                }
                                block(Lnone);
                                const std::string ngp = fresh();
                                line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                emitOutBytes(ngp, "4");
                                br(Ljoin);
                                block(Ljoin);
                                emitOutAppendI8("10");
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        bool Emitter::emitPrintSingleInt(const Stmt& s) {
            // typed print(单类型整数): 按操作数自身宽度读格/取 SSA 值，本宽位数循环打十进制
            // （寄存器除数循环先定最高位十进制倍数再逐位取商），不升宽不回截;
            // 数字寄存器直存缓冲槽位, 换行同缓冲（循环外单次输出, 循环内零输出）。
            // int-128 打印需 __udivti3 运行时（链接行不带），维持 print-dyn 桩，与 i128 除法同口径
            if (s.expr >= 0 && s.expr < (int)pf->exprs.size() && parseTypeName(singleTypeOf(s.expr)).kind == TKind::Int) {
                const Expr& pie = pf->exprs[(size_t)s.expr];
                std::string iv, ivTy;
                if (pie.kind == ExprKind::Name) {
                    const std::string iptr = addrOfName(pie);
                    computeKinds();
                    const auto iit = (!iptr.empty() && iptr[0] == '@')
                        ? cellInfoBySym.find(stripCopySuffix(iptr.substr(1))) : cellInfoBySym.end();
                    const std::string ikey = iptr.empty() ? std::string() : stripCopySuffix(iptr.substr(1));
                    const auto fwdIt = ssaForwardBySym.find(ikey);
                    const bool fwdNativeInt = fwdIt != ssaForwardBySym.end() &&
                        (fwdIt->second.ty == "i32" || fwdIt->second.ty == "i64") && !fwdIt->second.v.empty();
                    const bool cellInt = iit != cellInfoBySym.end() &&
                        (iit->second.kind == CellKind::I32 || iit->second.kind == CellKind::I64);
                    if (cellInt &&
                        !constCellBySym.count(ikey) && (!ssaForwardBySym.count(ikey) || fwdNativeInt)) { // 格须实际存在（常量已消除名不进此路）
                        if (fwdNativeInt) { iv = fwdIt->second.v; ivTy = fwdIt->second.ty; }
                        else { iv = fresh(); ivTy = tyForInfo(iit->second); line(iv + " = load " + ivTy + ", ptr " + iptr); }
                    }
                }
                if (iv.empty()) {
                    // 非格名/非常量名: 表达式原生 SSA 值直打 (运算/调用/random 等), 类型编译期定死 int-64
                    TVal tvv = emitValueT(s.expr);
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty()) { iv = tvv.v; ivTy = tvv.ty; }
                }
                if (!iv.empty()) {
                    // 本宽位数循环：全部运算按操作数自身宽度（i32/i64/i128 同构），不升宽不回截；
                    // 数字字符由本宽值直接 trunc 到 i8 入缓冲槽（满 65536 才一次 write）。
                    const std::string& wty = ivTy;
                    const std::string nv0 = fresh();
                    line(nv0 + " = sub nsw " + wty + " 0, " + iv);
                    const std::string isNeg = fresh();
                    line(isNeg + " = icmp slt " + wty + " " + iv + ", 0");
                    const std::string uv = fresh();
                    line(uv + " = select i1 " + isNeg + ", " + wty + " " + nv0 + ", " + wty + " " + iv);
                    const std::string Lminus = freshLabel(), Lpos = freshLabel();
                    brIf(isNeg, Lminus, Lpos);
                    block(Lminus);
                    emitOutAppendI8("45");
                    br(Lpos);
                    block(Lpos);
                    const std::string Lgrow = freshLabel(), LgrowB = freshLabel(), Ldig0 = freshLabel();
                    const std::string Ldig = freshLabel(), LdigB = freshLabel(), Ljoin = freshLabel();
                    br(Lgrow);
                    block(Lgrow);
                    const std::string dd = fresh(), dn = fresh(), dle = fresh();
                    line(dd + " = phi " + wty + " [ 1, %" + Lpos + " ], [ " + dn + ", %" + LgrowB + " ]");
                    line(dn + " = mul nsw " + wty + " " + dd + ", 10");
                    line(dle + " = icmp ule " + wty + " " + dn + ", " + uv);
                    brIf(dle, LgrowB, Ldig0);
                    block(LgrowB);
                    br(Lgrow);
                    block(Ldig0);
                    const std::string d0 = fresh();
                    line(d0 + " = phi " + wty + " [ " + dd + ", %" + Lgrow + " ]");
                    br(Ldig);
                    const std::string remN = fresh(), dnextN = fresh();
                    block(Ldig);
                    const std::string duv = fresh(), dcur = fresh();
                    line(duv + " = phi " + wty + " [ " + uv + ", %" + Ldig0 + " ], [ " + remN + ", %" + LdigB + " ]");
                    line(dcur + " = phi " + wty + " [ " + d0 + ", %" + Ldig0 + " ], [ " + dnextN + ", %" + LdigB + " ]");
                    const std::string qq = fresh(), ch = fresh(), ch8 = fresh();
                    line(qq + " = udiv " + wty + " " + duv + ", " + dcur);
                    line(ch + " = add nsw " + wty + " " + qq + ", 48");
                    line(ch8 + " = trunc " + wty + " " + ch + " to i8");
                    emitOutAppendI8(ch8);  // 数字寄存器直存缓冲槽（满 65536 才一次 write）
                    line(remN + " = urem " + wty + " " + duv + ", " + dcur);
                    line(dnextN + " = udiv " + wty + " " + dcur + ", 10");
                    const std::string nz = fresh();
                    line(nz + " = icmp ne " + wty + " " + dnextN + ", 0");
                    brIf(nz, LdigB, Ljoin);
                    block(LdigB);
                    br(Ldig);
                    block(Ljoin);
                    emitOutAppendI8("10");
                    return true;
                }
            }
            return false;
        }

        bool Emitter::emitPrintBool(const Stmt& s) {
            if (s.expr >= 0 && s.expr < (int)pf->exprs.size() && singleTypeOf(s.expr) == "bool") {
                // typed print(原生 bool): 值经 emitValueT 原生 i1 SSA, 真假分别直打系统常量 true/false + 换行
                TVal tvb = emitValueT(s.expr);
                if (tvb.ty == "i1" && !tvb.v.empty()) {
                    const std::string Lt = freshLabel(), Lf = freshLabel(), Lj = freshLabel();
                    brIf(tvb.v, Lt, Lf);
                    block(Lt);
                    { const std::string gp = fresh(); line(gp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.true, i64 0, i64 0"); emitOutBytes(gp, "4"); }
                    br(Lj);
                    block(Lf);
                    { const std::string gp = fresh(); line(gp + " = getelementptr inbounds [5 x i8], ptr @.rp.s.false, i64 0, i64 0"); emitOutBytes(gp, "5"); }
                    br(Lj);
                    block(Lj);
                    emitOutAppendI8("10");
                    return true;
                }
            }
            return false;
        }

        bool Emitter::emitPrintKnownFloat(const Stmt& s) {
            if (s.expr >= 0 && s.expr < (int)pf->exprs.size() && singleTypeOf(s.expr) == "float-64") {
                // typed print(编译期已知 float-64): 字面量/常量格/立即数折叠表达式的值是
                // 立即数文本，解析后按规范最短往返写法（formatDoubleDisplay）逐字符立即数直发
                // + 换行（零堆/栈/静态，如 print 3.5、print 7/2）；运行时 SSA 值不在此列， 非 * 开头变量永远不能持有堆存储。
                // 仍走下方 print-dyn 桩待运行时浮点打印重写。
                TVal tvf = emitValueT(s.expr);
                if (tvf.ty == "double" && !tvf.v.empty() && tvf.v[0] != '%') {
                    char* endp = nullptr;
                    const double fv = std::strtod(tvf.v.c_str(), &endp);
                    if (endp == tvf.v.c_str() + tvf.v.size()) {
                        const std::string text = formatDoubleDisplay(fv);
                        for (const char ch : text)
                            emitOutAppendI8(std::to_string((unsigned char)ch));
                        emitOutAppendI8("10");
                        return true;
                    }
                }
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
