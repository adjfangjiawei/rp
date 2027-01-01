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
                // 长度各异但全部汇合路编译期已知（含静态虚重复/多已知）：记 multiKnown，读点逐调用点折叠，不判死；
                // 任一汇合路未知或运行期份数则判死（读点按不可判定报错）
                const auto exactKnown = [](const std::optional<KnownSeq>& k) {
                    return k && (k->multiKnown || seqLenOf(*k) >= 0);
                };
                if (exactKnown(f.v) && exactKnown(cand)) {
                    const long long l1 = f.v->multiKnown ? f.v->hi + 1 : seqLenOf(*f.v);
                    const long long l2 = cand->multiKnown ? cand->hi + 1 : seqLenOf(*cand);
                    KnownSeq w;
                    w.lo = 0;
                    w.hi = std::max(l1, l2) - 1;
                    w.multiKnown = true;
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
            if (pfPtrCache.size() != filePaths_.size()) pfPtrCache.assign(filePaths_.size(), nullptr);
            ParsedFile*& slot = pfPtrCache[(size_t)fid];
            if (!slot) slot = &resolvedFiles_.at(filePaths_[(size_t)fid]).parsed;
            return *slot;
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
            for (const std::string& k : src.deadTypeOf) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;  // L 键不入全局死集（插入环本就跳过，语义不变）
                if (!dst.typeOf.count(k) && dst.deadTypeOf.insert(k).second) changed = true;
            }
            // 已知序列仅当各汇合路一致时保留；dst 无此键时从 src 有效层（回退链自底向上，
            // dead 挡下层）插入——使真全局格的已知序列跨函数累积（各写一致才留存）。
            // ints/elemSeqs 同构（汇合一致才保留）。blocked 记录本轮已被对侧否定过的键，防再插入。
            std::unordered_set<std::string> blockedSeq, blockedInt, blockedElem;
            for (auto it = dst.seqs.begin(); it != dst.seqs.end();) {
                const std::string k = it->first;
                const std::optional<KnownSeq> eff = chainSeq(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                if (eff && eff->repBase >= 0 && it->second.repBase >= 0 && eff->repBase == it->second.repBase) {
                    // 假变长汇合：同基底、份数各异 → 运行期快照（流式保留，|V| 不可判定）
                    KnownSeq w;
                    w.lo = 0; w.hi = -1; w.repBase = eff->repBase; w.repRuntime = true; w.repFactor = -1;
                    w.repCountParam = eff->repCountParam == it->second.repCountParam ? eff->repCountParam : -1;
                    if (w != it->second) { it->second = w; changed = true; }
                    ++it;
                    continue;
                }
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
            for (const std::string& k : src.deadSeqs) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;
                if (!dst.seqs.count(k) && dst.deadSeqs.insert(k).second) changed = true;
            }
            for (auto it = dst.ints.begin(); it != dst.ints.end();) {
                const std::string k = it->first;
                const std::optional<long long> eff = chainInt(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                changed = true;
                blockedInt.insert(k);
                it = dst.ints.erase(it);
                if (dst.base) dst.deadInts.insert(k);
            }
            for (const std::string& k : src.deadInts) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;
                if (!dst.ints.count(k) && dst.deadInts.insert(k).second) changed = true;
            }
            for (auto it = dst.elemSeqs.begin(); it != dst.elemSeqs.end();) {
                const std::string k = it->first;
                const std::optional<std::vector<std::optional<KnownSeq>>> eff = chainElems(src, k);
                if (eff && *eff == it->second) { ++it; continue; }
                changed = true;
                blockedElem.insert(k);
                it = dst.elemSeqs.erase(it);
                if (dst.base) dst.deadElemSeqs.insert(k);
            }
            for (const std::string& k : src.deadElemSeqs) {
                if (skipLocals && !k.empty() && k[0] == 'L') continue;
                if (!dst.elemSeqs.count(k) && dst.deadElemSeqs.insert(k).second) changed = true;
            }
            const auto insertEff = [&](auto getMap, auto getDead, auto chainFn, auto& blocked, auto& dstMap, auto& dstDead) {
                std::map<std::string, typename std::decay_t<decltype(getMap(dst))>::mapped_type> effAll;
                std::unordered_set<std::string> deadAll;
                std::vector<const TypeEnv*> layers;
                for (const TypeEnv* e = &src; e; e = e->base) layers.push_back(e);
                for (auto lit = layers.rbegin(); lit != layers.rend(); ++lit) {
                    for (const std::string& k : getDead(**lit)) {
                        if (skipLocals && !k.empty() && k[0] == 'L') continue;
                        effAll.erase(k); deadAll.insert(k);
                    }
                    for (const auto& [k, v] : getMap(**lit)) {
                        if (skipLocals && !k.empty() && k[0] == 'L') continue;
                        if (!deadAll.count(k)) effAll[k] = v;
                    }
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

    }  // namespace exprcheck
}  // namespace rp::modules
