#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "StoreEmitter.h"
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
                    const std::string ptr = ValueEmitter(em).addrOfName(e);
                    if (!ptr.empty() && ptr[0] == '@') {
                        KindsEmitter(em).computeKinds();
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
                                fit->second.modBound >= 1 && fit->second.modBound <= 100000000) {
                                // 运行期小整数直打：值已界归约 <10000，两/四位数拆分一次送货（零通用 SWAR 长链）
                                const std::string LdoneS = em_.freshLabel();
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
                    if (fwdNativeInt && fwdIt->second.modBound >= 1 && fwdIt->second.modBound <= 100000000) {
                        const std::string LdoneP2 = em_.freshLabel();
                        emitDecimalSmall(fwdIt->second.v, fwdIt->second.ty, fwdIt->second.modBound, LdoneP2, true);  // 界归约小整数直打
                        em_.block(LdoneP2);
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
                        tvv.modBound >= 1 && tvv.modBound <= 100000000) {
                        const std::string LdoneP3 = em_.freshLabel();
                        emitDecimalSmall(tvv.v, tvv.ty, tvv.modBound, LdoneP3, true);  // 界归约小整数直打（random/取模结果）
                        em_.block(LdoneP3);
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
                // typed print(原生 bool): 值经 emitValueT 原生 i1 SSA, 真假分别直打系统常量 true/false + 换行
                TVal tvb = ValueEmitter(em_).emitValueT(s.expr);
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
                // typed print(编译期已知 float-64): 字面量/常量格/立即数折叠表达式的值是
                // 立即数文本，解析后按规范最短往返写法（formatDoubleDisplay）逐字符立即数直发
                // + 换行（零堆/栈/静态，如 print 3.5、print 7/2）；运行时 SSA 值不在此列， 非 * 开头变量永远不能持有堆存储。
                // 仍走下方 print-dyn 桩待运行时浮点打印重写。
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
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli
