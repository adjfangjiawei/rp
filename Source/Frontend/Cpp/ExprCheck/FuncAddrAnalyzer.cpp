#include "FuncAddrAnalyzer.h"

// 函数值槽位分析器实现：收集槽位可能目标集（直接传名 + 槽位转发的固定点），
// 按「恰一个目标常量化 / 多个目标存储地址 / 无目标或混杂报错」三路决策并回填。
// 收集只认存活实例化（模板口径）：顶层调用与导出为根的存活函数集由 ExprCheckCtx 给出；
// 经槽位调用的边在第一轮预收集后写入 CallSite 供存活集 BFS 使用，再按存活集重收集定案。

namespace rp::modules::exprcheck {

    FuncAddrAnalyzer::SlotInfo& FuncAddrAnalyzer::ensureSlotAt(CollectOut& out, const std::string& key, bool isParam,
                                                               int paramFile, int paramFunc, int paramIdx,
                                                               const std::string& name) {
        SlotInfo& s = out.slots[key];
        if (s.key.empty()) {
            s.key = key;
            s.isParam = isParam;
            s.paramFile = paramFile;
            s.paramFunc = paramFunc;
            s.paramIdx = paramIdx;
            s.name = name;
        }
        return s;
    }

    const FuncAddrAnalyzer::SlotInfo* FuncAddrAnalyzer::slotOf(const CollectOut& out, const std::string& key) const {
        const auto it = out.slots.find(key);
        return it == out.slots.end() ? nullptr : &it->second;
    }

    void FuncAddrAnalyzer::classifyNameSource(ParsedFile& pf, int fid, const Expr& e, SlotInfo& dst, CollectOut& out) {
        (void)pf;
        if (e.kind == ExprKind::Name && e.parts.size() == 1 && e.funcRefFile >= 0) {
            dst.cands.insert({e.funcRefFile, e.funcRefFunc});
            return;
        }
        if (e.kind == ExprKind::Name && e.parts.size() == 1 && !e.bindFuncOnly && !e.bindModule &&
            e.bindKind != VarBinding::Unresolved) {
            const std::string sk = ctx_.keyOfExpr(e, fid);
            if (sk.empty()) { dst.hasNonFunc = true; return; }
            if (sk == dst.key) return;  // 自转发不产生信息
            const bool isParam = e.bindKind == VarBinding::Param;
            ensureSlotAt(out, sk, isParam, fid,
                       isParam ? (e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc) : -1,
                       isParam ? e.bindParam : -1,
                       e.parts.empty() ? std::string{} : e.parts[0]);
            out.edges[dst.key].insert(sk);
            return;
        }
        dst.hasNonFunc = true;
    }

