#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {

        void ExprCheckCtx::checkRecursionForm() {
            struct REdge { int tfile; int tfunc; Location at; };
            std::map<std::pair<int, int>, std::vector<REdge>> rgraph;
            const auto collectCalls = [&](ParsedFile& pf, int rootIdx, int encFunc, int fid,
                                          std::vector<REdge>& out) {
                std::vector<int> stack;
                if (rootIdx >= 0) stack.push_back(rootIdx);
                while (!stack.empty()) {
                    const int ei = stack.back(); stack.pop_back();
                    if (ei < 0 || ei >= (int)pf.exprs.size()) continue;
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind == ExprKind::Call && e.callSite >= 0 && e.encFunc == encFunc &&
                        !(e.parts.size() == 1 && isExprBuiltinName(e.parts[0]))) {
                        std::string canon;
                        const bool isConv = e.parts.size() == 1 && isConversionCallName(e.parts[0], canon);
                        const CallSite& cs = pf.calls[(size_t)e.callSite];
                        if (!isConv && cs.targetFile >= 0 && cs.targetFunc >= 0)
                            out.push_back(REdge{cs.targetFile, cs.targetFunc, e.location});
                    }
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (const int ai : e.args) stack.push_back(ai);
                }
            };
            const std::function<void(ParsedFile&, int, int, int, int, bool)> walkR =
                [&](ParsedFile& pf, int b, int e2, int encFunc, int fid, bool conditional) {
                    for (int si = b; si < e2; ++si) {
                        if (si < 0 || si >= (int)pf.stmts.size()) continue;
                        const Stmt& st = pf.stmts[(size_t)si];
                        if (st.enclosingFunc != encFunc) continue;   // 嵌套函数体另行分析
                        auto& edges = rgraph[{fid, encFunc}];
                        const auto scan = [&](int rootIdx) {
                            if (!conditional && rootIdx >= 0) collectCalls(pf, rootIdx, encFunc, fid, edges);
                        };
                        switch (st.kind) {
                            case StmtKind::IfStmt:
                                if (st.initBegin >= 0) walkR(pf, st.initBegin, st.initEnd, encFunc, fid, conditional);
                                scan(st.cond);
                                if (st.thenBegin >= 0) walkR(pf, st.thenBegin, st.thenEnd, encFunc, fid, true);
                                if (st.elseBegin >= 0) walkR(pf, st.elseBegin, st.elseEnd, encFunc, fid, true);
                                break;
                            case StmtKind::WhileStmt:
                                if (st.initBegin >= 0) walkR(pf, st.initBegin, st.initEnd, encFunc, fid, conditional);
                                scan(st.cond);
                                for (const int ri : st.rangeEnds) scan(ri);
                                if (st.thenBegin >= 0) walkR(pf, st.thenBegin, st.thenEnd, encFunc, fid, true);
                                break;
                            case StmtKind::SwitchStmt: {
                                scan(st.expr);
                                for (const auto& c : st.cases) {
                                    for (const int ei2 : c.exprs) scan(ei2);
                                    if (c.begin >= 0) walkR(pf, c.begin, c.end, encFunc, fid, true);
                                }
                                break;
                            }
                            case StmtKind::VarDeclStmt:
                            case StmtKind::UniqueStmt:
                                if (st.varIndex >= 0 && st.varIndex < (int)pf.variables.size())
                                    scan(pf.variables[(size_t)st.varIndex].exprIndex);
                                break;
                            default:
                                scan(st.expr);
                                break;
                        }
                        si = stmtSpanEnd(pf.stmts, si) - 1;   // 扁平池：支体已递归走过，跳过整条跨度防重复访问（stmtSpanEnd 含 init 区间与 else-if 整链）
                    }
                };
            for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
                ParsedFile& pf = pfOf(fid2);
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    if (fn.bodyBegin < 0) continue;   // 旧扫描形态不判定
                    walkR(pf, fn.bodyBegin, fn.bodyEnd, fi, fid2, false);
                }
            }
            // DFS 找无条件调用环（自调/互调）
            std::map<std::pair<int, int>, int> color;   // 0 白 1 灰 2 黑
            const std::function<void(int, int)> dfs =
                [&](int ffile, int ffunc) {
                    color[{ffile, ffunc}] = 1;
                    for (const REdge& e : rgraph[{ffile, ffunc}]) {
                        const auto key = std::make_pair(e.tfile, e.tfunc);
                        if (color[key] == 1)
                            throw Error(e.at, "无穷递归（编译期形式分析可判定）");
                        if (color[key] == 0) dfs(e.tfile, e.tfunc);
                    }
                    color[{ffile, ffunc}] = 2;
                };
            for (const auto& kv : rgraph)
                if (color[kv.first] == 0) dfs(kv.first.first, kv.first.second);
        }

        // ---- 成员对错误文案（「a 可能是 X」仅当出错侧确是并集变量时用）----
        TypeSet ExprCheckCtx::checkPairs(BinOpX op, const TypeSet& la, const TypeSet& rb, const Expr* L, const Expr* R, const Location& loc) {
                TypeSet result;
                if (la.empty() || rb.empty()) return result;
                for (const std::string& ta : la)
                    for (const std::string& tb : rb) {
                        const PairRes pr = validatePair(op, ta, tb);
                        if (!pr.ok) failPair(pr.fail, L, R, ta, tb, la.size(), rb.size(), loc);
                        result.push_back(pr.result);
                    }
                setNormalize(result);
                return result;
        }

        // 字面量运算溢出（编译期可决定）：两边皆字面量且结果超定宽整数界 → 编译报错
        void ExprCheckCtx::checkLitOverflow(const Expr& e, BinOpX op, const Expr* le, const Expr* re, const TypeSet& result) {
            if (result.size() != 1) return;
            __int128 mn = 0, mx = 0;
            if (!intRangeOf(parseTypeName(result[0]), mn, mx)) return;
            const auto bad = [&]() { throw Error(e.location, "整数超出 " + result[0] + " 范围"); };
            __int128 a = 0;
            if (!le || !parseLitI128(*le, a)) return;
            if (op == BinOpX::ShL) {
                long long cnt = 1;
                if (re) {
                    __int128 c = 0;
                    if (!parseLitI128(*re, c) || c < 0) return;
                    if (c > 4096) { if (a != 0) bad(); return; }
                    cnt = (long long)c;
                }
                __int128 f = 0;
                if (checkedPowI128(radixOf(parseTypeName(result[0])), cnt, f)) bad();
                __int128 r = 0;
                if (__builtin_mul_overflow(a, f, &r)) bad();
                if (r < mn || r > mx) bad();
                return;
            }
            __int128 b = 0;
            if (!re || !parseLitI128(*re, b)) return;
            __int128 r = 0;
            switch (op) {
                case BinOpX::Add: r = a + b; break;
                case BinOpX::Sub: r = a - b; break;
                case BinOpX::Mul: if (__builtin_mul_overflow(a, b, &r)) bad(); break;
                case BinOpX::DivI: if (b == 0) return; r = a / b; break;
                case BinOpX::Mod: if (b == 0) return; r = a % b; break;
                case BinOpX::Pow:
                    if (b < 0 || b > 4096) { if (b >= 0 && a != 0 && a != 1 && a != -1) bad(); return; }
                    if (checkedPowI128(a, (long long)b, r)) bad();
                    break;
                default: return;
            }
            if (r < mn || r > mx) bad();
        }

        std::vector<TypeSet> ExprCheckCtx::callOutputSets(ParsedFile& pf, const Expr& e) {
            std::vector<TypeSet> out;
            if (e.callSite < 0) return out;
            const CallSite& cs = pf.calls[(size_t)e.callSite];
            if (cs.targetFunc < 0) return out;
            const FunctionDecl& fn = funcOf(cs.targetFile, cs.targetFunc);
            for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                if (fn.params[(size_t)pi].output)
                    out.push_back(parTypes[(size_t)cs.targetFile][(size_t)cs.targetFunc][(size_t)pi]);
            return out;
        }

        std::vector<TypeSet> ExprCheckCtx::valueElemSets(ParsedFile& pf, int vIdx) {
                if (vIdx < 0 || vIdx >= (int)pf.exprs.size()) return {};
                const Expr& v = pf.exprs[(size_t)vIdx];
                if (v.kind == ExprKind::Tuple) {
                    std::vector<TypeSet> r;
                    for (const int ai : v.args) r.push_back(pf.exprs[(size_t)ai].typeSet);
                    return r;
                }
                if (v.kind == ExprKind::Call) return callOutputSets(pf, v);
                return {};
        }

        const std::vector<int>& ExprCheckCtx::uniqVarsOf(int fid, int enc) {
            static const std::vector<int> emptyBucket;
            const auto it = uniqVarsByEnc[(size_t)fid].find(enc);
            return it == uniqVarsByEnc[(size_t)fid].end() ? emptyBucket : it->second;
        }

        // ---- 赋值目标校验与环境更新（写入一律坍缩为值类型集）----
        void ExprCheckCtx::checkTarget(ParsedFile& pf, int idx, TypeEnv& env, int fid, const TypeSet& valueSet, int valueExprIdx, int elemIndex) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Name: {
                    const std::string key = keyOfExpr(e, fid);
                    if (!key.empty() && e.bindKind == VarBinding::TrueGlobal) {
                        // 真全局类型 = 全程序一切写入的并集（声明回放不得覆盖已累积的并集）
                        setUnionInto(env[key], valueSet);
                        const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                        const std::optional<KnownSeq> ks = applyTargetFacts(pf, env, fid, key, true, valueExprIdx, elemIndex);
                        noteStoreLen(pf, e, fid, env, valueSet, valueExprIdx, key, ks, oldKs);
                    } else if (!key.empty()) {
                        env[key] = valueSet;
                        const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                        const std::optional<KnownSeq> ks = applyTargetFacts(pf, env, fid, key, false, valueExprIdx, elemIndex);
                        noteStoreLen(pf, e, fid, env, valueSet, valueExprIdx, key, ks, oldKs);
                    }
                    break;
                }
                case ExprKind::DotIndex:
                    if (e.bindKind != VarBinding::Unresolved) {
                        const std::string key = keyOfExpr(e, fid);
                        if (!key.empty() && e.bindKind == VarBinding::TrueGlobal) {
                            setUnionInto(env[key], valueSet);
                            const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                            const std::optional<KnownSeq> ks = applyTargetFacts(pf, env, fid, key, true, valueExprIdx, elemIndex);
                            noteStoreLen(pf, e, fid, env, valueSet, valueExprIdx, key, ks, oldKs);
                        } else if (!key.empty()) {
                            env[key] = valueSet;
                            const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                            const std::optional<KnownSeq> ks = applyTargetFacts(pf, env, fid, key, false, valueExprIdx, elemIndex);
                            noteStoreLen(pf, e, fid, env, valueSet, valueExprIdx, key, ks, oldKs);
                        }
                    } else {
                        (void)checkExpr(pf, idx, env, fid, true);
                    }
                    break;
                case ExprKind::Index: {
                    const TypeSet bs = checkExpr(pf, e.a, env, fid, true);
                    const TypeSet is = checkExpr(pf, e.b, env, fid, true);
                    for (const std::string& m : is)
                        if (!isIntType(m)) throw Error(e.location, "类型不同");
                    if (e.a >= 0 && isNativeBoundName(pf, e.a, fid)) {
                        const std::optional<long long> ci = e.b >= 0 ? knownIntOfExpr(pf, e.b, env, fid) : std::nullopt;
                        if ((ci && *ci < 0) || seqLenOfExpr(pf, e.a, env, fid) < 0) {
                            const Expr& be = pf.exprs[(size_t)e.a];
                            noteLenErr(e.location, "字符串下标写入需要编译期已知长度且索引非负: '" +
                                       (be.parts.empty() ? std::string{} : be.parts.back()) + "'（第 8 篇）");
                        }
                    }
                    for (const std::string& m : bs) {
                        const TKind k = parseTypeName(m).kind;
                        if (k == TKind::Bytes) {
                            for (const std::string& vm : valueSet)
                                if (vm != "int-64") throw Error(e.location, "类型不同");
                            // 值域（02 篇）：编译期范围可判定且落在 0..255 外时报错；范围判定不了时不报错。
                            // random(1000) 的范围 0..999 编译期可判定，故报错（与字面量 256 同口径）。
                            if (valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                !(pf.exprs[(size_t)valueExprIdx].kind == ExprKind::ArrowSeg &&
                                  pf.exprs[(size_t)valueExprIdx].a == idx)) {
                                // 箭头写回（b[i]↑）不入值域检查：自增/自减在字节宽内回绕（存 i8 截断），恒在 0..255
                                bool badVal = false;
                                const auto vr = intRangeOfExpr(pf, valueExprIdx, env, fid);
                                if (vr) badVal = vr->first < 0 || vr->second > 255;
                                else badVal = !literalIntInRange(pf.exprs[(size_t)valueExprIdx], 0, 255);
                                if (badVal)
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "写入超出 0 到 255");
                            }
                            // 写下标（02 篇）：长度与下标范围都可判定、且范围全在界外时报错。范围与界外重叠
                            // （如 random(1000)）判定不了实际是否越界：不报错、不处理（未定义行为）。
                            if (e.a >= 0 && e.b >= 0) {
                                const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.a, env, fid);
                                const auto ir = intRangeOfExpr(pf, e.b, env, fid);
                                if (ks && ir && (ir->second < ks->lo || ir->first > ks->hi))
                                    throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                            }
                        } else if (k == TKind::Tuple) {
                            // 元组项数固定：字面下标 + 已知长度可决定越界时编译报错（动态越界运行期崩溃）
                            if (e.b >= 0 && e.b < (int)pf.exprs.size()) {
                                long long lit = 0;
                                if (parseLitInt(pf.exprs[(size_t)e.b], lit)) {
                                    const std::optional<KnownSeq> ks = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
                                    if (ks && (lit < ks->lo || lit > ks->hi))
                                        throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                                }
                            }
                        } else if (k == TKind::String) {
                            // 字符串下标写（第 2/8 篇）：只写首字节——值须单一 string（编译期已知时长度恰 1）
                            // 或单一 int-64 字节码（值域 0..255 同 bytes 写）
                            bool hasStrW = false, hasIntW = false;
                            for (const std::string& vm : valueSet) {
                                if (vm == "string") hasStrW = true;
                                else if (vm == "int-64") hasIntW = true;
                                else throw Error(e.location, "类型不同");
                            }
                            if (hasStrW && hasIntW) throw Error(e.location, "类型不同");
                            if (hasStrW && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size()) {
                                const auto ks2 = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                                if (ks2 && !(ks2->lo == 0 && ks2->hi == 0))
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "字符串下标写入的值长度须为 1");
                            }
                            if (hasIntW && !hasStrW && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                !(pf.exprs[(size_t)valueExprIdx].kind == ExprKind::ArrowSeg &&
                                  pf.exprs[(size_t)valueExprIdx].a == idx)) {
                                bool badVal = false;
                                const auto vr = intRangeOfExpr(pf, valueExprIdx, env, fid);
                                if (vr) badVal = vr->first < 0 || vr->second > 255;
                                else badVal = !literalIntInRange(pf.exprs[(size_t)valueExprIdx], 0, 255);
                                if (badVal)
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "写入超出 0 到 255");
                            }
                            if (e.a >= 0 && e.b >= 0) {
                                const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.a, env, fid);
                                const auto ir = intRangeOfExpr(pf, e.b, env, fid);
                                if (ks && ir && (ir->second < ks->lo || ir->first > ks->hi))
                                    throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                            }
                        } else {
                            throw Error(e.location, "类型不同");
                        }
                    }
                    // 已知序列的基是名字时更新范围/内容（字面量下标与值才可决定）。
                    // bytes 下标写不改长度：范围外写后已知序列作废（02 篇：可判定越界已报错，判定不了是未定义行为），不补 0 扩展。
                    if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        const Expr& be = pf.exprs[(size_t)e.a];
                        if (be.kind == ExprKind::Name || be.kind == ExprKind::DotIndex) {
                            const std::string key = keyOfExpr(be, fid);
                            if (!key.empty()) { intErase(env, key); elemErase(env, key); }
                            // 覆盖层下序列可能只在回退层：取副本改完写回本层（不得就地改全局格）
                            std::optional<KnownSeq> sqCopy = key.empty() ? std::nullopt : chainSeq(env, key);
                            if (sqCopy) {
                                KnownSeq& sq = *sqCopy;
                                long long lit = 0;
                                const bool idxLit = e.b >= 0 && e.b < (int)pf.exprs.size() &&
                                                    parseLitInt(pf.exprs[(size_t)e.b], lit);
                                bool bytesBase = false;
                                for (const std::string& m : bs)
                                    if (parseTypeName(m).kind == TKind::Bytes) bytesBase = true;
                                if (!idxLit) {
                                    // 下标写不改变长度（单字节改写/字节写均为保长操作）：只清内容事实保长度范围。
                                    // 旧 seqErase 整作废会毒化循环回边二查的长度事实，误拒运行期下标写（f_loop_write_idx）。
                                    sq.hasBytes = false;
                                    sq.bytes.clear();
                                    env.deadSeqs.erase(key);
                                    env.seqs[key] = sq;
                                } else if (bytesBase && (lit < sq.lo || lit > sq.hi)) {
                                    seqErase(env, key);
                                } else {
                                    const long long oldLo = sq.lo;
                                    sq.lo = std::min(sq.lo, lit);
                                    sq.hi = std::max(sq.hi, lit);
                                    if (sq.hi - sq.lo > (1 << 20)) {
                                        seqErase(env, key);
                                    } else {
                                        if (sq.hasBytes) {
                                            std::vector<unsigned char> nb((size_t)(sq.hi - sq.lo + 1), 0);
                                            for (size_t i2 = 0; i2 < sq.bytes.size(); ++i2)
                                                nb[(size_t)(oldLo - sq.lo) + i2] = sq.bytes[i2];
                                            long long bv = -1;
                                            const bool valLit = valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                                                parseLitInt(pf.exprs[(size_t)valueExprIdx], bv) && bv >= 0 && bv <= 255;
                                            if (valLit) {
                                                nb[(size_t)(lit - sq.lo)] = (unsigned char)bv;
                                                sq.bytes = std::move(nb);
                                            } else {
                                                sq.hasBytes = false;
                                                sq.bytes.clear();
                                            }
                                        }
                                        env.seqs[key] = sq;
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
                case ExprKind::Tuple:
                    for (const int ai : e.args) checkTarget(pf, ai, env, fid, {}, -1, -1);
                    break;
                default:
                    (void)checkExpr(pf, idx, env, fid, true);
                    break;
            }
        }

        std::optional<KnownSeq> ExprCheckCtx::applyTargetFacts(ParsedFile& pf, TypeEnv& env, int fid,
                                                           const std::string& key, bool trueGlobal,
                                                           int valueExprIdx, int elemIndex) {
            std::optional<KnownSeq> ks;
            std::optional<long long> iv;
            std::vector<std::optional<KnownSeq>> elems;
            bool hasElems = false;
            if (elemIndex >= 0 && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size()) {
                const std::vector<std::optional<KnownSeq>> es = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                if (!es.empty() && elemIndex < (int)es.size()) ks = es[(size_t)elemIndex];
                else {
                    ks = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                    iv = knownIntOfExpr(pf, valueExprIdx, env, fid);
                    elems = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                    hasElems = true;
                }
            } else if (valueExprIdx >= 0) {
                ks = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                iv = knownIntOfExpr(pf, valueExprIdx, env, fid);
                elems = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                hasElems = true;
            }
            if (trueGlobal) {
                if (ks) {
                    const auto cur = chainSeq(env, key);
                    if (cur && *cur == *ks) { /* 一致：保留 */ }
                    else if (!cur && !env.deadSeqs.count(key)) env.seqs[key] = *ks;
                    else seqErase(env, key);
                } else seqErase(env, key);
                if (iv) {
                    const auto cur = chainInt(env, key);
                    if (cur && *cur == *iv) { /* 一致：保留 */ }
                    else if (!cur && !env.deadInts.count(key)) env.ints[key] = *iv;
                    else intErase(env, key);
                } else intErase(env, key);
                if (hasElems) {
                    const auto cur = chainElems(env, key);
                    if (cur && *cur == elems) { /* 一致：保留 */ }
                    else if (!cur && !env.deadElemSeqs.count(key)) env.elemSeqs[key] = elems;
                    else elemErase(env, key);
                } else elemErase(env, key);
            } else {
                if (ks) env.seqs[key] = *ks; else seqErase(env, key);
                if (iv) env.ints[key] = *iv; else intErase(env, key);
                if (hasElems) env.elemSeqs[key] = elems; else elemErase(env, key);
            }
            return ks;
        }

        void ExprCheckCtx::noteStoreLen(ParsedFile& pf, Expr& e, int fid, const TypeEnv& env, const TypeSet& valueSet,
                                        int valueExprIdx, const std::string& key,
                                        const std::optional<KnownSeq>& ks, const std::optional<KnownSeq>& oldKs) {
            // ↑/←←← 写回池格在代码生成跳过（结果只作临时值）：不按存入池格执法格宽/已知长度
            if (e.bindKind == VarBinding::LiteralGlobal && valueExprIdx >= 0 &&
                valueExprIdx < (int)pf.exprs.size()) {
                const Expr& ve3 = pf.exprs[(size_t)valueExprIdx];
                if (ve3.kind == ExprKind::ArrowSeg ||
                    (ve3.kind == ExprKind::Binary && (BinOp)ve3.op == BinOp::Append))
                    return;
            }
            // 字面量绑定格定宽：编译期已知长度超过格宽即报错（写入会越过池格边界，第 8 篇）
            if (valueExprIdx >= 0 && e.bindKind == VarBinding::LiteralGlobal && ks && oldKs &&
                seqLenOf(*ks) > seqLenOf(*oldKs)) {
                const std::string nm2 = !e.bindCellName.empty() ? e.bindCellName
                                     : (e.parts.empty() ? std::string{} : e.parts.back());
                noteLenErr(pf.exprs[(size_t)valueExprIdx].location,
                           "赋值长度超过字面量格宽度，无法存入变量 '" + nm2 + "'（第 8 篇）");
                return;
            }
            if (valueExprIdx < 0 || ks) return;
            // 唯一长度未知但最大长度可知（参数计划最大宽 / 重复上界 / 全部赋值最大长）：
            // 按最大宽定格存入，与 VarStmt 门禁同口径，不再误拒。
            if (maxKnownStrLenOfExpr(pf, valueExprIdx, fid, 0, &env) >= 0) return;
            if (valueSet.size() != 1 || valueSet[0] != "string") return;
            if (e.bindModule || e.bindRec >= 0 || e.bindKind == VarBinding::PrivateGlobal) return;
            if (!key.empty() && heapKeysByFile[(size_t)fid].count(key)) return;
            const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                                 : (e.parts.empty() ? std::string{} : e.parts.back());
            noteLenErr(pf.exprs[(size_t)valueExprIdx].location,
                       "字符串长度编译期未知，不能存入变量 '" + nm + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
        }

        void ExprCheckCtx::distributeTarget(ParsedFile& pf, int tIdx, TypeEnv& env, int fid, const TypeSet& vset, int vExprIdx) {
            if (tIdx < 0 || tIdx >= (int)pf.exprs.size()) return;
            Expr& t = pf.exprs[(size_t)tIdx];
            if (t.kind == ExprKind::Tuple) {
                const std::vector<TypeSet> elems = valueElemSets(pf, vExprIdx);
                for (size_t i = 0; i < t.args.size(); ++i) {
                    const int evIdx = (vExprIdx >= 0 && vExprIdx < (int)pf.exprs.size() &&
                                       pf.exprs[(size_t)vExprIdx].kind == ExprKind::Tuple &&
                                       i < pf.exprs[(size_t)vExprIdx].args.size())
                        ? pf.exprs[(size_t)vExprIdx].args[i] : vExprIdx;
                    checkTarget(pf, t.args[i], env, fid, i < elems.size() ? elems[i] : TypeSet{}, evIdx, i);
                }
            } else {
                checkTarget(pf, tIdx, env, fid, vset, vExprIdx, -1);
            }
        }

        // ---- 表达式检查主干 ----

    }  // namespace exprcheck
}  // namespace rp::modules
