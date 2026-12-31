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

        // 表达式的已知序列（字面量/名字拷贝/bytes·str 转换/元组长度）；其余不可决定
        void ExprCheckCtx::checkVarStmt(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid) {
            TypeSet vset;
            switch (vs.valueKind) {
                case VarValueKind::ImplicitNone:
                case VarValueKind::NoneLit:
                    vset = setOf1("none");
                    break;
                case VarValueKind::TrueLit:
                case VarValueKind::FalseLit:
                    vset = setOf1("bool");
                    break;
                case VarValueKind::BasicLit: {
                    Expr tmp;
                    tmp.basicKind = vs.basicKind;
                    tmp.basicType = vs.basicType;
                    vset = literalTypeOf(tmp);
                    break;
                }
                case VarValueKind::Ref:
                    // 右值直指函数名：函数值赋值（槽位形态已由 FuncAddrAnalyzer 定案）
                    vset = vs.funcValueFile >= 0 ? setOf1("func") : envGet(env, keyOfVarValue(vs, fid));
                    break;
                case VarValueKind::Expr:
                    vset = vs.exprIndex >= 0 ? checkExpr(pf, vs.exprIndex, env, fid, true) : TypeSet{};
                    break;
            }
            if (vs.clearValue) vset = setOf1("none");
            // 第 8 篇通则补形态：把自拼接结果写回同一栈上单名变量（s=s+"x"）与 ↑/←←← 写回同罪，
            // 编译期报错。只读参加拼接（print s+"x"）或写回收别的变量（t=s+"x"）不拦——那是实现
            // 问题，前提是运行期不因此给栈上变量本身带来额外开销（08 篇"对栈上变量做拼接"）。
            if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && !vs.clearValue &&
                vs.lhsParts.size() == 1 &&
                (vs.binding == VarBinding::Local || vs.binding == VarBinding::Param ||
                 vs.binding == VarBinding::LoopLocal || vs.binding == VarBinding::InitLocal ||
                 vs.binding == VarBinding::BlockGlobal)) {
                bool varLen = false;
                for (const std::string& m : vset) {
                    const TKind tk = parseTypeName(m).kind;
                    if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                }
                const std::string tkey = keyOfVarLhs(vs, fid);
                if (!varLen && !tkey.empty()) {
                    if (const auto tv = chainTypeOf(env, tkey)) {
                        const TKind tk = parseTypeName(*tv).kind;
                        if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                    }
                }
                if (varLen && !tkey.empty()) {
                    bool hit = false;
                    std::vector<std::pair<int, bool>> work;
                    work.emplace_back(vs.exprIndex, false);
                    while (!work.empty() && !hit) {
                        const auto [idx, underAdd] = work.back();
                        work.pop_back();
                        if (idx < 0 || idx >= (int)pf.exprs.size()) continue;
                        const Expr& cur = pf.exprs[(size_t)idx];
                        if (underAdd && cur.kind == ExprKind::Name && keyOfExpr(cur, fid) == tkey) { hit = true; break; }
                        const bool childAdd = underAdd ||
                            (cur.kind == ExprKind::Binary && (BinOp)cur.op == BinOp::Add);
                        if (cur.a >= 0) work.emplace_back(cur.a, childAdd);
                        if (cur.b >= 0) work.emplace_back(cur.b, childAdd);
                        for (const int ai : cur.args) work.emplace_back(ai, childAdd);
                    }
                    if (hit && !heapKeysByFile[(size_t)fid].count(tkey))
                        throw Error(pf.exprs[(size_t)vs.exprIndex].location,
                                    "栈上变量不能进行变长操作: '" + vs.name + "'（第 8 篇）");
                }
            }
            if (vs.form == VarForm::ImportBind || vs.form == VarForm::ExternDecl) return;
            const std::string key = keyOfVarLhs(vs, fid);
            if (vs.weak && vs.form == VarForm::Assign) {
                // weak 只能引用已声明的堆变量；普通变量/未声明名都会在这里被拒（字面量已在解析层拒）。
                const std::string vk = vs.valueKind == VarValueKind::Ref ? keyOfVarValue(vs, fid) : std::string{};
                if (vk.empty() || !allHeapKeys.count(vk))
                    throw Error(vs.location, "weak 是弱引用，只能引用已有的堆变量");
            }
            // 取值事实（序列/整数/元素序列）统一计算：真全局一致保留、其余直写覆盖
            std::optional<KnownSeq> ks;
            std::optional<long long> iv;
            std::vector<std::optional<KnownSeq>> elems;
            bool hasElems = false;
            if (!vs.clearValue) {
                if (vs.valueKind == VarValueKind::BasicLit &&
                    (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes) &&
                    vs.textValue.size() <= (size_t)(1 << 20)) {
                    KnownSeq sq;
                    sq.lo = 0;
                    sq.hi = (long long)vs.textValue.size() - 1;
                    sq.hasBytes = true;
                    sq.bytes.assign(vs.textValue.begin(), vs.textValue.end());
                    ks = sq;
                } else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int) {
                    try { iv = std::stoll(vs.intText); } catch (...) { iv = std::nullopt; }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    if (!vk.empty()) {
                        ks = chainSeq(env, vk);
                        iv = chainInt(env, vk);
                        if (const auto ev = chainElems(env, vk)) { elems = *ev; hasElems = true; }
                    }
                } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    ks = knownSeqOfExpr(pf, vs.exprIndex, env, fid);
                    iv = knownIntOfExpr(pf, vs.exprIndex, env, fid);
                    elems = elemSeqsOfExpr(pf, vs.exprIndex, env, fid);
                    hasElems = true;
                }
            }
            vs.knownStrLen = ks ? (ks->hi - ks->lo + 1) : -1;
            if (vs.knownStrLen >= 0) {
                vs.strMaxLen = vs.knownStrLen;
            } else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                vs.strMaxLen = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, 0, &env);
            } else if (vs.valueKind == VarValueKind::Ref) {
                const std::string vk2 = keyOfVarValue(vs, fid);
                vs.strMaxLen = vk2.empty() ? -1 : maxKnownStrLenOfKey(pf, vk2, fid, 0);
                if (vs.strMaxLen < 0 && vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                    const int tf2 = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                    if (tf2 >= 0) {
                        const PerfDecision plan2 = paramPlan(fid, tf2, vs.valueSlot);
                        if (plan2.kind != ReprKind::Infeasible) vs.strMaxLen = plan2.maxLen;
                    }
                }
            } else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                vs.strMaxLen = (long long)vs.textValue.size();
            }
            if (!key.empty() && vs.binding == VarBinding::TrueGlobal) {
                setUnionInto(env[key], vset);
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
            }
            if (!key.empty() && vs.binding != VarBinding::TrueGlobal) {
                env[key] = vset;
                // typeOf 出处维护：被赋值的变量若是某 type() 存放的来源，旧出处失效；
                // 本次值是 type(谁)（或另一个 type() 存放变量的拷贝）时才记新出处
                typeOfEraseValue(env, key);
                typeOfErase(env, key);
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) {
                    const Expr& ve = pf.exprs[(size_t)vs.exprIndex];
                    if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "type" &&
                        ve.args.size() == 1) {
                        const std::string sk = keyOfExpr(pf.exprs[(size_t)ve.args[0]], fid);
                        if (!sk.empty() && sk != key) typeOfSet(env, key, sk);
                    } else if (ve.kind == ExprKind::Name) {
                        const auto tv = chainTypeOf(env, keyOfExpr(ve, fid));
                        if (tv) typeOfSet(env, key, *tv);
                    }
                } else if (vs.valueKind == VarValueKind::Ref) {
                    const auto tv = chainTypeOf(env, keyOfVarValue(vs, fid));
                    if (tv) typeOfSet(env, key, *tv);
                }
                if (ks) env.seqs[key] = *ks; else seqErase(env, key);
                if (iv) env.ints[key] = *iv; else intErase(env, key);
                if (hasElems) env.elemSeqs[key] = elems; else elemErase(env, key);
            }
            // 字面量绑定格定宽：编译期已知长度超过格宽即报错（写入会越过池格边界，第 8 篇）
            if (!key.empty() && ks && vs.binding == VarBinding::LiteralGlobal &&
                vset.size() == 1 && (vset[0] == "string" || vset[0] == "bytes")) {
                long long width = -1;
                for (const VarStmt& w : pf.variables)
                    if (w.addrAliased && w.binding == VarBinding::LiteralGlobal &&
                        w.cellName == vs.cellName && w.cellFile == vs.cellFile &&
                        w.addrTargetExpr >= 0 && w.addrTargetExpr < (int)pf.exprs.size()) {
                        const Expr& te2 = pf.exprs[(size_t)w.addrTargetExpr];
                        if (te2.kind == ExprKind::Literal) width = (long long)te2.textValue.size();
                    }
                if (width >= 0 && seqLenOf(*ks) > width)
                    noteLenErr(vs.location,
                               "赋值长度超过字面量格宽度，无法存入变量 '" + vs.name + "'（第 8 篇）");
            }
            // 存入原生字符串格（单 string 型、非堆变量、非专有全局）须编译期已知最大长度
            // （第 8 篇）：唯一长度未知但最大长度可知时按最大宽定格——参数借入值（计划
            // 最大长度）、重复计数有已知上界（random(2) 型）均属此类，不再误拒。
            if (!key.empty() && !ks && !vs.clearValue && !vs.heap && !vs.addrBind &&
                vs.binding != VarBinding::PrivateGlobal &&
                !heapKeysByFile[(size_t)fid].count(key) &&
                vset.size() == 1 && vset[0] == "string" &&
                (vs.valueKind == VarValueKind::Expr || vs.valueKind == VarValueKind::Ref ||
                 vs.valueKind == VarValueKind::BasicLit)) {
                bool lenKnown = false;
                if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0)
                    lenKnown = maxKnownStrLenOfExpr(pf, vs.exprIndex, fid, 0, &env) >= 0;
                else if (vs.valueKind == VarValueKind::Ref) {
                    const std::string vk = keyOfVarValue(vs, fid);
                    lenKnown = !vk.empty() && maxKnownStrLenOfKey(pf, vk, fid, 0) >= 0;
                    if (!lenKnown && vs.valueBinding == VarBinding::Param && vs.valueSlot >= 0) {
                        // u=t 形态：右值参数在变量记录上直带绑定（无 Name 表达式可搜）。
                        const int tf = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                        if (tf >= 0) {
                            const PerfDecision plan = paramPlan(fid, tf, vs.valueSlot);
                            if (plan.kind != ReprKind::Infeasible && plan.maxLen >= 0) lenKnown = true;
                        }
                    }
                    if (!lenKnown && !vk.empty()) {
                        for (const Expr& xe : pf.exprs) {
                            if (xe.bindKind != VarBinding::Param || xe.bindParam < 0) continue;
                            if (keyOfExpr(xe, fid) != vk) continue;
                            const int tf = xe.bindOwnerFunc >= 0 ? xe.bindOwnerFunc : xe.encFunc;
                            if (tf < 0) continue;
                            const PerfDecision plan = paramPlan(fid, tf, xe.bindParam);
                            if (plan.kind != ReprKind::Infeasible && plan.maxLen >= 0) lenKnown = true;
                            break;
                        }
                    }
                }
                if (!lenKnown)
                    noteLenErr(vs.location,
                               "字符串长度编译期未知，不能存入变量 '" + vs.name + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
            }
        }

        Guard ExprCheckCtx::extractGuard(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) {
            Guard g;
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return g;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind != ExprKind::Compare || e.args.size() != 2 || e.ops.size() != 1) return g;
            const CmpOp op = (CmpOp)e.ops[0];
            if (op != CmpOp::Eq && op != CmpOp::Ne) return g;
            // 一侧须能静态确定是 type(谁)：直接的 type() 调用，或存了 type(谁) 的变量（守卫隔一层）
            const auto sideKeyOf = [&](int idx) -> std::string {
                if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
                const Expr& c = pf.exprs[(size_t)idx];
                if (c.kind == ExprKind::Call && c.parts.size() == 1 && c.parts[0] == "type" && c.args.size() == 1)
                    return keyOfExpr(pf.exprs[(size_t)c.args[0]], fid);
                if (c.kind == ExprKind::Name) {
                    const std::string k = keyOfExpr(c, fid);
                    const auto tv = k.empty() ? std::nullopt : chainTypeOf(env, k);
                    if (tv) return *tv;
                }
                return {};
            };
            const auto trySide = [&](int callIdx, int litIdx) -> bool {
                const std::string k = sideKeyOf(callIdx);
                if (k.empty()) return false;
                const Expr& l = pf.exprs[(size_t)litIdx];
                if (l.kind != ExprKind::Literal || l.basicKind != BasicKind::String) return false;
                g.present = true;
                g.envKey = k;
                g.typeName = l.textValue;
                g.eq = op == CmpOp::Eq;
                return true;
            };
            const bool guardHit = trySide(e.args[0], e.args[1]) || trySide(e.args[1], e.args[0]);
            (void)guardHit;
            return g;
        }

        void ExprCheckCtx::applyGuard(ParsedFile& pf, TypeEnv& env, int fid, const Guard& g, bool positive) {
            (void)pf; (void)fid;
            if (!g.present || g.envKey.empty()) return;
            const std::string& key = g.envKey;
            const bool keepOnly = g.eq == positive;   // 正向取等号支：只剩该类型；负向（!= 的 then / == 的 else）：排除该类型
            TypeSet& cur = env[key];
            if (keepOnly) {
                if (!cur.empty() && !setContains(cur, g.typeName)) cur = {};
                else cur = setOf1(g.typeName);
            } else {
                cur.erase(std::remove(cur.begin(), cur.end(), g.typeName), cur.end());
            }
        }

        int ExprCheckCtx::decidableBool(ParsedFile& pf, int condIdx) {
            // -1 不定 / 0 假 / 1 真（字面量布尔条件，分支不汇合）
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
            return -1;
        }

        // 环境感知的可决定判定（第 8 篇 \0 条：先分支消解再判长度）：字面量布尔、已知整数单比较、
        // 已知内容单比较（Eq/Ne 且长度不同或字节皆已知）、取反、布尔 And/Or（双侧皆可决定时）；
        // 其余（random/输入/调用结果等运行期值）一律不定，返回 -1
        int ExprCheckCtx::decidableBoolEnv(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) {
            const int lit = decidableBool(pf, condIdx);
            if (lit >= 0) return lit;
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Unary && (UnOp)e.op == UnOp::Not && e.a >= 0) {
                const int v = decidableBoolEnv(pf, e.a, env, fid);
                return v < 0 ? -1 : (v ? 0 : 1);
            }
            if (e.kind == ExprKind::Binary && ((BinOp)e.op == BinOp::And || (BinOp)e.op == BinOp::Or) &&
                e.a >= 0 && e.b >= 0) {
                const int a = decidableBoolEnv(pf, e.a, env, fid);
                const int b = decidableBoolEnv(pf, e.b, env, fid);
                if (a < 0 || b < 0) return -1;
                return ((BinOp)e.op == BinOp::And ? (a && b) : (a || b)) ? 1 : 0;
            }
            if (e.kind != ExprKind::Compare || e.args.size() != 2 || e.ops.size() != 1 ||
                e.args[0] < 0 || e.args[1] < 0)
                return -1;
            const CmpOp op = (CmpOp)e.ops[0];
            const auto evalCmp = [&](auto lhs, auto rhs) -> int {
                bool r = false;
                switch (op) {
                    case CmpOp::Eq: r = lhs == rhs; break;
                    case CmpOp::Ne: r = lhs != rhs; break;
                    case CmpOp::Lt: r = lhs < rhs; break;
                    case CmpOp::Gt: r = lhs > rhs; break;
                    case CmpOp::Le: r = lhs <= rhs; break;
                    case CmpOp::Ge: r = lhs >= rhs; break;
                }
                return r ? 1 : 0;
            };
            const std::optional<long long> ia = knownIntOfExpr(pf, e.args[0], env, fid);
            const std::optional<long long> ib = knownIntOfExpr(pf, e.args[1], env, fid);
            if (ia && ib) return evalCmp(*ia, *ib);
            const std::optional<KnownSeq> sa = knownSeqOfExpr(pf, e.args[0], env, fid);
            const std::optional<KnownSeq> sb = knownSeqOfExpr(pf, e.args[1], env, fid);
            if (!sa || !sb) return -1;
            const long long la = sa->hi - sa->lo + 1;
            const long long lb = sb->hi - sb->lo + 1;
            if (op != CmpOp::Eq && op != CmpOp::Ne) return -1;
            if (la != lb) return (op == CmpOp::Eq) ? 0 : 1;
            if (!sa->hasBytes || !sb->hasBytes ||
                (long long)sa->bytes.size() != la || (long long)sb->bytes.size() != lb)
                return -1;
            const bool eq = sa->bytes == sb->bytes;
            return ((op == CmpOp::Eq) == eq) ? 1 : 0;
        }

        // 可决定分支的覆盖合并（第 8 篇：分支消解后只走一支）：把 src 覆盖层中触及 dst 之上各层的键
        // 以 src 有效值直接写入 dst 本层（序列/整数/元素/类型/出处），与 join 语义（不一致擦除）不同；
        // 未触及的键不动。src 链须经过 dst（checkIfStmt 的 thenEnv/else 层）。
        void ExprCheckCtx::overwriteEnvFrom(TypeEnv& dst, const TypeEnv& src) {
            std::vector<const TypeEnv*> layers;
            bool reached = false;
            for (const TypeEnv* e = &src; e; e = e->base) {
                if (e == &dst) { reached = true; break; }
                layers.push_back(e);
            }
            if (!reached) return;
            std::unordered_set<std::string> keys;
            for (const TypeEnv* l : layers) {
                for (const auto& kv : l->types) keys.insert(kv.first);
                for (const auto& kv : l->seqs) keys.insert(kv.first);
                for (const auto& kv : l->ints) keys.insert(kv.first);
                for (const auto& kv : l->elemSeqs) keys.insert(kv.first);
                for (const auto& kv : l->typeOf) keys.insert(kv.first);
                for (const std::string& k : l->deadSeqs) keys.insert(k);
                for (const std::string& k : l->deadInts) keys.insert(k);
                for (const std::string& k : l->deadElemSeqs) keys.insert(k);
                for (const std::string& k : l->deadTypeOf) keys.insert(k);
            }
            for (const std::string& k : keys) {
                if (const auto eff = chainSeq(src, k)) {
                    dst.seqs[k] = *eff;
                    dst.deadSeqs.erase(k);
                } else {
                    dst.seqs.erase(k);
                    if (dst.base) dst.deadSeqs.insert(k);
                }
                if (const auto eff = chainInt(src, k)) {
                    dst.ints[k] = *eff;
                    dst.deadInts.erase(k);
                } else {
                    dst.ints.erase(k);
                    if (dst.base) dst.deadInts.insert(k);
                }
                if (const auto eff = chainElems(src, k)) {
                    dst.elemSeqs[k] = *eff;
                    dst.deadElemSeqs.erase(k);
                } else {
                    dst.elemSeqs.erase(k);
                    if (dst.base) dst.deadElemSeqs.insert(k);
                }
                const TypeSet effT = envGet(src, k);
                if (!effT.empty()) dst.types[k] = effT;
                if (const auto eff = chainTypeOf(src, k)) typeOfSet(dst, k, *eff);
                else typeOfErase(dst, k);
            }
        }

        void ExprCheckCtx::checkStmtOne(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
                if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
                Stmt& s = pf.stmts[(size_t)sidx];
                switch (s.kind) {
                    case StmtKind::ExprStmt: {
                        if (s.expr < 0) break;
                        Expr& root = pf.exprs[(size_t)s.expr];
                        if (root.kind == ExprKind::Name && root.callSite >= 0) {
                            const CallSite& cs = pf.calls[(size_t)root.callSite];
                            const bool localVar = root.bindKind == VarBinding::Param || root.bindKind == VarBinding::Local ||
                                                  root.bindKind == VarBinding::LoopLocal || root.bindKind == VarBinding::InitLocal ||
                                                  root.bindKind == VarBinding::PrivateGlobal;
                            if (!localVar && cs.targetFunc >= 0) {
                                root.typeSet = setOf1("none");
                                break;
                            }
                        }
                        (void)checkExpr(pf, s.expr, env, ctx.fid, false);
                        break;
                    }
                    case StmtKind::PrintStmt: {
                        const bool savedInPrint = inPrint;
                        inPrint = true;
                        try {
                            (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        } catch (...) {
                            inPrint = savedInPrint;
                            throw;
                        }
                        inPrint = savedInPrint;
                        if (s.expr >= 0) requireNameStrLen(pf, s.expr, env, ctx.fid, "打印");
                        break;
                    }
                    case StmtKind::BindStmt:
                        (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        throw Error(s.location, "bind 语句尚未实现");
                    case StmtKind::DestructureStmt: {
                        (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        std::vector<TypeSet> elems;
                        if (s.expr >= 0 && s.expr < (int)pf.exprs.size() &&
                            pf.exprs[(size_t)s.expr].kind == ExprKind::Call) {
                            elems = callOutputSets(pf, pf.exprs[(size_t)s.expr]);
                            if (!elems.empty() && elems.size() != s.destructureNames.size())
                                throw Error(s.location, "解构目标个数与输出个数不一致");
                        } else {
                            elems = valueElemSets(pf, s.expr);
                        }
                        for (size_t i = 0; i < s.destructureNames.size(); ++i)
                            checkTarget(pf, s.destructureNames[i], env, ctx.fid,
                                        i < elems.size() ? elems[i] : TypeSet{}, s.expr, (int)i);
                        break;
                    }
                    case StmtKind::ReturnStmt: {
                        // 输出格事实汇合（与函数体尾同口径）：全部返回点一致才保留
                        if (ctx.funcIdx >= 0 && ctx.funcIdx < (int)retSeqs[(size_t)ctx.fid].size()) {
                            const FunctionDecl& rfn = pf.functions[(size_t)ctx.funcIdx];
                            size_t oi = 0;
                            for (size_t pi = 0; pi < rfn.params.size(); ++pi) {
                                if (!rfn.params[pi].output) continue;
                                const std::string key = "L" + std::to_string(ctx.fid) + ":" +
                                    std::to_string(ctx.funcIdx) + ":" + std::to_string(pi);
                                joinSeqFact(retSeqs[(size_t)ctx.fid][(size_t)ctx.funcIdx], chainSeq(env, key));
                                if (oi < retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx].size())
                                    joinSeqFact(retElems[(size_t)ctx.fid][(size_t)ctx.funcIdx][oi], chainSeq(env, key));
                                ++oi;
                            }
                        }
                        break;   // 单独 ↑ 返回：无表达式可查，输出格已由赋值语句写好
                    }
                    case StmtKind::DeleteStmt:
                        break;   // delete 名：释放与警告在收尾扫描中处理
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt:
                        if (s.varIndex >= 0) checkVarStmt(pf, pf.variables[(size_t)s.varIndex], env, ctx.fid);
                        break;
                    case StmtKind::IfStmt:
                        checkIfStmt(pf, sidx, env, ctx);
                        break;

                    case StmtKind::WhileStmt:
                        checkWhileStmt(pf, sidx, env, ctx);
                        break;

                    case StmtKind::SwitchStmt:
                        checkSwitchStmt(pf, sidx, env, ctx);
                        break;
                }
        }

        void ExprCheckCtx::checkIfStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            // 死分支表达式盖章：decidable 未走的一侧不被检查（typeSet 空），盖 dead 标记供
            // CodegenKinds 累积时跳过空 typeSet 的判坏（否则死分支里的读写会把活格误判 Dyn）。
            const auto stampDeadRange = [&](int b, int e2) {
                std::vector<int> stack;
                const auto pushE = [&](int ei) { if (ei >= 0 && ei < (int)pf.exprs.size()) stack.push_back(ei); };
                for (int i = b; i < e2 && i >= 0 && i < (int)pf.stmts.size(); ++i) {
                    const Stmt& stw = pf.stmts[(size_t)i];
                    pf.stmts[(size_t)i].dead = true;  // 语句级死标记：发射跳过整条语句
                    pushE(stw.cond); pushE(stw.expr); pushE(stw.rangeVarExpr);
                    for (int ri : stw.rangeEnds) pushE(ri);
                    for (int dn : stw.destructureNames) pushE(dn);
                    for (const SwitchCase& cs3 : stw.cases) for (int ei : cs3.exprs) pushE(ei);
                    if (stw.varIndex >= 0 && stw.varIndex < (int)pf.variables.size()) {
                        const VarStmt& vs2 = pf.variables[(size_t)stw.varIndex];
                        pushE(vs2.exprIndex); pushE(vs2.addrTargetExpr);
                    }
                }
                while (!stack.empty()) {
                    const int ei = stack.back(); stack.pop_back();
                    Expr& ex = pf.exprs[(size_t)ei];
                    if (ex.dead) continue;
                    ex.dead = true;
                    pushE(ex.a); pushE(ex.b);
                    for (int ai : ex.args) pushE(ai);
                }
            };
            // 覆盖层链：chain/s2/分支 env 皆子层（读回退、写只进本层），各支检查完即时合并进 merged；
            // else-if 切换时把累积 env 摊平进 chain（原整表拷贝+ends 全量合并在多分支×多局部时为平方）
            TypeEnv merged;
            bool branchResolved = false;   // 可决定分支已覆盖语义直落 env，末尾不再 join 汇合
            merged.base = &env;   // 子层累积各支改动，末尾一次折回 env（原每分支整表拷贝在多局部时为平方）
            TypeEnv chain;
            chain.base = &env;
            int cur = sidx;
            for (;;) {
                Stmt& cs = pf.stmts[(size_t)cur];
                TypeEnv s2;
                s2.base = &chain;
                if (cs.initBegin >= 0) checkStmtList(pf, cs.initBegin, cs.initEnd, s2, ctx);
                const TypeSet condSet = checkExpr(pf, cs.cond, s2, ctx.fid, true);
                if (cs.cond >= 0) requireNameStrLen(pf, cs.cond, s2, ctx.fid, "判断");
                requireBool(pf, cs.cond, condSet, cs.cond >= 0 && cs.cond < (int)pf.exprs.size()
                                         ? pf.exprs[(size_t)cs.cond].location : cs.location);
                const int dec = decidableBoolEnv(pf, cs.cond, s2, ctx.fid);
                const Guard g = extractGuard(pf, cs.cond, env, ctx.fid);
                TypeEnv thenEnv;
                thenEnv.base = &s2;
                applyGuard(pf, thenEnv, ctx.fid, g, true);
                TypeEnv elseBase;
                elseBase.base = &s2;   // 累积链：前链 init 已在 s2 里
                applyGuard(pf, elseBase, ctx.fid, g, false);
                const bool isElseIf = cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                                      cs.elseBegin < (int)pf.stmts.size() &&
                                      pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt;
                if (dec == 1) {
                    if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                    // 分支消解（第 8 篇 \0 条）：条件编译期可决定时只走一支，以覆盖语义落 env，跳过末尾汇合
                    if (cs.elseBegin >= 0) stampDeadRange(cs.elseBegin, stmtSpanEnd(pf.stmts, cur));  // 未走的 else 链（else-if 余部一并）盖章
                    overwriteEnvFrom(env, thenEnv);
                    branchResolved = true;
                    break;   // 后续分支走不到，不汇合
                }
                if (dec == 0) {
                    if (cs.thenBegin >= 0) stampDeadRange(cs.thenBegin, cs.thenEnd);  // 未走的 then 分支盖章（else-if 时同样不走）
                    if (isElseIf) { flattenTypeEnvInto(chain, s2, &env); cur = cs.elseBegin; continue; }
                    if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, s2, ctx);
                    overwriteEnvFrom(env, s2);
                    branchResolved = true;
                    break;
                }
                if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                mergeEnvInto(merged, thenEnv);
                if (isElseIf) { flattenTypeEnvInto(chain, elseBase, &env); cur = cs.elseBegin; continue; }
                if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, elseBase, ctx);
                mergeEnvInto(merged, elseBase);
                break;
            }
            if (!branchResolved) mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkWhileStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            TypeEnv s2;   // 覆盖层子 env：init/条件写只进本层，体 env 皆其子层（原整表拷贝在多循环×多局部时为平方）
            s2.base = &env;
            if (s.initBegin >= 0) checkStmtList(pf, s.initBegin, s.initEnd, s2, ctx);
            if (stmtIsOnce(s)) {
                // while{} 只跑一遍：初始化后体内顺序检查一遍并汇合（无条件、无回边）
                TypeEnv bodyEnv;
                bodyEnv.base = &s2;
                if (s.thenBegin >= 0) checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, ctx);
                TypeEnv merged;
                merged.base = &env;
                mergeEnvInto(merged, s2);
                mergeEnvInto(merged, bodyEnv);
                mergeEnvInto(env, merged);
                return;
            }
            if (!s.rangeVar.empty()) {
                TypeSet endsUnion;
                for (const int ei : s.rangeEnds)
                    setUnionInto(endsUnion, checkExpr(pf, ei, s2, ctx.fid, true));
                if (s.rangeVarExpr >= 0) {
                    const std::string key = keyOfExpr(pf.exprs[(size_t)s.rangeVarExpr], ctx.fid);
                    if (!key.empty()) { s2[key] = endsUnion; intErase(s2, key); elemErase(s2, key); }
                }
            } else {
                requireBool(pf, s.cond, checkExpr(pf, s.cond, s2, ctx.fid, true),
                            s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                ? pf.exprs[(size_t)s.cond].location : s.location);
                if (s.cond >= 0) requireNameStrLen(pf, s.cond, s2, ctx.fid, "判断");
            }
            TypeEnv cur;
            cur.base = &s2;
            // 回边确定性：循环体内被赋值的键在回边处编译期不可确定（迭代次数由运行期决定），
            // 精确整数值先行失效（死标记挡 s2 回退链）；体内先赋值后使用仍可由该赋值重新建立精确值。
            {
                int blo = 0x7fffffff, bhi = -1;
                for (int si = s.thenBegin; si >= 0 && si < s.thenEnd && si < (int)pf.stmts.size(); ++si) {
                    const int ln = pf.stmts[(size_t)si].location.line;
                    if (ln < blo) blo = ln;
                    if (ln > bhi) bhi = ln;
                }
                if (bhi >= blo) {
                    std::set<std::string> assigned;
                    for (const VarStmt& vs : pf.variables) {
                        if (vs.enclosingFunc != ctx.funcIdx) continue;
                        if (vs.location.line < blo || vs.location.line > bhi) continue;
                        const std::string k = keyOfVarLhs(vs, ctx.fid);
                        if (!k.empty()) assigned.insert(k);
                    }
                    for (const Expr& e : pf.exprs) {
                        if (e.encFunc != ctx.funcIdx || e.kind != ExprKind::ArrowSeg || e.a < 0 ||
                            e.a >= (int)pf.exprs.size()) continue;
                        if (e.location.line < blo || e.location.line > bhi) continue;
                        const Expr& ae = pf.exprs[(size_t)e.a];
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                            const std::string k = keyOfExpr(ae, ctx.fid);
                            if (!k.empty()) assigned.insert(k);
                        }
                    }
                    for (const std::string& k : assigned) intErase(cur, k);
                }
            }
            // 回边重查两遍仅限最外三层 while（wdepth<=2）：更深层一遍，使嵌套总成本 O(2^3·深度)=线性，
            // 而非「第一遍 recheck=0 全深度下钻」的平方；单层/浅层嵌套的两遍类型汇合语义不变
            const int loopPasses = (ctx.recheck == 0 && ctx.wdepth <= 2) ? 2 : 1;
            for (int iter = 0; iter < loopPasses; ++iter) {
                TypeEnv bodyEnv;
                bodyEnv.base = &cur;
                if (s.thenBegin >= 0) {
                    WalkCtx bodyCtx = ctx;
                    ++bodyCtx.wdepth;
                    if (iter == 0) {
                        checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                    } else {
                        ++bodyCtx.recheck;
                        checkStmtList(pf, s.thenBegin, s.thenEnd, bodyEnv, bodyCtx);
                    }
                }
                const bool mergedChanged = mergeEnvInto(cur, bodyEnv);
                if (s.rangeVar.empty() && iter == 0)
                    requireBool(pf, s.cond, checkExpr(pf, s.cond, cur, ctx.fid, true),
                                s.cond >= 0 && s.cond < (int)pf.exprs.size()
                                    ? pf.exprs[(size_t)s.cond].location : s.location);
                if (!mergedChanged) break;  // 合并未改变 env：第二遍输入与第一遍相同、内层已按两遍查过，重复检查必同结果（嵌套 while 由平方降线性）
            }
            TypeEnv merged;
            merged.base = &env;
            mergeEnvInto(merged, s2);
            mergeEnvInto(merged, cur);
            mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkSwitchStmt(ParsedFile& pf, int sidx, TypeEnv& env, const WalkCtx& ctx) {
            Stmt& s = pf.stmts[(size_t)sidx];
            const TypeSet opSet = checkExpr(pf, s.expr, env, ctx.fid, true);
            if (s.expr >= 0) requireNameStrLen(pf, s.expr, env, ctx.fid, "分支");
            TypeEnv merged;   // 各 case 以覆盖层子 env 独立检查、只合并子层改动键（原整表拷贝+全量合并在多 case×多局部时为平方）
            merged.base = &env;
            for (auto& cs2 : s.cases) {
                TypeEnv caseEnv;
                caseEnv.base = &env;
                for (const int ei : cs2.exprs) {
                    const TypeSet csSet = checkExpr(pf, ei, caseEnv, ctx.fid, true);
                    // 单个候选且为布尔表达式时看真假（第 6 篇），不做相等成员对校验
                    const bool truthy = cs2.exprs.size() == 1 && !csSet.empty() &&
                        std::all_of(csSet.begin(), csSet.end(), [](const std::string& m) { return m == "bool"; });
                    if (!truthy) {
                        const Expr* oe = s.expr >= 0 && s.expr < (int)pf.exprs.size() ? &pf.exprs[(size_t)s.expr] : nullptr;
                        (void)checkPairs(BinOpX::Eq, opSet, csSet, oe, &pf.exprs[(size_t)ei],
                                         pf.exprs[(size_t)ei].location);
                    }
                }
                if (cs2.begin >= 0) checkStmtList(pf, cs2.begin, cs2.end, caseEnv, ctx);
                mergeEnvInto(merged, caseEnv);
            }
            mergeEnvInto(env, merged);
        }

        void ExprCheckCtx::checkStmtList(ParsedFile& pf, int b, int e2, TypeEnv& env, const WalkCtx& ctx) {
            // 直接子节点迭代：嵌套语句由父语句处理负责走其子树，扁平逐个访问随深度指数重复
            for (int i = b; i < e2;) {
                checkStmtOne(pf, i, env, ctx);
                const int nx = stmtSpanEnd(pf.stmts, i);
                i = nx > i ? nx : i + 1;
            }
        }

    }  // namespace exprcheck
}  // namespace rp::modules
