#include "CodegenEmitter.h"
#include "StoreEmitter.h"
#include "StrCompare.h"
#include "IndexAccess.h"
#include <stdexcept>

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        // 同文本池格一份存储、string/bytes 双视图：通用读按绑定编码（LITMS/LITMB）取视图，格宽取池格宽
        std::string Emitter::snapSlotFor(const std::string& key) {
            if (key.empty()) return "";
            const auto it = snapSlotByKey.find(key);
            if (it != snapSlotByKey.end()) return it->second;
            const std::string s = "%sn" + std::to_string(snapSlotByKey.size());
            line(s + " = alloca i64");
            line("store i64 0, ptr " + s);
            snapSlotByKey.emplace(key, s);
            return s;
        }

        std::string Emitter::snapPtrOf(int exprIdx) {
            if (exprIdx < 0 || !pf || exprIdx >= (int)pf->exprs.size()) return "";
            {   // 内联形参无格键：先守卫再取键，防 addrOfName 落空槽污染 %scr（rep11 同型）
                TVal ovx;
                if (inlineParamOf(pf->exprs[(size_t)exprIdx], ovx)) return "";
            }
            const std::string k = addrOfName(pf->exprs[(size_t)exprIdx]);
            if (k.empty()) return "";
            const auto it = snapSlotByKey.find(k);
            return it == snapSlotByKey.end() ? std::string() : it->second;
        }

        void Emitter::storeSnapVal(const std::string& key, const std::string& val) {
            const std::string s = snapSlotFor(key);
            if (!s.empty()) line("store i64 " + val + ", ptr " + s);
        }

        std::string Emitter::loadSnapVal(const std::string& key) {
            const std::string s = snapSlotFor(key);
            const std::string r = fresh();
            line(r + " = load i64, ptr " + s);
            return r;
        }

        Emitter::TVal Emitter::loadPoolViewT(const Expr& ex, const std::string& ptr) {
            if (ex.bindKind == VarBinding::LiteralGlobal &&
                ex.bindCellName.size() >= 5 && ex.bindCellName.rfind("LITM", 0) == 0 &&
                (ex.bindCellName[4] == 'B' || ex.bindCellName[4] == 'S')) {
                CellInfo info = StoreEmitter(*this).infoForPtr(ptr);
                if (info.kind == CellKind::Str || info.kind == CellKind::Bytes) {
                    const bool wantBytes = ex.bindCellName[4] == 'B';
                    const CellKind want = wantBytes ? CellKind::Bytes : CellKind::Str;
                    if (info.kind != want) {
                        Emitter::dynGone<void>("slowpath-poolview-kind-fix");  // 慢路径桩：池格记录种类与绑定种类不符时按期望种类重解释装载
                        CellInfo v = infoForType(wantBytes ? "bytes" : "string");
                        v.inlineLen = info.inlineLen;
                        return StoreEmitter(*this).loadTyped(ptr, v);
                    }
                }
            }
            return StoreEmitter(*this).loadNameTyped(ptr);
        }

        Emitter::TVal Emitter::emitValueTDotIndex(int idx, const Expr& e) {
            const std::string ptr = addrOfName(e);
            if (!ptr.empty()) return loadPoolViewT(e, ptr);
            const std::string& mem = e.parts.empty() ? std::string() : e.parts[0];
            const bool digits = !mem.empty() && mem.find_first_not_of("0123456789") == std::string::npos;
            if (digits && e.a >= 0 && singleTypeOf(e.a) == "tuple") {
                TVal bt = emitValueT(e.a);
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    long long k = 0;
                    try { k = std::stoll(mem); } catch (...) { k = -1; }
                    const int n = (int)bt.shape.elemTypes.size();
                    const long long adj = k < 0 ? k + n : k;
                    if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                    return makeNoneT();
                }
                return dynGone<TVal>("makeDynT");
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTIndex(int idx, const Expr& e) {
            const std::string ta = singleTypeOf(e.a);
            const std::string tb = singleTypeOf(e.b);
            if ((ta == "string" || ta == "bytes" || ta == "tuple") && parseTypeName(tb).kind == TKind::Int) {
                if (ta == "string" || ta == "bytes") {
                    // 静态下标读折叠：基底内容与下标编译期已知 → 单字符/整数值字面量（StrCompareEmitter，与比较折叠同口径；操作数不发射）
                    StrCompareEmitter strCmp(*this);
                    TVal folded;
                    if (strCmp.tryEmitConstIndex(e, folded)) return folded;
                }
                TVal bt = emitValueT(e.a);
                TVal it = emitValueT(e.b);
                const std::string iraw = int64OfT(it, e.b);
                auto packIdxFallback = [&]() -> TVal {
                    return dynGone<TVal>("makeDynT");
                };
                if (iraw.empty()) return packIdxFallback();
                if (ta == "string") {
                    // 运行期下标读（A/B/C 定版，IndexAccessEmitter）：寄存器偏移直读成 ptr+1 视图，
                    // 不读字节拷贝、不 malloc、不物化；字段不可得走既有 makeDynT 崩溃桩（heapGone
                    // 纯探针兜底已于 2026-12-29 删除，极度危险禁复活）。
                    // 规则定案：非 * 开头变量永远不能持有堆存储。
                    IndexAccessEmitter idxAcc(*this);
                    TVal rd;
                    if (idxAcc.emitStringRead(bt, e.a, iraw, rd)) return rd;
                    return packIdxFallback();
                }
                if (ta == "bytes") {
                    std::string p, off, len;
                    if (!bytesFieldsOf(bt, e.a, p, off, len)) return packIdxFallback();
                    IndexAccessEmitter idxAcc(*this);
                    const std::string adj = idxAcc.adjustIndex(bt, e.a, iraw);
                    if (adj.empty()) return packIdxFallback();
                    const std::string eff = fresh(), ep = fresh(), byte = fresh(), bz = fresh();
                    line(eff + " = add nsw i64 " + adj + ", " + off);
                    line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + eff);
                    line(byte + " = load i8, ptr " + ep);
                    line(bz + " = zext i8 " + byte + " to i64");
                    const std::string tr2 = singleTypeOf(idx);
                    CellInfo rinfo = (parseTypeName(tr2).kind == TKind::Int && isPlainNativeType(tr2)) ? infoForType(tr2) : infoForType("int-64");
                    return makeNativeT(rinfo, castIntTo(bz, "i64", tyForInfo(rinfo)));
                }
                if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                    const int n = (int)bt.shape.elemTypes.size();
                    long long k = 0;
                    if (constIntOf(e.b, k)) {
                        const long long adj = k < 0 ? k + n : k;
                        if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                        return makeNoneT();
                    }
                    bool sameType = n > 0;
                    for (const std::string& et : bt.shape.elemTypes)
                        if (!isPlainNativeType(et) || et == "tuple" || et != bt.shape.elemTypes[0]) sameType = false;
                    if (sameType) {
                        dynGone<void>("slowpath-tuple-runtime-index");  // 慢路径桩：元组运行期下标走 select 链通用展开，命中即崩溃
                        const std::string adj = fresh(), neg = fresh(), nn = fresh();
                        line(neg + " = icmp slt i64 " + iraw + ", 0");
                        line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                        line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                        CellInfo einfo = infoForType(bt.shape.elemTypes[0]);
                        std::string acc = tupleElemTVal(bt, bt.shape, 0).v;
                        for (int i = 1; i < n; ++i) {
                            const std::string ev = tupleElemTVal(bt, bt.shape, (size_t)i).v;
                            const std::string c = fresh(), sel = fresh();
                            const std::string ety = tyForInfo(einfo);
                            line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                            line(sel + " = select i1 " + c + ", " + ety + " " + ev + ", " + ety + " " + acc);
                            acc = sel;
                        }
                        return makeNativeT(einfo, acc);
                    }
                }
                return packIdxFallback();
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTTuple(int idx, const Expr& e) {
            bool can = singleTypeOf(idx) == "tuple" && !e.args.empty() && e.args.size() <= 64;
            if (can) {
                for (const int ai : e.args) {
                    const std::string tn = singleTypeOf(ai);
                    if (tn.empty() || tn == "tuple" || !isPlainNativeType(tn)) can = false;
                }
            }
            if (!can) return dynGone<TVal>("makeDynT");
            std::vector<TVal> elems;
            bool ok = true;
            for (const int ai : e.args) {
                TVal ev = emitValueT(ai);
                if (ev.isDyn() || ev.kind == CellKind::Tuple) { ok = false; elems.push_back(ev); continue; }
                elems.push_back(convertNativeToInfo(ev, infoForType(singleTypeOf(ai))));
            }
            if (!ok) {
                const int n = (int)elems.size();
                const std::string arr = fresh();
                dynGone<void>("dyn-line-emit");
                for (int i = 0; i < n; ++i) {
                    const std::string ep = fresh();
                    dynGone<void>("dyn-line-emit");
                    std::string dv;
                    if (elems[(size_t)i].isDyn()) dv = StoreEmitter(*this).emitStrEscapeCopy(elems[(size_t)i].v);
                    else dv = dynGone<std::string>("packToDyn");
                    dynGone<void>("dyn-line-emit");
                }
                return dynGone<TVal>("makeDynT");
            }
            std::vector<std::string> ets;
            for (const int ai : e.args) ets.push_back(singleTypeOf(ai));
            bool sok = false;
            TupleShape sh = shapeFromElemTypes(ets, sok);
            if (!sok) return dynGone<TVal>("makeDynT");
            return buildTupleT(elems, sh);
        }

        std::string Emitter::emitValue(int idx) {
            TVal t = emitValueT(idx);
            if (t.kind == CellKind::Tuple) return dynGone<std::string>("packToDyn");
            return dynGone<std::string>("packToDyn");
        }

        std::string Emitter::emitBinary(const Expr& e) {
            const BinOp op = (BinOp)e.op;
            // 字面量串拼接/编译期已知重复在编译期折叠成只读常量（负计数得空串，语言语义一致）。
            if (op == BinOp::Add) {
                std::string la, rb;
                if (literalStringOf(e.a, la) && literalStringOf(e.b, rb) && la.size() + rb.size() <= kFoldStrMax)
                    return foldedStringConst(la + rb);
                // 静态已知文本拼接折叠：双侧内容编译期可决定（下标读/变量/重复等）→ 池字面量
                StrCompareEmitter strCmp(*this);
                if (e.a >= 0 && e.b >= 0 && strCmp.knownTextOf(e.a, la) && strCmp.knownTextOf(e.b, rb) &&
                    la.size() + rb.size() <= kFoldStrMax)
                    return foldedStringConst(la + rb);
            }
            const std::string av = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
            if (op == BinOp::And || op == BinOp::Or) {
                const std::string c = truthyExpr(e.a, av);
                const std::string Lrhs = freshLabel(), Lshort = freshLabel(), Ljoin = freshLabel();
                if (op == BinOp::And) brIf(c, Lrhs, Lshort); else brIf(c, Lshort, Lrhs);
                block(Lshort);
                br(Ljoin);
                block(Lrhs);
                const std::string bv = e.b >= 0 ? emitValue(e.b) : std::string(noneVal());
                const std::string tg = boolTagOf(e.b, bv);
                br(Ljoin);
                block(Ljoin);
                const std::string tag = fresh();
                const std::string shortTag = op == BinOp::And ? "1" : "2";
                line(tag + " = phi i64 [ " + shortTag + ", %" + Lshort + " ], [ " + tg + ", %" + Lrhs + " ]");
                const std::string v = fresh();
                dynGone<void>("dyn-line-emit");
                return v;
            }
            std::string bv;
            bool hasB = e.b >= 0;
            if (hasB) bv = emitValue(e.b);
            else if (op == BinOp::ShiftL || op == BinOp::ShiftR) { bv = dynGone<std::string>("intConstText"); hasB = true; }
            else if (op == BinOp::RemoveFirst) { bv = dynGone<std::string>("intConstText"); hasB = true; }
            if (!hasB) return av;
            const bool fastInt = e.b >= 0 && isInt64TypeSet(e.a) && isInt64TypeSet(e.b);
            const bool fastFloat = e.b >= 0 && isFloat64TypeSet(e.a) && isFloat64TypeSet(e.b);
            const bool fastString = e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b);
            const bool fastStringInt = e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b);
            switch (op) {
                case BinOp::Add: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : fastString ? fastStringConcat(av, bv) : fastStringInt ? dynGone<std::string>("repeatStrT") : dynGone<std::string>("slowpath-binop-generic-add");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Sub: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : dynGone<std::string>("slowpath-binop-generic-sub");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Mul: return fastInt ? dynGone<std::string>("fastIntBinop") : fastFloat ? dynGone<std::string>("fastFloatBinop") : dynGone<std::string>("slowpath-binop-generic-mul");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::DivInt: return fastInt ? dynGone<std::string>("fastIntBinop") : dynGone<std::string>("slowpath-binop-generic-divint");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::DivReal: return fastFloat ? dynGone<std::string>("fastFloatBinop") : dynGone<std::string>("slowpath-binop-generic-divreal");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Mod: return fastInt ? dynGone<std::string>("fastIntBinop") : dynGone<std::string>("slowpath-binop-generic-mod");  // 慢路径桩：非快形态走 rt.binop 通用分派
                case BinOp::Pow: return dynGone<std::string>("slowpath-binop-generic-pow");  // 慢路径桩：幂走 rt.binop 通用分派
                case BinOp::Append: {
                    const std::string r = dynGone<std::string>("freshRt");
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::RemoveFirst: {
                    const std::string r = dynGone<std::string>("slowpath-binop-generic-removefirst");  // 慢路径桩：删首走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftL: {
                    const std::string r = dynGone<std::string>("slowpath-binop-generic-shiftl");  // 慢路径桩：左移走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                case BinOp::ShiftR: {
                    const std::string r = dynGone<std::string>("slowpath-binop-generic-shiftr");  // 慢路径桩：右移走 rt.binop 通用分派
                    shiftWriteback(e, r);
                    return r;
                }
                default: return dynGone<std::string>("slowpath-binop-generic-default");  // 慢路径桩：其余运算走 rt.binop 通用分派
            }
        }

        std::string Emitter::emitCompare(const Expr& e) {
            if (e.args.empty()) return dynGone<std::string>("tagConst");
            std::vector<std::string> vals;
            for (const int ai : e.args) vals.push_back(emitValue(ai));
            std::string acc;
            const size_t pairs = vals.size() - 1;
            for (size_t i = 0; i < pairs; ++i) {
                const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                std::string t;
                if (isInt64TypeSet(e.args[i]) && isInt64TypeSet(e.args[i + 1])) {
                    // rt.cmp 码口径：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
                    const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                    const std::string alo2 = fresh(), blo2 = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    t = fresh();
                    line(t + " = icmp " + pred + " i64 " + alo2 + ", " + blo2);
                } else if (isFloat64TypeSet(e.args[i]) && isFloat64TypeSet(e.args[i + 1])) {
                    // float-64 直算：按运算符直发单个 fcmp 谓词（oeq/une/olt/ogt/ole/oge），禁三路展开（同 emitCompareT）
                    const std::string ad = fresh(), bd = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    const char* fpred = code == 0 ? "oeq" : code == 1 ? "une" : code == 2 ? "olt" : code == 3 ? "ogt" : code == 4 ? "ole" : "oge";
                    t = fresh();
                    line(t + " = fcmp " + std::string(fpred) + " double " + ad + ", " + bd);
                } else if ((isStringTypeSet(e.args[i]) && isStringTypeSet(e.args[i + 1])) ||
                           (isBytesTypeSet(e.args[i]) && isBytesTypeSet(e.args[i + 1]))) {
                    // string/bytes 直算：minlen memcmp + 长度破平，与 rt.cmp strpath 逐项一致
                    const std::string pa = fresh(), pb = fresh(), la = fresh(), lb = fresh();
                    const std::string lalt = fresh(), minlen = fresh(), m = fresh();
                    const std::string meq = fresh(), mneg = fresh(), leneq = fresh();
                    const std::string slt = fresh(), seq = fresh(), o1 = fresh(), ord = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                    line(lalt + " = icmp ult i64 " + la + ", " + lb);
                    line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                    line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                    line(meq + " = icmp eq i32 " + m + ", 0");
                    line(mneg + " = icmp slt i32 " + m + ", 0");
                    line(leneq + " = icmp eq i64 " + la + ", " + lb);
                    const std::string t1 = fresh(), t2 = fresh();
                    line(t1 + " = and i1 " + meq + ", " + lalt);
                    line(slt + " = or i1 " + mneg + ", " + t1);
                    line(seq + " = and i1 " + meq + ", " + leneq);
                    line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                    line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                    (void)t2;
                    t = cmpFromOrd(code, ord);
                } else {
                    t = fresh();
                    dynGone<void>("dyn-line-emit");
                }
                if (acc.empty()) acc = t;
                else {
                    const std::string na = fresh();
                    line(na + " = and i1 " + acc + ", " + t);
                    acc = na;
                }
            }
            if (acc.empty()) return dynGone<std::string>("tagConst");
            return boolFromCond(acc);
        }

    }  // namespace detail
}  // namespace rp::cli
