#include "CodegenEmitter.h"

// Emitter 方法定义：槽格分类与类型信息（computeKinds 等）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        int Emitter::tyBits(const std::string& ty) {
            if (ty == "i1") return 1;
            if (ty == "i8") return 8;
            if (ty == "i32" || ty == "float") return 32;
            if (ty == "i64" || ty == "double") return 64;
            if (ty == "i128") return 128;
            if (ty == "half") return 16;
            return 0;
        }

        std::string Emitter::llvmTyForType(const std::string& name, const TupleShape& shape) {
            const TInfo ti = parseTypeName(name);
            if (ti.kind == TKind::None) return "i8";
            if (ti.kind == TKind::Bool) return "i1";
            if (ti.kind == TKind::String) return "%rp.Str";
            if (ti.kind == TKind::Bytes) return "%rp.Bytes";
            if (ti.kind == TKind::Tuple) return shape.empty() ? "%rp.Value" : shape.llvmTy;
            if (ti.kind == TKind::Int) return ti.bits <= 32 ? "i32" : ti.bits <= 64 ? "i64" : "i128";
            if (ti.kind == TKind::Float) return ti.bits == 32 && !ti.big ? "float" : "double";
            return "%rp.Value";
        }

        CellKind Emitter::kindForType(const std::string& name) {
            const TInfo ti = parseTypeName(name);
            if (ti.kind == TKind::None) return CellKind::None;
            if (ti.kind == TKind::Bool) return CellKind::Bool;
            if (ti.kind == TKind::String) return CellKind::Str;
            if (ti.kind == TKind::Bytes) return CellKind::Bytes;
            if (ti.kind == TKind::Tuple) return CellKind::Tuple;
            if (ti.kind == TKind::Int) return ti.bits <= 32 ? CellKind::I32 : ti.bits <= 64 ? CellKind::I64 : CellKind::I128;
            if (ti.kind == TKind::Float) return ti.bits == 32 && !ti.big ? CellKind::F32 : CellKind::F64;
            return CellKind::Dyn;
        }

        Emitter::TupleShape Emitter::shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok) {
            TupleShape sh;
            ok = !elemTypes.empty() && elemTypes.size() <= 64;
            if (!ok) return sh;
            sh.elemTypes = elemTypes;
            std::string ty = "{ ";
            for (size_t i = 0; i < elemTypes.size(); ++i) {
                const TInfo ti = parseTypeName(elemTypes[i]);
                if (ti.kind == TKind::Tuple || ti.kind == TKind::Other) { ok = false; return TupleShape{}; }
                const std::string et = llvmTyForType(elemTypes[i], TupleShape{});
                sh.elemTys.push_back(et);
                if (i) ty += ", ";
                ty += et;
            }
            ty += " }";
            sh.llvmTy = ty;
            return sh;
        }

        Emitter::CellInfo Emitter::infoForType(const std::string& nameIn) {
            CellInfo info;
            const std::string name = normalizeTypeName(nameIn);
            const TInfo ti = parseTypeName(name);
            if (ti.kind == TKind::Other || ti.kind == TKind::Tuple) return info;
            info.kind = kindForType(name);
            info.typeName = name;
            return info;
        }

        Emitter::CellInfo Emitter::tupleInfo(const TupleShape& sh) {
            CellInfo info;
            if (sh.empty()) return info;
            info.kind = CellKind::Tuple;
            info.typeName = "tuple";
            info.shape = sh;
            return info;
        }

        std::string Emitter::tyForInfo(const CellInfo& info) {
            if (info.kind == CellKind::Dyn) return "%rp.Value";
            if (info.kind == CellKind::Tuple) return info.shape.llvmTy;
            if ((info.kind == CellKind::Str || info.kind == CellKind::Bytes) && info.inlineLen >= 0)
                return "[" + std::to_string(info.inlineLen) + " x i8]";
            if (info.kind == CellKind::UnionCompact)
                return "[" + std::to_string(info.inlineLen + 1) + " x i8]";  // payload + 尾随 1B tag
            return llvmTyForType(info.typeName, TupleShape{});
        }

        std::string Emitter::zeroTextForInfo(const CellInfo& info) {
            switch (info.kind) {
                case CellKind::None: return "0";
                case CellKind::Bool: return "false";
                case CellKind::I32: case CellKind::I64: case CellKind::I128: return "0";
                case CellKind::F32: case CellKind::F64: return "0.000000e+00";
                case CellKind::Str: return info.inlineLen >= 0 ? "zeroinitializer" : "{ ptr null }";
                case CellKind::Bytes: return info.inlineLen >= 0 ? "zeroinitializer" : "{ ptr null, i64 0, i64 0, i64 0 }";
                default: return "zeroinitializer";
            }
        }

        bool Emitter::parseConstLen(const std::string& t, long long& out) {
            if (t.empty() || t.find_first_not_of("0123456789") != std::string::npos) return false;
            try { out = std::stoll(t); } catch (...) { return false; }
            return true;
        }

        int Emitter::provOf(const std::string& ptr) const {
            const auto it = cellProv.find(ptr);
            return it == cellProv.end() ? -1 : it->second;
        }

        void Emitter::setCellLen(const std::string& ptr, const std::string& lenText, int valExpr) {
            long long cl = -1;
            if (parseConstLen(lenText, cl)) { cellLen[ptr] = cl; return; }
            if (valExpr >= 0) {
                const long long L = exprStrLen(valExpr);
                if (L >= 0) { cellLen[ptr] = L; return; }
            }
            cellLen.erase(ptr);
        }

        Emitter::CellFacts Emitter::snapFacts() const { return CellFacts{cellProv, cellLen}; }

        void Emitter::restoreFacts(const CellFacts& f) {
            cellProv = f.prov;
            cellLen = f.len;
        }

        void Emitter::mergeFactMaps(auto& a, const auto& b) {
            for (auto it = a.begin(); it != a.end();) {
                const auto jt = b.find(it->first);
                if (jt == b.end() || jt->second != it->second) it = a.erase(it);
                else ++it;
            }
        }

        Emitter::CellFacts Emitter::mergeFacts(CellFacts a, const CellFacts& b) {
            mergeFactMaps(a.prov, b.prov);
            mergeFactMaps(a.len, b.len);
            return a;
        }

        bool Emitter::isPlainNativeType(const std::string& name) {
            if (name == "none" || name == "bool" || name == "string" || name == "bytes" || name == "tuple" ||
                name == "int-32" || name == "int-64" || name == "int-128" || name == "float-32" || name == "float-64")
                return true;
            if (name.rfind("bigint-", 0) == 0) {
                const std::string n = name.substr(7);
                if (!n.empty() && n.find_first_not_of("0123456789") == std::string::npos) {
                    const int v = std::atoi(n.c_str());
                    return v >= 1 && v <= 128;
                }
            }
            if (name == "bigfloat-64") return true;
            return false;
        }

        std::string Emitter::stripCopySuffix(std::string sym) {
            for (const char* suf : {"$ik", "$k"}) {
                const size_t p = sym.rfind(suf);
                if (p != std::string::npos && p + std::string(suf).size() < sym.size() &&
                    sym.find_first_not_of("0123456789", p + std::string(suf).size()) == std::string::npos)
                    return sym.substr(0, p);
            }
            return sym;
        }

        std::string Emitter::shapeSigOf(const TupleShape& sh) {
            std::string k;
            for (const std::string& t : sh.elemTypes) { if (!k.empty()) k += ","; k += t; }
            return k;
        }

        std::string slotKeyOf(int fid, int enc, int slot) {
                return std::to_string(fid) + ":" + std::to_string(enc) + ":" + std::to_string(slot);
            }

        void addTypes(Emitter::Acc& a, const std::vector<std::string>& ts) {
                a.hasAssign = true;
                if (ts.empty()) { a.bad = true; return; }
                for (const std::string& t : ts) a.types.insert(t);
            }

        void addShapeFrom(Emitter::Acc& a, const ParsedFile& pf2, int exprIdx) {
                if (exprIdx < 0 || exprIdx >= (int)pf2.exprs.size()) return;
                const Expr& te = pf2.exprs[(size_t)exprIdx];
                if (te.kind != ExprKind::Tuple) return;
                std::vector<std::string> ets;
                for (const int ai : te.args) {
                    if (ai < 0 || ai >= (int)pf2.exprs.size()) return;
                    const std::vector<std::string>& ats = pf2.exprs[(size_t)ai].typeSet;
                    if (ats.size() != 1) return;
                    ets.push_back(normalizeTypeName(ats[0]));
                }
                bool ok = false;
                Emitter::TupleShape sh = Emitter::shapeFromElemTypes(ets, ok);
                if (ok) a.shapes.push_back(sh);
            }

        std::pair<bool, std::string> resolveName(const Expr& e, int fid) {
                if (e.bindModule || e.bindFuncOnly) return {true, ""};
                if (isLocalish(e.bindKind) && e.bindParam >= 0)
                    return {false, slotKeyOf(fid, e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc, e.bindParam)};
                if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                    e.bindKind == VarBinding::PrivateGlobal || e.bindKind == VarBinding::LiteralGlobal) {
                    const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                        : (e.parts.empty() ? std::string() : e.parts.back());
                    const int cf = e.bindKind == VarBinding::PrivateGlobal
                        ? (e.bindFile >= 0 ? e.bindFile : fid) : e.bindFile;
                    const std::string sym = cellSymbol(e.bindKind, e.bindScope, cf, e.bindBlock, nm, fid,
                                                     e.bindKind == VarBinding::PrivateGlobal && e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc);
                    return {true, sym};
                }
                return {true, ""};
            }

        Emitter::Acc* accFor(std::map<std::string, Emitter::Acc>& cells, std::map<std::string, Emitter::Acc>& slots, bool isCell, const std::string& key) {
                if (key.empty()) return nullptr;
                return isCell ? &cells[key] : &slots[key];
            }

        std::pair<bool, std::string> dstOfVar(const VarStmt& vs, int fid) {
                if (isLocalish(vs.binding) && vs.slot >= 0)
                    return {false, slotKeyOf(fid, vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, vs.slot)};
                if (vs.binding == VarBinding::BlockGlobal || vs.binding == VarBinding::TrueGlobal ||
                    vs.binding == VarBinding::PrivateGlobal || vs.binding == VarBinding::LiteralGlobal) {
                    const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                    const int cf = vs.binding == VarBinding::PrivateGlobal ? fid : vs.cellFile;
                    return {true, cellSymbol(vs.binding, vs.cellScope, cf, vs.cellBlock, nm, fid,
                                            vs.binding == VarBinding::PrivateGlobal && vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc)};
                }
                return {true, ""};
            }

        std::string basicTypeOfVar(const VarStmt& vs) {
                switch (vs.valueKind) {
                    case VarValueKind::TrueLit: case VarValueKind::FalseLit: return "bool";
                    case VarValueKind::BasicLit:
                        switch (vs.basicKind) {
                            case BasicKind::Bool: return "bool";
                            case BasicKind::String: return "string";
                            case BasicKind::Bytes: return "bytes";
                            case BasicKind::None: return "none";
                            default: return vs.basicType.empty() ? "none" : vs.basicType;
                        }
                    default: return "none";
                }
            }

        void Emitter::computeKinds() {
            if (kindsComputed || !sys || !pf) return;
            kindsComputed = true;
            std::map<std::string, Acc> cells, slots, paramIn;
            std::map<std::string, std::vector<std::pair<bool, std::string>>> nameKeys;
            std::set<std::pair<bool, std::string>> indexBases;
            std::vector<Edge> edges;
            kindsConstTable();
            kindsKnownContent(cells, slots, paramIn, nameKeys, indexBases, edges);
            kindsScanAndStamp(cells, slots, paramIn);
        }

        // 阶段二：编译期常量整数表（原 computeKinds 内联段）
        void Emitter::kindsConstTable() {
            // ---- 编译期常量整数表：唯一字面量赋值且全程无写回的格/槽 -> 常量值（内容折叠计数用） ----
            {
                std::unordered_map<std::string, int> assignCnt;
                std::unordered_map<std::string, long long> assignVal;
                std::unordered_set<std::string> written;
                const auto litIntText = [](const std::string& txt, long long& out) -> bool {
                    uint64_t lo = 0, hi = 0;
                    if (!splitI128Text(txt.empty() ? "0" : txt, lo, hi)) return false;
                    const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                    if (hi != se) return false;
                    out = (long long)lo;
                    return true;
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        long long v = 0;
                        bool isLit = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                            isLit = litIntText(vs.intText, v);
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                                 vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Int)
                                isLit = litIntText(ve.intText, v);
                        }
                        const auto dk = dstOfVar(vs, fid);
                        if (dk.second.empty()) continue;
                        if (isLit) { assignCnt[dk.second]++; assignVal[dk.second] = v; }
                        else assignCnt[dk.second] += 2;
                    }
                    const auto markWrite = [&](const Expr& te, int fid2) {
                        if (te.kind != ExprKind::Name) return;
                        const auto dk = resolveName(te, fid2);
                        if (!dk.second.empty()) written.insert(dk.second);
                    };
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                            markWrite(pf2.exprs[(size_t)e.a], fid);
                        if (e.kind == ExprKind::Call && e.callSite >= 0) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                                for (size_t j = 0; j < e.args.size(); ++j) {
                                    const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                    if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                        e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                        markWrite(pf2.exprs[(size_t)e.args[j]], fid);
                                }
                            }
                        }
                    }
                }
                for (const auto& kv : assignVal)
                    if (assignCnt[kv.first] == 1 && !written.count(kv.first))
                        constIntByKey[kv.first] = kv.second;
            }
        }

        // 阶段三：编译期已知内容求值与参数事实传播（原 computeKinds 内联段）
        void Emitter::kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                        std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                        std::vector<Edge>& edges) {
            // ---- 编译期已知内容求值（任意文件）：字面量/拼接/单 ↑ 重复、自重复，与 constStringOfExpr 同口径 ----
            const std::function<bool(const ParsedFile&, int, int, std::string&)> constStrPF =
                [&](const ParsedFile& pf2, int fid, int idx, std::string& out) -> bool {
                if (idx < 0 || idx >= (int)pf2.exprs.size()) return false;
                const Expr& e = pf2.exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                    out = e.textValue;
                    return true;
                }
                if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                    std::string L, R;
                    if (!constStrPF(pf2, fid, e.a, L) || !constStrPF(pf2, fid, e.b, R)) return false;
                    if (L.size() + R.size() > kFoldStrMax) return false;
                    out = L + R;
                    return true;
                }
                if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                    std::string base;
                    if (!constStrPF(pf2, fid, e.a, base)) return false;
                    if (e.b < 0) {
                        out = base.empty() ? std::string(" ") : base + base;
                        return out.size() <= kFoldStrMax;
                    }
                    if (e.b >= (int)pf2.exprs.size()) return false;
                    const Expr& re = pf2.exprs[(size_t)e.b];
                    long long n = 0;
                    bool haveN = false;
                    if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) {
                        uint64_t lo = 0, hi = 0;
                        if (splitI128Text(re.intText.empty() ? "0" : re.intText, lo, hi)) {
                            const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                            if (hi == se) { n = (long long)lo; haveN = true; }
                        }
                    } else if (re.kind == ExprKind::Name && !re.bindModule && !re.bindFuncOnly) {
                        const auto rk = resolveName(re, fid);
                        if (!rk.second.empty()) {
                            const auto it = constIntByKey.find(rk.second);
                            if (it != constIntByKey.end()) { n = it->second; haveN = true; }
                        }
                    }
                    if (haveN) {
                        if (n < 0) return false;
                        const __int128 tot = (__int128)base.size() * (n + 1);
                        if (tot > (__int128)kFoldStrMax) return false;
                        out.clear();
                        for (long long i = 0; i <= n; ++i) out += base;
                        return true;
                    }
                    std::string rhs;
                    if (constStrPF(pf2, fid, e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax) {
                        out = base + rhs;
                        return true;
                    }
                    return false;
                }
                return false;
            };
            // 确切字符串长度事实（拼接操作数长度传播）：全部赋值同长才保留，赋值长度不一记坏
            std::map<std::string, long long> exactStrLen;
            std::set<std::string> exactStrLenBad;
            const auto dstKeyOf = [](const std::pair<bool, std::string>& dk) {
                return std::string(dk.first ? "C|" : "S|") + dk.second;
            };
            const auto noteExactStrLen = [&](const std::pair<bool, std::string>& dk, long long L) {
                if (dk.second.empty() || L < 0) return;
                const std::string k = dstKeyOf(dk);
                if (exactStrLenBad.count(k)) return;
                const auto it = exactStrLen.find(k);
                if (it == exactStrLen.end()) exactStrLen[k] = L;
                else if (it->second != L) { exactStrLen.erase(it); exactStrLenBad.insert(k); }
            };
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                const auto noteStrAssign = [&](Acc& a, bool haveConst, const std::string& text) {
                    // 格按全部赋值的最大内容长度一次定型（预分配、运行期不增长）：
                    // 较短赋值只写自身内容、其余字节零填充
                    if (!haveConst) { a.strInlineBad = true; return; }
                    const long long L = (long long)text.size();
                    if (L > a.inlineLen) a.inlineLen = L;
                };
                const auto noteBytesAssign = [&](Acc& a, bool haveConst, const std::string& text) {
                    // bytes 格宽按全部赋值最大长度定型（短写只写自身内容、其余补零，与字符串同规）：
                    // bytesInlineLen 记最大赋值长度；长度不一记 bytesLenVaries，当前长度由读点 cellLen 事实提供，
                    // 扫描精化证明不了（存在长度不定的读点）时回退描述符格，不内联（见 kindsScanAndStamp）；
                    // inlineLen 仍按最大长度更新，供混合 string/bytes 格走 string 最大长度口径（见 promote）
                    if (!haveConst) { a.strInlineBad = true; return; }
                    const long long L = (long long)text.size();
                    if (L > a.inlineLen) a.inlineLen = L;
                    if (a.bytesInlineLen < 0) a.bytesInlineLen = L;
                    else if (a.bytesInlineLen != L) a.bytesLenVaries = true;
                    if (L > a.bytesInlineLen) a.bytesInlineLen = L;
                };
                const auto noteBytesAssignLen = [&](Acc& a, bool haveConst, long long L) {
                    // 已知长度的 bytes 赋值（bytes(s) 等）：格宽取最大长度，长度不一记 bytesLenVaries
                    if (!haveConst || L < 0) { a.strInlineBad = true; return; }
                    if (L > a.inlineLen) a.inlineLen = L;
                    if (a.bytesInlineLen < 0) a.bytesInlineLen = L;
                    else if (a.bytesInlineLen != L) a.bytesLenVaries = true;
                    if (L > a.bytesInlineLen) a.bytesInlineLen = L;
                };
                // 表达式的确切字符串长度（-1 = 编译期决定不了）：字面量、确切长度的名字、拼接/重复组合
                const std::function<long long(int, int)> lenOfPF = [&](int idx, int depth) -> long long {
                    if (idx < 0 || depth > 32 || idx >= (int)pf2.exprs.size()) return -1;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String)
                        return (long long)e.textValue.size();
                    if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                        if (e.bindModule || e.bindFuncOnly) return -1;
                        const auto rk = resolveName(e, fid);
                        if (rk.second.empty() || exactStrLenBad.count(dstKeyOf(rk))) return -1;
                        const auto it = exactStrLen.find(dstKeyOf(rk));
                        return it == exactStrLen.end() ? -1 : it->second;
                    }
                    if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                        const long long la = lenOfPF(e.a, depth + 1), lb = lenOfPF(e.b, depth + 1);
                        if (la < 0 || lb < 0 || la > (1LL << 40) - lb) return -1;
                        return la + lb;
                    }
                    if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                        const long long base = lenOfPF(e.a, depth + 1);
                        if (base < 0) return -1;
                        if (e.b < 0) { const long long r = base == 0 ? 1 : base * 2; return r > (1LL << 40) ? -1 : r; }
                        if (e.b >= (int)pf2.exprs.size()) return -1;
                        const Expr& re = pf2.exprs[(size_t)e.b];
                        long long n = 0;
                        bool haveN = false;
                        if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) {
                            uint64_t lo = 0, hi = 0;
                            if (splitI128Text(re.intText.empty() ? "0" : re.intText, lo, hi)) {
                                const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                                if (hi == se) { n = (long long)lo; haveN = true; }
                            }
                        } else if (re.kind == ExprKind::Name && !re.bindModule && !re.bindFuncOnly) {
                            const auto rk = resolveName(re, fid);
                            if (!rk.second.empty()) {
                                const auto it = constIntByKey.find(rk.second);
                                if (it != constIntByKey.end()) { n = it->second; haveN = true; }
                            }
                        }
                        if (haveN) {
                            if (n < 0) return -1;
                            const __int128 tot = (__int128)base * (n + 1);
                            return tot > (__int128)(1LL << 40) ? -1 : (long long)tot;
                        }
                        const long long lb = lenOfPF(e.b, depth + 1);
                        if (lb >= 0) { if (base > (1LL << 40) - lb) return -1; return base + lb; }
                        return -1;
                    }
                    if (e.kind == ExprKind::Call && e.parts.size() == 1 && e.args.size() == 1 &&
                        (e.parts[0] == "bytes" || e.parts[0] == "str" || e.parts[0] == "getaddress" || e.parts[0] == "address"))
                        return lenOfPF(e.args[0], depth + 1);
                    return -1;
                };
                // ---- 变量记录：声明/赋值的取值类型进目标格 ----
                for (const VarStmt& vs : pf2.variables) {
                    const auto dst = dstOfVar(vs, fid);
                    Acc* a = accFor(cells, slots, dst.first, dst.second);
                    if (!a) continue;
                    if (!vs.name.empty())
                        nameKeys[std::to_string(fid) + "|" + vs.name].push_back(dst);
                    if (vs.heap) a->bad = true;  // 是否堆变量只看左侧 *（heap），不看 shared/unique/unsafe
                    if (vs.binding == VarBinding::PrivateGlobal && vs.enclosingFunc >= 0 &&
                        keysFor(fid, vs.enclosingFunc).size() > 1)
                        a->bad = true;
                    if (vs.form == VarForm::ImportBind && vs.valueKind == VarValueKind::NoneLit) continue;
                    if (vs.form == VarForm::ExternDecl) continue;
                    // 输入参数的声明记录不携带取值（实参/缺省另行汇总），隐式 none 不计入
                    const bool isInParam = vs.binding == VarBinding::Param && vs.enclosingFunc >= 0 &&
                        vs.slot >= 0 && vs.slot < (int)pf2.functions[(size_t)vs.enclosingFunc].params.size() &&
                        !pf2.functions[(size_t)vs.enclosingFunc].params[(size_t)vs.slot].output;
                    switch (vs.valueKind) {
                        case VarValueKind::Expr: {
                            if (vs.clearValue || vs.exprIndex < 0) { addTypes(*a, {"none"}); break; }
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (vs.addrBind && vs.addrTargetExpr >= 0 && vs.addrTargetExpr < (int)pf2.exprs.size()) {
                                // address(getaddress(目标))：直接字面量/变量名目标时格即目标格（RHS 地址记号不进格）；
                                // 字面量包装的临时目标（bytes("…")/str("…")）逃逸成普通格但内容编译期已知，事实照记；
                                // 其余临时目标（bytes(s) 等）不拦截，按常规取值类型处理
                                const Expr& te = pf2.exprs[(size_t)vs.addrTargetExpr];
                                int litB = -1; std::string litT;
                                if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::String) { litB = 0; litT = te.textValue; }
                                else if (te.kind == ExprKind::Literal && te.basicKind == BasicKind::Bytes) { litB = 1; litT = te.textValue; }
                                else if (te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                         (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 &&
                                         te.args[0] >= 0 && te.args[0] < (int)pf2.exprs.size()) {
                                    const Expr& ae = pf2.exprs[(size_t)te.args[0]];
                                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                        litB = te.parts[0] == "bytes" ? 1 : 0; litT = ae.textValue;
                                    }
                                }
                                // 初值已死（包装/临时目标）：不记格、不计格宽，只看其后活下来的赋值；
                                // 直接字面量/变量目标仍按原口径登记（池格/源格事实）
                                if (vs.addrDeadInit && te.kind != ExprKind::Literal) break;
                                if (litB < 0 && !vs.addrAliased && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                    (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1) {
                                    // 包装临时目标的实参长度编译期已知（bytes(s)/str(s)）：逃逸成自身格，格宽按已知长度定型
                                    const long long L = lenOfPF(te.args[0], 0);
                                    if (L >= 0) {
                                        if (te.parts[0] == "bytes") {
                                            addTypes(*a, {"bytes"});
                                            noteBytesAssignLen(*a, true, L);
                                        } else {
                                            addTypes(*a, {"string"});
                                            if (L > a->inlineLen) a->inlineLen = L;
                                            noteExactStrLen(dst, L);
                                        }
                                        break;
                                    }
                                }
                                if (vs.addrAliased || litB >= 0) {
                                    if (litB == 0) {
                                        addTypes(*a, {"string"});
                                        noteStrAssign(*a, true, litT);
                                        noteExactStrLen(dst, (long long)litT.size());
                                    } else if (litB == 1) {
                                        addTypes(*a, {"bytes"});
                                        noteBytesAssign(*a, true, litT);
                                    } else if (te.kind == ExprKind::Name) {
                                        const auto src = resolveName(te, fid);
                                        if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                                        else addTypes(*a, {"none"});
                                    } else addTypes(*a, {"none"});
                                    break;
                                }
                            }
                            if (isInParam && vs.valueKind == VarValueKind::ImplicitNone) break;
                            addTypes(*a, ve.typeSet);
                            addShapeFrom(*a, pf2, vs.exprIndex);
                            if (!isInParam) {
                                bool hasStrT = false, hasBytesT = false;
                                for (const std::string& tt : ve.typeSet) {
                                    const std::string nt2 = normalizeTypeName(tt);
                                    if (nt2 == "string") hasStrT = true;
                                    if (nt2 == "bytes") hasBytesT = true;
                                }
                                if (hasStrT) { std::string cs;
                                    if (constStrPF(pf2, fid, vs.exprIndex, cs)) { noteStrAssign(*a, true, cs); noteExactStrLen(dst, (long long)cs.size()); }
                                    else { const long long L = lenOfPF(vs.exprIndex, 0);
                                           if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; noteExactStrLen(dst, L); }
                                           else a->strInlineBad = true; } }
                                if (hasBytesT) {
                                    if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                        noteBytesAssign(*a, true, ve.textValue);
                                    else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                        std::string cs;
                                        if (constStrPF(pf2, fid, ve.args[0], cs)) noteBytesAssign(*a, true, cs);
                                        else noteBytesAssignLen(*a, true, lenOfPF(ve.args[0], 0));
                                    }
                                    else a->strInlineBad = true;
                                }
                            }
                            if (ve.kind == ExprKind::Name) {
                                const auto src = resolveName(ve, fid);
                                if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                            }
                            break;
                        }
                        case VarValueKind::Ref: {
                            a->strInlineBad = true;
                            if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0)
                                edges.push_back({dst.first, dst.second, false, slotKeyOf(fid, vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, vs.valueSlot)});
                            else if (vs.valueBinding == VarBinding::BlockGlobal || vs.valueBinding == VarBinding::TrueGlobal ||
                                     vs.valueBinding == VarBinding::PrivateGlobal || vs.valueBinding == VarBinding::LiteralGlobal) {
                                const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                    : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                                const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? fid : vs.valueCellFile;
                                const std::string sym = cellSymOf(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, vs.enclosingFunc);
                                if (!sym.empty()) edges.push_back({dst.first, dst.second, true, sym});
                            } else addTypes(*a, {"none"});
                            break;
                        }
                        case VarValueKind::ImplicitNone:
                            if (!isInParam) addTypes(*a, {"none"});
                            break;
                        default:
                            addTypes(*a, {basicTypeOfVar(vs)});
                            if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Bytes)
                                noteBytesAssign(*a, true, vs.textValue);
                            else if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) {
                                noteStrAssign(*a, true, vs.textValue);
                                noteExactStrLen(dst, (long long)vs.textValue.size());
                            }
                            else if (basicTypeOfVar(vs) == "string") a->strInlineBad = true;
                            break;
                    }
                    if (vs.clearValue) addTypes(*a, {"none"});
                }
                // ---- 表达式：赋值目标、读取点、调用实参 ----
                for (const Expr& e : pf2.exprs) {
                    if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                        !e.bindModule && !e.bindFuncOnly &&
                        (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                         e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                         e.bindKind == VarBinding::LiteralGlobal)) {
                        const auto rk = resolveName(e, fid);
                        Acc* ra = accFor(cells, slots, rk.first, rk.second);
                        if (ra) {
                            ra->hasRead = true;
                            if (e.typeSet.empty() && e.bindKind != VarBinding::LiteralGlobal) ra->bad = true;
                            for (const std::string& t : e.typeSet) ra->readTypes.insert(t);
                            if (e.movedFrom) addTypes(*ra, {"none"});
                        }
                    }
                    if (e.kind == ExprKind::Assign && e.a >= 0) {
                        const Expr& tgt = pf2.exprs[(size_t)e.a];
                        if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                            const auto dk = resolveName(tgt, fid);
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a) {
                                if (e.b < 0) addTypes(*a, {"none"});
                                else {
                                    const Expr& ve = pf2.exprs[(size_t)e.b];
                                    addTypes(*a, ve.typeSet);
                                    addShapeFrom(*a, pf2, e.b);
                                    { bool hasStrT = false, hasBytesT = false;
                                      for (const std::string& tt : ve.typeSet) {
                                          const std::string nt2 = normalizeTypeName(tt);
                                          if (nt2 == "string") hasStrT = true;
                                          if (nt2 == "bytes") hasBytesT = true;
                                      }
                                      if (hasStrT) { std::string cs;
                                          if (constStrPF(pf2, fid, e.b, cs)) { noteStrAssign(*a, true, cs); noteExactStrLen(dk, (long long)cs.size()); }
                                          else { const long long L = lenOfPF(e.b, 0);
                                                 if (L >= 0) { if (L > a->inlineLen) a->inlineLen = L; noteExactStrLen(dk, L); }
                                                 else a->strInlineBad = true; } }
                                      if (hasBytesT) {
                                          if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                              noteBytesAssign(*a, true, ve.textValue);
                                          else if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "bytes" && ve.args.size() == 1) {
                                              std::string cs;
                                              if (constStrPF(pf2, fid, ve.args[0], cs)) noteBytesAssign(*a, true, cs);
                                              else noteBytesAssignLen(*a, true, lenOfPF(ve.args[0], 0));
                                          }
                                          else a->strInlineBad = true;
                                      } }
                                    if (ve.kind == ExprKind::Name) {
                                        const auto src = resolveName(ve, fid);
                                        if (!src.second.empty()) edges.push_back({dk.first, dk.second, src.first, src.second});
                                    }
                                }
                            }
                        } else if (tgt.kind == ExprKind::Index && tgt.a >= 0) {
                            const Expr& base = pf2.exprs[(size_t)tgt.a];
                            if (base.kind == ExprKind::Name) indexBases.insert(resolveName(base, fid));
                        }
                    }
                    if (e.kind == ExprKind::ArrowSeg) {
                        // 右操作数名字不再无条件判坏：并集只是静态分析的类型集合（02 篇），
                        // 右操作数按其静态类型原生存放。仅当左操作数写回且与右操作数同格时，
                        // 旧路径「逐步重读右边」需要动态格；左写回本身同时取消该格内容内联资格。
                        bool leftWriteback = false;
                        std::pair<bool, std::string> leftKey{false, ""};
                        if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                            const Expr& le = pf2.exprs[(size_t)e.a];
                            if (le.kind == ExprKind::Name) {
                                leftKey = resolveName(le, fid);
                                leftWriteback = !leftKey.second.empty();
                                if (leftWriteback) {
                                    Acc* la = accFor(cells, slots, leftKey.first, leftKey.second);
                                    // 池格写回已跳过（死写消除）：不取消池格内容内联资格、不按写回记账
                                    if (la && le.bindKind != VarBinding::LiteralGlobal) {
                                        la->strInlineBad = true; la->arrowWrite = true;
                                        if (!e.typeSet.empty()) addTypes(*la, e.typeSet);
                                        if (!le.typeSet.empty()) addTypes(*la, le.typeSet);
                                        if (e.b < 0 && (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93"))
                                            la->arrowBareInt = true;
                                    }
                                }
                            }
                        }
                        if (leftWriteback && e.b >= 0 && e.b < (int)pf2.exprs.size() &&
                            pf2.exprs[(size_t)e.b].kind == ExprKind::Name) {
                            const auto dk = resolveName(pf2.exprs[(size_t)e.b], fid);
                            if (dk == leftKey) {
                                Acc* a = accFor(cells, slots, dk.first, dk.second);
                                if (a) { a->bad = true; a->arrowSameCell = true; }
                            }
                        }
                    }
                    if (e.kind == ExprKind::Call && e.callSite >= 0) {
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                            if (pi < 0 || pi >= (int)fnT.params.size()) continue;
                            const int ai = e.args[j];
                            if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                            if (fnT.params[(size_t)pi].output) {
                                const Expr& ae = pf2.exprs[(size_t)ai];
                                if (ae.kind == ExprKind::Name) {
                                    const auto dk = resolveName(ae, fid);
                                    if (!dk.second.empty()) {
                                        Acc* oa = accFor(cells, slots, dk.first, dk.second);
                                        if (oa) oa->strInlineBad = true;
                                        edges.push_back({dk.first, dk.second, false,
                                                         slotKeyOf(cs.targetFile, cs.targetFunc, pi)});
                                    }
                                }
                            } else {
                                Acc& pa = paramIn[slotKeyOf(cs.targetFile, cs.targetFunc, pi)];
                                addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                                addShapeFrom(pa, pf2, ai);
                                // 参数内联候选：每个调用点实参内容须编译期已知且同长（入口按定长拷贝）
                                { std::string cs;
                                  if (constStrPF(pf2, fid, ai, cs)) {
                                      const long long L = (long long)cs.size();
                                      if (pa.inlineLen < 0) pa.inlineLen = L;
                                      else if (pa.inlineLen != L) pa.strInlineBad = true;
                                  } else pa.strInlineBad = true; }
                            }
                        }
                    }
                }
                // ---- 语句：解构、删除、范围变量、影子、unique ----
                for (const Stmt& st : pf2.stmts) {
                    if (st.kind == StmtKind::DestructureStmt) {
                        for (const int ni : st.destructureNames) {
                            if (ni < 0 || ni >= (int)pf2.exprs.size()) continue;
                            const auto dk = resolveName(pf2.exprs[(size_t)ni], fid);
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a) a->bad = true;
                        }
                    }
                    if (st.kind == StmtKind::DeleteStmt && !st.deleteName.empty()) {
                        const auto it = nameKeys.find(std::to_string(fid) + "|" + st.deleteName);
                        if (it != nameKeys.end())
                            for (const auto& dk : it->second) {
                                Acc* a = accFor(cells, slots, dk.first, dk.second);
                                if (a) addTypes(*a, {"none"});
                            }
                    }
                    if (st.kind == StmtKind::WhileStmt && st.rangeVarExpr >= 0 &&
                        !st.rangeEnds.empty() && st.rangeEnds[0] >= 0 &&
                        st.rangeEnds[0] < (int)pf2.exprs.size()) {
                        const auto dk = resolveName(pf2.exprs[(size_t)st.rangeVarExpr], fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) addTypes(*a, pf2.exprs[(size_t)st.rangeEnds[0]].typeSet);
                    }
                    if (st.kind == StmtKind::UniqueStmt && st.varIndex >= 0 &&
                        st.varIndex < (int)pf2.variables.size()) {
                        const auto dk = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                        Acc* a = accFor(cells, slots, dk.first, dk.second);
                        if (a) a->bad = true;
                    }
                    for (const InitShadowInfo& info : st.initShadows) {
                        if (info.shadowRec < 0 || info.shadowRec >= (int)pf2.variables.size()) continue;
                        const VarStmt& sv = pf2.variables[(size_t)info.shadowRec];
                        const auto dk = dstOfVar(sv, fid);
                        if (dk.second.empty()) continue;
                        if (isLocalish(info.outerKind) && info.outerRec >= 0 &&
                            info.outerRec < (int)pf2.variables.size()) {
                            const VarStmt& ov = pf2.variables[(size_t)info.outerRec];
                            if (ov.slot >= 0)
                                edges.push_back({dk.first, dk.second, false, slotKeyOf(fid, ov.enclosingFunc, ov.slot)});
                        } else if (info.outerKind == VarBinding::BlockGlobal ||
                                   info.outerKind == VarBinding::TrueGlobal) {
                            const std::string sym = cellSymOf(info.outerKind, info.outerScope, info.outerFile,
                                                               info.outerBlock, info.outerCellName, st.enclosingFunc);
                            if (!sym.empty()) edges.push_back({dk.first, dk.second, true, sym});
                        } else {
                            Acc* a = accFor(cells, slots, dk.first, dk.second);
                            if (a) addTypes(*a, {"none"});
                        }
                    }
                }
                // ---- 参数缺省值 ----
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const FuncParam& pm = fn.params[(size_t)pi];
                        if (!pm.hasDefault || pm.defaultExpr < 0) continue;
                        Acc& a = pm.output ? slots[slotKeyOf(fid, fi, pi)] : paramIn[slotKeyOf(fid, fi, pi)];
                        addTypes(a, pf2.exprs[(size_t)pm.defaultExpr].typeSet);
                        addShapeFrom(a, pf2, pm.defaultExpr);
                        if (!pm.output) {
                            std::string cs;
                            if (constStrPF(pf2, fid, pm.defaultExpr, cs)) {
                                const long long L = (long long)cs.size();
                                if (a.inlineLen < 0) a.inlineLen = L;
                                else if (a.inlineLen != L) a.strInlineBad = true;
                            } else a.strInlineBad = true;
                        }
                    }
                }
            }
            // 引用边固定点传播
            for (int iter = 0; iter < 64; ++iter) {
                bool changed = false;
                for (const Edge& ed : edges) {
                    Acc* dst = accFor(cells, slots, ed.dstCell, ed.dst);
                    Acc* src = accFor(cells, slots, ed.srcCell, ed.src);
                    if (!dst || !src || dst == src) continue;
                    for (const std::string& t : src->types)
                        if (dst->types.insert(t).second) changed = true;
                    if (src->hasAssign && !dst->hasAssign) { dst->hasAssign = true; changed = true; }
                    if (src->bad && !dst->bad) { dst->bad = true; changed = true; }
                    for (const TupleShape& sh : src->shapes) {
                        bool seen = false;
                        for (const TupleShape& ds : dst->shapes) if (shapeSigOf(ds) == shapeSigOf(sh)) seen = true;
                        if (!seen) { dst->shapes.push_back(sh); changed = true; }
                    }
                }
                if (!changed) break;
            }
            for (const auto& bk : indexBases) {
                Acc* a = accFor(cells, slots, bk.first, bk.second);
                if (a && a->types.size() == 1 && *a->types.begin() == "tuple") a->bad = true;
            }
            // 输入参数类型并入槽累积（槽内重赋值与实参同格）
            for (const auto& kv : paramIn) {
                Acc& sa = slots[kv.first];
                for (const std::string& t : kv.second.types) sa.types.insert(t);
                sa.hasAssign = sa.hasAssign || kv.second.hasAssign;
                sa.bad = sa.bad || kv.second.bad;
                for (const TupleShape& sh : kv.second.shapes) sa.shapes.push_back(sh);
                if (kv.second.strInlineBad) sa.strInlineBad = true;
                if (kv.second.inlineLen > sa.inlineLen) sa.inlineLen = kv.second.inlineLen;
            }
            for (const auto& kv : paramIn) {
                if (kv.second.strInlineBad || kv.second.inlineLen <= 0) continue;
                Acc& sa = slots[kv.first];
                // 入口按参数定长从实参缓冲拷入：实参长必须与格宽相等（不等回退指针槽+伴随）
                if (sa.inlineLen != kv.second.inlineLen) sa.strInlineBad = true;
            }
        }

        // 阶段四：语句顺序扫描与格形态落实（原 computeKinds 内联段）
        void Emitter::kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn) {
            // ---- 语句顺序扫描（格形态精化）：none 是否被读观察到、并集是否在读取前被无条件覆盖坍缩 ----
            // 只在槽/格被单一函数（顶层计一处）触碰且无 bind/delete 污点时生效，保守优先：
            // 漏判至多少用紧凑形态，错判会把并集值当单类型读——故汇合/循环/输出实参一律按“可能被读”处理。
            struct ScanSlot { bool mayNone = false; int state = 0; std::string singleType; int lenState = 0; long long lenVal = -1; };  // lenState：0 未知 1 定长 2 不定
            using ScanEnv = std::map<std::string, ScanSlot>;
            std::map<std::string, bool> scanNoneObs;
            std::map<std::string, bool> scanLenUncertainRead;  // 某读点处长度不定时记下（变长 bytes 内联回退判据）
            std::map<std::string, std::string> scanCollapsedType;
            std::map<std::string, std::set<long long>> scanTouched;
            std::set<long long> scanTaintedFuncs;
            long long scanCurTouch = 0;
            const auto scanTouch = [&](const std::string& key) {
                if (!key.empty()) scanTouched[key].insert(scanCurTouch);
            };
            const auto scanRead = [&](ScanEnv& env, const std::string& key) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                if (sl.mayNone) scanNoneObs[key] = true;
                if (sl.lenState != 1) scanLenUncertainRead[key] = true;
                if (sl.state == 2) sl.state = 3;  // 并集被读到：坍缩作废（此后不再记）
            };
            const auto scanAssignTypes = [&](ScanEnv& env, const std::string& key,
                                             const std::vector<std::string>& types, bool conditional, long long assignLen = -1) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                if (types.size() != 1) {
                    sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
                    scanCollapsedType.erase(key);
                    return;
                }
                const std::string& T = types[0];
                if (conditional) {
                    if (sl.state == 1 && sl.singleType != T) {
                        sl.state = 2;
                        scanCollapsedType.erase(key);
                    } else if (sl.state == 0) {
                        sl.state = 1; sl.singleType = T;
                    }
                    if (assignLen < 0) sl.lenState = 2;
                    else if (sl.lenState == 1 && sl.lenVal != assignLen) sl.lenState = 2;
                    else if (sl.lenState == 0) { sl.lenState = 1; sl.lenVal = assignLen; }
                } else {
                    if (sl.state == 2) scanCollapsedType[key] = T;  // 并集尚未被读即被覆盖：坍缩为单类型格
                    sl.state = 1; sl.singleType = T;
                    if (assignLen >= 0) { sl.lenState = 1; sl.lenVal = assignLen; }
                    else sl.lenState = 2;
                }
                sl.mayNone = (T == "none");
            };
            const auto scanAssignUnknown = [&](ScanEnv& env, const std::string& key) {
                if (key.empty()) return;
                scanTouch(key);
                ScanSlot& sl = env[key];
                sl.state = 3; sl.mayNone = true; sl.singleType.clear(); sl.lenState = 2; sl.lenVal = -1;
                scanCollapsedType.erase(key);
            };
            const auto scanJoin = [](const ScanEnv& a, const ScanEnv& b) {
                ScanEnv r = a;
                for (const auto& kv : b) {
                    const auto it = r.find(kv.first);
                    if (it == r.end()) { r.emplace(kv.first, kv.second); continue; }
                    ScanSlot& x = it->second;
                    const ScanSlot& y = kv.second;
                    x.mayNone = x.mayNone || y.mayNone;
                    if (x.state == 3 || y.state == 3) { x.state = 3; x.singleType.clear(); }
                    else if (x.state == y.state && (x.state != 1 || x.singleType == y.singleType)) { /* 同态保持 */ }
                    else { x.state = 2; x.singleType.clear(); }
                    if (x.lenState == 1 && y.lenState == 1 && x.lenVal == y.lenVal) { /* 同长保持定长 */ }
                    else if (x.lenState == 0 && y.lenState == 0) { x.lenVal = -1; }
                    else { x.lenState = 2; x.lenVal = -1; }
                }
                return r;
            };
            const std::function<long long(const ParsedFile&, int, int)> scanLenOf =
                [&](const ParsedFile& pf2, int idx, int depth) -> long long {
                if (idx < 0 || depth > 16 || idx >= (int)pf2.exprs.size()) return -1;
                const Expr& e = pf2.exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes))
                    return (long long)e.textValue.size();
                if (e.kind == ExprKind::Call && e.parts.size() == 1 && e.args.size() == 1 &&
                    (e.parts[0] == "bytes" || e.parts[0] == "str" || e.parts[0] == "getaddress" || e.parts[0] == "address"))
                    return scanLenOf(pf2, e.args[0], depth + 1);
                return -1;
            };
            const std::function<void(const ParsedFile&, int, int, ScanEnv&, bool, std::set<int>&)> scanWalkExpr =
                [&](const ParsedFile& pf2, int fid, int idx, ScanEnv& env, bool conditional, std::set<int>& seen) {
                if (idx < 0 || idx >= (int)pf2.exprs.size() || !seen.insert(idx).second) return;
                const Expr& e = pf2.exprs[(size_t)idx];
                const auto normOf = [&](const Expr& ex) {
                    std::vector<std::string> ts;
                    for (const std::string& t : ex.typeSet) {
                        const std::string nt = normalizeTypeName(t);
                        if (std::find(ts.begin(), ts.end(), nt) == ts.end()) ts.push_back(nt);
                    }
                    return ts;
                };
                if (e.kind == ExprKind::Assign && e.b >= 0 && e.a >= 0) {
                    scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                    const Expr& tgt = pf2.exprs[(size_t)e.a];
                    if (tgt.kind == ExprKind::Name) {
                        const auto dk = resolveName(tgt, fid);
                        if (!dk.second.empty())
                            scanAssignTypes(env, dk.second, normOf(pf2.exprs[(size_t)e.b]), conditional, scanLenOf(pf2, e.b, 0));
                    } else if (tgt.kind == ExprKind::DotIndex) {
                        scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                        const auto dk = resolveName(tgt, fid);
                        if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                    } else {
                        scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                        if (tgt.kind == ExprKind::Index && tgt.a >= 0 &&
                            pf2.exprs[(size_t)tgt.a].kind == ExprKind::Name) {
                            const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        }
                    }
                    return;
                }
                if (e.kind == ExprKind::ArrowSeg) {
                    if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                    if (e.a >= 0 && pf2.exprs[(size_t)e.a].kind == ExprKind::Name) {
                        const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                        if (!dk.second.empty()) {
                            // 池格写回消除：按读观察（写回结果不可达，语义写但无观察者）
                            if (pf2.exprs[(size_t)e.a].bindKind == VarBinding::LiteralGlobal) scanRead(env, dk.second);
                            else scanAssignUnknown(env, dk.second);
                        }
                    } else if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                    for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                    return;
                }
                if (e.kind == ExprKind::Call) {
                    for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                    if (e.callSite >= 0 && e.callSite < (int)pf2.calls.size()) {
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                            const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                                if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                    e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size() &&
                                    pf2.exprs[(size_t)e.args[j]].kind == ExprKind::Name) {
                                    const auto dk = resolveName(pf2.exprs[(size_t)e.args[j]], fid);
                                    if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                                }
                            }
                        }
                    }
                    return;
                }
                if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && !e.bindModule && !e.bindFuncOnly &&
                    (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                     e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal ||
                     e.bindKind == VarBinding::LiteralGlobal)) {
                    const auto rk = resolveName(e, fid);
                    if (!rk.second.empty()) scanRead(env, rk.second);
                }
                if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
            };
            std::function<int(const ParsedFile&, int, int, ScanEnv&, bool)> scanProcessStmt;
            std::function<void(const ParsedFile&, int, int, int, ScanEnv&, bool,
                                     const std::vector<std::pair<int, int>>*)> scanWalkRange;
            const auto scanVarEvent = [&](const ParsedFile& pf2, int fid, const VarStmt& vs,
                                          ScanEnv& env, bool conditional, std::set<int>& seen) {
                const auto dst = dstOfVar(vs, fid);
                std::vector<std::string> types;
                bool known = true;
                long long assignLen = -1;
                if (vs.clearValue) types = {"none"};
                else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                         vs.exprIndex < (int)pf2.exprs.size()) {
                    assignLen = scanLenOf(pf2, vs.exprIndex, 0);
                    scanWalkExpr(pf2, fid, vs.exprIndex, env, conditional, seen);
                    for (const std::string& t : pf2.exprs[(size_t)vs.exprIndex].typeSet) {
                        const std::string nt = normalizeTypeName(t);
                        if (std::find(types.begin(), types.end(), nt) == types.end()) types.push_back(nt);
                    }
                } else if (vs.valueKind == VarValueKind::ImplicitNone) types = {"none"};
                else if (vs.valueKind == VarValueKind::BasicLit ||
                         vs.valueKind == VarValueKind::TrueLit || vs.valueKind == VarValueKind::FalseLit ||
                         vs.valueKind == VarValueKind::NoneLit) {
                    types = {basicTypeOfVar(vs)};
                    if (vs.valueKind == VarValueKind::BasicLit &&
                        (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes))
                        assignLen = (long long)vs.textValue.size();
                }
                else known = false;
                if (!dst.second.empty()) {
                    if (known && types.size() == 1)
                        scanAssignTypes(env, dst.second, types, conditional, assignLen);
                    else
                        scanAssignUnknown(env, dst.second);
                }
            };
            scanProcessStmt = [&](const ParsedFile& pf2, int fid, int i, ScanEnv& env, bool conditional) -> int {
                const Stmt& s = pf2.stmts[(size_t)i];
                std::set<int> seen;
                const auto walkIdx = [&](int ei) {
                    if (ei >= 0) scanWalkExpr(pf2, fid, ei, env, conditional, seen);
                };
                switch (s.kind) {
                    case StmtKind::IfStmt: {
                        walkIdx(s.cond);
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                            scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                        ScanEnv envT = env, envE = env;
                        if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envT, true, nullptr);
                        if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin)
                            scanWalkRange(pf2, fid, s.elseBegin, s.elseEnd, envE, true, nullptr);
                        env = scanJoin(envT, envE);
                        return stmtSpanEnd(pf2.stmts, i);
                    }
                    case StmtKind::WhileStmt: {
                        walkIdx(s.cond);
                        for (const int ri : s.rangeEnds) walkIdx(ri);
                        if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)s.rangeVarExpr], fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        }
                        if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                            scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                        if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) {
                            ScanEnv envB = env;
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB, true, nullptr);
                            ScanEnv joined = scanJoin(env, envB);
                            ScanEnv envB2 = joined;  // 第二轮：补读“上一轮写入、本轮读到”的污点（none/并集读观察）
                            scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB2, true, nullptr);
                            env = joined;
                        }
                        return stmtSpanEnd(pf2.stmts, i);
                    }
                    case StmtKind::SwitchStmt: {
                        walkIdx(s.expr);
                        ScanEnv joined = env;
                        for (const SwitchCase& cs : s.cases) {
                            for (const int ei : cs.exprs) walkIdx(ei);
                            ScanEnv envC = env;
                            if (cs.begin >= 0 && cs.end > cs.begin)
                                scanWalkRange(pf2, fid, cs.begin, cs.end, envC, true, nullptr);
                            joined = scanJoin(joined, envC);
                        }
                        env = joined;
                        return stmtSpanEnd(pf2.stmts, i);
                    }
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt: {
                        if (s.varIndex >= 0 && s.varIndex < (int)pf2.variables.size())
                            scanVarEvent(pf2, fid, pf2.variables[(size_t)s.varIndex], env, conditional, seen);
                        break;
                    }
                    case StmtKind::DestructureStmt: {
                        walkIdx(s.expr);
                        for (const int tn : s.destructureNames)
                            if (tn >= 0 && tn < (int)pf2.exprs.size()) {
                                const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                                if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                            }
                        break;
                    }
                    case StmtKind::DeleteStmt:
                        scanTaintedFuncs.insert(scanCurTouch);
                        break;
                    case StmtKind::BindStmt:
                        walkIdx(s.expr);
                        scanTaintedFuncs.insert(scanCurTouch);
                        break;
                    default:
                        walkIdx(s.expr);
                        break;
                }
                return i + 1;
            };
            scanWalkRange = [&](const ParsedFile& pf2, int fid, int begin, int end, ScanEnv& env, bool conditional,
                                const std::vector<std::pair<int, int>>* skipRanges) {
                for (int i = begin; i < end; ) {
                    if (skipRanges) {
                        bool skipped = false;
                        for (const auto& r : *skipRanges)
                            if (i >= r.first && i < r.second) { i = r.second; skipped = true; break; }
                        if (skipped) continue;
                    }
                    if (i < 0 || i >= (int)pf2.stmts.size()) break;
                    i = scanProcessStmt(pf2, fid, i, env, conditional);
                }
            };
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                // 顶层执行序与发射一致：语句/未覆盖变量记录/裸调用按 (块优先级, 源码位置) 合并事件走
                std::vector<char> coveredStmt(pf2.stmts.size(), 0);
                const auto coverRange = [&](int b, int e) {
                    if (b < 0) return;
                    for (int i2 = b; i2 < e && i2 < (int)coveredStmt.size(); ++i2) coveredStmt[(size_t)i2] = 1;
                };
                std::set<int> coveredVars2, coveredCalls2;
                for (const Stmt& s : pf2.stmts) {
                    coverRange(s.initBegin, s.initEnd);
                    coverRange(s.thenBegin, s.thenEnd);
                    coverRange(s.elseBegin, s.elseEnd);
                    for (const SwitchCase& c : s.cases) coverRange(c.begin, c.end);
                    if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0)
                        coveredVars2.insert(s.varIndex);
                }
                for (const Expr& e : pf2.exprs)
                    if (e.callSite >= 0) coveredCalls2.insert(e.callSite);
                struct TopEv2 { double prio; int line, col, kind, idx, seq; };
                std::vector<TopEv2> events;
                int seq = 0;
                const auto prioOf = [&](int blockId) {
                    const auto it = pf2.blockPrios.find(blockId);
                    return it == pf2.blockPrios.end() ? 1e100 : it->second;
                };
                for (int ci = 0; ci < (int)pf2.calls.size(); ++ci) {
                    const CallSite& call = pf2.calls[(size_t)ci];
                    if (call.enclosingFunc >= 0 || coveredCalls2.count(ci)) continue;
                    if (call.targetFunc < 0 && call.exprIndex < 0) continue;
                    events.push_back({prioOf(call.blockId), call.location.line, call.location.col, 1, ci, seq++});
                }
                for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                    const VarStmt& vs = pf2.variables[(size_t)vi];
                    if (vs.enclosingFunc >= 0 || vs.binding == VarBinding::Unresolved) continue;
                    if (coveredVars2.count(vi)) continue;
                    if (vs.form == VarForm::ImportBind && vs.binding != VarBinding::TrueGlobal &&
                        !(vs.valueKind != VarValueKind::NoneLit && vs.binding == VarBinding::BlockGlobal)) continue;
                    events.push_back({prioOf(vs.blockId), vs.location.line, vs.location.col, 2, vi, seq++});
                }
                for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                    const Stmt& s = pf2.stmts[(size_t)si];
                    if (s.enclosingFunc >= 0 || coveredStmt[(size_t)si]) continue;
                    events.push_back({prioOf(s.blockId), s.location.line, s.location.col, 0, si, seq++});
                }
                std::stable_sort(events.begin(), events.end(), [](const TopEv2& a, const TopEv2& b) {
                    if (a.prio != b.prio) return a.prio < b.prio;
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.seq < b.seq;
                });
                scanCurTouch = ((long long)fid << 20);
                ScanEnv envTop;
                for (const TopEv2& ev : events) {
                    if (ev.kind == 0) {
                        if (ev.idx >= 0 && ev.idx < (int)pf2.stmts.size())
                            (void)scanProcessStmt(pf2, fid, ev.idx, envTop, false);
                    } else if (ev.kind == 1) {
                        const CallSite& call = pf2.calls[(size_t)ev.idx];
                        if (call.exprIndex >= 0) {
                            std::set<int> seen;
                            scanWalkExpr(pf2, fid, call.exprIndex, envTop, false, seen);
                        }
                    } else {
                        std::set<int> seen;
                        scanVarEvent(pf2, fid, pf2.variables[(size_t)ev.idx], envTop, false, seen);
                    }
                }
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    if (fn.bodyBegin < 0 || fn.bodyEnd <= fn.bodyBegin) continue;
                    scanCurTouch = ((long long)fid << 20) | (unsigned int)(fi + 1);
                    ScanEnv envFn;
                    scanWalkRange(pf2, fid, fn.bodyBegin, fn.bodyEnd, envFn, false, nullptr);
                }
            }
            const auto adjustInfo = [&](const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot) -> CellInfo {
                // 箭头写回格：只被本函数触碰、结果类型为单一原生数值时按原生格定型；
                // 类型集为空但只有裸单箭头写回（隐式局部 s↑/s↓）时按检查期规则（none 裸箭头得 int-64）定型 8B。
                // 右操作数与左目标同格须逐步重读，不在此提升。
                if (!isParamSlot && a.arrowWrite && !a.arrowSameCell && a.shapes.empty()) {
                    const auto tit0 = scanTouched.find(key);
                    if (tit0 != scanTouched.end() && tit0->second.size() == 1 &&
                        !scanTaintedFuncs.count(*tit0->second.begin())) {
                        if (a.types.size() == 1 && !a.bad) {
                            const std::string tn0 = normalizeTypeName(*a.types.begin());
                            if (tn0 == "int-64" || tn0 == "float-64" || tn0 == "bool")
                                return infoForType(tn0);
                        } else if (a.types.empty() && a.arrowBareInt) {
                            return infoForType("int-64");
                        }
                    }
                }
                if (isParamSlot) {
                    if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                    return ci;
                }
                if (a.bad || !a.hasAssign) return ci;
                const auto tit = scanTouched.find(key);
                if (tit == scanTouched.end() || tit->second.size() != 1) return ci;
                if (scanTaintedFuncs.count(*tit->second.begin())) return ci;
                if (a.bytesLenVaries && ci.kind == CellKind::Bytes && scanLenUncertainRead.count(key) &&
                    key.find("rpS$") == std::string::npos) {  // 池格（rpS$）恒内联：字面量存储单元不回退描述符
                    // 变长 bytes 且有读点长度不定：内联格无长度元数据，回退描述符格带运行时长度
                    return infoForType("bytes");
                }
                const auto colIt = scanCollapsedType.find(key);
                if (colIt != scanCollapsedType.end()) {
                    const std::string& ft = colIt->second;
                    if (ft == "string") {
                        if (!a.strInlineBad && a.inlineLen > 0) {
                            CellInfo r = infoForType("string");
                            r.inlineLen = a.inlineLen;
                            return r;
                        }
                        return ci;
                    }
                    if (ft == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) {
                        CellInfo r = infoForType("bytes");
                        r.inlineLen = a.bytesInlineLen;
                        return r;
                    }
                    if (isPlainNativeType(ft)) return infoForType(ft);
                    return ci;
                }
                if (ci.kind != CellKind::Dyn) return ci;
                {   // 实型只有 string（或 string/bytes 混合，赋值内容全部编译期已知）且 none 从不被读观察：
                    // 内容字节格按最大赋值内容长度一次定型（string 与 bytes 同为字节序列载荷，格宽不带 tag）
                    std::set<std::string> real;
                    for (const std::string& t : a.types) {
                        const std::string nt = normalizeTypeName(t);
                        if (nt != "none") real.insert(nt);
                    }
                    bool onlySB = !real.empty(), hasStrR = false;
                    for (const std::string& nt : real) {
                        if (nt == "string") hasStrR = true;
                        else if (nt != "bytes") onlySB = false;
                    }
                    if (onlySB && hasStrR && !a.strInlineBad && a.inlineLen > 0 &&
                        !scanNoneObs[key]) {
                        CellInfo r = infoForType("string");
                        r.inlineLen = a.inlineLen;
                        return r;
                    }
                }
                if (a.shapes.empty()) {  // 紧凑并集：最大成员载荷 + 1B tag
                    long long payload = 0;
                    std::set<std::string> members;
                    bool ok = true, hasStr = false;
                    for (const std::string& t : a.types) {
                        const std::string nt = normalizeTypeName(t);
                        members.insert(nt);
                        if (nt == "none") {}
                        else if (nt == "string") {
                            hasStr = true;
                            if (a.strInlineBad || a.inlineLen < 0) ok = false;
                            else payload = std::max(payload, a.inlineLen);
                        } else {
                            const TInfo tp = parseTypeName(nt);
                            if (tp.kind == TKind::Int && tp.bits == 64 && !tp.big) payload = std::max(payload, 8LL);
                            else if (tp.kind == TKind::Float && tp.bits == 64) payload = std::max(payload, 8LL);
                            else ok = false;
                        }
                    }
                    (void)hasStr;
                    if (ok && members.size() >= 2 && payload > 0) {
                        CellInfo r;
                        r.kind = CellKind::UnionCompact;
                        r.inlineLen = payload;
                        for (const std::string& m : members) {
                            if (!r.unionTypes.empty()) r.unionTypes += ",";
                            r.unionTypes += m;
                        }
                        return r;
                    }
                }
                return ci;
            };
            const auto isParamSlotKey = [&](const std::string& key) {
                int f1 = -1, e1 = -1, s1 = -1;
                if (std::sscanf(key.c_str(), "%d:%d:%d", &f1, &e1, &s1) != 3) return false;
                if (f1 < 0 || f1 >= filePathsSize() || e1 < 0 || s1 < 0) return false;
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)f1]).parsed;
                if (e1 >= (int)pf2.functions.size()) return false;
                return s1 < (int)pf2.functions[(size_t)e1].params.size();
            };
            for (const auto& kv : cells) { cellInfoBySym[kv.first] = adjustInfo(kv.first, kv.second, promote(kv.second), false);
                if (cellInfoBySym[kv.first].kind == CellKind::Dyn && kv.first.find("rpS$") != std::string::npos) {
                    // 字面量池格：存储形态恒为定长字节内联，由 acc 类型集定型（死分支未查致 bad 时亦然）
                    bool onlyB = !kv.second.types.empty(), onlySB = !kv.second.types.empty();
                    for (const std::string& t : kv.second.types) {
                        const std::string nt = normalizeTypeName(t);
                        if (nt != "bytes") onlyB = false;
                        if (nt != "string" && nt != "bytes") onlySB = false;
                    }
                    if (onlySB && !kv.second.strInlineBad) {
                        CellInfo r = infoForType(onlyB ? "bytes" : "string");
                        r.inlineLen = std::max(kv.second.inlineLen, kv.second.bytesInlineLen);
                        if (r.inlineLen > 0) cellInfoBySym[kv.first] = r;
                    }
                }
            }
            for (const auto& kv : slots) {
                CellInfo ci = adjustInfo(kv.first, kv.second, promote(kv.second), isParamSlotKey(kv.first));
                if (paramIn.count(kv.first)) ci.nulTerm = false;  // 输入参数借入调用方缓冲，不带终止符
                slotInfoByKey[kv.first] = ci;
            }

            // 只读输入参数别名（04 篇）：收集一切写目标槽键，一趟全扫；
            // 输入参数未被任何写形态命中、签名种类原生时，调用方以指针直传原格（无拷贝槽）。
            std::set<std::string> writtenSlotKeys;
            {
                const auto rootIdxOf = [](const ParsedFile& p2, int idx) {
                    int guard = 0;
                    while (idx >= 0 && idx < (int)p2.exprs.size() && ++guard <= 64) {
                        const Expr& e = p2.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) { idx = e.a; continue; }
                        break;
                    }
                    return idx;
                };
                const auto noteWrittenExpr = [&](const ParsedFile& p2, int fid, int idx) {
                    const int r = rootIdxOf(p2, idx);
                    if (r < 0 || r >= (int)p2.exprs.size()) return;
                    const auto dk = resolveName(p2.exprs[(size_t)r], fid);
                    if (!dk.first && !dk.second.empty()) writtenSlotKeys.insert(dk.second);
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        if (isLocalish(vs.binding) && vs.slot >= 0) {
                            const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                            if (ow >= 0) writtenSlotKeys.insert(slotKeyOf(fid, ow, vs.slot));
                        }
                    }
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind == ExprKind::Assign && e.a >= 0) noteWrittenExpr(pf2, fid, e.a);
                        else if (e.kind == ExprKind::ArrowSeg && e.a >= 0) noteWrittenExpr(pf2, fid, e.a);
                    }
                    for (const CallSite& cs : pf2.calls) {
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        if (cs.targetFile >= filePathsSize()) continue;
                        const ParsedFile& tf = sys->file(sys->filePaths()[(size_t)cs.targetFile]).parsed;
                        if (cs.targetFunc >= (int)tf.functions.size()) continue;
                        const FunctionDecl& fnT2 = tf.functions[(size_t)cs.targetFunc];
                        // 出参写：调用点实参解析（exprIndex 形态在 exprs 中另行覆盖）
                        if (cs.exprIndex >= 0 && cs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ce = pf2.exprs[(size_t)cs.exprIndex];
                            for (size_t j = 0; j < ce.args.size(); ++j) {
                                const int pi = j < ce.callArgParams.size() ? ce.callArgParams[j] : -1;
                                if (pi >= 0 && pi < (int)fnT2.params.size() && fnT2.params[(size_t)pi].output)
                                    noteWrittenExpr(pf2, fid, ce.args[j]);
                            }
                        }
                    }
                    for (const Stmt& st : pf2.stmts) {
                        if (st.kind == StmtKind::DestructureStmt)
                            for (const int ni : st.destructureNames) noteWrittenExpr(pf2, fid, ni);
                        else if (st.kind == StmtKind::DeleteStmt || st.kind == StmtKind::BindStmt)
                            noteWrittenExpr(pf2, fid, st.expr);
                    }
                }
            }
            // 函数签名：输入取实参并集，输出取体内赋值并集
            for (int fid = 0; fid < filePathsSize(); ++fid) {
                const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf2.functions[(size_t)fi];
                    FnSig sig;
                    const int np = (int)fn.params.size();
                    sig.inKinds.assign((size_t)np, CellKind::Dyn);
                    sig.inAlias.assign((size_t)np, 0);
                    for (int pi = 0; pi < np; ++pi) {
                        if (fn.params[(size_t)pi].output) continue;
                        const auto it2 = paramIn.find(slotKeyOf(fid, fi, pi));
                        const CellInfo ci2 = it2 == paramIn.end() ? CellInfo{} : promote(it2->second);
                        // 字符串/字节参数格内无长度元数据时借入读需内联定长信息，暂不别名（见 beginFunc 信息叠加面）
                        if (ci2.kind != CellKind::I64 && ci2.kind != CellKind::F64 && ci2.kind != CellKind::Bool &&
                            ci2.kind != CellKind::I32 && ci2.kind != CellKind::I128 && ci2.kind != CellKind::F32 &&
                            ci2.kind != CellKind::Tuple) continue;
                        if (writtenSlotKeys.count(slotKeyOf(fid, fi, pi))) continue;
                        sig.inAlias[(size_t)pi] = 1;
                    }
                    sig.outKinds.assign((size_t)np, CellKind::Dyn);
                    sig.inTypes.assign((size_t)np, "");
                    sig.outTypes.assign((size_t)np, "");
                    sig.inShapes.assign((size_t)np, TupleShape{});
                    sig.outShapes.assign((size_t)np, TupleShape{});
                    for (int pi = 0; pi < np; ++pi) {
                        if (fn.params[(size_t)pi].output) {
                            const auto it = slots.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci = it == slots.end() ? CellInfo{} : promote(it->second);
                            if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                            sig.outKinds[(size_t)pi] = ci.kind;
                            sig.outTypes[(size_t)pi] = ci.typeName;
                            sig.outShapes[(size_t)pi] = ci.shape;
                        } else {
                            const auto it = paramIn.find(slotKeyOf(fid, fi, pi));
                            CellInfo ci = it == paramIn.end() ? CellInfo{} : promote(it->second);
                            if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                            sig.inKinds[(size_t)pi] = ci.kind;
                            sig.inTypes[(size_t)pi] = ci.typeName;
                            sig.inShapes[(size_t)pi] = ci.shape;
                        }
                    }
                    const long long key = ((long long)fid << 32) | (unsigned int)fi;
                    fnSigByKey[key] = sig;
                    fnSigBySym[functionSymbol(*sys, fid, fi)] = sig;
                }
            }
            // 输出参数格相容性：签名原生输出与实参格必须同型，不合者降级动态格/签名
            const auto infoKeyOf = [this](bool isCell, const std::string& key) -> std::string {
                if (key.empty()) return "?";
                if (isCell) {
                    const auto it = cellInfoBySym.find(key);
                    if (it == cellInfoBySym.end()) return "dyn";
                    return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
                }
                const auto it = slotInfoByKey.find(key);
                if (it == slotInfoByKey.end()) return "dyn";
                return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
            };
            for (int round = 0; round < 4; ++round) {
                bool changed = false;
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                        const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                        FnSig& sig = fnSigByKey[((long long)cs.targetFile << 32) | (unsigned int)cs.targetFunc];
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                            if (pi < 0 || pi >= (int)fnT.params.size() || !fnT.params[(size_t)pi].output) continue;
                            const int ai = e.args[j];
                            if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                            const Expr& ae = pf2.exprs[(size_t)ai];
                            if (ae.kind != ExprKind::Name) continue;
                            const auto dk = resolveName(ae, fid);
                            if (dk.second.empty()) continue;
                            CellInfo outInfo;
                            outInfo.kind = sig.outKinds[(size_t)pi];
                            outInfo.typeName = sig.outTypes[(size_t)pi];
                            outInfo.shape = sig.outShapes[(size_t)pi];
                            const std::string want = std::to_string((int)outInfo.kind) + ":" + outInfo.typeName + ":" + shapeSigOf(outInfo.shape);
                            if (infoKeyOf(dk.first, dk.second) == want) continue;
                            if (outInfo.kind != CellKind::Dyn) {
                                sig.outKinds[(size_t)pi] = CellKind::Dyn;
                                sig.outTypes[(size_t)pi] = "";
                                sig.outShapes[(size_t)pi] = TupleShape{};
                                changed = true;
                            }
                            // 实参格与（降级后的）签名不合 → 实参格动态化
                            if (infoKeyOf(dk.first, dk.second) != want || outInfo.kind == CellKind::Dyn) {
                                CellInfo dyn;
                                if (dk.first) cellInfoBySym[dk.second] = dyn;
                                else slotInfoByKey[dk.second] = dyn;
                                changed = true;
                            }
                        }
                    }
                }
                if (!changed) break;
            }
            // 捕获集（04 篇 4.3）：内层函数实际引用到的外层槽（属主 != 自身）为直接捕获；
            // 调用边固定点上传：F 调 G 时，G 的捕获中属主位于 F 的 enclosing 链上的槽并入 F（转发）。
            {
                std::map<long long, std::set<std::pair<int, int>>> capSets;
                const auto keyOf2 = [](int fid, int fi) { return ((long long)fid << 32) | (unsigned int)fi; };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        auto& set = capSets[keyOf2(fid, fi)];
                        for (const Expr& e : pf2.exprs) {
                            if (e.encFunc != fi || e.bindParam < 0 || !isLocalish(e.bindKind)) continue;
                            const int ow = e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc;
                            if (ow >= 0 && ow != fi) set.insert({ow, e.bindParam});
                        }
                        for (const VarStmt& vs : pf2.variables) {
                            if (vs.enclosingFunc != fi) continue;
                            if (isLocalish(vs.binding) && vs.slot >= 0) {
                                const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                                if (ow >= 0 && ow != fi) set.insert({ow, vs.slot});
                            }
                            if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0) {
                                const int vo = vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc;
                                if (vo >= 0 && vo != fi) set.insert({vo, vs.valueSlot});
                            }
                        }
                    }
                }
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (int fid = 0; fid < filePathsSize(); ++fid) {
                        const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                        for (const CallSite& cs : pf2.calls) {
                            if (cs.targetFile != fid || cs.targetFunc < 0 || cs.enclosingFunc < 0) continue;
                            if (cs.targetFunc >= (int)pf2.functions.size() || cs.enclosingFunc >= (int)pf2.functions.size()) continue;
                            const int F = cs.enclosingFunc;
                            auto& dst = capSets[keyOf2(fid, F)];
                            for (const auto& pr : capSets[keyOf2(fid, cs.targetFunc)]) {
                                const int A = pr.first;
                                if (A == F) continue;
                                bool onChain = false;
                                for (int x = pf2.functions[(size_t)F].parentFunc; x >= 0 && x < (int)pf2.functions.size();
                                     x = pf2.functions[(size_t)x].parentFunc)
                                    if (x == A) { onChain = true; break; }
                                if (onChain && dst.insert(pr).second) grew = true;
                            }
                        }
                    }
                }
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        std::vector<CaptureInfo> v;
                        for (const auto& pr : capSets[keyOf2(fid, fi)]) {
                            CaptureInfo ci;
                            ci.owner = pr.first;
                            ci.slot = pr.second;
                            const auto it = slotInfoByKey.find(slotKeyOf(fid, pr.first, pr.second));
                            const CellInfo inf = it == slotInfoByKey.end() ? CellInfo{} : it->second;
                            ci.withComp = inf.kind == CellKind::Dyn || (inf.kind == CellKind::Str && inf.inlineLen < 0);
                            v.push_back(ci);
                        }
                        if (!v.empty()) {
                            capturesByKey[keyOf2(fid, fi)] = v;
                            capturesBySym[functionSymbol(*sys, fid, fi)] = v;
                        }
                    }
                }
            }

        }

        Emitter::CellInfo Emitter::promote(const Acc& a) {
                CellInfo info;
                if (a.bad || !a.hasAssign || a.types.size() != 1) return info;
                const std::string tn = normalizeTypeName(*a.types.begin());
                for (const std::string& rt : a.readTypes)
                    if (normalizeTypeName(rt) != tn) return info;
                if (tn == "tuple") {
                    std::set<std::string> sigs;
                    TupleShape one;
                    for (const TupleShape& sh : a.shapes) {
                        if (sigs.insert(shapeSigOf(sh)).second) one = sh;
                    }
                    if (sigs.size() != 1) return info;
                    for (const std::string& et : one.elemTypes)
                        if (!isPlainNativeType(et) || et == "tuple") return info;
                    return tupleInfo(one);
                }
                if (!isPlainNativeType(tn)) return info;
                info = infoForType(tn);
                // 内容恒定已知字符串按字节数内联存放、末尾无 \0（08 篇：编译期已知字面量长度
                // 非运行时元数据）；长度编译期不可决定者末尾必带 \0——包括末尾变量，
                // 不得靠栈底/RSP 位置定长（后端优化与寄存器溢出会破坏位置假设）
                if (tn == "string" && !a.strInlineBad && a.inlineLen > 0) info.inlineLen = a.inlineLen;
                else if (tn == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) info.inlineLen = a.bytesInlineLen;
                else if (tn == "string") info.nulTerm = true;
                return info;
            }


        Emitter::CellInfo Emitter::sigInfoOf(const long long key, bool output, int pi) {
            CellInfo info;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return info;
            const FnSig& s = it->second;
            if (output) {
                if (pi < 0 || pi >= (int)s.outKinds.size()) return info;
                info.kind = s.outKinds[(size_t)pi]; info.typeName = s.outTypes[(size_t)pi]; info.shape = s.outShapes[(size_t)pi];
            } else {
                if (pi < 0 || pi >= (int)s.inKinds.size()) return info;
                info.kind = s.inKinds[(size_t)pi]; info.typeName = s.inTypes[(size_t)pi]; info.shape = s.inShapes[(size_t)pi];
            }
            return info;
        }

        bool Emitter::sigIsNativeAbi(const long long key, const FunctionDecl& fn) {
            if (fn.params.empty()) return false;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return false;
            const FnSig& s = it->second;
            for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                const CellKind k = fn.params[pi].output ? s.outKinds[pi] : s.inKinds[pi];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool Emitter::sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn) {
            if (fn.params.empty()) return false;
            const auto it = fnSigBySym.find(sym);
            if (it == fnSigBySym.end()) return false;
            const FnSig& sg = it->second;
            if (sg.inKinds.size() != fn.params.size()) return false;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                const CellKind k = fn.params[i].output ? sg.outKinds[i] : sg.inKinds[i];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool Emitter::isInt64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "int-64";
        }

        bool Emitter::isFloat64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "float-64";
        }

        bool Emitter::isStringTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "string";
        }

        bool Emitter::isBytesTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bytes";
        }

        bool Emitter::isBoolTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bool";
        }

        std::string Emitter::singleTypeOf(int ix) const {
            if (!pf || ix < 0 || ix >= (int)pf->exprs.size()) return "";
            const std::vector<std::string>& ts = pf->exprs[(size_t)ix].typeSet;
            return ts.size() == 1 ? normalizeTypeName(ts[0]) : std::string();
        }

    }  // namespace detail
}  // namespace rp::cli
