#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

// ExprCheckCtx 方法定义：调用结果已知序列（knownSeqCall/viaCallResultSeq；自 ExprCheckEval.cpp 拆出）。

namespace rp::modules {
    namespace exprcheck {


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
            // 零参用户调用：返回事实与带实参调用同口径（守卫外补查，零参 g() 的 return 溯源由此入节点回填）
            if (e.args.empty() && e.parts.size() == 1 && e.parts[0] != "bytes" &&
                e.callSite >= 0 && e.callSite < (int)pf.calls.size()) {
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

    }  // namespace exprcheck
}  // namespace rp::modules
