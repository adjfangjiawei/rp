#include "ExprCheckCtx.h"

namespace rp::modules {
    namespace exprcheck {

        ExprCheckCtx::ExprCheckCtx(const std::vector<std::filesystem::path>& filePaths,
                                   std::unordered_map<std::filesystem::path, ResolvedFile>& resolvedFiles)
            : filePaths_(filePaths), resolvedFiles_(resolvedFiles) {
            parTypes.assign(filePaths_.size(), {});
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& pf = pfOf(fid);
                parTypes[(size_t)fid].resize(pf.functions.size());
                for (size_t fi = 0; fi < pf.functions.size(); ++fi)
                    parTypes[(size_t)fid][fi].assign(pf.functions[fi].params.size(), {});
            }
            parSeqs.assign(filePaths_.size(), {});
            parInts.assign(filePaths_.size(), {});
            parElems.assign(filePaths_.size(), {});
            retSeqs.assign(filePaths_.size(), {});
            retElems.assign(filePaths_.size(), {});
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& pf0 = pfOf(fid);
                parSeqs[(size_t)fid].resize(pf0.functions.size());
                parInts[(size_t)fid].resize(pf0.functions.size());
                parElems[(size_t)fid].resize(pf0.functions.size());
                retSeqs[(size_t)fid].resize(pf0.functions.size());
                retElems[(size_t)fid].resize(pf0.functions.size());
                for (size_t fi = 0; fi < pf0.functions.size(); ++fi) {
                    parSeqs[(size_t)fid][fi].assign(pf0.functions[fi].params.size(), {});
                    parInts[(size_t)fid][fi].assign(pf0.functions[fi].params.size(), {});
                    parElems[(size_t)fid][fi].assign(pf0.functions[fi].params.size(), {});
                    size_t nout = 0;
                    for (const auto& pm : pf0.functions[fi].params) if (pm.output) ++nout;
                    retElems[(size_t)fid][fi].assign(nout, {});
                }
            }
            heapKeysByFile.assign(filePaths_.size(), {});
            funcsByName.assign(filePaths_.size(), {});
            uniqVarsByEnc.assign(filePaths_.size(), {});
        }

        void ExprCheckCtx::joinSeqFact(ParSeqFact& f, const std::optional<KnownSeq>& cand) {
            if (f.dead) return;
            if (!f.seen) { f.seen = true; f.v = cand; changed = true; return; }
            if (f.v != cand) {
                // 长度一致仅字节不同：退为仅长度事实（长度执法只需长度，字节事实失效）；长度不一才判死
                if (f.v && cand && f.v->hi - f.v->lo == cand->hi - cand->lo) {
                    KnownSeq w;
                    w.lo = 0;
                    w.hi = cand->hi - cand->lo;
                    if (*f.v != w) { f.v = w; changed = true; }
                    return;
                }
                f.dead = true; f.v.reset(); changed = true;
            }
        }

        void ExprCheckCtx::joinIntFact(ParIntFact& f, const std::optional<long long>& cand) {
            if (f.dead) return;
            if (!f.seen) { f.seen = true; f.v = cand; changed = true; return; }
            if (f.v != cand) { f.dead = true; f.v.reset(); changed = true; }
        }

        void ExprCheckCtx::joinElemFact(ParElemFact& f, const std::vector<std::optional<KnownSeq>>& cand) {
            if (f.dead) return;
            if (!f.seen) { f.seen = true; f.v = cand; changed = true; return; }
            if (f.v != cand) {
                // 逐元素等长放宽（与 joinSeqFact 同口径）；任一元素长度不一则判死
                bool ok = f.v.size() == cand.size();
                std::vector<std::optional<KnownSeq>> w;
                for (size_t i = 0; ok && i < cand.size(); ++i) {
                    const auto& a = f.v[i];
                    const auto& b = cand[i];
                    if (a == b) { w.push_back(a); continue; }
                    if (a && b && a->hi - a->lo == b->hi - b->lo) {
                        KnownSeq lw;
                        lw.lo = 0;
                        lw.hi = b->hi - b->lo;
                        w.push_back(lw);
                        continue;
                    }
                    ok = false;
                }
                if (ok) {
                    if (w != f.v) { f.v = std::move(w); changed = true; }
                    return;
                }
                f.dead = true; f.v.clear(); changed = true;
            }
        }

        ParsedFile& ExprCheckCtx::pfOf(int fid) {
            return resolvedFiles_.at(filePaths_[(size_t)fid]).parsed;
        }

        const FunctionDecl& ExprCheckCtx::funcOf(int fid, int fi) {
            return pfOf(fid).functions[(size_t)fi];
        }

        std::string ExprCheckCtx::keyOfExpr(const Expr& e, int fid) {
            return keyOfCells(e.bindKind, e.bindScope, e.bindFile, e.bindBlock, e.bindCellName, e.bindParam,
                              (e.bindKind == VarBinding::Param || e.bindKind == VarBinding::Local ||
                               e.bindKind == VarBinding::LoopLocal || e.bindKind == VarBinding::InitLocal ||
                               e.bindKind == VarBinding::PrivateGlobal) &&
                              e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc, fid);
        }

        std::string ExprCheckCtx::keyOfVarValue(const VarStmt& vs, int fid) {
            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                   : (vs.valueParts.empty() ? std::string{} : vs.valueParts.back());
            return keyOfCells(vs.valueBinding, vs.valueScope, vs.valueCellFile, vs.valueCellBlock, nm,
                              vs.valueSlot,
                              (vs.valueBinding == VarBinding::Param || vs.valueBinding == VarBinding::Local ||
                               vs.valueBinding == VarBinding::LoopLocal || vs.valueBinding == VarBinding::InitLocal ||
                               vs.valueBinding == VarBinding::PrivateGlobal) &&
                              vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, fid);
        }

        std::string ExprCheckCtx::keyOfVarLhs(const VarStmt& vs, int fid) {
            return keyOfCells(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                              vs.cellName.empty() ? vs.name : vs.cellName, vs.slot,
                              (vs.binding == VarBinding::Param || vs.binding == VarBinding::Local ||
                               vs.binding == VarBinding::LoopLocal || vs.binding == VarBinding::InitLocal ||
                               vs.binding == VarBinding::PrivateGlobal) &&
                              vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, fid);
        }

        // skipLocals=true 时只合并 G/P 全局键入 dst（迭代驱动收尾用）：L 参数/局部键每轮在函数 walk 内重算，
        void ExprCheckCtx::typeOfSet(TypeEnv& env, const std::string& key, const std::string& val) {
            typeOfRevEraseKey(env, key);
            env.typeOf.emplace(key, val);
            env.typeOfRev[val].insert(key);
        }

        void ExprCheckCtx::typeOfErase(TypeEnv& env, const std::string& key) {
            typeOfRevEraseKey(env, key);
            if (env.base) env.deadTypeOf.insert(key);
        }

        // 清除“出处为 val 的全部记录”：本层删，回退层以 dead 标记挡住（原整表拷贝下回退层与本层同表）
        bool ExprCheckCtx::mergeEnvInto(TypeEnv& dst, const TypeEnv& src, bool skipLocals) {
            bool changed = false;  // 本次合并是否真修改 dst（while 回边第二遍跳过判据）
            for (const auto& [k, v] : src.types) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;
                TypeSet& dstSet = dst[k];  // dst[k] 首见时从 dst 回退层种入，与整表拷贝等价（种入本身不算修改）
                const size_t beforeSize = dstSet.size();
                setUnionInto(dstSet, v);
                if (dstSet.size() != beforeSize) changed = true;
            }
            // typeOf 出处仅当各汇合路一致时保留：dst 本层键按 src 有效值对齐（缺失即失效并向回退层标记）
            for (auto it = dst.typeOf.begin(); it != dst.typeOf.end();) {
                const std::string k = it->first;
                const std::optional<std::string> eff = chainTypeOf(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                changed = true;
                const std::string oldV = it->second;
                const auto ro = dst.typeOfRev.find(oldV);
                if (ro != dst.typeOfRev.end()) {
                    ro->second.erase(k);
                    if (ro->second.empty()) dst.typeOfRev.erase(ro);
                }
                if (eff) {
                    dst.typeOfRev[*eff].insert(k);
                    it->second = *eff; ++it; continue;
                }
                it = dst.typeOf.erase(it);
                if (dst.base) dst.deadTypeOf.insert(k);
            }
            for (const auto& [k, v] : src.typeOf) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;
                if (!dst.typeOf.count(k)) {
                    dst.typeOf.emplace(k, v);
                    dst.typeOfRev[v].insert(k);
                    dst.deadTypeOf.erase(k);
                    changed = true;
                }
            }
            for (const std::string& k : src.deadTypeOf)
                if (!dst.typeOf.count(k) && dst.deadTypeOf.insert(k).second) changed = true;
            // 已知序列仅当各汇合路一致时保留；dst 无此键时从 src 有效层（回退链自底向上，
            // dead 挡下层）插入——使真全局格的已知序列跨函数累积（各写一致才留存）。
            // ints/elemSeqs 同构（汇合一致才保留）。blocked 记录本轮已被对侧否定过的键，防再插入。
            std::unordered_set<std::string> blockedSeq, blockedInt, blockedElem;
            for (auto it = dst.seqs.begin(); it != dst.seqs.end();) {
                const std::string k = it->first;
                const std::optional<KnownSeq> eff = chainSeq(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                if (eff && eff->hi - eff->lo == it->second.hi - it->second.lo) {
                    // 仅字节不同、长度一致：退为仅长度事实保留（不阻塞、不标 dead）
                    KnownSeq w;
                    w.lo = 0;
                    w.hi = eff->hi - eff->lo;
                    if (w != it->second) { it->second = w; changed = true; }
                    ++it;
                    continue;
                }
                changed = true;
                blockedSeq.insert(k);
                it = dst.seqs.erase(it);
                if (dst.base) dst.deadSeqs.insert(k);
            }
            for (const std::string& k : src.deadSeqs)
                if (!dst.seqs.count(k) && dst.deadSeqs.insert(k).second) changed = true;
            for (auto it = dst.ints.begin(); it != dst.ints.end();) {
                const std::string k = it->first;
                const std::optional<long long> eff = chainInt(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                changed = true;
                blockedInt.insert(k);
                it = dst.ints.erase(it);
                if (dst.base) dst.deadInts.insert(k);
            }
            for (const std::string& k : src.deadInts)
                if (!dst.ints.count(k) && dst.deadInts.insert(k).second) changed = true;
            for (auto it = dst.elemSeqs.begin(); it != dst.elemSeqs.end();) {
                const std::string k = it->first;
                const std::optional<std::vector<std::optional<KnownSeq>>> eff = chainElems(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                changed = true;
                blockedElem.insert(k);
                it = dst.elemSeqs.erase(it);
                if (dst.base) dst.deadElemSeqs.insert(k);
            }
            for (const std::string& k : src.deadElemSeqs)
                if (!dst.elemSeqs.count(k) && dst.deadElemSeqs.insert(k).second) changed = true;
            const auto insertEff = [&](auto getMap, auto getDead, auto chainFn, auto& blocked, auto& dstMap, auto& dstDead) {
                std::map<std::string, typename std::decay_t<decltype(getMap(dst))>::mapped_type> effAll;
                std::unordered_set<std::string> deadAll;
                std::vector<const TypeEnv*> layers;
                for (const TypeEnv* e = &src; e; e = e->base) layers.push_back(e);
                for (auto lit = layers.rbegin(); lit != layers.rend(); ++lit) {
                    for (const std::string& k : getDead(**lit)) { effAll.erase(k); deadAll.insert(k); }
                    for (const auto& [k, v] : getMap(**lit)) if (!deadAll.count(k)) effAll[k] = v;
                }
                for (const auto& [k, v] : effAll) {
                    if (skipLocals && !k.empty() && k[0] == 'L') continue;
                    if (blocked.count(k) || dstDead.count(k)) continue;
                    const auto cur = chainFn(dst, k);
                    if (cur) {
                        if (*cur != v) {
                            if constexpr (std::is_same_v<typename std::decay_t<decltype(getMap(dst))>::mapped_type, KnownSeq>) {
                                if (cur->hi - cur->lo == v.hi - v.lo) {
                                    KnownSeq w;
                                    w.lo = 0;
                                    w.hi = v.hi - v.lo;
                                    if (!dstMap.count(k) || dstMap[k] != w) { dstMap[k] = w; changed = true; }
                                    continue;
                                }
                            }
                            dstMap.erase(k);
                            if (dst.base) dstDead.insert(k);
                            changed = true;
                        }
                        continue;
                    }
                    dstMap[k] = v;
                    changed = true;
                }
                // 对侧已显式失效（dead）的键：dst 经回退链可见的值一并挡下（保留环只遍历 dst 本层键，
                // 回退层可见键漏挡会让上一轮的事实在下一轮复活）
                for (const std::string& k : deadAll) {
                    if (effAll.count(k)) continue;
                    if (skipLocals && !k.empty() && k[0] == 'L') continue;
                    if (chainFn(dst, k)) {
                        dstMap.erase(k);
                        if (dst.base) dstDead.insert(k);
                        changed = true;
                    }
                }
            };
            insertEff([](const TypeEnv& e) -> const auto& { return e.seqs; },
                      [](const TypeEnv& e) -> const auto& { return e.deadSeqs; },
                      chainSeq, blockedSeq, dst.seqs, dst.deadSeqs);
            insertEff([](const TypeEnv& e) -> const auto& { return e.ints; },
                      [](const TypeEnv& e) -> const auto& { return e.deadInts; },
                      chainInt, blockedInt, dst.ints, dst.deadInts);
            insertEff([](const TypeEnv& e) -> const auto& { return e.elemSeqs; },
                      [](const TypeEnv& e) -> const auto& { return e.deadElemSeqs; },
                      chainElems, blockedElem, dst.elemSeqs, dst.deadElemSeqs);
            return changed;
        }

        // 表达式的已知序列（字面量/名字拷贝/bytes·str 转换/元组长度）；其余不可决定
        std::optional<KnownSeq> ExprCheckCtx::knownSeqOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid) {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return std::nullopt;
                const Expr& e = pf.exprs[(size_t)idx];
                // 拼接（含 ←←← 追加的运行时值）：两边皆知才知；内容皆知则内容相接，否则仅长度
                const auto concatSeqs = [&](const std::optional<KnownSeq>& a, const std::optional<KnownSeq>& b)
                    -> std::optional<KnownSeq> {
                    if (!a || !b) return std::nullopt;
                    const long long tot = seqLenOf(*a) + seqLenOf(*b);
                    if (tot < 0 || tot > (1LL << 40)) return std::nullopt;
                    if (a->hasBytes && b->hasBytes && tot <= (1 << 20)) {
                        KnownSeq ks;
                        ks.lo = 0;
                        ks.hi = tot - 1;
                        ks.hasBytes = true;
                        ks.bytes = a->bytes;
                        ks.bytes.insert(ks.bytes.end(), b->bytes.begin(), b->bytes.end());
                        return ks;
                    }
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = tot - 1;
                    return ks;
                };
                // 重复 c 份（↑ 语第 8 篇裁定：cnt+1 份在调用处折算，此处 c 为实际份数；c<=0 得空串）
                const auto repeatSeq = [&](const KnownSeq& a, long long c) -> std::optional<KnownSeq> {
                    if (c <= 0) {
                        KnownSeq ks;
                        ks.lo = 0;
                        ks.hi = -1;
                        ks.hasBytes = true;
                        return ks;
                    }
                    const long long la = seqLenOf(a);
                    if (la < 0 || (la > 0 && c > (1LL << 40) / la)) return std::nullopt;
                    const long long tot = la * c;
                    if (a.hasBytes && tot <= (1 << 20) && la == (long long)a.bytes.size()) {
                        KnownSeq ks;
                        ks.lo = a.lo;
                        ks.hi = a.lo + tot - 1;
                        ks.hasBytes = true;
                        ks.bytes.reserve((size_t)tot);
                        for (long long i2 = 0; i2 < c; ++i2)
                            ks.bytes.insert(ks.bytes.end(), a.bytes.begin(), a.bytes.end());
                        return ks;
                    }
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = tot - 1;
                    return ks;
                };
                // runtime str() 的浮点印出须与编译期镜像逐字一致（%.15g 往返不符才 %.17g；无 .eEin 则 +".0"）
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
                                    // 自重复空串成一个空格（emitArrowSeg/fastStringSelfRepeat 定版语义）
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
                    case ExprKind::Index: {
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
                    case ExprKind::Call: {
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
                    default:
                        return std::nullopt;
                }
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
            if (!pendingLenErr) pendingLenErr.emplace(loc, msg);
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
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            noteLenErr(e.location, std::string(what) + "需要编译期已知长度: '" + nm +
                       "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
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

    }  // namespace exprcheck
}  // namespace rp::modules
