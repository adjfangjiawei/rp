#include "CodegenEmitter.h"

// Emitter 方法定义：调用与参数传递（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void Emitter::ensureFnDeclare(const std::string& sym, const FunctionDecl& fn) {
            if (ownSyms.count(sym) || !declaredSyms.insert(sym).second) return;
            computeKinds();
            const bool nativeAbi = sigNativeAbiFor(sym, fn);
            const FnSig* sg = fnSigBySym.count(sym) ? &fnSigBySym[sym] : nullptr;
            std::string types;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                if (i) types += ", ";
                if (!fn.params[i].output && sg && i < sg->inAlias.size() && sg->inAlias[i]) types += "ptr";
                else if (nativeAbi && fn.params[i].output) {
                    CellInfo ci; ci.kind = sg->outKinds[i]; ci.typeName = sg->outTypes[i]; ci.shape = sg->outShapes[i];
                    types += tyForInfo(ci);
                } else if (nativeAbi) {
                    CellInfo ci; ci.kind = sg->inKinds[i]; ci.typeName = sg->inTypes[i]; ci.shape = sg->inShapes[i];
                    types += tyForInfo(ci);
                } else types += fn.params[i].output ? "ptr" : dynGone<std::string>("sig-types-dyn");
            }
            {
                const auto cit = capturesBySym.find(sym);
                if (cit != capturesBySym.end())
                    for (const auto& ci : cit->second) {
                        if (!types.empty()) types += ", ";
                        types += "ptr";
                    }
            }
            pending += std::string(fn.exported ? "declare void @" : "declare hidden void @") + sym + "(" + types + ")\n";
        }

        void Emitter::storeInputParam(const std::string& ptr, const std::string& val) {
            {
                CellInfo tinfo = infoForPtr(ptr);
                if (tinfo.native()) {
                    TVal in = convertNativeToInfo(dynGone<TVal>("makeDynT"), tinfo);
                    if (freshStr.count(val)) {
                        if (tinfo.kind == CellKind::Str) { in.aux = 1; freshTypedStr.insert(in.v); }
                        if (tinfo.kind == CellKind::Bytes) {
                            const std::string bp = extractField("%rp.Bytes", in.v, 0);
                            const std::string bo = extractField("%rp.Bytes", in.v, 1);
                            const std::string bl = extractField("%rp.Bytes", in.v, 2);
                            in = makeBytesFromParts(bp, bo, bl, "1", 1);
                            freshTypedBytes.insert(in.v);
                        }
                    }
                    storeTyped(ptr, in, tinfo, -1, false);
                    return;
                }
            }
            if (!pf || !pf->hasExprLayer() || val == "zeroinitializer") { storeTo(ptr, val, false, -1, false); return; }
            const std::string tg = fresh(), c6 = fresh(), c7 = fresh(), cor = fresh();
            const std::string Lcopy = freshLabel(), Lstore = freshLabel(), Ljoin = freshLabel();
            dynGone<void>("dyn-line-emit");
            line(c6 + " = icmp eq i64 " + tg + ", 6");
            line(c7 + " = icmp eq i64 " + tg + ", 7");
            line(cor + " = or i1 " + c6 + ", " + c7);
            brIf(cor, Lcopy, Lstore);
            block(Lcopy);
            const std::string v = dynGone<std::string>("callRt");
            dynGone<void>("dyn-line-emit");
            br(Ljoin);
            block(Lstore);
            storeTo(ptr, val, false, -1, false);
            br(Ljoin);
            block(Ljoin);
        }

        void Emitter::shiftWriteback(const Expr& e, const std::string& v) {
            if (e.a >= 0 && e.a < (int)pf->exprs.size()) {
                const Expr& le = pf->exprs[(size_t)e.a];
                if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index)
                    storeToExpr(e.a, v);
            }
        }

        std::string Emitter::ptrOfLocalish(int owner, int slot) {
            if (owner >= 0 && owner != curEnc)
                return "%c" + std::to_string(owner) + "_" + std::to_string(slot);
            return slotAt(slot);
        }

        std::string Emitter::captureArgOf(const CaptureInfo& ci, int which) {
            (void)which;  // 伴随缓冲已删：捕获只传格指针
            if (ci.owner == curEnc) return slotAt(ci.slot);
            return "%c" + std::to_string(ci.owner) + "_" + std::to_string(ci.slot);
        }

        std::string Emitter::addrOfName(const Expr& e) {
            if (e.bindModule || e.bindFuncOnly) return {};
            if (isLocalish(e.bindKind)) return ptrOfLocalish(e.bindOwnerFunc, e.bindParam);
            if (e.bindKind == VarBinding::LiteralGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                return cellOf(e.bindKind, e.bindScope, e.bindFile, -1, nm, e.encFunc);
            }
            if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                e.bindKind == VarBinding::PrivateGlobal) {
                const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                    : (e.parts.empty() ? std::string() : e.parts.back());
                const int cf = e.bindKind == VarBinding::PrivateGlobal
                    ? (e.bindFile >= 0 ? e.bindFile : fileId) : e.bindFile;
                return cellOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm,
                            e.bindKind == VarBinding::PrivateGlobal && e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc);
            }
            return {};
        }

        std::string Emitter::loadName(const Expr& e) {
            TVal ov;
            if (inlineParamOf(e, ov)) return dynGone<std::string>("packToDyn");  // 参数代入内联（旧路径同口径）
            const std::string ptr = addrOfName(e);
            if (ptr.empty()) return noneVal();
            return dynGone<std::string>("loadFrom");
        }

        std::string Emitter::idxRaw(const std::string& idxVal) {
            const std::string ilo = fresh();
            dynGone<void>("dyn-line-emit");
            return ilo;
        }

        bool Emitter::exprReadsPtr(int idx, const std::string& ptr) {
            std::vector<int> stack{idx};
            int guard = 0;
            while (!stack.empty()) {
                const int i = stack.back(); stack.pop_back();
                if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 512) return true;
                const Expr& e = pf->exprs[(size_t)i];
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrOfName(e) == ptr) return true;
                if (e.a >= 0) stack.push_back(e.a);
                if (e.b >= 0) stack.push_back(e.b);
                for (const int a : e.args) stack.push_back(a);
            }
            return false;
        }

        void Emitter::writebackT(const Expr& e, const TVal& v) {
            if (e.a < 0 || e.a >= (int)pf->exprs.size()) return;
            const Expr& le = pf->exprs[(size_t)e.a];
            if (le.bindKind == VarBinding::LiteralGlobal) return;  // 池格不写回：↑/←←← 结果只作临时值（其后用该变量由检查器报错）
            if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex) {
                const std::string ptr = addrOfName(le);
                if (!ptr.empty()) {
                    CellInfo info = infoForPtr(ptr);
                    if (info.native()) { storeTyped(ptr, v, info, e.a); return; }
                }
            }
            storeToExpr(e.a, dynGone<std::string>("packToDyn"));
        }

        std::string Emitter::emitArrowSeg(int idx) {
            const Expr& e = pf->exprs[(size_t)idx];
            // 单个 ↑ 且两侧为字面量时编译期折叠（02 篇字符串 ↑：接字符串=拼接、接整数=再追加 cnt 份，
            // 无右侧=自重复一份、空串成一个空格）；负计数得空串，与 rt.repeat/rt.inc1 一致。
            if (e.arrowRun == "\xE2\x86\x91") {
                std::string base;
                if (literalStringOf(e.a, base)) {
                    if (e.b >= 0) {
                        long long n = 0;
                        if (literalInt64Of(e.b, n)) {
                            const __int128 copies = (__int128)n + 1;
                            const __int128 tot = copies <= 0 ? 0 : (__int128)base.size() * copies;
                            if (tot <= (__int128)kFoldStrMax) {
                                std::string out;
                                out.reserve((size_t)tot);
                                for (__int128 i = 0; i < copies; ++i) out += base;
                                return foldedStringConst(out);
                            }
                        } else {
                            std::string rhs;
                            if (literalStringOf(e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax)
                                return foldedStringConst(base + rhs);
                        }
                    } else {
                        return foldedStringConst(base.empty() ? std::string(" ") : base + base);
                    }
                }
            }
            std::string cur = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
            struct Grp { bool up; int k; };
            std::vector<Grp> groups;
            for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                const bool up = (b2 == 0x86 && b3 == 0x91);
                if (!groups.empty() && groups.back().up == up) groups.back().k++;
                else groups.push_back({up, 1});
            }
            const bool hasRight = e.b >= 0;
            // 数值箭头静态单成员直算：与 Binary 快路径同口径（↑ 加、↓ 减、↑↑ 乘、
            // 无右操作数加/减 1），免 rt.binop/rt.inc1 标签分派；↓↓ 结果恒 float，
            // 其后组按 float 口径续算；异型/未知组回退通用路径，语义不变。
            bool curInt = e.a >= 0 && isInt64TypeSet(e.a);
            bool curFloat = e.a >= 0 && isFloat64TypeSet(e.a);
            bool curString = e.a >= 0 && isStringTypeSet(e.a);
            const bool rightInt = hasRight && isInt64TypeSet(e.b);
            const bool rightFloat = hasRight && isFloat64TypeSet(e.b);
            const bool rightString = hasRight && isStringTypeSet(e.b);
            const std::string oneIntTxt = dynGone<std::string>("intConstText");
            const std::string oneFloatTxt = "{ i64 4, i64 0, i64 0, double 1.000000e+00, ptr null, i64 0 }";
            const bool leftWriteable = e.a >= 0 && e.a < (int)pf->exprs.size() &&
                (pf->exprs[(size_t)e.a].kind == ExprKind::Name ||
                 pf->exprs[(size_t)e.a].kind == ExprKind::DotIndex ||
                 pf->exprs[(size_t)e.a].kind == ExprKind::Index);
            for (const Grp& g : groups) {
                // 每一步重读右边变量（01 篇）：右边与左边同名时须见上一步写回结果，
                // 故右边逐步重发、左变量逐步写回（a↓↑a：5-5=0 后读到的右边是 0）
                const std::string right = hasRight ? emitValue(e.b) : std::string();
                if (!hasRight) {
                    if (g.k == 1) {
                        if (curInt) cur = dynGone<std::string>("fastIntBinop");
                        else if (curFloat) cur = dynGone<std::string>("fastFloatBinop");
                        else if (g.up && curString) cur = fastStringSelfRepeat(cur);
                        else if (g.up) cur = dynGone<std::string>("freshRt");
                        else cur = binopCall(1, cur, oneIntTxt);
                    }
                } else if (g.up) {
                    if (g.k == 1) {
                        if (curInt && rightInt) cur = dynGone<std::string>("fastIntBinop");
                        else if (curFloat && rightFloat) cur = dynGone<std::string>("fastFloatBinop");
                        else if (curString && rightInt) cur = fastStringRepeat(cur, right, true);
                        else if (curString && rightString) cur = fastStringConcat(cur, right);
                        else { cur = binopCall(0, cur, right); curString = false; }
                    }
                    else if (g.k == 2) cur = (curInt && rightInt) ? dynGone<std::string>("fastIntBinop") : (curFloat && rightFloat) ? dynGone<std::string>("fastFloatBinop") : binopCall(2, cur, right);
                    else if (g.k == 3) { cur = binopCall(6, cur, right); curString = false; }
                    else { cur = dynGone<std::string>("callRt"); curInt = curFloat = false; }
                } else {
                    if (g.k == 1) cur = (curInt && rightInt) ? dynGone<std::string>("fastIntBinop") : (curFloat && rightFloat) ? dynGone<std::string>("fastFloatBinop") : binopCall(1, cur, right);
                    else if (g.k == 2) {
                        cur = (curFloat && rightFloat) ? dynGone<std::string>("fastFloatBinop") : binopCall(4, cur, right);
                        curInt = false; curFloat = true;   // ↓↓ 结果恒 float-64（01 篇）
                    }
                    else if (g.k == 3) { cur = dynGone<std::string>("callRt"); curInt = curFloat = false; }
                    else { cur = dynGone<std::string>("callRt"); curInt = curFloat = false; }
                }
                if (leftWriteable && pf->exprs[(size_t)e.a].bindKind != VarBinding::LiteralGlobal) storeToExpr(e.a, cur);
            }
            return cur;
        }

        std::string Emitter::addrOfArg(int idx) {
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                const std::string p = addrOfName(e);
                if (!p.empty()) return p;
            }
            if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                const std::string baseV = emitValue(e.a);
                const std::string idxV = emitValue(e.b);
                const std::string ta = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string pa = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string la = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string Ltub = freshLabel(), Loth = freshLabel(), Ljoin = freshLabel();
                const std::string eq7 = fresh();
                line(eq7 + " = icmp eq i64 " + ta + ", 7");
                brIf(eq7, Ltub, Loth);
                block(Ltub);
                const std::string adj = idxRaw(idxV);
                const std::string ep = fresh();
                dynGone<void>("dyn-line-emit");
                br(Ljoin);
                block(Loth);
                const std::string tmp = fresh();
                dynGone<void>("dyn-line-emit");
                const std::string iv2 = dynGone<std::string>("callRt");
                storeTo(tmp, iv2);
                br(Ljoin);
                block(Ljoin);
                const std::string res = fresh();
                line(res + " = phi ptr [ " + ep + ", %" + Ltub + " ], [ " + tmp + ", %" + Loth + " ]");
                return res;
            }
            const std::string v = emitValue(idx);
            const std::string tmp = fresh();
            dynGone<void>("dyn-line-emit");
            storeTo(tmp, v);
            return tmp;
        }

        std::string Emitter::emitForeignDefault(int targetFile, int exprIdx) {
            const ParsedFile* savePf = pf;
            const int saveFid = fileId;
            pf = &sys->file(sys->filePaths()[(size_t)targetFile]).parsed;
            fileId = targetFile;
            std::string v = emitValue(exprIdx);
            pf = savePf;
            fileId = saveFid;
            return v;
        }

        Emitter::TVal Emitter::emitForeignDefaultT(int targetFile, int exprIdx) {
            const ParsedFile* savePf = pf;
            const int saveFid = fileId;
            pf = &sys->file(sys->filePaths()[(size_t)targetFile]).parsed;
            fileId = targetFile;
            TVal v = emitValueT(exprIdx);
            pf = savePf;
            fileId = saveFid;
            return v;
        }

        bool Emitter::inlineParamOf(const Expr& e, TVal& out) const {
            if (inlineStack.empty() || e.kind != ExprKind::Name || e.bindKind != VarBinding::Param) return false;
            const InlineFrame& fr = inlineStack.back();
            if (e.encFunc != fr.enc) return false;
            const auto it = fr.params.find(e.bindParam);
            if (it == fr.params.end()) return false;
            out = it->second;
            return true;
        }

        // 参数代入内联资格（窄口径）：顶层、无输出参数、无局部/专有变量、参数不被写且不作实参、
        // 体内无已解析用户调用、无嵌套定义/捕获、调用图无环、带值返回语句不在内
        bool Emitter::inlineEligible(int fi) {
            const long long cacheKey = ((long long)fileId << 32) | (unsigned int)fi;
            const auto cit = inlineEligCache.find(cacheKey);
            if (cit != inlineEligCache.end()) return cit->second != 0;
            bool ok = false;
            const auto done = [&]() {
                inlineEligCache[cacheKey] = ok ? 1 : 0;
                return ok;
            };
            if (!pf || fi < 0 || fi >= (int)pf->functions.size()) return done();
            const FunctionDecl& fn = pf->functions[(size_t)fi];
            if (fn.parentFunc >= 0 || fn.bodyBegin < 0) return done();
            {   // 空体/纯声明体不内联：init 调用序等可观察形态保留普通调用
                bool hasExec = false;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf->stmts.size(); ++si) {
                    const Stmt& s = pf->stmts[(size_t)si];
                    if (s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) continue;
                    hasExec = true;
                    break;
                }
                if (!hasExec) return done();
            }
            const int np = (int)fn.params.size();
            for (const FuncParam& pm : fn.params)
                if (pm.output) return done();
            for (const FuncParam& pm : fn.params)
                if (pm.paramFuncValue) return done();  // 函数值参数不走参数代入内联（地址/常量化均由普通调用路径处理）
            for (const FunctionDecl& f2 : pf->functions)
                if (f2.parentFunc == fi) return done();
            {
                const long long sigKey = ((long long)fileId << 32) | (unsigned int)fi;
                const auto itc = capturesByKey.find(sigKey);
                if (itc != capturesByKey.end() && !itc->second.empty()) return done();
            }
            {
                std::vector<std::vector<int>> adj(pf->functions.size());
                for (const CallSite& cs : pf->calls)
                    if (cs.enclosingFunc >= 0 && cs.targetFile == fileId && cs.targetFunc >= 0 &&
                        cs.targetFunc < (int)pf->functions.size())
                        adj[(size_t)cs.enclosingFunc].push_back(cs.targetFunc);
                std::vector<char> seen(pf->functions.size(), 0);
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
                while (idx >= 0 && idx < (int)pf->exprs.size() && ++guard <= 64) {
                    const Expr& ex = pf->exprs[(size_t)idx];
                    if (ex.kind == ExprKind::Index || ex.kind == ExprKind::DotIndex) { idx = ex.a; continue; }
                    return idx;
                }
                return -1;
            };
            const auto isParamName = [&](int idx) {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const Expr& ex = pf->exprs[(size_t)idx];
                return ex.kind == ExprKind::Name && ex.bindKind == VarBinding::Param && ex.encFunc == fi;
            };
            std::vector<int> paramDeclCnt((size_t)np, 0);
            for (const VarStmt& vs : pf->variables) {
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
            for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf->stmts.size(); ++si) {
                const Stmt& s = pf->stmts[(size_t)si];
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
                    if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                    const Expr& ex = pf->exprs[(size_t)i];
                    if (isParamName(i)) return true;
                    if (ex.a >= 0) stack.push_back(ex.a);
                    if (ex.b >= 0) stack.push_back(ex.b);
                    for (const int a : ex.args) stack.push_back(a);
                }
                return false;
            };
            for (int ei = 0; ei < (int)pf->exprs.size(); ++ei) {
                const Expr& ex = pf->exprs[(size_t)ei];
                if (ex.encFunc != fi) continue;
                if (ex.bindKind == VarBinding::PrivateGlobal) return done();
                if (isLocalish(ex.bindKind) && ex.bindOwnerFunc >= 0 && ex.bindOwnerFunc != fi) return done();
                if (ex.kind == ExprKind::Assign && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::ArrowSeg && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::DotIndex && isParamName(rootIdxOf(ex.a))) return done();
                if (ex.kind == ExprKind::Call) {
                    if (ex.callSite >= 0 && ex.callSite < (int)pf->calls.size() &&
                        pf->calls[(size_t)ex.callSite].targetFunc >= 0)
                        return done();
                    if (ex.callSite >= 0 && ex.callSite < (int)pf->calls.size() &&
                        pf->calls[(size_t)ex.callSite].viaFuncStored)
                        return done();  // 存储形态槽位调用依赖本帧槽位，不内联
                    for (const int ai : ex.args)
                        if (subtreeHasParamName(ai)) return done();
                }
            }
            ok = true;
            return done();
        }

        // 参数代入内联发射：实参先求值一次，函数体在被调帧下直接发射，形参读取实参寄存器值
        bool Emitter::tryEmitInlineCall(const Expr& e, int eidx) {
            if (!pf || e.callSite < 0 || e.callSite >= (int)pf->calls.size()) return false;
            const CallSite& cs = pf->calls[(size_t)e.callSite];
            if (cs.targetFunc < 0 || cs.targetFile != fileId) return false;
            const int fi = cs.targetFunc;
            if (fi < 0 || fi >= (int)pf->functions.size()) return false;
            if ((int)inlineStack.size() >= 3) return false;
            for (const InlineFrame& fr : inlineStack)
                if (fr.enc == fi) return false;
            if (!inlineEligible(fi)) return false;
            const FunctionDecl& fn = pf->functions[(size_t)fi];
            const int np = (int)fn.params.size();
            // 实参纯净性：子树含调用/赋值/箭头时快照求值与普通调用的次序不可等同，回退
            const auto subtreeImpure = [&](int root) {
                std::vector<int> stack{root};
                int guard = 0;
                while (!stack.empty()) {
                    const int i = stack.back();
                    stack.pop_back();
                    if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                    const Expr& ex = pf->exprs[(size_t)i];
                    if (ex.kind == ExprKind::Call || ex.kind == ExprKind::Assign ||
                        ex.kind == ExprKind::ArrowSeg || ex.kind == ExprKind::ArrowChain)
                        return true;
                    if (ex.a >= 0) stack.push_back(ex.a);
                    if (ex.b >= 0) stack.push_back(ex.b);
                    for (const int a : ex.args) stack.push_back(a);
                }
                return false;
            };
            for (const int ai : e.args)
                if (subtreeImpure(ai)) return false;
            // 实参引用的全局名若被函数体直写，快照值与逐点读格不同，回退普通调用
            {
                std::set<std::string> argNames, bodyWNames;
                const auto collectNames = [&](int root) {
                    std::vector<int> stack{root};
                    int guard = 0;
                    while (!stack.empty()) {
                        const int i = stack.back();
                        stack.pop_back();
                        if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 4096) continue;
                        const Expr& ex = pf->exprs[(size_t)i];
                        if (ex.kind == ExprKind::Name && !ex.parts.empty() &&
                            (ex.bindKind == VarBinding::TrueGlobal || ex.bindKind == VarBinding::BlockGlobal ||
                             ex.bindKind == VarBinding::LiteralGlobal))
                            argNames.insert(ex.parts[0]);
                        if (ex.a >= 0) stack.push_back(ex.a);
                        if (ex.b >= 0) stack.push_back(ex.b);
                        for (const int a : ex.args) stack.push_back(a);
                    }
                };
                for (const int ai : e.args) collectNames(ai);
                if (!argNames.empty()) {
                    const auto isGlobalKind = [](VarBinding k) {
                        return k == VarBinding::TrueGlobal || k == VarBinding::BlockGlobal ||
                               k == VarBinding::LiteralGlobal;
                    };
                    for (const VarStmt& vs : pf->variables) {
                        if (vs.enclosingFunc != fi || !isGlobalKind(vs.binding)) continue;
                        if (vs.form == VarForm::Assign || vs.form == VarForm::GlobalAssign ||
                            vs.form == VarForm::ColonEq || vs.form == VarForm::ExternAssign) {
                            const std::string nm = vs.lhsParts.empty() ? vs.name : vs.lhsParts[0];
                            if (!nm.empty()) bodyWNames.insert(nm);
                        }
                    }
                    for (int ei = 0; ei < (int)pf->exprs.size(); ++ei) {
                        const Expr& ex = pf->exprs[(size_t)ei];
                        if (ex.encFunc != fi) continue;
                        if ((ex.kind == ExprKind::Assign || ex.kind == ExprKind::ArrowSeg) &&
                            ex.a >= 0 && ex.a < (int)pf->exprs.size()) {
                            const Expr& tgt = pf->exprs[(size_t)ex.a];
                            if (tgt.kind == ExprKind::Name && !tgt.parts.empty() && isGlobalKind(tgt.bindKind))
                                bodyWNames.insert(tgt.parts[0]);
                        }
                    }
                    for (const std::string& nm : argNames)
                        if (bodyWNames.count(nm)) return false;
                }
            }
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> argUsed(e.args.size(), 0);
            for (size_t j = 0; j < e.args.size(); ++j) {
                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                if (pi >= 0 && pi < np && !fn.params[(size_t)pi].output) {
                    argUsed[j] = 1;
                    argExprOfParam[(size_t)pi] = e.args[j];
                }
            }
            InlineFrame fr;
            fr.enc = fi;
            for (size_t j = 0; j < e.args.size(); ++j)
                if (!argUsed[j]) (void)emitValueT(e.args[j]);
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                TVal v;
                if (argExprOfParam[(size_t)i] >= 0) v = emitValueT(argExprOfParam[(size_t)i]);
                else if (pm.hasDefault && pm.defaultExpr >= 0) v = emitForeignDefaultT(fileId, pm.defaultExpr);
                else v = makeNoneT();
                fr.params[i] = v;
            }
            const int savedEnc = curEnc;
            const std::string savedRet = retLabel;
            std::vector<CellInfo> savedSlotInfo = curSlotInfo;
            std::vector<std::string> savedSlotPtr = slotPtr;
            const CellFacts savedFacts = snapFacts();
            const std::string endLabel = freshLabel();
            inlineStack.push_back(fr);
            curEnc = fi;
            retLabel = endLabel;
            curSlotInfo.assign((size_t)np, CellInfo{});
            slotPtr.assign((size_t)np, "");
            for (int i = 0; i < np; ++i) {
                const std::string sk = std::to_string(fileId) + ":" + std::to_string(fi) + ":" + std::to_string(i);
                const auto sit = slotInfoByKey.find(sk);
                if (sit != slotInfoByKey.end()) curSlotInfo[(size_t)i] = sit->second;
            }
            for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)stmtDone.size(); ++si)
                stmtDone[(size_t)si] = 0;
            emitStmtRange(fn.bodyBegin, fn.bodyEnd);
            line("br label %" + endLabel);
            block(endLabel);
            inlineStack.pop_back();
            curEnc = savedEnc;
            retLabel = savedRet;
            curSlotInfo = std::move(savedSlotInfo);
            slotPtr = std::move(savedSlotPtr);
            {
                CellFacts cur = snapFacts();
                restoreFacts(mergeFacts(savedFacts, cur));
            }
            return true;
        }

        Emitter::TVal Emitter::emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            if (e.foldedBasic) {
                std::string sym;
                if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                    sym = litSymFor(fileId, 'e', eidx, e.textValue, e.basicKind == BasicKind::Bytes);
                for (const int ai : e.args) (void)emitValueT(ai);
                return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
            }
            const std::string last = e.parts.empty() ? std::string() : e.parts.back();
            const bool single = e.parts.size() == 1;
            std::string canon;
            if (single && isConversionCallName(last, canon))
                return emitConversionCallT(e, canon);
            if (single && isExprBuiltinName(last))
                return emitBuiltinCallT(e, last);
            // 参数代入内联：结果为 none 的语句位调用走代入发射（其余回退普通调用）
            if (outPtrs == nullptr && singleTypeOf(eidx) == "none" && tryEmitInlineCall(e, eidx))
                return makeNoneT();
            return emitUserCallT(e, eidx, outPtrs);
        }

        // 转换调用（int/float/str/hex-*/binary-*/base-*）：原生快路径或带类型戳的运行时转换
        Emitter::TVal Emitter::emitConversionCallT(const Expr& e, const std::string& canon) {
            std::vector<TVal> av2;
            for (const int ai : e.args) av2.push_back(emitValueT(ai));
            TVal v = av2.empty() ? makeNoneT() : av2[0];
            const CellInfo tinfo = infoForType(canon);
            if (tinfo.native() && isPlainNativeType(normalizeTypeName(canon)) && !v.isDyn()) {
                const TKind vc = parseTypeName(v.typeName).kind;
                if (vc == TKind::Int || vc == TKind::Float || vc == TKind::Bool || vc == TKind::None)
                    return convertNativeToInfo(v, tinfo);
            }
            const long long ccode = typeCodeOf(canon);
            const auto stampCode = [&](const std::string& r) -> std::string {
                if (ccode == 0) return r;
                const std::string r2 = fresh();
                dynGone<void>("dyn-line-emit");
                return r2;
            };
            const std::string dv = dynGone<std::string>("packToDyn");
            if (canon.rfind("hex-", 0) == 0) return dynGone<TVal>("makeDynT");
            if (canon.rfind("binary-", 0) == 0) return dynGone<TVal>("makeDynT");
            if (canon.rfind("base-", 0) == 0) {
                const size_t d = canon.find('-', 5);
                long long base = 10;
                if (d != std::string::npos && d > 5) base = std::atoll(canon.substr(5, d - 5).c_str());
                return dynGone<TVal>("makeDynT");
            }
            if (canon.find("float") != std::string::npos) return dynGone<TVal>("makeDynT");
            return dynGone<TVal>("makeDynT");
        }

        // 表达式层内建（str/type/len/number/bytes/bool/chr/ord/hex/bin/frombase/tobase/random/getaddress/address）
        Emitter::TVal Emitter::emitBuiltinCallT(const Expr& e, const std::string& last) {
            if (last == "ord" && !e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                const Expr& ae = pf->exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0 && isStringTypeSet(ae.a) && isInt64TypeSet(ae.b)) {
                    TVal bv = emitValueT(ae.a);
                    TVal iv = emitValueT(ae.b);
                    std::string pa, la2, ka;
                    const std::string iraw = int64OfT(iv, ae.b);
                    if (!iraw.empty() && strFieldsOf(bv, ae.a, pa, la2, ka)) {
                        const std::string ep = fresh(), byte = fresh(), bz = fresh(), lt = fresh();
                        line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                        line(byte + " = load i8, ptr " + ep);
                        line(bz + " = zext i8 " + byte + " to i64");
                        line(lt + " = icmp ult i64 " + bz + ", 128");
                        const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                        brIf(lt, Lfast, Lslow);
                        block(Lfast);
                        const std::string predF = curBlock;
                        br(Ljoin);
                        block(Lslow);
                        const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
                        dynGone<void>("dyn-line-emit");
                        dynGone<void>("dyn-line-emit");
                        dynGone<void>("dyn-line-emit");
                        const std::string rs = dynGone<std::string>("callRt");
                        const std::string rlo = dynGone<std::string>("dynField");
                        const std::string predS = curBlock;
                        br(Ljoin);
                        block(Ljoin);
                        const std::string res = fresh();
                        line(res + " = phi i64 [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                        return makeNativeT(infoForType("int-64"), res);
                    }
                    return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
                }
            }
            std::vector<TVal> av;
            for (const int ai : e.args) av.push_back(emitValueT(ai));
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : makeNoneT();
            };
            const auto Adyn = [&](size_t i) -> std::string { return dynGone<std::string>("packToDyn"); };
            const int ai0 = e.args.empty() ? -1 : e.args[0];
            if (last == "str") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Str) return A(0);
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "type") {
                if (ai0 >= 0 && ai0 < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)ai0];
                    if (ae.kind == ExprKind::Name && ae.bindModule) {
                        const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, "module", false);
                        return makeLiteralT(BasicKind::String, "", 0.0, false, "module", sym, "string");
                    }
                    if (ae.typeSet.size() == 1) {
                        const std::string& tn = ae.typeSet[0];
                        // 系统常量区已有整串类型名时直用系统符号（零新增池字节，禁止再池一份同名重复字面量）；
                        // 其余类型名（int-32/bigint-N 等）仍按既有口径入用户池
                        std::string sym;
                        if (tn == "none") sym = ".rp.s.none";
                        else if (tn == "bool") sym = ".rp.s.tn.bool";
                        else if (tn == "int-64") sym = ".rp.s.tn.int";
                        else if (tn == "float-64") sym = ".rp.s.tn.float";
                        else if (tn == "string") sym = ".rp.s.tn.string";
                        else if (tn == "bytes") sym = ".rp.s.tn.bytes";
                        else if (tn == "tuple") sym = ".rp.s.tn.tuple";
                        else if (tn == "bigint") sym = ".rp.s.tn.bigint";
                        else if (tn == "bigfloat") sym = ".rp.s.tn.bigfloat";
                        else sym = litSymFor(fileId, 't', litGlobalCtr++, tn, false);
                        return makeLiteralT(BasicKind::String, "", 0.0, false, tn, sym, "string");
                    }
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "len") {
                std::string p, len, k, off;
                if (strFieldsOf(A(0), ai0, p, len, k) && !len.empty())
                    return makeNativeT(infoForType("int-64"), len);
                if (bytesFieldsOf(A(0), ai0, p, off, len) && !len.empty())
                    return makeNativeT(infoForType("int-64"), len);
                if (isInt64TypeSet(ai0) || isFloat64TypeSet(ai0)) return makeNativeT(infoForType("int-64"), "0");
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
            }
            if (last == "number") return dynGone<TVal>("makeDynT");
            if (last == "bytes") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Bytes) return A(0);
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("bytes"));
            }
            if (last == "bool") {
                const std::string c = truthyT(A(0), ai0);
                if (!c.empty()) return makeBoolT(c);
                return dynGone<TVal>("makeDynT");
            }
            if (last == "chr") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "ord") {
                std::string p, len, k;
                if (strFieldsOf(A(0), ai0, p, len, k)) {
                    const CellInfo rinfo = infoForType("int-64");
                    const std::string emp = fresh(), Lzero = freshLabel(), Lgo = freshLabel();
                    const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                    line(emp + " = icmp eq i64 " + len + ", 0");
                    brIf(emp, Lzero, Lgo);
                    block(Lzero);
                    br(Ljoin);
                    block(Lgo);
                    const std::string byte = fresh(), bz = fresh(), lt = fresh();
                    line(byte + " = load i8, ptr " + p);
                    line(bz + " = zext i8 " + byte + " to i64");
                    line(lt + " = icmp ult i64 " + bz + ", 128");
                    brIf(lt, Lfast, Lslow);
                    block(Lfast);
                    const std::string predF = curBlock;
                    br(Ljoin);
                    block(Lslow);
                    const std::string rs = dynGone<std::string>("callRt");
                    const std::string rlo = dynGone<std::string>("dynField");
                    const std::string predS = curBlock;
                    br(Ljoin);
                    block(Ljoin);
                    const std::string res = fresh();
                    line(res + " = phi i64 [ 0, %" + Lzero + " ], [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                    return makeNativeT(rinfo, res);
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
            }
            if (last == "hex") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "bin") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "frombase") {
                std::string b64 = "10";
                std::string codeDyn;
                if (av.size() > 1) {
                    const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                    if (!b1.empty()) {
                        b64 = b1;
                        codeDyn = fresh();
                        line(codeDyn + " = or i64 " + b64 + ", 16384");
                    } else {
                        b64 = dynGone<std::string>("dynField");
                        codeDyn = fresh();
                        line(codeDyn + " = or i64 " + b64 + ", 16384");
                    }
                }
                const std::string r = dynGone<std::string>("callRt");
                if (codeDyn.empty()) {
                    const std::string r2 = fresh();
                    dynGone<void>("dyn-line-emit");
                    return dynGone<TVal>("makeDynT");
                }
                const std::string r2 = fresh();
                dynGone<void>("dyn-line-emit");
                return dynGone<TVal>("makeDynT");
            }
            if (last == "tobase") {
                std::string b64 = "10";
                if (av.size() > 1) {
                    const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                    b64 = b1.empty() ? dynGone<std::string>("dynField") : b1;
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "random") {
                if (av.empty()) return dynGone<TVal>("makeDynT");
                // wyhash 步（用户定版）：种子+常数（1 加）→ 128 位乘法（mul）→ 高低折叠异或 → 界归约（urem）。
                // 无栈无堆无静态存储：种子取运行期 time() 的寄存器返回，状态不持久化，逐调用独立求值。
                long long bound = 0;
                if (e.args.size() == 1 && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                    const Expr& be = pf->exprs[(size_t)e.args[0]];
                    if (be.kind == ExprKind::Literal && be.basicKind == BasicKind::Int) {
                        uint64_t lo = 0, hi = 0;
                        if (splitI128Text(be.intText, lo, hi) && hi == 0 && lo > 0 && lo <= 0x7fffffffffffffffULL)
                            bound = (long long)lo;
                    }
                }
                if (bound <= 0) return dynGone<TVal>("makeDynT");  // 非字面量界：待后续逐例重写
                const std::string sd = fresh();
                line(sd + " = call i64 @time(ptr null)");
                const std::string s1 = fresh();
                line(s1 + " = add i64 " + sd + ", -6884282663029611473");  // 0xA0761D6478BD642F（加法常数）
                const std::string e1 = fresh();
                line(e1 + " = zext i64 " + s1 + " to i128");
                const std::string pr = fresh();
                line(pr + " = mul i128 " + e1 + ", 16646288086500911323");  // 0xE7037ED1A0B428DB（乘法常数）
                const std::string hp = fresh();
                line(hp + " = lshr i128 " + pr + ", 64");
                const std::string hi64 = fresh();
                line(hi64 + " = trunc i128 " + hp + " to i64");
                const std::string lo64 = fresh();
                line(lo64 + " = trunc i128 " + pr + " to i64");
                const std::string xr = fresh();
                line(xr + " = xor i64 " + hi64 + ", " + lo64);
                const std::string m = fresh();
                line(m + " = urem i64 " + xr + ", " + std::to_string(bound));
                TVal tv = makeNativeT(infoForType("int-64"), m);
                tv.modBound = bound;
                return tv;
            }
            if (last == "getaddress") {
                // 取单元地址：只是普通地址值（i64 记号），不穿透；穿透只经 address(...) 绑定（第 8 篇）。
                // 操作数为临时表达式（转换结果等）时无单元可指，取其已求值的值——
                // address(getaddress(临时)) 按普通变量格处理（临时值逃逸到绑定变量自身存储）
                std::string ptr;
                if (ai0 >= 0 && ai0 < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)ai0];
                    if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) ptr = addrOfName(ae);
                    else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String)
                        ptr = "@" + litSymFor(fileId, 'a', litGlobalCtr++, ae.textValue, false);
                    else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Bytes)
                        ptr = "@" + litSymFor(fileId, 'a', litGlobalCtr++, ae.textValue, true);
                }
                if (!ptr.empty()) {
                    const std::string tok = fresh();
                    line(tok + " = ptrtoint ptr " + ptr + " to i64");
                    return makeNativeT(infoForType("int-64"), tok);
                }
                if (!av.empty()) return A(0);
                return makeNoneT();
            }
            if (last == "address") {
                // 地址值原样返回；绑定穿透在变量绑定层完成（address(getaddress(目标)) 与目标同格）
                if (!av.empty()) return A(0);
                return makeNoneT();
            }
            return makeNoneT();
        }

        // 用户函数调用：出参指针解析、实参绑定、原生 ABI/别名传参、返回值物化
        Emitter::TVal Emitter::funcPtrConstT(int targetFile, int targetFunc) {
            const FunctionDecl& fn = functionAt(*sys, targetFile, targetFunc);
            ensureFnDeclare(symOf(targetFile, targetFunc), fn);
            const std::string t0 = fresh(), t1 = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::funcArgValueT(const Expr& ae, const FuncParam& pm) {
            if (pm.paramFuncConstFile >= 0) return dynGone<TVal>("makeDynT");  // 常量化参数：不传跳转地址
            if (ae.funcRefFile >= 0) return funcPtrConstT(ae.funcRefFile, ae.funcRefFunc);
            if (ae.funcSlotStored) return dynGone<TVal>("makeDynT");  // 来源槽存储形态：地址已在格内
            return funcPtrConstT(ae.funcSlotConstFile, ae.funcSlotConstFunc);
        }

        Emitter::TVal Emitter::emitViaFuncStoredCall(const Expr& e, const CallSite& cs, std::vector<std::string>* outPtrs) {
            const auto& cand0 = cs.viaFuncCands[0];
            const FunctionDecl& fn = functionAt(*sys, cand0.first, cand0.second);
            const std::string sym = symOf(cand0.first, cand0.second);
            ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cand0.first << 32) | (unsigned int)cand0.second;
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, &cs, sigKey, false, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            const std::string sig = buildUserCallSig(e, fn, sigKey, false, paramArgT, argExprOfParam, paramPtr);
            // 间接调用：从槽位格读出跳转地址，类型串为候选统一签名（分析器已验形态一致、无缺省、无捕获）
            std::string cellPtr;
            if (cs.viaFuncParamIdx >= 0) {
                cellPtr = ptrOfLocalish(cs.viaFuncParamFunc, cs.viaFuncParamIdx);
            } else {
                const ParsedFile& vpf = sys->file(sys->filePaths()[(size_t)cs.viaFuncVarFile]).parsed;
                const VarStmt& vs = vpf.variables[(size_t)cs.viaFuncVarIdx];
                if (isLocalish(vs.binding)) {
                    cellPtr = ptrOfLocalish(vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, vs.slot);
                } else {
                    const std::string& nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                    const int cf = vs.binding == VarBinding::PrivateGlobal ? cs.viaFuncVarFile : vs.cellFile;
                    cellPtr = cellOf(vs.binding, vs.cellScope, cf, vs.cellBlock, nm,
                                     vs.binding == VarBinding::PrivateGlobal && vs.ownerFunc >= 0 ? vs.ownerFunc
                                                                                                   : vs.enclosingFunc);
                }
            }
            const std::string val = dynGone<std::string>("loadFrom");
            const std::string fp = extractField(dynGone<std::string>("extractField-dyn"), val, 4);
            std::string tys;
            for (int i = 0; i < np; ++i) {
                if (i) tys += ", ";
                tys += fn.params[(size_t)i].output ? "ptr" : dynGone<std::string>("sig-types-dyn");
            }
            line("call void (" + tys + ") " + fp + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, false, paramPtr, outPtrs);
        }

        Emitter::TVal Emitter::emitUserCallT(const Expr& e, int /*eidx*/, std::vector<std::string>* outPtrs) {
            const CallSite* cs = (e.callSite >= 0 && e.callSite < (int)pf->calls.size())
                ? &pf->calls[(size_t)e.callSite] : nullptr;
            if (cs && cs->viaFuncStored) return emitViaFuncStoredCall(e, *cs, outPtrs);
            if (!cs || cs->targetFunc < 0 || cs->targetFile < 0) {
                for (const int ai : e.args) (void)emitValueT(ai);
                return makeNoneT();
            }
            const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
            const std::string sym = symOf(cs->targetFile, cs->targetFunc);
            ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cs->targetFile << 32) | (unsigned int)cs->targetFunc;
            const bool nativeAbi = sigNativeAbiFor(sym, fn);
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, cs, sigKey, nativeAbi, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            const std::string sig = buildUserCallSig(e, fn, sigKey, nativeAbi, paramArgT, argExprOfParam, paramPtr);
            line("call void @" + sym + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, nativeAbi, paramPtr, outPtrs);
        }

        std::string Emitter::resolveUserOutPtr(int aidx, const CellInfo& oi, bool nativeAbi) {
            const Expr& ae = pf->exprs[(size_t)aidx];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string pp = addrOfName(ae);
                if (!pp.empty()) return pp;
            }
            if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                const Expr& base = pf->exprs[(size_t)ae.a];
                if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                    const std::string bp = addrOfName(base);
                    if (!bp.empty()) {
                        CellInfo binfo = infoForPtr(bp);
                        if (binfo.kind == CellKind::Tuple) {
                            TVal it = emitValueT(ae.b);
                            const std::string iraw = int64OfT(it, ae.b);
                            if (!iraw.empty()) {
                                const int n = (int)binfo.shape.elemTypes.size();
                                const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                line(neg + " = icmp slt i64 " + iraw + ", 0");
                                line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                                line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                std::string sel;
                                for (int i = 0; i < n; ++i) {
                                    const std::string ep = fresh();
                                    line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                    if (sel.empty()) { sel = ep; continue; }
                                    const std::string c = fresh(), s2 = fresh();
                                    line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                    line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                    sel = s2;
                                }
                                if (!sel.empty()) return sel;
                            }
                        }
                    }
                }
            }
            if (nativeAbi || oi.native()) {
                TVal v = emitValueT(aidx);
                const std::string tmp = fresh();
                const std::string ty = tyForInfo(oi);
                line(tmp + " = alloca " + ty);
                line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                storeTyped(tmp, v, oi, aidx);
                return tmp;
            }
            return addrOfArg(aidx);
        }

        void Emitter::bindUserCallArgs(const Expr& e, const FunctionDecl& fn, const CallSite* cs, long long sigKey, bool nativeAbi,
                                       std::vector<TVal>& paramArgT, std::vector<int>& argExprOfParam, std::vector<char>& hasArgT,
                                       std::vector<std::string>& paramPtr, std::vector<char>& argUsed) {
            const int np = (int)fn.params.size();
            const auto resolveOut = [&](int aidx, const CellInfo& oi) -> std::string {
                const Expr& ae = pf->exprs[(size_t)aidx];
                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                    const std::string pp = addrOfName(ae);
                    if (!pp.empty()) return pp;
                }
                if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                    const Expr& base = pf->exprs[(size_t)ae.a];
                    if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                        const std::string bp = addrOfName(base);
                        if (!bp.empty()) {
                            CellInfo binfo = infoForPtr(bp);
                            if (binfo.kind == CellKind::Tuple) {
                                TVal it = emitValueT(ae.b);
                                const std::string iraw = int64OfT(it, ae.b);
                                if (!iraw.empty()) {
                                    const int n = (int)binfo.shape.elemTypes.size();
                                    const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                    line(neg + " = icmp slt i64 " + iraw + ", 0");
                                    line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                                    line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                    std::string sel;
                                    for (int i = 0; i < n; ++i) {
                                        const std::string ep = fresh();
                                        line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                        if (sel.empty()) { sel = ep; continue; }
                                        const std::string c = fresh(), s2 = fresh();
                                        line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                        line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                        sel = s2;
                                    }
                                    if (!sel.empty()) return sel;
                                }
                            }
                        }
                    }
                }
                if (nativeAbi || oi.native()) {
                    TVal v = emitValueT(aidx);
                    const std::string tmp = fresh();
                    const std::string ty = tyForInfo(oi);
                    line(tmp + " = alloca " + ty);
                    line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                    storeTyped(tmp, v, oi, aidx);
                    return tmp;
                }
                return addrOfArg(aidx);
            };
            for (size_t j = 0; j < e.args.size(); ++j) {
                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                if (pi >= 0 && pi < np) {
                    argUsed[j] = 1;
                    if (fn.params[(size_t)pi].output)
                        paramPtr[(size_t)pi] = resolveUserOutPtr(e.args[j], sigInfoOf(sigKey, true, pi), nativeAbi);
                    else {
                        const Expr& ae2 = pf->exprs[(size_t)e.args[j]];
                        // 函数值实参：按目标参数形态传值（常量化参数传零值不存地址；存储形态传 tag+地址）
                        paramArgT[(size_t)pi] = ae2.funcValue ? funcArgValueT(ae2, fn.params[(size_t)pi])
                                                             : emitValueT(e.args[j]);
                        hasArgT[(size_t)pi] = 1;
                        argExprOfParam[(size_t)pi] = e.args[j];
                    }
                }
            }
            for (size_t j = 0; j < e.args.size(); ++j)
                if (!argUsed[j]) (void)emitValueT(e.args[j]);
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                if (pm.output) {
                    if (paramPtr[(size_t)i].empty()) {
                        const CellInfo oi = sigInfoOf(sigKey, true, i);
                        if (nativeAbi || oi.native()) {
                            const std::string tmp = fresh();
                            const std::string ty = tyForInfo(oi);
                            line(tmp + " = alloca " + ty);
                            line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                storeTyped(tmp, emitForeignDefaultT(cs->targetFile, pm.defaultExpr), oi);
                            paramPtr[(size_t)i] = tmp;
                        } else {
                            const std::string tmp = fresh();
                            dynGone<void>("dyn-line-emit");
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                storeTo(tmp, emitForeignDefault(cs->targetFile, pm.defaultExpr));
                            else
                                storeTo(tmp, noneVal());
                            paramPtr[(size_t)i] = tmp;
                        }
                    }
                } else if (!hasArgT[(size_t)i]) {
                    if (pm.hasDefault && pm.defaultExpr >= 0)
                        paramArgT[(size_t)i] = nativeAbi ? emitForeignDefaultT(cs->targetFile, pm.defaultExpr)
                                                         : dynGone<TVal>("makeDynT");
                    else
                        paramArgT[(size_t)i] = makeNoneT();
                    hasArgT[(size_t)i] = 1;
                }
            }
        }

        std::string Emitter::buildUserCallSig(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<TVal>& paramArgT, const std::vector<int>& argExprOfParam,
                                              const std::vector<std::string>& paramPtr) {
            const int np = (int)fn.params.size();
            const auto fsigItC = fnSigByKey.find(sigKey);
            std::string sig;
            for (int i = 0; i < np; ++i) {
                if (i) sig += ", ";
                if (fn.params[(size_t)i].output) sig += "ptr " + paramPtr[(size_t)i];
                else if (fsigItC != fnSigByKey.end() && i < (int)fsigItC->second.inAlias.size() && fsigItC->second.inAlias[(size_t)i]) {
                    // 只读参数别名：名字实参直传原格指针（同种类同内联长才可）；其余落临时格
                    const CellInfo ii = sigInfoOf(sigKey, false, i);
                    std::string pp;
                    const int aei = argExprOfParam[(size_t)i];
                    if (aei >= 0 && aei < (int)pf->exprs.size()) {
                        const Expr& ae = pf->exprs[(size_t)aei];
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) pp = addrOfName(ae);
                    }
                    // 物化参数（写参类）：别名指针只指向本调用的临时格（下方强制构造），
                    // 绝不直传实参格——被调帧写 t 只落临时格，副本语义与无条件写同理。
                    const bool forceTemp = fn.params[(size_t)i].paramOwnMaxLen >= 0;
                    if (forceTemp) pp.clear();
                    if (!pp.empty()) {
                        const CellInfo pi2 = infoForPtr(pp);
                        bool aliasOk = pi2.kind == ii.kind;
                        if (aliasOk && ii.kind == CellKind::Str && ii.inlineTerm) {
                            // 终止符借用：实参格须同宽，或自带 \0 槽且内容宽不超统一宽
                            // （扫描在其实参格终止符处停、界为统一宽）；其余落下方临时格补零。
                            aliasOk = pi2.inlineLen == ii.inlineLen ||
                                      (pi2.inlineTerm && pi2.inlineLen >= 0 && pi2.inlineLen <= ii.inlineLen);
                        } else if (aliasOk && ii.kind == CellKind::Str && ii.inlineLen > 0) {
                            aliasOk = pi2.inlineLen == ii.inlineLen;
                        }
                        if (!aliasOk) pp.clear();
                    }
                    if (pp.empty()) {
                        pp = fresh();
                        const std::string ty = tyForInfo(ii);
                        line(pp + " = alloca " + ty);
                        line("store " + ty + " " + zeroTextForInfo(ii) + ", ptr " + pp);
                        storeTyped(pp, paramArgT[(size_t)i], ii, aei);
                    }
                    sig += "ptr " + pp;
                }
                else if (nativeAbi) {
                    const CellInfo ii = sigInfoOf(sigKey, false, i);
                    TVal cv = convertNativeToInfo(paramArgT[(size_t)i], ii);
                    sig += tyForInfo(ii) + " " + cv.v;
                } else sig += dynGone<std::string>("sig-arg-dyn") + dynGone<std::string>("packToDyn");
            }
            {
                const auto cit = capturesByKey.find(sigKey);
                if (cit != capturesByKey.end())
                    for (const auto& ci : cit->second) {
                        if (!sig.empty()) sig += ", ";
                        sig += "ptr " + captureArgOf(ci, 0);
                    }
            }
            return sig;
        }

        Emitter::TVal Emitter::finishUserCall(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<std::string>& paramPtr, std::vector<std::string>* outPtrs) {
            const int np = (int)fn.params.size();
            for (size_t j = 0; j < e.args.size(); ++j) {
                const Expr& ae = pf->exprs[(size_t)e.args[j]];
                if (ae.movedFrom) {
                    const std::string pp = addrOfName(ae);
                    if (!pp.empty()) storeTo(pp, noneVal());
                }
            }
            std::vector<int> outs;
            for (int i = 0; i < np; ++i) if (fn.params[(size_t)i].output) outs.push_back(i);
            lastCallOutPtrs.clear();
            lastCallOutInfos.clear();
            for (const int oi2 : outs) {
                lastCallOutPtrs.push_back(paramPtr[(size_t)oi2]);
                lastCallOutInfos.push_back(sigInfoOf(sigKey, true, oi2));
            }
            if (outPtrs) *outPtrs = paramPtr;
            if (outs.empty()) return makeNoneT();
            if (outs.size() == 1) {
                const CellInfo oi = sigInfoOf(sigKey, true, outs[0]);
                if (oi.native()) return loadTyped(paramPtr[(size_t)outs[0]], oi);
                return dynGone<TVal>("makeDynT");
            }
            if (nativeAbi) {
                bool allNat = true;
                for (const int oi2 : outs) {
                    const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                    if (!oi.native() || oi.kind == CellKind::Tuple) allNat = false;
                }
                if (allNat) {
                    TupleShape sh;
                    std::vector<TVal> elems;
                    for (const int oi2 : outs) {
                        const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                        sh.elemTypes.push_back(oi.typeName);
                        sh.elemTys.push_back(tyForInfo(oi));
                        elems.push_back(loadTyped(paramPtr[(size_t)oi2], oi));
                    }
                    sh.llvmTy = "{ ";
                    for (size_t i = 0; i < sh.elemTys.size(); ++i) {
                        if (i) sh.llvmTy += ", ";
                        sh.llvmTy += sh.elemTys[i];
                    }
                    sh.llvmTy += " }";
                    return buildTupleT(elems, sh);
                }
            }
            {
                const std::string arr = fresh();
                dynGone<void>("dyn-line-emit");
                for (size_t k = 0; k < outs.size(); ++k) {
                    const int pi = outs[k];
                    const CellInfo oi = sigInfoOf(sigKey, true, pi);
                    std::string dv;
                    if (oi.native()) dv = dynGone<std::string>("packToDyn");
                    else dv = emitStrEscapeCopy(dynGone<std::string>("loadFrom"));
                    const std::string ep = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                }
                return dynGone<TVal>("makeDynT");
            }
        }

        std::string Emitter::emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            TVal t = emitCallT(e, eidx, outPtrs);
            if (t.kind == CellKind::Tuple) return dynGone<std::string>("packToDyn");
            return dynGone<std::string>("packToDyn");
        }

        void Emitter::copyInShadows(const Stmt& s) {
            for (const InitShadowInfo& info : s.initShadows) {
                if (info.shadowRec < 0 || info.shadowRec >= (int)pf->variables.size()) continue;
                const std::string dst = slotAt(pf->variables[(size_t)info.shadowRec].slot);
                std::string v = noneVal();
                if (isLocalish(info.outerKind)) v = dynGone<std::string>("loadFrom");
                else if (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)
                    v = dynGone<std::string>("loadFrom");
                storeTo(dst, v);
                if (infoForPtr(dst).native()) detachFreshForCellLoad(v);
            }
        }

    }  // namespace detail
}  // namespace rp::cli
