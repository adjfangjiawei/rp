#include "FuncAddrAnalyzer.h"

// FuncAddrAnalyzer 方法定义：槽位收集阶段（直接传名分类、槽位转发固定点、存活过滤收集与经槽位贡献；类声明在 FuncAddrAnalyzer.h；自 FuncAddrAnalyzer.cpp 拆出）。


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


}  // namespace rp::modules::exprcheck
