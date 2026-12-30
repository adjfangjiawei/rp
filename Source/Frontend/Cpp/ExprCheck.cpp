// 表达式层静态检查（第 1、2、4、6 篇）：类型集推断与使用点逐成员对校验。
// 变量的类型集随流跟踪（赋值坍缩、分支汇合叠加、type(a)== 守卫收窄）；
// 函数参数类型由全部调用点实参并集迭代求得（无标注参数的必然结果，见第 4 篇）。
// 未知类型（空集）全程宽容：放行使用点，留待运行期标签分派；
// 已知成员有一不通过即编译期报错（有一成员不通过就报错，第 2 篇）。
#include "ModuleInternal.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <map>
#include <unordered_set>

namespace rp::modules {

    namespace {

        using TypeSet = std::vector<std::string>;   // 排序去重后的类型名集


        bool isIntType(const std::string& t) { return parseTypeName(t).kind == TKind::Int; }

        void setNormalize(TypeSet& s) {
            std::sort(s.begin(), s.end());
            s.erase(std::unique(s.begin(), s.end()), s.end());
        }
        TypeSet setOf1(const std::string& one) { return {one}; }
        bool setUnionInto(TypeSet& dst, const TypeSet& src) {
            const size_t before = dst.size();
            dst.insert(dst.end(), src.begin(), src.end());
            setNormalize(dst);
            return dst.size() != before;
        }
        bool setContains(const TypeSet& s, const std::string& t) {
            return std::binary_search(s.begin(), s.end(), t);
        }

        bool validUtf8(const std::string& s) {
            const auto* p = reinterpret_cast<const unsigned char*>(s.data());
            const size_t n = s.size();
            size_t i = 0;
            while (i < n) {
                const unsigned char c = p[i];
                if (c < 0x80) { ++i; continue; }
                size_t cont = 0;
                uint32_t cp = 0;
                if ((c & 0xE0) == 0xC0) { cont = 1; cp = c & 0x1F; if (cp < 2) return false; }
                else if ((c & 0xF0) == 0xE0) { cont = 2; cp = c & 0x0F; }
                else if ((c & 0xF8) == 0xF0) { cont = 3; cp = c & 0x07; }
                else return false;
                if (i + cont >= n) return false;
                for (size_t k = 1; k <= cont; ++k) {
                    const unsigned char cc = p[i + k];
                    if ((cc & 0xC0) != 0x80) return false;
                    cp = (cp << 6) | (cc & 0x3F);
                }
                if (cont == 2 && cp < 0x800) return false;
                if (cont == 3 && cp < 0x10000) return false;
                if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
                i += cont + 1;
            }
            return true;
        }

        // ---- 成员对校验（第 2 篇）：一对 (左类型, 右类型) 能否做 op，结果类型 ----
        enum class BinOpX : uint8_t {
            Add, Sub, Mul, DivR, DivI, Mod, Pow, ShL, ShR, Append, Remove, And, Or,
            Eq, Ne, Lt, Le, Gt, Ge, DivF, LogT, Tetr, InvTetr
        };
        enum class PairFail { None, Generic, BoolArith, BoolOrder, NoneOrder, Logical, StringDown, ShiftCount };
        struct PairRes { bool ok = false; std::string result; PairFail fail = PairFail::Generic; };

        PairRes arithPair(BinOpX op, const std::string& ta, const std::string& tb) {
            const TInfo A = parseTypeName(ta);
            const TInfo B = parseTypeName(tb);
            const bool same = ta == tb;
            const auto ok = [](const std::string& r) { return PairRes{true, r, PairFail::None}; };
            const auto bad = [](PairFail f) { return PairRes{false, {}, f}; };
            switch (op) {
                case BinOpX::Add:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    if (same && A.kind == TKind::String) return ok("string");
                    if (same && A.kind == TKind::Bytes) return ok("bytes");
                    if (A.kind == TKind::Bytes && B.kind == TKind::String) return ok("bytes");
                    return bad(PairFail::Generic);
                case BinOpX::Sub:
                case BinOpX::Mul:
                case BinOpX::Pow:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivR:
                    if (same && A.kind == TKind::Int) return ok("float-64");
                    if (same && A.kind == TKind::Float) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivI:
                case BinOpX::Mod:
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::DivF:   // ↓↓ 浮点除法
                    if (A.kind == TKind::String || B.kind == TKind::String) return bad(PairFail::StringDown);
                    if (same && A.kind == TKind::Int) return ok("float-64");
                    if (same && A.kind == TKind::Float) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::LogT:   // ↓↓↓ 对数
                    if (A.kind == TKind::String || B.kind == TKind::String) return bad(PairFail::StringDown);
                    if (same && (A.kind == TKind::Int || A.kind == TKind::Float)) return ok(A.big ? ta : "float-64");
                    return bad(PairFail::Generic);
                case BinOpX::Tetr:   // ↑↑↑↑（四个以上）
                    if (same && A.kind == TKind::Int) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::InvTetr:   // ↓↓↓↓（四个以上）
                    if (A.kind == TKind::Int && B.kind == TKind::Int) return ok("int-64");
                    return bad(PairFail::Generic);
                case BinOpX::ShL:
                case BinOpX::ShR:
                    if (B.kind != TKind::Int) return bad(PairFail::ShiftCount);
                    if (A.kind == TKind::Int || A.kind == TKind::Float || A.kind == TKind::String || A.kind == TKind::Bytes) return ok(ta);
                    return bad(PairFail::Generic);
                case BinOpX::Append:
                    if (A.kind == TKind::String && (B.kind == TKind::String || B.kind == TKind::Int)) return ok("string");
                    if (A.kind == TKind::Bytes && (B.kind == TKind::Bytes || B.kind == TKind::String || B.kind == TKind::Int)) return ok("bytes");
                    return bad(PairFail::Generic);
                case BinOpX::Remove:
                    if ((A.kind == TKind::String || A.kind == TKind::Bytes) &&
                        (B.kind == TKind::String || B.kind == TKind::Bytes || B.kind == TKind::Int)) return ok(ta);
                    return bad(PairFail::Generic);
                default:
                    return bad(PairFail::Generic);
            }
        }

        PairRes validatePair(BinOpX op, const std::string& ta, const std::string& tb) {
            const TInfo A = parseTypeName(ta);
            const TInfo B = parseTypeName(tb);
            const auto ok = [](const std::string& r) { return PairRes{true, r, PairFail::None}; };
            const auto bad = [](PairFail f) { return PairRes{false, {}, f}; };
            const bool isOrder = op == BinOpX::Lt || op == BinOpX::Le || op == BinOpX::Gt || op == BinOpX::Ge;
            if (op == BinOpX::Eq || op == BinOpX::Ne) {
                if (A.kind == TKind::None || B.kind == TKind::None) return ok("bool");   // none 与一切相等比较放行（运行期按标签）
                if (ta != tb) return bad(PairFail::Generic);
                return ok("bool");
            }
            if (op == BinOpX::And || op == BinOpX::Or) {
                if (A.kind == TKind::Bool && B.kind == TKind::Bool) return ok("bool");
                return bad(PairFail::Logical);
            }
            if (isOrder) {
                if (A.kind == TKind::None || B.kind == TKind::None) return bad(PairFail::NoneOrder);
                if (A.kind == TKind::Bool && B.kind == TKind::Bool) return bad(PairFail::BoolOrder);
                if (ta != tb) return bad(PairFail::Generic);
                if (A.kind == TKind::Int || A.kind == TKind::Float || A.kind == TKind::String || A.kind == TKind::Bytes) return ok("bool");
                return bad(PairFail::Generic);
            }
            // 算术类
            if (A.kind == TKind::Bool || B.kind == TKind::Bool) return bad(PairFail::BoolArith);
            if (A.kind == TKind::None && B.kind == TKind::None) return arithPair(op, "int-64", "int-64");
            if (A.kind == TKind::None) {
                if (op == BinOpX::ShL || op == BinOpX::ShR) return bad(PairFail::Generic);   // none 不能作被移位对象外的计数侧（左 none 无意义）
                return arithPair(op, tb, tb);
            }
            if (B.kind == TKind::None) {
                if (op == BinOpX::ShL || op == BinOpX::ShR) return ok(ta);   // 移 0 位
                return arithPair(op, ta, ta);
            }
            return arithPair(op, ta, tb);
        }

        // 单名变量是否栈上绑定（第 8 篇栈纪律）：局部/参数/循环与初始化局部、块变量单元。
        // 模块真全局/专有全局单元与导入别名（bindRec>=0，落源全局格）不算栈上。
        bool isStackNameVar(const Expr& e) {
            if (e.kind != ExprKind::Name || e.parts.size() != 1 || e.bindModule || e.bindFuncOnly || e.bindRec >= 0)
                return false;
            switch (e.bindKind) {
                case VarBinding::Local: case VarBinding::Param: case VarBinding::LoopLocal:
                case VarBinding::InitLocal: case VarBinding::BlockGlobal:
                case VarBinding::LiteralGlobal: return true;  // 字面量池格同为静态存储，变长操作同禁
                default: return false;
            }
        }

        // 变量在某位置之后是否还有使用（同格引用/用户调用/同名变量记录/delete/bind）：
        // 变长箭头写回若目标此后不再被使用则不可观察，不算违规（第 8 篇死后变长放行）。
        bool nameUsedAfterLoc(const ParsedFile& pf, const Expr& self, const Location& afterLoc) {
            if (self.parts.empty()) return true;
            const std::string& nm = self.parts[0];
            const auto after = [&](const Location& l) {
                return l.line > afterLoc.line || (l.line == afterLoc.line && l.col > afterLoc.col);
            };
            const auto sameVar = [&](const Expr& x) -> bool {
                if ((x.kind != ExprKind::Name && x.kind != ExprKind::DotIndex) || x.parts.empty() || x.parts[0] != nm)
                    return false;
                if (x.bindKind != self.bindKind) return false;
                switch (x.bindKind) {
                    case VarBinding::LiteralGlobal: case VarBinding::BlockGlobal:
                    case VarBinding::TrueGlobal: case VarBinding::PrivateGlobal:
                        return x.bindCellName == self.bindCellName && x.bindFile == self.bindFile;
                    default: {
                        const int xo = x.bindOwnerFunc >= 0 ? x.bindOwnerFunc : x.encFunc;
                        const int so = self.bindOwnerFunc >= 0 ? self.bindOwnerFunc : self.encFunc;
                        return x.bindParam == self.bindParam && xo == so;
                    }
                }
            };
            for (const Expr& x : pf.exprs) {
                if (!after(x.location)) continue;
                if (x.kind == ExprKind::Call && x.callSite >= 0) return true;
                if (sameVar(x)) return true;
            }
            const bool localSelf = self.bindKind == VarBinding::Local || self.bindKind == VarBinding::Param ||
                                   self.bindKind == VarBinding::LoopLocal || self.bindKind == VarBinding::InitLocal;
            const int selfOwner = self.bindOwnerFunc >= 0 ? self.bindOwnerFunc : self.encFunc;
            for (const VarStmt& w : pf.variables) {
                if (!after(w.location)) continue;
                const std::string wn = w.lhsParts.empty() ? w.name : w.lhsParts[0];
                if (wn != nm) continue;
                if (localSelf && w.enclosingFunc != selfOwner) continue;
                return true;
            }
            for (const Stmt& s : pf.stmts) {
                if (!after(s.location)) continue;
                if (s.kind == StmtKind::DeleteStmt && s.deleteName == nm) return true;
                if (s.kind == StmtKind::BindStmt && s.bindName == nm) return true;
            }
            return false;
        }

    }  // namespace

        // ---- 检查助手（自由函数，原为 checkExpressions 内的无捕获 lambda；类型同上移） ----
        // 编译期可决定的已知序列（字节内容/长度范围）：下标越界读与 str() 非 UTF-8 的编译期判定用。
        // lo=最小逻辑下标（≤0，向左补齐后为负），hi=最大逻辑下标；hasBytes 时 bytes 与 [lo,hi] 对齐。
        struct KnownSeq {
            long long lo = 0;
            long long hi = -1;
            bool hasBytes = false;
            std::vector<unsigned char> bytes;
            bool operator==(const KnownSeq& o) const {
                return lo == o.lo && hi == o.hi && hasBytes == o.hasBytes && bytes == o.bytes;
            }
        };

        struct TypeEnv {
            std::unordered_map<std::string, TypeSet> types;
            std::unordered_map<std::string, KnownSeq> seqs;
            std::unordered_map<std::string, long long> ints;   // 编译期已知整数值（重复计数/下标负性判定用）
            std::unordered_map<std::string, std::vector<std::optional<KnownSeq>>> elemSeqs;  // 元组各元素已知序列
            std::unordered_set<std::string> deadInts;          // ints 覆盖层删除标记（挡下层，语义同 deadSeqs）
            std::unordered_set<std::string> deadElemSeqs;
            std::unordered_map<std::string, std::string> typeOf;   // 变量 -> 它存的是 type(谁) 的谁的键（守卫隔层追踪）
            std::unordered_map<std::string, std::unordered_set<std::string>> typeOfRev;  // 值 -> 本层出处键集（typeOfEraseValue 反查，免整表扫描）
            // 覆盖层：写入只进上三表，读取经回退链（base）看全局格。原实现每函数整表拷贝全局格再合并，
            // 成本 O(F·全局键数）×轮数；覆盖层使拷贝/合并均为 O(本函数触键数）（global_cross 场景）。
            const TypeEnv* base = nullptr;
            std::unordered_set<std::string> deadSeqs;    // 本层已删 base 的键：回退查询须挡住、合并回全局格时须扣除
            // deadInts/deadElemSeqs 同上（ints/elemSeqs 的覆盖层删除标记），声明见上
            std::unordered_set<std::string> deadTypeOf;
            TypeSet& operator[](const std::string& k) {
                auto it = types.find(k);
                if (it != types.end()) return it->second;
                if (base) {  // 首触从回退链种入（读改写语义与整表拷贝等价；整表赋值随后覆盖不影响结果）
                    const TypeEnv* e = base;
                    while (e) {
                        const auto bit = e->types.find(k);
                        if (bit != e->types.end()) return types.emplace(k, bit->second).first->second;
                        e = e->base;
                    }
                }
                return types[k];
            }
        };

