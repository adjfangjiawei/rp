#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "StoreEmitter.h"

// Emitter 方法定义：调用与参数传递（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        // 本函数全部调用点的实参类型 -> 份键枚举（跨文件扫描，缓存）
            const std::vector<std::vector<std::string>>& CallEmitter::keysFor(int fid, int fi) {
                const long long cacheKey = ((long long)fid << 32) | (unsigned int)fi;
                const auto cit = em_.privKeyCache.find(cacheKey);
                if (cit != em_.privKeyCache.end()) return cit->second;
                std::vector<std::vector<std::string>> keys;
                const FunctionDecl& fn = functionAt(*em_.sys, fid, fi);
                std::vector<int> inputs;
                for (int i = 0; i < (int)fn.params.size(); ++i)
                    if (!fn.params[(size_t)i].output) inputs.push_back(i);
                const int np = (int)inputs.size();
                std::vector<std::vector<std::string>> members((size_t)np);
                for (int t = 0; t < (int)em_.filePathsSize(); ++t) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)t]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFile != fid || cs.targetFunc != fi) continue;
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                            int pos = -1;
                            for (int q = 0; q < np; ++q) if (inputs[(size_t)q] == pi) pos = q;
                            if (pos < 0 || e.args[j] < 0 || e.args[j] >= (int)pf2.exprs.size()) continue;
                            for (const std::string& tn : pf2.exprs[(size_t)e.args[j]].typeSet)
                                if (std::find(members[(size_t)pos].begin(), members[(size_t)pos].end(), tn) == members[(size_t)pos].end())
                                    members[(size_t)pos].push_back(tn);
                        }
                    }
                }
                long long total = 1;
                for (int q = 0; q < np; ++q) total *= members[(size_t)q].empty() ? 1 : (long long)members[(size_t)q].size();
                std::vector<std::string> dflt((size_t)np, "");
                if (total <= 24 && np > 0) {
                    std::vector<std::string> cur((size_t)np, "");
                    const std::function<void(int)> gen = [&](int q) {
                        if (q == np) { keys.push_back(cur); return; }
                        if (members[(size_t)q].empty()) { cur[(size_t)q] = ""; gen(q + 1); return; }
                        for (const std::string& tn : members[(size_t)q]) { cur[(size_t)q] = tn; gen(q + 1); }
                    };
                    gen(0);
                }
                bool hasDflt = false;
                for (const auto& k : keys) if (k == dflt) hasDflt = true;
                if (!hasDflt) keys.push_back(dflt);   // 缺省份恒在（无参/旧形态调用落此）
                return em_.privKeyCache.emplace(cacheKey, std::move(keys)).first->second;
            }

        void CallEmitter::ensureFnDeclare(const std::string& sym, const FunctionDecl& fn) {
            if (em_.ownSyms.count(sym) || !em_.declaredSyms.insert(sym).second) return;
            KindsEmitter(em_).computeKinds();
            const bool nativeAbi = em_.sigNativeAbiFor(sym, fn);
            const FnSig* sg = em_.fnSigBySym.count(sym) ? &em_.fnSigBySym[sym] : nullptr;
            std::string types;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                // 常量化函数值参数不进签名（与定义/调用同序跳过）
                if (!fn.params[i].output && fn.params[i].paramFuncValue && fn.params[i].paramFuncConstFile >= 0) continue;
                if (!types.empty()) types += ", ";
                if (!fn.params[i].output && sg && i < sg->inAlias.size() && sg->inAlias[i]) types += "ptr";
                else if (nativeAbi && fn.params[i].output) {
                    CellInfo ci; ci.kind = sg->outKinds[i]; ci.typeName = sg->outTypes[i]; ci.shape = sg->outShapes[i];
                    types += KindsEmitter(em_).tyForInfo(ci);
                } else if (nativeAbi) {
                    CellInfo ci; ci.kind = sg->inKinds[i]; ci.typeName = sg->inTypes[i]; ci.shape = sg->inShapes[i];
                    types += KindsEmitter(em_).tyForInfo(ci);
                } else types += fn.params[i].output ? "ptr" : em_.dynGone<std::string>("sig-types-dyn");
            }
            if (sg) {
                // 运行期虚重复形参：声明尾随隐藏 i64 快照参数（与定义/调用同序）
                for (size_t i = 0; i < fn.params.size(); ++i) {
                    if (!fn.params[i].output && i < sg->inRepSnap.size() && sg->inRepSnap[i]) {
                        if (!types.empty()) types += ", ";
                        types += "i64";
                    }
                }
            }
            {
                const auto cit = em_.capturesBySym.find(sym);
                if (cit != em_.capturesBySym.end())
                    for (const auto& ci : cit->second) {
                        if (!types.empty()) types += ", ";
                        types += "ptr";
                    }
            }
            em_.pending += std::string(fn.exported ? "declare void @" : "declare hidden void @") + sym + "(" + types + ")\n";
        }

        // 已删路径（不得恢复）：旧 dyn 层箭头求值入口 emitArrowSeg 已整链删除（含其字符串
        // 重复/自重复分支与重复循环发射），定义不复活；箭头形态走 typed 原生路径或 dynGone 崩溃桩。
        std::string CallEmitter::addrOfArg(int idx) {
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                const std::string p = ValueEmitter(em_).addrOfName(e);
                if (!p.empty()) return p;
            }
            if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                const std::string baseV = ValueEmitter(em_).emitValue(e.a);
                const std::string idxV = ValueEmitter(em_).emitValue(e.b);
                const std::string ta = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string pa = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string la = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string Ltub = em_.freshLabel(), Loth = em_.freshLabel(), Ljoin = em_.freshLabel();
                const std::string eq7 = em_.fresh();
                em_.line(eq7 + " = icmp eq i64 " + ta + ", 7");
                em_.brIf(eq7, Ltub, Loth);
                em_.block(Ltub);
                const std::string adj = ValueEmitter(em_).idxRaw(idxV);
                const std::string ep = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                em_.br(Ljoin);
                em_.block(Loth);
                const std::string tmp = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                const std::string iv2 = em_.dynGone<std::string>("callRt");
                StoreEmitter(em_).storeTo(tmp, iv2);
                em_.br(Ljoin);
                em_.block(Ljoin);
                const std::string res = em_.fresh();
                em_.line(res + " = phi ptr [ " + ep + ", %" + Ltub + " ], [ " + tmp + ", %" + Loth + " ]");
                return res;
            }
            const std::string v = ValueEmitter(em_).emitValue(idx);
            const std::string tmp = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            StoreEmitter(em_).storeTo(tmp, v);
            return tmp;
        }

        std::string CallEmitter::emitForeignDefault(int targetFile, int exprIdx) {
            const ParsedFile* savePf = em_.pf;
            const int saveFid = em_.fileId;
            em_.pf = &em_.sys->file(em_.sys->filePaths()[(size_t)targetFile]).parsed;
            em_.fileId = targetFile;
            std::string v = ValueEmitter(em_).emitValue(exprIdx);
            em_.pf = savePf;
            em_.fileId = saveFid;
            return v;
        }

        TVal CallEmitter::emitForeignDefaultT(int targetFile, int exprIdx) {
            const ParsedFile* savePf = em_.pf;
            const int saveFid = em_.fileId;
            em_.pf = &em_.sys->file(em_.sys->filePaths()[(size_t)targetFile]).parsed;
            em_.fileId = targetFile;
            TVal v = ValueEmitter(em_).emitValueT(exprIdx);
            em_.pf = savePf;
            em_.fileId = saveFid;
            return v;
        }

        void CallEmitter::setupPrivSlots(int encFunc, const FunctionDecl* fn) {
            em_.privPtrByBase.clear();
            em_.privInitByBase.clear();
            if (!fn || encFunc < 0 || !em_.pf || !em_.pf->hasExprLayer()) return;
            const AuxIndex& aux = em_.auxIndex();
            const auto nit = aux.privNamesByEnc.find(encFunc);
            std::vector<std::string> names = nit == aux.privNamesByEnc.end() ? std::vector<std::string>{} : nit->second;
            if (names.empty()) return;
            const std::vector<std::vector<std::string>>& keys = CallEmitter(em_).keysFor(em_.fileId, encFunc);
            const int nk = (int)keys.size();
            if (nk <= 1) return;
            std::vector<int> inputs;
            for (int i = 0; i < (int)fn->params.size(); ++i)
                if (!fn->params[(size_t)i].output) inputs.push_back(i);
            // 各输入参数实际 typename（按需，只算被份键用到的）
            std::unordered_map<int, std::string> tnOf;
            const auto tnFor = [&](int pos) -> const std::string& {
                const auto it = tnOf.find(pos);
                if (it != tnOf.end()) return it->second;
                const std::string v = em_.dynGone<std::string>("loadFrom");
                return tnOf.emplace(pos, em_.dynGone<std::string>("callRt")).first->second;
            };
            std::string slot = std::to_string(nk - 1);   // 裸值文本，select 两操作数都须带类型
            for (int k = 0; k < nk - 1; ++k) {
                std::string cond;
                for (int q = 0; q < (int)inputs.size(); ++q) {
                    const std::string& want = keys[(size_t)k][(size_t)q];
                    if (want.empty()) continue;
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, want, false);
                    const std::string lit = em_.dynGone<std::string>("litConst");
                    const std::string eq = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    if (cond.empty()) cond = eq;
                    else {
                        const std::string a2 = em_.fresh();
                        em_.line(a2 + " = and i1 " + cond + ", " + eq);
                        cond = a2;
                    }
                }
                if (cond.empty()) continue;
                const std::string sel = em_.fresh();
                em_.line(sel + " = select i1 " + cond + ", i64 " + std::to_string(k) + ", i64 " + slot);
                slot = sel;
            }
            for (const std::string& nm : names) {
                const std::string base = privateCellSymbol(em_.fileId, encFunc, nm);
                for (int k = 0; k < nk; ++k) {
                    LiteralEmitter(em_).ensureCell(base + "$k" + std::to_string(k), true);
                    LiteralEmitter(em_).ensureCell(base + "$ik" + std::to_string(k), true, true);
                }
                std::string ptr = "@" + base + "$k" + std::to_string(nk - 1);
                std::string iptr = "@" + base + "$ik" + std::to_string(nk - 1);
                for (int k = nk - 2; k >= 0; --k) {
                    const std::string eqk = em_.fresh();
                    em_.line(eqk + " = icmp eq i64 " + slot + ", " + std::to_string(k));
                    const std::string sel = em_.fresh();
                    em_.line(sel + " = select i1 " + eqk + ", ptr @" + base + "$k" + std::to_string(k) + ", ptr " + ptr);
                    ptr = sel;
                    const std::string seli = em_.fresh();
                    em_.line(seli + " = select i1 " + eqk + ", ptr @" + base + "$ik" + std::to_string(k) + ", ptr " + iptr);
                    iptr = seli;
                }
                em_.privPtrByBase[base] = ptr;
                em_.privInitByBase[base] = iptr;
            }
        }

        CellInfo CallEmitter::sigInfoOf(const long long key, bool output, int pi) {
            CellInfo info;
            const auto it = em_.fnSigByKey.find(key);
            if (it == em_.fnSigByKey.end()) return info;
            const FnSig& s = it->second;
            if (output) {
                if (pi < 0 || pi >= (int)s.outKinds.size()) return info;
                info.kind = s.outKinds[(size_t)pi]; info.typeName = s.outTypes[(size_t)pi]; info.shape = s.outShapes[(size_t)pi];
            } else {
                if (pi < 0 || pi >= (int)s.inKinds.size()) return info;
                info.kind = s.inKinds[(size_t)pi]; info.typeName = s.inTypes[(size_t)pi]; info.shape = s.inShapes[(size_t)pi];
                if (pi < (int)s.inInlineLens.size()) info.inlineLen = s.inInlineLens[(size_t)pi];
                if (pi < (int)s.inInlineTerms.size() && s.inInlineTerms[(size_t)pi]) {
                    info.inlineTerm = true;
                    em_.termGone("termadd:scan-sigInfoOf-inlineTerm");
                    info.nulTerm = false;
                }
                if (pi < (int)s.inTagAlts.size()) info.tagAlts = s.inTagAlts[(size_t)pi];
            }
            return info;
        }

    }  // namespace detail
}  // namespace rp::cli