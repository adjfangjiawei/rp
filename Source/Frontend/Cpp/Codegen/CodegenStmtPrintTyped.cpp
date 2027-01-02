#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
#include "CodegenKindsInternal.h"
#include "CodegenPrintKnownInternal.h"
#include <cstdlib>
#include <climits>
#include <cmath>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {




        bool PrintEmitter::emitPrintKnownText(const Stmt& s) {
            // 编译期可确定输出（字面量/常量格/纯常量运算）：文本与长度在编译期定死，
            // 经 emitOutTextChunk 整段直发——光标编译期已知时连判定分支一并消失（恶性逐字节形态
            // emitOutAppendI8 每字节一次满 65536 判定、后端尾复制整份后续代码，根除于此）。
            if (s.expr < 0 || s.expr >= (int)em_.pf->exprs.size()) return false;
            KnownPrintVal v;
            if (!evalKnownPrint(em_, s.expr, 0, v)) return false;
            std::string text;
            switch (v.kind) {
                case 1: text = v.intText; break;
                case 2: text = formatDoubleDisplay(v.fv); break;
                case 3: text = v.bv ? "true" : "false"; break;
                case 4: text = v.sv; break;
                default: return false;
            }
            OutEmitter(em_).emitOutTextChunk(text + "\n");
            return true;
        }

        bool PrintEmitter::emitPrintSingleString(const Stmt& s) {
            bool unionCellPrint = false;
            if (s.expr >= 0 && em_.pf->exprs[(size_t)s.expr].kind == ExprKind::Name) {
                TVal ovp9;
                if (!em_.inlineParamOf(em_.pf->exprs[(size_t)s.expr], ovp9)) {
                KindsEmitter(em_).computeKinds();
                const std::string sptr = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)s.expr]);
                unionCellPrint = !sptr.empty() && StoreEmitter(em_).infoForPtr(sptr).kind == CellKind::UnionCompact;
                if (unionCellPrint && !sptr.empty() && sptr[0] == '@') {
                    // SSA 直传零存储：格型为流不敏感并集分类（旧写类型入集），当前值已在寄存器表登记时
                    // 不按并集格打印——登记值为已知长字符串则走下方单类型字符串路径直取字段0（载荷无 tag、无实际格）
                    const auto sfit = em_.ssaForwardBySym.find(em_.stripCopySuffix(sptr.substr(1)));
                    if (sfit != em_.ssaForwardBySym.end() && sfit->second.ty == "%rp.Str" && !sfit->second.lenVal.empty())
                        unionCellPrint = false;
                }
                }  // 内联帧形参无自身格：addrOfName 落 %scr 兜底必毒化 scrUsed（finishScr 崩溃），跳过取格、走单类型路径直取帧值
            }
            if (!unionCellPrint && s.expr >= 0 && em_.singleTypeOf(s.expr) == "string") {
                // typed print(单静态 string): 指针取 %rp.Str 字段 0, 长度编译期已知直发（无栈无堆无其它存储）; 非 * 开头变量永远不能持有堆存储。
                // 超 4096B 走 writev 直通（已攒缓冲与源串一次发齐、零硬塞拷贝）, 余走单次 write;
                // 换行以立即数 10 调 putchar, 不物化换行常量与临时格。
                const TVal tv = ValueEmitter(em_).emitValueT(s.expr);
                if (tv.litTextKnown && tv.lenVal == std::to_string(tv.litText.size())) {
                    // 已知字面量字符串：整段走文本块合并器（与相邻静态输出拼接一次落位；零 extractvalue、零 memcpy）
                    OutEmitter(em_).emitOutTextChunk(tv.litText + "\n");
                    return true;
                }
                if (!tv.lenVal.empty()) {
                    const std::string pp = ValueEmitter(em_).extractField("%rp.Str", tv.v, 0);
                    OutEmitter(em_).emitOutBytes(pp, tv.lenVal);  // <=4096B memcpy 入全缓冲、>4096B writev 直通，统一架构
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintKnownInt(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(编译期已知整数): 整数字面量或常量格名 → 十进制文本逐字符 putchar 立即数直发（零存储, 等价 print <字面量>）;
                // 运行时整数值（非常量）不在此列，仍走下方崩溃桩待后续逐例重写。
                std::string dec;
                const Expr& pe = em_.pf->exprs[(size_t)s.expr];
                if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::Int) dec = pe.intText;
                else if (pe.kind == ExprKind::Name) {
                    const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                    if (!ptr.empty() && ptr[0] == '@') {
                        KindsEmitter(em_).computeKinds();
                        const auto cit = em_.constCellBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                        if (cit != em_.constCellBySym.end() && cit->second.bk == BasicKind::Int) dec = cit->second.intText;
                        if (dec.empty()) {
                            const auto fit = em_.ssaForwardBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                            if (fit != em_.ssaForwardBySym.end() && fit->second.ty == "i64" &&
                                fit->second.modBound >= 1 && (fit->second.modBound <= 100000000 ||
                                (fit->second.ivKnown && fit->second.ivLo >= 0 && fit->second.modBound <= 10000000000000000LL))) {
                                // 运行期小整数直打：值已界归约，两/四位数拆分一次送货（零通用 SWAR 长链）；大档走双寄存器
                                const std::string LdoneS = em_.freshLabel();
                                if (fit->second.modBound > 100000000)
                                    emitDecimalSmallDual(fit->second.v, "i64", fit->second.modBound, fit->second.ivLo, LdoneS, true);
                                else
                                    emitDecimalSmall(fit->second.v, "i64", fit->second.modBound, LdoneS, true);
                                em_.block(LdoneS);
                                return true;
                            }
                        }
                    }
                }
                if (!dec.empty()) {
                    OutEmitter(em_).emitOutTextChunk(dec + "\n");
                    return true;
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintRegTag(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(寄存器 tag 变量): tag 寄存器(值选项码, ≤2bit)直入 LLVM switch 分派——
                // 字符串选项直打字面量池(池文本即值, 无载荷寄存器)、整数选项立即数逐字符直打、none 打系统常量; 零静态存储
                const Expr& pe3 = em_.pf->exprs[(size_t)s.expr];
                if (pe3.kind == ExprKind::Name) {
                    const std::string tptr = ValueEmitter(em_).addrOfName(pe3);
                    if (!tptr.empty() && tptr[0] == '@') {
                        KindsEmitter(em_).computeKinds();
                        const std::string tkey = em_.stripCopySuffix(tptr.substr(1));
                        const auto toit = em_.regTagOptions.find(tkey);
                        if (toit != em_.regTagOptions.end() && em_.regTagBySym.count(tkey)) {
                            const auto& opts = toit->second;
                            const std::string tagv = em_.regTagBySym[tkey];
                            const std::string pvI = em_.regPayloadBySym.count(tkey) ? em_.regPayloadBySym[tkey] : "0";  // kind3 int 载荷寄存器（无运行时写点为 "0"）
                            const std::string Ljoin = em_.freshLabel(), Ldef = em_.freshLabel();
                            std::vector<std::string> optL(opts.size());
                            for (auto& x : optL) x = em_.freshLabel();
                            if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // switch 多路分派前同步全局游标（各选项自全局起算）
                            em_.line("switch i64 " + tagv + ", label %" + Ldef + " [");
                            for (size_t oi = 0; oi < opts.size(); ++oi)
                                em_.line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
                            em_.line("]");
                            for (size_t oi = 0; oi < opts.size(); ++oi) {
                                em_.block(optL[oi]);
                                const auto& op = opts[oi];
                                if (op.kind == 1) {
                                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, op.text, false);
                                    const std::string gp = em_.fresh();
                                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                                    OutEmitter(em_).emitOutBytes(gp, std::to_string(op.text.size()));
                                    em_.br(Ljoin);
                                } else if (op.kind == 2) {
                                    OutEmitter(em_).emitOutTextChunk(op.text);
                                    em_.br(Ljoin);
                                } else if (op.kind == 3) {
                                    emitI64Decimal(pvI, Ljoin);  // 运行时 int 载荷寄存器直打：数字循环出口即汇合块 Ljoin（各数字块已终止，无需 br）
                                } else {
                                    const std::string ngp = em_.fresh();
                                    em_.line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                    OutEmitter(em_).emitOutBytes(ngp, "4");
                                    em_.br(Ljoin);
                                }
                            }
                            em_.block(Ldef);
                            { const std::string ngp = em_.fresh();
                              em_.line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                              OutEmitter(em_).emitOutBytes(ngp, "4"); }
                            em_.br(Ljoin);
                            em_.block(Ljoin);
                            OutEmitter(em_).emitOutTextChunk("\n");
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintUnionCell(const Stmt& s) {
            if (s.expr >= 0) {
                // typed print(紧凑并集格 none/string/int-64): 读尾随 1B tag 分派——成员码 5(string) 直打 payload(零填充至 payload，长度只取编译期事实)、3(int) 载 payload i64 十进制直打、其余(none)打系统常量 "none"; 直打无堆无拷贝 非 * 开头变量永远不能持有堆存储。
                const Expr& pe2 = em_.pf->exprs[(size_t)s.expr];
                if (pe2.kind == ExprKind::Name) {
                    const std::string uptr = ValueEmitter(em_).addrOfName(pe2);
                    if (!uptr.empty() && uptr[0] == '@') {
                        KindsEmitter(em_).computeKinds();
                        const std::string ukey = em_.stripCopySuffix(uptr.substr(1));
                        const auto uit = em_.cellInfoBySym.find(ukey);
                        if (uit != em_.cellInfoBySym.end() && uit->second.kind == CellKind::UnionCompact &&
                            !em_.constCellBySym.count(ukey) && !em_.ssaForwardBySym.count(ukey)) {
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
                                const std::string tagp = em_.fresh();
                                em_.line(tagp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 " + std::to_string(payload));
                                const std::string tagb = em_.fresh();
                                em_.line(tagb + " = load i8, ptr " + tagp);
                                const std::string isStr = em_.fresh();
                                em_.line(isStr + " = icmp eq i8 " + tagb + ", 5");
                                const std::string Lstr = em_.freshLabel(), Lnone = em_.freshLabel(), Ljoin = em_.freshLabel();
                                const std::string Ltest = em_.freshLabel(), Lint = em_.freshLabel();
                                if (hasI) {
                                    em_.brIf(isStr, Lstr, Ltest);
                                    em_.block(Ltest);
                                    const std::string isInt = em_.fresh();
                                    em_.line(isInt + " = icmp eq i8 " + tagb + ", 3");
                                    em_.brIf(isInt, Lint, Lnone);
                                } else em_.brIf(isStr, Lstr, Lnone);
                                em_.block(Lstr);
                                const std::string gp = em_.fresh();
                                em_.line(gp + " = getelementptr inbounds i8, ptr " + uptr + ", i64 0");
                                const auto cl = em_.cellLen.find(uptr);
                                const auto cls = em_.cellStrLen.find(uptr);
                                const std::string slen = cl != em_.cellLen.end() ? std::to_string(cl->second)
                                    : (cls != em_.cellStrLen.end() ? std::to_string(cls->second) : em_.lenUndecidable());
                                OutEmitter(em_).emitOutBytes(gp, slen);
                                em_.br(Ljoin);
                                if (hasI) {
                                    em_.block(Lint);
                                    const std::string iv = em_.fresh();
                                    em_.line(iv + " = load i64, ptr " + uptr);
                                    emitI64Decimal(iv, Ljoin);  // 寄存器打包直发：出口即 Ljoin（汇合块由外层开启）
                                }
                                em_.block(Lnone);
                                const std::string ngp = em_.fresh();
                                em_.line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                OutEmitter(em_).emitOutBytes(ngp, "4");
                                em_.br(Ljoin);
                                em_.block(Ljoin);
                                OutEmitter(em_).emitOutTextChunk("\n");
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintSingleInt(const Stmt& s) {
            // typed print(单类型整数): 按操作数自身宽度读格/取 SSA 值，本宽位数循环打十进制
            // （寄存器除数循环先定最高位十进制倍数再逐位取商），不升宽不回截;
            // 数字寄存器直存缓冲槽位, 换行同缓冲（循环外单次输出, 循环内零输出）。
            // int-128 打印需 __udivti3 运行时（链接行不带），维持 print-dyn 桩，与 i128 除法同口径
            if (s.expr >= 0 && s.expr < (int)em_.pf->exprs.size() && parseTypeName(em_.singleTypeOf(s.expr)).kind == TKind::Int) {
                const Expr& pie = em_.pf->exprs[(size_t)s.expr];
                std::string iv, ivTy;
                if (pie.kind == ExprKind::Name) {
                    const std::string iptr = ValueEmitter(em_).addrOfName(pie);
                    KindsEmitter(em_).computeKinds();
                    const auto iit = (!iptr.empty() && iptr[0] == '@')
                        ? em_.cellInfoBySym.find(em_.stripCopySuffix(iptr.substr(1))) : em_.cellInfoBySym.end();
                    const std::string ikey = iptr.empty() ? std::string() : em_.stripCopySuffix(iptr.substr(1));
                    const auto fwdIt = em_.ssaForwardBySym.find(ikey);
                    const bool fwdNativeInt = fwdIt != em_.ssaForwardBySym.end() &&
                        (fwdIt->second.ty == "i32" || fwdIt->second.ty == "i64") && !fwdIt->second.v.empty();
                    const bool cellInt = iit != em_.cellInfoBySym.end() &&
                        (iit->second.kind == CellKind::I32 || iit->second.kind == CellKind::I64);
                    if (fwdNativeInt && fwdIt->second.modBound >= 1 && (fwdIt->second.modBound <= 100000000 ||
                        (fwdIt->second.ivKnown && fwdIt->second.ivLo >= 0 && fwdIt->second.modBound <= 10000000000000000LL))) {
                        const std::string LdoneP2 = em_.freshLabel();
                        if (fwdIt->second.modBound > 100000000)
                            emitDecimalSmallDual(fwdIt->second.v, fwdIt->second.ty, fwdIt->second.modBound, fwdIt->second.ivLo, LdoneP2, true);  // 双寄存器档直打
                        else
                            emitDecimalSmall(fwdIt->second.v, fwdIt->second.ty, fwdIt->second.modBound, LdoneP2, true);  // 界归约小整数直打
                        em_.block(LdoneP2);
                        return true;
                    }
                    if (fwdNativeInt && fwdIt->second.absBound >= 1 && fwdIt->second.absBound <= 99999999) {
                        const std::string LdonePS = em_.freshLabel();
                        emitDecimalSmallSigned(fwdIt->second.v, fwdIt->second.ty, fwdIt->second.absBound, LdonePS, true);  // 有符号窄界直打
                        em_.block(LdonePS);
                        return true;
                    }
                    if (cellInt &&
                        !em_.constCellBySym.count(ikey) && (!em_.ssaForwardBySym.count(ikey) || fwdNativeInt)) { // 格须实际存在（常量已消除名不进此路）
                        if (fwdNativeInt) { iv = fwdIt->second.v; ivTy = fwdIt->second.ty; }
                        else { iv = em_.fresh(); ivTy = KindsEmitter(em_).tyForInfo(iit->second); em_.line(iv + " = load " + ivTy + ", ptr " + iptr); }
                    }
                }
                if (iv.empty()) {
                    // 非格名/非常量名: 表达式原生 SSA 值直打 (运算/调用/random 等), 类型编译期定死 int-64
                    TVal tvv = ValueEmitter(em_).emitValueT(s.expr);
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty() &&
                        tvv.modBound >= 1 && (tvv.modBound <= 100000000 ||
                        (tvv.ivKnown && tvv.ivLo >= 0 && tvv.modBound <= 10000000000000000LL))) {
                        const std::string LdoneP3 = em_.freshLabel();
                        if (tvv.modBound > 100000000)
                            emitDecimalSmallDual(tvv.v, tvv.ty, tvv.modBound, tvv.ivLo, LdoneP3, true);  // 双寄存器档直打
                        else
                            emitDecimalSmall(tvv.v, tvv.ty, tvv.modBound, LdoneP3, true);  // 界归约小整数直打（random/取模结果）
                        em_.block(LdoneP3);
                        return true;
                    }
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty() &&
                        tvv.absBound >= 1 && tvv.absBound <= 99999999) {
                        const std::string LdoneP3S = em_.freshLabel();
                        emitDecimalSmallSigned(tvv.v, tvv.ty, tvv.absBound, LdoneP3S, true);  // 有符号窄界直打（表达式值）
                        em_.block(LdoneP3S);
                        return true;
                    }
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty()) { iv = tvv.v; ivTy = tvv.ty; }
                }
                if (!iv.empty()) {
                    const std::string LdoneP = em_.freshLabel();
                    emitDecimalPacked(iv, ivTy, LdoneP, true);  // 寄存器打包直发（数字寄存器拼装、整字直存缓冲、换行同批）
                    em_.block(LdoneP);
                    return true;
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintBool(const Stmt& s) {
            if (s.expr >= 0 && s.expr < (int)em_.pf->exprs.size() && em_.singleTypeOf(s.expr) == "bool") {
                // typed print(原生 bool): 动态值经寄存器立即数 select 整行直打（零分支/零全局常量）
                TVal tvb = ValueEmitter(em_).emitValueT(s.expr);
                if (tvb.ty == "i1" && !tvb.v.empty() && tvb.v[0] == '%') {
                    // 动态 bool 无分支直打：真值/假值整行文本（含换行）打包立即数经 select 选定后一次定宽存储，
                    // 长度同步 select（5/6）。送货协议与 emitDecimalSmall 同口径：符号游标可证明容纳时免
                    // load/容量判定（shi+6+8<=65536 定宽过冲余量），否则容量判定+慢路 outflush 后落位。
                    // 常量 bool（v 为 true/false 字面量）不走此路，仍由下方分支路处理。
                    const std::string wordB = em_.fresh(), lenB = em_.fresh();
                    em_.line(wordB + " = select i1 " + tvb.v + ", i64 44651868788, i64 11430844457318");  // true/false packed with newline (little-endian)
                    em_.line(lenB + " = select i1 " + tvb.v + ", i64 5, i64 6");
                    const std::string lenTot = lenB;
                    const long long symWorstS = 6;
                    const long long symBestS = 5;
                    const std::string LdoneB = em_.freshLabel();
            std::string base;
            bool symFastS = false;
            {
                std::string sc; long long slo = 0, shi = 0;
                if (!em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + symWorstS + 8 <= 65536) {
                    symFastS = true;
                    base = sc;
                    em_.outSymGuard = true;
                } else {
                    if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }
                    const std::string cur = em_.fresh(), sum = em_.fresh(), sum2 = em_.fresh(), fits = em_.fresh();
                    em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    em_.line(sum + " = add nsw i64 " + cur + ", " + lenTot);
                    em_.line(sum2 + " = add nsw i64 " + sum + ", 8");
                    em_.line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                    const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ldeliver = em_.freshLabel();
                    em_.brIf(fits, Lfast, Lslow);
                    em_.block(Lfast);
                    em_.br(Ldeliver);
                    em_.block(Lslow);
                    em_.line("call void @rp.rt.outflush()");
                    em_.br(Ldeliver);
                    em_.block(Ldeliver);
                    base = em_.fresh();
                    em_.line(base + " = phi i64 [ " + cur + ", %" + Lfast + " ], [ 0, %" + Lslow + " ]");
                }
            }
                    const std::string gpB = em_.fresh();
                    em_.line(gpB + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + base);
                    em_.line("store i64 " + wordB + ", ptr " + gpB + ", align 1");
                    const std::string newCur = em_.fresh();
                    em_.line(newCur + " = add nsw i64 " + base + ", " + lenTot);
                    if (symFastS) {
                        em_.br(LdoneB);  // 守卫内终止（同 emitDecimalSmall 登记口径）：出口块唯一前驱即本块
                        em_.outSymGuard = false;
                        em_.outSymCommit(newCur, symBestS, symWorstS);
                        em_.outSymDom = {LdoneB};
                        em_.block(LdoneB);
                        return true;
                    }
                    em_.line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
                    return true;
                }
                if (tvb.ty == "i1" && !tvb.v.empty()) {
                    const std::string Lt = em_.freshLabel(), Lf = em_.freshLabel(), Lj = em_.freshLabel();
                    em_.brIf(tvb.v, Lt, Lf);
                    em_.block(Lt);
                    { const std::string gp = em_.fresh(); em_.line(gp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.true, i64 0, i64 0"); OutEmitter(em_).emitOutBytes(gp, "4"); }
                    em_.br(Lj);
                    em_.block(Lf);
                    { const std::string gp = em_.fresh(); em_.line(gp + " = getelementptr inbounds [5 x i8], ptr @.rp.s.false, i64 0, i64 0"); OutEmitter(em_).emitOutBytes(gp, "5"); }
                    em_.br(Lj);
                    em_.block(Lj);
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
            }
            return false;
        }

        bool PrintEmitter::emitPrintKnownFloat(const Stmt& s) {
            if (s.expr >= 0 && s.expr < (int)em_.pf->exprs.size() && em_.singleTypeOf(s.expr) == "float-64") {
                // typed print(编译期已知 float-64):
                // 立即数分支: 字面量/常量格/立即数折叠表达式的值是立即数文本, 解析后按规范
                // 最短往返写法（formatDoubleDisplay）逐字符立即数直发 + 换行（零堆/静态,
                // 如 print 3.5、print 7/2）。
                // 缩放分支（优先）: 带整数缩放事实（fint）且准入时整数部数字包 + 小数后缀
                // select 包在 32B 栈缓冲拼行直发（值恰为源整数 * 2^exp2，十进制精确展开与
                // %.15g 定点形一致，零 libc 调用）。
                // 运行时分支: 其余 SSA double 值落 32B 栈缓冲, 以运行时 snprintf 按 %.15g 写出,
                // strtod 往返与原值不相等时改 %.17g 重写（与 formatDoubleDisplay 同口径:
                // inf/nan 往返必不等、同样复写 %.17g, 结果不变）; 串内无 '.'/'e'/'E'/'i'/'n'
                // 时补 ".0"（整数形）, 再经 emitOutBytes 动态追加 + 换行。snprintf/strtod
                // 声明与 %.15g/%.17g 格式串由运行时基座既有文本提供（按需收集随引用保留）,
                // 调用点不新增运行时函数定义。
                TVal tvf = ValueEmitter(em_).emitValueT(s.expr);
                if (tvf.ty == "double" && !tvf.v.empty() && tvf.v[0] != '%') {
                    char* endp = nullptr;
                    const double fv = std::strtod(tvf.v.c_str(), &endp);
                    if (endp == tvf.v.c_str() + tvf.v.size()) {
                        const std::string text = formatDoubleDisplay(fv);
                        OutEmitter(em_).emitOutTextChunk(text + "\n");
                        return true;
                    }
                }
                if (tvf.ty == "double" && !tvf.v.empty() && tvf.v[0] == '%' && tvf.fintKnown &&
                    fintFactUsable(tvf.fintLo, tvf.fintHi, tvf.fintExp2)) {
                    std::string word, word2, lenNum, storeTy, sufWord, sufLen;
                    computeScaledFloatPayload(tvf.fintSrc, tvf.fintSrcTy, tvf.fintLo, tvf.fintHi, tvf.fintExp2,
                                              word, word2, lenNum, storeTy, sufWord, sufLen);
                    const std::string buf = em_.fresh();
                    em_.line(buf + " = alloca [32 x i8]");
                    const std::string bufp = em_.fresh();
                    em_.line(bufp + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 0");
                    // 整行最坏长<=8 且单字整数部时与融合送货同口径合并单存（词高位恒零|后缀左移）
                    const bool mergeOne = word2.empty() &&
                        tierDigitsOfBound(fintQBound(tvf.fintHi, tvf.fintExp2)) + fintSufMax(tvf.fintExp2) <= 8;
                    if (mergeOne) {
                        long long lv0 = 0;
                        std::string amt;
                        if (!lenNum.empty() && lenNum.find_first_not_of("0123456789") == std::string::npos) {
                            lv0 = std::stoll(lenNum);
                            amt = std::to_string(lv0 * 8);
                        } else { amt = em_.fresh(); em_.line(amt + " = shl i64 " + lenNum + ", 3"); }
                        const std::string shSuf = em_.fresh();
                        em_.line(shSuf + " = shl i64 " + sufWord + ", " + amt);
                        const std::string fullW = em_.fresh();
                        em_.line(fullW + " = or i64 " + word + ", " + shSuf);
                        em_.line("store i64 " + fullW + ", ptr " + bufp + ", align 1");
                    } else {
                        em_.line("store i64 " + word + ", ptr " + bufp + ", align 1");
                        if (!word2.empty()) {
                            const std::string bp2 = em_.fresh();
                            em_.line(bp2 + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 8");
                            em_.line("store i64 " + word2 + ", ptr " + bp2 + ", align 1");
                        }
                        const std::string bpS = em_.fresh();
                        em_.line(bpS + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 " + lenNum);
                        em_.line("store i64 " + sufWord + ", ptr " + bpS + ", align 1");
                    }
                    const std::string tot = em_.fresh();
                    em_.line(tot + " = add nsw i64 " + lenNum + ", " + sufLen);
                    OutEmitter(em_).emitOutBytes(bufp, tot);
                    return true;
                }
                if (tvf.ty == "double" && !tvf.v.empty() && tvf.v[0] == '%') {
                    const std::string buf = em_.fresh();
                    em_.line(buf + " = alloca [32 x i8]");
                    const std::string bufp = em_.fresh();
                    em_.line(bufp + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 0");
                    const std::string lenSlot = em_.fresh();
                    em_.line(lenSlot + " = alloca i64");
                    const std::string n15 = em_.fresh();
                    em_.line(n15 + " = call i32 (ptr, i64, ptr, ...) @snprintf(ptr " + bufp + ", i64 32, ptr @.rp.s.fmt.g15, double " + tvf.v + ")");
                    const std::string l15 = em_.fresh();
                    em_.line(l15 + " = sext i32 " + n15 + " to i64");
                    em_.line("store i64 " + l15 + ", ptr " + lenSlot);
                    const std::string back = em_.fresh();
                    em_.line(back + " = call double @strtod(ptr " + bufp + ", ptr null)");
                    const std::string eq = em_.fresh();
                    em_.line(eq + " = fcmp oeq double " + back + ", " + tvf.v);
                    const std::string Lredo = em_.freshLabel(), Luse = em_.freshLabel();
                    em_.brIf(eq, Luse, Lredo);
                    em_.block(Lredo);
                    const std::string n17 = em_.fresh();
                    em_.line(n17 + " = call i32 (ptr, i64, ptr, ...) @snprintf(ptr " + bufp + ", i64 32, ptr @.rp.s.fmt.g17, double " + tvf.v + ")");
                    const std::string l17 = em_.fresh();
                    em_.line(l17 + " = sext i32 " + n17 + " to i64");
                    em_.line("store i64 " + l17 + ", ptr " + lenSlot);
                    em_.br(Luse);
                    em_.block(Luse);
                    const std::string len = em_.fresh();
                    em_.line(len + " = load i64, ptr " + lenSlot);
                    // 扫描缓冲串: 线性查找 '.'/'e'/'E'/'i'/'n'（判据同 formatDoubleDisplay 末尾的 find_first_of）
                    const std::string iSlot = em_.fresh(), hasSlot = em_.fresh();
                    em_.line(iSlot + " = alloca i64");
                    em_.line(hasSlot + " = alloca i64");
                    em_.line("store i64 0, ptr " + iSlot);
                    em_.line("store i64 0, ptr " + hasSlot);
                    const std::string Lh = em_.freshLabel(), Lb = em_.freshLabel(), Lhas = em_.freshLabel(), Lnext = em_.freshLabel(), LscanDone = em_.freshLabel();
                    em_.br(Lh);
                    em_.block(Lh);
                    const std::string iv = em_.fresh();
                    em_.line(iv + " = load i64, ptr " + iSlot);
                    const std::string lend = em_.fresh();
                    em_.line(lend + " = icmp uge i64 " + iv + ", " + len);
                    em_.brIf(lend, LscanDone, Lb);
                    em_.block(Lb);
                    const std::string bp = em_.fresh();
                    em_.line(bp + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 " + iv);
                    const std::string ch = em_.fresh();
                    em_.line(ch + " = load i8, ptr " + bp + ", align 1");
                    std::string sp;
                    const long long spChars[5] = {'.', 'e', 'E', 'i', 'n'};
                    for (int ci = 0; ci < 5; ++ci) {
                        const std::string ce = em_.fresh();
                        em_.line(ce + " = icmp eq i8 " + ch + ", " + std::to_string(spChars[ci]));
                        if (sp.empty()) sp = ce;
                        else {
                            const std::string orv = em_.fresh();
                            em_.line(orv + " = or i1 " + sp + ", " + ce);
                            sp = orv;
                        }
                    }
                    em_.brIf(sp, Lhas, Lnext);
                    em_.block(Lhas);
                    em_.line("store i64 1, ptr " + hasSlot);
                    em_.br(LscanDone);
                    em_.block(Lnext);
                    const std::string iv2 = em_.fresh();
                    em_.line(iv2 + " = load i64, ptr " + iSlot);
                    const std::string iv3 = em_.fresh();
                    em_.line(iv3 + " = add nsw i64 " + iv2 + ", 1");
                    em_.line("store i64 " + iv3 + ", ptr " + iSlot);
                    em_.br(Lh);
                    em_.block(LscanDone);
                    const std::string has = em_.fresh();
                    em_.line(has + " = load i64, ptr " + hasSlot);
                    const std::string nohas = em_.fresh();
                    em_.line(nohas + " = icmp eq i64 " + has + ", 0");
                    const std::string Lapp = em_.freshLabel(), Ldone = em_.freshLabel();
                    em_.brIf(nohas, Lapp, Ldone);
                    em_.block(Lapp);
                    const std::string bp1 = em_.fresh();
                    em_.line(bp1 + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 " + len);
                    em_.line("store i8 46, ptr " + bp1 + ", align 1");
                    const std::string len1 = em_.fresh();
                    em_.line(len1 + " = add nsw i64 " + len + ", 1");
                    const std::string bp2 = em_.fresh();
                    em_.line(bp2 + " = getelementptr inbounds [32 x i8], ptr " + buf + ", i64 0, i64 " + len1);
                    em_.line("store i8 48, ptr " + bp2 + ", align 1");
                    const std::string len2 = em_.fresh();
                    em_.line(len2 + " = add nsw i64 " + len + ", 2");
                    em_.line("store i64 " + len2 + ", ptr " + lenSlot);
                    em_.br(Ldone);
                    em_.block(Ldone);
                    const std::string lenF = em_.fresh();
                    em_.line(lenF + " = load i64, ptr " + lenSlot);
                    OutEmitter(em_).emitOutBytes(bufp, lenF);
                    OutEmitter(em_).emitOutTextChunk("\n");
                    return true;
                }
            }
            return false;
        }


        int PrintEmitter::regTagPrintRun(int i, int e, std::string& keyOut) {
            const auto keyOfPrint = [&](int si) -> std::string {
                const Stmt& st = em_.pf->stmts[(size_t)si];
                if (st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)em_.pf->exprs.size()) return "";
                const Expr& pe = em_.pf->exprs[(size_t)st.expr];
                if (pe.kind != ExprKind::Name) return "";
                { TVal ovr; if (em_.inlineParamOf(pe, ovr)) return ""; }  // 内联形参无格键、快检跳过（addrOfName 空槽会污染 %scr）
                const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                if (ptr.empty() || ptr[0] != '@') return "";
                const std::string key = em_.stripCopySuffix(ptr.substr(1));
                if (!em_.regTagOptions.count(key) || !em_.regTagBySym.count(key)) return "";
                return key;
            };
            const std::string k0 = keyOfPrint(i);
            if (k0.empty()) return 0;
            int run = 1;
            for (int j = i + 1; j < e && j < (int)em_.pf->stmts.size(); ++j) {
                if (rp::modules::stmtSpanEnd(em_.pf->stmts, j) != j + 1) break;  // 仅单语句跨度的直属 PrintStmt 可连折
                if (keyOfPrint(j) != k0) break;
                ++run;
            }
            if (run < 2) return 0;
            keyOut = k0;
            return run;
        }

        void PrintEmitter::emitPrintRegTagRun(const std::string& key, int count) {
            // 寄存器 tag 连打分派（与 PrintStmt 单次分派同形）：tag 只判一次，各选项块内值连打 count 遍（每遍带换行）
            if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // 分派块内送货自全局起算（switch 多路汇合不沿用符号）
            const auto& opts = em_.regTagOptions[key];
            const std::string tagv = em_.regTagBySym[key];
            const std::string pvI = em_.regPayloadBySym.count(key) ? em_.regPayloadBySym[key] : "0";  // kind3 int 载荷寄存器
            const std::string Ljoin = em_.freshLabel(), Ldef = em_.freshLabel();
            std::vector<std::string> optL(opts.size());
            for (auto& x : optL) x = em_.freshLabel();
            em_.line("switch i64 " + tagv + ", label %" + Ldef + " [");
            for (size_t oi = 0; oi < opts.size(); ++oi)
                em_.line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
            em_.line("]");
            const auto emitOnce = [&](const RegTagOption& op) {
                if (op.kind == 1) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, op.text, false);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    OutEmitter(em_).emitOutBytes(gp, std::to_string(op.text.size()));
                } else if (op.kind == 2) {
                    OutEmitter(em_).emitOutTextChunk(op.text);
                } else if (op.kind == 3) {
                    const std::string Lcont = em_.freshLabel();
                    emitI64Decimal(pvI, Lcont, true);
                    em_.block(Lcont);  // 换行已随打包送货落位，下一遍连打在出口块继续
                } else {
                    const std::string ngp = em_.fresh();
                    em_.line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                    OutEmitter(em_).emitOutBytes(ngp, "4");
                }
                if (op.kind != 3) OutEmitter(em_).emitOutTextChunk("\n");  // kind3 换行已并入打包送货
            };
            for (size_t oi = 0; oi < opts.size(); ++oi) {
                em_.block(optL[oi]);
                for (int k = 0; k < count; ++k) emitOnce(opts[oi]);
                em_.br(Ljoin);
            }
            em_.block(Ldef);
            { const RegTagOption noneOpt{0, ""};
              for (int k = 0; k < count; ++k) emitOnce(noneOpt); }
            em_.br(Ljoin);
            em_.block(Ljoin);
        }
    }  // namespace detail
}  // namespace rp::cli
