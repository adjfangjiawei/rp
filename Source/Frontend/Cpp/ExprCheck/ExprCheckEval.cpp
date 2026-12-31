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
                    case ExprKind::ArrowSeg:
                        return knownSeqArrow(pf, idx, env, fid);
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
                if (e.b < 0) {
                    if (seqLenOf(*cur) == 0) {
                        // 自重复空串成一个空格（语言篇自重复定版语义；其运行时发射旧链已整链删除）
                        KnownSeq ks;
                        ks.lo = 0;
                        ks.hi = 0;
                        ks.hasBytes = true;
                        ks.bytes = {' '};
                        cur = ks;
                    } else {
                        cur = repeatSeq(*cur, 2);  // 自重复：再加一份自有拷贝
                    }
                } else if (const std::optional<long long> c = knownIntOfExpr(pf, e.b, env, fid)) {
                    cur = repeatSeq(*cur, *c < 0 ? 0 : *c + 1);
                } else {
                    cur = concatSeqs(cur, knownSeqOfExpr(pf, e.b, env, fid));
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

        std::optional<KnownSeq> ExprCheckCtx::knownSeqCall(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            const Expr& e = pf.exprs[(size_t)idx];
            // address(getaddress(目标)) 绑定表达式：内容即目标内容（绑定变量与目标同格，第 8 篇）
            if (e.parts.size() == 1 && e.parts[0] == "address" && e.args.size() == 1) {
                for (const VarStmt& vs : pf.variables)
                    if (vs.addrBind && vs.exprIndex == idx && vs.addrTargetExpr >= 0 &&
                        vs.addrTargetExpr < (int)pf.exprs.size())
                        return knownSeqOfExpr(pf, vs.addrTargetExpr, env, fid);
            }
            if (e.parts.size() == 1 && !e.args.empty()) {
                const std::string& fn = e.parts[0];
                if (fn == "str") {
                    if (const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.args[0], env, fid)) return ks;
                    const Expr& ae = pf.exprs[(size_t)e.args[0]];
                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Float)
                        return fromBytes(floatRepr(ae.floatValue));
                    if (const std::optional<long long> iv = knownIntOfExpr(pf, e.args[0], env, fid))
                        return fromBytes(std::to_string(*iv));
                    return std::nullopt;
                }
                if (fn == "chr") {
                    const std::optional<long long> iv = knownIntOfExpr(pf, e.args[0], env, fid);
                    if (!iv || *iv < 0 || *iv > 0x10FFFF || (*iv >= 0xD800 && *iv <= 0xDFFF)) return std::nullopt;
                    const unsigned long long cp = (unsigned long long)*iv;
                    std::string t;
                    if (cp < 0x80) t.push_back((char)cp);
                    else if (cp < 0x800) {
                        t.push_back((char)(0xC0 | (cp >> 6)));
                        t.push_back((char)(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        t.push_back((char)(0xE0 | (cp >> 12)));
                        t.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        t.push_back((char)(0x80 | (cp & 0x3F)));
                    } else {
                        t.push_back((char)(0xF0 | (cp >> 18)));
                        t.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                        t.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        t.push_back((char)(0x80 | (cp & 0x3F)));
                    }
                    return fromBytes(t);
                }
                if (fn == "type") {
                    const Expr& ae = pf.exprs[(size_t)e.args[0]];
                    if (ae.bindModule) return fromBytes("module");
                    if (ae.typeSet.size() == 1) return fromBytes(ae.typeSet[0]);
                    return std::nullopt;
                }
                if (fn == "hex" || fn == "bin" || fn == "tobase") {
                    const std::optional<long long> iv = knownIntOfExpr(pf, e.args[0], env, fid);
                    long long base = fn == "hex" ? 16 : fn == "bin" ? 2 : 0;
                    if (fn == "tobase") {
                        if (e.args.size() < 2) return std::nullopt;
                        const std::optional<long long> bv = knownIntOfExpr(pf, e.args[1], env, fid);
                        if (!bv) return std::nullopt;
                        base = *bv;
                    }
                    if (!iv || *iv < 0 || base < 2 || base > 36) return std::nullopt;
                    unsigned long long u = (unsigned long long)*iv;
                    std::string t;
                    if (u == 0) t = "0";
                    while (u) {
                        const unsigned dgt = (unsigned)(u % (unsigned long long)base);
                        t.push_back(dgt < 10 ? (char)('0' + dgt) : (char)('a' + dgt - 10));
                        u /= (unsigned long long)base;
                    }
                    std::reverse(t.begin(), t.end());
                    return fromBytes(t);
                }
                if (fn != "bytes") {
                    // 用户函数调用：返回事实（单输出=输出格序列，多输出=元组长度）
                    if (e.callSite >= 0 && e.callSite < (int)pf.calls.size()) {
                        const CallSite& cs = pf.calls[(size_t)e.callSite];
                        if (cs.targetFunc >= 0 && cs.targetFile >= 0 &&
                            cs.targetFile < (int)retSeqs.size() &&
                            cs.targetFunc < (int)retSeqs[(size_t)cs.targetFile].size()) {
                            const FunctionDecl& tfn = funcOf(cs.targetFile, cs.targetFunc);
                            size_t nout = 0;
                            for (const auto& pm : tfn.params) if (pm.output) ++nout;
                            if (nout == 1) {
                                const ParSeqFact& f = retSeqs[(size_t)cs.targetFile][(size_t)cs.targetFunc];
                                if (f.seen && !f.dead) return f.v;
                                return std::nullopt;
                            }
                            if (nout > 1) {
                                KnownSeq ks;
                                ks.lo = 0;
                                ks.hi = (long long)nout - 1;
                                return ks;
                            }
                        }
                        if (cs.viaFuncStored) return viaCallResultSeq(cs);
                    }
                    return std::nullopt;
                }
            }
            if (e.parts.size() != 1 || e.args.empty()) return std::nullopt;
            {
                const std::string& fn = e.parts[0];
                if (fn != "bytes") return std::nullopt;
                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) return fromBytes(ae.textValue);
                long long n = 0;
                if (parseLitInt(ae, n) && n >= 0 && n <= (1 << 20)) {
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = n - 1;
                    ks.hasBytes = true;
                    ks.bytes.assign((size_t)n, 0);
                    return ks;
                }
                return knownSeqOfExpr(pf, e.args[0], env, fid);
            }
        }

        std::optional<KnownSeq> ExprCheckCtx::viaCallResultSeq(const CallSite& cs) {
            // 只在各候选返回事实同形（同唯一长度区间）时返回序列——区间序列不能冒充唯一
            // 长度喂下游（strLen 盖章/格宽执法按唯一长度消费）；长度各异的情形由
            // maxKnownStrLenOfExpr 的最大长口径放行存入，运行时长度事实不冒充。
            if (cs.viaFuncCands.empty()) return std::nullopt;
            size_t noutRef = 0;
            bool first = true;
            bool haveSeq = false;
            KnownSeq refSeq;
            for (const auto& cand : cs.viaFuncCands) {
                if (cand.first < 0 || cand.first >= (int)retSeqs.size() ||
                    cand.second < 0 || cand.second >= (int)retSeqs[(size_t)cand.first].size())
                    return std::nullopt;
                const FunctionDecl& tfn = funcOf(cand.first, cand.second);
                size_t nout = 0;
                for (const auto& pm : tfn.params) if (pm.output) ++nout;
                if (first) { noutRef = nout; first = false; }
                else if (nout != noutRef) return std::nullopt;
                if (nout == 1) {
                    const ParSeqFact& f = retSeqs[(size_t)cand.first][(size_t)cand.second];
                    if (!f.seen || f.dead || !f.v) return std::nullopt;  // 任一候选结果不可达 → 编译期不可确定
                    if (!haveSeq) { refSeq = *f.v; haveSeq = true; }
                    else if (f.v->lo != refSeq.lo || f.v->hi != refSeq.hi) return std::nullopt;
                }
            }
            KnownSeq ks;
            ks.lo = 0;
            if (noutRef > 1) ks.hi = (long long)noutRef - 1;       // 多输出与直达口径一致（元组长度）
            else { ks.lo = refSeq.lo; ks.hi = refSeq.hi; }        // 单输出同形返回（内容不合取，只给长度区间）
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
                        return ks->hi - ks->lo + 1;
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

        const std::set<std::pair<int, int>>& ExprCheckCtx::liveFunctions() {
            if (liveFuncsBuilt) return liveFuncs;
            liveFuncsBuilt = true;
            std::vector<std::pair<int, int>> stack;
            const auto seed = [&](int f, int fn) {
                if (f < 0 || fn < 0) return;
                if (liveFuncs.insert({f, fn}).second) stack.emplace_back(f, fn);
            };
            std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> edgesByFunc;  // (fid,encFunc) -> 调用目标（一次分组，免 BFS 重扫）
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
                    if (pf.functions[(size_t)fi].exported) seed(fid, fi);
                for (const Expr& ce : pf.exprs) {
                    if (ce.kind != ExprKind::Call || ce.callSite < 0 ||
                        ce.callSite >= (int)pf.calls.size()) continue;
                    const CallSite& cs = pf.calls[(size_t)ce.callSite];
                    if (ce.encFunc >= 0) {  // 函数体内调用点随所在函数存活与否在 BFS 中处理：先按 encFunc 归组
                        auto& tg = edgesByFunc[{fid, ce.encFunc}];
                        tg.emplace_back(cs.targetFile, cs.targetFunc);
                        for (const auto& cand : cs.viaFuncCands) tg.push_back(cand);
                        continue;
                    }
                    seed(cs.targetFile, cs.targetFunc);
                    // 经函数值槽位的候选边（FuncAddrAnalyzer 预收集写入）：目标函数随调用点存活
                    for (const auto& cand : cs.viaFuncCands) seed(cand.first, cand.second);
                }
            }
            while (!stack.empty()) {
                const auto [fid, fi] = stack.back();
                stack.pop_back();
                const auto eit = edgesByFunc.find({fid, fi});
                if (eit == edgesByFunc.end()) continue;
                for (const auto& tg : eit->second) seed(tg.first, tg.second);
            }
            return liveFuncs;
        }

        void ExprCheckCtx::buildFuncRanges() {
            // locInDeadFunc 查询缓存：逐函数行区间与每文件基名一次算尽
            // （旧实现每次查询对每函数重扫全文件 exprs，O(F×E) 每次，逐变量调用下成平方级热点）。
            if (funcRangesBuilt) return;
            funcRangesBuilt = true;
            fileBaseNames.assign(filePaths_.size(), {});
            for (size_t i = 0; i < filePaths_.size(); ++i)
                fileBaseNames[i] = filePaths_[i].filename().string();
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                auto& ranges = funcLineRanges[fid];
                ranges.assign(pf.functions.size(), {0x7fffffff, -1});
                std::vector<char> valid(pf.functions.size(), 0);
                const auto grow = [&](int fi, int ln) {
                    auto& r = ranges[(size_t)fi];
                    if (ln < r.first) r.first = ln;
                    if (ln > r.second) r.second = ln;
                };
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.bodyBegin < 0 || fn.bodyEnd < fn.bodyBegin) continue;
                    valid[(size_t)fi] = 1;
                    for (int si = fn.bodyBegin; si <= fn.bodyEnd && si < (int)pf.stmts.size(); ++si)
                        grow(fi, pf.stmts[(size_t)si].location.line);
                }
                // 变量记录（s=…）不在语句池区间内：函数体内全部表达式行一并计入范围（无体函数不计，与旧口径一致）
                for (const Expr& e : pf.exprs)
                    if (e.encFunc >= 0 && e.encFunc < (int)ranges.size() && valid[(size_t)e.encFunc])
                        grow(e.encFunc, e.location.line);
            }
        }

        bool ExprCheckCtx::locInDeadFunc(const Location& loc) {
            const auto& live = liveFunctions();
            buildFuncRanges();
            const auto cit = locBaseCache.find(loc.file);
            const std::string locBase = cit != locBaseCache.end()
                ? cit->second
                : locBaseCache.emplace(loc.file, std::filesystem::path(loc.file).filename().string()).first->second;
            bool any = false, bestLive = true;
            int bestSpan = 0x7fffffff;
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                if (loc.file != filePaths_[(size_t)fid].string() &&
                    loc.file != pf.path.string() &&
                    locBase != fileBaseNames[(size_t)fid]) continue;
                const auto rit = funcLineRanges.find(fid);
                if (rit == funcLineRanges.end()) break;
                const auto& ranges = rit->second;
                for (int fi = 0; fi < (int)ranges.size(); ++fi) {
                    const int lo = ranges[(size_t)fi].first, hi = ranges[(size_t)fi].second;
                    if (loc.line < lo || loc.line > hi) continue;
                    const int span = hi - lo;  // 嵌套函数取最内层范围判定
                    if (span < bestSpan) {
                        bestSpan = span;
                        bestLive = live.count({fid, fi}) > 0;
                        any = true;
                    }
                }
                break;
            }
            return any && !bestLive;
        }

        long long ExprCheckCtx::seqLenOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            if (idx < 0) return -1;
            const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, idx, env, fid);
            if (!ks) return -1;
            const long long L = ks->hi - ks->lo + 1;
            return L < 0 ? -1 : L;
        }

        bool ExprCheckCtx::isNativeBoundName(ParsedFile& pf, int idx, int fid) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind != ExprKind::Name && e.kind != ExprKind::DotIndex) return false;
            if (e.bindModule || e.bindRec >= 0 || e.bindKind == VarBinding::PrivateGlobal ||
                e.bindKind == VarBinding::Unresolved) return false;
            if (e.typeSet.size() != 1 || e.typeSet[0] != "string") return false;
            const std::string key = keyOfExpr(e, fid);
            if (key.empty() || heapKeysByFile[(size_t)fid].count(key)) return false;
            return true;
        }

        void ExprCheckCtx::requireNameStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid, const char* what) {
            if (!isNativeBoundName(pf, idx, fid)) return;
            if (seqLenOfExpr(pf, idx, env, fid) >= 0) return;
            const Expr& e = pf.exprs[(size_t)idx];
            // 第 8 篇逐例判定：打印类读点长度不唯一但各赋值长度皆编译期已知时不报错，
            // 标记该格末尾带 \0（格宽 = 最大内容 + 1B），读时扫 \0；len/存入等取法不适用扫读，仍报错。
            // 参数本身：只读打印类参数可借调用方终止符格（PerfEval 前端决策，见 requirePassStrLen），
            // 由全部调用点实参的最大长度定宽；写参/len/索引/再传/逃逸读点仍报错。
            {
                const std::string w(what);
                if ((w == "打印" || w == "拼接" || w == "比较" || w == "判断" || w == "分支") &&
                    e.kind == ExprKind::Name) {
                    if (e.bindKind == VarBinding::Param) {
                        if (paramBorrowFeasible(pf, e, fid)) return;
                    } else {
                        const std::string key = keyOfExpr(e, fid);
                        if (!key.empty()) {
                            for (VarStmt& vs : pf.variables)
                                if (keyOfVarLhs(vs, fid) == key) vs.cellTerminator = true;
                            return;
                        }
                    }
                }
            }
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            noteLenErr(e.location, std::string(what) + "需要编译期已知长度: '" + nm +
                       "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
        }

        // ---- PerfEval 参数计划（前端事实收集 + 形态代价决策）----

        void ExprCheckCtx::noteParamBorrowHint(int targetFile, int targetFunc, int pi, long long maxLen) {
            if (targetFile < 0 || targetFile >= (int)filePaths_.size() || pi < 0) return;
            ParsedFile& pf = pfOf(targetFile);
            if (targetFunc < 0 || targetFunc >= (int)pf.functions.size()) return;
            FunctionDecl& fn = pf.functions[(size_t)targetFunc];
            if (pi >= (int)fn.params.size()) return;
            FuncParam& pm = fn.params[(size_t)pi];
            pm.paramBorrowTerminated = true;
            pm.paramBorrowMaxLen = std::max(pm.paramBorrowMaxLen, maxLen);
        }

        long long ExprCheckCtx::maxKnownStrLenOfKey(ParsedFile& pf, const std::string& key, int fid, int depth) {
            if (key.empty() || depth > 8) return -1;
            bool any = false;
            long long mx = -1;
            for (const VarStmt& vs : pf.variables) {
                if (keyOfVarLhs(vs, fid) != key) continue;
                if (vs.binding == VarBinding::Param) continue;  // 参数声明不定义内容，单列处理
                if (vs.form == VarForm::ExternDecl) continue;
                if (vs.clearValue) continue;  // none 清空不定义字符串内容
                long long L = -1;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                    L = (long long)vs.textValue.size();
                } else if (vs.valueKind == VarValueKind::Ref) {
                    L = maxKnownStrLenOfKey(pf, keyOfVarValue(vs, fid), fid, depth + 1);
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    L = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, depth + 1);
                } else {
                    continue;  // 无内容记录（隐式 none 等）不算赋值
                }
                if (L < 0) return -1;  // 任一赋值长度不可知，最大长度定不了
                any = true;
                mx = std::max(mx, L);
            }
            // 体内/条件赋值表达式同样定义格内容（s="abcd" 不进 variables 表）。
            for (const Expr& e : pf.exprs) {
                if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name && tgt.kind != ExprKind::DotIndex) continue;
                if (keyOfExpr(tgt, fid) != key) continue;
                if (tgt.bindKind == VarBinding::Param) continue;
                if (e.b < 0) continue;  // 清空（none）不定义字符串内容
                const long long L = maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1);
                if (L < 0) return -1;
                any = true;
                mx = std::max(mx, L);
            }
            return any ? mx : -1;
        }

        long long ExprCheckCtx::maxKnownStrLenOfExpr(ParsedFile& pf, int idx, int fid, int depth, const TypeEnv* env) {
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return -1;
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    return e.basicKind == BasicKind::String ? (long long)e.textValue.size() : -1;
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    if (e.bindKind == VarBinding::Param) {
                        const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                        if (tf < 0 || e.bindParam < 0) return -1;
                        const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
                        // 最大长度上界：借/tagged/物化三形态共用（存入变量按此定宽；
                        // 是否允许借读仍由 paramBorrowFeasible 按 kind 判，len 例不受影响）。
                        return plan.kind == ReprKind::Infeasible ? -1 : plan.maxLen;
                    }
                    if (env) {
                        const long long sl = seqLenOfExpr(pf, idx, *env, fid);
                        if (sl >= 0) return sl;
                    }
                    return maxKnownStrLenOfKey(pf, keyOfExpr(e, fid), fid, depth + 1);
                }
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add && (BinOp)e.op != BinOp::Append) return -1;
                    const long long a = maxKnownStrLenOfExpr(pf, e.a, fid, depth + 1);
                    const long long b = e.b >= 0 ? maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1) : 0;
                    return (a >= 0 && b >= 0) ? a + b : -1;
                }
                case ExprKind::ArrowSeg: {
                    if (e.arrowRun != "\xE2\x86\x91") return -1;  // 仅单 ↑ 的重复/拼接上界
                    const long long base = maxKnownStrLenOfExpr(pf, e.a, fid, depth + 1, env);
                    if (base < 0) return -1;
                    if (e.b < 0) return std::max(1LL, 2 * base);
                    // 重复计数：精确值优先，否则用已知范围上限（random(2) 的上界即定格宽）。
                    long long cntMax = -1;
                    if (env) {
                        if (const auto iv = knownIntOfExpr(pf, e.b, *env, fid)) cntMax = *iv;
                        else if (const auto rg = intRangeOfExpr(pf, e.b, *env, fid)) cntMax = rg->second;
                    }
                    if (cntMax < 0) cntMax = maxKnownIntOfExpr(pf, e.b, fid, depth + 1);
                    if (cntMax >= 0) return cntMax < 0 ? 0 : (cntMax + 1) * base;
                    const long long rv = maxKnownStrLenOfExpr(pf, e.b, fid, depth + 1, env);
                    return rv >= 0 ? base + rv : -1;
                }
                case ExprKind::Call: {
                    if (e.parts.size() == 1 && e.parts[0] == "str" && e.args.size() == 1) {
                        // str(整数)：十进制位数由整数值域上界定（精确值优先，否则取上界位数当最大长度）；
                        // 整数上界不可知时回退旧口径（`str(字符串)` 恒等取实参长度）。
                        long long v = -1;
                        if (env) {
                            if (const auto kv = knownIntOfExpr(pf, e.args[0], *env, fid)) v = *kv;
                        }
                        if (v < 0) v = maxKnownIntOfExpr(pf, e.args[0], fid, depth + 1);
                        if (v >= 0) {
                            long long digits = 1;
                            for (long long t = v; t >= 10; t /= 10) ++digits;
                            return digits;
                        }
                        return maxKnownStrLenOfExpr(pf, e.args[0], fid, depth + 1);
                    }
                    // 经函数值存储调用：结果最大长度 = 各候选目标返回事实长度的最大值（全已知时；
                    // 与 viaCallResultSeq 的同形序列口径分离——长度各异时只给最大长，不冒充唯一长）
                    if (e.callSite >= 0 && e.callSite < (int)pf.calls.size()) {
                        const CallSite& cs = pf.calls[(size_t)e.callSite];
                        if (cs.viaFuncStored && !cs.viaFuncCands.empty()) {
                            long long mx = -1;
                            bool okAll = true;
                            for (const auto& cand : cs.viaFuncCands) {
                                if (cand.first < 0 || cand.first >= (int)retSeqs.size() ||
                                    cand.second < 0 || cand.second >= (int)retSeqs[(size_t)cand.first].size()) { okAll = false; break; }
                                const FunctionDecl& tfn = funcOf(cand.first, cand.second);
                                size_t nout = 0;
                                for (const auto& pm : tfn.params) if (pm.output) ++nout;
                                if (nout != 1) { okAll = false; break; }
                                const ParSeqFact& f = retSeqs[(size_t)cand.first][(size_t)cand.second];
                                if (!f.seen || f.dead || !f.v) { okAll = false; break; }
                                mx = std::max(mx, seqLenOf(*f.v));
                            }
                            if (okAll) return mx;
                        }
                    }
                    return -1;
                }
                default:
                    return -1;
            }
        }

        long long ExprCheckCtx::maxKnownIntOfExpr(ParsedFile& pf, int idx, int fid, int depth) {
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return -1;
            const Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal: {
                    if (e.basicKind != BasicKind::Int) return -1;
                    try { return std::stoll(e.intText); } catch (...) { return -1; }
                }
                case ExprKind::Name:
                case ExprKind::DotIndex: {
                    if (e.bindKind == VarBinding::Param) {
                        // 整型参数上界查跨轮不动点缓存（driver 每轮末按存活调用点更新，见 updateParamIntFacts）：
                        // 迭代中用部分最大值作候选（使递归字面量 q(3)→q(n-1) 逐轮算出），冻结后仅全已知者可用。
                        // 调用点守卫界（intClamp，collectParamFacts 评估期装入）：与缓存上界取交，
                        // 使守卫内递归贡献在界处截断收敛；缓存尚不可知而守卫界已知时上界即守卫界。
                        const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                        if (tf < 0 || e.bindParam < 0) return -1;
                        const auto ckey = std::make_tuple(fid, tf, e.bindParam);
                        const auto cit = intClamp.find(ckey);
                        const auto it = paramIntCache.find(ckey);
                        if (paramIntFrozen) {
                            if (it != paramIntCache.end() && !it->second.allKnown && cit == intClamp.end())
                                return -1;
                            if (it == paramIntCache.end() && cit == intClamp.end()) return -1;
                        } else if (it == paramIntCache.end() && cit == intClamp.end()) return -1;
                        long long base = it != paramIntCache.end() ? it->second.maxPart : -1;
                        if (cit != intClamp.end())
                            base = base < 0 ? cit->second.second : std::min(base, cit->second.second);
                        return base;
                    }
                    const std::string key = keyOfExpr(e, fid);
                    if (key.empty()) return -1;
                    // 赋值事件按源码序：变量记录（`=`）重置上界，箭头自改（n↑/n↓，语句不在变量记录内）
                    // 在当前上界上推进；循环体内的自改使值域随运行期迭代次数不可确定（编译期不可确定 → -1）。
                    struct IntEvent { int line; int col; int exprIdx; long long assignHi; };
                    std::vector<IntEvent> events;
                    for (const VarStmt& vs : pf.variables) {
                        if (keyOfVarLhs(vs, fid) != key) continue;
                        if (vs.binding == VarBinding::Param || vs.form == VarForm::ExternDecl || vs.clearValue) continue;
                        if (vs.funcValueFile >= 0) return -1;  // 函数值赋值不定义整数内容
                        long long v = -1;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int) {
                            try { v = std::stoll(vs.intText); } catch (...) { return -1; }
                        } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                            v = maxKnownIntOfExpr(pf, vs.exprIndex, fid, depth + 1);
                        } else if (vs.valueKind == VarValueKind::Ref) {
                            const std::string vk = keyOfVarValue(vs, fid);
                            // 经引用格取上界：找该格任一参数/变量名表达式递归（深度受限）。
                            bool found = false;
                            for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                                const Expr& xe = pf.exprs[(size_t)ei];
                                if ((xe.kind == ExprKind::Name || xe.kind == ExprKind::DotIndex) &&
                                    xe.bindKind != VarBinding::Param && keyOfExpr(xe, fid) == vk) {
                                    v = maxKnownIntOfExpr(pf, ei, fid, depth + 1);
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) return -1;
                        } else {
                            continue;
                        }
                        if (v < 0) return -1;
                        events.push_back({vs.location.line, vs.location.col, -1, v});
                    }
                    // 本文件非一次性 while 体行区间（自改落入其中 → 编译期不可确定）
                    std::vector<std::pair<int, int>> loopRanges;
                    for (const Stmt& st : pf.stmts) {
                        if (st.kind != StmtKind::WhileStmt || st.thenBegin < 0 || stmtIsOnce(st)) continue;
                        int lo = 0x7fffffff, hi = -1;
                        for (int si = st.thenBegin; si < st.thenEnd && si < (int)pf.stmts.size(); ++si) {
                            lo = std::min(lo, pf.stmts[(size_t)si].location.line);
                            hi = std::max(hi, pf.stmts[(size_t)si].location.line);
                        }
                        if (hi >= lo) loopRanges.emplace_back(lo, hi);
                    }
                    for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                        const Expr& xe = pf.exprs[(size_t)ei];
                        if (xe.kind != ExprKind::ArrowSeg || xe.a < 0 || xe.a >= (int)pf.exprs.size()) continue;
                        const Expr& ae = pf.exprs[(size_t)xe.a];
                        if (ae.kind != ExprKind::Name && ae.kind != ExprKind::DotIndex) continue;
                        if (keyOfExpr(ae, fid) != key) continue;
                        for (const auto& rg : loopRanges)
                            if (xe.location.line >= rg.first && xe.location.line <= rg.second)
                                return -1;  // 循环体内自改：值域编译期不可确定
                        events.push_back({xe.location.line, xe.location.col, ei, 0});
                    }
                    std::sort(events.begin(), events.end(), [](const IntEvent& a, const IntEvent& b) {
                        return std::tie(a.line, a.col, a.exprIdx) < std::tie(b.line, b.col, b.exprIdx);
                    });
                    bool any = false;
                    long long mx = 0, curUB = -1;
                    for (const IntEvent& ev : events) {
                        if (ev.exprIdx < 0) {
                            curUB = ev.assignHi;
                        } else {
                            if (curUB < 0) return -1;
                            const Expr& xe = pf.exprs[(size_t)ev.exprIdx];
                            __int128 cur = curUB;
                            long long cntVal = 1;
                            if (xe.b >= 0) {
                                cntVal = maxKnownIntOfExpr(pf, xe.b, fid, depth + 1);
                                if (cntVal < 0) return -1;
                            }
                            std::vector<std::pair<char, int>> groups;
                            for (size_t i2 = 0; i2 + 3 <= xe.arrowRun.size(); i2 += 3) {
                                const unsigned char b2 = (unsigned char)xe.arrowRun[i2 + 1];
                                const unsigned char b3 = (unsigned char)xe.arrowRun[i2 + 2];
                                const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                                if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                                else groups.emplace_back(ch, 1);
                            }
                            for (const auto& [ch, k] : groups) {
                                if (ch == 'u' && k == 1) cur += cntVal;
                                else if (ch == 'u' && k == 2) cur *= cntVal;
                                else if (ch == 'd' && k == 1) cur -= cntVal;
                                else return -1;
                                if (cur > (__int128)4000000000000000000ULL || cur < -(__int128)4000000000000000000ULL)
                                    return -1;
                            }
                            curUB = (long long)cur;
                        }
                        if (!any || curUB > mx) mx = curUB;
                        any = true;
                    }
                    return any ? mx : -1;
                }
                case ExprKind::Call: {
                    if (e.parts.size() == 1 && e.parts[0] == "random" && e.args.size() == 1) {
                        const long long hi = maxKnownIntOfExpr(pf, e.args[0], fid, depth + 1);
                        return hi >= 1 ? hi - 1 : -1;
                    }
                    if (e.parts.size() == 1 && e.parts[0] == "random" && e.args.size() == 2) {
                        const long long hi = maxKnownIntOfExpr(pf, e.args[1], fid, depth + 1);
                        return hi >= 1 ? hi - 1 : -1;
                    }
                    return -1;
                }
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add && (BinOp)e.op != BinOp::Sub) return -1;
                    const long long a = maxKnownIntOfExpr(pf, e.a, fid, depth + 1);
                    const long long b = maxKnownIntOfExpr(pf, e.b, fid, depth + 1);
                    if (a < 0 || b < 0) return -1;
                    return (BinOp)e.op == BinOp::Add ? a + b : a;
                }
                default:
                    return -1;
            }
        }

        bool ExprCheckCtx::literalAltsOfKey(ParsedFile& pf, const std::string& key, int fid, int depth,
                                            std::vector<std::string>& alts) {
            alts.clear();
            if (key.empty() || depth > 8) return false;
            bool any = false;
            // 并集语义：按首次出现序收集全部可能字面量，tag 下标即该序（全文件同一遍历序确定）。
            const auto merge = [&](const std::vector<std::string>& sub) {
                for (const std::string& a : sub)
                    if (std::find(alts.begin(), alts.end(), a) == alts.end()) alts.push_back(a);
                return true;
            };
            for (const VarStmt& vs : pf.variables) {
                if (keyOfVarLhs(vs, fid) != key) continue;
                if (vs.binding == VarBinding::Param || vs.form == VarForm::ExternDecl || vs.clearValue) continue;
                std::vector<std::string> sub;
                if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                    sub = {vs.textValue};
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    if (!literalAltsOfExpr(pf, vs.exprIndex, fid, depth + 1, sub)) return false;
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    if (!literalAltsOfKey(pf, vk, fid, depth + 1, sub)) {
                        // 引用参数：取其参数计划的 tagged 来源集（变量记录直带绑定优先）。
                        bool got = false;
                        if (vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                            const int tfv = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                            if (tfv >= 0) {
                                const PerfDecision plan = paramPlan(fid, tfv, vs.valueSlot);
                                if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            }
                        }
                        for (const Expr& xe : pf.exprs) {
                            if (got) break;
                            if (xe.bindKind != VarBinding::Param || xe.bindParam < 0) continue;
                            if (keyOfExpr(xe, fid) != vk) continue;
                            const int tf = xe.bindOwnerFunc >= 0 ? xe.bindOwnerFunc : xe.encFunc;
                            if (tf < 0) continue;
                            const PerfDecision plan = paramPlan(fid, tf, xe.bindParam);
                            if (plan.kind == ReprKind::Tagged) { sub = plan.tagAlts; got = true; }
                            break;
                        }
                        if (!got) return false;
                    }
                } else {
                    continue;
                }
                if (!merge(sub)) return false;
                any = true;
            }
            // 条件/体内赋值表达式（s="abcd" 形态不进 variables 表）：同样纳入来源集，
            // 目标根为本格但目标形态非 plain Name（下标写）即不合格。
            for (const Expr& e : pf.exprs) {
                if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name && tgt.kind != ExprKind::DotIndex) continue;
                if (keyOfExpr(tgt, fid) != key) continue;
                if (tgt.bindKind == VarBinding::Param) continue;  // 参数写回不定义本格内容
                std::vector<std::string> sub;
                if (e.b < 0 || !literalAltsOfExpr(pf, e.b, fid, depth + 1, sub)) return false;
                if (!merge(sub)) return false;
                any = true;
            }
            return any;
        }

        bool ExprCheckCtx::literalAltsOfExpr(ParsedFile& pf, int idx, int fid, int depth,
                                             std::vector<std::string>& alts) {
            alts.clear();
            if (idx < 0 || idx >= (int)pf.exprs.size() || depth > 8) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                alts = {e.textValue};
                return true;
            }
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                if (e.bindKind == VarBinding::Param) {
                    const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                    if (tf < 0 || e.bindParam < 0) return false;
                    const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
                    if (plan.kind != ReprKind::Tagged) return false;
                    alts = plan.tagAlts;
                    return true;
                }
                return literalAltsOfKey(pf, keyOfExpr(e, fid), fid, depth + 1, alts);
            }
            return false;
        }

        const ExprCheckCtx::FileIndex& ExprCheckCtx::fileIndexOf(int fid) {
            if (!fileIndexBuilt) buildFileIndex();
            return fileIndex[(size_t)fid];
        }

        void ExprCheckCtx::buildFileIndex() {
            // collectParamFacts 扫描索引：逐函数表达式/变量分组、子函数表、变量键索引、循环深度一次算尽
            // （旧实现逐参数全文件扫描 exprs 多遍 + 逐 Name 实参全表变量扫描）。
            fileIndexBuilt = true;
            fileIndex.assign(filePaths_.size(), {});
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                FileIndex& ix = fileIndex[(size_t)fid];
                const int nf = (int)pf.functions.size();
                ix.exprsByFunc.assign((size_t)std::max(nf, 0), {});
                ix.varsByFunc.assign((size_t)std::max(nf, 0), {});
                ix.funcChildren.assign((size_t)std::max(nf, 0), {});
                ix.funcLoopDepth.assign((size_t)std::max(nf, 0), 0);
                for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                    const int ef = pf.exprs[(size_t)ei].encFunc;
                    if (ef >= 0 && ef < nf) ix.exprsByFunc[(size_t)ef].push_back(ei);
                }
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (vs.enclosingFunc >= 0 && vs.enclosingFunc < nf) ix.varsByFunc[(size_t)vs.enclosingFunc].push_back(vi);
                    ix.varIdxByKey[keyOfVarLhs(vs, fid)].push_back(vi);
                }
                for (int fi = 0; fi < nf; ++fi) {
                    const int par = pf.functions[(size_t)fi].parentFunc;
                    if (par >= 0 && par < nf && par != fi) ix.funcChildren[(size_t)par].push_back(fi);
                    // 体内 While 最大嵌套重数（与旧 collectParamFacts 内联扫描逐字同口径）
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    std::vector<std::pair<int, int>> whiles;
                    for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                        const Stmt& s = pf.stmts[(size_t)si];
                        if (s.kind == StmtKind::WhileStmt && s.thenBegin >= 0)
                            whiles.emplace_back(s.thenBegin, s.thenEnd);
                    }
                    int depth = 0;
                    for (const auto& w : whiles) {
                        int d = 1;
                        for (const auto& w2 : whiles)
                            if (w2.first <= w.first && w.first < w2.second && &w2 != &w) ++d;
                        depth = std::max(depth, d);
                    }
                    ix.funcLoopDepth[(size_t)fi] = depth;
                }
            }
        }

        const std::map<std::pair<int, int>, std::vector<std::pair<int, int>>>& ExprCheckCtx::callsByTargetOf() {
            // 调用点按目标函数一次分组（直调与函数值候选边；同目标去重与旧逐次判定一致）。
            // FuncAddrAnalyzer 预收集先于全部检查迭代完成，此后 viaFuncCands 不再变。
            if (callsByTargetBuilt) return callsByTarget;
            callsByTargetBuilt = true;
            for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                ParsedFile& pf2 = pfOf(fid2);
                for (int cei = 0; cei < (int)pf2.exprs.size(); ++cei) {
                    const Expr& ce = pf2.exprs[(size_t)cei];
                    if (ce.kind != ExprKind::Call || ce.callSite < 0 || ce.callSite >= (int)pf2.calls.size()) continue;
                    const CallSite& cs = pf2.calls[(size_t)ce.callSite];
                    const bool hasDirect = cs.targetFile >= 0 && cs.targetFunc >= 0;
                    if (hasDirect) callsByTarget[{cs.targetFile, cs.targetFunc}].emplace_back(fid2, cei);
                    if (cs.viaFuncStored)
                        for (const auto& cand : cs.viaFuncCands) {
                            if (hasDirect && cand.first == cs.targetFile && cand.second == cs.targetFunc) continue;
                            callsByTarget[cand].emplace_back(fid2, cei);
                        }
                }
            }
            return callsByTarget;
        }

        PerfParamFacts ExprCheckCtx::collectParamFacts(int targetFile, int targetFunc, int pi) {
            PerfParamFacts f;
            if (targetFile < 0 || targetFile >= (int)filePaths_.size()) return f;
            ParsedFile& pf = pfOf(targetFile);
            if (targetFunc < 0 || targetFunc >= (int)pf.functions.size()) return f;
            const FunctionDecl& fn = pf.functions[(size_t)targetFunc];
            if (pi < 0 || pi >= (int)fn.params.size() || fn.params[(size_t)pi].output) return f;
            // 循环深度（粗略量级）：体内 While 区间最大嵌套重数（预计算缓存，口径同旧内联扫描）
            f.loopDepth = fileIndexOf(targetFile).funcLoopDepth[(size_t)targetFunc];
            // 调用点：实参最大已知长度、个数、调用方格是否已带终止符。
            f.callerTerminated = true;
            f.argTaggedAll = true;
            bool haveTagAlts = false;
            bool argBad = false;
            bool argIntBad = false;
            const auto& byTarget = callsByTargetOf();
            const auto tit = byTarget.find({targetFile, targetFunc});
            if (tit != byTarget.end()) { for (const auto& pr : tit->second) {
                    const int fid2 = pr.first, cei = pr.second;
                    ParsedFile& pf2 = pfOf(fid2);
                    const Expr& ce = pf2.exprs[(size_t)cei];
                    const CallSite& cs = pf2.calls[(size_t)ce.callSite];
                    int found = -1;
                    for (size_t j = 0; j < ce.args.size(); ++j) {
                        const int pj = j < ce.callArgParams.size() ? ce.callArgParams[j] : -1;
                        if (pj == pi) { found = (int)j; break; }
                    }
                    if (found < 0) continue;
                    // 未被实例化的泛型函数体内的调用点不参与事实（模板语义：该实例化从未发生）
                    if (ce.encFunc >= 0 && !liveFunctions().count({fid2, ce.encFunc})) continue;
                    ++f.callSites;
                    const int ai = ce.args[(size_t)found];
                    // 调用点守卫界装入 clamp 后评估实参（守卫内递归贡献在界处截断）；
                    // 界只对这一次求值有效，评估完恢复（外层无临时界，保存仅防嵌套调用重入）。
                    const auto clampSaved = intClamp;
                    {
                        const auto git = guardByExpr.find({fid2, cei});
                        if (git != guardByExpr.end()) {
                            intClamp.clear();
                            for (const GuardBound& gb : git->second) {
                                const auto kk = std::make_tuple(gb.file, gb.func, gb.idx);
                                const auto itc = intClamp.find(kk);
                                if (itc == intClamp.end()) intClamp[kk] = {gb.lo, gb.hi};
                                else {
                                    if (gb.hasLo) itc->second.first = std::max(itc->second.first, gb.lo);
                                    if (gb.hasHi) itc->second.second = std::min(itc->second.second, gb.hi);
                                }
                            }
                        }
                    }
                    const long long am = maxKnownStrLenOfExpr(pf2, ai, fid2, 0);
                    if (am < 0) argBad = true;
                    else f.argMaxLen = std::max(f.argMaxLen, am);
                    const long long iv = maxKnownIntOfExpr(pf2, ai, fid2, 0);
                    intClamp = clampSaved;
                    if (iv < 0) argIntBad = true;
                    else {
                        f.argIntMax = std::max(f.argIntMax, iv);
                        f.argIntMaxPart = std::max(f.argIntMaxPart, iv);  // 不动点候选：不随 argIntBad 清零
                    }
                    {
                        std::vector<std::string> argAlts;
                        const bool argTagged = literalAltsOfExpr(pf2, ai, fid2, 0, argAlts) && argAlts.size() >= 2;
                        if (!argTagged) f.argTaggedAll = false;
                        else if (!haveTagAlts) { f.tagAlts = argAlts; haveTagAlts = true; }
                        else if (argAlts != f.tagAlts) f.argTaggedAll = false;
                    }
                    if (ai >= 0 && ai < (int)pf2.exprs.size()) {
                        const Expr& ae = pf2.exprs[(size_t)ai];
                        if (ae.kind == ExprKind::Name && ae.bindKind != VarBinding::Param) {
                            const std::string key = keyOfExpr(ae, fid2);
                            bool any = false, term = false;
                            const auto& ix2 = fileIndexOf(fid2);
                            const auto kit = ix2.varIdxByKey.find(key);
                            if (kit != ix2.varIdxByKey.end())
                                for (const int vi2 : kit->second) {
                                    any = true;
                                    if (pf2.variables[(size_t)vi2].cellTerminator) term = true;
                                }
                            if (!any || !term) f.callerTerminated = false;
                        } else {
                            f.callerTerminated = false;
                        }
                    }
                }
            }
            if (argBad) f.argMaxLen = -1;
            if (argIntBad) f.argIntMax = -1;
            f.argIntAllKnown = !argIntBad && f.callSites > 0;
            if (f.callSites == 0) f.callerTerminated = false;
            // 体内使用分类：写参 / 需求读点（len、索引、再传、存入、返回、箭头）/ 打印类读点。
            const auto isParamName = [&](int idx) {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return false;
                const Expr& x = pf.exprs[(size_t)idx];
                return x.bindKind == VarBinding::Param && x.bindParam == pi &&
                       (x.bindOwnerFunc == targetFunc || (x.bindOwnerFunc < 0 && x.encFunc == targetFunc));
            };
            const std::function<int(int)> rootOf = [&](int idx) {
                int guard = 0;
                while (idx >= 0 && idx < (int)pf.exprs.size() && ++guard <= 64) {
                    const Expr& x = pf.exprs[(size_t)idx];
                    if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { idx = x.a; continue; }
                    break;
                }
                return idx;
            };
            const std::function<bool(int)> subtreeHasParam = [&](int idx) {
                std::vector<int> stack{idx};
                int guard = 0;
                while (!stack.empty()) {
                    const int cur = stack.back();
                    stack.pop_back();
                    if (cur < 0 || cur >= (int)pf.exprs.size() || ++guard > 4096) continue;
                    if (isParamName(cur)) return true;
                    const Expr& x = pf.exprs[(size_t)cur];
                    if (x.a >= 0) stack.push_back(x.a);
                    if (x.b >= 0) stack.push_back(x.b);
                    for (const int a2 : x.args) stack.push_back(a2);
                }
                return false;
            };
            // 入口死参数：顶层语句顺序中首次无条件写参之前没有任何读（嵌套捕获读亦算读），
            // 入口实参值不被观察，传参长度无关（写参本身仍计 written，走物化路径）。
            const FileIndex& fix = fileIndexOf(targetFile);
            std::vector<int> bodyExprIdx, bodyVarIdx;
            {
                std::vector<int> stack{targetFunc};
                std::vector<char> seenF(fix.exprsByFunc.size(), 0);
                while (!stack.empty()) {
                    const int cf = stack.back(); stack.pop_back();
                    if (cf < 0 || cf >= (int)fix.exprsByFunc.size() || seenF[(size_t)cf]) continue;
                    seenF[(size_t)cf] = 1;
                    for (const int ei2 : fix.exprsByFunc[(size_t)cf]) bodyExprIdx.push_back(ei2);
                    for (const int vi2 : fix.varsByFunc[(size_t)cf]) bodyVarIdx.push_back(vi2);
                    for (const int ch : fix.funcChildren[(size_t)cf]) stack.push_back(ch);
                }
            }
            {
                bool readBefore = false;
                for (const int ei : bodyExprIdx)
                    if (isParamName(ei) && pf.exprs[(size_t)ei].encFunc != targetFunc) readBefore = true;
                const int bodyLen = std::max(0, fn.bodyEnd - fn.bodyBegin);
                std::vector<char> nestedStmt((size_t)bodyLen, 0);
                const auto markRange = [&](int b, int e2) {
                    if (b < 0) return;
                    for (int i = std::max(b, fn.bodyBegin); i < std::min(e2, fn.bodyEnd) && i < (int)pf.stmts.size(); ++i)
                        nestedStmt[(size_t)(i - fn.bodyBegin)] = 1;
                };
                for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                    const Stmt& s = pf.stmts[(size_t)si];
                    if (s.kind == StmtKind::IfStmt) {
                        markRange(s.initBegin, s.initEnd);
                        markRange(s.thenBegin, s.thenEnd);
                        markRange(s.elseBegin, s.elseEnd);
                    } else if (s.kind == StmtKind::WhileStmt) {
                        markRange(s.initBegin, s.initEnd);
                        markRange(s.thenBegin, s.thenEnd);
                    } else if (s.kind == StmtKind::SwitchStmt) {
                        for (const SwitchCase& c : s.cases) markRange(c.begin, c.end);
                    }
                }
                for (const int ch : fix.funcChildren[(size_t)targetFunc]) {
                    const FunctionDecl& fn2 = pf.functions[(size_t)ch];
                    markRange(fn2.bodyBegin, fn2.bodyEnd);
                }
                for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                    if (nestedStmt[(size_t)(si - fn.bodyBegin)]) continue;
                    const Stmt& s = pf.stmts[(size_t)si];
                    bool isWrite = false, valueReads = false;
                    if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) {
                        const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                        if (vs.binding == VarBinding::Param && vs.slot == pi && vs.form == VarForm::Assign) {
                            isWrite = true;
                            valueReads = vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex);
                        }
                    }
                    if (!isWrite && s.expr >= 0) {
                        const Expr& x = pf.exprs[(size_t)s.expr];
                        if (x.kind == ExprKind::Assign && x.a >= 0 && isParamName(rootOf(x.a))) {
                            isWrite = true;
                            valueReads = x.b >= 0 && subtreeHasParam(x.b);
                        } else if (x.kind == ExprKind::ArrowSeg && x.a >= 0 && isParamName(rootOf(x.a))) {
                            isWrite = true;
                            valueReads = x.b >= 0 && subtreeHasParam(x.b);
                        }
                    }
                    if (s.kind == StmtKind::DeleteStmt && s.deleteName == fn.params[(size_t)pi].name)
                        isWrite = true;
                    if (isWrite) {
                        f.deadOnEntry = !readBefore && !valueReads;
                        break;
                    }
                    bool reads = false;
                    if (s.expr >= 0 && subtreeHasParam(s.expr)) reads = true;
                    if (s.cond >= 0 && subtreeHasParam(s.cond)) reads = true;
                    if (s.kind == StmtKind::VarDeclStmt && s.varIndex >= 0) {
                        const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                        if (vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex)) reads = true;
                    }
                    if (reads) { readBefore = true; break; }
                }
            }
            std::unordered_set<int> targetRoots;
            for (const int ei : bodyExprIdx) {
                const Expr& x = pf.exprs[(size_t)ei];
                if (x.kind == ExprKind::Assign && x.a >= 0) {
                    const int r = rootOf(x.a);
                    if (r >= 0) targetRoots.insert(r);
                    if (isParamName(r)) f.written = true;
                    if (x.a != r && isParamName(r)) f.demanding = true;  // 下标写经参数基
                    if (!isParamName(r) && x.b >= 0 && subtreeHasParam(x.b)) f.demanding = true;  // 存入他格
                } else if (x.kind == ExprKind::ArrowSeg) {
                    if (x.a >= 0 && isParamName(rootOf(x.a))) f.written = true;
                    else if (subtreeHasParam(ei)) f.demanding = true;
                } else if (x.kind == ExprKind::Call) {
                    // 索引读（x.kind == Index 且基底为参数）不列需求读点：借终止符格
                    // 按扫描得到的运行期长度取数，与顶层变量索引同规；索引写经
                    // Assign 根判定计入 written。
                    // 再传：传给用户函数输入参数的转发不是需求读点（指针/tag 沿链传递，
                    // 内层调用点门禁再验目标计划）；内建调用（len 等）与输出实参仍计需求。
                    const CallSite* csx = (x.callSite >= 0 && x.callSite < (int)pf.calls.size())
                                            ? &pf.calls[(size_t)x.callSite] : nullptr;
                    const FunctionDecl* tgtFn = nullptr;
                    if (csx && csx->targetFunc >= 0 && csx->targetFile >= 0 &&
                        csx->targetFile < (int)filePaths_.size()) {
                        const ParsedFile& tpf = pfOf(csx->targetFile);
                        if (csx->targetFunc < (int)tpf.functions.size())
                            tgtFn = &tpf.functions[(size_t)csx->targetFunc];
                    }
                    for (size_t j = 0; j < x.args.size(); ++j) {
                        if (!subtreeHasParam(x.args[j])) continue;
                        const int pj = j < x.callArgParams.size() ? x.callArgParams[j] : -1;
                        const bool onward = tgtFn && pj >= 0 && pj < (int)tgtFn->params.size() &&
                                            !tgtFn->params[(size_t)pj].output;
                        if (!onward) { f.demanding = true; break; }
                    }
                } else if (x.kind == ExprKind::Tuple) {
                    if (subtreeHasParam(ei)) f.demanding = true;
                }
            }
            for (const int vi2 : bodyVarIdx) {
                const VarStmt& vs = pf.variables[(size_t)vi2];
                if (vs.binding == VarBinding::Param && vs.slot == pi) {
                    if (vs.form == VarForm::Assign) f.written = true;  // 体内赋值记录（声明记录不算写）
                    continue;
                }
                if (vs.exprIndex >= 0 && subtreeHasParam(vs.exprIndex))
                    f.demanding = true;  // 存入变量（逃逸出借用视图）
            }
            for (int si = fn.bodyBegin; si >= 0 && si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                const Stmt& s = pf.stmts[(size_t)si];
                if (s.kind == StmtKind::ReturnStmt) {
                    if (s.expr >= 0 && subtreeHasParam(s.expr)) f.demanding = true;
                } else if (s.kind == StmtKind::DeleteStmt) {
                    if (s.deleteName == fn.params[(size_t)pi].name) f.written = true;
                } else if (s.kind == StmtKind::BindStmt || s.kind == StmtKind::DestructureStmt) {
                    if (s.expr >= 0 && subtreeHasParam(s.expr)) f.demanding = true;
                }
            }
            for (const int ei : bodyExprIdx) {
                if (!isParamName(ei)) continue;
                f.anyRead = true;
                if (!targetRoots.count(ei)) ++f.scanReads;
            }
            if (f.scanReads == 0 && !f.written && !f.demanding) f.scanReads = f.anyRead ? 1 : 0;
            return f;
        }

        PerfDecision ExprCheckCtx::paramPlan(int targetFile, int targetFunc, int pi) {
            const auto key = std::make_tuple(targetFile, targetFunc, pi);
            const auto it = paramPlanCache.find(key);
            if (it != paramPlanCache.end()) return it->second;
            if (paramPlanBusy.count(key)) return PerfDecision{};
            paramPlanBusy.insert(key);
            const PerfParamFacts facts = collectParamFacts(targetFile, targetFunc, pi);
            const PerfDecision dec = perfEval.decideParam(facts);
            paramPlanBusy.erase(key);
            paramPlanCache[key] = dec;
            if (dec.kind == ReprKind::BorrowTerminated) {
                noteParamBorrowHint(targetFile, targetFunc, pi, dec.maxLen);
            } else if (dec.kind == ReprKind::Tagged) {
                ParsedFile& pf = pfOf(targetFile);
                FunctionDecl& fn = pf.functions[(size_t)targetFunc];
                FuncParam& pm = fn.params[(size_t)pi];
                pm.paramTagged = true;
                pm.paramTagAlts = dec.tagAlts;
                pm.paramBorrowMaxLen = dec.maxLen;
            } else if (dec.kind == ReprKind::Materialized && dec.maxLen >= 0 && !dec.deadOnEntry) {
                // 写参（含条件写）/存入等物化参数：自有格按实参最大宽直接构造（内联格
                // +终止符槽），不要求实参唯一长度；条件写后读、读后写由格内容自然成立。
                ParsedFile& pf = pfOf(targetFile);
                FunctionDecl& fn = pf.functions[(size_t)targetFunc];
                FuncParam& pm = fn.params[(size_t)pi];
                pm.paramOwnMaxLen = std::max(pm.paramOwnMaxLen, dec.maxLen);
            }
            return dec;
        }

        bool ExprCheckCtx::paramBorrowFeasible(ParsedFile& pf, const Expr& e, int fid) {
            (void)pf;
            if (e.bindKind != VarBinding::Param || e.bindParam < 0) return false;
            const int tf = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
            if (tf < 0) return false;
            const PerfDecision plan = paramPlan(fid, tf, e.bindParam);
            // 借格/tagged 扫读，或物化自有格（最大宽定格、带终止符槽）扫读均可。
            return plan.kind == ReprKind::BorrowTerminated || plan.kind == ReprKind::Tagged ||
                   (plan.kind == ReprKind::Materialized && plan.maxLen >= 0 && !plan.deadOnEntry);
        }

        void ExprCheckCtx::requirePassStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid,
                                             int targetFile, int targetFunc, int pi) {
            if (!isNativeBoundName(pf, idx, fid)) return;
            if (seqLenOfExpr(pf, idx, env, fid) >= 0) return;
            const Expr& e = pf.exprs[(size_t)idx];
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            const auto fail = [&]() {
                noteLenErr(e.location, std::string("传参") + "需要编译期已知长度: '" + nm +
                           "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
            };
            if (pi < 0) { fail(); return; }
            const PerfDecision plan = paramPlan(targetFile, targetFunc, pi);
            if (plan.deadOnEntry) return;  // 入口值不被读（先写后读）：实参长度不参与判定
            const long long amax = maxKnownStrLenOfExpr(pf, idx, fid, 0, &env);
            if (!((plan.kind == ReprKind::BorrowTerminated || plan.kind == ReprKind::Tagged ||
                   plan.kind == ReprKind::Materialized) &&
                  amax >= 0 && amax <= plan.maxLen)) {
                // 最大长度不可知（或无参数计划）才维持报错；物化参数按最大宽在被调帧
                // 直接构造自有格（内联+终止符槽、入口按当轮长度填入），条件写参后读
                // 与存入变量同理，不要求实参唯一长度。len 等需求读点在函数内另行判定。
                fail();
                return;
            }
            if (e.kind == ExprKind::Name && e.bindKind != VarBinding::Param) {
                const std::string key = keyOfExpr(e, fid);
                if (!key.empty())
                    for (VarStmt& vs : pf.variables)
                        if (keyOfVarLhs(vs, fid) == key) vs.cellTerminator = true;
            }
            if (plan.kind == ReprKind::BorrowTerminated)
                noteParamBorrowHint(targetFile, targetFunc, pi, plan.maxLen);
        }

        void ExprCheckCtx::applyTaggedDecisions() {
            // 格级表示决策（收敛后一遍）：全部赋值已知字面量、无其他写（下标写/箭头写回/
            // 输出实参/getaddress）、前端按形态代价择优后回填 taggedAlts。
            // 表达式/变量记录循环深度图（按文件懒建）：语句平表递归走 While 条件与体（深度+1），
            // 其余语句子树同深度；VarDecl 记录深度取其语句深度。读/写频率分别计价用。
            struct DepthMaps { std::vector<int> expr; std::vector<int> var; };
            std::map<int, DepthMaps> depthByFile;
            const auto depthMapOf = [&](int fid2) -> const DepthMaps& {
                const auto itc = depthByFile.find(fid2);
                if (itc != depthByFile.end()) return itc->second;
                ParsedFile& pf2 = pfOf(fid2);
                DepthMaps dm;
                dm.expr.assign(pf2.exprs.size(), 0);
                dm.var.assign(pf2.variables.size(), 0);
                std::vector<char> seenE(pf2.exprs.size(), 0);
                std::function<void(int, int)> markExpr = [&](int ei, int depth) {
                    if (ei < 0 || ei >= (int)pf2.exprs.size() || seenE[(size_t)ei]) return;
                    seenE[(size_t)ei] = 1;
                    dm.expr[(size_t)ei] = depth;
                    const Expr& ex = pf2.exprs[(size_t)ei];
                    markExpr(ex.a, depth);
                    markExpr(ex.b, depth);
                    for (const int ai : ex.args) markExpr(ai, depth);
                };
                std::function<void(int, int, int)> walkStmts = [&](int begin, int end, int depth) {
                    int si = begin;
                    while (si >= 0 && si < end && si < (int)pf2.stmts.size()) {
                        const Stmt& s = pf2.stmts[(size_t)si];
                        const int spanEnd = stmtSpanEnd(pf2.stmts, si);
                        if (s.kind == StmtKind::WhileStmt) {
                            markExpr(s.cond, depth + 1);
                            for (const int re : s.rangeEnds) markExpr(re, depth + 1);
                            if (s.initBegin >= 0) walkStmts(s.initBegin, s.initEnd, depth);
                            if (s.thenBegin >= 0) walkStmts(s.thenBegin, s.thenEnd, depth + 1);
                        } else if (s.kind == StmtKind::IfStmt) {
                            markExpr(s.cond, depth);
                            if (s.initBegin >= 0) walkStmts(s.initBegin, s.initEnd, depth);
                            if (s.thenBegin >= 0) walkStmts(s.thenBegin, s.thenEnd, depth);
                            if (s.elseBegin >= 0) walkStmts(s.elseBegin, s.elseEnd, depth);
                        } else if (s.kind == StmtKind::SwitchStmt) {
                            markExpr(s.expr, depth);
                            for (const auto& cs : s.cases) {
                                for (const int ce : cs.exprs) markExpr(ce, depth);
                                if (cs.begin >= 0) walkStmts(cs.begin, cs.end, depth);
                            }
                        } else {
                            markExpr(s.expr, depth);
                            for (const int dn : s.destructureNames) markExpr(dn, depth);
                            if (s.varIndex >= 0 && s.varIndex < (int)pf2.variables.size()) {
                                const VarStmt& vs = pf2.variables[(size_t)s.varIndex];
                                dm.var[(size_t)s.varIndex] = depth;
                                markExpr(vs.exprIndex, depth);
                                markExpr(vs.addrTargetExpr, depth);
                            }
                        }
                        si = spanEnd;
                    }
                };
                walkStmts(0, (int)pf2.stmts.size(), 0);
                for (const auto& fn : pf2.functions)
                    if (fn.bodyBegin >= 0 && fn.bodyEnd > fn.bodyBegin)
                        walkStmts(fn.bodyBegin, fn.bodyEnd, 0);
                return depthByFile.emplace(fid2, std::move(dm)).first->second;
            };
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                std::map<std::string, std::vector<int>> byKey;
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (vs.binding == VarBinding::Param) continue;
                    const std::string key = keyOfVarLhs(vs, fid);
                    if (!key.empty()) byKey[key].push_back(vi);
                }
                const auto rootKeyOf = [&](ParsedFile& pf2, int fid2, int idx) {
                    int guard = 0, r = idx;
                    while (r >= 0 && r < (int)pf2.exprs.size() && ++guard <= 64) {
                        const Expr& x = pf2.exprs[(size_t)r];
                        if (x.kind == ExprKind::Index || x.kind == ExprKind::DotIndex) { r = x.a; continue; }
                        break;
                    }
                    if (r < 0 || r >= (int)pf2.exprs.size()) return std::string{};
                    const Expr& x = pf2.exprs[(size_t)r];
                    if (x.kind != ExprKind::Name && x.kind != ExprKind::DotIndex) return std::string{};
                    return keyOfExpr(x, fid2);
                };
                for (const auto& kv : byKey) {
                    const std::string& key = kv.first;
                    bool bad = false;
                    for (const int vi : kv.second) {
                        const VarStmt& vs = pf.variables[(size_t)vi];
                        // 函数值存储格（多候选，FuncAddrAnalyzer 定案）：形态为 通用值盒 函数值，
                        // 不得按字符串来源 tag 决策盖章
                        if (vs.heap || vs.addrBind || vs.addrAliased || vs.litPoolBind || vs.funcSlotStored) bad = true;
                    }
                    if (!bad) {
                        for (int fid2 = 0; fid2 < (int)filePaths_.size() && !bad; ++fid2) {
                            ParsedFile& pf2 = pfOf(fid2);
                            for (const Expr& e : pf2.exprs) {
                                // plain Name 整体赋值是 tag 格的正常写形态（字面量性由
                                // literalAltsOfKey 统一验）；下标根赋值才是不合格写。
                                if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size() &&
                                    pf2.exprs[(size_t)e.a].kind == ExprKind::Index &&
                                    rootKeyOf(pf2, fid2, e.a) == key) bad = true;
                                else if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && rootKeyOf(pf2, fid2, e.a) == key) bad = true;
                                else if (e.kind == ExprKind::Call) {
                                    if (e.parts.size() == 1 && e.parts[0] == "getaddress")
                                        for (const int a2 : e.args)
                                            if (rootKeyOf(pf2, fid2, a2) == key) bad = true;
                                    if (e.callSite >= 0 && e.callSite < (int)pf2.calls.size()) {
                                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                                        if (cs.targetFunc >= 0 && cs.targetFile >= 0 &&
                                            cs.targetFile < (int)filePaths_.size()) {
                                            const ParsedFile& tpf = pfOf(cs.targetFile);
                                            if (cs.targetFunc < (int)tpf.functions.size()) {
                                                const FunctionDecl& tfn = tpf.functions[(size_t)cs.targetFunc];
                                                for (size_t j = 0; j < e.args.size(); ++j) {
                                                    const int pj = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                                                    if (pj >= 0 && pj < (int)tfn.params.size() &&
                                                        tfn.params[(size_t)pj].output &&
                                                        rootKeyOf(pf2, fid2, e.args[j]) == key) bad = true;
                                                }
                                            }
                                        }
                                    }
                                }
                                if (bad) break;
                            }
                        }
                    }
                    if (bad) continue;
                    std::vector<std::string> alts;
                    if (!literalAltsOfKey(pf, key, fid, 0, alts) || alts.size() < 2) continue;
                    PerfCellFacts facts;
                    facts.tagAlts = alts;
                    const DepthMaps& depF = depthMapOf(fid);
                    for (const int vi : kv.second) {
                        const VarStmt& vs = pf.variables[(size_t)vi];
                        if (vs.valueKind == VarValueKind::BasicLit || vs.valueKind == VarValueKind::Expr ||
                            vs.valueKind == VarValueKind::Ref) {
                            ++facts.writes;
                            if (vi >= 0 && vi < (int)depF.var.size())
                                facts.writeLoopDepth = std::max(facts.writeLoopDepth, depF.var[(size_t)vi]);
                        }
                    }
                    for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                        const Expr& e = pf.exprs[(size_t)ei];
                        if (e.kind != ExprKind::Assign || e.a < 0 || e.a >= (int)pf.exprs.size()) continue;
                        const Expr& tgt = pf.exprs[(size_t)e.a];
                        if ((tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) &&
                            tgt.bindKind != VarBinding::Param && keyOfExpr(tgt, fid) == key) {
                            ++facts.writes;
                            if (ei >= 0 && ei < (int)depF.expr.size())
                                facts.writeLoopDepth = std::max(facts.writeLoopDepth, depF.expr[(size_t)ei]);
                        }
                    }
                    if (facts.writes == 0) continue;
                    for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                        ParsedFile& pf2 = pfOf(fid2);
                        const DepthMaps& depF2 = depthMapOf(fid2);
                        for (int ei = 0; ei < (int)pf2.exprs.size(); ++ei) {
                            const Expr& e = pf2.exprs[(size_t)ei];
                            if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                                keyOfExpr(e, fid2) == key) {
                                ++facts.reads;
                                if (ei >= 0 && ei < (int)depF2.expr.size())
                                    facts.loopDepth = std::max(facts.loopDepth, depF2.expr[(size_t)ei]);
                            }
                        }
                    }
                    const PerfDecision dec = perfEval.decideCell(facts);
                    if (dec.kind == ReprKind::Tagged)
                        for (const int vi : kv.second) pf.variables[(size_t)vi].taggedAlts = alts;
                }
            }
        }

        // 编译期整数范围事实（02 篇字节写入）：已知值/已知运算/random() 的结果范围；算不出返回 nullopt（不报错）。
        // 值写 bytes 元素时范围须落在 0..255（random(1000) 的 0..999 编译期报错）；下标写时范围与长度的关系判可判定越界（见 checkTarget Index）。
        std::optional<std::pair<long long, long long>> ExprCheckCtx::intRangeOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
            if (const std::optional<long long> v = knownIntOfExpr(pf, idx, env, fid))
                return std::pair<long long, long long>{*v, *v};
            const Expr& e = pf.exprs[(size_t)idx];
            const auto fit = [](__int128 lo, __int128 hi) -> std::optional<std::pair<long long, long long>> {
                const __int128 lim = (__int128)4000000000000000000ULL;
                if (lo < -lim || hi > lim || lo > hi) return std::nullopt;
                return std::pair<long long, long long>{(long long)lo, (long long)hi};
            };
            const auto mulR = [&](const std::pair<long long, long long>& a,
                                  const std::pair<long long, long long>& b) -> std::optional<std::pair<long long, long long>> {
                __int128 c[4] = {(__int128)a.first * b.first, (__int128)a.first * b.second,
                                 (__int128)a.second * b.first, (__int128)a.second * b.second};
                __int128 lo = c[0], hi = c[0];
                for (int i = 1; i < 4; ++i) { lo = c[i] < lo ? c[i] : lo; hi = c[i] > hi ? c[i] : hi; }
                return fit(lo, hi);
            };
            switch (e.kind) {
                case ExprKind::Unary: {
                    if ((UnOp)e.op != UnOp::Neg || e.a < 0) return std::nullopt;
                    const auto r = intRangeOfExpr(pf, e.a, env, fid);
                    if (!r) return std::nullopt;
                    return fit(-(__int128)r->second, -(__int128)r->first);
                }
                case ExprKind::Binary: {
                    if (e.b < 0) return std::nullopt;
                    const auto ra = intRangeOfExpr(pf, e.a, env, fid);
                    const auto rb = intRangeOfExpr(pf, e.b, env, fid);
                    if (!ra || !rb) return std::nullopt;
                    switch ((BinOp)e.op) {
                        case BinOp::Add: return fit((__int128)ra->first + rb->first, (__int128)ra->second + rb->second);
                        case BinOp::Sub: return fit((__int128)ra->first - rb->second, (__int128)ra->second - rb->first);
                        case BinOp::Mul: return mulR(*ra, *rb);
                        case BinOp::Mod: {
                            // rp 取模向零截断（符号随被除数，套件 (0-7)%2=-1）：结果幅值 < |除数|、符号随被除数
                            __int128 mag = -1;  // 结果幅值上界 |除数|-1
                            if (rb->first == rb->second && rb->first != 0)
                                mag = rb->first > 0 ? (__int128)rb->first - 1 : -(__int128)rb->first - 1;
                            else if (rb->first > 0) mag = (__int128)rb->second - 1;
                            else if (rb->second < 0) mag = -(__int128)rb->first - 1;
                            else return std::nullopt;
                            if (ra->second <= 0) return fit(-mag, 0);
                            if (ra->first >= 0) return fit(0, mag);
                            return fit(-mag, mag);
                        }
                        case BinOp::ShiftL: case BinOp::ShiftR: {
                            if (rb->first != rb->second || rb->first < 0 || rb->first > 62) return std::nullopt;
                            const int c = (int)rb->first;
                            if ((BinOp)e.op == BinOp::ShiftL)
                                return fit((__int128)ra->first << c, (__int128)ra->second << c);
                            const auto fdiv = [](long long v, int c) -> __int128 {
                                __int128 d = (__int128)1 << c;
                                __int128 q = (__int128)v / d;
                                if ((__int128)v % d != 0 && v < 0) --q;
                                return q;
                            };
                            return fit(fdiv(ra->first, c), fdiv(ra->second, c));
                        }
                        default: return std::nullopt;
                    }
                }
                case ExprKind::ArrowSeg: {
                    auto cur = intRangeOfExpr(pf, e.a, env, fid);
                    if (!cur) return std::nullopt;
                    std::optional<std::pair<long long, long long>> cr;
                    if (e.b >= 0) { cr = intRangeOfExpr(pf, e.b, env, fid); if (!cr) return std::nullopt; }
                    std::vector<std::pair<char, int>> groups;
                    for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                        const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                        const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                        const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                        if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                        else groups.emplace_back(ch, 1);
                    }
                    for (const auto& [ch, k] : groups) {
                        if (cr) {
                            if (ch == 'u' && k == 1) { auto r = fit((__int128)cur->first + cr->first, (__int128)cur->second + cr->second); if (!r) return std::nullopt; cur = r; }
                            else if (ch == 'u' && k == 2) { auto r = mulR(*cur, *cr); if (!r) return std::nullopt; cur = r; }
                            else if (ch == 'd' && k == 1) { auto r = fit((__int128)cur->first - cr->second, (__int128)cur->second - cr->first); if (!r) return std::nullopt; cur = r; }
                            else return std::nullopt;
                        } else {
                            if (ch == 'u' && k == 1) { auto r = fit((__int128)cur->first + 1, (__int128)cur->second + 1); if (!r) return std::nullopt; cur = r; }
                            else if (ch == 'd' && k == 1) { auto r = fit((__int128)cur->first - 1, (__int128)cur->second - 1); if (!r) return std::nullopt; cur = r; }
                            else return std::nullopt;
                        }
                    }
                    return cur;
                }
                case ExprKind::Call: {
                    if (e.parts.size() != 1 || e.parts[0] != "random") return std::nullopt;
                    const auto pt = [&](int ai) -> std::optional<long long> {
                        if (ai < 0 || ai >= (int)e.args.size()) return std::nullopt;
                        const auto r = intRangeOfExpr(pf, e.args[(size_t)ai], env, fid);
                        if (!r || r->first != r->second) return std::nullopt;
                        return r->first;
                    };
                    if (e.args.size() == 1) {
                        const auto n = pt(0);
                        if (!n || *n <= 0) return std::nullopt;
                        return fit(0, (__int128)*n - 1);
                    }
                    if (e.args.size() == 2) {
                        const auto a = pt(0), b = pt(1);
                        if (!a || !b || *a >= *b) return std::nullopt;
                        return fit(*a, (__int128)*b - 1);
                    }
                    return std::nullopt;
                }
                case ExprKind::Index: {
                    // bytes 元素读出恒在 0..255（基类型全为 bytes 时）
                    if (e.a < 0 || e.a >= (int)pf.exprs.size()) return std::nullopt;
                    const Expr& be = pf.exprs[(size_t)e.a];
                    if (be.typeSet.empty()) return std::nullopt;
                    for (const std::string& m : be.typeSet)
                        if (parseTypeName(m).kind != TKind::Bytes) return std::nullopt;
                    return fit(0, 255);
                }
                default: return std::nullopt;
            }
        }

        void ExprCheckCtx::refineCallTargets() {
            // ---- 调用目标按签名精化（在 resolveFunctions 按名解析之后）：参数个数/具名/方向 ----
            // 按名函数索引：gatherCands 原对每个调用表达式线性扫全文件函数表，单文件 O(调用数·函数数）。
            // 索引只建一次，候选集与原扫描完全一致（末尾 sort+unique 不依赖原序）。
            for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                const ParsedFile& pf2 = pfOf(fid2);
                auto& idx = funcsByName[(size_t)fid2];
                for (int i2 = 0; i2 < (int)pf2.functions.size(); ++i2) idx[pf2.functions[(size_t)i2].name].push_back(i2);
            }
            // unique 变量桶（按文件 + enclosingFunc）：调用实参移动判定原每（轮，调用点，实参）扫全文件变量表
            // 找首个 unique 匹配，单文件 O(轮数·调用·变量）。桶内保持变量表序、谓词不变，首命中与原扫描一致。
            for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                const ParsedFile& pf2 = pfOf(fid2);
                auto& byEnc = uniqVarsByEnc[(size_t)fid2];
                for (int vi = 0; vi < (int)pf2.variables.size(); ++vi)
                    if (pf2.variables[(size_t)vi].unique) byEnc[pf2.variables[(size_t)vi].enclosingFunc].push_back(vi);
            }
            const std::function<std::vector<std::pair<int, int>>(int, const std::string&, int, const std::string&, const CallSite&)> gatherCands =
                [&](int fid, const std::string& seg, int encFunc, const std::string& name, const CallSite& cs) {
                    std::vector<std::pair<int, int>> cands;
                    const auto addC = [&](int f, int fn) {
                        if (f >= 0 && fn >= 0) cands.emplace_back(f, fn);
                    };
                    if (cs.targetFunc >= 0) {
                        addC(cs.targetFile, cs.targetFunc);
                        const FunctionDecl& tf = funcOf(cs.targetFile, cs.targetFunc);
                        const ParsedFile& tpf = pfOf(cs.targetFile);
                        if (cs.targetFile >= 0 && cs.targetFile < (int)funcsByName.size()) {
                            const auto& bucket = funcsByName[(size_t)cs.targetFile];
                            const auto bit = bucket.find(tf.name);
                            if (bit != bucket.end())
                                for (const int i2 : bit->second) {
                                    const FunctionDecl& o = tpf.functions[(size_t)i2];
                                    if (o.segment == tf.segment && o.parentFunc == tf.parentFunc &&
                                        o.exported == tf.exported)
                                        addC(cs.targetFile, i2);
                                }
                        }
                    } else {
                        ParsedFile& pf = pfOf(fid);
                        const auto& bucket = funcsByName[(size_t)fid];
                        const auto bit = bucket.find(name);
                        if (bit != bucket.end()) {
                            for (const int i2 : bit->second) {
                                const FunctionDecl& o = pf.functions[(size_t)i2];
                                if (o.parentFunc < 0 && (o.segment == seg || o.segment.empty()))
                                    addC(fid, i2);
                            }
                            for (int anc = encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                                for (const int i2 : bit->second) {
                                    const FunctionDecl& o = pf.functions[(size_t)i2];
                                    if (o.parentFunc == anc) addC(fid, i2);
                                }
                                anc = pf.functions[(size_t)anc].parentFunc;
                            }
                        }
                        ResolvedFile& file = resolvedFiles_.at(filePaths_[(size_t)fid]);
                        if (const Binding* b = file.bindings.find({seg, name}); b && b->isFunction)
                            addC(b->fileId, b->funcIndex);
                        for (int anc = encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                            const auto fit = file.funcBindings.find({anc, name});
                            if (fit != file.funcBindings.end() && fit->second.isFunction)
                                addC(fit->second.fileId, fit->second.funcIndex);
                            anc = pf.functions[(size_t)anc].parentFunc;
                        }
                    }
                    std::sort(cands.begin(), cands.end());
                    cands.erase(std::unique(cands.begin(), cands.end()), cands.end());
                    return cands;
                };
            // 预处理：全部表达式调用与裸名候选定目标；旧调用只查必填参数缺失
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                for (int ei = 0; ei < (int)pf.exprs.size(); ++ei) {
                    Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind != ExprKind::Call || e.callSite < 0 || e.pathStringArg) continue;
                    if (e.parts.size() == 1 && isExprBuiltinName(e.parts[0])) continue;
                    { std::string canon; if (!e.parts.empty() && isConversionCallName(e.parts.back(), canon)) continue; }
                    CallSite& cs = pf.calls[(size_t)e.callSite];
                    // 调用头是参数名：经函数值槽位的调用（参数遮蔽同名函数），留待 FuncAddrAnalyzer 判定
                    if (callHeadIsParamName(pf, e)) {
                        cs.targetFile = -1;
                        cs.targetFunc = -1;
                        e.callArgParams.assign(e.args.size(), -1);
                        continue;
                    }
                    const std::vector<std::pair<int, int>> cands =
                        gatherCands(fid, e.seg, e.encFunc, e.parts.empty() ? std::string{} : e.parts.back(), cs);
                    std::vector<std::pair<int, int>> matches;
                    std::vector<int> winMap;
                    for (const auto& [tf, tfn] : cands) {
                        std::vector<int> mp;
                        if (matchSignature(funcOf(tf, tfn), e.argNames, (int)e.args.size(), mp)) {
                            matches.emplace_back(tf, tfn);
                            winMap = std::move(mp);
                        }
                    }
                    const std::string& nm = e.parts.empty() ? std::string{} : e.parts.back();
                    if (matches.empty()) {
                        // 函数体内未解析到的调用不判定（第 18 篇第 3 条旧口径）：留未解析，代码生成跳过
                        if (e.encFunc >= 0) {
                            cs.targetFile = -1;
                            cs.targetFunc = -1;
                            e.callArgParams.assign(e.args.size(), -1);
                            continue;
                        }
                        // 调用头可能是函数值变量槽位：留待 FuncAddrAnalyzer 按绑定判定（不确定时它按旧文案报错）
                        if (callHeadMayBeFuncSlot(pf, e)) {
                            cs.targetFile = -1;
                            cs.targetFunc = -1;
                            e.callArgParams.assign(e.args.size(), -1);
                            continue;
                        }
                        throw Error(e.location, "没有这个函数 '" + nm + "'");
                    }
                    if (matches.size() > 1)
                        throw Error(e.location, "函数 '" + nm + "' 有多个匹配的定义");
                    cs.targetFile = matches[0].first;
                    cs.targetFunc = matches[0].second;
                    e.callArgParams = std::move(winMap);
                }
                for (CallSite& cs : pf.calls) {
                    if (cs.exprIndex < 0) {   // 旧扫描调用：只查必填输入参数被省缺
                        if (cs.targetFunc >= 0) {
                            const FunctionDecl& tf = funcOf(cs.targetFile, cs.targetFunc);
                            for (const FuncParam& pm : tf.params)
                                if (!pm.output && !pm.hasDefault)
                                    throw Error(cs.location, "没有这个函数 '" + (cs.parts.empty() ? std::string{} : cs.parts.back()) + "'");
                        }
                        continue;
                    }
                    Expr& e = pf.exprs[(size_t)cs.exprIndex];
                    if (e.kind != ExprKind::Name) continue;   // Call 形已在上处理
                    const bool localVar = e.bindKind == VarBinding::Param || e.bindKind == VarBinding::Local ||
                                          e.bindKind == VarBinding::LoopLocal || e.bindKind == VarBinding::InitLocal ||
                                          e.bindKind == VarBinding::PrivateGlobal;
                    if (localVar) { cs.targetFile = -1; cs.targetFunc = -1; continue; }
                    const std::vector<std::pair<int, int>> cands =
                        gatherCands(fid, e.seg, e.encFunc, e.parts.empty() ? std::string{} : e.parts[0], cs);
                    std::vector<std::pair<int, int>> matches;
                    const std::vector<std::string> noArgs;
                    for (const auto& [tf, tfn] : cands) {
                        std::vector<int> mp;
                        if (matchSignature(funcOf(tf, tfn), noArgs, 0, mp)) matches.emplace_back(tf, tfn);
                    }
                    const std::string& nm = e.parts.empty() ? std::string{} : e.parts[0];
                    if (matches.size() > 1)
                        throw Error(e.location, "函数 '" + nm + "' 有多个匹配的定义");
                    if (matches.size() == 1) {
                        cs.targetFile = matches[0].first;
                        cs.targetFunc = matches[0].second;
                    } else {
                        cs.targetFile = -1;
                        cs.targetFunc = -1;   // 不是调用：普通表达式语句
                    }
                }
            }
        }

        // ---- 无条件递归形式分析（02 篇）：函数体内无条件自调/互调（回到自己）= 无穷递归，编译期报错。
        // 无条件 = 不在 if/while/switch 的支体内（头部的初始化与条件表达式在语句到达时必执行，支体不算）。

    }  // namespace exprcheck
}  // namespace rp::modules
