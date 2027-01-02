#include "CodegenEmitter.h"
#include "StoreEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include <cstdlib>

// Emitter 方法定义：快速路径与拼接/重复（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        // 已删路径（不得恢复）：字符串重复运行时发射旧链（fastStringRepeat/fastStringSelfRepeat，
        // malloc + 整串 memcpy 循环拼串）已整链删除，定义不复活；重复形态命中点一律走 dynGone 崩溃桩。
        // 仅存的重复相关代码为编译期已知文本/长度分析（constStringOfExpr/KnownState，非发射路径）。
        int EmitterCore::shiftBase(int exprIdx) const {
            if (exprIdx < 0 || exprIdx >= (int)pf->exprs.size()) return 10;
            int result = -1;
            for (const std::string& m : pf->exprs[(size_t)exprIdx].typeSet) {
                int b = 10;
                if (m.rfind("hex-", 0) == 0) b = 16;
                else if (m.rfind("binary-", 0) == 0) b = 2;
                else if (m.rfind("base-", 0) == 0) {
                    int v = 0;
                    for (size_t i = 5; i < m.size() && m[i] >= '0' && m[i] <= '9'; ++i) v = v * 10 + (m[i] - '0');
                    if (v > 0) b = v;
                }
                if (result < 0) result = b;
                else if (result != b) return 10;
            }
            return result < 0 ? 10 : result;
        }

        // 已删路径（不得恢复）：measureStrLen 运行期量长 + isStrAdd/isStrArrow 拼接目标直写链
        // 已整链删除；字符串长度只取编译期事实（O(0)），拼接值走 typed 直存。

        // 超有符号 i128 的整数 (如 frombase 超界值 2^127): 按有符号位宽分 i64 块存入整数常量区——
        // 两块 i64 只够有符号 128 位 (高块位模式 >= 2^63 时该块值已超出 i64 最大值, 须进位第三块),
        // 故块数按符号位宽计 (ceil(129/64)=3), 每块都是合法 i64 值。返回由块合成的 i128 位模式 SSA
        // 供现有消费路径; 现有 print 按有符号 i128 读该位模式得负值是 print 的独立 bug, 本次不碰。
        std::string LiteralEmitter::intConstAreaValue(const std::string& intText) {
            uint64_t lo = 0, hi = 0;
            splitI128Text(intText.empty() ? "0" : intText, lo, hi);
            const bool neg = !intText.empty() && intText[0] == '-';
            const long long limb1 = (long long)hi;
            const bool three = !neg && (hi >> 63) != 0;
            const std::string ckey = std::to_string(lo) + ":" + std::to_string(hi) + (three ? ":3" : ":2");
            const std::string base = "rpCI$" + rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, std::string_view(ckey)));
            const std::string loSym = base + "$lo", hiSym = base + "$hi", topSym = base + "$top";
            if (em_.declaredSyms.insert(loSym).second) {
                em_.pending += "@" + loSym + " = private constant i64 " + std::to_string((long long)lo) + "\n";
                em_.pending += "@" + hiSym + " = private constant i64 " + std::to_string(limb1) + "\n";
                if (three) em_.pending += "@" + topSym + " = private constant i64 1\n";
            }
            const std::string l = em_.fresh(), h = em_.fresh(), le = em_.fresh(), he = em_.fresh(), hs = em_.fresh(), r = em_.fresh();
            em_.line(l + " = load i64, ptr @" + loSym);
            em_.line(h + " = load i64, ptr @" + hiSym);
            em_.line(le + " = zext i64 " + l + " to i128");
            em_.line(he + " = zext i64 " + h + " to i128");
            em_.line(hs + " = shl nsw i128 " + he + ", 64");
            em_.line(r + " = or i128 " + hs + ", " + le);
            return r;
        }

        TVal ValueEmitter::makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv, const std::string& text, const std::string& sym, const std::string& typeName) {
            switch (bk) {
                case BasicKind::Bool: return makeBoolT(bv ? "true" : "false");
                case BasicKind::Int: {
                    CellInfo info = em_.infoForType(typeName.empty() ? "int-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Int)
                        return em_.dynGone<TVal>("makeDynT");
                    const std::string ty = KindsEmitter(em_).tyForInfo(info);
                    const std::string txt = intText.empty() ? "0" : intText;
                    // 按字面量自身类型长度直发(极其严重bug修复): 原一律先物化 i128 常量再 trunc 到目标宽度,
                    // 装不下靠截断掩盖——rp 有 int-32/64/128 之分, 长度判定应在编译期完成(解析器
                    // parseBaseNumber 的 int-64 上限与 convertToNumeric 的 fitsIntWidth 已按声明宽度
                    // 拒绝超界), 发射器按 ty 宽度直发文本常量即可, 不存在"先存 i128 再截断"。超界到达
                    // 这里是内部错误: 立即崩溃, 不得 trunc 静默截断。
                    uint64_t lo = 0, hi = 0;
                    bool fits = splitI128Text(txt, lo, hi);
                    if (fits && ty == "i64")
                        fits = hi == ((long long)lo < 0 ? ~0ULL : 0ULL);
                    else if (fits && ty == "i32") {
                        const long long sv = (long long)lo;
                        fits = hi == (sv < 0 ? ~0ULL : 0ULL) && sv >= -2147483647LL - 1 && sv <= 2147483647LL;
                    }
                    if (!fits) {
                        std::fprintf(stderr, "internal error: integer literal does not fit its declared width\n");
                        std::abort();
                    }
                    if (ty == "i128") {
                        const bool negTxt = !txt.empty() && txt[0] == '-';
                        const bool out128 = !negTxt ? (hi >> 63) != 0
                                                    : ((hi >> 63) == 0 && (hi != 0 || lo != 0));
                        if (out128) return makeNativeT(info, LiteralEmitter(em_).intConstAreaValue(txt));
                    }
                    { TVal r = makeNativeT(info, txt);
                      if (ty != "i128") {
                          const long long svv = (long long)lo;
                          const long long av = (svv == LLONG_MIN) ? 0 : (svv < 0 ? -svv : svv);
                          r.absBound = (av <= 99999999) ? av : 0;
                          r.ivKnown = true; r.ivLo = r.ivHi = svv;  // 字面量精确区间（单点）
                      }
                      return r; }
                }
                case BasicKind::Float: {
                    CellInfo info = em_.infoForType(typeName.empty() ? "float-64" : typeName);
                    if (!info.native() || parseTypeName(info.typeName).kind != TKind::Float)
                        return em_.dynGone<TVal>("makeDynT");
                    const std::string ty = KindsEmitter(em_).tyForInfo(info);
                    std::string v = formatDoubleIr(fv);
                    if (ty == "float") {
                        v = em_.fresh();
                        em_.line(v + " = fptrunc double " + formatDoubleIr(fv) + " to float");
                    }
                    return makeNativeT(info, v);
                }
                case BasicKind::String: {
                    std::string p = "null";
                    if (!sym.empty())
                        p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                            " x i8], ptr @" + sym + ", i64 0, i64 0)";
                    TVal r = makeStrFromParts(p, std::to_string(text.size()), 0);
                    r.litText = text;        // 已知文本事实：单类型字符串 print 经文本块合并器直发（零 extractvalue）
                    r.litTextKnown = true;
                    return r;
                }
                case BasicKind::Bytes: {
                    std::string p = "null";
                    if (!sym.empty())
                        p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                            " x i8], ptr @" + sym + ", i64 0, i64 0)";
                    return makeBytesFromParts(p, "0", std::to_string(text.size()), "0", 0);
                }
                default: return makeNoneT();
            }
        }

        // 编译期常量格记录 -> TVal (读点代入): 类型与值均编译期定, 不落格不读格;
        // 字符串/字节经字面量池取指针 (池格惰性发射, 无直读点时不入 IR)
        TVal LiteralEmitter::constCellTVal(const ConstCellVal& rec) {
            switch (rec.bk) {
                case BasicKind::Int:
                    return ValueEmitter(em_).makeLiteralT(BasicKind::Int, rec.intText, 0.0, false, "", "",
                                        rec.typeName.empty() ? "int-64" : rec.typeName);
                case BasicKind::Float:
                    return ValueEmitter(em_).makeLiteralT(BasicKind::Float, "", rec.floatValue, false, "", "",
                                        rec.typeName.empty() ? "float-64" : rec.typeName);
                case BasicKind::Bool:
                    return ValueEmitter(em_).makeLiteralT(BasicKind::Bool, "", 0.0, rec.boolValue, "", "", "bool");
                case BasicKind::String:
                case BasicKind::Bytes: {
                    const bool isB = rec.bk == BasicKind::Bytes;
                    const std::string sym = litSymFor(rec.fileId, isB ? 'B' : 'S', 0, rec.text, isB);
                    return ValueEmitter(em_).makeLiteralT(rec.bk, "", 0.0, false, rec.text, sym,
                                        rec.typeName.empty() ? (isB ? "bytes" : "string") : rec.typeName);
                }
                default:
                    return ValueEmitter(em_).makeLiteralT(BasicKind::None, "", 0.0, false, "", "", "none");
            }
        }

        std::string ValueEmitter::truthyT(const TVal& t, int exprIdx) {
            if (!t.isDyn()) {
                switch (t.kind) {
                    case CellKind::Bool: return t.v;
                    case CellKind::None: return "false";
                    case CellKind::I32: case CellKind::I64: case CellKind::I128: {
                        const std::string c = em_.fresh();
                        em_.line(c + " = icmp ne " + t.ty + " " + t.v + ", 0");
                        return c;
                    }
                    case CellKind::F32: case CellKind::F64: {
                        const std::string c = em_.fresh();
                        em_.line(c + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                        return c;
                    }
                    case CellKind::Str: {
                        std::string len = t.lenVal;
                        if (len.empty() && exprIdx >= 0) {
                            const long long L = em_.exprStrLen(exprIdx);
                            if (L >= 0) len = std::to_string(L);
                        }
                        if (!len.empty()) {
                            const std::string c = em_.fresh();
                            em_.line(c + " = icmp ne i64 " + len + ", 0");
                            return c;
                        }
                        // 长度必须编译期可判定（O(0)）：无长度事实即正式编译错误。
                        // 原首字节判空兜底属运行期定长（\0 起始串误判）已彻底删除，不得恢复。
                        return em_.lenUndecidable();
                    }
                    case CellKind::Bytes: {
                        const std::string len = extractField("%rp.Bytes", t.v, 2);
                        const std::string c = em_.fresh();
                        em_.line(c + " = icmp ne i64 " + len + ", 0");
                        return c;
                    }
                    default: return "";
                }
            }
            return truthyExpr(exprIdx, t.v);
        }

        std::string ValueEmitter::int64OfT(const TVal& t, int exprIdx) {
            if (!t.isDyn()) {
                if (parseTypeName(t.typeName).kind == TKind::Int) return castIntTo(t.v, t.ty, "i64");
                if (t.kind == CellKind::Bool) {
                    const std::string x = em_.fresh();
                    em_.line(x + " = zext i1 " + t.v + " to i64");
                    return x;
                }
                if (t.kind == CellKind::None) return "0";
                return "";
            }
            return typedInt64Val(t, exprIdx);
        }

        std::string ValueEmitter::i128OfT(const TVal& t) {
            if (t.ty == "i128") return t.v;
            if (t.ty == "i1") {
                const std::string x = em_.fresh();
                em_.line(x + " = zext i1 " + t.v + " to i128");
                return x;
            }
            return castIntTo(t.v, t.ty, "i128");
        }

        std::string ValueEmitter::f64OfT(const TVal& t) {
            if (t.ty == "double") return t.v;
            if (t.ty == "float") {
                const std::string x = em_.fresh();
                em_.line(x + " = fpext float " + t.v + " to double");
                return x;
            }
            const std::string x = em_.fresh();
            em_.line(x + " = sitofp " + t.ty + " " + t.v + " to double");
            return x;
        }

        TVal ValueEmitter::concatStrT(const TVal& a, const TVal& b, int ea, int eb) {
            std::string pa, la, ka, pb, lb, kb;
            if (!strFieldsOf(a, ea, pa, la, ka) || !strFieldsOf(b, eb, pb, lb, kb)) return TVal{};
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            em_.termGone("termadd:concatStrT-tail0");
            em_.heapGone("heapadd:concatStrT");
        }

        TVal ValueEmitter::concatBytesT(const TVal& a, const TVal& b, int ea, int eb) {
            std::string pa, oa, la, pb, ob, lb;
            if (!bytesFieldsOf(a, ea, pa, oa, la) || !bytesFieldsOf(b, eb, pb, ob, lb)) return TVal{};
            // 已删链路（2026-12-29）：原 malloc 发射整链已删，落点保留崩溃桩——到达即编译器崩溃，禁恢复。
            em_.heapGone("heapadd:concatBytesT");
        }

        // 已删路径（不得恢复）：typed 字符串重复发射旧链（repeatStrT，malloc 倍增 memcpy 循环 +
        // %rp.Str phi 拼串 + 写回格）已整链删除，定义不复活；重复值形态命中点一律走 dynGone 崩溃桩。
        // print 的编译期已知重复直打见 CodegenStmt PrintStmt P11 拦截，不经本路径。
        bool EmitterCore::constIntOf(int ix, long long& out) {
            if (ix < 0 || ix >= (int)pf->exprs.size()) return false;
            const Expr& e = pf->exprs[(size_t)ix];
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            try { out = std::stoll(e.intText); } catch (...) { return false; }
            return true;
        }



        void ValueEmitter::shiftWriteback(const Expr& e, const std::string& v) {
            if (e.a >= 0 && e.a < (int)em_.pf->exprs.size()) {
                const Expr& le = em_.pf->exprs[(size_t)e.a];
                if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index)
                    StoreEmitter(em_).storeToExpr(e.a, v);
            }
        }

        std::string ValueEmitter::addrOfName(const Expr& e) {
            if (e.bindModule || e.bindFuncOnly) return {};
            if (isLocalish(e.bindKind)) return em_.ptrOfLocalish(e.bindOwnerFunc, e.bindParam);
            if (e.bindKind == VarBinding::LiteralGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                return LiteralEmitter(em_).cellOf(e.bindKind, e.bindScope, e.bindFile, -1, nm, e.encFunc);
            }
            if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                e.bindKind == VarBinding::PrivateGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                const int cf = e.bindKind == VarBinding::PrivateGlobal
                    ? (e.bindFile >= 0 ? e.bindFile : em_.fileId) : e.bindFile;
                return LiteralEmitter(em_).cellOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm,
                            e.bindKind == VarBinding::PrivateGlobal && e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc);
            }
            return {};
        }

        std::string ValueEmitter::loadName(const Expr& e) {
            TVal ov;
            if (em_.inlineParamOf(e, ov)) return em_.dynGone<std::string>("packToDyn");  // 参数代入内联（旧路径同口径）
            const std::string ptr = addrOfName(e);
            if (ptr.empty()) return em_.noneVal();
            return em_.dynGone<std::string>("loadFrom");
        }

        std::string ValueEmitter::idxRaw(const std::string& idxVal) {
            const std::string ilo = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return ilo;
        }

        bool ValueEmitter::exprReadsPtr(int idx, const std::string& ptr) {
            std::vector<int> stack{idx};
            int guard = 0;
            while (!stack.empty()) {
                const int i = stack.back(); stack.pop_back();
                if (i < 0 || i >= (int)em_.pf->exprs.size() || ++guard > 512) return true;
                const Expr& e = em_.pf->exprs[(size_t)i];
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrOfName(e) == ptr) return true;
                if (e.a >= 0) stack.push_back(e.a);
                if (e.b >= 0) stack.push_back(e.b);
                for (const int a : e.args) stack.push_back(a);
            }
            return false;
        }

        void ValueEmitter::writebackT(const Expr& e, const TVal& v) {
            if (e.a < 0 || e.a >= (int)em_.pf->exprs.size()) return;
            const Expr& le = em_.pf->exprs[(size_t)e.a];
            if (le.bindKind == VarBinding::LiteralGlobal) return;  // 池格不写回：↑/←←← 结果只作临时值（其后用该变量由检查器报错）
            if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex) {
                const std::string ptr = addrOfName(le);
                if (!ptr.empty()) {
                    CellInfo info = StoreEmitter(em_).infoForPtr(ptr);
                    if (info.native()) {
                        // SSA 直传写回（性能纪律：写点登记与赋值同口径，含箭头写回——旧路径只落格不登记）：
                        // 非环携带格登记后不落格（零存储格不建声明，落格即未定义值）；环携带格登记同时落格（环头重装载读格）
                        if (!ptr.empty() && ptr[0] == '@') {
                            const std::string sk = em_.stripCopySuffix(ptr.substr(1));
                            if (em_.ssaForwardKeys.count(sk)) {
                                em_.ssaForwardBySym[sk] = v;
                                if (!em_.fwdLoopWrittenKeys.count(sk)) return;
                            }
                        }
                        StoreEmitter(em_).storeTyped(ptr, v, info, e.a);
                        return;
                    }
                }
            }
            StoreEmitter(em_).storeToExpr(e.a, em_.dynGone<std::string>("packToDyn"));
        }

        void ValueEmitter::decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/) {
            if (t.isDyn()) {
                if (!em_.freshStr.count(t.v)) return;
                const std::string k = em_.dynGone<std::string>("dynField");
                const std::string c1 = em_.fresh();
                em_.line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
                em_.brIf(c1, Ldo, Ldone);
                em_.block(Ldo);
                StoreEmitter(em_).nativeStrDecrefPtrVal(p);
                em_.br(Ldone);
                em_.block(Ldone);
                return;
            }
            // 原生新鲜值恒堆所有权（aux=1 或登记在册的 phi 结果 aux=-1）；空结果 ptr 为 null， 非 * 开头变量永远不能持有堆存储。
            // 以 ptr 非空为准（kind=0 空串禁止恒减）
            if (t.aux == 1 || (t.aux < 0 && em_.freshTypedStr.count(t.v)))
                StoreEmitter(em_).nativeStrDecrefPtrValChecked(p);
        }
    }  // namespace detail
}  // namespace rp::cli
