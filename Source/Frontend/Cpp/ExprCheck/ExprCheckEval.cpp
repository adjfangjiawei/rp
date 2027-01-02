#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {


        std::optional<KnownSeq> ExprCheckCtx::knownSeqOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
                const Expr& e = pf.exprs[(size_t)idx];
                switch (e.kind) {
                    case ExprKind::Literal:
                        if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes) return fromBytes(e.textValue);
                        return std::nullopt;
                    case ExprKind::Name:
                    case ExprKind::DotIndex: {
                        // 元组数值点取（.0/.1…）：元素序列优先于整格序列
                        if (e.kind == ExprKind::DotIndex && e.a >= 0 && e.parts.size() == 1 &&
                            !e.parts[0].empty() && e.parts[0].find_first_not_of("0123456789-") == std::string::npos) {
                            const std::vector<std::optional<KnownSeq>> elems = elemSeqsOfExpr(pf, e.a, env, fid);
                            if (!elems.empty()) {
                                long long k = 0;
                                try { k = std::stoll(e.parts[0]); } catch (...) { k = -1; }
                                const long long n = (long long)elems.size();
                                const long long adj = k < 0 ? k + n : k;
                                if (adj >= 0 && adj < n) return elems[(size_t)adj];
                                return std::nullopt;
                            }
                        }
                        const std::string key = keyOfExpr(e, fid);
                        if (key.empty()) return std::nullopt;
                        return chainSeq(env, key);
                    }
                    case ExprKind::Tuple: {
                        KnownSeq ks;
                        ks.lo = 0;
                        ks.hi = (long long)e.args.size() - 1;
                        return ks;
                    }
                    case ExprKind::Binary: {
                        if ((BinOp)e.op == BinOp::Add || (BinOp)e.op == BinOp::Append) {
                            if (e.b < 0) return std::nullopt;
                            return concatSeqs(knownSeqOfExpr(pf, e.a, env, fid),
                                              knownSeqOfExpr(pf, e.b, env, fid));
                        }
                        return std::nullopt;
                    }
                    case ExprKind::ArrowSeg: {
                        // 节点已回填溯源（检查期定格）时直接采用之：此时 env 中左操作数已是写回后的序列，
                        // 再走 knownSeqArrow 会把总份数二次相乘（如 a↑5 复算为 36 份）；未回填才按当前 env 推导
                        if (e.repBase >= 0) {
                            KnownSeq ks;
                            ks.repBase = e.repBase;
                            ks.repFactor = e.repRuntime ? -1 : e.repFactor;
                            ks.repRuntime = e.repRuntime;
                            ks.repCountParam = e.repCountParam;
                            if (e.repRuntime) { ks.lo = 0; ks.hi = -1; }
                            else { ks.lo = 0; ks.hi = e.repBase * e.repFactor - 1; }
                            if (e.a >= 0) {
                                const std::optional<KnownSeq> inner = knownSeqOfExpr(pf, e.a, env, fid);
                                if (inner && inner->hasBytes && (long long)inner->bytes.size() >= e.repBase) {
                                    ks.hasBytes = true;
                                    ks.bytes.assign(inner->bytes.begin(), inner->bytes.begin() + (size_t)e.repBase);
                                }
                            }
                            return ks;
                        }
                        return knownSeqArrow(pf, idx, env, fid);
                    }
                    case ExprKind::Index:
                        return knownSeqIndex(pf, idx, env, fid);
                    case ExprKind::Call:
                        return knownSeqCall(pf, idx, env, fid);
                    default:
                        return std::nullopt;
                }
        }

        std::optional<KnownSeq> ExprCheckCtx::knownSeqArrow(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            const Expr& e = pf.exprs[(size_t)idx];
            std::optional<KnownSeq> cur = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
            if (!cur) return std::nullopt;
            std::vector<std::pair<char, int>> groups;
            for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                else groups.emplace_back(ch, 1);
            }
            for (const auto& [ch, k] : groups) {
                if (ch != 'u' || k != 1) return std::nullopt;  // 字符串只有单 ↑ 合法（检查期已保证）
                const long long baseLen = cur->repBase >= 0 ? cur->repBase : seqLenOf(*cur);
                const bool prevRt = cur->repRuntime;
                const long long prevFactor = prevRt ? -1 : (cur->repBase >= 0 ? cur->repFactor : 1);
                auto mkRuntimeRep = [&]() {
                    KnownSeq ks;
                    ks.lo = 0; ks.hi = -1;
                    ks.repBase = baseLen; ks.repFactor = -1; ks.repRuntime = true;
                    // 计次来源形参（return 传播：调用方据此由实参寄存器派生快照，规范 3.15）：
                    // 本段次数为形参名时记其下标；无次数段（自重复）承接前序溯源
                    if (e.b >= 0 && e.b < (int)pf.exprs.size()) {
                        const Expr& ce9 = pf.exprs[(size_t)e.b];
                        if (ce9.kind == ExprKind::Name && ce9.bindKind == VarBinding::Param)
                            ks.repCountParam = ce9.bindParam;
                    }
                    if (ks.repCountParam < 0 && cur) ks.repCountParam = cur->repCountParam;
                    return ks;
                };
                auto mkEmptyRep = [&]() {
                    KnownSeq ks;
                    ks.lo = 0; ks.hi = -1; ks.hasBytes = true;
                    ks.repBase = baseLen; ks.repFactor = 0; ks.repRuntime = false;
                    return ks;
                };
                if (e.b < 0) {
                    if (!prevRt && seqLenOf(*cur) == 0) {
                        // 自重复空串成一个空格（语言篇自重复定版语义；其运行时发射旧链已整链删除）
                        KnownSeq ks;
                        ks.lo = 0;
                        ks.hi = 0;
                        ks.hasBytes = true;
                        ks.bytes = {' '};
                        cur = ks;
                    } else if (baseLen == 0) {
                        cur = mkEmptyRep();
                    } else if (prevRt) {
                        cur = mkRuntimeRep();
                    } else {
                        cur = repeatSeq(*cur, 2);  // 自重复：再加一份自有拷贝
                        if (cur) { cur->repBase = baseLen; cur->repFactor = prevFactor * 2; }
                    }
                } else if (const std::optional<long long> c = knownIntOfExpr(pf, e.b, env, fid)) {
                    const long long mult = *c < 0 ? 0 : *c + 1;
                    if (mult == 0 || baseLen == 0) {
                        cur = mkEmptyRep();
                    } else if (prevRt) {
                        cur = mkRuntimeRep();
                    } else {
                        cur = repeatSeq(*cur, mult);
                        if (cur) { cur->repBase = baseLen; cur->repFactor = prevFactor * mult; }
                    }
                } else {
                    bool rightInt = false;
                    if (e.b < (int)pf.exprs.size()) {
                        const Expr& re2 = pf.exprs[(size_t)e.b];
                        if (!re2.typeSet.empty()) {
                            rightInt = true;
                            for (const std::string& m : re2.typeSet)
                                if (parseTypeName(m).kind != TKind::Int) { rightInt = false; break; }
                        }
                    }
                    if (rightInt) {
                        if (baseLen < 0) return std::nullopt;
                        cur = baseLen == 0 ? mkEmptyRep() : mkRuntimeRep();
                    } else {
                        cur = concatSeqs(cur, knownSeqOfExpr(pf, e.b, env, fid));
                    }
                }
                if (!cur) return std::nullopt;
            }
            return cur;
        }

        std::optional<KnownSeq> ExprCheckCtx::knownSeqIndex(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            const Expr& e = pf.exprs[(size_t)idx];
            const Expr* baseE = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
            bool baseIsTuple = false, baseIsString = false;
            if (baseE) for (const std::string& m : baseE->typeSet) {
                if (m == "tuple") baseIsTuple = true;
                if (m == "string") baseIsString = true;
            }
            const std::optional<long long> ci = e.b >= 0 ? knownIntOfExpr(pf, e.b, env, fid) : std::nullopt;
            if (baseIsTuple && !baseIsString) {
                const std::vector<std::optional<KnownSeq>> elems = elemSeqsOfExpr(pf, e.a, env, fid);
                if (elems.empty() || !ci) return std::nullopt;
                const long long n = (long long)elems.size();
                const long long adj = *ci < 0 ? *ci + n : *ci;
                if (adj < 0 || adj >= n) return std::nullopt;
                return elems[(size_t)adj];
            }
            const std::optional<KnownSeq> bs = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
            if (!bs) {
                // 长度恒 1（在界时取一字符）：单 string 型基即可
                if (baseIsString) {
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = 0;
                    return ks;
                }
                return std::nullopt;
            }
            if (!ci) {
                KnownSeq ks;
                ks.lo = 0;
                ks.hi = 0;
                return ks;
            }
            if (*ci < bs->lo || *ci > bs->hi) return std::nullopt;
            if (bs->hasBytes && *ci - bs->lo < (long long)bs->bytes.size()) {
                KnownSeq ks;
                ks.lo = 0;
                ks.hi = 0;
                ks.hasBytes = true;
                ks.bytes = {bs->bytes[(size_t)(*ci - bs->lo)]};
                return ks;
            }
            KnownSeq ks;
            ks.lo = 0;
            ks.hi = 0;
            return ks;
        }

        std::vector<std::optional<KnownSeq>> ExprCheckCtx::elemSeqsOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Tuple: {
                    std::vector<std::optional<KnownSeq>> r;
                    for (const int ai : e.args) r.push_back(knownSeqOfExpr(pf, ai, env, fid));
                    return r;
                }
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    const std::string key = keyOfExpr(e, fid);
                    if (key.empty()) return {};
                    const std::optional<std::vector<std::optional<KnownSeq>>> v = chainElems(env, key);
                    return v ? *v : std::vector<std::optional<KnownSeq>>{};
                }
                case ExprKind::Call: {
                    if (e.callSite < 0 || e.callSite >= (int)pf.calls.size()) return {};
                    const CallSite& cs = pf.calls[(size_t)e.callSite];
                    if (cs.targetFunc < 0 || cs.targetFile < 0 || cs.targetFile >= (int)retSeqs.size()) return {};
                    const FunctionDecl& tfn = funcOf(cs.targetFile, cs.targetFunc);
                    std::vector<int> outs;
                    for (size_t pi = 0; pi < tfn.params.size(); ++pi)
                        if (tfn.params[pi].output) outs.push_back((int)pi);
                    std::vector<std::optional<KnownSeq>> r;
                    if (outs.size() == 1) {
                        const ParSeqFact& f = retSeqs[(size_t)cs.targetFile][(size_t)cs.targetFunc];
                        r.push_back((f.seen && !f.dead) ? f.v : std::nullopt);
                        return r;
                    }
                    const std::vector<ParSeqFact>& rf = retElems[(size_t)cs.targetFile][(size_t)cs.targetFunc];
                    for (size_t i = 0; i < outs.size(); ++i) {
                        if (i < rf.size() && rf[i].seen && !rf[i].dead) r.push_back(rf[i].v);
                        else r.push_back(std::nullopt);
                    }
                    return r;
                }
                default:
                    return {};
            }
        }

        std::optional<long long> ExprCheckCtx::knownIntOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal: {
                    long long n = 0;
                    if (parseLitInt(e, n)) return n;
                    return std::nullopt;
                }
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    const std::string key = keyOfExpr(e, fid);
                    if (key.empty()) return std::nullopt;
                    return chainInt(env, key);
                }
                case ExprKind::Unary: {
                    if (e.op != (uint8_t)UnOp::Neg || e.a < 0) return std::nullopt;
                    const std::optional<long long> v = knownIntOfExpr(pf, e.a, env, fid);
                    if (!v || *v == (-9223372036854775807LL - 1)) return std::nullopt;
                    return -*v;
                }
                case ExprKind::Binary: {
                    if (e.b < 0) return std::nullopt;
                    const std::optional<long long> a = knownIntOfExpr(pf, e.a, env, fid);
                    const std::optional<long long> b = knownIntOfExpr(pf, e.b, env, fid);
                    if (!a || !b) return std::nullopt;
                    switch ((BinOp)e.op) {
                        case BinOp::Add: return fitLL((__int128)*a + *b);
                        case BinOp::Sub: return fitLL((__int128)*a - *b);
                        case BinOp::Mul: return fitLL((__int128)*a * *b);
                        case BinOp::DivInt: if (*b == 0) return std::nullopt; return *a / *b;
                        case BinOp::Mod: if (*b == 0) return std::nullopt; return *a % *b;
                        case BinOp::Pow: {
                            if (*b < 0 || *b > 31) return std::nullopt;
                            __int128 r = 1;
                            for (long long i2 = 0; i2 < *b; ++i2) r *= *a;
                            return fitLL(r);
                        }
                        case BinOp::ShiftL: if (*b < 0 || *b > 62) return std::nullopt; return fitLL((__int128)*a << *b);
                        case BinOp::ShiftR: if (*b < 0 || *b > 62) return std::nullopt; return fitLL((__int128)*a >> *b);
                        default: return std::nullopt;
                    }
                }
                case ExprKind::ArrowSeg: {
                    std::optional<long long> x = e.a >= 0 ? knownIntOfExpr(pf, e.a, env, fid) : std::nullopt;
                    if (!x) return std::nullopt;
                    std::vector<std::pair<char, int>> groups;
                    for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                        const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                        const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                        const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                        if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                        else groups.emplace_back(ch, 1);
                    }
                    for (const auto& [ch, k] : groups) {
                        if (e.b >= 0) {
                            const std::optional<long long> c = knownIntOfExpr(pf, e.b, env, fid);
                            if (!c) return std::nullopt;
                            if (ch == 'u' && k == 1) x = fitLL((__int128)*x + *c);
                            else if (ch == 'u' && k == 2) x = fitLL((__int128)*x * *c);
                            else if (ch == 'd' && k == 1) x = fitLL((__int128)*x - *c);
                            else return std::nullopt;
                        } else {
                            if (ch == 'u' && k == 1) x = fitLL((__int128)*x + 1);
                            else if (ch == 'd' && k == 1) x = fitLL((__int128)*x - 1);
                            else return std::nullopt;
                        }
                        if (!x) return std::nullopt;
                    }
                    return x;
                }
                case ExprKind::Call: {
                    if (e.parts.size() != 1 || e.args.empty()) return std::nullopt;
                    const std::string& fn = e.parts[0];
                    if (fn == "len") {
                        const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.args[0], env, fid);
                        if (!ks) return std::nullopt;
                        return seqLenOf(*ks) < 0 ? std::nullopt : std::optional<long long>(seqLenOf(*ks));
                    }
                    std::string canon;
                    const bool isConv = isConversionCallName(fn, canon);
                    if (isConv && parseTypeName(canon).kind == TKind::Int) {
                        if (const std::optional<long long> v = knownIntOfExpr(pf, e.args[0], env, fid)) return v;
                        const Expr& ae = pf.exprs[(size_t)e.args[0]];
                        if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                            const std::string& t = ae.textValue;
                            if (!t.empty() && t.find_first_not_of("-0123456789") == std::string::npos) {
                                try { return std::stoll(t); } catch (...) { return std::nullopt; }
                            }
                            return std::nullopt;
                        }
                        if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Float &&
                            ae.floatValue >= -4e18 && ae.floatValue <= 4e18)
                            return (long long)ae.floatValue;
                        return std::nullopt;
                    }
                    if (fn == "number") {
                        if (const std::optional<long long> v = knownIntOfExpr(pf, e.args[0], env, fid)) return v;
                        const Expr& ae = pf.exprs[(size_t)e.args[0]];
                        if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                            const std::string& t = ae.textValue;
                            if (!t.empty() && t.find_first_not_of("-0123456789") == std::string::npos) {
                                try { return std::stoll(t); } catch (...) { return std::nullopt; }
                            }
                        }
                        return std::nullopt;
                    }
                    return std::nullopt;
                }
                default:
                    return std::nullopt;
            }
        }

        void ExprCheckCtx::noteLenErr(const Location& loc, const std::string& msg) {
            if (locInDeadFunc(loc)) return;  // 未被实例化的泛型体（模板语义）：体内长度判定不报
            if (!pendingLenErr) pendingLenErr.emplace(loc, msg);
        }

    }  // namespace exprcheck
}  // namespace rp::modules
