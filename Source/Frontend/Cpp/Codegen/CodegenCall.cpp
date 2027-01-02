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

        void StoreEmitter::storeInputParam(const std::string& ptr, const std::string& val) {
            {
                CellInfo tinfo = infoForPtr(ptr);
                if (tinfo.native()) {
                    TVal in = ValueEmitter(em_).convertNativeToInfo(em_.dynGone<TVal>("makeDynT"), tinfo);
                    if (em_.freshStr.count(val)) {
                        if (tinfo.kind == CellKind::Str) { in.aux = 1; em_.freshTypedStr.insert(in.v); }
                        if (tinfo.kind == CellKind::Bytes) {
                            const std::string bp = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 0);
                            const std::string bo = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 1);
                            const std::string bl = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 2);
                            in = ValueEmitter(em_).makeBytesFromParts(bp, bo, bl, "1", 1);
                            em_.freshTypedBytes.insert(in.v);
                        }
                    }
                    storeTyped(ptr, in, tinfo, -1, false);
                    return;
                }
            }
            if (!em_.pf || !em_.pf->hasExprLayer() || val == "zeroinitializer") { storeTo(ptr, val, false, -1, false); return; }
            const std::string tg = em_.fresh(), c6 = em_.fresh(), c7 = em_.fresh(), cor = em_.fresh();
            const std::string Lcopy = em_.freshLabel(), Lstore = em_.freshLabel(), Ljoin = em_.freshLabel();
            em_.dynGone<void>("dyn-line-emit");
            em_.line(c6 + " = icmp eq i64 " + tg + ", 6");
            em_.line(c7 + " = icmp eq i64 " + tg + ", 7");
            em_.line(cor + " = or i1 " + c6 + ", " + c7);
            em_.brIf(cor, Lcopy, Lstore);
            em_.block(Lcopy);
            const std::string v = em_.dynGone<std::string>("callRt");
            em_.dynGone<void>("dyn-line-emit");
            em_.br(Ljoin);
            em_.block(Lstore);
            storeTo(ptr, val, false, -1, false);
            em_.br(Ljoin);
            em_.block(Ljoin);
        }

        void ValueEmitter::shiftWriteback(const Expr& e, const std::string& v) {
            if (e.a >= 0 && e.a < (int)em_.pf->exprs.size()) {
                const Expr& le = em_.pf->exprs[(size_t)e.a];
                if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index)
                    StoreEmitter(em_).storeToExpr(e.a, v);
            }
        }

        std::string EmitterCore::ptrOfLocalish(int owner, int slot) {
            if (owner >= 0 && owner != curEnc)
                return "%c" + std::to_string(owner) + "_" + std::to_string(slot);
            return slotAt(slot);
        }

        std::string EmitterCore::captureArgOf(const CaptureInfo& ci, int which) {
            (void)which;  // 伴随缓冲已删：捕获只传格指针
            if (ci.owner == curEnc) return slotAt(ci.slot);
            return "%c" + std::to_string(ci.owner) + "_" + std::to_string(ci.slot);
        }

        std::string ValueEmitter::addrOfName(const Expr& e) {
            if (e.bindModule || e.bindFuncOnly) return {};
            if (isLocalish(e.bindKind)) return em_.ptrOfLocalish(e.bindOwnerFunc, e.bindParam);
            if (e.bindKind == VarBinding::LiteralGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                return LiteralEmitter(em_).cellOf(e.bindKind, e.bindScope, e.bindFile, -1, nm, e.encFunc);
            }
            if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                e.bindKind == VarBinding::PrivateGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                const int cf = e.bindKind == VarBinding::PrivateGlobal
                    ? (e.bindFile >= 0 ? e.bindFile : em_.fileId) : e.bindFile;
                return LiteralEmitter(em_).cellOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm,
                            e.bindKind == VarBinding::PrivateGlobal && e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc);
            }
            return {};
        }

        std::string ValueEmitter::loadName(const Expr& e) {
            TVal ov;
            if (em_.inlineParamOf(e, ov)) return em_.dynGone<std::string>("packToDyn");  // 参数代入内联（旧路径同口径）
            const std::string ptr = addrOfName(e);
            if (ptr.empty()) return em_.noneVal();
            return em_.dynGone<std::string>("loadFrom");
        }

        std::string ValueEmitter::idxRaw(const std::string& idxVal) {
            const std::string ilo = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return ilo;
        }

        bool ValueEmitter::exprReadsPtr(int idx, const std::string& ptr) {
            std::vector<int> stack{idx};
            int guard = 0;
            while (!stack.empty()) {
                const int i = stack.back(); stack.pop_back();
                if (i < 0 || i >= (int)em_.pf->exprs.size() || ++guard > 512) return true;
                const Expr& e = em_.pf->exprs[(size_t)i];
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrOfName(e) == ptr) return true;
                if (e.a >= 0) stack.push_back(e.a);
                if (e.b >= 0) stack.push_back(e.b);
                for (const int a : e.args) stack.push_back(a);
            }
            return false;
        }

        void ValueEmitter::writebackT(const Expr& e, const TVal& v) {
            if (e.a < 0 || e.a >= (int)em_.pf->exprs.size()) return;
            const Expr& le = em_.pf->exprs[(size_t)e.a];
            if (le.bindKind == VarBinding::LiteralGlobal) return;  // 池格不写回：↑/←←← 结果只作临时值（其后用该变量由检查器报错）
            if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex) {
                const std::string ptr = addrOfName(le);
                if (!ptr.empty()) {
                    CellInfo info = StoreEmitter(em_).infoForPtr(ptr);
                    if (info.native()) {
                        // SSA 直传写回（性能纪律：写点登记与赋值同口径，含箭头写回——旧路径只落格不登记）：
                        // 非环携带格登记后不落格（零存储格不建声明，落格即未定义值）；环携带格登记同时落格（环头重装载读格）
                        if (!ptr.empty() && ptr[0] == '@') {
                            const std::string sk = em_.stripCopySuffix(ptr.substr(1));
                            if (em_.ssaForwardKeys.count(sk)) {
                                em_.ssaForwardBySym[sk] = v;
                                if (!em_.fwdLoopWrittenKeys.count(sk)) return;
                            }
                        }
                        StoreEmitter(em_).storeTyped(ptr, v, info, e.a);
                        return;
                    }
                }
            }
            StoreEmitter(em_).storeToExpr(e.a, em_.dynGone<std::string>("packToDyn"));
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

        bool EmitterCall::inlineParamOf(const Expr& e, TVal& out) const {
            if (inlineStack.empty() || e.kind != ExprKind::Name || e.bindKind != VarBinding::Param) return false;
            const InlineFrame& fr = inlineStack.back();
            if (e.encFunc != fr.enc) return false;
            const auto it = fr.params.find(e.bindParam);
            if (it == fr.params.end()) return false;
            out = it->second;
            return true;
        }

        bool EmitterCore::inlineArgPure(int root) const {
            if (!pf) return false;
            std::vector<int> stack{root};
            int guard = 0;
            while (!stack.empty()) {
                const int i = stack.back();
                stack.pop_back();
                if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                const Expr& ex = pf->exprs[(size_t)i];
                // 虚重复单箭头（假变长）放行：与 tryEmitInlineCall 子树纯净性同口径
                const bool fakeRepArrow = ex.kind == ExprKind::ArrowSeg && ex.repBase >= 0 &&
                    ex.arrowRun == "\xE2\x86\x91";
                if ((ex.kind == ExprKind::Call || ex.kind == ExprKind::Assign ||
                    ex.kind == ExprKind::ArrowChain || (ex.kind == ExprKind::ArrowSeg && !fakeRepArrow)))
                    return false;
                if (ex.a >= 0) stack.push_back(ex.a);
                if (ex.b >= 0) stack.push_back(ex.b);
                for (const int a : ex.args) stack.push_back(a);
            }
            return true;
        }

        // 函数值表达式 -> 已知常量候选：直指（funcRef）/槽位常量（funcSlotConst）/内联帧形参绑定
        bool EmitterCall::inlineFuncConstOf(const Expr& e, std::pair<int, int>& out) const {
            out = {-1, -1};
            if (e.funcRefFile >= 0) { out = {e.funcRefFile, e.funcRefFunc}; return true; }
            if (e.funcSlotConstFile >= 0) { out = {e.funcSlotConstFile, e.funcSlotConstFunc}; return true; }
            if (e.kind == ExprKind::Name && e.bindKind == VarBinding::Param) {
                for (const InlineFrame& fr : inlineStack) {
                    if (e.encFunc != fr.enc) continue;
                    const auto it = fr.funcConst.find(e.bindParam);
                    if (it != fr.funcConst.end()) { out = it->second; return true; }
                }
            }
            return false;
        }

        // 参数代入内联资格（窄口径）：顶层、无输出参数、无局部/专有变量、参数不被写且不作实参、
        // 体内无已解析用户调用、无嵌套定义/捕获、调用图无环、带值返回语句不在内
        bool CallEmitter::inlineEligible(int fi) {
            const long long cacheKey = ((long long)em_.fileId << 32) | (unsigned int)fi;
            const auto cit = em_.inlineEligCache.find(cacheKey);
            if (cit != em_.inlineEligCache.end()) return cit->second != 0;
            bool ok = false;
            const auto done = [&]() {
                em_.inlineEligCache[cacheKey] = ok ? 1 : 0;
                return ok;
            };
            if (!em_.pf || fi < 0 || fi >= (int)em_.pf->functions.size()) return done();
            const FunctionDecl& fn = em_.pf->functions[(size_t)fi];
            if (fn.parentFunc >= 0 || fn.bodyBegin < 0) return done();
            {   // 空体/纯声明体不内联：init 调用序等可观察形态保留普通调用
                bool hasExec = false;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)em_.pf->stmts.size(); ++si) {
                    const Stmt& s = em_.pf->stmts[(size_t)si];
                    if (s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) continue;
                    hasExec = true;
                    break;
                }
                if (!hasExec) return done();
            }
            const int np = (int)fn.params.size();
            for (const FuncParam& pm : fn.params)
                if (pm.output) return done();
            // 函数值参数放行（规范 3.12/3.13 逐点折叠）：逐调用点常量性由 tryEmitInlineCall 门把关，
            // 体内对函数值形参的间接调用在发射时按帧绑定解析为直调（emitViaFuncStoredCall）
            for (const FunctionDecl& f2 : em_.pf->functions)
                if (f2.parentFunc == fi) return done();
            {
                const long long sigKey = ((long long)em_.fileId << 32) | (unsigned int)fi;
                const auto itc = em_.capturesByKey.find(sigKey);
                if (itc != em_.capturesByKey.end() && !itc->second.empty()) return done();
            }
            {
                std::vector<std::vector<int>> adj(em_.pf->functions.size());
                for (const CallSite& cs : em_.pf->calls)
                    if (cs.enclosingFunc >= 0 && cs.targetFile == em_.fileId && cs.targetFunc >= 0 &&
                        cs.targetFunc < (int)em_.pf->functions.size())
                        adj[(size_t)cs.enclosingFunc].push_back(cs.targetFunc);
                std::vector<char> seen(em_.pf->functions.size(), 0);
                std::vector<int> stack{fi};
                seen[(size_t)fi] = 1;
                while (!stack.empty()) {
                    const int u = stack.back();
                    stack.pop_back();
                    for (const int v : adj[(size_t)u]) {
                        if (v == fi) return done();
                        if (!seen[(size_t)v]) { seen[(size_t)v] = 1; stack.push_back(v); }
                    }
                }
            }
            const auto rootIdxOf = [&](int idx) {
                int guard = 0;
                while (idx >= 0 && idx < (int)em_.pf->exprs.size() && ++guard <= 64) {
                    const Expr& ex = em_.pf->exprs[(size_t)idx];
                    if (ex.kind == ExprKind::Index || ex.kind == ExprKind::DotIndex) { idx = ex.a; continue; }
                    return idx;
                }
                return -1;
            };
            const auto isParamName = [&](int idx) {
                if (idx < 0 || idx >= (int)em_.pf->exprs.size()) return false;
                const Expr& ex = em_.pf->exprs[(size_t)idx];
                return ex.kind == ExprKind::Name && ex.bindKind == VarBinding::Param && ex.encFunc == fi;
            };
            std::vector<int> paramDeclCnt((size_t)np, 0);
            for (const VarStmt& vs : em_.pf->variables) {
                if (vs.enclosingFunc != fi) continue;
                switch (vs.binding) {
                    case VarBinding::Param:
                        if (vs.heap || vs.slot < 0 || vs.slot >= np) return done();
                        if (++paramDeclCnt[(size_t)vs.slot] > 1) return done();
                        // 写参的变量记录（t=... 形态不经 Assign 表达式）：代入帧下读仍取
                        // 实参快照、写落不到读点，内联会静默读错——回退普通调用。
                        if (vs.form == VarForm::Assign || vs.form == VarForm::ColonEq ||
                            vs.form == VarForm::GlobalAssign || vs.form == VarForm::ExternAssign) return done();
                        break;
                    case VarBinding::TrueGlobal:
                    case VarBinding::BlockGlobal:
                    case VarBinding::LiteralGlobal:
                        break;
                    default:
                        return done();
                }
            }
            for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)em_.pf->stmts.size(); ++si) {
                const Stmt& s = em_.pf->stmts[(size_t)si];
                if (s.kind == StmtKind::DestructureStmt || s.kind == StmtKind::BindStmt ||
                    s.kind == StmtKind::DeleteStmt || s.kind == StmtKind::SwitchStmt ||
                    s.kind == StmtKind::UniqueStmt)
                    return done();
                if (s.kind == StmtKind::ReturnStmt && s.expr >= 0) return done();
            }
            const auto subtreeHasParamName = [&](int root) {
                std::vector<int> stack{root};
                int guard = 0;
                while (!stack.empty()) {
                    const int i = stack.back();
                    stack.pop_back();
                    if (i < 0 || i >= (int)em_.pf->exprs.size() || ++guard > 4096) continue;
                    const Expr& ex = em_.pf->exprs[(size_t)i];
                    if (isParamName(i)) return true;
                    if (ex.a >= 0) stack.push_back(ex.a);
                    if (ex.b >= 0) stack.push_back(ex.b);
                    for (const int a : ex.args) stack.push_back(a);
                }
                return false;
            };
            for (int ei = 0; ei < (int)em_.pf->exprs.size(); ++ei) {
                const Expr& ex = em_.pf->exprs[(size_t)ei];
                if (ex.encFunc != fi) continue;
                if (ex.bindKind == VarBinding::PrivateGlobal) return done();
                if (isLocalish(ex.bindKind) && ex.bindOwnerFunc >= 0 && ex.bindOwnerFunc != fi) return done();
                if (ex.kind == ExprKind::Assign && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::ArrowSeg && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::DotIndex && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::Call) {
                    // 纯内建/转换调用（len/type/数值转换等）只读实参值：内联帧快照读与普通调用的入参拷贝同义，
                    // 豁免下列用户调用守卫（否则 print len(v) 形函数永不内联、多调用点无法逐点折叠）
                    const std::string lname = ex.parts.empty() ? std::string() : ex.parts.back();
                    std::string canon0;
                    const bool pureBuiltin = ex.parts.size() == 1 &&
                        (isExprBuiltinName(lname) || isConversionCallName(lname, canon0));
                    if (!pureBuiltin) {
                        const CallSite* csx = (ex.callSite >= 0 && ex.callSite < (int)em_.pf->calls.size())
                            ? &em_.pf->calls[(size_t)ex.callSite] : nullptr;
                        // 函数值形参作被调者的间接调用：逐调用点常量折叠（规范 3.12/3.13）——实参
                        // （v 等形参名）放行穿透，发射时按内联帧绑定解析直调；逐点门在
                        // tryEmitInlineCall 把关，解析不了的站点不内联。其余存储形态调用仍拒绝。
                        bool foldCallee = csx && csx->viaFuncStored && csx->viaFuncParamIdx >= 0 &&
                            csx->viaFuncParamIdx < np && fn.params[(size_t)csx->viaFuncParamIdx].paramFuncValue;
                        if (!foldCallee && csx && csx->targetFunc >= 0 && ex.parts.size() == 1) {
                            // 单候选常量化改写站点：分析器已把 cb(v) 改写为直调目标（targetFunc），
                            // 被调者名即函数值形参名且其常量候选与目标一致——视同折叠形态放行，
                            // 否则宿主永不合内联资格、定义体内联出降级实参 TVal 静默错编（TWO-INC 形）
                            for (int pi9 = 0; pi9 < np; ++pi9) {
                                const FuncParam& pm9 = fn.params[(size_t)pi9];
                                if (pm9.paramFuncValue && !pm9.output && pm9.name == ex.parts[0] &&
                                    pm9.paramFuncConstFile == csx->targetFile &&
                                    pm9.paramFuncConstFunc == csx->targetFunc) { foldCallee = true; break; }
                            }
                        }
                        if (csx && csx->targetFunc >= 0 && !foldCallee) return done();
                        if (csx && csx->viaFuncStored && !foldCallee) return done();
                        if (!foldCallee)
                            for (const int ai : ex.args)
                                if (subtreeHasParamName(ai)) return done();
                    }
                }
            }
            ok = true;
            return done();
        }

        // 全部到达调用点可逐点折叠内联：同文件、结果 none、实参纯净、函数值实参常量候选。
        // 直调站点逐点把关；仅经候选集到达的站点（3.12 多候选，如 cb(v) 内的 inc/dec）
        // 要求其宿主函数的全部调用点同样可折叠（递归判定）——宿主内联帧下帧绑定把本函数
        // 解析为直调折叠，定义体永不经普通调用进入。visiting 防互调环，level 为帧深上界
        // （tryEmitInlineCall 帧深上限 3：宿主链每多一层，被调体发射时帧深 +1）。
        // 供定义发射跳过判定（多候选函数值签名 Dyn 不可定型；折叠后定义体永不经普通调用进入）
        bool CallEmitter::callSitesAllInlineFoldable(int fi) {
            if (!em_.pf || !em_.sys || fi < 0 || fi >= (int)em_.pf->functions.size()) return false;
            const std::function<bool(int, std::set<int>&, int)> foldable =
                [&](int cur, std::set<int>& visiting, int level) -> bool {
                if (level > 2) return false;
                if (!inlineEligible(cur)) return false;
                const FunctionDecl& cfn = em_.pf->functions[(size_t)cur];
                bool any = false;
                for (int fid = 0; fid < (int)em_.sys->filePaths().size(); ++fid) {
                    const ParsedFile& cpf = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (const CallSite& cs : cpf.calls) {
                        const bool direct = cs.targetFile == em_.fileId && cs.targetFunc == cur;
                        bool viaCand = false;
                        if (!direct && cs.viaFuncStored) {
                            for (const auto& cd9 : cs.viaFuncCands)
                                if (cd9.first == em_.fileId && cd9.second == cur) { viaCand = true; break; }
                        }
                        if (!direct && !viaCand) continue;
                        any = true;
                        if (fid != em_.fileId) return false;  // 跨文件调用不内联：内联需函数体在本 TU 内（构成性下界，指名来源=跨文件函数体不可见），非回避行为
                        if (cs.exprIndex < 0 || cs.exprIndex >= (int)cpf.exprs.size() ||
                            em_.singleTypeOf(cs.exprIndex) != "none") return false;
                        const Expr& ce = cpf.exprs[(size_t)cs.exprIndex];
                        for (const int ai : ce.args)
                            if (!em_.inlineArgPure(ai)) return false;
                        if (direct) {
                            for (size_t j = 0; j < ce.args.size(); ++j) {
                                const int pi = j < ce.callArgParams.size() ? ce.callArgParams[j] : -1;
                                if (pi < 0 || pi >= (int)cfn.params.size()) continue;
                                if (!cfn.params[(size_t)pi].paramFuncValue || cfn.params[(size_t)pi].output) continue;
                                const Expr& ae = cpf.exprs[(size_t)ce.args[j]];
                                std::pair<int, int> fc9;
                                if (!em_.inlineFuncConstOf(ae, fc9)) return false;
                            }
                        } else {
                            // 候选站点：被调者经宿主函数值形参穿透（3.12 多候选）——宿主全部
                            // 调用点逐点可折叠时，本站点在宿主内联帧下按帧绑定解析为直调折叠。
                            // 变量槽形态（viaFuncVar*）无帧可绑，保守拒绝。
                            const int enc = cs.viaFuncParamFunc;
                            const int pidx = cs.viaFuncParamIdx;
                            if (enc < 0 || enc >= (int)em_.pf->functions.size() || pidx < 0 ||
                                pidx >= (int)em_.pf->functions[(size_t)enc].params.size() ||
                                !em_.pf->functions[(size_t)enc].params[(size_t)pidx].paramFuncValue ||
                                em_.pf->functions[(size_t)enc].params[(size_t)pidx].output)
                                return false;
                            if (visiting.count(enc)) return false;
                            visiting.insert(enc);
                            const bool hostOk = foldable(enc, visiting, level + 1);
                            visiting.erase(enc);
                            if (!hostOk) return false;
                        }
                    }
                }
                return any;
            };
            std::set<int> visiting{fi};
            return foldable(fi, visiting, 0);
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
