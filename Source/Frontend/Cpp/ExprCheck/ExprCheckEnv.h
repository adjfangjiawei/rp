#pragma once
// 检查环境与事实（自 ExprCheckInternal.h 拆出）：KnownSeq/TypeEnv/Par*Fact 结构与
// env 链式读写层（chain*/erase*/flattenTypeEnvInto）。
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ExprCheckTypeSet.h"

namespace rp::modules {
    namespace exprcheck {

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

    }  // namespace exprcheck
}  // namespace rp::modules
