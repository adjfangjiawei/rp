#include "CodegenEmitter.h"
#include "KindsEmitter.h"

// Emitter 方法定义：槽格分类与类型信息（computeKinds 等）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        int EmitterKinds::tyBits(const std::string& ty) {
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
            if (ti.kind == TKind::Tuple) return shape.empty() ? dynGone<std::string>("llvmTy-tuple-empty") : shape.llvmTy;
            if (ti.kind == TKind::Int) return ti.bits <= 32 ? "i32" : ti.bits <= 64 ? "i64" : "i128";
            if (ti.kind == TKind::Float) return ti.bits == 32 && !ti.big ? "float" : "double";
            return dynGone<std::string>("llvmTy-unknown");  // 极严重(已删路径): 未知类型原回退通用值盒, 已删, 命中即崩溃
        }

        CellKind EmitterKinds::kindForType(const std::string& name) {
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

        TupleShape Emitter::shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok) {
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

        CellInfo EmitterKinds::infoForType(const std::string& nameIn) {
            CellInfo info;
            const std::string name = normalizeTypeName(nameIn);
            const TInfo ti = parseTypeName(name);
            if (ti.kind == TKind::Other || ti.kind == TKind::Tuple) return info;
            info.kind = kindForType(name);
            info.typeName = name;
            return info;
        }

        CellInfo EmitterKinds::tupleInfo(const TupleShape& sh) {
            CellInfo info;
            if (sh.empty()) return info;
            info.kind = CellKind::Tuple;
            info.typeName = "tuple";
            info.shape = sh;
            return info;
        }

        std::string KindsEmitter::tyForInfo(const CellInfo& info) {
            if (info.kind == CellKind::Dyn) return em_.dynGone<std::string>("tyForInfo-dyn");  // 极严重(已删路径): 动态格类型原为通用值盒, 已删, 命中即崩溃
            if (info.kind == CellKind::Tuple) return info.shape.llvmTy;
            if ((info.kind == CellKind::Str || info.kind == CellKind::Bytes) && info.inlineLen >= 0) {
                if (info.inlineTerm) em_.termGone("termadd:tyForInfo-width");
                return "[" + std::to_string(info.inlineLen + (info.inlineTerm ? 1 : 0)) + " x i8]";
            }
            if (info.kind == CellKind::UnionCompact)
                return "[" + std::to_string(info.inlineLen + 1) + " x i8]";  // payload + 尾随 1B tag
            if (info.kind == CellKind::Tagged) return "i8";  // 来源选择位：格内只存 1B 字面量下标
            return em_.llvmTyForType(info.typeName, TupleShape{});
        }

        std::string EmitterKinds::zeroTextForInfo(const CellInfo& info) {
            switch (info.kind) {
                case CellKind::None: return "0";
                case CellKind::Bool: return "false";
                case CellKind::I32: case CellKind::I64: case CellKind::I128: return "0";
                case CellKind::F32: case CellKind::F64: return "0.000000e+00";
                case CellKind::Tagged: return "0";
                case CellKind::Str: return info.inlineLen >= 0 ? "zeroinitializer" : "{ ptr null }";
                case CellKind::Bytes: return info.inlineLen >= 0 ? "zeroinitializer" : "{ ptr null, i64 0, i64 0, i64 0 }";
                default: return "zeroinitializer";
            }
        }

        bool EmitterKinds::parseConstLen(const std::string& t, long long& out) {
            if (t.empty() || t.find_first_not_of("0123456789") != std::string::npos) return false;
            try { out = std::stoll(t); } catch (...) { return false; }
            return true;
        }

        int EmitterKinds::provOf(const std::string& ptr) const {
            const auto it = cellProv.find(ptr);
            return it == cellProv.end() ? -1 : it->second;
        }

        void KindsEmitter::setCellLen(const std::string& ptr, const std::string& lenText, int valExpr) {
            long long cl = -1;
            if (em_.parseConstLen(lenText, cl)) { em_.cellLen[ptr] = cl; return; }
            if (valExpr >= 0) {
                const long long L = em_.exprStrLen(valExpr);
                if (L >= 0) { em_.cellLen[ptr] = L; return; }
            }
            em_.cellLen.erase(ptr);
        }

        void KindsEmitter::setCellStrLen(const std::string& ptr, const std::string& lenText, int valExpr) {
            // 并集格字符串成员长度：只由字符串写登记/失效，非字符串成员写不擦（见 storeUnionCompact）
            long long cl = -1;
            if (em_.parseConstLen(lenText, cl)) { em_.cellStrLen[ptr] = cl; return; }
            if (valExpr >= 0) {
                const long long L = em_.exprStrLen(valExpr);
                if (L >= 0) { em_.cellStrLen[ptr] = L; return; }
            }
            em_.cellStrLen.erase(ptr);
        }

        CellFacts EmitterKinds::snapFacts() const { return CellFacts{cellProv, cellLen, cellStrLen, unionFreshZero}; }

        void EmitterKinds::restoreFacts(const CellFacts& f) {
            cellProv = f.prov;
            cellLen = f.len;
            cellStrLen = f.slen;
            unionFreshZero = f.freshZero;
        }

        void EmitterKinds::mergeFactMaps(auto& a, const auto& b) {
            for (auto it = a.begin(); it != a.end();) {
                const auto jt = b.find(it->first);
                if (jt == b.end() || jt->second != it->second) { Emitter::dynGone<void>("slowpath-facts-merge-drop"); it = a.erase(it); }  // 慢路径桩：汇合侧事实缺失/不一致丢弃来源/长度事实
                else ++it;
            }
        }

        CellFacts EmitterKinds::mergeFacts(CellFacts a, const CellFacts& b) {
            mergeFactMaps(a.prov, b.prov);
            mergeFactMaps(a.len, b.len);
            mergeFactMaps(a.slen, b.slen);
            for (auto it = a.freshZero.begin(); it != a.freshZero.end();)
                if (!b.freshZero.count(*it)) { Emitter::dynGone<void>("slowpath-facts-merge-freshzero"); it = a.freshZero.erase(it); } else ++it;  // 慢路径桩：新鲜零汇合取交（任一侧写过即不再新鲜）
            return a;
        }

        bool EmitterKinds::isPlainNativeType(const std::string& name) {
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

        std::string EmitterKinds::stripCopySuffix(std::string sym) {
            for (const char* suf : {"$ik", "$k"}) {
                const size_t p = sym.rfind(suf);
                if (p != std::string::npos && p + std::string(suf).size() < sym.size() &&
                    sym.find_first_not_of("0123456789", p + std::string(suf).size()) == std::string::npos)
                    return sym.substr(0, p);
            }
            return sym;
        }

        std::string EmitterKinds::shapeSigOf(const TupleShape& sh) {
            std::string k;
            for (const std::string& t : sh.elemTypes) { if (!k.empty()) k += ","; k += t; }
            return k;
        }

        std::string slotKeyOf(int fid, int enc, int slot) {
                return std::to_string(fid) + ":" + std::to_string(enc) + ":" + std::to_string(slot);
            }

        void addTypes(Emitter::Acc& a, const std::vector<std::string>& ts) {
                a.hasAssign = true;
                if (ts.empty()) { Emitter::dynGone<void>("slowpath-addtypes-empty"); a.bad = true; return; }  // 慢路径桩：空类型集并入即整格判坏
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


        bool EmitterKinds::sigIsNativeAbi(const long long key, const FunctionDecl& fn) {
            // 存储形态目标（funcAddrStoredTarget）按其 FnSig 定型：逐点常量折叠后经直调进入，
            // 统一值盒签名已删不再复活；折叠不了的间接调用在发射点落旧路径桩，与此处无关
            if (fn.params.empty()) return false;
            const auto it = fnSigByKey.find(key);
            if (it == fnSigByKey.end()) return false;
            const FnSig& s = it->second;
            for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                // 常量化函数值参数不进签名（不落格、不传操作数），不参与原生 ABI 判定
                if (!fn.params[pi].output && fn.params[pi].paramFuncValue && fn.params[pi].paramFuncConstFile >= 0) continue;
                const CellKind k = fn.params[pi].output ? s.outKinds[pi] : s.inKinds[pi];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        bool EmitterKinds::sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn) {
            // 同 sigIsNativeAbi：存储目标按 FnSig 定型（折叠直调），不复活值盒签名
            if (fn.params.empty()) return false;
            const auto it = fnSigBySym.find(sym);
            if (it == fnSigBySym.end()) return false;
            const FnSig& sg = it->second;
            if (sg.inKinds.size() != fn.params.size()) return false;
            for (size_t i = 0; i < fn.params.size(); ++i) {
                // 常量化函数值参数不进签名（不落格、不传操作数），不参与原生 ABI 判定
                if (!fn.params[i].output && fn.params[i].paramFuncValue && fn.params[i].paramFuncConstFile >= 0) continue;
                const CellKind k = fn.params[i].output ? sg.outKinds[i] : sg.inKinds[i];
                if (k == CellKind::Dyn) return false;
            }
            return true;
        }

        void EmitterKinds::detachFreshForCellLoad(const std::string& v) {
            // 影子拷入原生格：源值仅被读引用，摘除新鲜登记免后续误判为可移动/可释放临时值
            freshStr.erase(v); freshTypedStr.erase(v); freshTypedBytes.erase(v);
        }
    }  // namespace detail
}  // namespace rp::cli
