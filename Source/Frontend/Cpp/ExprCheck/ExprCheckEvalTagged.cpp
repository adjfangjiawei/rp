#include "ExprCheckCtx.h"

#include <algorithm>
#include <unordered_set>

namespace rp::modules {
    namespace exprcheck {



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
                        if (vs.addrDeadInit || (vs.exprIndex >= 0 && vs.exprIndex < (int)pf.exprs.size() && pf.exprs[(size_t)vs.exprIndex].dead)) continue;  // 死写不计价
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