        // 编译期长度/整数事实（与 parTypes 同轮迭代）：参数事实 = 全部调用点一致才保留；
        // 返回事实 = 函数全部返回点（ReturnStmt 与体尾汇合）输出格事实一致才保留。
        struct ParSeqFact {
            bool seen = false, dead = false;
            std::optional<KnownSeq> v;
        };

        struct ParIntFact {
            bool seen = false, dead = false;
            std::optional<long long> v;
        };

        struct ParElemFact {
            bool seen = false, dead = false;
            std::vector<std::optional<KnownSeq>> v;
        };

        long long msOf(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
            return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
        }

        std::string keyOfCells(VarBinding kind, const std::string& scope, int file, int block,
                                   const std::string& cellName, int slot, int encFunc, int fid) {
            switch (kind) {
                case VarBinding::Param:
                case VarBinding::Local:
                case VarBinding::LoopLocal:
                case VarBinding::InitLocal:
                    return "L" + std::to_string(fid) + ":" + std::to_string(encFunc) + ":" + std::to_string(slot);
                case VarBinding::PrivateGlobal:
                    return "P" + std::to_string(fid) + ":" + std::to_string(encFunc) + ":" + cellName;
                case VarBinding::LiteralGlobal:
                    return "G" + std::to_string((int)kind) + ":" + scope + ":" + std::to_string(file) + ":" + cellName;
                case VarBinding::BlockGlobal:
                    return "G" + std::to_string((int)kind) + ":" + scope + ":" + std::to_string(file) + ":" +
                           std::to_string(block) + ":" + cellName;
                case VarBinding::TrueGlobal:
                    // 真全局只有一个（按作用域+文件+名唯一），块号不得入键：函数体内写、模块顶层读必须同键
                    return "G" + std::to_string((int)kind) + ":" + scope + ":" + std::to_string(file) + ":" +
                           cellName;
                default:
                    return {};
            }
        }

