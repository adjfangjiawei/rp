#pragma once
// 变量绑定共享类型与助手（原 Variables.cpp 模块层自由助手）：格引用、名字状态表与绑定上下文。
#include "ModuleInternal.h"

#include <functional>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rp::modules {
    namespace variables {

        // ---- 检查助手（自由函数，原为 resolveVariables 内的无捕获 lambda；类型同上移） ----
        struct CellRef { VarBinding kind = VarBinding::Unresolved; int fileId = -1; int block = -1; std::string scope; std::string cellName;
};

        // 函数可见性快照：定义点序号（处理序 event 计数）。外层可见性按序号惰性判定
        // （真全局声明序号/块变量创建序号 < 定义序号且取较晚者），免逐函数拷贝可见名表
        // （单段落万级真全局 × 万级函数时拷贝是平方项，实测 varglobal3000 scan 8.3s）。
        struct FuncSnap { std::string scope; int fid = -1; int blockId = -1; long long seq = 0; };

        // ---- 表达式层绑定（第 1、2、4、6 篇）：名字归属回填到 Expr.bind* 组 ----
        // 函数内语句走 resolveFuncBody 的状态行走；段落顶层语句走主遍的行走，
        // 两者共用此处的 bindExpr/bindTarget，差异由 BindCtx 的 state/outer 表达。
        struct NameState {
            VarBinding kind = VarBinding::Unresolved;
            int rec = -1;                 // 导入绑定记录下标（Block/True 且经 import 时）
            CellRef ref;
            int varStmt = -1;             // 声明它的 VarStmt 下标（本地类）
            int slot = -1;                // Param=参数下标；Local 系=槽号
            bool module = false;          // 整模块导入占位（点分读走 dottedScope）
            int ownerFunc = -1;           // Local 系槽的属主函数下标（-1 = 条目所在层同层兜底）
        };

        // 名字状态表（覆盖层）：parent 非空时读回退外层、写只进本层（switch 各 case 子 env 用，开销 O(1)，
        // 原整表拷贝使多 case×多局部为平方）；拷贝恒摊平深拷贝，分支副本的快照语义与原普通 map 一致
        struct NameStateMap {
            const NameStateMap* parent = nullptr;
            std::unordered_map<std::string, NameState> own;
            NameStateMap() = default;
            NameStateMap(const NameStateMap& o) { flattenFrom(o); }
            NameStateMap& operator=(const NameStateMap& o) {
                if (this == &o) return *this;
                NameStateMap tmp;   // 先在临时表摊平完再落本层：源链可能含本层（chain=s2 切换），先清空会毁层
                tmp.flattenFrom(o);
                own = std::move(tmp.own);
                parent = nullptr;
                return *this;
            }
            void flattenFrom(const NameStateMap& o) {
                if (o.parent) flattenFrom(*o.parent);
                for (const auto& [k, v] : o.own) own[k] = v;
            }
            const NameState* findChain(const std::string& k) const {
                for (const NameStateMap* e = this; e; e = e->parent) {
                    const auto it = e->own.find(k);
                    if (it != e->own.end()) return &it->second;
                }
                return nullptr;
            }
            using iterator = std::unordered_map<std::string, NameState>::iterator;
            iterator find(const std::string& k) {   // 命中链上键则种入本层返本层迭代器（原地改写语义不变），未命中返 end()
                auto it = own.find(k);
                if (it != own.end()) return it;
                if (parent) if (const NameState* v = parent->findChain(k)) return own.emplace(k, *v).first;
                return own.end();
            }
            iterator end() { return own.end(); }
            NameState& operator[](const std::string& k) {
                auto it = own.find(k);
                if (it != own.end()) return it->second;
                if (parent) if (const NameState* v = parent->findChain(k)) return own.emplace(k, *v).first->second;
                return own[k];
            }
        };

        struct BindCtx {
            int fid = -1;
            int funcIdx = -1;
            int blockId = 0;
            std::string seg;
            const FuncSnap* snap = nullptr;   // 函数内：定义点快照（outer 按此查）
            NameStateMap* state = nullptr;    // 当前作用域状态（调用方持有副本行走）
            int* nextSlot = nullptr;
            int mode = 0;                     // 0 普通（函数体顶层）/ 1 循环体 / 2 语句内（init 与分支体）
            bool topLevel = false;
            std::function<bool(const std::string&)> varExistsHere;  // 仅顶层：本块/真全局已存在变量格时为真（不创建）
            // 外层名字解析：找到可见外层格返回 true 并填 ref/rec/moduleOut
            std::function<bool(const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& moduleOut)> outer;
        };

                // ---- 作用域面备忘（旧逐 dest 全链展开为 entries × 链深；结构与 Functions 面同）----
                // face(S)：S 导出变量面摊平为相对名条目表，只按源作用域计算一次并缓存；
                // 单成员过滤面条目非空 ⇔ 旧 expandVars 的 found（归纳于 rec 结构）。
                // Own 条目 via 取应用 rec 位置；Via 条目携带引入层 rec 位置（报错定位与旧展开一致）。
                // 环路径构建结果不入缓存、按 demand 重算；同源重复条目建面期去重（appendContrib），
                // 异源同名保留、应用时按旧规则报错。
                struct FaceEntry {
                    std::string rel;        // 相对源作用域的点分名（子段摊平带子段名前缀）
                    CellRef ref;            // 源单元
                    int viaIdx = -1;        // Via 条目引入层 rec 位置下标（faceLocs；Own 条目不用）           // Via 条目引入层 rec 位置（Own 条目不用）
                    bool own = false;
                };

                // 建面期去重：同一 (相对名, 源格) 重复条目保留只放大菱形路径数（面大小随路径数
                // 翻倍，深菱形即指数爆炸/OOM）；applyFace 对同源重复条目本就跳过，保留首见
                // （via 随首条）与旧逐条应用逐项等价。判等字段与 applyFace 同源判定一致。
                // 去重键 = 相对名 + 源格（判等字段与 applyFace 同源判定一致）；按帧增量维护累计 seen，
                // 免每次 append 从 out 全表重建并逐条拼字符串键（旧实现 O(条目数) 拼串/次 append）
                struct FaceKey {
                    std::string rel;
                    std::string cellName;
                    int kind = 0, fileId = 0, block = 0;
                    bool operator==(const FaceKey& o) const {
                        return kind == o.kind && fileId == o.fileId && block == o.block &&
                               rel == o.rel && cellName == o.cellName;
                    }
                };

                struct FaceKeyHash {
                    size_t operator()(const FaceKey& k) const {
                        size_t h = std::hash<std::string>{}(k.rel);
                        h ^= std::hash<std::string>{}(k.cellName) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
                        h ^= (size_t)(unsigned)(k.kind * 1315423911u) + (size_t)(unsigned)(k.fileId * 2654435761u) +
                             (size_t)(unsigned)(k.block * 40503u) + (h << 6) + (h >> 2);
                        return h;
                    }
                };

        inline std::string scopeKeyOf(int fid, const std::string& segment) {
            return segment.empty() ? "@f" + std::to_string(fid) : segment;
        }

        inline std::string trueKey(const std::string& scope, const std::string& name) {
            return scope + '\x1f' + name; }

        inline std::string blockKey(int fid, int block, const std::string& name) {
            return std::to_string(fid) + '\x1f' + std::to_string(block) + '\x1f' + name;
        }

        inline void fillFromState(Expr& e, const NameState& ns, const std::string& name, const BindCtx& ctx) {
            e.bindKind = ns.kind;
            e.bindRec = ns.rec;
            e.bindModule = ns.module;
            switch (ns.kind) {
                case VarBinding::Param:
                case VarBinding::Local:
                case VarBinding::LoopLocal:
                case VarBinding::InitLocal:
                    e.bindParam = ns.slot;
                    e.bindOwnerFunc = ns.ownerFunc >= 0 ? ns.ownerFunc : ctx.funcIdx;
                    e.bindScope = ctx.topLevel ? "T" : "F";
                    break;
                case VarBinding::PrivateGlobal:
                    e.bindFile = ctx.fid;
                    e.bindCellName = name;
                    break;
                case VarBinding::BlockGlobal:
                case VarBinding::TrueGlobal:
                    e.bindScope = ns.ref.scope;
                    e.bindFile = ns.ref.fileId;
                    e.bindBlock = ns.ref.block;
                    e.bindCellName = ns.ref.cellName;
                    break;
                case VarBinding::LiteralGlobal:
                    e.bindScope = ns.ref.scope;
                    e.bindFile = ns.ref.fileId;
                    e.bindBlock = -1;
                    e.bindCellName = ns.ref.cellName;
                    break;
                default:
                    break;
            }
        }

        inline bool flattenDotted(const ParsedFile& pf, int idx, std::vector<std::string>& out) {
            std::vector<std::string> dots;
            int cur = idx;
            while (cur >= 0 && cur < (int)pf.exprs.size() && pf.exprs[(size_t)cur].kind == ExprKind::DotIndex) {
                const Expr& de = pf.exprs[(size_t)cur];
                dots.push_back(de.parts.empty() ? std::string() : de.parts[0]);
                cur = de.a;
            }
            if (cur < 0 || cur >= (int)pf.exprs.size() || pf.exprs[(size_t)cur].kind != ExprKind::Name) return false;
            out = pf.exprs[(size_t)cur].parts;
            out.insert(out.end(), dots.rbegin(), dots.rend());
            return true;
        }

        inline void recordInitShadows(ParsedFile& pf, Stmt& owner, int b, int e2,
                                          const NameStateMap& outerState, const std::string& prefix) {
            if (b < 0) return;
            for (int i = b; i < e2 && i < (int)pf.stmts.size(); ++i) {
                const Stmt& s = pf.stmts[(size_t)i];
                if ((s.kind != StmtKind::VarDeclStmt && s.kind != StmtKind::UniqueStmt) || s.varIndex < 0) continue;
                const VarStmt& vs = pf.variables[(size_t)s.varIndex];
                if (vs.binding != VarBinding::InitLocal) continue;
                const NameState* ov = outerState.findChain(vs.name);
                if (!ov || ov->kind == VarBinding::Unresolved) continue;
                InitShadowInfo info;
                info.name = vs.name;
                info.outerKind = ov->kind;
                if (ov->kind == VarBinding::BlockGlobal || ov->kind == VarBinding::TrueGlobal) {
                    info.outerScope = ov->ref.scope;
                    info.outerFile = ov->ref.fileId;
                    info.outerBlock = ov->ref.block;
                    info.outerCellName = ov->ref.cellName;
                    info.outerRec = ov->rec;
                } else {
                    info.outerCellName = vs.name;
                    info.outerRec = ov->slot;   // 本地类外层：outerRec 记来源槽号
                    info.outerOwnerFunc = ov->ownerFunc;
                }
                info.shadowCellName = prefix + "$" + vs.name;
                info.shadowRec = s.varIndex;
                owner.initShadows.push_back(std::move(info));
            }
        }

        inline VarBinding localKindOf(int mode) {
                    return mode == 1 ? VarBinding::LoopLocal : mode == 2 ? VarBinding::InitLocal : VarBinding::Local;
                }

        inline void setOuterCellsTop(VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                             std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
                bindOut = ref.kind;
                scopeOut = ref.scope;
                fileOut = ref.fileId;
                blockOut = ref.block;
                cellNameOut = ref.cellName;
                recOut = rec;
            }

        inline FaceKey faceKeyOf(const FaceEntry& e) {
                    return FaceKey{e.rel, e.ref.cellName, (int)e.ref.kind, e.ref.fileId, e.ref.block};
                }

    }  // namespace variables
}  // namespace rp::modules