    void FuncAddrAnalyzer::propagate(CollectOut& out) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& [dstKey, srcs] : out.edges) {
                SlotInfo& dst = out.slots[dstKey];
                for (const std::string& sk : srcs) {
                    const auto it = out.slots.find(sk);
                    if (it == out.slots.end()) continue;
                    for (const auto& c : it->second.cands)
                        if (dst.cands.insert(c).second) changed = true;
                    // 来源槽可能混有非函数值（可能分析）：转发的目标同样可能收到非函数值。
                    if (it->second.hasNonFunc && !dst.hasNonFunc) {
                        dst.hasNonFunc = true;
                        changed = true;
                    }
                }
            }
        }
    }

    bool FuncAddrAnalyzer::isViaCallHead(const Expr& e) {
        if (e.kind != ExprKind::Call || e.callSite < 0 || e.foldedBasic || e.parts.size() != 1) return false;
        const std::string& last = e.parts[0];
        if (isExprBuiltinName(last)) return false;
        std::string canon;
        if (isConversionCallName(last, canon)) return false;
        return true;
    }

    FuncAddrAnalyzer::HeadSlot FuncAddrAnalyzer::resolveHead(int fid, const std::string& name, int encFunc,
                                                             const std::string& seg, int blockId) {
        ParsedFile& pf = ctx_.pfOf(fid);
        HeadSlot hs;
        hs.name = name;
        for (int anc = encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
            const FunctionDecl& fn = pf.functions[(size_t)anc];
            for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                if (fn.params[(size_t)pi].name == name) {
                    hs.found = true; hs.isParam = true;
                    hs.paramFile = fid; hs.paramFunc = anc; hs.paramIdx = pi;
                    return hs;
                }
            }
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& vs = pf.variables[(size_t)vi];
                if (vs.lhsParts.size() != 1 || vs.name != name || vs.enclosingFunc != anc) continue;
                if (vs.binding == VarBinding::Local || vs.binding == VarBinding::LoopLocal ||
                    vs.binding == VarBinding::InitLocal) {
                    hs.found = true; hs.varIdx = vi;
                    return hs;
                }
            }
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& vs = pf.variables[(size_t)vi];
                if (vs.lhsParts.size() != 1 || vs.name != name || vs.binding != VarBinding::PrivateGlobal) continue;
                if ((vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc) == anc) {
                    hs.found = true; hs.varIdx = vi;
                    return hs;
                }
            }
            anc = fn.parentFunc;
        }
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const VarStmt& vs = pf.variables[(size_t)vi];
            if (vs.lhsParts.size() == 1 && vs.name == name && vs.binding == VarBinding::TrueGlobal) {
                hs.found = true; hs.varIdx = vi;
                return hs;
            }
        }
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const VarStmt& vs = pf.variables[(size_t)vi];
            if (vs.lhsParts.size() == 1 && vs.name == name && vs.binding == VarBinding::BlockGlobal &&
                vs.enclosingFunc < 0 && vs.segment == seg && vs.blockId == blockId) {
                hs.found = true; hs.varIdx = vi;
                return hs;
            }
        }
        return hs;
    }

    std::string FuncAddrAnalyzer::slotKeyOfHead(HeadSlot& hs, int fid, const Expr& e) {
        (void)e;
        if (!hs.found) return {};
        if (hs.isParam) return paramKeyOf(fid, hs.paramFunc, hs.paramIdx);
        ParsedFile& pf = ctx_.pfOf(fid);
        if (hs.varIdx < 0 || hs.varIdx >= (int)pf.variables.size()) return {};
        return ctx_.keyOfVarLhs(pf.variables[(size_t)hs.varIdx], fid);
    }

    void FuncAddrAnalyzer::collect(bool filterLive, CollectOut& out) {
        const std::set<std::pair<int, int>>* livePtr = nullptr;
        std::set<std::pair<int, int>> liveOwned;
        if (filterLive) {
            liveOwned = ctx_.liveFunctions();
            livePtr = &liveOwned;
        }
        const auto slotLive = [&](int fid, int fi) {
            return !livePtr || fi < 0 || livePtr->count({fid, fi}) > 0;
        };
        // A) 变量赋值边：左值槽 <- 右值（直指函数 / 转发边 / 非函数）
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (VarStmt& vs : pf.variables) {
                if (vs.form == VarForm::ImportBind || vs.form == VarForm::ExternDecl ||
                    vs.form == VarForm::ExternAssign) continue;
                const std::string lk = ctx_.keyOfVarLhs(vs, fid);
                if (lk.empty()) continue;
                const bool isParam = vs.binding == VarBinding::Param;
                SlotInfo& slot = ensureSlotAt(out, lk, isParam, fid,
                                            isParam ? (vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc) : -1,
                                            isParam ? vs.slot : -1, vs.name);
                if (filterLive && ctx_.locInDeadFunc(vs.location)) continue;
                if (vs.heap) { slot.hasNonFunc = true; continue; }
                if (vs.funcValueFile >= 0) {
                    slot.cands.insert({vs.funcValueFile, vs.funcValueFunc});
                    if (slot.name.empty()) slot.name = vs.name;
                    continue;
                }
                switch (vs.valueKind) {
                    case VarValueKind::ImplicitNone:
                        break;
                    case VarValueKind::Ref: {
                        const std::string sk = ctx_.keyOfVarValue(vs, fid);
                        if (sk.empty()) { slot.hasNonFunc = true; break; }
                        if (sk == lk) break;
                        const bool srcParam = vs.valueBinding == VarBinding::Param;
                        ensureSlotAt(out, sk, srcParam, fid,
                                   srcParam ? (vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc) : -1,
                                   srcParam ? vs.valueSlot : -1,
                                   vs.valueParts.empty() ? std::string{} : vs.valueParts.back());
                        out.edges[lk].insert(sk);
                        break;
                    }
                    case VarValueKind::Expr:
                        if (vs.exprIndex >= 0 && vs.exprIndex < (int)pf.exprs.size())
                            classifyNameSource(pf, fid, pf.exprs[(size_t)vs.exprIndex], slot, out);
                        else if (!vs.clearValue)
                            slot.hasNonFunc = true;
                        break;
                    default:
                        slot.hasNonFunc = true;
                        break;
                }
                if (vs.clearValue) slot.hasNonFunc = true;
            }
        }
        // B) 参数缺省表达式
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                if (!slotLive(fid, fi)) continue;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                    const FuncParam& pm = fn.params[(size_t)pi];
                    if (!pm.hasDefault || pm.defaultExpr < 0 || pm.defaultExpr >= (int)pf.exprs.size()) continue;
                    SlotInfo& slot = ensureSlotAt(out, paramKeyOf(fid, fi, pi), true, fid, fi, pi, pm.name);
                    classifyNameSource(pf, fid, pf.exprs[(size_t)pm.defaultExpr], slot, out);
                }
            }
        }
        // C) 直达调用实参 -> 目标参数槽
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (const Expr& e : pf.exprs) {
                if (e.kind != ExprKind::Call || e.callSite < 0 || e.callSite >= (int)pf.calls.size() ||
                    e.foldedBasic || e.parts.empty()) continue;
                if (e.parts.size() == 1) {
                    if (isExprBuiltinName(e.parts[0])) continue;
                    std::string canon;
                    if (isConversionCallName(e.parts[0], canon)) continue;
                }
                const CallSite& cs = pf.calls[(size_t)e.callSite];
                if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                if (!slotLive(fid, e.encFunc)) continue;
                const FunctionDecl& tfn = ctx_.funcOf(cs.targetFile, cs.targetFunc);
                for (size_t j = 0; j < e.args.size(); ++j) {
                    const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                    if (pi < 0 || pi >= (int)tfn.params.size()) continue;
                    if (e.args[j] < 0 || e.args[j] >= (int)pf.exprs.size()) continue;
                    SlotInfo& slot = ensureSlotAt(out, paramKeyOf(cs.targetFile, cs.targetFunc, pi), true,
                                                cs.targetFile, cs.targetFunc, pi, tfn.params[(size_t)pi].name);
                    classifyNameSource(pf, fid, pf.exprs[(size_t)e.args[j]], slot, out);
                }
            }
        }
        propagate(out);
        // D) 经槽位调用的实参计入各候选目标的参数槽（不动点迭代：候选在轮次间增长）
        for (int round = 0; round < 64; ++round) {
            if (!viaContributions(out, filterLive)) break;
            propagate(out);
        }
    }

    bool FuncAddrAnalyzer::viaContributions(CollectOut& out, bool filterLive) {
        const std::set<std::pair<int, int>>* livePtr = nullptr;
        std::set<std::pair<int, int>> liveOwned;
        if (filterLive) {
            liveOwned = ctx_.liveFunctions();
            livePtr = &liveOwned;
        }
        size_t before = 0;
        for (const auto& [k, s] : out.slots) before += s.cands.size() * 2 + (s.hasNonFunc ? 1 : 0);
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (const Expr& e : pf.exprs) {
                if (!isViaCallHead(e)) continue;
                const CallSite& cs = pf.calls[(size_t)e.callSite];
                if (cs.targetFunc >= 0) continue;  // 直达调用（pass C 已计）
                if (livePtr && e.encFunc >= 0 && !livePtr->count({fid, e.encFunc})) continue;
                HeadSlot hs = resolveHead(fid, e.parts[0], e.encFunc, e.seg, e.blockId);
                if (!hs.found) continue;
                const std::string key = slotKeyOfHead(hs, fid, e);
                const SlotInfo* src = slotOf(out, key);
                if (!src || src->cands.empty()) continue;
                const std::set<std::pair<int, int>> cands = src->cands;
                for (const auto& cand : cands) {
                    const FunctionDecl& tfn = ctx_.funcOf(cand.first, cand.second);
                    std::vector<int> mp;
                    if (!matchSignature(tfn, e.argNames, (int)e.args.size(), mp)) continue;
                    for (size_t j = 0; j < e.args.size(); ++j) {
                        const int pi = j < mp.size() ? mp[j] : -1;
                        if (pi < 0 || pi >= (int)tfn.params.size()) continue;
                        if (e.args[j] < 0 || e.args[j] >= (int)pf.exprs.size()) continue;
                        SlotInfo& slot = ensureSlotAt(out, paramKeyOf(cand.first, cand.second, pi), true,
                                                    cand.first, cand.second, pi, tfn.params[(size_t)pi].name);
                        classifyNameSource(pf, fid, pf.exprs[(size_t)e.args[j]], slot, out);
                    }
                }
            }
        }
        size_t after = 0;
        for (const auto& [k, s] : out.slots) after += s.cands.size() * 2 + (s.hasNonFunc ? 1 : 0);
        return after > before;
    }

    void FuncAddrAnalyzer::analyze() {
        analyzePreCollect();
        (void)ctx_.liveFunctions();  // 存活集在此构建（含预收集的经槽位边）

        // ---- 定案收集（只认存活实例化）与三路决策
        CollectOut out;
        collect(true, out);
        std::map<std::string, std::pair<int, int>> constOf;
        std::map<std::string, std::vector<std::pair<int, int>>> storedOf;
        for (const auto& [key, s] : out.slots) {
            if (!slotPure(&s)) continue;
            if (s.cands.size() == 1) constOf.emplace(key, *s.cands.begin());
            else storedOf.emplace(key, std::vector<std::pair<int, int>>(s.cands.begin(), s.cands.end()));
        }
        const auto& live = ctx_.liveFunctions();

        // ---- 回填参数槽决策
        for (const auto& [key, s] : out.slots) {
            if (!slotPure(&s) || !s.isParam) continue;
            FuncParam& pm = ctx_.pfOf(s.paramFile).functions[(size_t)s.paramFunc].params[(size_t)s.paramIdx];
            pm.paramFuncValue = true;
            const auto cit = constOf.find(key);
            if (cit != constOf.end()) {
                pm.paramFuncConstFile = cit->second.first;
                pm.paramFuncConstFunc = cit->second.second;
            } else {
                pm.paramFuncStored = true;
                pm.paramFuncCands = storedOf[key];
            }
        }
        // ---- 回填变量槽决策（按格记录全部回填）
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (VarStmt& vs : pf.variables) {
                const std::string lk = ctx_.keyOfVarLhs(vs, fid);
                if (lk.empty()) continue;
                const auto cit = constOf.find(lk);
                const auto sit = storedOf.find(lk);
                if (cit == constOf.end() && sit == storedOf.end()) continue;
                vs.funcSlotValue = true;
                if (cit != constOf.end()) {
                    vs.funcSlotConstFile = cit->second.first;
                    vs.funcSlotConstFunc = cit->second.second;
                } else {
                    vs.funcSlotStored = true;
                    vs.funcSlotCands = sit->second;
                }
            }
        }
        analyzeMarkFuncValues(out, constOf);
        analyzeSlotCalls(out, constOf, storedOf);
    }

    void FuncAddrAnalyzer::analyzePreCollect() {
        // ---- 预收集（不按存活过滤）：经槽位调用的候选边先写入 CallSite，
        // 使存活集构建（ExprCheckCtx::liveFunctions 的 BFS）能沿存储边到达目标函数。
        CollectOut pre;
        collect(false, pre);
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (Expr& e : pf.exprs) {
                if (!isViaCallHead(e)) continue;
                CallSite& cs = pf.calls[(size_t)e.callSite];
                if (cs.targetFunc >= 0) continue;
                HeadSlot hs = resolveHead(fid, e.parts[0], e.encFunc, e.seg, e.blockId);
                if (!hs.found) continue;
                const std::string key = slotKeyOfHead(hs, fid, e);
                const SlotInfo* s = slotOf(pre, key);
                if (!s || s->cands.empty()) continue;
                cs.viaFuncCands.assign(s->cands.begin(), s->cands.end());
            }
            for (CallSite& cs : pf.calls) {
                if (cs.exprIndex >= 0 || cs.targetFunc >= 0 || cs.parts.size() != 1) continue;
                HeadSlot hs = resolveHead(fid, cs.parts[0], cs.enclosingFunc, cs.segment, cs.blockId);
                if (!hs.found) continue;
                const std::string key = paramKeyOf(fid, hs.paramFunc, hs.paramIdx);
                const SlotInfo* s = slotOf(pre, hs.isParam ? key : ctx_.keyOfVarLhs(pf.variables[(size_t)hs.varIdx], fid));
                if (!s || s->cands.empty()) continue;
                cs.viaFuncCands.assign(s->cands.begin(), s->cands.end());
            }
        }
    }

    bool FuncAddrAnalyzer::tryMarkFuncValue(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf, ParsedFile& pf, int fid, Expr& ae) {
        if (ae.kind != ExprKind::Name || ae.parts.size() != 1) return false;
        if (ae.funcValue) return true;
        if (ae.funcRefFile >= 0) { ae.funcValue = true; return true; }
        if (ae.bindKind == VarBinding::Unresolved || ae.bindFuncOnly || ae.bindModule) return false;
        const std::string sk = ctx_.keyOfExpr(ae, fid);
        const SlotInfo* s = slotOf(out, sk);
        if (!slotPure(s)) return false;
        ae.funcValue = true;
        const auto cit = constOf.find(sk);
        if (cit != constOf.end()) {
            ae.funcSlotConstFile = cit->second.first;
            ae.funcSlotConstFunc = cit->second.second;
        } else {
            ae.funcSlotStored = true;
        }
        return true;
    }

    void FuncAddrAnalyzer::analyzeMarkFuncValues(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf) {
        const auto& live = ctx_.liveFunctions();
        // 参数缺省表达式
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                if (!live.count({fid, fi})) continue;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                    const FuncParam& pm = fn.params[(size_t)pi];
                    if (!slotPure(slotOf(out, paramKeyOf(fid, fi, pi)))) continue;
                    if (pm.hasDefault && pm.defaultExpr >= 0 && pm.defaultExpr < (int)pf.exprs.size())
                        (void)tryMarkFuncValue(out, constOf, pf, fid, pf.exprs[(size_t)pm.defaultExpr]);
                }
            }
        }
        // 变量赋值表达式右值
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (VarStmt& vs : pf.variables) {
                if (vs.valueKind != VarValueKind::Expr || vs.exprIndex < 0 ||
                    vs.exprIndex >= (int)pf.exprs.size()) continue;
                if (!slotPure(slotOf(out, ctx_.keyOfVarLhs(vs, fid)))) continue;
                (void)tryMarkFuncValue(out, constOf, pf, fid, pf.exprs[(size_t)vs.exprIndex]);
            }
        }
        // 赋值表达式右值（目标槽纯函数时由 codegen 按函数值落格）
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (Expr& e : pf.exprs) {
                if (e.kind != ExprKind::Assign || e.a < 0 || e.b < 0 ||
                    e.a >= (int)pf.exprs.size() || e.b >= (int)pf.exprs.size()) continue;
                const Expr& tgt = pf.exprs[(size_t)e.a];
                if (tgt.kind != ExprKind::Name || tgt.bindKind == VarBinding::Unresolved) continue;
                const std::string tk = ctx_.keyOfExpr(tgt, fid);
                if (!slotPure(slotOf(out, tk))) continue;
                if (!tryMarkFuncValue(out, constOf, pf, fid, pf.exprs[(size_t)e.b])) continue;
                const auto cit = constOf.find(tk);
                if (cit != constOf.end()) {
                    e.funcSlotConstFile = cit->second.first;
                    e.funcSlotConstFunc = cit->second.second;
                } else {
                    e.funcSlotStored = true;
                }
            }
        }
    }

    void FuncAddrAnalyzer::analyzeSlotCalls(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf, std::map<std::string, std::vector<std::pair<int, int>>>& storedOf) {
        // ---- 经槽位调用定案：常量化改写直达 / 存储记录候选 / 不确定报错
        const auto noFuncError = [&](const Location& loc, const std::string& name, int encFunc, bool paren) -> Error {
            if (encFunc < 0)
                return Error(loc, "裸名 '" + name + "' 未定义为函数、也未导入（文件里只能有 import、unimport、module、函数定义和无参函数调用）");
            if (paren)
                return Error(loc, "函数 '" + name + "' 不存在（未定义或未导入），不能调用");
            return Error(loc, "");  // 调用方按宽容口径不抛（函数体内未登记裸名不判定）
        };
        const auto checkNested = [&](const Location& loc, const std::set<std::pair<int, int>>& cands) {
            for (const auto& c : cands) {
                const FunctionDecl& cf = ctx_.funcOf(c.first, c.second);
                if (cf.parentFunc >= 0)
                    throw Error(loc, "嵌套函数 '" + cf.name + "' 不能经函数值传递调用（捕获环境未支持）");
            }
        };
        const auto& live = ctx_.liveFunctions();
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (Expr& e : pf.exprs) {
                if (!isViaCallHead(e)) continue;
                CallSite& cs = pf.calls[(size_t)e.callSite];
                if (cs.targetFunc >= 0) continue;
                if (e.encFunc >= 0 && !live.count({fid, e.encFunc})) continue;  // 死函数体不判定（模板口径）
                const std::string& name = e.parts[0];
                HeadSlot hs = resolveHead(fid, name, e.encFunc, e.seg, e.blockId);
                const bool paren = cs.paren;
                if (!hs.found) {
                    if (e.encFunc >= 0 && !paren) continue;
                    throw noFuncError(e.location, name, e.encFunc, paren);
                }
                const std::string key = slotKeyOfHead(hs, fid, e);
                const SlotInfo* s = slotOf(out, key);
                if (!slotPure(s)) {
                    if (s && s->cands.empty() && hs.isParam)
                        throw Error(e.location, "参数 '" + name + "' 从未传入函数，不能调用");
                    if (s && !s->cands.empty() && s->hasNonFunc)
                        throw Error(e.location, hs.isParam ? "参数 '" + name + "' 在部分调用点混有非函数值，不能调用"
                                                           : "变量 '" + name + "' 既有函数值又有非函数值，不能调用");
                    if (e.encFunc >= 0 && !paren) continue;
                    throw noFuncError(e.location, name, e.encFunc, paren);
                }
                checkNested(e.location, s->cands);
                const auto cit = constOf.find(key);
                if (cit != constOf.end()) {
                    const FunctionDecl& tfn = ctx_.funcOf(cit->second.first, cit->second.second);
                    std::vector<int> mp;
                    if (!matchSignature(tfn, e.argNames, (int)e.args.size(), mp))
                        throw Error(e.location, "经函数值调用的实参与目标函数 '" + tfn.name + "' 的参数不匹配");
                    cs.targetFile = cit->second.first;
                    cs.targetFunc = cit->second.second;
                    cs.viaFuncCands.clear();
                    e.callArgParams = std::move(mp);
                } else {
                    const std::vector<std::pair<int, int>>& cands = storedOf[key];
                    const FunctionDecl& ref = ctx_.funcOf(cands[0].first, cands[0].second);
                    bool uniform = true;
                    for (const auto& c : cands) {
                        const FunctionDecl& cf = ctx_.funcOf(c.first, c.second);
                        if (cf.params.size() != ref.params.size()) { uniform = false; break; }
                        for (size_t pi = 0; pi < ref.params.size(); ++pi) {
                            if (cf.params[pi].output != ref.params[pi].output ||
                                cf.params[pi].name != ref.params[pi].name ||
                                cf.params[pi].hasDefault || ref.params[pi].hasDefault)
                                uniform = false;
                        }
                        if (!uniform) break;
                    }
                    if (!uniform)
                        throw Error(e.location, "经函数值调用的各目标函数签名不一致（参数个数、名称与缺省参数须相同），不能间接调用");
                    if (!paren)
                        throw Error(e.location, "经函数值调用不能省略括号，请写 '" + name + "(...)' 并传入实参");
                    std::vector<int> mp;
                    if (!matchSignature(ref, e.argNames, (int)e.args.size(), mp))
                        throw Error(e.location, "经函数值调用的实参与目标函数的参数不匹配");
                    e.callArgParams = mp;
                    cs.viaFuncStored = true;
                    cs.viaFuncCands = cands;
                    if (hs.isParam) {
                        cs.viaFuncParamFile = fid;
                        cs.viaFuncParamFunc = hs.paramFunc;
                        cs.viaFuncParamIdx = hs.paramIdx;
                    } else {
                        cs.viaFuncVarFile = fid;
                        cs.viaFuncVarIdx = hs.varIdx;
                    }
                    for (const auto& c : cands)
                        ctx_.pfOf(c.first).functions[(size_t)c.second].funcAddrStoredTarget = true;
                }
            }
        }
        // 无括号旧形态调用（无表达式的记录）：常量化改写目标；存储形态须写括号
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (CallSite& cs : pf.calls) {
                if (cs.exprIndex >= 0 || cs.targetFunc >= 0 || cs.parts.size() != 1) continue;
                if (cs.enclosingFunc >= 0 && !live.count({fid, cs.enclosingFunc})) continue;
                std::string canon;
                if (isExprBuiltinName(cs.parts[0]) || isConversionCallName(cs.parts[0], canon)) continue;
                HeadSlot hs = resolveHead(fid, cs.parts[0], cs.enclosingFunc, cs.segment, cs.blockId);
                if (!hs.found) continue;
                const std::string key = hs.isParam ? paramKeyOf(fid, hs.paramFunc, hs.paramIdx)
                                                   : ctx_.keyOfVarLhs(pf.variables[(size_t)hs.varIdx], fid);
                const SlotInfo* s = slotOf(out, key);
                if (!slotPure(s)) continue;
                checkNested(cs.location, s->cands);
                const auto cit = constOf.find(key);
                if (cit == constOf.end())
                    throw Error(cs.location, "经函数值调用不能省略括号，请写 '" + cs.parts[0] + "(...)' 并传入实参");
                const FunctionDecl& tfn = ctx_.funcOf(cit->second.first, cit->second.second);
                int required = 0;
                for (const FuncParam& pm : tfn.params)
                    if (!pm.output && !pm.hasDefault) ++required;
                if (required > cs.argCount)
                    throw Error(cs.location, "函数 '" + cs.parts[0] + "' 需要 " + std::to_string(required) +
                                             " 个参数，裸名调用不能省略括号，请写 " + cs.parts[0] + "(...) 并传入实参");
                cs.targetFile = cit->second.first;
                cs.targetFunc = cit->second.second;
                cs.viaFuncCands.clear();
            }
        }
        // ---- 调用实参标记（直达调用含常量化改写后、存储调度的实参）
        for (int fid = 0; fid < (int)ctx_.fileCount(); ++fid) {
            ParsedFile& pf = ctx_.pfOf(fid);
            for (Expr& e : pf.exprs) {
                if (e.kind != ExprKind::Call || e.callSite < 0 || e.callSite >= (int)pf.calls.size() ||
                    e.foldedBasic || e.parts.empty()) continue;
                if (e.parts.size() == 1) {
                    if (isExprBuiltinName(e.parts[0])) continue;
                    std::string canon;
                    if (isConversionCallName(e.parts[0], canon)) continue;
                }
                const CallSite& cs = pf.calls[(size_t)e.callSite];
                for (size_t j = 0; j < e.args.size(); ++j) {
                    if (e.args[j] < 0 || e.args[j] >= (int)pf.exprs.size()) continue;
                    Expr& ae = pf.exprs[(size_t)e.args[j]];
                    if (cs.viaFuncStored) {
                        (void)tryMarkFuncValue(out, constOf, pf, fid, ae);
                        continue;
                    }
                    if (cs.targetFunc < 0) continue;
                    const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                    if (pi < 0) continue;
                    if (!slotPure(slotOf(out, paramKeyOf(cs.targetFile, cs.targetFunc, pi)))) continue;
                    (void)tryMarkFuncValue(out, constOf, pf, fid, ae);
                }
            }
        }
    }


}  // namespace rp::modules::exprcheck
