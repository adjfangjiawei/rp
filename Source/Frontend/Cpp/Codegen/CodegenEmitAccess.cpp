#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "StrCompare.h"
#include "IndexAccess.h"
#include <stdexcept>

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        // 同文本池格一份存储、string/bytes 双视图：通用读按绑定编码（LITMS/LITMB）取视图，格宽取池格宽
        std::string ValueEmitter::snapSlotFor(const std::string& key) {
            if (key.empty()) return "";
            const auto it = em_.snapSlotByKey.find(key);
            if (it != em_.snapSlotByKey.end()) return it->second;
            const std::string s = "%sn" + std::to_string(em_.snapSlotByKey.size());
            em_.line(s + " = alloca i64");
            em_.line("store i64 0, ptr " + s);
            em_.snapSlotByKey.emplace(key, s);
            return s;
        }

        std::string ValueEmitter::snapPtrOf(int exprIdx) {
            if (exprIdx < 0 || !em_.pf || exprIdx >= (int)em_.pf->exprs.size()) return "";
            {   // 内联形参无格键：先守卫再取键，防 addrOfName 落空槽污染 %scr（rep11 同型）
                TVal ovx;
                if (em_.inlineParamOf(em_.pf->exprs[(size_t)exprIdx], ovx)) return "";
            }
            const std::string k = addrOfName(em_.pf->exprs[(size_t)exprIdx]);
            if (k.empty()) return "";
            const auto it = em_.snapSlotByKey.find(k);
            return it == em_.snapSlotByKey.end() ? std::string() : it->second;
        }

        void ValueEmitter::storeSnapVal(const std::string& key, const std::string& val) {
            const std::string s = snapSlotFor(key);
            if (!s.empty()) em_.line("store i64 " + val + ", ptr " + s);
        }

        std::string ValueEmitter::loadSnapVal(const std::string& key) {
            const std::string s = snapSlotFor(key);
            const std::string r = em_.fresh();
            em_.line(r + " = load i64, ptr " + s);
            return r;
        }

        TVal ValueEmitter::loadPoolViewT(const Expr& ex, const std::string& ptr) {
            if (ex.bindKind == VarBinding::LiteralGlobal &&
                ex.bindCellName.size() >= 5 && ex.bindCellName.rfind("LITM", 0) == 0 &&
                (ex.bindCellName[4] == 'B' || ex.bindCellName[4] == 'S')) {
                CellInfo info = StoreEmitter(em_).infoForPtr(ptr);
                if (info.kind == CellKind::Str || info.kind == CellKind::Bytes) {
                    const bool wantBytes = ex.bindCellName[4] == 'B';
                    const CellKind want = wantBytes ? CellKind::Bytes : CellKind::Str;
                    if (info.kind != want) {
                        em_.dynGone<void>("slowpath-poolview-kind-fix");  // 慢路径桩：池格记录种类与绑定种类不符时按期望种类重解释装载
                        CellInfo v = em_.infoForType(wantBytes ? "bytes" : "string");
                        v.inlineLen = info.inlineLen;
                        return StoreEmitter(em_).loadTyped(ptr, v);
                    }
                }
            }
            return StoreEmitter(em_).loadNameTyped(ptr);
        }

        TVal ValueEmitter::emitValueTDotIndex(int idx, const Expr& e) {
            const std::string ptr = addrOfName(e);
            if (!ptr.empty()) return loadPoolViewT(e, ptr);
            const std::string& mem = e.parts.empty() ? std::string() : e.parts[0];
            const bool digits = !mem.empty() && mem.find_first_not_of("0123456789") == std::string::npos;
            if (digits && e.a >= 0 && em_.singleTypeOf(e.a) == "tuple") {
                TVal bt = emitValueT(e.a);
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    long long k = 0;
                    try { k = std::stoll(mem); } catch (...) { k = -1; }
                    const int n = (int)bt.shape.elemTypes.size();
                    const long long adj = k < 0 ? k + n : k;
                    if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                    return makeNoneT();
                }
                return em_.dynGone<TVal>("makeDynT");
            }
            return em_.dynGone<TVal>("makeDynT");
        }

        TVal ValueEmitter::emitValueTIndex(int idx, const Expr& e) {
            const std::string ta = em_.singleTypeOf(e.a);
            const std::string tb = em_.singleTypeOf(e.b);
            if ((ta == "string" || ta == "bytes" || ta == "tuple") && parseTypeName(tb).kind == TKind::Int) {
                if (ta == "string" || ta == "bytes") {
                    // 静态下标读折叠：基底内容与下标编译期已知 → 单字符/整数值字面量（StrCompareEmitter，与比较折叠同口径；操作数不发射）
                    StrCompareEmitter strCmp(em_);
                    TVal folded;
                    if (strCmp.tryEmitConstIndex(e, folded)) return folded;
                }
                TVal bt = emitValueT(e.a);
                TVal it = emitValueT(e.b);
                const std::string iraw = int64OfT(it, e.b);
                auto packIdxFallback = [&]() -> TVal {
                    return em_.dynGone<TVal>("makeDynT");
                };
                if (iraw.empty()) return packIdxFallback();
                if (ta == "string") {
                    // 运行期下标读（A/B/C 定版，IndexAccessEmitter）：寄存器偏移直读成 ptr+1 视图，
                    // 不读字节拷贝、不 malloc、不物化；字段不可得走既有 makeDynT 崩溃桩（heapGone
                    // 纯探针兜底已于 2026-12-29 删除，极度危险禁复活）。
                    // 规则定案：非 * 开头变量永远不能持有堆存储。
                    IndexAccessEmitter idxAcc(em_);
                    TVal rd;
                    if (idxAcc.emitStringRead(bt, e.a, iraw, rd)) return rd;
                    return packIdxFallback();
                }
                if (ta == "bytes") {
                    std::string p, off, len;
                    if (!bytesFieldsOf(bt, e.a, p, off, len)) return packIdxFallback();
                    IndexAccessEmitter idxAcc(em_);
                    const std::string adj = idxAcc.adjustIndex(bt, e.a, iraw);
                    if (adj.empty()) return packIdxFallback();
                    const std::string eff = em_.fresh(), ep = em_.fresh(), byte = em_.fresh(), bz = em_.fresh();
                    em_.line(eff + " = add nsw i64 " + adj + ", " + off);
                    em_.line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + eff);
                    em_.line(byte + " = load i8, ptr " + ep);
                    em_.line(bz + " = zext i8 " + byte + " to i64");
                    const std::string tr2 = em_.singleTypeOf(idx);
                    CellInfo rinfo = (parseTypeName(tr2).kind == TKind::Int && em_.isPlainNativeType(tr2)) ? em_.infoForType(tr2) : em_.infoForType("int-64");
                    return makeNativeT(rinfo, castIntTo(bz, "i64", KindsEmitter(em_).tyForInfo(rinfo)));
                }
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    const int n = (int)bt.shape.elemTypes.size();
                    long long k = 0;
                    if (em_.constIntOf(e.b, k)) {
                        const long long adj = k < 0 ? k + n : k;
                        if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                        return makeNoneT();
                    }
                    bool sameType = n > 0;
                    for (const std::string& et : bt.shape.elemTypes)
                        if (!em_.isPlainNativeType(et) || et == "tuple" || et != bt.shape.elemTypes[0]) sameType = false;
                    if (sameType) {
                        em_.dynGone<void>("slowpath-tuple-runtime-index");  // 慢路径桩：元组运行期下标走 select 链通用展开，命中即崩溃
                        const std::string adj = em_.fresh(), neg = em_.fresh(), nn = em_.fresh();
                        em_.line(neg + " = icmp slt i64 " + iraw + ", 0");
                        em_.line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                        em_.line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                        CellInfo einfo = em_.infoForType(bt.shape.elemTypes[0]);
                        std::string acc = tupleElemTVal(bt, bt.shape, 0).v;
                        for (int i = 1; i < n; ++i) {
                            const std::string ev = tupleElemTVal(bt, bt.shape, (size_t)i).v;
                            const std::string c = em_.fresh(), sel = em_.fresh();
                            const std::string ety = KindsEmitter(em_).tyForInfo(einfo);
                            em_.line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                            em_.line(sel + " = select i1 " + c + ", " + ety + " " + ev + ", " + ety + " " + acc);
                            acc = sel;
                        }
                        return makeNativeT(einfo, acc);
                    }
                }
                return packIdxFallback();
            }
            return em_.dynGone<TVal>("makeDynT");
        }

        TVal ValueEmitter::emitValueTTuple(int idx, const Expr& e) {
            bool can = em_.singleTypeOf(idx) == "tuple" && !e.args.empty() && e.args.size() <= 64;
            if (can) {
                for (const int ai : e.args) {
                    const std::string tn = em_.singleTypeOf(ai);
                    if (tn.empty() || tn == "tuple" || !em_.isPlainNativeType(tn)) can = false;
                }
            }
            if (!can) return em_.dynGone<TVal>("makeDynT");
            std::vector<TVal> elems;
            bool ok = true;
            for (const int ai : e.args) {
                TVal ev = emitValueT(ai);
                if (ev.isDyn() || ev.kind == CellKind::Tuple) { ok = false; elems.push_back(ev); continue; }
                elems.push_back(convertNativeToInfo(ev, em_.infoForType(em_.singleTypeOf(ai))));
            }
            if (!ok) {
                const int n = (int)elems.size();
                const std::string arr = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                for (int i = 0; i < n; ++i) {
                    const std::string ep = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    std::string dv;
                    if (elems[(size_t)i].isDyn()) dv = StoreEmitter(em_).emitStrEscapeCopy(elems[(size_t)i].v);
                    else dv = em_.dynGone<std::string>("packToDyn");
                    em_.dynGone<void>("dyn-line-emit");
                }
                return em_.dynGone<TVal>("makeDynT");
            }
            std::vector<std::string> ets;
            for (const int ai : e.args) ets.push_back(em_.singleTypeOf(ai));
            bool sok = false;
            TupleShape sh = em_.shapeFromElemTypes(ets, sok);
            if (!sok) return em_.dynGone<TVal>("makeDynT");
            return buildTupleT(elems, sh);
        }

        std::string ValueEmitter::emitValue(int idx) {
            TVal t = emitValueT(idx);
            if (t.kind == CellKind::Tuple) return em_.dynGone<std::string>("packToDyn");
            return em_.dynGone<std::string>("packToDyn");
        }

        std::string ValueEmitter::emitBinary(const Expr& e) {
            const BinOp op = (BinOp)e.op;
            // 字面量串拼接/编译期已知重复在编译期折叠成只读常量（负计数得空串，语言语义一致）。
            if (op == BinOp::Add) {
                std::string la, rb;
                if (em_.literalStringOf(e.a, la) && em_.literalStringOf(e.b, rb) && la.size() + rb.size() <= Emitter::kFoldStrMax)
                    return foldedStringConst(la + rb);
                // 静态已知文本拼接折叠：双侧内容编译期可决定（下标读/变量/重复等）→ 池字面量
                StrCompareEmitter strCmp(em_);
                if (e.a >= 0 && e.b >= 0 && strCmp.knownTextOf(e.a, la) && strCmp.knownTextOf(e.b, rb) &&
                    la.size() + rb.size() <= Emitter::kFoldStrMax)
                    return foldedStringConst(la + rb);
            }
            const std::string av = e.a >= 0 ? emitValue(e.a) : std::string(em_.noneVal());
            if (op == BinOp::And || op == BinOp::Or) {
                const std::string c = truthyExpr(e.a, av);
                const std::string Lrhs = em_.freshLabel(), Lshort = em_.freshLabel(), Ljoin = em_.freshLabel();
                if (op == BinOp::And) em_.brIf(c, Lrhs, Lshort); else em_.brIf(c, Lshort, Lrhs);
                em_.block(Lshort);
                em_.br(Ljoin);
                em_.block(Lrhs);
                const std::string bv = e.b >= 0 ? emitValue(e.b) : std::string(em_.noneVal());
                const std::string tg = boolTagOf(e.b, bv);
                em_.br(Ljoin);
                em_.block(Ljoin);
                const std::string tag = em_.fresh();
                const std::string shortTag = op == BinOp::And ? "1" : "2";
                em_.line(tag + " = phi i64 [ " + shortTag + ", %" + Lshort + " ], [ " + tg + ", %" + Lrhs + " ]");
                const std::string v = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                return v;
            }
            std::string bv;
            bool hasB = e.b >= 0;
            if (hasB) bv = emitValue(e.b);
            else if (op == BinOp::ShiftL || op == BinOp::ShiftR) { bv = em_.dynGone<std::string>("intConstText"); hasB = true; }
            else if (op == BinOp::RemoveFirst) { bv = em_.dynGone<std::string>("intConstText"); hasB = true; }
            if (!hasB) return av;
            const bool fastInt = e.b >= 0 && em_.isInt64TypeSet(e.a) && em_.isInt64TypeSet(e.b);
            const bool fastFloat = e.b >= 0 && em_.isFloat64TypeSet(e.a) && em_.isFloat64TypeSet(e.b);
            const bool fastString = e.b >= 0 && em_.isStringTypeSet(e.a) && em_.isStringTypeSet(e.b);
            const bool fastStringInt = e.b >= 0 && em_.isStringTypeSet(e.a) && em_.isInt64TypeSet(e.b);
            switch (op) {
                case BinOp::Add: return fastInt ? em_.dynGone<std::string>("fastIntBinop") : fastFloat ? em_.dynGone<std::string>("fastFloatBinop") : fastString ? fastStringConcat(av, bv) : fastStringInt ? em_.dynGone<std::string>("repeatStrT") : em_.dynGone<std::string>("slowpath-binop-generic-add");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Sub: return fastInt ? em_.dynGone<std::string>("fastIntBinop") : fastFloat ? em_.dynGone<std::string>("fastFloatBinop") : em_.dynGone<std::string>("slowpath-binop-generic-sub");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Mul: return fastInt ? em_.dynGone<std::string>("fastIntBinop") : fastFloat ? em_.dynGone<std::string>("fastFloatBinop") : em_.dynGone<std::string>("slowpath-binop-generic-mul");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::DivInt: return fastInt ? em_.dynGone<std::string>("fastIntBinop") : em_.dynGone<std::string>("slowpath-binop-generic-divint");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::DivReal: return fastFloat ? em_.dynGone<std::string>("fastFloatBinop") : em_.dynGone<std::string>("slowpath-binop-generic-divreal");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Mod: return fastInt ? em_.dynGone<std::string>("fastIntBinop") : em_.dynGone<std::string>("slowpath-binop-generic-mod");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Pow: return em_.dynGone<std::string>("slowpath-binop-generic-pow");  // 慢路径桩：幂走 rt.binop 通用分派
                case BinOp::Append: {
                    const std::string r = em_.dynGone<std::string>("freshRt");
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::RemoveFirst: {
                    const std::string r = em_.dynGone<std::string>("slowpath-binop-generic-removefirst");  // 慢路径桩：删首走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftL: {
                    const std::string r = em_.dynGone<std::string>("slowpath-binop-generic-shiftl");  // 慢路径桩：左移走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftR: {
                    const std::string r = em_.dynGone<std::string>("slowpath-binop-generic-shiftr");  // 慢路径桩：右移走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                default: return em_.dynGone<std::string>("slowpath-binop-generic-default");  // 慢路径桩：其余运算走 rt.binop 通用分派
            }
        }

        std::string ValueEmitter::emitCompare(const Expr& e) {
            if (e.args.empty()) return em_.dynGone<std::string>("tagConst");
            std::vector<std::string> vals;
            for (const int ai : e.args) vals.push_back(emitValue(ai));
            std::string acc;
            const size_t pairs = vals.size() - 1;
            for (size_t i = 0; i < pairs; ++i) {
                const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                std::string t;
                if (em_.isInt64TypeSet(e.args[i]) && em_.isInt64TypeSet(e.args[i + 1])) {
                    // rt.cmp 码口径：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
                    const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                    const std::string alo2 = em_.fresh(), blo2 = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    t = em_.fresh();
                    em_.line(t + " = icmp " + pred + " i64 " + alo2 + ", " + blo2);
                } else if (em_.isFloat64TypeSet(e.args[i]) && em_.isFloat64TypeSet(e.args[i + 1])) {
                    // float-64 直算：按运算符直发单个 fcmp 谓词（oeq/une/olt/ogt/ole/oge），禁三路展开（同 emitCompareT）
                    const std::string ad = em_.fresh(), bd = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = em_.fresh();
                    em_.line(t + " = fcmp " + std::string(fpred) + " double " + ad + ", " + bd);
                } else if ((em_.isStringTypeSet(e.args[i]) && em_.isStringTypeSet(e.args[i + 1])) ||
                           (em_.isBytesTypeSet(e.args[i]) && em_.isBytesTypeSet(e.args[i + 1]))) {
                    // string/bytes 直算：minlen memcmp + 长度破平，与 rt.cmp strpath 逐项一致
                    const std::string pa = em_.fresh(), pb = em_.fresh(), la = em_.fresh(), lb = em_.fresh();
                    const std::string lalt = em_.fresh(), minlen = em_.fresh(), m = em_.fresh();
                    const std::string meq = em_.fresh(), mneg = em_.fresh(), leneq = em_.fresh();
                    const std::string slt = em_.fresh(), seq = em_.fresh(), o1 = em_.fresh(), ord = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line(lalt + " = icmp ult i64 " + la + ", " + lb);
                    em_.line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                    em_.line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                    em_.line(meq + " = icmp eq i32 " + m + ", 0");
                    em_.line(mneg + " = icmp slt i32 " + m + ", 0");
                    em_.line(leneq + " = icmp eq i64 " + la + ", " + lb);
                    const std::string t1 = em_.fresh(), t2 = em_.fresh();
                    em_.line(t1 + " = and i1 " + meq + ", " + lalt);
                    em_.line(slt + " = or i1 " + mneg + ", " + t1);
                    em_.line(seq + " = and i1 " + meq + ", " + leneq);
                    em_.line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                    em_.line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                    (void)t2;
                    t = cmpFromOrd(code, ord);
                } else {
                    t = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                }
                if (acc.empty()) acc = t;
                else {
                    const std::string na = em_.fresh();
                    em_.line(na + " = and i1 " + acc + ", " + t);
                    acc = na;
                }
            }
            if (acc.empty()) return em_.dynGone<std::string>("tagConst");
            return boolFromCond(acc);
        }

    }  // namespace detail
}  // namespace rp::cli
