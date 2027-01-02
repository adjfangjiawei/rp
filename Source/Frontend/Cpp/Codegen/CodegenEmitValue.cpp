#include "CodegenEmitter.h"
#include "CallEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "StrCompare.h"
#include <stdexcept>

// Emitter 方法定义：表达式发射主干（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        Emitter::TVal Emitter::emitValueT(int idx) {
            TVal r = emitValueTCore(idx);
            if (!r.isDyn() && pf) {
                if (r.kind == CellKind::Str && r.lenVal.empty()) {
                    const long long L = exprStrLen(idx);
                    if (L >= 0) r.lenVal = std::to_string(L);
                } else if (r.kind == CellKind::Tuple && idx >= 0 && idx < (int)pf->exprs.size()) {
                    const Expr& ex = pf->exprs[(size_t)idx];
                    const int n = (int)r.shape.elemTypes.size();
                    if (n > 0 && (int)ex.strElemLens.size() == n) {
                        const auto fit = tupleElemFacts.find(r.v);
                        bool need = fit == tupleElemFacts.end();
                        if (!need)
                            for (int i = 0; i < n; ++i)
                                if (r.shape.elemTypes[(size_t)i] == "string" && fit->second[(size_t)i].second.empty() &&
                                    ex.strElemLens[(size_t)i] >= 0) { need = true; break; }
                        if (need) {
                            std::vector<std::pair<int, std::string>> facts;
                            for (int i = 0; i < n; ++i) {
                                int aux = -1;
                                std::string lv;
                                if (fit != tupleElemFacts.end() && i < (int)fit->second.size()) {
                                    aux = fit->second[(size_t)i].first;
                                    lv = fit->second[(size_t)i].second;
                                }
                                if (lv.empty() && ex.strElemLens[(size_t)i] >= 0)
                                    lv = std::to_string(ex.strElemLens[(size_t)i]);
                                facts.emplace_back(aux, lv);
                            }
                            tupleElemFacts[r.v] = std::move(facts);
                        }
                    }
                }
            }
            return r;
        }

        Emitter::TVal Emitter::emitValueTCore(int idx) {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return dynGone<TVal>("makeDynT");
            {   // 静态已知文本折叠：string/bytes 内容编译期可决定 → 池字面量（操作数不发射、不物化；
                // 覆盖下标读/嵌套下标/拼接/重复等纯形态，守卫与比较折叠同口径 resolveKnownText）
                const std::string tt = singleTypeOf(idx);
                if (tt == "string" || tt == "bytes") {
                    StrCompareEmitter strCmp(*this);
                    TVal folded;
                    if (strCmp.tryEmitKnownString(idx, folded)) return folded;
                }
            }
            const Expr& e = pf->exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal: return emitValueTLiteral(idx, e);
                case ExprKind::Name: return emitValueTName(idx, e);
                case ExprKind::DotIndex:
                    return emitValueTDotIndex(idx, e);

                case ExprKind::Index:
                    return emitValueTIndex(idx, e);

                case ExprKind::Unary: return emitValueTUnary(idx, e);
                case ExprKind::Binary: return emitBinaryT(idx, e);
                case ExprKind::Compare: return emitCompareT(idx, e);
                case ExprKind::Assign: return emitValueTAssign(idx, e);
                case ExprKind::Tuple:
                    return emitValueTTuple(idx, e);

                case ExprKind::Call: return CallEmitter(*this).emitCallT(e, idx, nullptr);
                case ExprKind::ArrowChain: return emitValueTArrowChain(idx, e);
                case ExprKind::ArrowSeg: return emitValueTArrowSeg(idx, e);
                default: return dynGone<TVal>("makeDynT");
            }
        }

        Emitter::TVal Emitter::emitValueTLiteral(int idx, const Expr& e) {
            std::string sym;
            if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                sym = litSymFor(fileId, 'e', idx, e.textValue, e.basicKind == BasicKind::Bytes);
            return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
        }

        Emitter::TVal Emitter::emitValueTName(int idx, const Expr& e) {
            if (e.bindModule) return dynGone<TVal>("makeDynT");
            TVal ov;
            if (inlineParamOf(e, ov)) return ov;  // 参数代入内联：形参读直取实参值
            {   // F: FlatPieces 跟踪变量读点（切片直取；三片先物化）
                TVal ftv;
                if (FlatPiecesEmitter(*this).valueOfName(idx, e, ftv)) return ftv;
            }
            const std::string ptr = addrOfName(e);
            if (!ptr.empty()) {
                TVal tv = loadPoolViewT(e, ptr);
                if (e.repBase >= 0 && !e.repRuntime && e.repFactor >= 0 &&
                    (tv.kind == CellKind::Str || tv.kind == CellKind::Bytes)) {
                    const long long totLen = e.repBase * e.repFactor;
                    if (tv.kind == CellKind::Bytes) {
                        const std::string bp = extractField("%rp.Bytes", tv.v, 0);
                        const std::string bo = extractField("%rp.Bytes", tv.v, 1);
                        const std::string bow = extractField("%rp.Bytes", tv.v, 3);
                        tv.v = makeBytesFromParts(bp, bo, std::to_string(totLen), bow, tv.aux).v;
                    } else {
                        const std::string bp = extractField("%rp.Str", tv.v, 0);
                        tv.v = makeStrFromParts(bp, std::to_string(totLen), tv.aux).v;
                    }
                    tv.lenVal = std::to_string(totLen);
                    tv.repBase = e.repBase;
                }
                return tv;
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTUnary(int idx, const Expr& e) {
            if (e.op == (uint8_t)UnOp::Not) {
                // 布尔化简器之双重否定: 外层 ! 的操作数仅被内层求值一次, !!x 与 x 同值同求值次数;
                // 操作数为布尔字面量时直接取反常量(emitValueT 对字面量本身不发射指令)。
                if (e.a >= 0) {
                    const Expr& inner = pf->exprs[(size_t)e.a];
                    if (inner.kind == ExprKind::Unary && inner.op == (uint8_t)UnOp::Not && inner.a >= 0)
                        return asBoolT(emitValueT(inner.a), inner.a);
                }
                bool litV = false;
                if (boolLiteralOf(e.a, litV, 0)) return makeBoolT(litV ? "false" : "true");
                TVal at = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
                std::string c = truthyT(at, e.a);
                if (c.empty()) c = truthyExpr(e.a, dynGone<std::string>("packToDyn"));
                const std::string nc = fresh();
                line(nc + " = xor i1 " + c + ", true");
                return makeBoolT(nc);
            }
            const std::string ta = singleTypeOf(e.a);
            const std::string tr = singleTypeOf(idx);
            const TKind ca = parseTypeName(ta).kind;
            if ((ca == TKind::Int || ca == TKind::Float) && tr == ta && isPlainNativeType(tr)) {
                TVal at = emitValueT(e.a);
                if (!at.isDyn() && parseTypeName(at.typeName).kind == ca) {
                    CellInfo rinfo = infoForType(tr);
                    if (ca == TKind::Int) {
                        // 取负按操作数自身类型直算（守卫已要求结果类型 == 操作数类型），不经 i128 往返。
                        const std::string x = fresh();
                        line(x + " = sub nsw " + at.ty + " 0, " + at.v);
                        return makeNativeT(rinfo, x);
                    }
                    if (tr == "float-64" && at.ty == "double" && !at.v.empty() && at.v[0] != '%') {
                        char* endp = nullptr;
                        const double fv0 = std::strtod(at.v.c_str(), &endp);
                        if (endp == at.v.c_str() + at.v.size() && std::isfinite(fv0))
                            return makeNativeT(rinfo, formatDoubleIr(-fv0));
                    }
                    const std::string x = fresh();
                    line(x + " = fneg " + at.ty + " " + at.v);
                    return makeNativeT(rinfo, castFloatTo(x, at.ty, tyForInfo(rinfo)));
                }
                return dynGone<TVal>("makeDynT");
            }
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::emitValueTAssign(int idx, const Expr& e) {
            if (e.b >= 0 && e.b < (int)pf->exprs.size()) {
                const Expr& rv = pf->exprs[(size_t)e.b];
                if (rv.funcValue) {
                    if (e.funcSlotConstFile >= 0) return makeNoneT();  // 目标常量化：不落格
                    TVal v = rv.funcRefFile >= 0 ? CallEmitter(*this).funcPtrConstT(rv.funcRefFile, rv.funcRefFunc)
                             : rv.funcSlotStored ? dynGone<TVal>("makeDynT")
                                                 : CallEmitter(*this).funcPtrConstT(rv.funcSlotConstFile, rv.funcSlotConstFunc);
                    if (e.a >= 0) StoreEmitter(*this).storeToExpr(e.a, v.v, e.b);
                    return v;
                }
            }
            if (e.b >= 0 && e.a >= 0) {
                const Expr& rv9 = pf->exprs[(size_t)e.b];
                const Expr& tg9 = pf->exprs[(size_t)e.a];
                if (rv9.repBase >= 0 && tg9.kind == ExprKind::Name) {
                    const std::string dst9 = addrOfName(tg9);
                    if (!dst9.empty() && dst9[0] != '@') {
                        TVal v = emitValueT(e.b);
                        TVal bt = v;
                        bt.lenVal = std::to_string(rv9.repBase);
                        StoreEmitter(*this).storeTyped(dst9, bt, StoreEmitter(*this).infoForPtr(dst9), -1, false);
                        const std::string dk9 = addrOfName(tg9);
                        if (rv9.repRuntime) {
                            const int srcRoot = rv9.kind == ExprKind::ArrowSeg ? rv9.a : e.b;
                            bool copied = false;
                            if (srcRoot >= 0 && pf->exprs[(size_t)srcRoot].kind == ExprKind::Name && !snapPtrOf(srcRoot).empty()) {
                                const std::string sk9 = addrOfName(pf->exprs[(size_t)srcRoot]);
                                storeSnapVal(dk9, loadSnapVal(sk9));
                                copied = true;
                            }
                            if (!copied) {
                                const auto it9 = repTotalRegByExpr.find(e.b);
                                if (it9 != repTotalRegByExpr.end()) storeSnapVal(dk9, it9->second);
                            }
                        } else {
                            storeSnapVal(dk9, std::to_string(rv9.repFactor));
                        }
                        return v;
                    }
                }
            }
            if (e.b >= 0 && e.a >= 0) {
                const Expr& tgt0 = pf->exprs[(size_t)e.a];
                if (tgt0.kind == ExprKind::Name) {
                    const std::string ptr0 = addrOfName(tgt0);
                    bool tgt0Const = false;
                    if (!ptr0.empty() && ptr0[0] == '@') {
                        computeKinds();
                        tgt0Const = constCellBySym.count(stripCopySuffix(ptr0.substr(1))) > 0 ||
                                      ssaForwardKeys.count(stripCopySuffix(ptr0.substr(1))) > 0;
                    }
                    if (!ptr0.empty() && !tgt0Const) {
                        const CellInfo inf0 = StoreEmitter(*this).infoForPtr(ptr0);
                        std::string text;
                        if (inf0.kind == CellKind::Str && inf0.inlineLen > 0 &&
                            constStringOfExpr(e.b, text) && (long long)text.size() <= inf0.inlineLen) {
                            return StoreEmitter(*this).storeInlineText(ptr0, inf0, text);
                        }
                    }
                }
            }
            TVal v = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
            if (e.a >= 0) {
                const Expr& tgt = pf->exprs[(size_t)e.a];
                if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                    const std::string ptr = addrOfName(tgt);
                    if (!ptr.empty() && ptr[0] == '@') {
                        computeKinds();
                        const std::string skey = stripCopySuffix(ptr.substr(1));
                        if (constCellBySym.count(skey)) return v;  // 编译期常量格零存储：赋值不落格（RHS 已发射求值）
                        if (ssaForwardKeys.count(skey)) {
                            ssaForwardBySym[skey] = v;  // SSA 直传：赋值登记寄存器值
                            // 环携带格必须同时落格：环头擦直传条目后条件重装载读格（落格是正确性下界，寄存器值仍供同轮后续读复用）
                            if (fwdLoopWrittenKeys.count(skey)) StoreEmitter(*this).storeTyped(ptr, v, StoreEmitter(*this).infoForPtr(ptr), e.a);
                            return v;
                        }
                        if (regTagKeys.count(skey)) {
                            // 寄存器 tag 写：字面量选项码直入寄存器、零存储（池格由右值发射建）；
                            // 运行时 int-64 右值（kind3 选项）：tag 置 kind3 码、载荷寄存器 v 登记 regPayloadBySym，汇合处同点 phi
                            const Expr& rve = pf->exprs[(size_t)e.b];
                            RegTagOption io{0, ""};
                            bool have = true;
                            if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::String) io = {1, rve.textValue};
                            else if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::Int) io = {2, rve.intText};
                            else if (rve.kind == ExprKind::Literal && rve.basicKind == BasicKind::None) io = {0, ""};
                            else have = false;
                            if (have) {
                                int code = 0;
                                const auto& opts = regTagOptions[skey];
                                bool foundIo = false;
                                for (size_t oi2 = 0; oi2 < opts.size(); ++oi2)
                                    if (opts[oi2].kind == io.kind && opts[oi2].text == io.text) { code = (int)oi2; foundIo = true; break; }
                                if (!foundIo) dynGone<void>("regtag-opt-missing");  // 准入保证：字面量写必有对应选项，禁静默默认码 0（曾致输出错值）
                                regTagBySym[skey] = std::to_string(code);
                                TVal tr; tr.kind = CellKind::I64; tr.typeName = "int-64"; tr.ty = "i64"; tr.v = std::to_string(code);
                                return tr;
                            }
                            {
                                const auto& opts = regTagOptions[skey];
                                for (size_t oi2 = 0; oi2 < opts.size(); ++oi2) {
                                    if (opts[oi2].kind != 3) continue;
                                    if (v.ty != "i64" || v.isDyn() || v.v.empty())
                                        dynGone<void>("regtag-payload-dyn");  // 准入按静态单成员 int-64：运行时须原生 i64 SSA 载荷
                                    regTagBySym[skey] = std::to_string(oi2);
                                    regPayloadBySym[skey] = v.v;
                                    return v;  // 赋值表达式值即 int 载荷本身
                                }
                                dynGone<void>("regtag-opt-missing");  // 准入保证：右值形态必有对应选项（不得落格：regTag 键无静态格）
                            }
                        }
                    }
                    if (!ptr.empty()) {
                        CellInfo info = StoreEmitter(*this).infoForPtr(ptr);
                        if (info.native()) return StoreEmitter(*this).storeTyped(ptr, v, info, e.b);
                        StoreEmitter(*this).storeTo(ptr, dynGone<std::string>("packToDyn"), typeNeedsCopy(e.b), e.b);
                        return v;
                    }
                } else if (tgt.kind == ExprKind::Index) {
                    if (storeNativeIndexWrite(tgt, v, e.b)) return v;
                }
                StoreEmitter(*this).storeToExpr(e.a, dynGone<std::string>("packToDyn"), e.b);
            }
            return v;
        }

        Emitter::TVal Emitter::emitValueTArrowChain(int idx, const Expr& e) {
            // 整型箭头链原生化：基为原生 i64 名、每段单 ↑/↓（右整数或缺省 1）、段右不读基格时一次载入连加减、末一次写回
            if (!e.args.empty()) {
                const Expr& s0 = pf->exprs[(size_t)e.args[0]];
                if (s0.kind == ExprKind::ArrowSeg && s0.a >= 0) {
                    const Expr& be = pf->exprs[(size_t)s0.a];
                    if ((be.kind == ExprKind::Name || be.kind == ExprKind::DotIndex) &&
                        be.bindKind != VarBinding::Param &&
                        parseTypeName(singleTypeOf(s0.a)).kind == TKind::Int) {
                        const std::string basePtr = addrOfName(be);
                        bool ok = !basePtr.empty();
                        for (int si : e.args) {
                            const Expr& sg = pf->exprs[(size_t)si];
                            if (sg.kind != ExprKind::ArrowSeg || sg.a != s0.a ||
                                !(sg.arrowRun == "\xE2\x86\x91" || sg.arrowRun == "\xE2\x86\x93")) { ok = false; break; }
                            if (sg.b >= 0 && (parseTypeName(singleTypeOf(sg.b)).kind != TKind::Int ||
                                exprReadsPtr(sg.b, basePtr))) { ok = false; break; }
                        }
                        if (ok) {
                            TVal lt = emitValueT(s0.a);
                            if (!lt.isDyn() && lt.ty == "i64") {
                                std::string cur = lt.v;
                                for (int si : e.args) {
                                    const Expr& sg = pf->exprs[(size_t)si];
                                    std::string delta = "1";
                                    if (sg.b >= 0) { TVal rt2 = emitValueT(sg.b); delta = int64OfT(rt2, sg.b); }
                                    const std::string res = fresh();
                                    line(res + " = " + std::string(sg.arrowRun == "\xE2\x86\x91" ? "add nsw" : "sub nsw") + " i64 " + cur + ", " + delta);
                                    cur = res;
                                }
                                TVal r = lt; r.v = cur;
                                writebackT(s0, r);  // 直传登记在 writebackT 内统一处理
                                return r;
                            }
                        }
                    }
                }
            }
            TVal last = makeNoneT();
            for (int si : e.args) last = emitValueT(si);
            return last;
        }

        Emitter::TVal Emitter::emitValueTArrowSeg(int idx, const Expr& e) {
            // 整型单箭头原生化：原生 i64 名直加减直写格，不经通用值拆装
            if ((e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93") && e.a >= 0 &&
                parseTypeName(singleTypeOf(e.a)).kind == TKind::Int) {
                const Expr& le0 = pf->exprs[(size_t)e.a];
                if ((le0.kind == ExprKind::Name || le0.kind == ExprKind::DotIndex) && le0.bindKind != VarBinding::Param) {
                    TVal lt = emitValueT(e.a);
                    if (!lt.isDyn() && lt.ty == "i64") {
                        std::string delta = "1";
                        bool ok = true;
                        if (e.b >= 0) {
                            if (parseTypeName(singleTypeOf(e.b)).kind != TKind::Int) ok = false;
                            else { TVal rt2 = emitValueT(e.b); delta = int64OfT(rt2, e.b); if (delta.empty()) ok = false; }
                        }
                        if (ok) {
                            const std::string res = fresh();
                            line(res + " = " + std::string(e.arrowRun == "\xE2\x86\x91" ? "add nsw" : "sub nsw") + " i64 " + lt.v + ", " + delta);
                            TVal r = lt; r.v = res;
                            writebackT(e, r);  // 直传登记在 writebackT 内统一处理（准入格登记、环携带格兼落格）
                            return r;
                        }
                    }
                }
            }
            // 单 ↑ 字符串拼接形态原生化：接字符串=拼接，左值为可写回名称时写回；
            // 接整数的重复值形态旧发射链已整链删除、走崩溃桩（print 编译期已知重复直打见 PrintStmt P11 拦截）。
            if (e.arrowRun == "\xE2\x86\x91" && e.a >= 0 && e.b >= 0 && singleTypeOf(idx) == "string") {
                const std::string ta = singleTypeOf(e.a), tb = singleTypeOf(e.b);
                const Expr& le = pf->exprs[(size_t)e.a];
                if (le.kind != ExprKind::Index) {
                    const bool wb = le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex;
                    if (ta == "string" && tb == "string") {
                        TVal lt = emitValueT(e.a);
                        TVal rt2 = emitValueT(e.b);
                        TVal r = concatStrT(lt, rt2, e.a, e.b);
                        if (!r.isDyn()) { if (wb) writebackT(e, r); return r; }  // 直传登记在 writebackT 内统一处理
                    }
                }
            }
            // 假变长重复（单 ↑ 接整型）：只更新溯源——基字节不动，快照总份数落快照槽/登记表达式寄存器；
            // 返回基值视图（静态时长度字段改总长，仅供 len 等长度消费者；字节消费者走打印/赋值拦截按基长拷）
            if (e.arrowRun == "\xE2\x86\x91" && e.repBase >= 0 && e.a >= 0) {
                TVal lt = emitValueT(e.a);
                std::string total;
                if (e.b < 0) {
                    if (e.repRuntime) {
                        const std::string pk = addrOfName(pf->exprs[(size_t)e.a]);
                        const std::string pv = pk.empty() ? std::string("1") : loadSnapVal(pk);
                        const std::string t2 = fresh();
                        line(t2 + " = mul nsw i64 " + pv + ", 2");
                        total = t2;
                    } else total = std::to_string(e.repFactor);
                } else if (e.repRuntime) {
                    TVal ct = emitValueT(e.b);
                    const std::string cv = int64OfT(ct, e.b);
                    const std::string t1 = fresh();
                    line(t1 + " = add nsw i64 " + cv + ", 1");
                    const std::string t2 = fresh();
                    line(t2 + " = icmp slt i64 " + t1 + ", 0");
                    const std::string t3 = fresh();
                    line(t3 + " = select i1 " + t2 + ", i64 0, i64 " + t1);
                    total = t3;
                } else total = std::to_string(e.repFactor);
                const Expr& le2 = pf->exprs[(size_t)e.a];
                if (le2.kind == ExprKind::Name) {
                    const std::string lk = addrOfName(le2);
                    if (!lk.empty()) storeSnapVal(lk, total);
                }
                if (e.repRuntime) { repTotalRegByExpr[idx] = total; lt.repTotal = total; lt.repBase = e.repBase; }
                if (!e.repRuntime && e.repFactor >= 0) {
                    const long long totLen = e.repBase * e.repFactor;
                    if (singleTypeOf(idx) == "bytes") {
                        const std::string bp = extractField("%rp.Bytes", lt.v, 0);
                        const std::string bo = extractField("%rp.Bytes", lt.v, 1);
                        const std::string bow = extractField("%rp.Bytes", lt.v, 3);
                        lt.v = makeBytesFromParts(bp, bo, std::to_string(totLen), bow, lt.aux).v;
                    } else {
                        const std::string bp = extractField("%rp.Str", lt.v, 0);
                        lt.v = makeStrFromParts(bp, std::to_string(totLen), lt.aux).v;
                    }
                    lt.lenVal = std::to_string(totLen);
                    lt.repBase = e.repBase;
                }
                return lt;
            }
            return dynGone<TVal>("makeDynT");
        }


    }  // namespace detail
}  // namespace rp::cli
