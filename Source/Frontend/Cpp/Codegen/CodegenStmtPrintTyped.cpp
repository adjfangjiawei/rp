#include "CodegenEmitter.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>
#include <climits>
#include <cmath>

// Emitter 方法定义：语句发射（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {



        namespace {
            // 编译期可确定打印值：字面量/常量格/纯常量运算（无调用、无箭头副作用）。
            // kind: 1 int（intText 显示文本 + fits 时 iv 可运算）/ 2 float / 3 bool / 4 string
            struct KnownPrintVal {
                int kind = 0;
                long long iv = 0;
                bool intFits = false;
                std::string intText;
                double fv = 0.0;
                bool bv = false;
                std::string sv;
            };

            bool parseKnownI64(const std::string& txt, long long& out) {
                if (txt.empty()) return false;
                size_t i = 0;
                bool neg = false;
                if (txt[0] == '-') { neg = true; i = 1; }
                if (i >= txt.size()) return false;
                const unsigned long long limit = neg ? (unsigned long long)LLONG_MAX + 1ULL : (unsigned long long)LLONG_MAX;
                unsigned __int128 mag = 0;
                for (; i < txt.size(); ++i) {
                    if (txt[i] < '0' || txt[i] > '9') return false;
                    mag = mag * 10 + (unsigned)(txt[i] - '0');
                    if (mag > limit) return false;
                }
                if (neg) out = (mag == (unsigned long long)LLONG_MAX + 1ULL) ? LLONG_MIN : -(long long)mag;
                else out = (long long)mag;
                return true;
            }

            bool knownSetInt(KnownPrintVal& out, __int128 v) {
                if (v < (__int128)LLONG_MIN || v > (__int128)LLONG_MAX) return false;
                out.kind = 1;
                out.iv = (long long)v;
                out.intFits = true;
                out.intText = std::to_string(out.iv);
                return true;
            }

            bool knownToDouble(const KnownPrintVal& v, double& d) {
                if (v.kind == 1 && v.intFits) { d = (double)v.iv; return true; }
                if (v.kind == 2) { d = v.fv; return true; }
                return false;
            }

            bool evalKnownPrint(Emitter& em, int ei, int depth, KnownPrintVal& out) {
                if (ei < 0 || ei >= (int)em.pf->exprs.size() || depth > 100) return false;
                const Expr& e = em.pf->exprs[(size_t)ei];
                if (e.kind == ExprKind::Literal || (e.kind == ExprKind::Call && e.foldedBasic)) {
                    switch (e.basicKind) {
                        case BasicKind::Int:
                            out.kind = 1; out.intText = e.intText;
                            out.intFits = parseKnownI64(e.intText, out.iv);
                            return true;
                        case BasicKind::Float: out.kind = 2; out.fv = e.floatValue; return true;
                        case BasicKind::Bool: out.kind = 3; out.bv = e.boolValue; return true;
                        case BasicKind::String: out.kind = 4; out.sv = e.textValue; return true;
                        default: return false;
                    }
                }
                if (e.kind == ExprKind::Name) {
                    const std::string ptr = em.addrOfName(e);
                    if (!ptr.empty() && ptr[0] == '@') {
                        em.computeKinds();
                        const auto it = em.constCellBySym.find(Emitter::stripCopySuffix(ptr.substr(1)));
                        if (it != em.constCellBySym.end()) {
                            const Emitter::ConstCellVal& c = it->second;
                            switch (c.bk) {
                                case BasicKind::Int:
                                    out.kind = 1; out.intText = c.intText;
                                    out.intFits = parseKnownI64(c.intText, out.iv);
                                    return true;
                                case BasicKind::Float: out.kind = 2; out.fv = c.floatValue; return true;
                                case BasicKind::Bool: out.kind = 3; out.bv = c.boolValue; return true;
                                case BasicKind::String: out.kind = 4; out.sv = c.text; return true;
                                default: return false;
                            }
                        }
                        return false;
                    }
                    const auto rk = resolveName(e, em.fileId);
                    if (!rk.second.empty()) {
                        const auto it = em.constIntByKey.find(rk.second);
                        if (it != em.constIntByKey.end()) {
                            out.kind = 1; out.iv = it->second; out.intFits = true;
                            out.intText = std::to_string(out.iv);
                            return true;
                        }
                    }
                    return false;
                }
                if (e.kind == ExprKind::Unary) {
                    KnownPrintVal a;
                    if (!evalKnownPrint(em, e.a, depth + 1, a)) return false;
                    const UnOp op = (UnOp)e.op;
                    if (op == UnOp::Not && a.kind == 3) { out.kind = 3; out.bv = !a.bv; return true; }
                    if (op == UnOp::Neg && a.kind == 1 && a.intFits) return knownSetInt(out, -(__int128)a.iv);
                    if (op == UnOp::Neg && a.kind == 2) { out.kind = 2; out.fv = -a.fv; return true; }
                    return false;
                }
                if (e.kind == ExprKind::Binary) {
                    const BinOp op = (BinOp)e.op;
                    KnownPrintVal a, b;
                    if (!evalKnownPrint(em, e.a, depth + 1, a)) return false;
                    long long shiftCnt = 1;
                    const bool isShift = (op == BinOp::ShiftL || op == BinOp::ShiftR);
                    if (isShift && e.b < 0) {
                        // 无右操作数形态：默认移 1 位
                    } else {
                        if (!evalKnownPrint(em, e.b, depth + 1, b)) return false;
                        if (isShift) {
                            if (b.kind != 1 || !b.intFits || b.iv < 0 || b.iv > 62) return false;
                            shiftCnt = b.iv;
                        }
                    }
                    double da = 0.0, db = 0.0;
                    const bool bothInt = a.kind == 1 && a.intFits && b.kind == 1 && b.intFits;
                    switch (op) {
                        case BinOp::Add:
                            if (a.kind == 4 && b.kind == 4) { out.kind = 4; out.sv = a.sv + b.sv; return true; }
                            if (bothInt) return knownSetInt(out, (__int128)a.iv + b.iv);
                            if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da + db; return true; }
                            return false;
                        case BinOp::Sub:
                            if (bothInt) return knownSetInt(out, (__int128)a.iv - b.iv);
                            if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da - db; return true; }
                            return false;
                        case BinOp::Mul:
                            if (bothInt) return knownSetInt(out, (__int128)a.iv * b.iv);
                            if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = da * db; return true; }
                            return false;
                        case BinOp::DivReal:
                            if (knownToDouble(a, da) && knownToDouble(b, db) && db != 0.0) { out.kind = 2; out.fv = da / db; return true; }
                            return false;
                        case BinOp::DivInt:
                            if (bothInt && b.iv != 0 && !(a.iv == LLONG_MIN && b.iv == -1)) return knownSetInt(out, (__int128)(a.iv / b.iv));
                            return false;
                        case BinOp::Mod:
                            if (bothInt && b.iv != 0 && !(a.iv == LLONG_MIN && b.iv == -1)) return knownSetInt(out, (__int128)(a.iv % b.iv));
                            return false;
                        case BinOp::Pow:
                            if (bothInt && b.iv >= 0) {
                                if (b.iv > 64 && a.iv != 0 && a.iv != 1 && a.iv != -1) return false;
                                __int128 r = 1;
                                for (long long i = 0; i < b.iv; ++i) {
                                    r *= (__int128)a.iv;
                                    if (r < (__int128)LLONG_MIN || r > (__int128)LLONG_MAX) return false;
                                }
                                return knownSetInt(out, r);
                            }
                            if (knownToDouble(a, da) && knownToDouble(b, db)) { out.kind = 2; out.fv = std::pow(da, db); return true; }
                            return false;
                        case BinOp::ShiftL:
                            if (a.kind == 1 && a.intFits) return knownSetInt(out, (__int128)a.iv * ((__int128)1 << (unsigned)shiftCnt));
                            return false;
                        case BinOp::ShiftR:
                            if (a.kind == 1 && a.intFits) return knownSetInt(out, (__int128)(a.iv >> (unsigned)shiftCnt));
                            return false;
                        case BinOp::And:
                            if (a.kind == 3 && b.kind == 3) { out.kind = 3; out.bv = a.bv && b.bv; return true; }
                            return false;
                        case BinOp::Or:
                            if (a.kind == 3 && b.kind == 3) { out.kind = 3; out.bv = a.bv || b.bv; return true; }
                            return false;
                        default: return false;
                    }
                }
                if (e.kind == ExprKind::Compare) {
                    if (e.args.size() < 2 || e.ops.size() != e.args.size() - 1) return false;
                    std::vector<KnownPrintVal> vs;
                    for (const int ai : e.args) {
                        KnownPrintVal v;
                        if (!evalKnownPrint(em, ai, depth + 1, v)) return false;
                        vs.push_back(v);
                    }
                    bool all = true;
                    for (size_t i = 0; i + 1 < vs.size(); ++i) {
                        const KnownPrintVal& x = vs[i];
                        const KnownPrintVal& y = vs[i + 1];
                        const CmpOp cop = (CmpOp)e.ops[i];
                        bool r = false;
                        double dx = 0.0, dy = 0.0;
                        if (knownToDouble(x, dx) && knownToDouble(y, dy) && (x.kind == 1 || x.kind == 2) && (y.kind == 1 || y.kind == 2)) {
                            const bool bothFitInt = x.kind == 1 && x.intFits && y.kind == 1 && y.intFits;
                            const int cmp = bothFitInt ? (x.iv < y.iv ? -1 : (x.iv > y.iv ? 1 : 0))
                                                       : (dx < dy ? -1 : (dx > dy ? 1 : 0));
                            // NaN 参与任一比较为假（IEEE 口径，与 IR fcmp 的默认假一致近似）
                            const bool nanCmp = bothFitInt ? false : (dx != dx || dy != dy);
                            if (nanCmp) r = false;
                            else switch (cop) {
                                case CmpOp::Eq: r = cmp == 0; break;
                                case CmpOp::Ne: r = cmp != 0; break;
                                case CmpOp::Lt: r = cmp < 0; break;
                                case CmpOp::Gt: r = cmp > 0; break;
                                case CmpOp::Le: r = cmp <= 0; break;
                                case CmpOp::Ge: r = cmp >= 0; break;
                            }
                        } else if (x.kind == 4 && y.kind == 4) {
                            const int cmp = x.sv.compare(y.sv);
                            switch (cop) {
                                case CmpOp::Eq: r = cmp == 0; break;
                                case CmpOp::Ne: r = cmp != 0; break;
                                case CmpOp::Lt: r = cmp < 0; break;
                                case CmpOp::Gt: r = cmp > 0; break;
                                case CmpOp::Le: r = cmp <= 0; break;
                                case CmpOp::Ge: r = cmp >= 0; break;
                            }
                        } else if (x.kind == 3 && y.kind == 3 && (cop == CmpOp::Eq || cop == CmpOp::Ne)) {
                            r = (cop == CmpOp::Eq) ? (x.bv == y.bv) : (x.bv != y.bv);
                        } else return false;
                        if (!r) all = false;
                    }
                    out.kind = 3; out.bv = all;
                    return true;
                }
                return false;
            }
        }

        bool Emitter::emitPrintKnownText(const Stmt& s) {
            // 编译期可确定输出（字面量/常量格/纯常量运算）：文本与长度在编译期定死，
            // 经 emitOutTextChunk 整段直发——光标编译期已知时连判定分支一并消失（恶性逐字节形态
            // emitOutAppendI8 每字节一次满 65536 判定、后端尾复制整份后续代码，根除于此）。
            if (s.expr < 0 || s.expr >= (int)pf->exprs.size()) return false;
            KnownPrintVal v;
            if (!evalKnownPrint(*this, s.expr, 0, v)) return false;
            std::string text;
            switch (v.kind) {
                case 1: text = v.intText; break;
                case 2: text = formatDoubleDisplay(v.fv); break;
                case 3: text = v.bv ? "true" : "false"; break;
                case 4: text = v.sv; break;
                default: return false;
            }
            emitOutTextChunk(text + "\n");
            return true;
        }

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
                if (tv.litTextKnown && tv.lenVal == std::to_string(tv.litText.size())) {
                    // 已知字面量字符串：整段走文本块合并器（与相邻静态输出拼接一次落位；零 extractvalue、零 memcpy）
                    emitOutTextChunk(tv.litText + "\n");
                    return true;
                }
                if (!tv.lenVal.empty()) {
                    const std::string pp = extractField("%rp.Str", tv.v, 0);
                    emitOutBytes(pp, tv.lenVal);  // <=4096B memcpy 入全缓冲、>4096B writev 直通，统一架构
                    emitOutTextChunk("\n");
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
                                fit->second.modBound >= 1 && fit->second.modBound <= 100000000) {
                                // 运行期小整数直打：值已界归约 <10000，两/四位数拆分一次送货（零通用 SWAR 长链）
                                const std::string LdoneS = freshLabel();
                                emitDecimalSmall(fit->second.v, "i64", fit->second.modBound, LdoneS, true);
                                block(LdoneS);
                                return true;
                            }
                        }
                    }
                }
                if (!dec.empty()) {
                    emitOutTextChunk(dec + "\n");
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
                            if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }  // switch 多路分派前同步全局游标（各选项自全局起算）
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
                                    emitOutTextChunk(op.text);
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
                            emitOutTextChunk("\n");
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
                                    const std::string iv = fresh();
                                    line(iv + " = load i64, ptr " + uptr);
                                    emitI64Decimal(iv, Ljoin);  // 寄存器打包直发：出口即 Ljoin（汇合块由外层开启）
                                }
                                block(Lnone);
                                const std::string ngp = fresh();
                                line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                                emitOutBytes(ngp, "4");
                                br(Ljoin);
                                block(Ljoin);
                                emitOutTextChunk("\n");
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
                    if (fwdNativeInt && fwdIt->second.modBound >= 1 && fwdIt->second.modBound <= 100000000) {
                        const std::string LdoneP2 = freshLabel();
                        emitDecimalSmall(fwdIt->second.v, fwdIt->second.ty, fwdIt->second.modBound, LdoneP2, true);  // 界归约小整数直打
                        block(LdoneP2);
                        return true;
                    }
                    if (cellInt &&
                        !constCellBySym.count(ikey) && (!ssaForwardBySym.count(ikey) || fwdNativeInt)) { // 格须实际存在（常量已消除名不进此路）
                        if (fwdNativeInt) { iv = fwdIt->second.v; ivTy = fwdIt->second.ty; }
                        else { iv = fresh(); ivTy = tyForInfo(iit->second); line(iv + " = load " + ivTy + ", ptr " + iptr); }
                    }
                }
                if (iv.empty()) {
                    // 非格名/非常量名: 表达式原生 SSA 值直打 (运算/调用/random 等), 类型编译期定死 int-64
                    TVal tvv = emitValueT(s.expr);
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty() &&
                        tvv.modBound >= 1 && tvv.modBound <= 100000000) {
                        const std::string LdoneP3 = freshLabel();
                        emitDecimalSmall(tvv.v, tvv.ty, tvv.modBound, LdoneP3, true);  // 界归约小整数直打（random/取模结果）
                        block(LdoneP3);
                        return true;
                    }
                    if ((tvv.ty == "i32" || tvv.ty == "i64") && !tvv.v.empty()) { iv = tvv.v; ivTy = tvv.ty; }
                }
                if (!iv.empty()) {
                    const std::string LdoneP = freshLabel();
                    emitDecimalPacked(iv, ivTy, LdoneP, true);  // 寄存器打包直发（数字寄存器拼装、整字直存缓冲、换行同批）
                    block(LdoneP);
                    return true;
                }
            }
            return false;
        }

        int Emitter::printFusionRunSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin) {
            // 连续 print 融合准入（步骤序列抽象：stepAt(p, act) 取序列第 p 步，语句序与顶层事件序共用本判定）：
            // 自 begin 起的步骤串中，print payload 全为小整数直打（名转发 modBound / random 字面量界）或静态文本
            //（字面量串 / 转发字面量串（已知文本直发同口径）/ 转发整数字面量），payload 之间的简单赋值
            //（ExprStmt 赋值 / VarDeclStmt / 顶层 VarStmt 事件）只更新 overlay 转发态后继续成段（发射期按原序
            // 原样发出，见 emitPrintFusionSteps）；至少各含一个小整数段与一个文本段、最坏总长（含 +8 过冲余量）
            // <=65536，且静态光标段逻辑游标+最坏总长不越界——返回接受步数（止于最后一个接受的 print 步）。
            // 名转发在进入本函数前尚未登记的情形（如 a=random(100) 未发射），自 begin 向前回溯连续简单赋值步
            // 预演 overlay 至 begin 处再正式判定；回溯途中遇任何非简单前步即止。
            if (begin < 0) return 0;
            computeKinds();
            struct FusionOv { int kind = 3; long long bound = 0; std::string bytes; };  // 0=小整数界 1=字符串文本 2=整数字面量文本 3=未知
            std::unordered_map<std::string, FusionOv> overlay;
            const auto rhsOv = [&](int ei) -> FusionOv {
                FusionOv bad;
                if (ei < 0 || ei >= (int)pf->exprs.size()) return bad;
                const Expr& re = pf->exprs[(size_t)ei];
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return {1, 0, re.textValue + "\n"};
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) return {2, 0, re.intText + "\n"};
                if (re.kind == ExprKind::Call && !re.parts.empty() && re.parts.back() == "random" &&
                    re.args.size() == 1 && re.args[0] >= 0 && re.args[0] < (int)pf->exprs.size()) {
                    long long bv = 0;
                    if (constIntOf(re.args[0], bv) && bv >= 1 && bv <= 100000000) return {0, bv, ""};
                    return bad;
                }
                if (re.kind == ExprKind::Name) {
                    const std::string p2 = addrOfName(re);
                    if (!p2.empty() && p2[0] == '@') {
                        const auto it = overlay.find(stripCopySuffix(p2.substr(1)));
                        if (it != overlay.end()) return it->second;
                    }
                    return bad;
                }
                return bad;
            };
            // 简单赋值语句 -> (目标键, overlay 值) 解析（理解不了返回 false）
            const auto parseMidStmt = [&](const Stmt& s, std::string& dstKey, FusionOv& ov) -> bool {
                ov = FusionOv{};
                dstKey.clear();
                if (s.kind == StmtKind::ExprStmt && s.expr >= 0 && s.expr < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)s.expr];
                    if (ae.kind == ExprKind::Assign && ae.a >= 0 && ae.b >= 0 &&
                        ae.a < (int)pf->exprs.size() && pf->exprs[(size_t)ae.a].kind == ExprKind::Name) {
                        const std::string tp = addrOfName(pf->exprs[(size_t)ae.a]);
                        if (!tp.empty() && tp[0] == '@') {
                            dstKey = stripCopySuffix(tp.substr(1));
                            ov = rhsOv(ae.b);
                            return true;
                        }
                    }
                } else if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0 &&
                           s.varIndex < (int)pf->variables.size()) {
                    const VarStmt& vs = pf->variables[(size_t)s.varIndex];
                    const auto dk = dstOfVar(vs, fileId);
                    if (dk.first && !dk.second.empty()) {
                        dstKey = stripCopySuffix(dk.second);
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                            ov = {1, 0, vs.textValue + "\n"};
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            ov = {2, 0, vs.intText + "\n"};
                        else if (vs.valueKind == VarValueKind::Expr)
                            ov = rhsOv(vs.exprIndex);
                        return true;
                    }
                }
                return false;
            };
            // 顶层 VarStmt 赋值事件 -> (目标键, overlay 值) 解析（同口径）
            const auto parseMidVar = [&](int vi, std::string& dstKey, FusionOv& ov) -> bool {
                ov = FusionOv{};
                dstKey.clear();
                if (vi < 0 || vi >= (int)pf->variables.size()) return false;
                const VarStmt& vs = pf->variables[(size_t)vi];
                const auto dk = dstOfVar(vs, fileId);
                if (!dk.first || dk.second.empty()) return false;
                dstKey = stripCopySuffix(dk.second);
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                    ov = {1, 0, vs.textValue + "\n"};
                else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                    ov = {2, 0, vs.intText + "\n"};
                else if (vs.valueKind == VarValueKind::Expr)
                    ov = rhsOv(vs.exprIndex);
                return true;
            };
            const auto parseStepMid = [&](const FusionAct& act, std::string& dstKey, FusionOv& ov) -> bool {
                if (act.type == 2) return parseMidVar(act.idx, dstKey, ov);
                if (act.type == 1) return parseMidStmt(pf->stmts[(size_t)act.idx], dstKey, ov);
                return false;
            };
            const auto applyOv = [&](const std::string& key, const FusionOv& ov) {
                if (ov.kind == 3) overlay.erase(key); else overlay[key] = ov;
            };
            const auto stmtStepOk = [&](int idx) -> bool {
                if (idx < 0 || idx >= (int)pf->stmts.size()) return false;
                const Stmt& s = pf->stmts[(size_t)idx];
                if (s.enclosingFunc != curEnc || s.dead) return false;
                if (rp::modules::stmtSpanEnd(pf->stmts, idx) != idx + 1) return false;
                if (idx < (int)stmtDone.size() && stmtDone[(size_t)idx]) return false;
                return true;
            };
            const auto varStepOk = [&](int vi) -> bool {
                if (vi < 0 || vi >= (int)pf->variables.size()) return false;
                return pf->variables[(size_t)vi].enclosingFunc == curEnc;
            };
            // 预演：自 begin 向前回溯连续简单赋值步（上限 64），收集后正序应用累积 overlay 到 begin 处
            //（逆序应用会让更早的赋值覆盖较新的转发事实）
            {
                std::vector<std::pair<std::string, FusionOv>> prelude;
                for (int p = begin - 1, guard = 0; p >= 0 && guard < 64; --p, ++guard) {
                    FusionAct act;
                    if (!stepAt(p, act)) break;
                    if (act.type == 1 && !stmtStepOk(act.idx)) break;
                    if (act.type == 2 && !varStepOk(act.idx)) break;
                    std::string dk2; FusionOv ov2;
                    if (!parseStepMid(act, dk2, ov2)) break;
                    prelude.emplace_back(dk2, ov2);
                }
                for (auto it = prelude.rbegin(); it != prelude.rend(); ++it) applyOv(it->first, it->second);
            }
            long long worst = 8;  // 过冲余量与各送货下界同口径
            int texts = 0, ints = 0, accepted = 0;
            for (int p = begin;; ++p) {
                FusionAct act;
                if (!stepAt(p, act)) break;
                if (act.type == 9) break;
                if (act.type == 1 || act.type == 2) {
                    // 语句间简单赋值：overlay 更新后继续成段（发射期按原序原样发出）
                    if (act.type == 1 && !stmtStepOk(act.idx)) break;
                    if (act.type == 2 && !varStepOk(act.idx)) break;
                    std::string dstKey; FusionOv ov;
                    if (!parseStepMid(act, dstKey, ov)) break;
                    applyOv(dstKey, ov);
                    continue;
                }
                if (act.type != 0 || !stmtStepOk(act.idx)) break;
                const Stmt& s = pf->stmts[(size_t)act.idx];
                if (s.expr < 0 || s.expr >= (int)pf->exprs.size()) break;
                const Expr& pe = pf->exprs[(size_t)s.expr];
                long long add = 0;
                bool isText = false;
                if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::String &&
                    singleTypeOf(s.expr) == "string") {
                    isText = true;
                    add = (long long)pe.textValue.size() + 1;
                } else if (pe.kind == ExprKind::Name) {
                    TVal ovp;
                    if (inlineParamOf(pe, ovp)) break;
                    const std::string ptr = addrOfName(pe);
                    if (ptr.empty() || ptr[0] != '@') break;
                    const std::string key = stripCopySuffix(ptr.substr(1));
                    const auto oit = overlay.find(key);
                    if (oit != overlay.end()) {
                        const FusionOv& ov = oit->second;
                        if (ov.kind == 3) break;
                        if (ov.kind == 0) {
                            if (parseTypeName(singleTypeOf(s.expr)).kind != TKind::Int) break;
                            add = (ov.bound <= 100 ? 2 : (ov.bound <= 10000 ? 4 : (ov.bound <= 100000 ? 5 : 8))) + 1;
                        } else if (ov.kind == 1) {
                            if (singleTypeOf(s.expr) != "string") break;
                            isText = true;
                            add = (long long)ov.bytes.size();
                        } else {  // kind==2：转发整数字面量，打印字节即字面量文本+换行
                            if (parseTypeName(singleTypeOf(s.expr)).kind != TKind::Int) break;
                            isText = true;
                            add = (long long)ov.bytes.size();
                        }
                    } else {
                        const auto fit = ssaForwardBySym.find(key);
                        if (fit == ssaForwardBySym.end()) break;
                        const TVal& fv = fit->second;
                        if (parseTypeName(singleTypeOf(s.expr)).kind == TKind::Int &&
                            (fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() &&
                            fv.modBound >= 1 && fv.modBound <= 100000000) {
                            add = (fv.modBound <= 100 ? 2 : (fv.modBound <= 10000 ? 4 : (fv.modBound <= 100000 ? 5 : 8))) + 1;
                        } else if (singleTypeOf(s.expr) == "string" && fv.ty == "%rp.Str" &&
                                   fv.litTextKnown && fv.lenVal == std::to_string(fv.litText.size())) {
                            isText = true;
                            add = (long long)fv.litText.size() + 1;
                        } else break;
                    }
                } else if (pe.kind == ExprKind::Call && !pe.parts.empty() && pe.parts.back() == "random" &&
                           pe.args.size() == 1 && pe.args[0] >= 0 && pe.args[0] < (int)pf->exprs.size() &&
                           parseTypeName(singleTypeOf(s.expr)).kind == TKind::Int) {
                    const Expr& ae = pf->exprs[(size_t)pe.args[0]];
                    long long bv = 0;
                    if (ae.kind != ExprKind::Literal || ae.basicKind != BasicKind::Int ||
                        !constIntOf(pe.args[0], bv) || bv < 1 || bv > 100000000) break;
                    add = (bv <= 100 ? 2 : (bv <= 10000 ? 4 : (bv <= 100000 ? 5 : 8))) + 1;
                } else break;
                worst += add;
                if (worst > 65536) break;
                if (isText) ++texts; else ++ints;
                accepted = p - begin + 1;
            }
            if (texts < 1 || ints < 1 || accepted < 2) return 0;
            if (outPosStatic && outPosStaticVal + worst > 65536) return 0;  // 静态光标超容段走合并器分段落位
            return accepted;
        }

        void Emitter::emitPrintFusionSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin, int count) {
            // 融合送货（步数含中间简单赋值）：payload 按语句序求值（小整数取寄存器打包、静态文本为编译期字节），
            // 简单赋值按原序原样发出（转发登记随之更新，后续 payload 取发射期真实转发值）；一次容量判定（静态光标
            // 免判定直落）+ 一次游标写回贯穿整段。准入判定见 printFusionRunSteps（overlay 与发射期状态的对应由本函数
            // 同口径重导出保证，不符即崩溃桩，禁静默降级）。
            if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }  // 融合段自全局游标起算口径不变（段内自持偏移链）
            struct FusionItem {
                bool isText = false;
                std::string bytes;                    // 静态文本（含尾换行）
                std::string word, lenNum, storeTy;    // 小整数 payload（computeSmallDecimal 产出）
                long long worstDigits = 0;              // 界内最坏位数（容量核算；storeTy=i64 兼五/八位数须由此区分）
            };
            const auto digitsOfBound = [](long long b) -> long long {
                if (b <= 1) return 1;
                long long maxv = b - 1, d = 1;
                while (maxv >= 10) { maxv /= 10; ++d; }
                return d;
            };
            std::vector<FusionItem> items;
            long long staticLen = 0;
            // 发射期镜像：中间简单赋值若未在 ssaForwardBySym 登记转发事实（文本类），payload 分类退回编译期字节；
            // 与 printFusionRunSteps 的 overlay 同口径（仅本段内累积），分类仍三处不符才走崩溃桩
            struct FusionMirror { int kind = 3; std::string bytes; };  // 1=字符串文本 2=整数字面量文本（均含尾换行）
            std::unordered_map<std::string, FusionMirror> mirror;
            const auto mirrorRhs = [&](int ei) -> FusionMirror {
                FusionMirror bad;
                if (ei < 0 || ei >= (int)pf->exprs.size()) return bad;
                const Expr& re = pf->exprs[(size_t)ei];
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::String) return {1, re.textValue + "\n"};
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) return {2, re.intText + "\n"};
                if (re.kind == ExprKind::Name) {
                    const std::string p2 = addrOfName(re);
                    if (!p2.empty() && p2[0] == '@') {
                        const auto it = mirror.find(stripCopySuffix(p2.substr(1)));
                        if (it != mirror.end()) return it->second;
                    }
                }
                return bad;
            };
            const auto mirrorApplyParsed = [&](const std::string& dstKey, const FusionMirror& mv) {
                if (mv.kind == 3) mirror.erase(dstKey); else mirror[dstKey] = mv;
            };
            const auto mirrorApplyStmt = [&](const Stmt& ms) {
                std::string dstKey;
                FusionMirror mv;
                bool understood = false;
                if (ms.kind == StmtKind::ExprStmt && ms.expr >= 0 && ms.expr < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)ms.expr];
                    if (ae.kind == ExprKind::Assign && ae.a >= 0 && ae.b >= 0 &&
                        ae.a < (int)pf->exprs.size() && pf->exprs[(size_t)ae.a].kind == ExprKind::Name) {
                        const std::string tp = addrOfName(pf->exprs[(size_t)ae.a]);
                        if (!tp.empty() && tp[0] == '@') {
                            dstKey = stripCopySuffix(tp.substr(1));
                            mv = mirrorRhs(ae.b);
                            understood = true;
                        }
                    }
                } else if (ms.kind == StmtKind::VarDeclStmt && ms.varIndex >= 0 &&
                           ms.varIndex < (int)pf->variables.size()) {
                    const VarStmt& vs = pf->variables[(size_t)ms.varIndex];
                    const auto dk = dstOfVar(vs, fileId);
                    if (dk.first && !dk.second.empty()) {
                        dstKey = stripCopySuffix(dk.second);
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                            mv = {1, vs.textValue + "\n"};
                        else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            mv = {2, vs.intText + "\n"};
                        else if (vs.valueKind == VarValueKind::Expr)
                            mv = mirrorRhs(vs.exprIndex);
                        understood = true;
                    }
                }
                if (understood) mirrorApplyParsed(dstKey, mv);
            };
            const auto mirrorApplyVar = [&](int vi) {
                if (vi < 0 || vi >= (int)pf->variables.size()) return;
                const VarStmt& vs = pf->variables[(size_t)vi];
                const auto dk = dstOfVar(vs, fileId);
                if (!dk.first || dk.second.empty()) return;
                const std::string dstKey = stripCopySuffix(dk.second);
                FusionMirror mv;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String)
                    mv = {1, vs.textValue + "\n"};
                else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                    mv = {2, vs.intText + "\n"};
                else if (vs.valueKind == VarValueKind::Expr)
                    mv = mirrorRhs(vs.exprIndex);
                mirrorApplyParsed(dstKey, mv);
            };
            for (int p = begin; p < begin + count; ++p) {
                FusionAct act;
                if (!stepAt(p, act)) dynGone<void>("slowpath-printfusion-steps");
                if (act.type == 1) {
                    // 语句间简单赋值：按原序发出（登记转发态供后续 payload 读取）
                    const Stmt& s = pf->stmts[(size_t)act.idx];
                    if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) emitVarStmtByIndex(s.varIndex);
                    else emitStmt(s);
                    mirrorApplyStmt(s);
                    continue;
                }
                if (act.type == 2) {
                    emitVarStmtByIndex(act.idx);
                    mirrorApplyVar(act.idx);
                    continue;
                }
                const Stmt& s = pf->stmts[(size_t)act.idx];
                const Expr& pe = pf->exprs[(size_t)s.expr];
                FusionItem it;
                if (pe.kind == ExprKind::Literal && pe.basicKind == BasicKind::String) {
                    it.isText = true;
                    it.bytes = pe.textValue + "\n";
                } else if (pe.kind == ExprKind::Name) {
                    const std::string ptr = addrOfName(pe);
                    const std::string key = stripCopySuffix(ptr.substr(1));
                    bool classified = false;
                    const auto fit = ssaForwardBySym.find(key);
                    if (fit != ssaForwardBySym.end()) {
                        const TVal& fv = fit->second;
                        if ((fv.ty == "i32" || fv.ty == "i64") && fv.modBound >= 1 && fv.modBound <= 100000000 &&
                            parseTypeName(singleTypeOf(s.expr)).kind == TKind::Int) {
                            computeSmallDecimal(fv.v, fv.ty, fv.modBound, it.word, it.lenNum, it.storeTy);
                        it.worstDigits = digitsOfBound(fv.modBound);
                            classified = true;
                        } else if (fv.litTextKnown && fv.lenVal == std::to_string(fv.litText.size())) {
                            it.isText = true;
                            it.bytes = fv.litText + "\n";
                            classified = true;
                        } else if ((fv.ty == "i32" || fv.ty == "i64") && !fv.v.empty() && fv.v[0] != '%') {
                            it.isText = true;
                            it.bytes = fv.v + "\n";  // 转发整数字面量（立即数文本直打）
                            classified = true;
                        }
                    }
                    if (!classified) {
                        const auto mit = mirror.find(key);
                        if (mit != mirror.end()) {
                            it.isText = true;
                            it.bytes = mit->second.bytes;
                            classified = true;
                        }
                    }
                    if (!classified) dynGone<void>("slowpath-printfusion-classify");  // 分类与发射状态不符：崩溃桩禁静默降级
                } else {  // random 字面量界直调：求值取界事实（与 emitPrintSingleInt 表达式路同口径）
                    TVal tv = emitValueT(s.expr);
                    computeSmallDecimal(tv.v, tv.ty, tv.modBound, it.word, it.lenNum, it.storeTy);
                    it.worstDigits = digitsOfBound(tv.modBound);
                }
                if (it.isText) staticLen += (long long)it.bytes.size();
                items.push_back(it);
            }
            // 相邻静态文本段合并为整块字节流（12B 一次 i64+i32 而非逐段拆分双写）
            for (size_t ii = 1; ii < items.size();) {
                if (items[ii].isText && items[ii - 1].isText) {
                    items[ii - 1].bytes += items[ii].bytes;
                    items.erase(items.begin() + (long)ii);
                } else ++ii;
            }
            std::string pos;
            std::string bufPtr = "@.rp.outbuf", bufTy = "[65536 x i8]";
            bool useStack = false;
            long long stackCapVal = 0;  // 栈缓冲容量（slackAfter 按最坏块尾偏移算，须含 i128 过冲余量）
            const long long entryStaticVal = outPosStatic ? outPosStaticVal : -1;
            if (outPosStatic) {
                // 栈缓冲复核（候选上限由顶层钩子覆盖证明给出，见 Codegen.cpp）：入口逻辑游标 0、无待落位文本、
                // 最坏总长不超上限且本段在顶层入口函数——小缓冲 alloca 落位（finishScr 提升入口块），收尾整段直写
                if (outStackCap > 0 && entryStaticVal == 0 && curEnc < 0 && outPending.empty() && outPendingUnknown.empty()) {
                    long long worstLen = 0;
                    for (const auto& it : items)
                        worstLen += it.isText ? (long long)it.bytes.size() : (it.worstDigits + 1);
                    if (worstLen <= outStackCap) {
                        long long cap = (worstLen + 4 + 15) / 16 * 16;  // 最坏总长后至少留 4B 余量再上取 16；具体过冲仍由 slackAfter 与融合 totW 按本 cap 复核，不足即窄写/不融合
                        if (cap < 16) cap = 16;
                        useStack = true;
                        stackCapVal = cap;
                        bufTy = "[" + std::to_string(cap) + " x i8]";
                        const std::string sb = fresh();
                        line(sb + " = alloca " + bufTy + ", align 16");
                        bufPtr = sb;
                        outStackBuf = sb;
                        outStackTy = bufTy;
                    }
                }
                // 静态光标直线落位：基址为编译期逻辑游标常量（首行发射先落静态 pending，二者一致），
                // 容量已由 printFusionRunSteps 准入证明（逻辑游标+最坏总长<=65536）——免 load/判定/分支，顺次直存；
                // 静态段不算总长链（无容量判定消费，免死指令）
                pos = std::to_string(entryStaticVal);
            } else {
                std::string total = std::to_string(staticLen);
                for (const auto& it : items) {
                    if (it.isText) continue;
                    const std::string one0 = fresh(), tot2 = fresh();
                    line(one0 + " = add nsw i64 " + it.lenNum + ", 1");
                    line(tot2 + " = add nsw i64 " + total + ", " + one0);
                    total = tot2;
                }
                const std::string cur = fresh(), sum = fresh(), sum2 = fresh(), fits = fresh();
                line(cur + " = load i64, ptr @.rp.outcur, align 8");
                line(sum + " = add nsw i64 " + cur + ", " + total);
                line(sum2 + " = add nsw i64 " + sum + ", 8");
                line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                const std::string Lf = freshLabel(), Ls = freshLabel(), Lstore = freshLabel();
                brIf(fits, Lf, Ls);
                block(Lf);
                br(Lstore);
                block(Ls);
                line("call void @rp.rt.outflush()");
                br(Lstore);
                block(Lstore);
                const std::string base = fresh();
                line(base + " = phi i64 [ " + cur + ", %" + Lf + " ], [ 0, %" + Ls + " ]");
                pos = base;
            }
            const auto gepAtF = [&](const std::string& at) {
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 " + at);
                return gp;
            };
            const auto litNumOf = [](const std::string& x, long long& v) -> bool {
                if (x.empty()) return false;
                const size_t s0 = (x[0] == '-') ? 1 : 0;
                if (s0 == x.size()) return false;
                long long acc = 0;
                for (size_t ci = s0; ci < x.size(); ++ci) {
                    if (x[ci] < '0' || x[ci] > '9') return false;
                    acc = acc * 10 + (x[ci] - '0');
                }
                v = (s0 ? -acc : acc);
                return true;
            };
            // 偏移合成：基址 0 直接取增量表达式、双字面量编译期折叠（免 add 0 与字面量常量链）
            const auto addPos = [&](const std::string& base, const std::string& delta) -> std::string {
                long long bv = 0, dv = 0;
                if (litNumOf(base, bv) && litNumOf(delta, dv)) return std::to_string(bv + dv);
                if (base == "0") return delta;
                const std::string np = fresh();
                line(np + " = add nsw i64 " + base + ", " + delta);
                return np;
            };
            long long worstSoFar = 0;  // 已送货项最坏累计长（运行期块尾偏移不超基址 + 本值，前缀取最坏）
            const auto i64decF = [](unsigned long long v) -> std::string {
                if (v <= 0x7fffffffffffffffULL) return std::to_string((long long)v);
                return "-" + std::to_string(0ULL - v);
            };
            for (size_t ii = 0; ii < items.size(); ++ii) {
                const auto& it = items[ii];
                if (it.isText) {
                    // i128 过冲余量证明（slackAfter）：栈模式基址 0、静态模式基址 entryStaticVal 编译期已知，
                    // 故块尾最坏偏移 = 基址 +worstSoFar+本块长，余量 = 容量 - 之；非静态模式游标运行期未知，余量 0
                    long long slackAfter = 0;
                    if (useStack) slackAfter = stackCapVal - (worstSoFar + (long long)it.bytes.size());
                    else if (entryStaticVal >= 0) slackAfter = 65536 - entryStaticVal - (worstSoFar + (long long)it.bytes.size());
                    if (slackAfter < 0) slackAfter = 0;
                    emitOutImmStores(it.bytes, pos, bufPtr, bufTy, slackAfter);
                    pos = addPos(pos, std::to_string(it.bytes.size()));
                    worstSoFar += (long long)it.bytes.size();
                } else {
                    // 换行+后随文本融合：本项换行与下一文本项拼成后缀常量，左移 len*8 后与数字包 OR，
                    // 一次拆宽存储（i64+i32/i64）同时落数字/换行/后随文本，消掉单独的 store i8 10 与文本段存储。
                    // 准入：数字与后缀同入 16B 组合（worstDigits+1+S<=16；worstDigits<8 时拆 i64 双路移位，
                    // =8 时移位可达 64，以单 select 把低路贡献清零）、存储总宽（W+S 上取的存储档）在
                    // 已证明容量内（worstSoFar+totW<=cap，口径同 slackAfter）；基址未知（动态模式）不合；
                    // 两位档（storeTy i16）不合：其数字包高位字节在长度不足时是数字字符（个位/零）而非零位，
                    // 与后缀相或会污染字节（掩码清零的代价高于收益），走原数字+单独换行存储。
                    bool mergedNl = false;
                    if (ii + 1 < items.size() && items[ii + 1].isText) {
                        const std::string& nb = items[ii + 1].bytes;
                        const long long S = (long long)nb.size();
                        const long long W = it.storeTy == "i64" ? 8 : it.storeTy == "i32" ? 4 : it.storeTy == "i16" ? 2 : 1;
                        const long long capNow = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        const long long needNow = W + S;
                        const long long hiNeed = it.worstDigits + 1 + S - 8;
                        const long long totW = needNow <= 8 ? (needNow <= 4 ? 4 : 8) : (hiNeed <= 0 ? 8 : 8 + (hiNeed <= 4 ? 4 : 8));
                        if (capNow > 0 && it.storeTy != "i16" && needNow <= 16 && it.worstDigits + 1 + S <= 16 && worstSoFar + totW <= capNow) {
                            unsigned __int128 suf = 10;  // 后缀：'\n' + 后随文本字节（低字节在前）
                            for (size_t bi = 0; bi < nb.size(); ++bi)
                                suf |= (unsigned __int128)(unsigned char)nb[bi] << (8 * (bi + 1));
                            if (it.worstDigits < 8) {
                                // 纯 i64 双路：len*8 恒在 [8,56]，故 64-shift 恒在 [8,56]，无 i128 变量移位、
                                // 无移位 64 的 UB。数字 word 在 i32/i64 两档高位字节为零（零填充打包/右移补零），
                                // 与移位后的后缀相或不会污染数字字节及其后的后缀字节。
                                const unsigned long long sufLo = (unsigned long long)suf;
                                const unsigned long long sufHi = (unsigned long long)(suf >> 64);
                                const std::string sh64 = fresh();
                                line(sh64 + " = shl i64 " + it.lenNum + ", 3");
                                const std::string sufLoShifted = fresh();
                                line(sufLoShifted + " = shl i64 " + i64decF(sufLo) + ", " + sh64);
                                const std::string lo = fresh();
                                line(lo + " = or i64 " + it.word + ", " + sufLoShifted);
                                if (totW <= 4) {
                                    const std::string tw2 = fresh();
                                    line(tw2 + " = trunc i64 " + lo + " to i32");
                                    line("store i32 " + tw2 + ", ptr " + gepAtF(pos) + ", align 1");
                                } else {
                                    line("store i64 " + lo + ", ptr " + gepAtF(pos) + ", align 1");
                                    if (totW > 8) {
                                        const std::string hiCnt = fresh();
                                        line(hiCnt + " = sub nsw i64 64, " + sh64);
                                        const std::string hiPart = fresh();
                                        line(hiPart + " = lshr i64 " + i64decF(sufLo) + ", " + hiCnt);
                                        std::string hi = hiPart;
                                        if (sufHi != 0) {
                                            const std::string hiShifted = fresh();
                                            line(hiShifted + " = shl i64 " + i64decF(sufHi) + ", " + sh64);
                                            hi = fresh();
                                            line(hi + " = or i64 " + hiPart + ", " + hiShifted);
                                        }
                                        if (totW >= 16) {
                                            line("store i64 " + hi + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        } else {
                                            const std::string hi32 = fresh();
                                            line(hi32 + " = trunc i64 " + hi + " to i32");
                                            line("store i32 " + hi32 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        }
                                    }
                                }
                            } else {
                                // 八位数档：len 可为 8，shift 可达 64。左移计数先与 63 相与避免毒化，
                                // 再以单 select 在 shift==64 时把低路贡献清零；此时后缀整体落在高路，
                                // 高路右移计数 64-shift 在 [0,56] 内合法。由此融合路径不再出现 i128 变量移位。
                                const unsigned long long sufLo = (unsigned long long)suf;
                                const unsigned long long sufHi = (unsigned long long)(suf >> 64);
                                const std::string sh64 = fresh();
                                line(sh64 + " = shl i64 " + it.lenNum + ", 3");
                                const std::string sh63 = fresh();
                                line(sh63 + " = and i64 " + sh64 + ", 63");
                                const std::string keepCond = fresh();
                                line(keepCond + " = icmp ne i64 " + sh64 + ", 64");
                                const std::string sufLoShifted0 = fresh();
                                line(sufLoShifted0 + " = shl i64 " + i64decF(sufLo) + ", " + sh63);
                                const std::string sufLoShifted = fresh();
                                line(sufLoShifted + " = select i1 " + keepCond + ", i64 " + sufLoShifted0 + ", i64 0");
                                const std::string lo = fresh();
                                line(lo + " = or i64 " + it.word + ", " + sufLoShifted);
                                if (totW <= 4) {
                                    const std::string tw2 = fresh();
                                    line(tw2 + " = trunc i64 " + lo + " to i32");
                                    line("store i32 " + tw2 + ", ptr " + gepAtF(pos) + ", align 1");
                                } else {
                                    line("store i64 " + lo + ", ptr " + gepAtF(pos) + ", align 1");
                                    if (totW > 8) {
                                        const std::string hiCnt = fresh();
                                        line(hiCnt + " = sub nsw i64 64, " + sh64);
                                        const std::string hiPart = fresh();
                                        line(hiPart + " = lshr i64 " + i64decF(sufLo) + ", " + hiCnt);
                                        std::string hi = hiPart;
                                        if (sufHi != 0) {
                                            const std::string hiShifted0 = fresh();
                                            line(hiShifted0 + " = shl i64 " + i64decF(sufHi) + ", " + sh63);
                                            const std::string hiShifted = fresh();
                                            line(hiShifted + " = select i1 " + keepCond + ", i64 " + hiShifted0 + ", i64 0");
                                            hi = fresh();
                                            line(hi + " = or i64 " + hiPart + ", " + hiShifted);
                                        }
                                        if (totW >= 16) {
                                            line("store i64 " + hi + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        } else {
                                            const std::string hi32 = fresh();
                                            line(hi32 + " = trunc i64 " + hi + " to i32");
                                            line("store i32 " + hi32 + ", ptr " + gepAtF(addPos(pos, "8")) + ", align 1");
                                        }
                                    }
                                }
                            }
                            pos = addPos(addPos(pos, it.lenNum), std::to_string(1 + S));
                            worstSoFar += it.worstDigits + 1 + S;
                            ++ii;  // 后随文本已并入本段
                            mergedNl = true;
                        }
                    }
                    if (!mergedNl) {
                        // 尾换行前向融合：无后随文本合并时，把本项换行左移 len*8 并入数字 word，
                        // 与数字一次定宽存储（i64 档同宽不增落点，i32 档仅 worstDigits<4 时换行仍在 i32 内）。
                        // 准入：基址已知（栈/静态）且 physical 宽度在已证明容量内；数字 word 在入选档位
                        // 高位字节为零（零填充打包/右移补零），相或不污染。八位数档/两位档不入，走单独换行。
                        bool tailNl = false;
                        const long long capTail = useStack ? stackCapVal : (entryStaticVal >= 0 ? 65536 - entryStaticVal : 0);
                        const long long tailW = (it.storeTy == "i64" && it.worstDigits < 8) ? 8
                                                : (it.storeTy == "i32" && it.worstDigits < 4) ? 4 : 0;
                        if (capTail > 0 && tailW > 0 && worstSoFar + tailW <= capTail) {
                            const std::string shTail = fresh();
                            line(shTail + " = shl i64 " + it.lenNum + ", 3");
                            const std::string nlShifted = fresh();
                            line(nlShifted + " = shl i64 10, " + shTail);
                            const std::string withNl = fresh();
                            line(withNl + " = or i64 " + it.word + ", " + nlShifted);
                            if (tailW == 8) {
                                line("store i64 " + withNl + ", ptr " + gepAtF(pos) + ", align 1");
                            } else {
                                const std::string tw32 = fresh();
                                line(tw32 + " = trunc i64 " + withNl + " to i32");
                                line("store i32 " + tw32 + ", ptr " + gepAtF(pos) + ", align 1");
                            }
                            const std::string one = fresh();
                            line(one + " = add nsw i64 " + it.lenNum + ", 1");
                            pos = addPos(pos, one);
                            worstSoFar += it.worstDigits + 1;
                            tailNl = true;
                        }
                        if (!tailNl) {
                            const std::string tw = (it.storeTy == "i64") ? it.word : fresh();
                            if (tw != it.word) line(tw + " = trunc i64 " + it.word + " to " + it.storeTy);
                            line("store " + it.storeTy + " " + tw + ", ptr " + gepAtF(pos) + ", align 1");
                            const std::string one = fresh();
                            line(one + " = add nsw i64 " + it.lenNum + ", 1");
                            line("store i8 10, ptr " + gepAtF(addPos(pos, it.lenNum)));
                            pos = addPos(pos, one);
                            worstSoFar += it.worstDigits + 1;
                        }
                    }
                }
            }
            if (useStack) {
                outStackPos = pos;  // 收尾整段直写在模块装配尾刷点以此为长度（无全局游标写回）
            } else {
                const std::string storeLine = "store i64 " + pos + ", ptr @.rp.outcur, align 8";
                line(storeLine);
                if (entryStaticVal == 0 && curEnc < 0) {  // entryStaticVal 为分支前捕获（写回行经 line() 后静态跟踪已失效）
                    outTailPos = pos;  // 尾直写候选：入口光标 0 的顶层融合段，其后无任何发射时尾刷改整段直写并删本行
                    outTailStoreLine = storeLine;
                }
            }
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
                    emitOutTextChunk("\n");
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
                        emitOutTextChunk(text + "\n");
                        return true;
                    }
                }
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