        TypeSet envGet(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return {};
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->types.find(key);
                if (it != e->types.end()) return it->second;
                e = e->base;
            }
            return {};
        }

        size_t envMemberTotal(const TypeEnv& env) {
            size_t n = 0;
            for (const auto& kv : env.types) n += kv.second.size();
            return n;
        }

        std::optional<std::string> chainTypeOf(const TypeEnv& env, const std::string& key) {
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->typeOf.find(key);
                if (it != e->typeOf.end()) return it->second;
                if (e->deadTypeOf.count(key)) return std::nullopt;
                e = e->base;
            }
            return std::nullopt;
        }

        std::optional<KnownSeq> chainSeq(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return std::nullopt;
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->seqs.find(key);
                if (it != e->seqs.end()) return std::optional<KnownSeq>(it->second);
                if (e->deadSeqs.count(key)) return std::nullopt;
                e = e->base;
            }
            return std::nullopt;
        }

        void seqErase(TypeEnv& env, const std::string& key) {
            env.seqs.erase(key);
            if (env.base) env.deadSeqs.insert(key);
        }

        std::optional<long long> chainInt(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return std::nullopt;
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->ints.find(key);
                if (it != e->ints.end()) return it->second;
                if (e->deadInts.count(key)) return std::nullopt;
                e = e->base;
            }
            return std::nullopt;
        }

        std::optional<std::vector<std::optional<KnownSeq>>> chainElems(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return std::nullopt;
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->elemSeqs.find(key);
                if (it != e->elemSeqs.end()) return it->second;
                if (e->deadElemSeqs.count(key)) return std::nullopt;
                e = e->base;
            }
            return std::nullopt;
        }

        void intErase(TypeEnv& env, const std::string& key) {
            env.ints.erase(key);
            if (env.base) env.deadInts.insert(key);
        }

        void elemErase(TypeEnv& env, const std::string& key) {
            env.elemSeqs.erase(key);
            if (env.base) env.deadElemSeqs.insert(key);
        }

        void typeOfRevEraseKey(TypeEnv& env, const std::string& key) {
            const auto it = env.typeOf.find(key);
            if (it == env.typeOf.end()) return;
            const auto rit = env.typeOfRev.find(it->second);
            if (rit != env.typeOfRev.end()) {
                rit->second.erase(key);
                if (rit->second.empty()) env.typeOfRev.erase(rit);
            }
            env.typeOf.erase(it);
        }

        void typeOfEraseValue(TypeEnv& env, const std::string& val) {
            const auto rit = env.typeOfRev.find(val);
            if (rit != env.typeOfRev.end()) {
                for (const std::string& k : rit->second) env.typeOf.erase(k);
                env.typeOfRev.erase(rit);
            }
            const TypeEnv* e = env.base;
            while (e) {
                const auto bit = e->typeOfRev.find(val);
                if (bit != e->typeOfRev.end())
                    for (const std::string& k : bit->second) env.deadTypeOf.insert(k);
                e = e->base;
            }
        }

        void flattenTypeEnvInto(TypeEnv& dst, const TypeEnv& src, const TypeEnv* stopAt) {
            std::vector<const TypeEnv*> layers;
            for (const TypeEnv* e = &src; e; e = e->base) {
                layers.push_back(e);
                if (e == stopAt) break;
            }
            TypeEnv tmp;
            for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
                const TypeEnv& L = **it;
                for (const auto& [k, v] : L.types) tmp.types[k] = v;
                for (const std::string& k : L.deadSeqs)
                    if (!L.seqs.count(k)) { tmp.seqs.erase(k); tmp.deadSeqs.insert(k); }
                for (const auto& [k, v] : L.seqs) { tmp.seqs[k] = v; tmp.deadSeqs.erase(k); }
                for (const std::string& k : L.deadInts)
                    if (!L.ints.count(k)) { tmp.ints.erase(k); tmp.deadInts.insert(k); }
                for (const auto& [k, v] : L.ints) { tmp.ints[k] = v; tmp.deadInts.erase(k); }
                for (const std::string& k : L.deadElemSeqs)
                    if (!L.elemSeqs.count(k)) { tmp.elemSeqs.erase(k); tmp.deadElemSeqs.insert(k); }
                for (const auto& [k, v] : L.elemSeqs) { tmp.elemSeqs[k] = v; tmp.deadElemSeqs.erase(k); }
                for (const std::string& k : L.deadTypeOf)
                    if (!L.typeOf.count(k)) { tmp.typeOf.erase(k); tmp.deadTypeOf.insert(k); }
                for (const auto& [k, v] : L.typeOf) { tmp.typeOf[k] = v; tmp.deadTypeOf.erase(k); }
            }
            dst.types = std::move(tmp.types);
            dst.seqs = std::move(tmp.seqs);
            dst.ints = std::move(tmp.ints);
            dst.elemSeqs = std::move(tmp.elemSeqs);
            dst.deadInts = std::move(tmp.deadInts);
            dst.deadElemSeqs = std::move(tmp.deadElemSeqs);
            dst.typeOf = std::move(tmp.typeOf);
            dst.deadSeqs = std::move(tmp.deadSeqs);
            dst.deadTypeOf = std::move(tmp.deadTypeOf);
            dst.typeOfRev.clear();
            for (const auto& [k, v] : dst.typeOf) dst.typeOfRev[v].insert(k);
            dst.base = stopAt ? stopAt->base : nullptr;
        }

        TypeSet literalTypeOf(const Expr& e) {
            if (!e.basicType.empty()) return setOf1(normalizeTypeName(e.basicType));
            switch (e.basicKind) {
                case BasicKind::Bool: return setOf1("bool");
                case BasicKind::Int: return setOf1("int-64");
                case BasicKind::Float: return setOf1("float-64");
                case BasicKind::String: return setOf1("string");
                case BasicKind::Bytes: return setOf1("bytes");
                default: return setOf1("none");
            }
        }

        bool isLiteralZero(const Expr& e) {
            return e.kind == ExprKind::Literal &&
                   ((e.basicKind == BasicKind::Int && e.intText == "0") ||
                    (e.basicKind == BasicKind::Float && e.floatValue == 0.0));
        }

        bool literalIntInRange(const Expr& e, long long lo, long long hi) {
            // intText 为规范十进制串；超出 i64 直接判界外
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return true;
            const std::string& t = e.intText;
            size_t i = 0;
            bool neg = false;
            if (!t.empty() && t[0] == '-') { neg = true; i = 1; }
            __int128 v = 0;
            for (; i < t.size(); ++i) {
                v = v * 10 + (t[i] - '0');
                if (v > (__int128)4e18) return false;
            }
            const long long sv = neg ? -(long long)v : (long long)v;
            return sv >= lo && sv <= hi;
        }

        bool parseLitInt(const Expr& e, long long& out) {
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            const std::string& t = e.intText;
            if (t.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (t[0] == '-') { neg = true; i = 1; if (t.size() == 1) return false; }
            unsigned long long v = 0;
            for (; i < t.size(); ++i) {
                if (t[i] < '0' || t[i] > '9') return false;
                v = v * 10 + (unsigned long long)(t[i] - '0');
                if (v > 4000000000000000000ULL) return false;
            }
            out = neg ? -(long long)v : (long long)v;
            return true;
        }

        bool parseLitI128(const Expr& e, __int128& out) {
            if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
            const std::string& t = e.intText;
            if (t.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (t[0] == '-') { neg = true; i = 1; if (t.size() == 1) return false; }
            __int128 v = 0;
            for (; i < t.size(); ++i) {
                if (t[i] < '0' || t[i] > '9') return false;
                v = v * 10 + (t[i] - '0');
            }
            out = neg ? -v : v;
            return true;
        }

        bool intRangeOf(const TInfo& ti, __int128& mn, __int128& mx) {
            if (ti.kind != TKind::Int || ti.big || ti.bits < 1 || ti.bits >= 128) return false;
            mn = -((__int128)1 << (ti.bits - 1));
            mx = ((__int128)1 << (ti.bits - 1)) - 1;
            return true;
        }

        long long radixOf(const TInfo& ti) {
            if (ti.prefix == "hex-") return 16;
            if (ti.prefix == "binary-") return 2;
            if (ti.prefix.rfind("base-", 0) == 0 && ti.prefix.size() > 6) {
                const long long b = std::atoll(ti.prefix.substr(5, ti.prefix.size() - 6).c_str());
                return b >= 2 ? b : 10;
            }
            return 10;
        }

        bool checkedPowI128(__int128 base, long long exp, __int128& out) {
            __int128 r = 1;
            while (exp > 0) {
                if (exp & 1LL) { if (__builtin_mul_overflow(r, base, &r)) return true; }
                exp >>= 1;
                if (exp && __builtin_mul_overflow(base, base, &base)) return true;
            }
            out = r;
            return false;
        }

        std::optional<KnownSeq> fromBytes(const std::string& t) {
                    if (t.size() > (size_t)(1 << 20)) return std::nullopt;
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = (long long)t.size() - 1;
                    ks.hasBytes = true;
                    ks.bytes.assign(t.begin(), t.end());
                    return ks;
                }

        long long seqLenOf(const KnownSeq& ks) {
            return ks.hi - ks.lo + 1; }

        std::string floatRepr(double v) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.15g", v);
                    std::string out = buf;
                    if (std::strtod(buf, nullptr) != v) {
                        std::snprintf(buf, sizeof(buf), "%.17g", v);
                        out = buf;
                    }
                    if (out.find_first_of(".eEin") != std::string::npos) return out;
                    return out + ".0";
                }

        std::optional<long long> fitLL(__int128 v) {
                if (v > (__int128)4e18 || v < -(__int128)4e18) return std::nullopt;
                return (long long)v;
            }

        bool matchSignature(const FunctionDecl& fn, const std::vector<std::string>& argNames,
                                       int argCount, std::vector<int>& mapping) {
            // 调用只写输入参数（第 4 篇）：位置与具名实参只填输入参数，输出参数由左边落格。
            mapping.assign((size_t)argCount, -1);
            std::vector<char> taken(fn.params.size(), 0);
            int posNext = 0;
            static const std::string emptyStr;
            for (int ai = 0; ai < argCount; ++ai) {
                const std::string& an = ai < (int)argNames.size() ? argNames[(size_t)ai] : emptyStr;
                if (!an.empty()) {
                    int found = -1;
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                        if (fn.params[(size_t)pi].name == an && !taken[(size_t)pi] && !fn.params[(size_t)pi].output) { found = pi; break; }
                    if (found < 0) return false;
                    mapping[(size_t)ai] = found;
                    taken[(size_t)found] = 1;
                } else {
                    while (posNext < (int)fn.params.size() && (taken[(size_t)posNext] || fn.params[(size_t)posNext].output)) ++posNext;
                    if (posNext >= (int)fn.params.size()) return false;
                    const int pi = posNext++;
                    mapping[(size_t)ai] = pi;
                    taken[(size_t)pi] = 1;
                }
            }
            for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                if (!taken[(size_t)pi] && !fn.params[(size_t)pi].output && !fn.params[(size_t)pi].hasDefault) return false;
            return true;
        }

        void failPair(PairFail f, const Expr* L, const Expr* R, const std::string& ta, const std::string& tb,
                                 size_t laSize, size_t rbSize, const Location& loc) {
            switch (f) {
                case PairFail::BoolArith: throw Error(loc, "布尔不能参与算术");
                case PairFail::BoolOrder: throw Error(loc, "布尔不能比大小");
                case PairFail::NoneOrder: throw Error(loc, "none 不能比大小");
                case PairFail::Logical: throw Error(loc, "逻辑运算两侧必须是布尔值");
                case PairFail::StringDown: throw Error(loc, "字符串没有 ↓ 运算");
                case PairFail::ShiftCount: throw Error(loc, "位数必须是非负整数");
                case PairFail::Generic:
                case PairFail::None: break;
            }
            const auto nameOf = [](const Expr* e) -> std::string {
                return (e && e->kind == ExprKind::Name && e->parts.size() == 1) ? e->parts[0] : std::string{};
            };
            const std::string ln = nameOf(L), rn = nameOf(R);
            if (!ln.empty() && laSize > 1) throw Error(loc, ln + " 可能是 " + ta);
            if (!rn.empty() && rbSize > 1) throw Error(loc, rn + " 可能是 " + tb);
            throw Error(loc, "类型不同");
        }

        std::string nameOf(const Expr* e) {
                return (e && e->kind == ExprKind::Name && e->parts.size() == 1) ? e->parts[0] : std::string{};
            }

        void requireBool(ParsedFile& pf, int condIdx, const TypeSet& s, const Location& loc) {
            for (const std::string& m : s)
                if (m != "bool") throw Error(loc, "条件必须是布尔值");
            if (s.empty() && condIdx >= 0 && condIdx < (int)pf.exprs.size() &&
                pf.exprs[(size_t)condIdx].kind == ExprKind::Name)
                throw Error(loc, "条件必须是布尔值");
        }

        int clsOf(int enc) {
            return enc < 0 ? -1 : enc; }

    void System::checkExpressions() {
        bool anyExpr = false;
        for (const auto& path : filePaths_)
            if (resolvedFiles.at(path).parsed.hasExprLayer()) anyExpr = true;
        if (!anyExpr) return;
        // RP_TIMING=1: 本检查分段计时（pre/roots/rounds/warn），热点分析用
        static const bool timing = std::getenv("RP_TIMING") != nullptr;
        using clk = std::chrono::steady_clock;
        const auto tP0 = clk::now();
        auto tP1 = tP0, tP2 = tP0, tP3 = tP0;

        std::vector<std::vector<std::vector<TypeSet>>> parTypes(filePaths_.size());
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            parTypes[(size_t)fid].resize(pf.functions.size());
            for (size_t fi = 0; fi < pf.functions.size(); ++fi)
                parTypes[(size_t)fid][fi].assign(pf.functions[fi].params.size(), {});
        }
        TypeEnv gEnv;          // 跨文件全局格类型集（键含文件/块/作用域，天然隔离）
        bool changed = false;  // 参数类型集本轮是否增长（迭代收敛判定）
        std::vector<std::vector<std::vector<ParSeqFact>>> parSeqs(filePaths_.size());
        std::vector<std::vector<std::vector<ParIntFact>>> parInts(filePaths_.size());
        std::vector<std::vector<std::vector<ParElemFact>>> parElems(filePaths_.size());
        std::vector<std::vector<ParSeqFact>> retSeqs(filePaths_.size());
        std::vector<std::vector<std::vector<ParSeqFact>>> retElems(filePaths_.size());
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            const ParsedFile& pf0 = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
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
        // 事实汇合：首见存入，后续不一致即死（dead 后恒死）。任一变化置 changed 驱动下一轮传播。
        const auto joinSeqFact = [&](ParSeqFact& f, const std::optional<KnownSeq>& cand) {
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
        };
        const auto joinIntFact = [&](ParIntFact& f, const std::optional<long long>& cand) {
            if (f.dead) return;
            if (!f.seen) { f.seen = true; f.v = cand; changed = true; return; }
            if (f.v != cand) { f.dead = true; f.v.reset(); changed = true; }
        };
        const auto joinElemFact = [&](ParElemFact& f, const std::vector<std::optional<KnownSeq>>& cand) {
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
        };
        // 堆变量（*名，含裸 * 以及 unique/unsafe/weak 修饰形式）格键集：代码生成中恒 Dyn 格（见 computeKinds bad 标记），
        // 长度规则上豁免——运行时长度字段可读。
        std::vector<std::unordered_set<std::string>> heapKeysByFile(filePaths_.size());
        std::unordered_set<std::string> allHeapKeys;  // 跨文件 weak 目标校验用（键内已含归属文件）

        const auto pfOf = [&](int fid) -> ParsedFile& { return resolvedFiles.at(filePaths_[(size_t)fid]).parsed; };
        const auto funcOf = [&](int fid, int fi) -> const FunctionDecl& { return pfOf(fid).functions[(size_t)fi]; };
        const auto keyOfExpr = [&](const Expr& e, int fid) -> std::string {
            return keyOfCells(e.bindKind, e.bindScope, e.bindFile, e.bindBlock, e.bindCellName, e.bindParam,
                              (e.bindKind == VarBinding::Param || e.bindKind == VarBinding::Local ||
                               e.bindKind == VarBinding::LoopLocal || e.bindKind == VarBinding::InitLocal ||
                               e.bindKind == VarBinding::PrivateGlobal) &&
                              e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc, fid);
        };
        const auto keyOfVarValue = [&](const VarStmt& vs, int fid) -> std::string {
            const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                   : (vs.valueParts.empty() ? std::string{} : vs.valueParts.back());
            return keyOfCells(vs.valueBinding, vs.valueScope, vs.valueCellFile, vs.valueCellBlock, nm,
                              vs.valueSlot,
                              (vs.valueBinding == VarBinding::Param || vs.valueBinding == VarBinding::Local ||
                               vs.valueBinding == VarBinding::LoopLocal || vs.valueBinding == VarBinding::InitLocal ||
                               vs.valueBinding == VarBinding::PrivateGlobal) &&
                              vs.valueOwnerFunc >= 0 ? vs.valueOwnerFunc : vs.enclosingFunc, fid);
        };
        const auto keyOfVarLhs = [&](const VarStmt& vs, int fid) -> std::string {
            return keyOfCells(vs.binding, vs.cellScope, vs.cellFile, vs.cellBlock,
                              vs.cellName.empty() ? vs.name : vs.cellName, vs.slot,
                              (vs.binding == VarBinding::Param || vs.binding == VarBinding::Local ||
                               vs.binding == VarBinding::LoopLocal || vs.binding == VarBinding::InitLocal ||
                               vs.binding == VarBinding::PrivateGlobal) &&
                              vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, fid);
        };
        // skipLocals=true 时只合并 G/P 全局键入 dst（迭代驱动收尾用）：L 参数/局部键每轮在函数 walk 内重算，
        // 不入全局格——否则全局格涨到 O(全程序变量数)，每函数“拷贝+合并”使总成本 O(轮数·F·V)（缩放二次项）。
        // 回退链有效值：本层 own 优先，dead 标记挡住下层，其余顺链而下
        const auto typeOfSet = [&]( TypeEnv& env, const std::string& key, const std::string& val) {
            typeOfRevEraseKey(env, key);
            env.typeOf.emplace(key, val);
            env.typeOfRev[val].insert(key);
        };
        const auto typeOfErase = [&]( TypeEnv& env, const std::string& key) {
            typeOfRevEraseKey(env, key);
            if (env.base) env.deadTypeOf.insert(key);
        };
        // 清除“出处为 val 的全部记录”：本层删，回退层以 dead 标记挡住（原整表拷贝下回退层与本层同表）
        const auto mergeEnvInto = [&](TypeEnv& dst, const TypeEnv& src, bool skipLocals = false) {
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
        };
        // 把 src 在 stopAt（含）以上的有效值摊平进 dst 本层（dst.base 置 stopAt 的 base）；先在临时表算完再落 dst，
        // 防 dst 本身在 src 链上时先清空毁层。供 else-if 链切换累积 env 用（原整表拷贝随链长×env 大小放大）
        // 全范围字面量解析（intText 规范十进制串，含 int-64 下限）
        // 定宽整数类型的取值区间（bigint/>=128 位不查：i128 存储恒在界内或运行期另判）
        // base^exp（exp>=0）：溢出 i128 返回 true
        // 表达式的已知序列（字面量/名字拷贝/bytes·str 转换/元组长度）；其余不可决定
        // 编译期已知整数/序列的相互引用须先声明（定义在下方按序赋值，实际调用都在轮次驱动时）
        std::function<std::optional<long long>(ParsedFile&, int, const TypeEnv&, int)> knownIntOfExpr;
        std::function<std::vector<std::optional<KnownSeq>>(ParsedFile&, int, const TypeEnv&, int)> elemSeqsOfExpr;
        const std::function<std::optional<KnownSeq>(ParsedFile&, int, const TypeEnv&, int)> knownSeqOfExpr =
            [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid) -> std::optional<KnownSeq> {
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
            };
        elemSeqsOfExpr = [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid)
            -> std::vector<std::optional<KnownSeq>> {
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
        };
        knownIntOfExpr = [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid) -> std::optional<long long> {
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
        };

        // 编译期整数范围事实（02 篇字节写入）：已知值/已知运算/random() 的结果范围；算不出返回 nullopt（不报错）。
        // 值写 bytes 元素时范围须落在 0..255（random(1000) 的 0..999 编译期报错）；下标写时范围与长度的关系判可判定越界（见 checkTarget Index）。
        std::function<std::optional<std::pair<long long, long long>>(ParsedFile&, int, const TypeEnv&, int)> intRangeOfExpr;
        intRangeOfExpr = [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid)
            -> std::optional<std::pair<long long, long long>> {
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
        };

        // ---- 长度元数据纪律（第 8 篇「长度元数据不得绑定」）----
        // 普通字符串格（函数局部/参数与静态存储区全局同规）只存指针、绝无长度元数据：一切须读长度的使用点（拼接/比较/取 len/打印/存入原生格/
        // 传参/下标写入/负索引）要求该值编译期长度已知。违例不立即抛（类型集在迭代轮次间增长，
        // 中间轮判定不可靠）——记入 pendingLenErr，每轮开始清零，收敛后统一抛。
        std::optional<Error> pendingLenErr;
        const auto noteLenErr = [&](const Location& loc, const std::string& msg) {
            if (!pendingLenErr) pendingLenErr.emplace(loc, msg);
        };
        const auto seqLenOfExpr = [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid) -> long long {
            if (idx < 0) return -1;
            const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, idx, env, fid);
            if (!ks) return -1;
            const long long L = ks->hi - ks->lo + 1;
            return L < 0 ? -1 : L;
        };
        // 单名值是否绑原生字符串格（栈上/静态、非堆变量、非导入别名、非专有全局）
        const auto isNativeBoundName = [&](ParsedFile& pf, int idx, int fid) -> bool {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return false;
            const Expr& e = pf.exprs[(size_t)idx];
            if (e.kind != ExprKind::Name && e.kind != ExprKind::DotIndex) return false;
            if (e.bindModule || e.bindRec >= 0 || e.bindKind == VarBinding::PrivateGlobal ||
                e.bindKind == VarBinding::Unresolved) return false;
            if (e.typeSet.size() != 1 || e.typeSet[0] != "string") return false;
            const std::string key = keyOfExpr(e, fid);
            if (key.empty() || heapKeysByFile[(size_t)fid].count(key)) return false;
            return true;
        };
        const auto requireNameStrLen = [&](ParsedFile& pf, int idx, const TypeEnv& env, int fid, const char* what) {
            if (!isNativeBoundName(pf, idx, fid)) return;
            if (seqLenOfExpr(pf, idx, env, fid) >= 0) return;
            const Expr& e = pf.exprs[(size_t)idx];
            const std::string nm = e.parts.empty() ? std::string{} : e.parts.back();
            noteLenErr(e.location, std::string(what) + "需要编译期已知长度: '" + nm +
                       "'（普通字符串变量不存运行时长度，栈上与静态存储区同规，第 8 篇）");
        };

        // ---- 调用目标按签名精化（在 resolveFunctions 按名解析之后）：参数个数/具名/方向 ----
        // 按名函数索引：gatherCands 原对每个调用表达式线性扫全文件函数表，单文件 O(调用数·函数数）。
        // 索引只建一次，候选集与原扫描完全一致（末尾 sort+unique 不依赖原序）。
        std::vector<std::unordered_map<std::string, std::vector<int>>> funcsByName(filePaths_.size());
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            const ParsedFile& pf2 = pfOf(fid2);
            auto& idx = funcsByName[(size_t)fid2];
            for (int i2 = 0; i2 < (int)pf2.functions.size(); ++i2) idx[pf2.functions[(size_t)i2].name].push_back(i2);
        }
        // unique 变量桶（按文件 + enclosingFunc）：调用实参移动判定原每（轮，调用点，实参）扫全文件变量表
        // 找首个 unique 匹配，单文件 O(轮数·调用·变量）。桶内保持变量表序、谓词不变，首命中与原扫描一致。
        std::vector<std::unordered_map<int, std::vector<int>>> uniqVarsByEnc(filePaths_.size());
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            const ParsedFile& pf2 = pfOf(fid2);
            auto& byEnc = uniqVarsByEnc[(size_t)fid2];
            for (int vi = 0; vi < (int)pf2.variables.size(); ++vi)
                if (pf2.variables[(size_t)vi].unique) byEnc[pf2.variables[(size_t)vi].enclosingFunc].push_back(vi);
        }
        static const std::vector<int> emptyUniqBucket;
        const auto uniqVarsOf = [&](int fid, int enc) -> const std::vector<int>& {
            const auto it = uniqVarsByEnc[(size_t)fid].find(enc);
            return it == uniqVarsByEnc[(size_t)fid].end() ? emptyUniqBucket : it->second;
        };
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
                    ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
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

        // ---- 无条件递归形式分析（02 篇）：函数体内无条件自调/互调（回到自己）= 无穷递归，编译期报错。
        // 无条件 = 不在 if/while/switch 的支体内（头部的初始化与条件表达式在语句到达时必执行，支体不算）。
        {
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
        const std::function<TypeSet(BinOpX, const TypeSet&, const TypeSet&, const Expr*, const Expr*, const Location&)> checkPairs =
            [&](BinOpX op, const TypeSet& la, const TypeSet& rb, const Expr* L, const Expr* R, const Location& loc) -> TypeSet {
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
            };

        // 字面量运算溢出（编译期可决定）：两边皆字面量且结果超定宽整数界 → 编译报错
        const auto checkLitOverflow = [&](const Expr& e, BinOpX op, const Expr* le, const Expr* re,
                                          const TypeSet& result) {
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
        };

        std::function<TypeSet(ParsedFile&, int, TypeEnv&, int, bool)> checkExpr;
        std::function<void(ParsedFile&, int, TypeEnv&, int, const TypeSet&, int, int)> checkTarget;
        const auto callOutputSets = [&](ParsedFile& pf, const Expr& e) -> std::vector<TypeSet> {
            std::vector<TypeSet> out;
            if (e.callSite < 0) return out;
            const CallSite& cs = pf.calls[(size_t)e.callSite];
            if (cs.targetFunc < 0) return out;
            const FunctionDecl& fn = funcOf(cs.targetFile, cs.targetFunc);
            for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                if (fn.params[(size_t)pi].output)
                    out.push_back(parTypes[(size_t)cs.targetFile][(size_t)cs.targetFunc][(size_t)pi]);
            return out;
        };
        const std::function<std::vector<TypeSet>(ParsedFile&, int)> valueElemSets =
            [&](ParsedFile& pf, int vIdx) -> std::vector<TypeSet> {
                if (vIdx < 0 || vIdx >= (int)pf.exprs.size()) return {};
                const Expr& v = pf.exprs[(size_t)vIdx];
                if (v.kind == ExprKind::Tuple) {
                    std::vector<TypeSet> r;
                    for (const int ai : v.args) r.push_back(pf.exprs[(size_t)ai].typeSet);
                    return r;
                }
                if (v.kind == ExprKind::Call) return callOutputSets(pf, v);
                return {};
            };

        // ---- 赋值目标校验与环境更新（写入一律坍缩为值类型集）----
        checkTarget = [&](ParsedFile& pf, int idx, TypeEnv& env, int fid, const TypeSet& valueSet, int valueExprIdx, int elemIndex) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            // 目标格事实写入（seq/int/elemSeqs）：非真全局直写覆盖；真全局须各写一致才留存。
            // 返回本次值序列（供原生格存入长度执法判定）。
            const auto applyTargetFacts = [&](const std::string& key, bool trueGlobal) -> std::optional<KnownSeq> {
                std::optional<KnownSeq> ks;
                std::optional<long long> iv;
                std::vector<std::optional<KnownSeq>> elems;
                bool hasElems = false;
                if (elemIndex >= 0 && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size()) {
                    const std::vector<std::optional<KnownSeq>> es = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                    if (!es.empty() && elemIndex < (int)es.size()) ks = es[(size_t)elemIndex];
                    else {
                        ks = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                        iv = knownIntOfExpr(pf, valueExprIdx, env, fid);
                        elems = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                        hasElems = true;
                    }
                } else if (valueExprIdx >= 0) {
                    ks = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                    iv = knownIntOfExpr(pf, valueExprIdx, env, fid);
                    elems = elemSeqsOfExpr(pf, valueExprIdx, env, fid);
                    hasElems = true;
                }
                if (trueGlobal) {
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
                } else {
                    if (ks) env.seqs[key] = *ks; else seqErase(env, key);
                    if (iv) env.ints[key] = *iv; else intErase(env, key);
                    if (hasElems) env.elemSeqs[key] = elems; else elemErase(env, key);
                }
                return ks;
            };
            // 存入原生字符串格须编译期已知长度（第 8 篇）：目标单 string 型、非堆、非专有全局、 own 格
            const auto noteStoreLen = [&](const std::string& key, const std::optional<KnownSeq>& ks,
                                          const std::optional<KnownSeq>& oldKs) {
                // ↑/←←← 写回池格在代码生成跳过（结果只作临时值）：不按存入池格执法格宽/已知长度
                if (e.bindKind == VarBinding::LiteralGlobal && valueExprIdx >= 0 &&
                    valueExprIdx < (int)pf.exprs.size()) {
                    const Expr& ve3 = pf.exprs[(size_t)valueExprIdx];
                    if (ve3.kind == ExprKind::ArrowSeg ||
                        (ve3.kind == ExprKind::Binary && (BinOp)ve3.op == BinOp::Append))
                        return;
                }
                // 字面量绑定格定宽：编译期已知长度超过格宽即报错（写入会越过池格边界，第 8 篇）
                if (valueExprIdx >= 0 && e.bindKind == VarBinding::LiteralGlobal && ks && oldKs &&
                    seqLenOf(*ks) > seqLenOf(*oldKs)) {
                    const std::string nm2 = !e.bindCellName.empty() ? e.bindCellName
                                         : (e.parts.empty() ? std::string{} : e.parts.back());
                    noteLenErr(pf.exprs[(size_t)valueExprIdx].location,
                               "赋值长度超过字面量格宽度，无法存入变量 '" + nm2 + "'（第 8 篇）");
                    return;
                }
                if (valueExprIdx < 0 || ks) return;
                if (valueSet.size() != 1 || valueSet[0] != "string") return;
                if (e.bindModule || e.bindRec >= 0 || e.bindKind == VarBinding::PrivateGlobal) return;
                if (!key.empty() && heapKeysByFile[(size_t)fid].count(key)) return;
                const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                                     : (e.parts.empty() ? std::string{} : e.parts.back());
                noteLenErr(pf.exprs[(size_t)valueExprIdx].location,
                           "字符串长度编译期未知，不能存入变量 '" + nm + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
            };
            switch (e.kind) {
                case ExprKind::Name: {
                    const std::string key = keyOfExpr(e, fid);
                    if (!key.empty() && e.bindKind == VarBinding::TrueGlobal) {
                        // 真全局类型 = 全程序一切写入的并集（声明回放不得覆盖已累积的并集）
                        setUnionInto(env[key], valueSet);
                        const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                        const std::optional<KnownSeq> ks = applyTargetFacts(key, true);
                        noteStoreLen(key, ks, oldKs);
                    } else if (!key.empty()) {
                        env[key] = valueSet;
                        const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                        const std::optional<KnownSeq> ks = applyTargetFacts(key, false);
                        noteStoreLen(key, ks, oldKs);
                    }
                    break;
                }
                case ExprKind::DotIndex:
                    if (e.bindKind != VarBinding::Unresolved) {
                        const std::string key = keyOfExpr(e, fid);
                        if (!key.empty() && e.bindKind == VarBinding::TrueGlobal) {
                            setUnionInto(env[key], valueSet);
                            const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                            const std::optional<KnownSeq> ks = applyTargetFacts(key, true);
                            noteStoreLen(key, ks, oldKs);
                        } else if (!key.empty()) {
                            env[key] = valueSet;
                            const std::optional<KnownSeq> oldKs = chainSeq(env, key);
                            const std::optional<KnownSeq> ks = applyTargetFacts(key, false);
                            noteStoreLen(key, ks, oldKs);
                        }
                    } else {
                        (void)checkExpr(pf, idx, env, fid, true);
                    }
                    break;
                case ExprKind::Index: {
                    const TypeSet bs = checkExpr(pf, e.a, env, fid, true);
                    const TypeSet is = checkExpr(pf, e.b, env, fid, true);
                    for (const std::string& m : is)
                        if (!isIntType(m)) throw Error(e.location, "类型不同");
                    if (e.a >= 0 && isNativeBoundName(pf, e.a, fid)) {
                        const std::optional<long long> ci = e.b >= 0 ? knownIntOfExpr(pf, e.b, env, fid) : std::nullopt;
                        if ((ci && *ci < 0) || seqLenOfExpr(pf, e.a, env, fid) < 0) {
                            const Expr& be = pf.exprs[(size_t)e.a];
                            noteLenErr(e.location, "字符串下标写入需要编译期已知长度且索引非负: '" +
                                       (be.parts.empty() ? std::string{} : be.parts.back()) + "'（第 8 篇）");
                        }
                    }
                    for (const std::string& m : bs) {
                        const TKind k = parseTypeName(m).kind;
                        if (k == TKind::Bytes) {
                            for (const std::string& vm : valueSet)
                                if (vm != "int-64") throw Error(e.location, "类型不同");
                            // 值域（02 篇）：编译期范围可判定且落在 0..255 外时报错；范围判定不了时不报错。
                            // random(1000) 的范围 0..999 编译期可判定，故报错（与字面量 256 同口径）。
                            if (valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                !(pf.exprs[(size_t)valueExprIdx].kind == ExprKind::ArrowSeg &&
                                  pf.exprs[(size_t)valueExprIdx].a == idx)) {
                                // 箭头写回（b[i]↑）不入值域检查：自增/自减在字节宽内回绕（存 i8 截断），恒在 0..255
                                bool badVal = false;
                                const auto vr = intRangeOfExpr(pf, valueExprIdx, env, fid);
                                if (vr) badVal = vr->first < 0 || vr->second > 255;
                                else badVal = !literalIntInRange(pf.exprs[(size_t)valueExprIdx], 0, 255);
                                if (badVal)
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "写入超出 0 到 255");
                            }
                            // 写下标（02 篇）：长度与下标范围都可判定、且范围全在界外时报错。范围与界外重叠
                            // （如 random(1000)）判定不了实际是否越界：不报错、不处理（未定义行为）。
                            if (e.a >= 0 && e.b >= 0) {
                                const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.a, env, fid);
                                const auto ir = intRangeOfExpr(pf, e.b, env, fid);
                                if (ks && ir && (ir->second < ks->lo || ir->first > ks->hi))
                                    throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                            }
                        } else if (k == TKind::Tuple) {
                            // 元组项数固定：字面下标 + 已知长度可决定越界时编译报错（动态越界运行期崩溃）
                            if (e.b >= 0 && e.b < (int)pf.exprs.size()) {
                                long long lit = 0;
                                if (parseLitInt(pf.exprs[(size_t)e.b], lit)) {
                                    const std::optional<KnownSeq> ks = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
                                    if (ks && (lit < ks->lo || lit > ks->hi))
                                        throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                                }
                            }
                        } else if (k == TKind::String) {
                            // 字符串下标写（第 2/8 篇）：只写首字节——值须单一 string（编译期已知时长度恰 1）
                            // 或单一 int-64 字节码（值域 0..255 同 bytes 写）
                            bool hasStrW = false, hasIntW = false;
                            for (const std::string& vm : valueSet) {
                                if (vm == "string") hasStrW = true;
                                else if (vm == "int-64") hasIntW = true;
                                else throw Error(e.location, "类型不同");
                            }
                            if (hasStrW && hasIntW) throw Error(e.location, "类型不同");
                            if (hasStrW && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size()) {
                                const auto ks2 = knownSeqOfExpr(pf, valueExprIdx, env, fid);
                                if (ks2 && !(ks2->lo == 0 && ks2->hi == 0))
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "字符串下标写入的值长度须为 1");
                            }
                            if (hasIntW && !hasStrW && valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                !(pf.exprs[(size_t)valueExprIdx].kind == ExprKind::ArrowSeg &&
                                  pf.exprs[(size_t)valueExprIdx].a == idx)) {
                                bool badVal = false;
                                const auto vr = intRangeOfExpr(pf, valueExprIdx, env, fid);
                                if (vr) badVal = vr->first < 0 || vr->second > 255;
                                else badVal = !literalIntInRange(pf.exprs[(size_t)valueExprIdx], 0, 255);
                                if (badVal)
                                    throw Error(pf.exprs[(size_t)valueExprIdx].location, "写入超出 0 到 255");
                            }
                            if (e.a >= 0 && e.b >= 0) {
                                const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.a, env, fid);
                                const auto ir = intRangeOfExpr(pf, e.b, env, fid);
                                if (ks && ir && (ir->second < ks->lo || ir->first > ks->hi))
                                    throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                            }
                        } else {
                            throw Error(e.location, "类型不同");
                        }
                    }
                    // 已知序列的基是名字时更新范围/内容（字面量下标与值才可决定）。
                    // bytes 下标写不改长度：范围外写后已知序列作废（02 篇：可判定越界已报错，判定不了是未定义行为），不补 0 扩展。
                    if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        const Expr& be = pf.exprs[(size_t)e.a];
                        if (be.kind == ExprKind::Name || be.kind == ExprKind::DotIndex) {
                            const std::string key = keyOfExpr(be, fid);
                            if (!key.empty()) { intErase(env, key); elemErase(env, key); }
                            // 覆盖层下序列可能只在回退层：取副本改完写回本层（不得就地改全局格）
                            std::optional<KnownSeq> sqCopy = key.empty() ? std::nullopt : chainSeq(env, key);
                            if (sqCopy) {
                                KnownSeq& sq = *sqCopy;
                                long long lit = 0;
                                const bool idxLit = e.b >= 0 && e.b < (int)pf.exprs.size() &&
                                                    parseLitInt(pf.exprs[(size_t)e.b], lit);
                                bool bytesBase = false;
                                for (const std::string& m : bs)
                                    if (parseTypeName(m).kind == TKind::Bytes) bytesBase = true;
                                if (!idxLit) {
                                    seqErase(env, key);
                                } else if (bytesBase && (lit < sq.lo || lit > sq.hi)) {
                                    seqErase(env, key);
                                } else {
                                    const long long oldLo = sq.lo;
                                    sq.lo = std::min(sq.lo, lit);
                                    sq.hi = std::max(sq.hi, lit);
                                    if (sq.hi - sq.lo > (1 << 20)) {
                                        seqErase(env, key);
                                    } else {
                                        if (sq.hasBytes) {
                                            std::vector<unsigned char> nb((size_t)(sq.hi - sq.lo + 1), 0);
                                            for (size_t i2 = 0; i2 < sq.bytes.size(); ++i2)
                                                nb[(size_t)(oldLo - sq.lo) + i2] = sq.bytes[i2];
                                            long long bv = -1;
                                            const bool valLit = valueExprIdx >= 0 && valueExprIdx < (int)pf.exprs.size() &&
                                                                parseLitInt(pf.exprs[(size_t)valueExprIdx], bv) && bv >= 0 && bv <= 255;
                                            if (valLit) {
                                                nb[(size_t)(lit - sq.lo)] = (unsigned char)bv;
                                                sq.bytes = std::move(nb);
                                            } else {
                                                sq.hasBytes = false;
                                                sq.bytes.clear();
                                            }
                                        }
                                        env.seqs[key] = sq;
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
                case ExprKind::Tuple:
                    for (const int ai : e.args) checkTarget(pf, ai, env, fid, {}, -1, -1);
                    break;
                default:
                    (void)checkExpr(pf, idx, env, fid, true);
                    break;
            }
        };
        const auto distributeTarget = [&](ParsedFile& pf, int tIdx, TypeEnv& env, int fid,
                                          const TypeSet& vset, int vExprIdx) {
            if (tIdx < 0 || tIdx >= (int)pf.exprs.size()) return;
            Expr& t = pf.exprs[(size_t)tIdx];
            if (t.kind == ExprKind::Tuple) {
                const std::vector<TypeSet> elems = valueElemSets(pf, vExprIdx);
                for (size_t i = 0; i < t.args.size(); ++i) {
                    const int evIdx = (vExprIdx >= 0 && vExprIdx < (int)pf.exprs.size() &&
                                       pf.exprs[(size_t)vExprIdx].kind == ExprKind::Tuple &&
                                       i < pf.exprs[(size_t)vExprIdx].args.size())
                        ? pf.exprs[(size_t)vExprIdx].args[i] : vExprIdx;
                    checkTarget(pf, t.args[i], env, fid, i < elems.size() ? elems[i] : TypeSet{}, evIdx, i);
                }
            } else {
                checkTarget(pf, tIdx, env, fid, vset, vExprIdx, -1);
            }
        };

        // ---- 表达式检查主干 ----
        checkExpr = [&](ParsedFile& pf, int idx, TypeEnv& env, int fid, bool valuePos) -> TypeSet {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return {};
            Expr& e = pf.exprs[(size_t)idx];
            TypeSet result;
            switch (e.kind) {
                case ExprKind::Literal:
                    result = literalTypeOf(e);
                    break;
                case ExprKind::Name: {
                    if (e.bindFuncOnly)
                        throw Error(e.location, "函数 '" + (e.parts.empty() ? std::string{} : e.parts[0]) + "' 不能作值");
                    if (e.bindModule) { e.typeSet = {}; return {}; }
                    result = envGet(env, keyOfExpr(e, fid));
                    break;
                }
                case ExprKind::DotIndex: {
                    if (e.bindKind != VarBinding::Unresolved) {
                        result = envGet(env, keyOfExpr(e, fid));
                        break;
                    }
                    (void)(e.a >= 0 ? checkExpr(pf, e.a, env, fid, true) : TypeSet{});
                    if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        const Expr& base = pf.exprs[(size_t)e.a];
                        if (base.kind == ExprKind::Name && base.parts.size() == 1 && !base.bindModule &&
                            (base.bindKind == VarBinding::Param || base.bindKind == VarBinding::Local ||
                             base.bindKind == VarBinding::LoopLocal || base.bindKind == VarBinding::InitLocal ||
                             base.bindKind == VarBinding::PrivateGlobal))
                            throw Error(e.location, "'" + base.parts[0] + "' 不是模块");
                    }
                    break;
                }
                case ExprKind::Index: {
                    const TypeSet bs = checkExpr(pf, e.a, env, fid, true);
                    const TypeSet is = checkExpr(pf, e.b, env, fid, true);
                    for (const std::string& m : is)
                        if (!isIntType(m)) throw Error(e.location, "类型不同");
                    {
                        long long lit = 0;
                        if (e.b >= 0 && e.b < (int)pf.exprs.size() && parseLitInt(pf.exprs[(size_t)e.b], lit)) {
                            const std::optional<KnownSeq> ks = e.a >= 0 ? knownSeqOfExpr(pf, e.a, env, fid) : std::nullopt;
                            if (ks && (lit < ks->lo || lit > ks->hi))
                                throw Error(pf.exprs[(size_t)e.b].location, "下标超出范围");
                        }
                    }
                    if (e.a >= 0 && isNativeBoundName(pf, e.a, fid) && e.b >= 0) {
                        const std::optional<long long> ci = knownIntOfExpr(pf, e.b, env, fid);
                        if (ci && *ci < 0) {
                            const Expr& be = pf.exprs[(size_t)e.a];
                            noteLenErr(pf.exprs[(size_t)e.b].location,
                                       "栈字符串不能使用负索引: '" + (be.parts.empty() ? std::string{} : be.parts.back()) + "'（第 8 篇）");
                        }
                    }
                    const Expr& base = e.a >= 0 && e.a < (int)pf.exprs.size() ? pf.exprs[(size_t)e.a] : e;
                    for (const std::string& m : bs) {
                        const TKind k = parseTypeName(m).kind;
                        if (k == TKind::Bytes) result.push_back("int-64");
                        else if (k == TKind::String) result.push_back("string");
                        else if (k == TKind::Tuple) {
                            if (base.kind == ExprKind::Tuple) {
                                const Expr& ix = e.b >= 0 && e.b < (int)pf.exprs.size() ? pf.exprs[(size_t)e.b] : e;
                                long long lit = -1;
                                bool isLit = false;
                                if (ix.kind == ExprKind::Literal && ix.basicKind == BasicKind::Int) {
                                    isLit = true;
                                    lit = 0;
                                    for (const char c : ix.intText) {
                                        if (c < '0' || c > '9') { isLit = ix.intText[0] == '-' && c == ix.intText[1]; break; }
                                        lit = lit * 10 + (c - '0');
                                        if (lit > 1000000) break;
                                    }
                                    if (!ix.intText.empty() && ix.intText[0] == '-') lit = -lit;
                                }
                                if (isLit && !ix.intText.empty() && ix.intText.find_first_not_of("-0123456789") == std::string::npos &&
                                    lit >= 0 && lit < (long long)base.args.size()) {
                                    const TypeSet& es = pf.exprs[(size_t)base.args[(size_t)lit]].typeSet;
                                    result.insert(result.end(), es.begin(), es.end());
                                } else {
                                    for (const int ai : base.args) {
                                        const TypeSet& es = pf.exprs[(size_t)ai].typeSet;
                                        result.insert(result.end(), es.begin(), es.end());
                                    }
                                }
                            }
                        } else {
                            throw Error(e.location, "类型不同");
                        }
                    }
                    setNormalize(result);
                    break;
                }
                case ExprKind::Unary: {
                    const TypeSet os = checkExpr(pf, e.a, env, fid, true);
                    const Expr* oe = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
                    for (const std::string& m : os) {
                        const TKind k = parseTypeName(m).kind;
                        if (e.op == (uint8_t)UnOp::Neg) {
                            if (k == TKind::Int || k == TKind::Float) result.push_back(m);
                            else if (k == TKind::None) result.push_back("int-64");
                            else if (k == TKind::Bool) failPair(PairFail::BoolArith, oe, nullptr, m, m, os.size(), os.size(), e.location);
                            else failPair(PairFail::Generic, oe, nullptr, m, m, os.size(), os.size(), e.location);
                        } else {
                            if (k == TKind::Bool) result.push_back("bool");
                            else throw Error(e.location, "! 的操作数必须是布尔值");
                        }
                    }
                    setNormalize(result);
                    break;
                }
                case ExprKind::Binary: {
                    const TypeSet la = checkExpr(pf, e.a, env, fid, true);
                    const Expr* le = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
                    const Expr* re = e.b >= 0 && e.b < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.b] : nullptr;
                    BinOpX op;
                    switch ((BinOp)e.op) {
                        case BinOp::Add: op = BinOpX::Add; break;
                        case BinOp::Sub: op = BinOpX::Sub; break;
                        case BinOp::Mul: op = BinOpX::Mul; break;
                        case BinOp::DivReal: op = BinOpX::DivR; break;
                        case BinOp::DivInt: op = BinOpX::DivI; break;
                        case BinOp::Mod: op = BinOpX::Mod; break;
                        case BinOp::Pow: op = BinOpX::Pow; break;
                        case BinOp::ShiftL: op = BinOpX::ShL; break;
                        case BinOp::ShiftR: op = BinOpX::ShR; break;
                        case BinOp::Append: op = BinOpX::Append; break;
                        case BinOp::RemoveFirst: op = BinOpX::Remove; break;
                        case BinOp::And: op = BinOpX::And; break;
                        default: op = BinOpX::Or; break;
                    }
                    if (e.b < 0) { result = la; checkLitOverflow(e, op, le, nullptr, result); break; }   // 无右操作数：移位/移除末尾，结果类型即左类型
                    const TypeSet rb = checkExpr(pf, e.b, env, fid, true);
                    if (op == BinOpX::Append && le && isStackNameVar(*le) &&
                        nameUsedAfterLoc(pf, *le, e.location) &&
                        !heapKeysByFile[(size_t)fid].count(keyOfExpr(*le, fid))) {
                        for (const std::string& m : la) {
                            const TKind tk = parseTypeName(m).kind;
                            if (tk == TKind::String || tk == TKind::Bytes || tk == TKind::Tuple)
                                throw Error(e.location, "栈上变量不能进行变长操作: '" + le->parts[0] + "'（第 8 篇）");
                        }
                    }
                    if ((op == BinOpX::DivR || op == BinOpX::DivI || op == BinOpX::Mod) && re && isLiteralZero(*re))
                        throw Error(re->location, "除数为 0");
                    if ((op == BinOpX::ShL || op == BinOpX::ShR) && re && re->kind == ExprKind::Literal &&
                        re->basicKind == BasicKind::Int && !re->intText.empty() && re->intText[0] == '-')
                        throw Error(re->location, "位数必须是非负整数");
                    result = checkPairs(op, la, rb, le, re, e.location);
                    checkLitOverflow(e, op, le, re, result);
                    if (op == BinOpX::Add || op == BinOpX::Append) {
                        requireNameStrLen(pf, e.a, env, fid, "拼接");
                        if (e.b >= 0) requireNameStrLen(pf, e.b, env, fid, "拼接");
                    }
                    break;
                }
                case ExprKind::Compare: {
                    std::vector<TypeSet> sets;
                    for (const int ai : e.args) sets.push_back(checkExpr(pf, ai, env, fid, true));
                    bool allKnown = !sets.empty();
                    for (size_t i = 0; i + 1 < sets.size() && i < e.ops.size(); ++i) {
                        if (sets[i].empty() || sets[i + 1].empty()) { allKnown = false; continue; }
                        BinOpX op;
                        switch ((CmpOp)e.ops[i]) {
                            case CmpOp::Eq: op = BinOpX::Eq; break;
                            case CmpOp::Ne: op = BinOpX::Ne; break;
                            case CmpOp::Lt: op = BinOpX::Lt; break;
                            case CmpOp::Le: op = BinOpX::Le; break;
                            case CmpOp::Gt: op = BinOpX::Gt; break;
                            default: op = BinOpX::Ge; break;
                        }
                        const Expr* le = &pf.exprs[(size_t)e.args[i]];
                        const Expr* re = &pf.exprs[(size_t)e.args[i + 1]];
                        (void)checkPairs(op, sets[i], sets[i + 1], le, re, e.location);
                        requireNameStrLen(pf, e.args[i], env, fid, "比较");
                        requireNameStrLen(pf, e.args[i + 1], env, fid, "比较");
                    }
                    if (allKnown) result = setOf1("bool");
                    break;
                }
                case ExprKind::ArrowSeg: {
                    // 单段（链内由 ArrowChain 分段调用时走同一逻辑）
                    const TypeSet cur = checkExpr(pf, e.a, env, fid, true);
                    const bool hasRight = e.b >= 0;
                    const TypeSet right = hasRight ? checkExpr(pf, e.b, env, fid, true) : TypeSet{};
                    const Expr* leftE = e.a >= 0 && e.a < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.a] : nullptr;
                    const Expr* rightE = e.b >= 0 && e.b < (int)pf.exprs.size() ? &pf.exprs[(size_t)e.b] : nullptr;
                    TypeSet now = cur;
                    // 箭头串按 UTF-8 三字节逐字分组（↑=E2 86 91，↓=E2 86 93）
                    std::vector<std::pair<char, int>> groups;
                    for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                        const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                        const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                        const char ch = (b2 == 0x86 && b3 == 0x91) ? 'u' : 'd';
                        if (!groups.empty() && groups.back().first == ch) groups.back().second++;
                        else groups.emplace_back(ch, 1);
                    }
                    // 第 8 篇通则：栈上变量不能进行变长操作。↑ 段恒写回左操作数（与语句/表达式位置
                    // 无关）：单名栈上变量被 ↑ 段写回、且变量类型含字符串/bytes 时编译期报错。
                    // 字面量/临时值左操作数、定长数值变量、重赋值覆盖均不受影响。
                    if (leftE && isStackNameVar(*leftE) &&
                        nameUsedAfterLoc(pf, *leftE, e.location) &&
                        !heapKeysByFile[(size_t)fid].count(keyOfExpr(*leftE, fid))) {
                        bool grow = false;
                        for (const auto& g : groups) if (g.first == 'u') grow = true;
                        bool varLen = false;
                        for (const std::string& m : cur) {
                            const TKind tk = parseTypeName(m).kind;
                            if (tk == TKind::String || tk == TKind::Bytes) varLen = true;
                        }
                        if (grow && varLen)
                            throw Error(e.location, "栈上变量不能进行变长操作: '" + leftE->parts[0] + "'（第 8 篇）");
                    }
                    for (const auto& [ch, k] : groups) {
                        if (now.empty()) break;
                        if (!hasRight) {
                            if (k == 1) {
                                TypeSet out;
                                for (const std::string& m : now) {
                                    const TKind tk = parseTypeName(m).kind;
                                    if (ch == 'u') {
                                        if (tk == TKind::Int || tk == TKind::Float || tk == TKind::String || tk == TKind::Bytes) out.push_back(m);
                                        else if (tk == TKind::None) out.push_back("int-64");
                                        else if (tk == TKind::Bool) failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                                        else failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                                    } else {
                                        if (tk == TKind::Int || tk == TKind::Float) out.push_back(m);
                                        else if (tk == TKind::None) out.push_back("int-64");
                                        else if (tk == TKind::Bool) failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                                        else if (tk == TKind::String) failPair(PairFail::StringDown, leftE, nullptr, m, m, now.size(), 1, e.location);
                                        else failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                                    }
                                }
                                setNormalize(out);
                                now = std::move(out);
                            } else {
                                for (const std::string& m : now) {
                                    const TKind tk = parseTypeName(m).kind;
                                    if (tk == TKind::String && ch == 'u')
                                        throw Error(e.location, "字符串不支持连续的 ↑");
                                    if (tk == TKind::String)
                                        failPair(PairFail::StringDown, leftE, nullptr, m, m, now.size(), 1, e.location);
                                    if (tk == TKind::Bool)
                                        failPair(PairFail::BoolArith, leftE, nullptr, m, m, now.size(), 1, e.location);
                                    if (tk == TKind::Bytes)
                                        failPair(PairFail::Generic, leftE, nullptr, m, m, now.size(), 1, e.location);
                                }
                                // 数值多个箭头无右操作数：不变
                            }
                            continue;
                        }
                        if (ch == 'u' && k >= 2)
                            for (const std::string& m : now)
                                if (parseTypeName(m).kind == TKind::String)
                                    throw Error(e.location, "字符串不支持连续的 ↑");
                        if (ch == 'd')
                            for (const std::string& m : now)
                                if (parseTypeName(m).kind == TKind::String)
                                    throw Error(e.location, "字符串没有 ↓ 运算");
                        BinOpX op;
                        if (ch == 'u') op = k == 1 ? BinOpX::Add : k == 2 ? BinOpX::Mul : k == 3 ? BinOpX::Pow : BinOpX::Tetr;
                        else op = k == 1 ? BinOpX::Sub : k == 2 ? BinOpX::DivF : k == 3 ? BinOpX::LogT : BinOpX::InvTetr;
                        if (op == BinOpX::DivF && rightE && isLiteralZero(*rightE))
                            throw Error(rightE->location, "除数为 0");
                        if (op == BinOpX::Add) {
                            // ↑ 整体是重复：字符串/字节 ↑ 整数 = 重复（裁定 9）；其余同 +
                            TypeSet out;
                            for (const std::string& ta : now)
                                for (const std::string& tb : right) {
                                    const TKind ka = parseTypeName(ta).kind;
                                    if ((ka == TKind::String || ka == TKind::Bytes) && parseTypeName(tb).kind == TKind::Int) {
                                        out.push_back(ta);
                                        continue;
                                    }
                                    const PairRes pr = validatePair(op, ta, tb);
                                    if (!pr.ok) failPair(pr.fail, leftE, rightE, ta, tb, now.size(), right.size(), e.location);
                                    out.push_back(pr.result);
                                }
                            setNormalize(out);
                            now = std::move(out);
                        } else {
                            now = checkPairs(op, now, right, leftE, rightE, e.location);
                        }
                    }
                    result = now;
                    if (e.a >= 0) requireNameStrLen(pf, e.a, env, fid, "重复/拼接");
                    if (e.b >= 0) requireNameStrLen(pf, e.b, env, fid, "重复/拼接");
                    // 左操作数是左值时写回环境（箭头改变量）
                    if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        const Expr& le = pf.exprs[(size_t)e.a];
                        if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index)
                            checkTarget(pf, e.a, env, fid, result, idx, -1);
                    }
                    break;
                }
                case ExprKind::ArrowChain:
                    for (const int ai : e.args) result = checkExpr(pf, ai, env, fid, true);
                    break;
                case ExprKind::Assign: {
                    const TypeSet vset = e.b >= 0 ? checkExpr(pf, e.b, env, fid, true) : setOf1("none");
                    distributeTarget(pf, e.a, env, fid, vset, e.b);
                    if (e.a >= 0 && e.a < (int)pf.exprs.size() && pf.exprs[(size_t)e.a].kind == ExprKind::Name) {
                        const std::string key = keyOfExpr(pf.exprs[(size_t)e.a], fid);
                        if (!key.empty()) {
                            // 与 checkVarStmt 同口径维护 typeOf 出处（须在 distribute 后、且来源键先取）
                            std::string srcKey;
                            if (e.b >= 0 && e.b < (int)pf.exprs.size()) {
                                const Expr& ve = pf.exprs[(size_t)e.b];
                                if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "type" &&
                                    ve.args.size() == 1)
                                    srcKey = keyOfExpr(pf.exprs[(size_t)ve.args[0]], fid);
                                else if (ve.kind == ExprKind::Name) {
                                    const auto tv = chainTypeOf(env, keyOfExpr(ve, fid));
                                    if (tv) srcKey = *tv;
                                }
                            }
                            typeOfEraseValue(env, key);
                            typeOfErase(env, key);
                            if (!srcKey.empty() && srcKey != key) typeOfSet(env, key, srcKey);
                        }
                    }
                    result = vset;
                    break;
                }
                case ExprKind::Tuple: {
                    for (const int ai : e.args) {
                        (void)checkExpr(pf, ai, env, fid, true);
                        requireNameStrLen(pf, ai, env, fid, "存入元组");
                    }
                    result = setOf1("tuple");
                    break;
                }
                case ExprKind::Call: {
                    result = [&]() -> TypeSet {
                        const std::string last = e.parts.empty() ? std::string{} : e.parts.back();
                        const bool single = e.parts.size() == 1;
                        std::string canon;
                        const bool isConv = single && isConversionCallName(last, canon);
                        if (e.foldedBasic) {
                            for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                            return literalTypeOf(e);
                        }
                        if (isConv) {
                            if (e.args.size() != 1)
                                throw Error(e.location, "没有这个函数 '" + last + "'");
                            const TypeSet as = checkExpr(pf, e.args[0], env, fid, true);
                            const TInfo tt = parseTypeName(canon);
                            for (const std::string& m : as) {
                                const TKind k = parseTypeName(m).kind;
                                const bool okm = k == TKind::Int || k == TKind::Float || k == TKind::String || k == TKind::None;
                                if (!okm) throw Error(e.location, "类型不同");
                            }
                            {
                                __int128 mn = 0, mx = 0;
                                if (intRangeOf(tt, mn, mx) && !e.args.empty()) {
                                    const Expr& ae = pf.exprs[(size_t)e.args[0]];
                                    if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Int) {
                                        __int128 v = 0;
                                        if (parseLitI128(ae, v) && (v < mn || v > mx))
                                            throw Error(e.location, "整数超出 " + canon + " 范围");
                                    } else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Float) {
                                        double mxD = 1.0;
                                        for (int i = 1; i < tt.bits; ++i) mxD *= 2.0;
                                        const double v = ae.floatValue;
                                        if (v < -mxD - 1.0 || v >= mxD)
                                            throw Error(e.location, "整数超出 " + canon + " 范围");
                                    }
                                }
                            }
                            return as.empty() ? TypeSet{} : setOf1(canon);
                        }
                        if (single && isExprBuiltinName(last)) {
                            if (last != "str" && last != "type" && last != "len" && last != "getaddress" && last != "address")
                                for (const int ai : e.args) {
                                    if (ai >= 0 && ai < (int)pf.exprs.size() &&
                                        (pf.exprs[(size_t)ai].kind == ExprKind::Name ||
                                         pf.exprs[(size_t)ai].kind == ExprKind::DotIndex))
                                        (void)checkExpr(pf, ai, env, fid, true);
                                    requireNameStrLen(pf, ai, env, fid, "使用");
                                }
                            const auto argSet = [&](size_t i) -> TypeSet {
                                return i < e.args.size() ? checkExpr(pf, e.args[i], env, fid, true) : TypeSet{};
                            };
                            const auto needArgs = [&](size_t n) {
                                if (e.args.size() != n) {
                                    for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                                    throw Error(e.location, "没有这个函数 '" + last + "'");
                                }
                            };
                            if (last == "len") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                // 取 len 只认编译期长度：栈上变量与静态存储区变量完全同规、不作区分。
                                // 长度可编译期算出时合法（编译期折叠为常量，len 本身没有任何运行期
                                // 计算，格内也绝无长度元数据）；算不出由 requireNameStrLen 统一判错
                                // （第 8 篇长度元数据不得绑定）。
                                if (!e.args.empty()) requireNameStrLen(pf, e.args[0], env, fid, "取 len");
                                for (const std::string& m : as)
                                    if (parseTypeName(m).kind != TKind::String && parseTypeName(m).kind != TKind::Bytes)
                                        throw Error(e.location, "类型不同");
                                return as.empty() ? TypeSet{} : setOf1("int-64");
                            }
                            if (last == "str") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Bytes && !validUtf8(ae.textValue))
                                    throw Error(e.location, "不是 UTF-8");
                                {
                                    const std::optional<KnownSeq> ks = knownSeqOfExpr(pf, e.args[0], env, fid);
                                    if (ks && ks->hasBytes && !as.empty() &&
                                        std::find(as.begin(), as.end(), "bytes") != as.end() &&
                                        !validUtf8(std::string(ks->bytes.begin(), ks->bytes.end())))
                                        throw Error(e.location, "不是 UTF-8");
                                }
                                return setOf1("string");
                            }
                            if (last == "type") {
                                needArgs(1);
                                (void)argSet(0);
                                return setOf1("string");
                            }
                            if (last == "getaddress") {
                                needArgs(1);
                                const TypeSet as = checkExpr(pf, e.args[0], env, fid, true);
                                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex ||
                                    ae.kind == ExprKind::Literal)
                                    return setOf1("int-64");  // 单元地址只是普通值（第 8 篇）
                                return as;  // 临时操作数（转换结果等）：取操作数的值本身（绑定层逃逸成普通格）
                            }
                            if (last == "address") {
                                needArgs(1);
                                (void)checkExpr(pf, e.args[0], env, fid, true);
                                // 绑定声明（Variables 已回填 addrBind）：表达式类型即目标类型，
                                // 绑定变量与目标同格读写（第 8 篇）
                                for (const VarStmt& vs : pf.variables)
                                    if (vs.addrBind && vs.exprIndex == idx && vs.addrTargetExpr >= 0 &&
                                        vs.addrTargetExpr < (int)pf.exprs.size())
                                        return checkExpr(pf, vs.addrTargetExpr, env, fid, true);
                                return setOf1("int-64");
                            }
                            if (last == "number") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as)
                                    if (parseTypeName(m).kind != TKind::String)
                                        throw Error(e.location, "类型不同");
                                const Expr& ae = pf.exprs[(size_t)e.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                    const std::string& t = ae.textValue;
                                    bool isInt = !t.empty();
                                    for (char c : t) if (c < '0' || c > '9') isInt = false;
                                    if (isInt) return setOf1("int-64");
                                    return setOf1("float-64");
                                }
                                return as.empty() ? TypeSet{} : TypeSet{"float-64", "int-64", "none"};
                            }
                            if (last == "bytes") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as) {
                                    const TKind k = parseTypeName(m).kind;
                                    if (k == TKind::String) continue;
                                    if (m == "int-64") continue;
                                    throw Error(e.location, "类型不同");
                                }
                                return as.empty() ? TypeSet{} : setOf1("bytes");
                            }
                            if (last == "bool") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as) {
                                    const TKind k = parseTypeName(m).kind;
                                    if (k == TKind::String || k == TKind::Bytes)
                                        throw Error(e.location, "无法将字符串转化为bool");
                                    if (k == TKind::Tuple || k == TKind::Other)
                                        throw Error(e.location, "类型不同");
                                }
                                return as.empty() ? TypeSet{} : setOf1("bool");
                            }
                            if (last == "hex" || last == "bin") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                return as.empty() ? TypeSet{} : setOf1("string");
                            }
                            if (last == "chr") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                return as.empty() ? TypeSet{} : setOf1("string");
                            }
                            if (last == "ord") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as) {
                                    const TKind k = parseTypeName(m).kind;
                                    if (k != TKind::String && k != TKind::Bytes) throw Error(e.location, "类型不同");
                                }
                                return as.empty() ? TypeSet{} : setOf1("int-64");
                            }
                            if (last == "frombase") {
                                needArgs(2);
                                const TypeSet as = argSet(0);
                                const TypeSet bs = argSet(1);
                                for (const std::string& m : as)
                                    if (parseTypeName(m).kind != TKind::String) throw Error(e.location, "类型不同");
                                for (const std::string& m : bs)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                return (as.empty() || bs.empty()) ? TypeSet{} : setOf1("int-64");
                            }
                            if (last == "tobase") {
                                needArgs(2);
                                const TypeSet as = argSet(0);
                                const TypeSet bs = argSet(1);
                                for (const std::string& m : as)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                for (const std::string& m : bs)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                return (as.empty() || bs.empty()) ? TypeSet{} : setOf1("string");
                            }
                            if (last == "random") {
                                needArgs(1);
                                const TypeSet as = argSet(0);
                                for (const std::string& m : as)
                                    if (!isIntType(m)) throw Error(e.location, "类型不同");
                                return as.empty() ? TypeSet{} : setOf1("int-64");
                            }
                            // double 在 isConversionCallName 已覆盖；其余未达内置回落到宽容
                            for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                            return {};
                        }
                        if (!single && (isExprBuiltinName(last) || isConversionCallName(last, canon))) {
                            for (const int ai : e.args) (void)checkExpr(pf, ai, env, fid, true);
                            return {};
                        }
                        // 用户函数调用
                        const CallSite* cs = e.callSite >= 0 && e.callSite < (int)pf.calls.size()
                                             ? &pf.calls[(size_t)e.callSite] : nullptr;
                        std::vector<TypeSet> argSets;
                        for (const int ai : e.args) argSets.push_back(checkExpr(pf, ai, env, fid, true));
                        if (!cs || cs->targetFunc < 0) return {};
                        const FunctionDecl& fn = funcOf(cs->targetFile, cs->targetFunc);
                        for (size_t ai = 0; ai < argSets.size(); ++ai) {
                            const int pi = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
                            if (pi >= 0 && setUnionInto(parTypes[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi], argSets[ai]))
                                changed = true;
                            requireNameStrLen(pf, e.args[ai], env, fid, "传参");
                            if (pi >= 0 && cs->targetFile >= 0 && cs->targetFile < (int)parSeqs.size() &&
                                cs->targetFunc >= 0 && cs->targetFunc < (int)parSeqs[(size_t)cs->targetFile].size() &&
                                pi < (int)parSeqs[(size_t)cs->targetFile][(size_t)cs->targetFunc].size()) {
                                joinSeqFact(parSeqs[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi],
                                            knownSeqOfExpr(pf, e.args[ai], env, fid));
                                joinIntFact(parInts[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi],
                                            knownIntOfExpr(pf, e.args[ai], env, fid));
                                joinElemFact(parElems[(size_t)cs->targetFile][(size_t)cs->targetFunc][(size_t)pi],
                                             elemSeqsOfExpr(pf, e.args[ai], env, fid));
                            }
                            // unique 实参：移动后源格为 none
                            Expr& ae = pf.exprs[(size_t)e.args[ai]];
                            if (ae.kind == ExprKind::Name && ae.parts.size() == 1 &&
                                (ae.bindKind == VarBinding::Local || ae.bindKind == VarBinding::LoopLocal ||
                                 ae.bindKind == VarBinding::InitLocal || ae.bindKind == VarBinding::Param ||
                                 ae.bindKind == VarBinding::BlockGlobal || ae.bindKind == VarBinding::TrueGlobal ||
                                 ae.bindKind == VarBinding::PrivateGlobal)) {
                                for (const int vi : uniqVarsOf(fid, e.encFunc)) {
                                    const VarStmt& vs = pf.variables[(size_t)vi];
                                    const bool localMatch = vs.slot == ae.bindParam &&
                                        (vs.binding == VarBinding::Local || vs.binding == VarBinding::LoopLocal ||
                                         vs.binding == VarBinding::InitLocal);
                                    const bool globalMatch = vs.binding == ae.bindKind &&
                                        (vs.name == ae.parts[0] || vs.cellName == ae.bindCellName) &&
                                        (ae.bindKind == VarBinding::PrivateGlobal ||
                                         (vs.cellBlock == ae.bindBlock && vs.cellScope == ae.bindScope));
                                    if (localMatch || globalMatch) {
                                        ae.movedFrom = true;
                                        env[keyOfExpr(ae, fid)] = setOf1("none");
                                        seqErase(env, keyOfExpr(ae, fid));
                                        intErase(env, keyOfExpr(ae, fid));
                                        elemErase(env, keyOfExpr(ae, fid));
                                        break;
                                    }
                                }
                            }
                        }
                        const std::vector<TypeSet> outs = callOutputSets(pf, e);
                        {
                            int oi3 = 0;
                            for (size_t pi2 = 0; pi2 < fn.params.size(); ++pi2) {
                                if (!fn.params[pi2].output) continue;
                                for (size_t ai = 0; ai < e.args.size(); ++ai) {
                                    const int pj = ai < e.callArgParams.size() ? e.callArgParams[ai] : -1;
                                    if (pj != (int)pi2) continue;
                                    const Expr& ae2 = pf.exprs[(size_t)e.args[ai]];
                                    if (ae2.kind == ExprKind::Name || ae2.kind == ExprKind::DotIndex)
                                        checkTarget(pf, e.args[ai], env, fid,
                                                    oi3 < (int)outs.size() ? outs[(size_t)oi3] : TypeSet{}, idx, oi3);
                                }
                                ++oi3;
                            }
                        }
                        if (outs.empty()) {
                            if (valuePos) throw Error(e.location, "没有输出参数的函数不能作为值");
                            return setOf1("none");
                        }
                        if (outs.size() == 1) return outs[0];
                        return setOf1("tuple");
                    }();
                    break;
                }
            }
            e.typeSet = result;
            e.strLen = seqLenOfExpr(pf, idx, env, fid);
            {
                const std::vector<std::optional<KnownSeq>> es = elemSeqsOfExpr(pf, idx, env, fid);
                e.strElemLens.assign(es.size(), -1);
                for (size_t i2 = 0; i2 < es.size(); ++i2)
                    if (es[i2]) e.strElemLens[i2] = es[i2]->hi - es[i2]->lo + 1;
            }
            return result;
        };

        // ---- 变量记录检查（值类型流进左值格；导入与 extern 声明不更新）----
        const auto checkVarStmt = [&](ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid) {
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
                    vset = envGet(env, keyOfVarValue(vs, fid));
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
            // 存入原生字符串格（单 string 型、非堆变量、非专有全局）须编译期已知长度（第 8 篇）
            if (!key.empty() && !ks && !vs.clearValue && !vs.heap && !vs.addrBind &&
                vs.binding != VarBinding::PrivateGlobal &&
                !heapKeysByFile[(size_t)fid].count(key) &&
                vset.size() == 1 && vset[0] == "string" &&
                (vs.valueKind == VarValueKind::Expr || vs.valueKind == VarValueKind::Ref ||
                 vs.valueKind == VarValueKind::BasicLit))
                noteLenErr(vs.location,
                           "字符串长度编译期未知，不能存入变量 '" + vs.name + "'（栈上/静态字符串格不存运行时长度，第 8 篇）");
        };

        // ---- 类型守卫：type(a)=="T" / type(a)!="T"（第 2 篇）----
        struct Guard {
            bool present = false;
            std::string envKey;   // 被收窄变量的 env 键
            std::string typeName;
            bool eq = true;
        };
        const auto extractGuard = [&](ParsedFile& pf, int condIdx, const TypeEnv& env, int fid) -> Guard {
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
        };
        const auto applyGuard = [&](ParsedFile& pf, TypeEnv& env, int fid, const Guard& g, bool positive) {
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
        };
        const auto decidableBool = [&](ParsedFile& pf, int condIdx) -> int {
            // -1 不定 / 0 假 / 1 真（字面量布尔条件，分支不汇合）
            if (condIdx < 0 || condIdx >= (int)pf.exprs.size()) return -1;
            const Expr& e = pf.exprs[(size_t)condIdx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
            return -1;
        };

        struct WCtx { int fid; int funcIdx; int recheck = 0; int wdepth = 0; };  // recheck：已处于外层循环回边第二遍重查的层数；wdepth：while 嵌套层数（回边两遍深度封顶用）
        std::function<void(ParsedFile&, int, int, TypeEnv&, const WCtx&)> checkStmtList;
        const std::function<void(ParsedFile&, int, TypeEnv&, const WCtx&)> checkStmtOne =
            [&](ParsedFile& pf, int sidx, TypeEnv& env, const WCtx& ctx) {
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
                    case StmtKind::PrintStmt:
                        (void)checkExpr(pf, s.expr, env, ctx.fid, true);
                        if (s.expr >= 0) requireNameStrLen(pf, s.expr, env, ctx.fid, "打印");
                        break;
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
                    case StmtKind::IfStmt: {
                        // 覆盖层链：chain/s2/分支 env 皆子层（读回退、写只进本层），各支检查完即时合并进 merged；
                        // else-if 切换时把累积 env 摊平进 chain（原整表拷贝+ends 全量合并在多分支×多局部时为平方）
                        TypeEnv merged;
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
                            const int dec = decidableBool(pf, cs.cond);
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
                                mergeEnvInto(merged, thenEnv);
                                break;   // 后续分支走不到，不汇合
                            }
                            if (dec == 0) {
                                if (isElseIf) { flattenTypeEnvInto(chain, s2, &env); cur = cs.elseBegin; continue; }
                                if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, s2, ctx);
                                mergeEnvInto(merged, s2);
                                break;
                            }
                            if (cs.thenBegin >= 0) checkStmtList(pf, cs.thenBegin, cs.thenEnd, thenEnv, ctx);
                            mergeEnvInto(merged, thenEnv);
                            if (isElseIf) { flattenTypeEnvInto(chain, elseBase, &env); cur = cs.elseBegin; continue; }
                            if (cs.elseBegin >= 0) checkStmtList(pf, cs.elseBegin, cs.elseEnd, elseBase, ctx);
                            mergeEnvInto(merged, elseBase);
                            break;
                        }
                        mergeEnvInto(env, merged);
                        break;
                    }
                    case StmtKind::WhileStmt: {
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
                            break;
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
                        // 回边重查两遍仅限最外三层 while（wdepth<=2）：更深层一遍，使嵌套总成本 O(2^3·深度)=线性，
                        // 而非「第一遍 recheck=0 全深度下钻」的平方；单层/浅层嵌套的两遍类型汇合语义不变
                        const int loopPasses = (ctx.recheck == 0 && ctx.wdepth <= 2) ? 2 : 1;
                        for (int iter = 0; iter < loopPasses; ++iter) {
                            TypeEnv bodyEnv;
                            bodyEnv.base = &cur;
                            if (s.thenBegin >= 0) {
                                WCtx bodyCtx = ctx;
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
                        break;
                    }
                    case StmtKind::SwitchStmt: {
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
                        break;
                    }
                }
            };
        checkStmtList = [&](ParsedFile& pf, int b, int e2, TypeEnv& env, const WCtx& ctx) {
            // 直接子节点迭代：嵌套语句由父语句处理负责走其子树，扁平逐个访问随深度指数重复
            for (int i = b; i < e2;) {
                checkStmtOne(pf, i, env, ctx);
                const int nx = stmtSpanEnd(pf.stmts, i);
                i = nx > i ? nx : i + 1;
            }
        };

        // 顶层/函数体根枚举：未被任何区间覆盖的语句 + 未被语句拥有的变量记录，按位置交错
        tP1 = clk::now();
        // 根事件表单遍分桶预计算：原 collectRoots 每（轮，函数）全文件扫两遍语句一遍变量并标记 covered 再排序，
        // 单文件成本 O(轮数·F·文件语句数）。stmts/variables 在本检查期不增删，故一次算完：
        // coveredBy[i]=覆盖语句 i 的最近父语句所属类（归一后 enclosingFunc，-2=无父覆盖）；
        // 每类内被同类父覆盖的 VarDecl/Unique 的 varIndex 为 owned（其变量不单独成根），
        // 未被同类父覆盖且非 VarDecl/Unique 的语句为根（函数类另过 body 范围过滤，与驱动口径一致）。
        struct Ev { int line; int col; int rank; int idx; };
        std::vector<std::vector<std::vector<Ev>>> rootEvents(filePaths_.size());
        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            ParsedFile& pf2 = pfOf(fid2);
            const int nf2 = (int)pf2.functions.size();
            rootEvents[(size_t)fid2].resize((size_t)nf2 + 1);  // 下标 0=顶层，fi+1=函数 fi
            const int ns2 = (int)pf2.stmts.size();
            std::vector<int> coveredBy((size_t)ns2, -2);
            const auto markRange2 = [&](int enc, int b, int e2) {
                if (b < 0) return;
                for (int i = b; i < e2 && i < ns2; ++i) coveredBy[(size_t)i] = enc;
            };
            for (int i = 0; i < ns2; ++i) {
                const Stmt& s2 = pf2.stmts[(size_t)i];
                const int enc = clsOf(s2.enclosingFunc);
                markRange2(enc, s2.initBegin, s2.initEnd);
                markRange2(enc, s2.thenBegin, s2.thenEnd);
                markRange2(enc, s2.elseBegin, s2.elseEnd);
                for (const auto& c : s2.cases) markRange2(enc, c.begin, c.end);
            }
            std::vector<std::vector<int>> stmtsByClass((size_t)nf2 + 1), varsByClass((size_t)nf2 + 1);
            for (int i = 0; i < ns2; ++i) {
                const int enc = clsOf(pf2.stmts[(size_t)i].enclosingFunc);
                if (enc + 1 <= nf2) stmtsByClass[(size_t)enc + 1].push_back(i);
            }
            for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                const int enc = clsOf(pf2.variables[(size_t)vi].enclosingFunc);
                if (enc + 1 <= nf2) varsByClass[(size_t)enc + 1].push_back(vi);
            }
            for (int cls = 0; cls <= nf2; ++cls) {
                const int funcIdx = cls - 1;
                int bodyB = -1, bodyE = -1;
                if (funcIdx >= 0) {
                    const FunctionDecl& fn2 = pf2.functions[(size_t)funcIdx];
                    if (fn2.bodyBegin >= 0) { bodyB = fn2.bodyBegin; bodyE = fn2.bodyEnd; }
                }
                std::unordered_set<int> owned;
                std::vector<Ev> evs;
                for (const int i : stmtsByClass[(size_t)cls]) {
                    const Stmt& s2 = pf2.stmts[(size_t)i];
                    if (funcIdx >= 0 && (i < bodyB || i >= bodyE)) continue;
                    if (coveredBy[(size_t)i] == funcIdx) {
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            owned.insert(s2.varIndex);
                    } else if (s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) {
                        evs.push_back({s2.location.line, s2.location.col, 1, i});
                    }
                }
                for (const int vi : varsByClass[(size_t)cls])
                    if (!owned.count(vi)) {
                        const VarStmt& vs = pf2.variables[(size_t)vi];
                        evs.push_back({vs.location.line, vs.location.col, 0, vi});
                    }
                std::sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    return a.rank != b.rank ? a.rank < b.rank : a.idx < b.idx;
                });
                rootEvents[(size_t)fid2][(size_t)cls] = std::move(evs);
            }
        }
        const auto walkMixed = [&](ParsedFile& pf, int funcIdx, int bodyB, int bodyE, TypeEnv& env, const WCtx& ctx) {
            (void)bodyB; (void)bodyE;  // 根表已按驱动口径预计算
            for (const Ev& ev : rootEvents[(size_t)ctx.fid][(size_t)funcIdx + 1]) {
                if (ev.rank == 0) checkVarStmt(pf, pf.variables[(size_t)ev.idx], env, ctx.fid);
                else checkStmtOne(pf, ev.idx, env, ctx);
            }
        };

        for (int fid2 = 0; fid2 < (int)filePaths_.size(); ++fid2) {
            const ParsedFile& pf2 = pfOf(fid2);
            for (const VarStmt& vs : pf2.variables)
                // weak 赋值声明只是别名到目标格，不给目标格定义堆属性（目标格自身声明说了算）；weak *p; 空声明仍是自己的堆格。
                if (vs.heap && !(vs.weak && vs.form == VarForm::Assign)) {
                    const std::string k = keyOfVarLhs(vs, fid2);
                    if (!k.empty()) {
                        heapKeysByFile[(size_t)fid2].insert(k);
                        allHeapKeys.insert(k);
                    }
                }
        }
        tP2 = clk::now();
        // ---- 驱动：整体迭代到参数类型集不动点（错误在任一迭代触发）----
        // 全局格类型集也参与收敛：函数体后写的格可能在下一轮才被别处读到并报错（02 篇真全局并集）。
        for (int iter = 0; iter < 10; ++iter) {
            pendingLenErr.reset();
            changed = false;
            const size_t membersBefore = envMemberTotal(gEnv);
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                ParsedFile& pf = pfOf(fid);
                {   // 文件顶层
                    TypeEnv env; env.base = &gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    walkMixed(pf, -1, -1, -1, env, WCtx{fid, -1});
                    mergeEnvInto(gEnv, env, true);
                }
                for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                    const FunctionDecl& fn = pf.functions[(size_t)fi];
                    TypeEnv env; env.base = &gEnv;  // 覆盖层：读回退全局格、写只进本层，收尾合并增量
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        env[key] = parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
                        const ParSeqFact& pfct = parSeqs[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pfct.seen && !pfct.dead && pfct.v) env.seqs[key] = *pfct.v;
                        const ParIntFact& pict = parInts[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pict.seen && !pict.dead && pict.v) env.ints[key] = *pict.v;
                        const ParElemFact& pef = parElems[(size_t)fid][(size_t)fi][(size_t)pi];
                        if (pef.seen && !pef.dead && !pef.v.empty()) env.elemSeqs[key] = pef.v;
                    }
                    const WCtx ctx{fid, fi};
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        const FuncParam& pm = fn.params[(size_t)pi];
                        if (pm.defaultExpr >= 0) {
                            const TypeSet ds = checkExpr(pf, pm.defaultExpr, env, fid, true);
                            if (setUnionInto(parTypes[(size_t)fid][(size_t)fi][(size_t)pi], ds)) changed = true;
                            joinSeqFact(parSeqs[(size_t)fid][(size_t)fi][(size_t)pi],
                                        knownSeqOfExpr(pf, pm.defaultExpr, env, fid));
                            joinIntFact(parInts[(size_t)fid][(size_t)fi][(size_t)pi],
                                        knownIntOfExpr(pf, pm.defaultExpr, env, fid));
                            joinElemFact(parElems[(size_t)fid][(size_t)fi][(size_t)pi],
                                         elemSeqsOfExpr(pf, pm.defaultExpr, env, fid));
                            const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                            env[key] = parTypes[(size_t)fid][(size_t)fi][(size_t)pi];
                        }
                    }
                    if (fn.bodyBegin >= 0)
                        walkMixed(pf, fi, fn.bodyBegin, fn.bodyEnd, env, ctx);
                    else
                        walkMixed(pf, fi, -1, -1, env, ctx);
                    {
                        size_t oi2 = 0;
                        for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                            if (!fn.params[pi].output) continue;
                            const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                            joinSeqFact(retSeqs[(size_t)fid][(size_t)fi], chainSeq(env, key));
                            if (oi2 < retElems[(size_t)fid][(size_t)fi].size())
                                joinSeqFact(retElems[(size_t)fid][(size_t)fi][oi2], chainSeq(env, key));
                            ++oi2;
                        }
                    }
                    for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                        if (!fn.params[(size_t)pi].output) continue;
                        const std::string key = "L" + std::to_string(fid) + ":" + std::to_string(fi) + ":" + std::to_string(pi);
                        if (setUnionInto(parTypes[(size_t)fid][(size_t)fi][(size_t)pi], envGet(env, key))) changed = true;
                    }
                    mergeEnvInto(gEnv, env, true);
                }
            }
            if (envMemberTotal(gEnv) > membersBefore) changed = true;
            if (!changed) break;
        }
        if (pendingLenErr) throw *pendingLenErr;

        tP3 = clk::now();
        // ---- unsafe 警告扫描（第 8 / 34 篇）：不动点后只跑一次，警告上 stderr 不中断编译 ----
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            ParsedFile& pf = pfOf(fid);
            auto warnAt = [&](const Location& loc, const std::string& msg) {
                const std::string f = !loc.file.empty() ? loc.file : pf.path.string();
                std::cerr << f << ':' << loc.line << ':' << loc.col << ": 警告: " << msg << '\n';
            };
            const int nf = (int)pf.functions.size();
            // 每函数被 delete 的参数下标集（按参数总序），供跨函数释放判定
            std::vector<std::unordered_set<int>> fnDeletedParamIdx((size_t)nf);
            std::map<std::string, std::vector<int>> fnIdxByName;
            for (int fi = 0; fi < nf; ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                fnIdxByName[fn.name].push_back(fi);
                std::unordered_map<std::string, int> paramIdx;
                for (int pi = 0; pi < (int)fn.params.size(); ++pi) paramIdx[fn.params[(size_t)pi].name] = pi;
                if (fn.bodyBegin < 0) continue;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) {
                    const Stmt& st = pf.stmts[(size_t)si];
                    if (st.kind != StmtKind::DeleteStmt) continue;
                    const auto it = paramIdx.find(st.deleteName);
                    if (it != paramIdx.end()) fnDeletedParamIdx[(size_t)fi].insert(it->second);
                }
            }
            // unsafe 名单与逐类变量索引预计算一次（原 unsafeNamesOf 与泄漏扫描每函数全变量表扫一遍，O(F·V)）
            std::vector<std::unordered_set<std::string>> unsafeByEnc((size_t)nf + 1);
            std::vector<std::vector<int>> varIdxsByEnc((size_t)nf + 1);
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& v = pf.variables[(size_t)vi];
                if (v.enclosingFunc < -1 || v.enclosingFunc >= nf) continue;
                varIdxsByEnc[(size_t)v.enclosingFunc + 1].push_back(vi);
                if (v.unsafe) unsafeByEnc[(size_t)v.enclosingFunc + 1].insert(v.name);
            }
            // 顺序扫描：释放后使用 / 重复释放 / 跨函数释放后在本层续用
            const auto& unsafeNamesOf = [&](int enc) -> const std::unordered_set<std::string>& {
                return unsafeByEnc[(size_t)enc + 1];
            };
            auto scanStmts = [&](int enc, const std::vector<int>& stmtIdxs) {
                std::unordered_set<std::string> dead, warned, everDeleted;
                const std::unordered_set<std::string>& unsafeNames = unsafeNamesOf(enc);
                std::function<void(int)> walkExpr = [&](int ei) {
                    if (ei < 0 || ei >= (int)pf.exprs.size()) return;
                    const Expr& e = pf.exprs[(size_t)ei];
                    if (e.kind == ExprKind::Assign) {
                        walkExpr(e.b);
                        if (e.a >= 0 && e.a < (int)pf.exprs.size()) {
                            const Expr& t = pf.exprs[(size_t)e.a];
                            if (t.kind == ExprKind::Name && !t.parts.empty()) dead.erase(t.parts[0]);
                        }
                        return;
                    }
                    if (e.kind == ExprKind::Name && !e.parts.empty()) {
                        const std::string& nm = e.parts[0];
                        if (dead.count(nm) && !warned.count(nm)) {
                            warned.insert(nm);
                            warnAt(e.location, "变量「" + nm + "」已 delete 后又被使用：旧指针已释放，读到的是 none，继续使用可能访问失效内存");
                        }
                        return;
                    }
                    if (e.kind == ExprKind::Call && !e.parts.empty()) {
                        const auto fit = fnIdxByName.find(e.parts.back());
                        if (fit != fnIdxByName.end()) {
                            for (int cfi : fit->second) {
                                if (fnDeletedParamIdx[(size_t)cfi].empty()) continue;
                                const FunctionDecl& cfn = pf.functions[(size_t)cfi];
                                int ordinal = -1;
                                for (int pi = 0; pi < (int)cfn.params.size(); ++pi) {
                                    if (cfn.params[(size_t)pi].output) continue;
                                    ++ordinal;
                                    if (!fnDeletedParamIdx[(size_t)cfi].count(pi)) continue;
                                    if (ordinal >= (int)e.args.size()) continue;
                                    const int ai = e.args[(size_t)ordinal];
                                    if (ai < 0 || ai >= (int)pf.exprs.size()) continue;
                                    const Expr& ae = pf.exprs[(size_t)ai];
                                    if (ae.kind == ExprKind::Name && !ae.parts.empty() && unsafeNames.count(ae.parts[0])) {
                                        warnAt(ae.location, "unsafe 变量「" + ae.parts[0] + "」传入「" + cfn.name + "」后在函数内被 delete，调用后不可再使用");
                                        dead.insert(ae.parts[0]);
                                        everDeleted.insert(ae.parts[0]);
                                    }
                                }
                            }
                        }
                    }
                    walkExpr(e.a);
                    walkExpr(e.b);
                    for (int c : e.args) walkExpr(c);
                };
                // 顶层变量记录不在 stmts 中：按位置合并进扫描序（再赋值清除 dead 集）
                std::vector<const VarStmt*> topVars;
                if (enc < 0)
                    for (const VarStmt& v : pf.variables)
                        if (v.enclosingFunc < 0) topVars.push_back(&v);
                size_t varPtr = 0;
                auto flushVars = [&](const Location* upto) {
                    while (varPtr < topVars.size() &&
                           (!upto || std::tie(topVars[varPtr]->location.line, topVars[varPtr]->location.col) <
                                     std::tie(upto->line, upto->col))) {
                        const VarStmt& v = *topVars[varPtr++];
                        if (v.exprIndex >= 0) walkExpr(v.exprIndex);
                        dead.erase(v.name);
                    }
                };
                for (int si : stmtIdxs) {
                    const Stmt& st = pf.stmts[(size_t)si];
                    flushVars(&st.location);
                    if (st.kind == StmtKind::DeleteStmt) {
                        if (dead.count(st.deleteName))
                            warnAt(st.location, "重复 delete「" + st.deleteName + "」：指针已释放，再次释放是未定义行为");
                        dead.insert(st.deleteName);
                        everDeleted.insert(st.deleteName);
                        continue;
                    }
                    if (st.varIndex >= 0 && st.varIndex < (int)pf.variables.size()) {
                        const VarStmt& v = pf.variables[(size_t)st.varIndex];
                        if (v.exprIndex >= 0) walkExpr(v.exprIndex);
                        dead.erase(v.name);
                        continue;
                    }
                    if (st.expr >= 0) walkExpr(st.expr);
                    if (st.cond >= 0) walkExpr(st.cond);
                }
                flushVars(nullptr);
                // 泄漏：从未被 delete 的 unsafe 变量（直删与被调函数释放都算已释放；
                // delete 后再赋值不清除账目，按名字近似）
                for (const int vi : varIdxsByEnc[(size_t)enc + 1]) {
                    const VarStmt& v = pf.variables[(size_t)vi];
                    if (v.unsafe && !everDeleted.count(v.name))
                        warnAt(v.location, "unsafe 变量「" + v.name + "」没有被 delete，作用域结束时泄漏（建议加 delete " + v.name + "，或去掉 unsafe）");
                }
            };
            {
                std::vector<int> topIdxs;
                for (int si = 0; si < (int)pf.stmts.size(); ++si)
                    if (pf.stmts[(size_t)si].enclosingFunc < 0) topIdxs.push_back(si);
                scanStmts(-1, topIdxs);
            }
            for (int fi = 0; fi < nf; ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.bodyBegin < 0) continue;
                std::vector<int> idxs;
                for (int si = fn.bodyBegin; si < fn.bodyEnd && si < (int)pf.stmts.size(); ++si) idxs.push_back(si);
                scanStmts(fi, idxs);
            }
        }
        if (timing)
            std::cerr << "计时 exprcheck: pre=" << msOf(tP0, tP1) << "ms roots=" << msOf(tP1, tP2)
                      << "ms rounds=" << msOf(tP2, tP3) << "ms warn="
                      << msOf(tP3, clk::now()) << "ms\n";
    }

}  // namespace rp::modules
