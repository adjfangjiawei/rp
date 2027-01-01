#pragma once
// 表达式检查共享类型与助手（原 ExprCheck.cpp 匿名命名空间与模块层自由助手）：
// 类型集、TypeEnv、已知序列/整数事实与逐成员对校验助手。
#include "ModuleInternal.h"

#include <algorithm>
#include <optional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>

namespace rp::modules {
    namespace exprcheck {

        using TypeSet = std::vector<std::string>;   // 排序去重后的类型名集


        inline bool isIntType(const std::string& t) { return parseTypeName(t).kind == TKind::Int; }

        inline void setNormalize(TypeSet& s) {
            std::sort(s.begin(), s.end());
            s.erase(std::unique(s.begin(), s.end()), s.end());
        }
        inline TypeSet setOf1(const std::string& one) { return {one}; }
        inline bool setUnionInto(TypeSet& dst, const TypeSet& src) {
            const size_t before = dst.size();
            dst.insert(dst.end(), src.begin(), src.end());
            setNormalize(dst);
            return dst.size() != before;
        }
        inline bool setContains(const TypeSet& s, const std::string& t) {
            return std::binary_search(s.begin(), s.end(), t);
        }

        inline bool validUtf8(const std::string& s) {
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

        inline PairRes arithPair(BinOpX op, const std::string& ta, const std::string& tb) {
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

        inline PairRes validatePair(BinOpX op, const std::string& ta, const std::string& tb) {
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
        inline bool isStackNameVar(const Expr& e) {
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
        inline bool nameUsedAfterLoc(const ParsedFile& pf, const Expr& self, const Location& afterLoc) {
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


        // ---- 检查助手（自由函数，原为 checkExpressions 内的无捕获 lambda；类型同上移） ----
        // 编译期可决定的已知序列（字节内容/长度范围）：下标越界读与 str() 非 UTF-8 的编译期判定用。
        // lo=最小逻辑下标（≤0，向左补齐后为负），hi=最大逻辑下标；hasBytes 时 bytes 与 [lo,hi] 对齐。
        struct KnownSeq {
            long long lo = 0;
            long long hi = -1;
            bool hasBytes = false;
            long long repBase = -1;    // 假变长溯源：基底长（-1 = 非虚拟重复结果）
            long long repFactor = -1;  // 静态总份数（repRuntime 时无效）
            bool repRuntime = false;   // 总份数含运行期次数：|V| 不可判定，但基底+快照可流式消费
            int repCountParam = -1;    // 运行期次数来源形参下标（return 溯源传播用，-1 = 不可追）
            bool multiKnown = false;   // 全部汇合路/调用点长度编译期已知但可各异（逐点折叠）；seqLenOf 为 -1
            std::vector<unsigned char> bytes;
            bool operator==(const KnownSeq& o) const {
                return lo == o.lo && hi == o.hi && hasBytes == o.hasBytes && bytes == o.bytes &&
                   repBase == o.repBase && repFactor == o.repFactor && repRuntime == o.repRuntime && repCountParam == o.repCountParam && multiKnown == o.multiKnown;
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
            std::unordered_set<std::string> addrValKeys;   // 本层登记为 getaddress 地址值持有者的键（打印读点拒绝）
            std::unordered_set<std::string> addrValDead;   // 本层已清除（挡 base 的登记），同 deadSeqs 覆盖层口径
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

        inline long long msOf(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
            return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
        }

        inline std::string keyOfCells(VarBinding kind, const std::string& scope, int file, int block,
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

        inline TypeSet envGet(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return {};
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->types.find(key);
                if (it != e->types.end()) return it->second;
                e = e->base;
            }
            return {};
        }

        inline size_t envMemberTotal(const TypeEnv& env) {
            size_t n = 0;
            for (const auto& kv : env.types) n += kv.second.size();
            return n;
        }

        inline std::optional<std::string> chainTypeOf(const TypeEnv& env, const std::string& key) {
            const TypeEnv* e = &env;
            while (e) {
                const auto it = e->typeOf.find(key);
                if (it != e->typeOf.end()) return it->second;
                if (e->deadTypeOf.count(key)) return std::nullopt;
                e = e->base;
            }
            return std::nullopt;
        }

        inline std::optional<KnownSeq> chainSeq(const TypeEnv& env, const std::string& key) {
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

        inline bool chainAddrVal(const TypeEnv& env, const std::string& key) {
            if (key.empty()) return false;
            const TypeEnv* e = &env;
            while (e) {
                if (e->addrValDead.count(key)) return false;
                if (e->addrValKeys.count(key)) return true;
                e = e->base;
            }
            return false;
        }

        inline void seqErase(TypeEnv& env, const std::string& key) {
            env.seqs.erase(key);
            if (env.base) env.deadSeqs.insert(key);
        }

        inline std::optional<long long> chainInt(const TypeEnv& env, const std::string& key) {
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

        inline std::optional<std::vector<std::optional<KnownSeq>>> chainElems(const TypeEnv& env, const std::string& key) {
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

        inline void intErase(TypeEnv& env, const std::string& key) {
            env.ints.erase(key);
            if (env.base) env.deadInts.insert(key);
        }

        inline void elemErase(TypeEnv& env, const std::string& key) {
            env.elemSeqs.erase(key);
            if (env.base) env.deadElemSeqs.insert(key);
        }

        inline void typeOfRevEraseKey(TypeEnv& env, const std::string& key) {
            const auto it = env.typeOf.find(key);
            if (it == env.typeOf.end()) return;
            const auto rit = env.typeOfRev.find(it->second);
            if (rit != env.typeOfRev.end()) {
                rit->second.erase(key);
                if (rit->second.empty()) env.typeOfRev.erase(rit);
            }
            env.typeOf.erase(it);
        }

        inline void typeOfEraseValue(TypeEnv& env, const std::string& val) {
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

        inline void flattenTypeEnvInto(TypeEnv& dst, const TypeEnv& src, const TypeEnv* stopAt) {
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

        inline TypeSet literalTypeOf(const Expr& e) {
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

        inline bool isLiteralZero(const Expr& e) {
            return e.kind == ExprKind::Literal &&
                   ((e.basicKind == BasicKind::Int && e.intText == "0") ||
                    (e.basicKind == BasicKind::Float && e.floatValue == 0.0));
        }

        inline bool literalIntInRange(const Expr& e, long long lo, long long hi) {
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

        inline bool parseLitInt(const Expr& e, long long& out) {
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

        inline bool parseLitI128(const Expr& e, __int128& out) {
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

        inline bool intRangeOf(const TInfo& ti, __int128& mn, __int128& mx) {
            if (ti.kind != TKind::Int || ti.big || ti.bits < 1 || ti.bits >= 128) return false;
            mn = -((__int128)1 << (ti.bits - 1));
            mx = ((__int128)1 << (ti.bits - 1)) - 1;
            return true;
        }

        inline long long radixOf(const TInfo& ti) {
            if (ti.prefix == "hex-") return 16;
            if (ti.prefix == "binary-") return 2;
            if (ti.prefix.rfind("base-", 0) == 0 && ti.prefix.size() > 6) {
                const long long b = std::atoll(ti.prefix.substr(5, ti.prefix.size() - 6).c_str());
                return b >= 2 ? b : 10;
            }
            return 10;
        }

        inline bool checkedPowI128(__int128 base, long long exp, __int128& out) {
            __int128 r = 1;
            while (exp > 0) {
                if (exp & 1LL) { if (__builtin_mul_overflow(r, base, &r)) return true; }
                exp >>= 1;
                if (exp && __builtin_mul_overflow(base, base, &base)) return true;
            }
            out = r;
            return false;
        }

        inline std::optional<KnownSeq> fromBytes(const std::string& t) {
                    if (t.size() > (size_t)(1 << 20)) return std::nullopt;
                    KnownSeq ks;
                    ks.lo = 0;
                    ks.hi = (long long)t.size() - 1;
                    ks.hasBytes = true;
                    ks.bytes.assign(t.begin(), t.end());
                    return ks;
                }

        inline long long seqLenOf(const KnownSeq& ks) {
            return (ks.repRuntime || ks.multiKnown) ? -1 : ks.hi - ks.lo + 1; }

        // 拼接（含 ←←← 追加的运行时值）：两边皆知才知；内容皆知则内容相接，否则仅长度
        inline std::optional<KnownSeq> concatSeqs(const std::optional<KnownSeq>& a, const std::optional<KnownSeq>& b) {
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
        }

        // 重复 c 份（↑ 语第 8 篇裁定：cnt+1 份在调用处折算，此处 c 为实际份数；c<=0 得空串）
        inline std::optional<KnownSeq> repeatSeq(const KnownSeq& a, long long c) {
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
        }

        inline std::string floatRepr(double v) {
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

        inline std::optional<long long> fitLL(__int128 v) {
                if (v > (__int128)4e18 || v < -(__int128)4e18) return std::nullopt;
                return (long long)v;
            }

        inline bool matchSignature(const FunctionDecl& fn, const std::vector<std::string>& argNames,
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

        // 调用头是参数名（沿 encFunc 链）：参数遮蔽同名函数，该调用是经函数值槽位的调用
        // （FuncAddrAnalyzer 按绑定处理；此处只作 refine 阶段的不判定标记共用）。
        inline bool callHeadIsParamName(const ParsedFile& pf, const Expr& e) {
            if (e.parts.size() != 1) return false;
            const std::string& nm = e.parts[0];
            for (int anc = e.encFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                for (const FuncParam& pm : pf.functions[(size_t)anc].params)
                    if (pm.name == nm) return true;
                anc = pf.functions[(size_t)anc].parentFunc;
            }
            return false;
        }

        // 调用头名宽松地可能是函数值槽位（参数链命中，或同文件有右值 Ref 形态的同名变量记录）：
        // refineCallTargets 据此把顶层无函数匹配的调用留待 FuncAddrAnalyzer 判定（函数解析已同口径放行）。
        inline bool callHeadMayBeFuncSlot(const ParsedFile& pf, const Expr& e) {
            if (callHeadIsParamName(pf, e)) return true;
            if (e.parts.size() != 1) return false;
            const std::string& nm = e.parts[0];
            const auto inChain = [&](int anc) {
                for (int a = e.encFunc; a >= 0 && a < (int)pf.functions.size(); a = pf.functions[(size_t)a].parentFunc)
                    if (a == anc) return true;
                return false;
            };
            for (const VarStmt& vs : pf.variables) {
                if (vs.lhsParts.size() != 1 || vs.name != nm || vs.valueKind != VarValueKind::Ref) continue;
                if (vs.enclosingFunc < 0) {
                    if (vs.segment == e.seg) return true;
                } else if (inChain(vs.enclosingFunc)) {
                    return true;
                }
            }
            return false;
        }

        inline void failPair(PairFail f, const Expr* L, const Expr* R, const std::string& ta, const std::string& tb,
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

        inline std::string nameOf(const Expr* e) {
                return (e && e->kind == ExprKind::Name && e->parts.size() == 1) ? e->parts[0] : std::string{};
            }

        inline void requireBool(ParsedFile& pf, int condIdx, const TypeSet& s, const Location& loc) {
            for (const std::string& m : s)
                if (m != "bool") throw Error(loc, "条件必须是布尔值");
            if (s.empty() && condIdx >= 0 && condIdx < (int)pf.exprs.size() &&
                pf.exprs[(size_t)condIdx].kind == ExprKind::Name)
                throw Error(loc, "条件必须是布尔值");
        }

        inline int clsOf(int enc) {
            return enc < 0 ? -1 : enc; }

    }  // namespace exprcheck
}  // namespace rp::modules
