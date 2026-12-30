// 变量声明跨文件面（#20）：按执行处理序（文件 linkOrder、文件内段落 priority 稳定序）
// 逐块绑定每条声明/赋值（块变量/真全局/局部/专有，见第 17 篇），回填 VarStmt 的
// binding 组字段供 Codegen 生成 IR；并做三查：真全局同段重复、导出同名唯一、
// 依赖模块变量的函数禁单独 import。内容哈希混合（hashVariableRecords）供 CacheKey.cpp。
#include "ModuleInternal.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>

namespace rp::modules {

    uint64_t hashVariableRecords(uint64_t hash, const ParsedFile& parsed) {
        // 只混源形态字段（解析产物），不混绑定回填组（接口命中恢复后绑定重算，键须与解析路径一致）。
        std::string number;
        for (const VarStmt& stmt : parsed.variables) {
            hash = fnvMix(hash, "variable ");
            hash = fnvMix(hash, stmt.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(stmt.enclosingFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.blockId); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.form); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.valueKind); hash = fnvMix(hash, number);
            hash = fnvMix(hash, stmt.exported ? ":1:" : ":0:");
            number.clear(); appendUint(number, (uint64_t)((stmt.colonEq ? 1u : 0u) | (stmt.shared ? 2u : 0u) | (stmt.importGlobal ? 4u : 0u) | (stmt.nameImplicit ? 8u : 0u) |
             (stmt.unsafe ? 16u : 0u) | (stmt.unique ? 32u : 0u) | (stmt.heap ? 64u : 0u) | (stmt.weak ? 128u : 0u))); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.lhsParts.size(); ++pi) {  // 逐段混合与 joinParts 整串混合字节流逐字一致，免每语句两次拼串分配
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.lhsParts[pi]);
            }
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.valueParts.size(); ++pi) {
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.valueParts[pi]);
            }
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.basicKind); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.basicType); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.intText); hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, std::bit_cast<unsigned long long>(stmt.floatValue)); hash = fnvMix(hash, number); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.boolValue ? "1" : "0"); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.textValue); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)stmt.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }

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

        std::string scopeKeyOf(int fid, const std::string& segment) {
            return segment.empty() ? "@f" + std::to_string(fid) : segment;
        }

        std::string trueKey(const std::string& scope, const std::string& name) {
            return scope + '\x1f' + name; }

        std::string blockKey(int fid, int block, const std::string& name) {
            return std::to_string(fid) + '\x1f' + std::to_string(block) + '\x1f' + name;
        }

        void fillFromState(Expr& e, const NameState& ns, const std::string& name, const BindCtx& ctx) {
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

        bool flattenDotted(const ParsedFile& pf, int idx, std::vector<std::string>& out) {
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

        void recordInitShadows(ParsedFile& pf, Stmt& owner, int b, int e2,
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

        VarBinding localKindOf(int mode) {
                    return mode == 1 ? VarBinding::LoopLocal : mode == 2 ? VarBinding::InitLocal : VarBinding::Local;
                }

        void setOuterCellsTop(VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                             std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
                bindOut = ref.kind;
                scopeOut = ref.scope;
                fileOut = ref.fileId;
                blockOut = ref.block;
                cellNameOut = ref.cellName;
                recOut = rec;
            }

        FaceKey faceKeyOf(const FaceEntry& e) {
                    return FaceKey{e.rel, e.ref.cellName, (int)e.ref.kind, e.ref.fileId, e.ref.block};
                }

    void System::resolveVariables() {
        size_t totalVars = 0;
        bool anyExprLayer = false;
        for (const auto& path : filePaths_) {
            const ParsedFile& pf0 = resolvedFiles.at(path).parsed;
            totalVars += pf0.variables.size();
            if (pf0.hasExprLayer()) anyExprLayer = true;
        }
        if (totalVars == 0 && !anyExprLayer) return;

        struct TrueCell { int fileId; bool exported = false; long long declSeq = 0; std::string importFrom; long long globalSeq = -1; };
        struct BlockCell { std::string scope; bool exported = false; Location exportLoc; bool hasExportLoc = false; long long createSeq = 0; long long globalSeq = -1; };
        struct VisRef { CellRef ref; int rec = -1; };  // rec>=0：导入绑定，ref 为预置值（file/block/cellName 第二遍回填）
        struct BlockBoundEntry { CellRef ref; int rec = -1; };
        // import 变量成员绑定记录：主遍登记（顺序与快照序号在此确定），第二遍出口表齐全后落到源单元。
        struct ImportBindRec {
            VarBinding kind = VarBinding::BlockGlobal;
            std::string scope;     // 源模块作用域键
            std::string member;    // 源导出成员名
            std::string bindName;  // 本地绑定名
            long long seq = 0;
            int fid = -1;
            int blockId = -1;
            Location loc;
            CellRef ref;
            bool filled = false;
        };
        std::vector<ImportBindRec> importBinds;
        std::unordered_map<std::string, std::vector<int>> impByBlock;  // blockKey(fid,block,"") -> 记录下标（快照可见性）
        long long curSeq = 0;  // 处理序 event 序号（主遍每事件递增）

        std::unordered_map<std::string, TrueCell> trueCells;    // scope\x1fname -> 真全局单元
        std::unordered_map<std::string, BlockCell> blockCells;  // fid\x1fblock\x1fname -> 块变量单元
        std::vector<std::pair<VarStmt*, int>> deferred;         // 点分路径语句第二遍处理（出口表齐全后）

        const auto markExported = [&](VarBinding kind, const std::string& scope, int fid, int block,
                                      const std::string& name, const Location& loc) {
            if (kind == VarBinding::TrueGlobal) {
                const auto it = trueCells.find(trueKey(scope, name));
                if (it != trueCells.end()) it->second.exported = true;
            } else if (kind == VarBinding::BlockGlobal) {
                BlockCell& cell = blockCells[blockKey(fid, block, name)];
                cell.scope = scope;
                if (!cell.exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
                cell.exported = true;
            }
        };
        const auto cellRefOf = [&](VarBinding kind, const std::string& scope, int fid, int block,
                                   const std::string& name) -> CellRef {
            if (kind == VarBinding::TrueGlobal) {
                const auto it = trueCells.find(trueKey(scope, name));
                return {kind, it == trueCells.end() ? fid : it->second.fileId, -1, scope, name};
            }
            return {kind, fid, block, scope, name};
        };

        // 定义点可见的外层归属：真全局声明、本块块变量创建与本块 import 绑入均在定义序号之前者，
        // 更晚成立者胜（块变量先建、真全局后声明时，定义在声明后的函数绑真全局，先于声明的绑块变量）。
        // 普通读/extern 按创建序号可见（先读后写状态随读绑定外层）；箭头左目标（arrowStrict）按写解析：
        // 块变量须带 global 标记（globalSeq）或 ↑ 导出才直绑外层，否则在函数内新建局部（04 篇 4.1）。
        const auto visibleBinding = [&](const FuncSnap& snap, const std::string& name, bool arrowStrict) -> VisRef {
            VisRef best;
            long long bestSeq = -1;
            const auto tit = trueCells.find(trueKey(snap.scope, name));
            if (tit != trueCells.end() && tit->second.declSeq < snap.seq) {
                best.ref = cellRefOf(VarBinding::TrueGlobal, snap.scope, snap.fid, -1, name);
                bestSeq = tit->second.declSeq;
            }
            const auto bit = blockCells.find(blockKey(snap.fid, snap.blockId, name));
            const long long visSeq = bit != blockCells.end()
                ? (arrowStrict ? (bit->second.globalSeq >= 0 ? bit->second.globalSeq
                                                              : (bit->second.exported ? bit->second.createSeq : -1))
                               : bit->second.createSeq) : -1;
            if (bit != blockCells.end() && visSeq >= 0 && visSeq < snap.seq && visSeq > bestSeq) {
                best.ref = {VarBinding::BlockGlobal, snap.fid, snap.blockId, snap.scope, name};
                best.rec = -1;
                bestSeq = visSeq;
            }
            const auto iit = impByBlock.find(blockKey(snap.fid, snap.blockId, ""));
            if (iit != impByBlock.end()) {
                for (const int ridx : iit->second) {
                    const ImportBindRec& rec = importBinds[(size_t)ridx];
                    if (rec.bindName == name && rec.seq < snap.seq && rec.seq > bestSeq) {
                        best.ref = rec.ref;
                        best.rec = ridx;
                        bestSeq = rec.seq;
                    }
                }
            }
            return best;
        };

        // ImportBind 源分类：整模块（module）/ 变量成员（member+scope）/ 未知（函数导入，归 Resolve 绑定）。
        // 变量成员存在性先按解析级导出记号试探（区分同名函数导入），再导出成员留第二遍权威判定。
        struct ImpClass { int kind = 0; std::string scope; std::string identity; };  // 0 未知 1 模块 2 变量成员
        const auto classifyImport = [&](ResolvedFile& file, const VarStmt& stmt) -> ImpClass {
            const auto parseVarExists = [&](const std::string& scope, const std::string& member) {
                return scopeVarMemberExists(scope, member);
            };
            const auto parseFuncExists = [&](const std::string& scope, const std::string& member) {
                return scopeFuncMember(scope, member, true).first >= 0;
            };
            // 再导出穿透探针：沿 reexportsByDest_（dest==当前作用域）跟到源头作用域查导出记号；
            // 成员经再导出层到达时 parse 级探针看不见源头，分类须与 Resolve 的 deferred 定性同口径。
            const auto viaReexportExists = [&](const std::string& scope, const std::string& member, bool wantFunc) {
                // 正结果备忘与 Resolve.viaReexports 共用（reexportMemberMemo_）：命中即达；
                // 找到源头时把回溯链（cur 沿 parent 到 scope）每个作用域都记下，整链只走一次。
                std::pair<int, int> memoOut;
                if (reexportMemberMemoHit(scope, member, wantFunc, memoOut)) return true;
                // 已定性为相反类别的作用域整链剪枝（finishImport 记账，见 System.h）
                const auto oppClass = [&](const std::string& sc) {
                    const auto dcit = deferredMemberClass_.find(sc + '\0' + member);
                    return dcit != deferredMemberClass_.end() && dcit->second != (wantFunc ? 'f' : 'v');
                };
                if (oppClass(scope)) return false;
                std::vector<std::string> work{scope};
                std::unordered_set<std::string> seen{scope};
                std::unordered_map<std::string, std::string> parent;  // target -> 发现它的作用域
                const auto putChain = [&](const std::string& from, const std::pair<int, int>& val) {
                    for (std::string p = from;;) {
                        reexportMemberMemoPut(p, member, wantFunc, val);
                        const auto pit = parent.find(p);
                        if (pit == parent.end()) break;
                        p = pit->second;
                    }
                };
                while (!work.empty()) {
                    const std::string cur = work.back(); work.pop_back();
                    if (reexportMemberMemoHit(cur, member, wantFunc, memoOut)) { putChain(cur, memoOut); return true; }
                    if (oppClass(cur)) continue;  // 相反类别已定性：此支链无所求
                    const auto dit = reexportsByDest_.find(cur);
                    if (dit == reexportsByDest_.end()) continue;
                    for (const auto& [rfid, ridx] : dit->second) {
                        const ReexportRec& rec = resolvedFiles.at(filePaths_[(size_t)rfid]).reexports[(size_t)ridx];
                        if (!rec.member.empty() && rec.member != member) continue;
                        const std::string target = reexportTargetScope(rec, named_);
                        if (target.empty()) continue;
                        if (wantFunc) {
                            const auto foundPair = scopeFuncMember(target, member, true);
                            if (foundPair.first >= 0) { putChain(cur, foundPair); return true; }
                        } else if (scopeVarMemberExists(target, member)) {
                            putChain(cur, {-1, -1});
                            return true;
                        }
                        if (seen.insert(target).second) { work.push_back(target); parent[target] = cur; }
                    }
                }
                return false;
            };
            if (stmt.lhsParts.empty()) {  // 引号路径整文件模块：身份取 Resolve 已落的绑定
                const Binding* b = nullptr;
                if (stmt.enclosingFunc >= 0) {
                    const auto it = file.funcBindings.find({stmt.enclosingFunc, stmt.name});
                    if (it != file.funcBindings.end()) b = &it->second;
                } else {
                    b = file.bindings.find({stmt.segment, stmt.name});
                }
                if (b && !b->isFunction)
                    return ImpClass{1, {}, b->named ? named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                return ImpClass{1, {}, stmt.name};
            }
            if (named_.lookup(stmt.lhsParts) >= 0)
                return ImpClass{1, {}, joinParts(stmt.lhsParts, stmt.lhsParts.size())};
            if (stmt.lhsParts.size() >= 2) {
                const std::string& member = stmt.lhsParts.back();
                // 候选源作用域依次试探：已导入别名根 / 命名前缀 / 同名文件顶层（文件模块与命名模块可能同名并存，
                // 以解析级导出记号为准：有导出变量记号 -> 成员，有导出函数记号且无变量 -> 函数导入）
                std::vector<std::string> candidates;
                const Binding* root = file.bindings.find({stmt.segment, stmt.lhsParts[0]});
                if (root && !root->isFunction) {
                    if (root->named) {
                        std::vector<std::string> gp = splitDotted(named_.fullName(root->nodeIndex));
                        gp.insert(gp.end(), stmt.lhsParts.begin() + 1, stmt.lhsParts.end() - 1);
                        if (named_.lookup(gp) >= 0) {
                            // 前缀是命名作用域：仅当展开全路径（含末段）也是命名节点时才是整模块导入；
                            // 末段为该作用域的变量/函数成员时落入候选判定（整模块 import 在前会误判占位）
                            std::vector<std::string> full = gp;
                            full.push_back(stmt.lhsParts.back());
                            if (named_.lookup(full) >= 0) return ImpClass{1, {}, joinParts(gp, gp.size())};
                        }
                        candidates.push_back(joinParts(gp, gp.size()));
                    } else if (stmt.lhsParts.size() == 2) {
                        candidates.push_back("@f" + std::to_string(root->fileId));
                    }
                }
                std::vector<std::string> prefix(stmt.lhsParts.begin(), stmt.lhsParts.end() - 1);
                if (named_.lookup(prefix) >= 0) candidates.push_back(joinParts(prefix, prefix.size()));
                else if (named_.lookup({stmt.lhsParts[0]}) >= 0)
                    candidates.push_back(joinParts(prefix, prefix.size()));  // ↑别名虚作用域前缀：面在展开表里，第二遍认领
                if (stmt.lhsParts.size() == 2) {
                    const auto stemIt = loadedByStem.find(stmt.lhsParts[0]);
                    if (stemIt != loadedByStem.end())
                        candidates.push_back("@f" + std::to_string(resolvedFiles.at(stemIt->second).parsed.fileId));
                }
                for (const std::string& cand : candidates) {
                    // Resolve 已定性者直接采信（finishImport 记账）：跳过该候选的两类整链探针
                    const auto dcit = deferredMemberClass_.find(cand + '\0' + member);
                    if (dcit != deferredMemberClass_.end())
                        return dcit->second == 'v' ? ImpClass{2, cand, {}} : ImpClass{};
                    if (parseVarExists(cand, member) || viaReexportExists(cand, member, false)) return ImpClass{2, cand, {}};
                    if (parseFuncExists(cand, member) || viaReexportExists(cand, member, true)) return ImpClass{};
                }
                if (!candidates.empty()) return ImpClass{2, candidates.front(), {}};  // 再导出成员/确无导出：第二遍判定
                return ImpClass{};
            }
            // 单段模块值：绑定表（本条 import 的整文件/命名绑定）或同名文件
            {
                const std::string eff = stmt.nameImplicit ? stmt.lhsParts[0] : stmt.name;
                const Binding* b = nullptr;
                if (stmt.enclosingFunc >= 0) {
                    const auto it = file.funcBindings.find({stmt.enclosingFunc, eff});
                    if (it != file.funcBindings.end()) b = &it->second;
                } else {
                    b = file.bindings.find({stmt.segment, eff});
                }
                if (b && !b->isFunction)
                    return ImpClass{1, {}, b->named ? named_.fullName(b->nodeIndex) : "@f" + std::to_string(b->fileId)};
                const auto stemIt = loadedByStem.find(stmt.lhsParts[0]);
                if (stemIt != loadedByStem.end())
                    return ImpClass{1, {}, "@f" + std::to_string(resolvedFiles.at(stemIt->second).parsed.fileId)};
                return ImpClass{};
            }
        };


        struct DeferredDotted { int exprIdx; int fid; int encFunc; std::vector<std::string> parts; };
        std::vector<DeferredDotted> deferredDotted;   // 点分路径表达式第二遍落格（出口表齐全后）
        // enclosing 函数局部捕获查找（实现在 bucketsOf 之后赋值；签名：fid,内层函数,名,定义点位置 → kind/槽/属主）
        std::function<bool(int, int, const std::string&, const Location&, VarBinding&, int&, int&)> findEnclosingLocal;
        const auto bindEnclosingHit = [&](const std::string& name, Expr& e, BindCtx& ctx, VarBinding k, int slot, int owner) {
            e.bindKind = k;
            e.bindParam = slot;
            e.bindOwnerFunc = owner;
            if (k == VarBinding::PrivateGlobal) {
                e.bindFile = ctx.fid;
                e.bindCellName = name;
            }
            e.bindScope = "F";
            if (ctx.state) (*ctx.state)[name] = {k, -1, {}, -1, slot, false, owner};
        };
        const auto resolveReadSingle = [&](const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (!ctx.topLevel && ctx.funcIdx >= 0 && findEnclosingLocal) {
                VarBinding ek; int es = -1, eo = -1;
                const ParsedFile& pfX = resolvedFiles.at(filePaths_[(size_t)ctx.fid]).parsed;
                if (ctx.funcIdx < (int)pfX.functions.size() &&
                    findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                    bindEnclosingHit(name, e, ctx, ek, es, eo);
                    return;
                }
            }
            // 顶层读未见名：本块/真全局无变量格、但同作用域有同名函数 → 只作函数绑定（检查期报「函数不能作值」），不建块变量
            if (ctx.topLevel && ctx.varExistsHere && !ctx.varExistsHere(name)) {
                const std::string scope = scopeKeyOf(ctx.fid, ctx.seg);
                if (scopeFuncMember(scope, name, false).first >= 0) {
                    e.bindFuncOnly = true;
                    return;
                }
            }
            CellRef ref;
            int rec = -1;
            bool mod = false;
            if (ctx.outer && ctx.outer(name, e.location, ref, rec, mod)) {
                e.bindKind = ref.kind;
                e.bindScope = ref.scope;
                e.bindFile = ref.fileId;
                e.bindBlock = ref.block;
                e.bindCellName = ref.cellName;
                e.bindRec = rec;
                e.bindModule = mod;
                if (!ctx.topLevel && ctx.state && ctx.snap)
                    (*ctx.state)[name] = {ref.kind, rec, ref, -1, -1, mod};   // 先读后写：外层名记入状态
                return;
            }
            if (ctx.topLevel) return;   // 顶层 outer 必成（topLookup 建块变量）
            // 函数内读未见名：只有同名函数时标 funcOnly（检查期报「函数不能作值」），否则隐式局部
            if (ctx.snap && scopeFuncMember(ctx.snap->scope, name, false).first >= 0) {
                e.bindFuncOnly = true;
                return;
            }
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {VarBinding::Local, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = VarBinding::Local;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        };
        const auto resolveWriteSingle = [&](const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (ctx.topLevel) {
                CellRef ref;
                int rec = -1;
                bool mod = false;
                if (ctx.outer && ctx.outer(name, e.location, ref, rec, mod)) {
                    e.bindKind = ref.kind;
                    e.bindScope = ref.scope;
                    e.bindFile = ref.fileId;
                    e.bindBlock = ref.block;
                    e.bindCellName = ref.cellName;
                    e.bindRec = rec;
                    e.bindModule = mod;
                }
                return;
            }
            // 函数内先写未读：enclosing 函数的同名局部/参数按捕获绑外层槽（04 篇 4.3）；
            // 其余（外层块格可见也不绑）按 mode 新建本层局部（第 17 篇判据同 Assign 形态）
            if (ctx.funcIdx >= 0 && findEnclosingLocal) {
                VarBinding ek; int es = -1, eo = -1;
                const ParsedFile& pfX = resolvedFiles.at(filePaths_[(size_t)ctx.fid]).parsed;
                if (ctx.funcIdx < (int)pfX.functions.size() &&
                    findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                    bindEnclosingHit(name, e, ctx, ek, es, eo);
                    return;
                }
            }
            const VarBinding kind = ctx.mode == 1 ? VarBinding::LoopLocal
                                    : ctx.mode == 2 ? VarBinding::InitLocal : VarBinding::Local;
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {kind, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = kind;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        };
        // 箭头左目标（s↑/s↓ 的左名）按写解析：已有状态（先读/extern/先声明/形参）照状态（外层名记入状态
        // 后写回随状态走）；外层块变量仅 global 标记或 ↑ 导出（定义点快照内）时直绑外层；其余在函数内
        // 新建隐式局部（如 s=0 在外层、inc 里只有 s↑ 时 inc 的 s 是本次调用的局部，04 篇 4.1）。
        const auto resolveArrowLeft = [&](const std::string& name, Expr& e, BindCtx& ctx) {
            if (ctx.state) {
                const auto it = ctx.state->find(name);
                if (it != ctx.state->end() && it->second.kind != VarBinding::Unresolved) {
                    fillFromState(e, it->second, name, ctx);
                    return;
                }
            }
            if (ctx.snap) {
                const VisRef vis = visibleBinding(*ctx.snap, name, true);
                if (vis.ref.kind != VarBinding::Unresolved) {
                    e.bindKind = vis.ref.kind;
                    e.bindScope = vis.ref.scope;
                    e.bindFile = vis.ref.fileId;
                    e.bindBlock = vis.ref.block;
                    e.bindCellName = vis.ref.cellName;
                    e.bindRec = vis.rec;
                    if (ctx.state) (*ctx.state)[name] = {vis.ref.kind, vis.rec, vis.ref, -1, -1, false};
                    return;
                }
                // enclosing 函数同名局部/参数捕获（箭头穿透直达外层槽，04 篇 4.3）
                if (ctx.funcIdx >= 0 && findEnclosingLocal) {
                    VarBinding ek; int es = -1, eo = -1;
                    const ParsedFile& pfX = resolvedFiles.at(filePaths_[(size_t)ctx.fid]).parsed;
                    if (ctx.funcIdx < (int)pfX.functions.size() &&
                        findEnclosingLocal(ctx.fid, ctx.funcIdx, name, pfX.functions[(size_t)ctx.funcIdx].location, ek, es, eo)) {
                        bindEnclosingHit(name, e, ctx, ek, es, eo);
                        return;
                    }
                }
                // 纯 import M 不建 VarStmt、快照里看不见：回退 Resolve 绑定表（如读路径 outer 的模块回退）
                const Binding* bnd = resolvedFiles.at(filePaths_[(size_t)ctx.fid]).bindings.find({ctx.seg, name});
                if (bnd != nullptr && !bnd->isFunction) {
                    const CellRef ref{VarBinding::BlockGlobal, ctx.fid, ctx.blockId, scopeKeyOf(ctx.fid, ctx.seg), name};
                    e.bindKind = ref.kind;
                    e.bindScope = ref.scope;
                    e.bindFile = ref.fileId;
                    e.bindBlock = ref.block;
                    e.bindCellName = ref.cellName;
                    e.bindModule = true;
                    if (ctx.state) (*ctx.state)[name] = {ref.kind, -1, ref, -1, -1, true};
                    return;
                }
                if (scopeFuncMember(ctx.snap->scope, name, false).first >= 0) {
                    e.bindFuncOnly = true;
                    return;
                }
            }
            const int slot = ctx.nextSlot ? (*ctx.nextSlot)++ : -1;
            if (ctx.state) (*ctx.state)[name] = {VarBinding::Local, -1, {}, -1, slot, false, ctx.funcIdx};
            e.bindKind = VarBinding::Local;
            e.bindParam = slot;
            e.bindOwnerFunc = ctx.funcIdx;
            e.bindScope = "F";
        };
        std::function<void(ParsedFile&, int, BindCtx&)> bindExpr;
        std::function<void(ParsedFile&, int, BindCtx&)> bindTarget;
        bindExpr = [&](ParsedFile& pf, int idx, BindCtx& ctx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    break;
                case ExprKind::Name:
                    if (e.parts.size() != 1)
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, e.parts});
                    else
                        resolveReadSingle(e.parts[0], e, ctx);
                    break;
                case ExprKind::DotIndex: {
                    bindExpr(pf, e.a, ctx);
                    int root = e.a;
                    while (root >= 0 && root < (int)pf.exprs.size() && pf.exprs[(size_t)root].kind == ExprKind::DotIndex)
                        root = pf.exprs[(size_t)root].a;
                    if (root >= 0 && root < (int)pf.exprs.size() && pf.exprs[(size_t)root].bindModule) {
                        std::vector<std::string> parts;
                        if (flattenDotted(pf, idx, parts))
                            deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, std::move(parts)});
                    }
                    break;
                }
                case ExprKind::Index:
                    bindExpr(pf, e.a, ctx);
                    bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Unary:
                    bindExpr(pf, e.a, ctx);
                    break;
                case ExprKind::Binary:
                    bindExpr(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Compare:
                case ExprKind::ArrowChain:
                case ExprKind::Tuple:
                    for (const int ai : e.args) bindExpr(pf, ai, ctx);
                    break;
                case ExprKind::ArrowSeg: {
                    bool leftDone = false;
                    if (!ctx.topLevel && e.a >= 0 && e.a < (int)pf.exprs.size()) {
                        Expr& le = pf.exprs[(size_t)e.a];
                        if (le.kind == ExprKind::Name && le.parts.size() == 1) {
                            resolveArrowLeft(le.parts[0], le, ctx);
                            leftDone = true;
                        }
                    }
                    if (!leftDone && e.a >= 0) bindExpr(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
                }
                case ExprKind::Call:
                    for (const int ai : e.args) bindExpr(pf, ai, ctx);
                    break;
                case ExprKind::Assign:
                    bindTarget(pf, e.a, ctx);
                    if (e.b >= 0) bindExpr(pf, e.b, ctx);
                    break;
            }
        };
        bindTarget = [&](ParsedFile& pf, int idx, BindCtx& ctx) {
            if (idx < 0 || idx >= (int)pf.exprs.size()) return;
            Expr& e = pf.exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Name:
                    if (e.parts.size() != 1)
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, e.parts});
                    else
                        resolveWriteSingle(e.parts[0], e, ctx);
                    break;
                case ExprKind::DotIndex: {
                    std::vector<std::string> parts;
                    if (flattenDotted(pf, idx, parts))
                        deferredDotted.push_back({idx, ctx.fid, ctx.funcIdx, std::move(parts)});
                    else
                        bindExpr(pf, idx, ctx);
                    break;
                }
                case ExprKind::Index:
                    bindExpr(pf, e.a, ctx);
                    bindExpr(pf, e.b, ctx);
                    break;
                case ExprKind::Tuple:
                    for (const int ai : e.args) bindTarget(pf, ai, ctx);
                    break;
                default:
                    bindExpr(pf, idx, ctx);
                    break;
            }
        };
        // if/while 初始化影子清单：init 里新建的 InitLocal 若外层同名已绑，记拷贝入来源（第 6 篇）

        // 函数体递归解析（须在含快照的上下文中调用；定义点快照已由块顶层处理时存入 snaps）
        std::unordered_map<long long, FuncSnap> snaps;
        // 按文件预分桶（变量语句按所在函数、嵌套函数按外层）：逐函数全量扫变量表在万级函数程序上是平方项
        struct FuncBuckets { std::vector<std::vector<int>> varsByFunc; std::vector<std::vector<int>> childrenByParent; };
        std::unordered_map<int, FuncBuckets> bucketsByFile;
        const auto bucketsOf = [&](int fid) -> const FuncBuckets& {
            const auto it = bucketsByFile.find(fid);
            if (it != bucketsByFile.end()) return it->second;
            const ParsedFile& pf0 = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            FuncBuckets buckets;
            buckets.varsByFunc.resize(pf0.functions.size());
            buckets.childrenByParent.resize(pf0.functions.size());
            for (int vi = 0; vi < (int)pf0.variables.size(); ++vi) {
                const int enc = pf0.variables[(size_t)vi].enclosingFunc;
                if (enc >= 0 && enc < (int)pf0.functions.size()) buckets.varsByFunc[(size_t)enc].push_back(vi);
            }
            for (int fi = 0; fi < (int)pf0.functions.size(); ++fi) {
                const int parent = pf0.functions[(size_t)fi].parentFunc;
                if (parent >= 0 && parent < (int)pf0.functions.size()) buckets.childrenByParent[(size_t)parent].push_back(fi);
            }
            return bucketsByFile.emplace(fid, std::move(buckets)).first->second;
        };
        // enclosing 链上同名声明查找：沿 parentFunc 链逐层——先本层位置序在定义点前的最晚声明（VarStmt），
        // 再参数；命中层即属主。写外层复用的 VarStmt 条目（ownerFunc 指向别层）不作本层声明。
        findEnclosingLocal = [&](int fid, int fromFunc, const std::string& name, const Location& defLoc,
                                 VarBinding& kindOut, int& slotOut, int& ownerOut) -> bool {
            const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            if (fromFunc < 0 || fromFunc >= (int)pf.functions.size()) return false;
            const FuncBuckets& bk = bucketsOf(fid);
            const auto locLess = [](const Location& a, const Location& b) {
                return a.line != b.line ? a.line < b.line : a.col < b.col;
            };
            int f = pf.functions[(size_t)fromFunc].parentFunc;
            while (f >= 0 && f < (int)pf.functions.size()) {
                const VarStmt* best = nullptr;
                const VarStmt* bestPriv = nullptr;
                for (const int vi : bk.varsByFunc[(size_t)f]) {
                    const VarStmt& vs = pf.variables[(size_t)vi];
                    if (vs.name != name) continue;
                    if (!locLess(vs.location, defLoc)) continue;
                    if (vs.binding == VarBinding::PrivateGlobal) {
                        if (!bestPriv || locLess(bestPriv->location, vs.location)) bestPriv = &vs;
                        continue;
                    }
                    const VarBinding bk2 = vs.binding;
                    if (vs.slot < 0 ||
                        !(bk2 == VarBinding::Local || bk2 == VarBinding::LoopLocal ||
                          bk2 == VarBinding::InitLocal || bk2 == VarBinding::Param)) continue;
                    if (vs.ownerFunc >= 0 && vs.ownerFunc != f) continue;
                    if (!best || locLess(best->location, vs.location)) best = &vs;
                }
                if (best) { kindOut = best->binding; slotOut = best->slot; ownerOut = f; return true; }
                if (bestPriv) { kindOut = VarBinding::PrivateGlobal; slotOut = -1; ownerOut = f; return true; }
                const FunctionDecl& fn = pf.functions[(size_t)f];
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    if (fn.params[(size_t)pi].name == name) {
                        kindOut = VarBinding::Param; slotOut = pi; ownerOut = f; return true;
                    }
                f = fn.parentFunc;
            }
            return false;
        };

        const std::function<void(int, int, const FuncSnap&)> resolveFuncBody =
            [&](int fid, int fi, const FuncSnap& snap) {
                ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                NameStateMap state;
                int nextSlot = (int)fn.params.size();
                for (int pi = 0; pi < (int)fn.params.size(); ++pi)
                    state[fn.params[(size_t)pi].name] = {VarBinding::Param, -1, {}, -1, pi, false};
                const std::function<bool(const std::string&, const Location&, CellRef&, int&, bool&)> outer =
                    [&](const std::string& name, const Location&, CellRef& refOut, int& recOut, bool& modOut) {
                        const VisRef vis = visibleBinding(snap, name, false);
                        // 纯 import M 不建 VarStmt、快照里看不见：回退 Resolve 绑定表（非函数绑定即整模块名）
                        const Binding* bnd = resolvedFiles.at(filePaths_[(size_t)fid]).bindings.find({fn.segment, name});
                        const bool isMod = bnd != nullptr && !bnd->isFunction;
                        if (vis.ref.kind == VarBinding::Unresolved) {
                            if (!isMod) return false;
                            refOut = {VarBinding::BlockGlobal, fid, fn.blockId, scopeKeyOf(fid, fn.segment), name};
                            recOut = -1;
                            modOut = true;
                            return true;
                        }
                        refOut = vis.ref;
                        recOut = vis.rec;
                        modOut = isMod;
                        return true;
                    };
                const auto setOuterCells = [&](VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                               std::string& cellNameOut, int& recOut, const CellRef& ref, int rec) {
                    bindOut = ref.kind;
                    scopeOut = ref.scope;
                    fileOut = ref.fileId;
                    blockOut = ref.block;
                    cellNameOut = ref.cellName;
                    recOut = rec;
                };
                const auto makeCtx = [&](NameStateMap& st, int mode, const std::string& seg) {
                    BindCtx c;
                    c.fid = fid;
                    c.funcIdx = fi;
                    c.snap = &snap;
                    c.state = &st;
                    c.nextSlot = &nextSlot;
                    c.mode = mode;
                    c.seg = seg;
                    c.outer = outer;
                    return c;
                };
                // 单条函数内变量记录绑定（右值先读、左值后绑；mode：0 普通 / 1 循环体 / 2 语句内）
                const std::function<void(VarStmt&, int, NameStateMap&, int)> bindOneVar =
                    [&](VarStmt& stmt, int stmtIdx, NameStateMap& st, int mode) {
                        // 右值先读：先读到值后，后面的写是赋值（第 17 篇判据）
                        if (stmt.valueKind == VarValueKind::Ref) {
                            if (stmt.valueParts.size() == 1) {
                                const std::string& rname = stmt.valueParts[0];
                                const auto sit = st.find(rname);
                                if (sit != st.end()) {
                                    if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                        setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                      stmt.valueCellName, stmt.valueImportRec, sit->second.ref, sit->second.rec);
                                    else {
                                        stmt.valueBinding = sit->second.kind;
                                        stmt.valueSlot = sit->second.slot;
                                        stmt.valueOwnerFunc = sit->second.ownerFunc >= 0 ? sit->second.ownerFunc : fi;
                                    }
                                } else if ([&]{ int es = -1, eo = -1; VarBinding ek2;
                                        if (fi >= 0 && fi < (int)pf.functions.size() && findEnclosingLocal &&
                                            findEnclosingLocal(fid, fi, rname, pf.functions[(size_t)fi].location, ek2, es, eo)) {
                                            st[rname] = {ek2, -1, {}, -1, es, false, eo};
                                            stmt.valueBinding = ek2; stmt.valueSlot = es; stmt.valueOwnerFunc = eo;
                                            if (ek2 == VarBinding::PrivateGlobal) {
                                                stmt.valueCellName = rname; stmt.valueCellFile = fid;
                                            }
                                            return true;
                                        }
                                        return false; }()) {
                                    // 捕获命中已回填（右值来源属主见 valueOwnerFunc）
                                } else if (const VisRef vis = visibleBinding(snap, rname, false); vis.ref.kind != VarBinding::Unresolved) {
                                    st[rname] = {vis.ref.kind, vis.rec, vis.ref};
                                    setOuterCells(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                  stmt.valueCellName, stmt.valueImportRec, vis.ref, vis.rec);
                                } else if (scopeFuncMember(snap.scope, rname, false).first >= 0) {
                                    throw Error(stmt.location, "函数 '" + rname + "' 不能作值");
                                } else {
                                    const int sl = nextSlot++;
                                    st[rname] = {VarBinding::Local, -1, {}, -1, sl, false, fi};
                                    stmt.valueBinding = VarBinding::Local;
                                    stmt.valueSlot = sl;
                                    stmt.valueOwnerFunc = fi;
                                }
                            } else {
                                deferred.emplace_back(&stmt, fid);
                            }
                        } else if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
                            BindCtx c = makeCtx(st, mode, stmt.segment);
                            bindExpr(pf, stmt.exprIndex, c);
                        }
                        if (stmt.form == VarForm::ImportBind) {
                            // 函数内 import：从该句起在本函数顺序绑定（先整模块加载已由 Resolve 完成）
                            ResolvedFile& ownFile = resolvedFiles.at(filePaths_[(size_t)fid]);
                            const ImpClass cls = classifyImport(ownFile, stmt);
                            const std::string effName = stmt.nameImplicit
                                ? (cls.kind == 2 ? stmt.lhsParts.back()
                                                 : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                                : stmt.name;
                            stmt.name = effName;
                            if (cls.kind == 2) {
                                ImportBindRec rec;
                                rec.kind = VarBinding::BlockGlobal;
                                rec.scope = cls.scope;
                                rec.member = stmt.lhsParts.back();
                                rec.bindName = effName;
                                rec.seq = 0;
                                rec.fid = fid;
                                rec.blockId = stmt.blockId;
                                rec.loc = stmt.location;
                                rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                                const int ridx = (int)importBinds.size();
                                importBinds.push_back(rec);
                                stmt.binding = VarBinding::BlockGlobal;
                                stmt.cellScope = cls.scope;
                                stmt.cellFile = -1;
                                stmt.cellBlock = -1;
                                stmt.cellName = rec.member;
                                stmt.importRec = ridx;
                                st[effName] = {VarBinding::BlockGlobal, ridx, rec.ref};
                            } else if (cls.kind == 1) {
                                // 模块值占位：点分读写走 funcBindings 定源作用域，本格只承裸名赋值占位
                                stmt.binding = VarBinding::Local;
                                stmt.cellName = effName;
                                stmt.slot = nextSlot++;
                                st[effName] = {VarBinding::Local, -1, {}, stmtIdx, stmt.slot, true};
                            } else {
                                stmt.binding = VarBinding::Unresolved;  // 单个函数导入：裸名变量不绑
                            }
                            return;
                        }
                        // address(getaddress(目标))：LHS 直绑目标格/字面量格（第 8 篇）
                        if (stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size() &&
                            stmt.lhsParts.size() == 1) {
                            const Expr& te = pf.exprs[(size_t)stmt.addrTargetExpr];
                            bool addrHandled = false;
                            int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
                            if (!stmt.addrEscaped && !stmt.addrDeadInit && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                                litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
                            }
                            else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                        (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                                        te.args[0] < (int)pf.exprs.size()) {
                                // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                                const Expr& ae = pf.exprs[(size_t)te.args[0]];
                                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                    litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                                }
                            }
                            if (litText != nullptr) {
                                stmt.binding = VarBinding::LiteralGlobal;
                                stmt.cellScope = "LIT";
                                stmt.cellFile = fid;
                                stmt.cellBlock = -1;
                                stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                                st[stmt.name] = {VarBinding::LiteralGlobal, -1,
                                                  CellRef{VarBinding::LiteralGlobal, fid, -1, "LIT", stmt.cellName},
                                                  -1, -1, false, -1};
                                addrHandled = true;
                            } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                                       te.bindKind != VarBinding::Unresolved) {
                                const auto rit = st.find(te.parts[0]);
                                const bool ritOk = rit != st.end() && rit->second.kind != VarBinding::Unresolved;
                                if (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal) {
                                    CellRef tref{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName};
                                    setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                  stmt.cellName, stmt.importRec, tref, te.bindRec);
                                    st[stmt.name] = ritOk ? rit->second
                                        : NameState{te.bindKind, te.bindRec, tref, -1, -1, false, -1};
                                    addrHandled = true;
                                } else if (te.bindKind == VarBinding::LiteralGlobal) {
                                    stmt.binding = VarBinding::LiteralGlobal;
                                    stmt.cellScope = te.bindScope;
                                    stmt.cellFile = te.bindFile;
                                    stmt.cellBlock = -1;
                                    stmt.cellName = te.bindCellName;
                                    st[stmt.name] = ritOk ? rit->second
                                        : NameState{VarBinding::LiteralGlobal, -1,
                                                    CellRef{VarBinding::LiteralGlobal, te.bindFile, -1, te.bindScope, te.bindCellName},
                                                    -1, -1, false, -1};
                                    addrHandled = true;
                                } else if (te.bindKind == VarBinding::PrivateGlobal) {
                                    stmt.binding = VarBinding::PrivateGlobal;
                                    stmt.cellName = te.bindCellName.empty() ? te.parts[0] : te.bindCellName;
                                    stmt.cellFile = fid;
                                    st[stmt.name] = ritOk ? rit->second
                                        : NameState{VarBinding::PrivateGlobal, -1, {}, -1, -1, false, -1};
                                    addrHandled = true;
                                } else {
                                    stmt.binding = te.bindKind;
                                    stmt.slot = te.bindParam;
                                    stmt.ownerFunc = te.bindOwnerFunc >= 0 ? te.bindOwnerFunc : fi;
                                    st[stmt.name] = ritOk ? rit->second
                                        : NameState{te.bindKind, -1, {}, stmtIdx, te.bindParam, false, stmt.ownerFunc};
                                    addrHandled = true;
                                }
                            }
                            if (addrHandled) { stmt.addrAliased = true; return; }
                        }
                        if (stmt.lhsParts.size() > 1) {
                            if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                                deferred.emplace_back(&stmt, fid);
                            return;
                        }
                        const std::string& name = stmt.name;
                        const auto sit = st.find(name);
                        switch (stmt.form) {
                            case VarForm::DeclSemi:
                            case VarForm::ColonEq:  // 函数内 := 按局部声明初始化（:= 的 shared 只在段落顶层成真全局）
                                if (sit != st.end() && sit->second.kind == VarBinding::PrivateGlobal) {
                                    stmt.binding = VarBinding::PrivateGlobal;
                                } else {
                                    stmt.binding = localKindOf(mode);
                                    stmt.slot = nextSlot++;
                                    stmt.ownerFunc = fi;
                                    st[name] = {stmt.binding, -1, {}, stmtIdx, stmt.slot, false, fi};
                                }
                                break;
                            case VarForm::Assign:
                                if (stmt.weak && stmt.valueKind == VarValueKind::Ref && !stmt.valueParts.empty() &&
                                    stmt.valueBinding != VarBinding::Unresolved) {
                                    // weak 弱引用：绑定层直接别名到目标格（同槽/同全局格），读写穿透、删源后读 none。
                                    const std::string& rname = stmt.valueParts[0];
                                    const auto rit = st.find(rname);
                                    if (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal) {
                                        CellRef tref{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock,
                                                     stmt.valueScope, stmt.valueCellName};
                                        setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                      stmt.cellName, stmt.importRec, tref, stmt.valueImportRec);
                                        st[name] = (rit != st.end() && rit->second.kind != VarBinding::Unresolved)
                                            ? rit->second
                                            : NameState{stmt.valueBinding, stmt.valueImportRec, tref, -1, -1, false, -1};
                                    } else {
                                        stmt.binding = stmt.valueBinding;
                                        stmt.slot = stmt.valueSlot;
                                        stmt.ownerFunc = stmt.valueOwnerFunc >= 0 ? stmt.valueOwnerFunc : fi;
                                        if (stmt.binding == VarBinding::PrivateGlobal) {
                                            stmt.cellName = !stmt.valueCellName.empty() ? stmt.valueCellName : rname;
                                            stmt.cellFile = fid;
                                        }
                                        st[name] = (rit != st.end() && rit->second.kind != VarBinding::Unresolved)
                                            ? rit->second
                                            : NameState{stmt.binding, -1, {}, stmtIdx, stmt.slot, false, stmt.ownerFunc};
                                    }
                                    break;
                                }
                                if (sit != st.end()) {
                                    if (sit->second.kind == VarBinding::BlockGlobal || sit->second.kind == VarBinding::TrueGlobal)
                                        setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                      stmt.cellName, stmt.importRec, sit->second.ref, sit->second.rec);
                                    else {
                                        stmt.binding = sit->second.kind;
                                        stmt.slot = sit->second.slot;
                                        stmt.ownerFunc = sit->second.ownerFunc >= 0 ? sit->second.ownerFunc : fi;
                                        if (stmt.binding == VarBinding::LiteralGlobal) {
                                            // 池绑定格身份须带过来（cellOf 靠 cellName 拼池符号；缺了会生成空指针）
                                            stmt.cellScope = sit->second.ref.scope;
                                            stmt.cellFile = sit->second.ref.fileId;
                                            stmt.cellBlock = sit->second.ref.block;
                                            stmt.cellName = sit->second.ref.cellName;
                                        }
                                    }
                                } else {
                                    VarBinding ek; int es = -1, eo = -1;
                                    bool capHit = fi >= 0 && fi < (int)pf.functions.size() && findEnclosingLocal &&
                                        findEnclosingLocal(fid, fi, name, pf.functions[(size_t)fi].location, ek, es, eo);
                                    if (capHit) {  // enclosing 函数同名局部/参数：捕获直绑外层槽（04 篇 4.3）
                                        stmt.binding = ek;
                                        stmt.slot = es;
                                        stmt.ownerFunc = eo;
                                        st[name] = {ek, -1, {}, -1, es, false, eo};
                                        if (ek == VarBinding::PrivateGlobal) {
                                            stmt.cellName = name; stmt.cellFile = fid;
                                        }
                                    } else {  // 先写未读 = 初始化，用本次调用局部变量（外层块格可见也不绑）
                                        stmt.binding = localKindOf(mode);
                                        stmt.slot = nextSlot++;
                                        stmt.ownerFunc = fi;
                                        st[name] = {stmt.binding, -1, {}, stmtIdx, stmt.slot, false, fi};
                                    }
                                }
                                break;
                            case VarForm::GlobalSemi:
                            case VarForm::GlobalAssign:  // 函数内 global 仍为专有变量（shared 已由 Parser 拒绝）
                                stmt.binding = VarBinding::PrivateGlobal;
                                st[name] = {VarBinding::PrivateGlobal, -1, {}};
                                break;
                            case VarForm::ExternDecl:
                            case VarForm::ExternAssign: {
                                const VisRef vis = visibleBinding(snap, name, false);
                                if (vis.ref.kind == VarBinding::Unresolved)
                                    throw Error(stmt.location, "extern 的对象不存在：'" + name + "'（外层没有可访问的同名变量）");
                                // extern 目标必须带 global（第 3 篇）：真全局/专有全局恒带 global 语义；块变量须 globalSeq>=0 或 ↑ 导出。
                                // 普通读回退不受此限（visibleBinding 的读口径不变），只有 extern 声明这一形态在此拦截。
                                {
                                    bool globalTarget = vis.ref.kind == VarBinding::TrueGlobal ||
                                                        vis.ref.kind == VarBinding::PrivateGlobal;
                                    if (vis.ref.kind == VarBinding::BlockGlobal) {
                                        const auto bit = blockCells.find(blockKey(vis.ref.fileId, vis.ref.block, vis.ref.cellName));
                                        globalTarget = bit != blockCells.end() &&
                                                       (bit->second.globalSeq >= 0 || bit->second.exported);
                                    }
                                    if (!globalTarget)
                                        throw Error(stmt.location, "extern 的对象没有写 global：'" + name + "'（外层变量须带 global 才能 extern，第 3 篇）");
                                }
                                st[name] = {vis.ref.kind, vis.rec, vis.ref};
                                setOuterCells(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                              stmt.cellName, stmt.importRec, vis.ref, vis.rec);
                                break;
                            }
                            case VarForm::ImportBind:
                                break;  // 已在上方处理
                        }
                    };
                // 语句行走（函数体语句树；分支/循环体用状态副本，声明种类随 mode）
                std::function<void(int, NameStateMap&, int)> walkOne;
                const std::function<void(int, int, NameStateMap&, int)> walkList =
                    [&](int b, int e2, NameStateMap& st, int mode) {
                        // 直接子节点迭代：区间内的嵌套语句由其父语句行走负责，扁平逐个访问会随深度指数重复
                        for (int i = b; i < e2;) {
                            walkOne(i, st, mode);
                            const int nx = stmtSpanEnd(pf.stmts, i);
                            i = nx > i ? nx : i + 1;
                        }
                    };
                walkOne = [&](int sidx, NameStateMap& st, int mode) {
                    if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
                    Stmt& s = pf.stmts[(size_t)sidx];
                    const auto bindE2 = [&](int ei, NameStateMap& m, int md) {
                        if (ei < 0) return;
                        BindCtx c = makeCtx(m, md, s.segment);
                        bindExpr(pf, ei, c);
                    };
                    switch (s.kind) {
                        case StmtKind::ExprStmt:
                        case StmtKind::PrintStmt:
                        case StmtKind::BindStmt:
                            bindE2(s.expr, st, mode);
                            break;
                        case StmtKind::DestructureStmt: {
                            bindE2(s.expr, st, mode);
                            for (const int ni : s.destructureNames) {
                                BindCtx c = makeCtx(st, mode, s.segment);
                                bindTarget(pf, ni, c);
                            }
                            break;
                        }
                        case StmtKind::ReturnStmt:
                            break;
                        case StmtKind::DeleteStmt:
                            bindE2(s.expr, st, mode);
                            break;
                        case StmtKind::VarDeclStmt:
                        case StmtKind::UniqueStmt:
                            if (s.varIndex >= 0) bindOneVar(pf.variables[(size_t)s.varIndex], s.varIndex, st, mode);
                            break;
                        case StmtKind::IfStmt: {
                            // else-if 链：前链 init 累积进后续 else 条件的状态（第 6 篇）
                            NameStateMap chain;
                            chain.parent = &st;   // 覆盖层链：本语句内行走的累积 env 皆子层（原整表拷贝多分支×多局部为平方）
                            int cur = sidx;
                            const int branchMode = mode == 1 ? 1 : 2;
                            for (;;) {
                                Stmt& cs = pf.stmts[(size_t)cur];
                                NameStateMap s2;
                                s2.parent = &chain;
                                if (cs.initBegin >= 0) walkList(cs.initBegin, cs.initEnd, s2, 2);
                                recordInitShadows(pf, cs, cs.initBegin, cs.initEnd, chain,
                                                  "sh$f" + std::to_string(fid) + "v" + std::to_string(fi) + "s" + std::to_string(cur));
                                bindE2(cs.cond, s2, 2);
                                { NameStateMap sb; sb.parent = &s2; walkList(cs.thenBegin, cs.thenEnd, sb, branchMode); }
                                bool chained = false;
                                if (cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                                    cs.elseBegin < (int)pf.stmts.size() &&
                                    pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt) {
                                    chain = std::move(s2);
                                    cur = cs.elseBegin;
                                    chained = true;
                                }
                                if (chained) continue;
                                if (cs.elseBegin >= 0) { NameStateMap sb; sb.parent = &s2; walkList(cs.elseBegin, cs.elseEnd, sb, branchMode); }
                                break;
                            }
                            break;
                        }
                        case StmtKind::WhileStmt: {
                            NameStateMap s2;
                            s2.parent = &st;   // 覆盖层：init/条件写只进本层，体子 env 再子层（原整表拷贝多循环×多局部为平方）
                            if (s.initBegin >= 0) walkList(s.initBegin, s.initEnd, s2, 2);
                            recordInitShadows(pf, s, s.initBegin, s.initEnd, st,
                                              "sh$f" + std::to_string(fid) + "v" + std::to_string(fi) + "s" + std::to_string(sidx));
                            if (!s.rangeVar.empty()) {
                                for (const int ei : s.rangeEnds) bindE2(ei, s2, 2);
                                const int slot = nextSlot++;
                                s2[s.rangeVar] = {VarBinding::LoopLocal, -1, {}, -1, slot, false};
                                if (s.rangeVarExpr >= 0) {
                                    Expr& re = pf.exprs[(size_t)s.rangeVarExpr];
                                    re.bindKind = VarBinding::LoopLocal;
                                    re.bindParam = slot;
                                    re.bindOwnerFunc = fi;
                                    re.bindScope = "F";
                                }
                            } else {
                                bindE2(s.cond, s2, 2);
                            }
                            { NameStateMap sb; sb.parent = &s2; walkList(s.thenBegin, s.thenEnd, sb, 1); }
                            for (int i = s.thenBegin; i < s.thenEnd && i >= 0 && i < (int)pf.stmts.size(); ++i) {
                                const Stmt& bs = pf.stmts[(size_t)i];
                                if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0) {
                                    const VarStmt& vs = pf.variables[(size_t)bs.varIndex];
                                    if (vs.binding == VarBinding::LoopLocal && vs.enclosingFunc == fi)
                                        s.introLocals.push_back(vs.name);
                                }
                            }
                            break;
                        }
                        case StmtKind::SwitchStmt: {
                            bindE2(s.expr, st, mode);
                            const int branchMode = mode == 1 ? 1 : 2;
                            for (auto& cs2 : s.cases) {
                                for (const int ei : cs2.exprs) bindE2(ei, st, mode);
                                NameStateMap sb;   // 覆盖层子 env：读回退 st、写只进本层，case 绑定不外泄（原整表拷贝多 case×多局部为平方）
                                sb.parent = &st;
                                walkList(cs2.begin, cs2.end, sb, branchMode);
                            }
                            break;
                        }
                    }
                };
                struct Ev { int rank; int idx; int line; int col; };   // 0 独立变量记录 / 1 语句根 / 2 嵌套函数
                std::vector<Ev> events;
                const FuncBuckets& buckets = bucketsOf(fid);
                std::unordered_set<int> ownedVars;
                if (fn.bodyBegin >= 0) {
                    const int bb = fn.bodyBegin;
                    const int be = fn.bodyEnd;
                    std::vector<char> covered((size_t)std::max(0, be - bb), 0);
                    const auto markRange = [&](int b2, int e2) {
                        if (b2 < 0) return;
                        for (int i = std::max(b2, bb); i < std::min(e2, be); ++i) covered[(size_t)(i - bb)] = 1;
                    };
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        markRange(s2.initBegin, s2.initEnd);
                        markRange(s2.thenBegin, s2.thenEnd);
                        markRange(s2.elseBegin, s2.elseEnd);
                        for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            ownedVars.insert(s2.varIndex);
                    }
                    for (int i = bb; i < be && i < (int)pf.stmts.size(); ++i) {
                        if (covered[(size_t)(i - bb)]) continue;
                        const Stmt& s2 = pf.stmts[(size_t)i];
                        if (s2.enclosingFunc != fi) continue;   // 嵌套函数体语句不是本函数根
                        events.push_back({1, i, s2.location.line, s2.location.col});
                    }
                }
                for (const int vi : buckets.varsByFunc[(size_t)fi])
                    if (!ownedVars.count(vi))
                        events.push_back({0, vi, pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col});
                for (const int ni : buckets.childrenByParent[(size_t)fi])
                    events.push_back({2, ni, pf.functions[(size_t)ni].location.line, pf.functions[(size_t)ni].location.col});
                // 输入序与旧稳定序一致：同位置变量在前、其后语句、其后函数；下标升序平局
                std::sort(events.begin(), events.end(), [](const Ev& a, const Ev& b) {
                    if (a.line != b.line) return a.line < b.line;
                    if (a.col != b.col) return a.col < b.col;
                    if (a.rank != b.rank) return a.rank < b.rank;
                    return a.idx < b.idx;
                });
                for (const Ev& ev : events) {
                    if (ev.rank == 2) {   // 嵌套函数继承外层定义点的块快照（外层局部不捕获）
                        resolveFuncBody(fid, ev.idx, snap);
                        continue;
                    }
                    if (ev.rank == 1) {
                        walkOne(ev.idx, state, 0);
                        continue;
                    }
                    bindOneVar(pf.variables[(size_t)ev.idx], ev.idx, state, 0);
                }
            };


        // ---- address 绑定识别（第 8 篇）----
        // address(getaddress(目标)) / address(p)（p 唯一定义为 getaddress(目标) 且全程无其他写）：
        // 回填 addrBind/addrTargetExpr。直接位置目标（变量/字面量）永不逃逸、直绑该位置
        // （字面量即静态池格，写入穿透进池）；转换等临时目标由绑定层放行普通格（逃逸成自身存储）。
        const auto analyzeAddrBind = [&](ParsedFile& pf) {
            auto rootNameOf = [&](int idx) -> std::string {
                int guard = 0;
                while (idx >= 0 && idx < (int)pf.exprs.size() && ++guard <= 64) {
                    const Expr& e = pf.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) { idx = e.a; continue; }
                    if (e.kind == ExprKind::Name && !e.parts.empty()) return e.parts[0];
                    return {};
                }
                return {};
            };
            // 变量记录有效名：重赋值形态 lhsParts 可为空，名字只在 name 里
            const auto effName = [](const VarStmt& vs) -> std::string {
                return vs.lhsParts.empty() ? vs.name : vs.lhsParts[0];
            };
            const std::function<int(int)> addrTargetOf = [&](int exprIdx) -> int {
                if (exprIdx < 0 || exprIdx >= (int)pf.exprs.size()) return -1;
                const Expr& e = pf.exprs[(size_t)exprIdx];
                if (e.kind != ExprKind::Call || e.parts.size() != 1 || e.parts[0] != "address" || e.args.size() != 1) return -1;
                const int a0 = e.args[0];
                if (a0 < 0 || a0 >= (int)pf.exprs.size()) return -1;
                const Expr& a = pf.exprs[(size_t)a0];
                if (a.kind == ExprKind::Call && a.parts.size() == 1 && a.parts[0] == "getaddress" && a.args.size() == 1)
                    return a.args[0];
                if (a.kind == ExprKind::Name && a.parts.size() == 1) {
                    int found = -1, defIdx = -1;
                    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                        const VarStmt& vs = pf.variables[(size_t)vi];
                        if (vs.lhsParts.size() > 1 || effName(vs) != a.parts[0] || vs.enclosingFunc != a.encFunc) continue;
                        if (vs.valueKind != VarValueKind::Expr || vs.exprIndex < 0 || vs.exprIndex >= (int)pf.exprs.size()) continue;
                        const Expr& ve = pf.exprs[(size_t)vs.exprIndex];
                        if (ve.kind == ExprKind::Call && ve.parts.size() == 1 && ve.parts[0] == "getaddress" && ve.args.size() == 1) {
                            if (defIdx >= 0) return -1;
                            defIdx = vi; found = ve.args[0];
                        }
                    }
                    if (defIdx < 0) return -1;
                    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                        if (vi == defIdx) continue;
                        const VarStmt& vs = pf.variables[(size_t)vi];
                        if (vs.lhsParts.size() <= 1 && effName(vs) == a.parts[0] && vs.enclosingFunc == a.encFunc) return -1;
                    }
                    for (const Expr& x : pf.exprs) {
                        if (x.kind == ExprKind::Assign && rootNameOf(x.a) == a.parts[0]) return -1;
                        if (x.kind == ExprKind::ArrowSeg && rootNameOf(x.a) == a.parts[0]) return -1;
                    }
                    return found;
                }
                return -1;
            };
            for (VarStmt& vs : pf.variables) {
                if (vs.lhsParts.size() > 1 || vs.valueKind != VarValueKind::Expr || vs.exprIndex < 0) continue;
                const int t = addrTargetOf(vs.exprIndex);
                if (t >= 0) { vs.addrBind = true; vs.addrTargetExpr = t; }
            }

            // ---- 初值死活（第 8 篇逃逸口径）----
            // 逃逸只看临时值有没有被就地改过（下标写/箭头写回）：
            //   就地改或用户调用出现（决策 3）→ 逃逸成自身格，初值落格计宽；
            //   只读不改、其后可被整体覆盖（决策 1）→ 不逃逸，字面量包装直绑池格（拦截点按 addrPoolBind）；
            //   从未被读即被无条件整体覆盖（决策 2）→ 初值判死，不落格不计宽、按普通变量处理；
            // 只认同一函数体（或同一顶层块）内的语句序事件，条件分支内出现覆盖即保守判活；
            // 决策 1 之后继续扫描，就地修改/调用会翻成 3。
            {
                std::vector<std::pair<int, int>> funcBodies;
                for (const FunctionDecl& fn : pf.functions)
                    if (fn.bodyBegin >= 0 && fn.bodyEnd > fn.bodyBegin) funcBodies.emplace_back(fn.bodyBegin, fn.bodyEnd);
                for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                    VarStmt& vs = pf.variables[(size_t)vi];
                    if (!vs.addrBind || vs.lhsParts.size() != 1) continue;
                    const std::string nm = effName(vs);
                    const int enc = vs.enclosingFunc;
                    if (nm.empty()) continue;
                    if (enc < 0) {
                        bool crossTouch = false;
                        for (int vj = 0; vj < (int)pf.variables.size() && !crossTouch; ++vj) {
                            if (vj == vi) continue;
                            const VarStmt& w = pf.variables[(size_t)vj];
                            if (effName(w) != nm) continue;
                            if (w.enclosingFunc >= 0) {
                                if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                                    w.form == VarForm::ExternAssign) crossTouch = true;
                            } else if (w.blockId != vs.blockId || w.segment != vs.segment) crossTouch = true;
                        }
                        if (crossTouch) continue;
                    }
                    const std::function<bool(int, std::set<int>&)> exprReads =
                        [&](int idx, std::set<int>& seen) -> bool {
                        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return false;
                        const Expr& e = pf.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Assign) {
                            if (e.b >= 0 && exprReads(e.b, seen)) return true;
                            if (e.a >= 0) {
                                const Expr& t = pf.exprs[(size_t)e.a];
                                if (t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm) return false;
                                if (rootNameOf(e.a) == nm) return true;
                                return exprReads(e.a, seen);
                            }
                            return false;
                        }
                        if (e.kind == ExprKind::ArrowSeg && rootNameOf(e.a) == nm) return true;
                        if (e.kind == ExprKind::Call && e.callSite >= 0) return true;
                        if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && rootNameOf(idx) == nm) return true;
                        if (e.a >= 0 && exprReads(e.a, seen)) return true;
                        if (e.b >= 0 && exprReads(e.b, seen)) return true;
                        for (int ai : e.args) if (exprReads(ai, seen)) return true;
                        return false;
                    };
                    // 绑定目标的已知字面量文本（同字节下标写判定用）：直接字面量或字面量包装
                    std::string knownLitText;
                    bool knownLitValid = false;
                    if (vs.addrTargetExpr >= 0 && vs.addrTargetExpr < (int)pf.exprs.size()) {
                        const Expr& te0 = pf.exprs[(size_t)vs.addrTargetExpr];
                        const Expr* srcE = nullptr;
                        if (te0.kind == ExprKind::Literal && (te0.basicKind == BasicKind::String || te0.basicKind == BasicKind::Bytes))
                            srcE = &te0;
                        else if (te0.kind == ExprKind::Call && te0.parts.size() == 1 &&
                                 (te0.parts[0] == "bytes" || te0.parts[0] == "str") && te0.args.size() == 1 &&
                                 te0.args[0] >= 0 && te0.args[0] < (int)pf.exprs.size()) {
                            const Expr& ae0 = pf.exprs[(size_t)te0.args[0]];
                            if (ae0.kind == ExprKind::Literal && ae0.basicKind == BasicKind::String) srcE = &ae0;
                        }
                        if (srcE) { knownLitText = srcE->textValue; knownLitValid = true; }
                    }
                    // 语句序扫描（单表达式）：0 无事件 / 1 只读观察 / 2 无条件整体覆盖（判死）/ 3 就地修改或用户调用（判逃逸）
                    const std::function<int(int, bool, std::set<int>&)> scanExpr =
                        [&](int idx, bool cond, std::set<int>& seen) -> int {
                        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return 0;
                        const Expr& e = pf.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Assign) {
                            if (e.a >= 0) {
                                const Expr& t = pf.exprs[(size_t)e.a];
                                const bool plainNm = t.kind == ExprKind::Name && t.parts.size() == 1 && t.parts[0] == nm;
                                if (!plainNm && rootNameOf(e.a) == nm) {
                                    // 已知同字节下标写 = 无效写（死代码），不构成修改
                                    if (knownLitValid && t.kind == ExprKind::Index && t.a >= 0 && t.b >= 0) {
                                        const Expr& bt = pf.exprs[(size_t)t.b];
                                        const Expr& bs2 = pf.exprs[(size_t)t.a];
                                        long long iv = -1; int vb = -1;
                                        if (bs2.kind == ExprKind::Name && bs2.parts.size() == 1 && bs2.parts[0] == nm &&
                                            bt.kind == ExprKind::Literal && bt.basicKind == BasicKind::Int) {
                                            try { iv = std::stoll(bt.intText); } catch (...) { iv = -1; }
                                        }
                                        if (iv >= 0 && e.b >= 0 && (size_t)iv < knownLitText.size()) {
                                            const Expr& ve2 = pf.exprs[(size_t)e.b];
                                            if ((ve2.kind == ExprKind::Literal &&
                                                 (ve2.basicKind == BasicKind::String || ve2.basicKind == BasicKind::Bytes) &&
                                                 ve2.textValue.size() == 1))
                                                vb = (unsigned char)ve2.textValue[0];
                                            else if (ve2.kind == ExprKind::Literal && ve2.basicKind == BasicKind::Int) {
                                                try { const long long vv = std::stoll(ve2.intText); if (vv >= 0 && vv <= 255) vb = (int)vv; } catch (...) {}
                                            }
                                        }
                                        if (vb >= 0 && vb == (unsigned char)knownLitText[(size_t)iv]) {
                                            if (e.b >= 0) { const int d = scanExpr(e.b, cond, seen); if (d) return d; }
                                            return 0;
                                        }
                                    }
                                    return 3;  // 就地改（下标/成员写）：判逃逸
                                }
                                if (plainNm) {
                                    if (e.b >= 0) { const int d = scanExpr(e.b, cond, seen); if (d == 3) return 3; if (d == 1) return 1; }
                                    return cond ? 3 : 2;  // 条件整体覆盖：长度不确定，判逃逸走回退口径
                                }
                                if (e.b >= 0) { const int d = scanExpr(e.b, cond, seen); if (d) return d; }
                                return scanExpr(e.a, cond, seen);
                            }
                            if (e.b >= 0) return scanExpr(e.b, cond, seen);
                            return 0;
                        }
                        // ↑ 语义是写回：字面量目标写回在代码生成作死写消除（用后由检查器报错、结果不可观察），可不逃逸；
                        // 名称目标写回照常落目标格，仍判逃逸
                        if (e.kind == ExprKind::ArrowSeg && rootNameOf(e.a) == nm) return knownLitValid ? 1 : 3;
                        if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && rootNameOf(idx) == nm) return 1;
                        if (e.a >= 0) { const int d = scanExpr(e.a, cond, seen); if (d) return d; }
                        if (e.b >= 0) { const int d = scanExpr(e.b, cond, seen); if (d) return d; }
                        for (int ai : e.args) { const int d = scanExpr(ai, cond, seen); if (d) return d; }
                        if (e.kind == ExprKind::Call && e.callSite >= 0) return 3;
                        return 0;
                    };
                    // 条件恒定跟踪（顺序式）：无条件字面量布尔写建立常量，任何写回作废；
                    // 分支/循环体内条件不可达的事件不参与判定（如 if(c)else 分支在 c 恒真时跳过）
                    std::map<std::string, int> liveConst;
                    const auto litBoolOfExpr = [&](int eidx) -> int {
                        if (eidx < 0 || eidx >= (int)pf.exprs.size()) return -1;
                        const Expr& e = pf.exprs[(size_t)eidx];
                        if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bool) return e.boolValue ? 1 : 0;
                        return -1;
                    };
                    const auto litBoolOfVar = [&](const VarStmt& w) -> int {
                        if (w.valueKind == VarValueKind::TrueLit) return 1;
                        if (w.valueKind == VarValueKind::FalseLit) return 0;
                        if (w.valueKind == VarValueKind::BasicLit && w.basicKind == BasicKind::Bool)
                            return w.boolValue ? 1 : 0;
                        if (w.valueKind == VarValueKind::Expr) return litBoolOfExpr(w.exprIndex);
                        return -1;
                    };
                    const std::function<void(int, std::set<int>&, std::vector<std::string>&)> collectWrites =
                        [&](int idx, std::set<int>& seen, std::vector<std::string>& out) {
                        if (idx < 0 || idx >= (int)pf.exprs.size() || !seen.insert(idx).second) return;
                        const Expr& e = pf.exprs[(size_t)idx];
                        if (e.kind == ExprKind::Assign && e.a >= 0) {
                            const std::string rn = rootNameOf(e.a);
                            if (!rn.empty()) out.push_back(rn);
                        }
                        if (e.kind == ExprKind::ArrowSeg) {
                            const std::string rn = rootNameOf(e.a);
                            if (!rn.empty()) out.push_back(rn);
                        }
                        if (e.a >= 0) collectWrites(e.a, seen, out);
                        if (e.b >= 0) collectWrites(e.b, seen, out);
                        for (int ai : e.args) collectWrites(ai, seen, out);
                    };
                    const auto invalidateExprWrites = [&](int eidx) {
                        if (eidx < 0) return;
                        std::set<int> seen;
                        std::vector<std::string> ws;
                        collectWrites(eidx, seen, ws);
                        for (const std::string& n : ws) liveConst.erase(n);
                    };
                    const std::function<int(int)> constCondOf = [&](int eidx) -> int {
                        if (eidx < 0 || eidx >= (int)pf.exprs.size()) return -1;
                        const Expr& e = pf.exprs[(size_t)eidx];
                        const int lit = litBoolOfExpr(eidx);
                        if (lit >= 0) return lit;
                        if (e.kind == ExprKind::Name && e.parts.size() == 1) {
                            const auto it = liveConst.find(e.parts[0]);
                            if (it != liveConst.end()) return it->second;
                        }
                        if (e.kind == ExprKind::Unary && e.op == (uint8_t)UnOp::Not && e.a >= 0) {
                            const int d = constCondOf(e.a);
                            if (d >= 0) return d ^ 1;
                        }
                        return -1;
                    };
                    const auto noteVarWriteConst = [&](const VarStmt& w, bool cond) {
                        const int lb = w.lhsParts.size() <= 1 ? litBoolOfVar(w) : -1;
                        const std::string wn = effName(w);
                        if (!cond && lb >= 0 && !wn.empty()) {
                            const auto it = liveConst.find(wn);
                            if (it == liveConst.end()) liveConst[wn] = lb;
                            else if (it->second != lb) liveConst.erase(it);
                        } else if (!wn.empty()) liveConst.erase(wn);
                        if (w.lhsParts.size() > 1 && !w.lhsParts.empty()) liveConst.erase(w.lhsParts[0]);
                    };
                    bool started = false;
                    int decision = 0;
                    const std::function<void(int, int, bool)> walkRange =
                        [&](int begin, int end, bool cond) {
                        int i = begin;
                        while (i < end && decision != 2 && decision != 3 && i >= 0 && i < (int)pf.stmts.size()) {
                            bool jumped = false;
                            for (const auto& fb : funcBodies) {
                                if (enc >= 0 && pf.functions[(size_t)enc].bodyBegin == fb.first) continue;
                                if (i >= fb.first && i < fb.second) { i = fb.second; jumped = true; break; }
                            }
                            if (jumped) continue;
                            const Stmt& s = pf.stmts[(size_t)i];
                            if (s.enclosingFunc != enc) { ++i; continue; }
                            const bool sameScope = enc >= 0 || (s.blockId == vs.blockId && s.segment == vs.segment);
                            const auto noteExpr = [&](int eidx) {
                                if (!started || decision == 2 || decision == 3 || eidx < 0) return;
                                std::set<int> seen;
                                const int d = scanExpr(eidx, cond, seen);
                                if (d == 3) decision = 3;
                                else if (d == 2) decision = 2;
                                else if (d == 1 && decision == 0) decision = 1;
                                invalidateExprWrites(eidx);
                            };
                            switch (s.kind) {
                                case StmtKind::VarDeclStmt:
                                case StmtKind::UniqueStmt: {
                                    if (sameScope && s.varIndex == vi) {
                                        started = true;
                                        liveConst.erase(nm);
                                    } else if (sameScope && s.varIndex >= 0 &&
                                               s.varIndex < (int)pf.variables.size()) {
                                        noteVarWriteConst(pf.variables[(size_t)s.varIndex], cond);
                                        if (started && s.varIndex >= 0 &&
                                               s.varIndex < (int)pf.variables.size()) {
                                        const VarStmt& w = pf.variables[(size_t)s.varIndex];
                                        bool rhsRead = false;
                                        int rhsD = 0;
                                        if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                                            { std::set<int> seen; rhsD = scanExpr(w.exprIndex, cond, seen); }
                                            { std::set<int> seen; rhsRead = exprReads(w.exprIndex, seen); }
                                        } else if (w.valueKind == VarValueKind::Ref && !w.valueParts.empty() &&
                                                   w.valueParts[0] == nm) rhsRead = true;
                                        const auto applyD = [&](int d) {
                                            if (decision == 3) return;
                                            if (d == 3) decision = 3;
                                            else if (decision == 0) decision = d;
                                        };
                                        if (rhsD == 3) applyD(3);
                                        else if (rhsD == 2) applyD(2);
                                        else if (rhsRead || rhsD == 1) applyD(1);
                                        else if (s.kind == StmtKind::UniqueStmt && effName(w) == nm) applyD(3);
                                        else if (effName(w) == nm && w.lhsParts.size() <= 1) {
                                            if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                                                w.form == VarForm::ExternAssign)
                                                applyD(cond ? 3 : 2);
                                            else applyD(1);
                                        } else if (w.lhsParts.size() > 1 && w.lhsParts[0] == nm) applyD(3);
                                    }
                                    }
                                    ++i;
                                    break;
                                }
                                case StmtKind::IfStmt: {
                                    const int cst = sameScope ? constCondOf(s.cond) : -1;
                                    if (sameScope) noteExpr(s.cond);
                                    if (decision != 2 && decision != 3 && started) {
                                        if (s.initBegin >= 0 && s.initEnd > s.initBegin) walkRange(s.initBegin, s.initEnd, cond);
                                        if (cst != 0 && decision != 2 && decision != 3 && s.thenBegin >= 0 && s.thenEnd > s.thenBegin) walkRange(s.thenBegin, s.thenEnd, true);
                                        if (cst != 1 && decision != 2 && decision != 3 && s.elseBegin >= 0 && s.elseEnd > s.elseBegin) walkRange(s.elseBegin, s.elseEnd, true);
                                    }
                                    i = stmtSpanEnd(pf.stmts, i);
                                    break;
                                }
                                case StmtKind::WhileStmt: {
                                    const int cst = sameScope ? constCondOf(s.cond) : -1;
                                    if (sameScope) {
                                        noteExpr(s.cond);
                                        for (int re : s.rangeEnds) noteExpr(re);
                                        if (started && decision == 0 && s.rangeVarExpr >= 0 &&
                                            rootNameOf(s.rangeVarExpr) == nm) decision = 1;
                                    }
                                    if (decision != 2 && decision != 3 && started) {
                                        if (s.initBegin >= 0 && s.initEnd > s.initBegin) walkRange(s.initBegin, s.initEnd, cond);
                                        if (cst != 0 && decision != 2 && decision != 3 && s.thenBegin >= 0 && s.thenEnd > s.thenBegin) walkRange(s.thenBegin, s.thenEnd, true);
                                    }
                                    i = stmtSpanEnd(pf.stmts, i);
                                    break;
                                }
                                case StmtKind::SwitchStmt: {
                                    if (sameScope) {
                                        noteExpr(s.expr);
                                        for (const auto& cs : s.cases) for (int ce : cs.exprs) noteExpr(ce);
                                    }
                                    if (decision != 2 && decision != 3 && started) {
                                        for (const auto& cs : s.cases) {
                                            if (cs.begin >= 0 && cs.end > cs.begin) walkRange(cs.begin, cs.end, true);
                                            if (decision == 2 || decision == 3) break;
                                        }
                                    }
                                    i = stmtSpanEnd(pf.stmts, i);
                                    break;
                                }
                                case StmtKind::DeleteStmt: {
                                    if (sameScope) liveConst.erase(s.deleteName);
                                    if (started && sameScope && s.deleteName == nm && decision != 2) decision = 3;
                                    ++i;
                                    break;
                                }
                                case StmtKind::BindStmt: {
                                    if (sameScope) noteExpr(s.expr);
                                    if (sameScope) { liveConst.erase(s.bindName); invalidateExprWrites(s.expr); }
                                    if (started && sameScope && s.bindName == nm && decision != 2) decision = 3;
                                    ++i;
                                    break;
                                }
                                case StmtKind::DestructureStmt: {
                                    if (sameScope) noteExpr(s.expr);
                                    if (sameScope) {
                                        for (int ni : s.destructureNames) {
                                            const std::string rn = rootNameOf(ni);
                                            if (!rn.empty()) liveConst.erase(rn);
                                        }
                                    }
                                    if (started && sameScope && decision != 2 && decision != 3) {
                                        for (int ni : s.destructureNames) {
                                            if (rootNameOf(ni) == nm) { if (decision == 0) decision = cond ? 3 : 2; break; }
                                        }
                                    }
                                    ++i;
                                    break;
                                }
                                default: {
                                    if (sameScope) noteExpr(s.expr);
                                    ++i;
                                    break;
                                }
                            }
                        }
                    };
                    if (enc >= 0) {
                        const FunctionDecl& fn = pf.functions[(size_t)enc];
                        if (fn.bodyBegin >= 0 && fn.bodyEnd > fn.bodyBegin)
                            walkRange(fn.bodyBegin, fn.bodyEnd, false);
                    } else {
                        // 顶层（文件顶层不生成 VarDeclStmt）：变量记录与语句按源码位置合并成事件序；
                        // 分支体内的事件按条件事件处理（覆盖只记观察，保守判活）
                        std::vector<char> stmtCond(pf.stmts.size(), 0);
                        std::vector<char> stmtDead(pf.stmts.size(), 0);  // 条件恒定判出的不可达分支
                        const auto markRange = [&](int b, int e) {
                            for (int i = b; i < e && i >= 0 && i < (int)pf.stmts.size(); ++i) stmtCond[(size_t)i] = 1;
                        };
                        std::vector<std::pair<std::pair<int, int>, std::pair<int, int>>> deadLocs;
                        const auto markDeadRange = [&](int b, int e) {
                            for (int i = b; i < e && i >= 0 && i < (int)pf.stmts.size(); ++i) stmtDead[(size_t)i] = 1;
                            if (b >= 0 && e > b && b < (int)pf.stmts.size()) {
                                const Location& ls = pf.stmts[(size_t)b].location;
                                const std::pair<int, int> endP = e < (int)pf.stmts.size()
                                    ? std::make_pair(pf.stmts[(size_t)e].location.line, pf.stmts[(size_t)e].location.col)
                                    : std::make_pair(1 << 30, 0);
                                deadLocs.emplace_back(std::make_pair(ls.line, ls.col), endP);
                            }
                        };
                        const auto inDeadLoc = [&](const Location& l) {
                            const std::pair<int, int> p{l.line, l.col};
                            for (const auto& iv : deadLocs)
                                if (p >= iv.first && p < iv.second) return true;
                            return false;
                        };
                        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                            const Stmt& s = pf.stmts[(size_t)i];
                            if (s.enclosingFunc >= 0) continue;
                            if (s.kind == StmtKind::IfStmt) {
                                if (s.thenBegin >= 0) markRange(s.thenBegin, s.thenEnd);
                                if (s.elseBegin >= 0) markRange(s.elseBegin, stmtSpanEnd(pf.stmts, s.elseBegin));
                            } else if (s.kind == StmtKind::WhileStmt) {
                                if (s.thenBegin >= 0) markRange(s.thenBegin, s.thenEnd);
                            } else if (s.kind == StmtKind::SwitchStmt) {
                                for (const auto& cs : s.cases) markRange(cs.begin, cs.end);
                            }
                        }
                        std::vector<int> varStmtIdx(pf.variables.size(), -1);
                        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                            const Stmt& s = pf.stmts[(size_t)i];
                            if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) &&
                                s.varIndex >= 0 && s.varIndex < (int)varStmtIdx.size())
                                varStmtIdx[(size_t)s.varIndex] = i;
                        }
                        struct TopEv { int line, col, ord, varIdx, stmtIdx; };
                        std::vector<TopEv> evs;
                        for (int wi = 0; wi < (int)pf.variables.size(); ++wi) {
                            const VarStmt& w = pf.variables[(size_t)wi];
                            if (w.enclosingFunc >= 0 || w.blockId != vs.blockId || w.segment != vs.segment) continue;
                            evs.push_back({w.location.line, w.location.col, wi, wi, -1});
                        }
                        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                            const Stmt& s = pf.stmts[(size_t)i];
                            if (s.enclosingFunc >= 0 || s.blockId != vs.blockId || s.segment != vs.segment) continue;
                            if (s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) continue;
                            evs.push_back({s.location.line, s.location.col, 1000000 + i, -1, i});
                        }
                        std::stable_sort(evs.begin(), evs.end(), [](const TopEv& a, const TopEv& b) {
                            if (a.line != b.line) return a.line < b.line;
                            if (a.col != b.col) return a.col < b.col;
                            return a.ord < b.ord;
                        });
                        for (const TopEv& ev : evs) {
                            if (decision == 2 || decision == 3) break;
                            if (ev.varIdx >= 0) {
                                const VarStmt& w = pf.variables[(size_t)ev.varIdx];
                                const int wst = varStmtIdx[(size_t)ev.varIdx];
                                const bool cond = wst >= 0 && stmtCond[(size_t)wst] != 0;
                                if (wst >= 0 && stmtDead[(size_t)wst]) continue;
                                if (ev.varIdx == vi) { started = true; liveConst.erase(nm); continue; }
                                noteVarWriteConst(w, cond);
                                if (!started) continue;
                                bool rhsRead = false;
                                int rhsD = 0;
                                if (w.valueKind == VarValueKind::Expr && w.exprIndex >= 0) {
                                    { std::set<int> seen; rhsD = scanExpr(w.exprIndex, cond, seen); }
                                    { std::set<int> seen; rhsRead = exprReads(w.exprIndex, seen); }
                                } else if (w.valueKind == VarValueKind::Ref && !w.valueParts.empty() &&
                                           w.valueParts[0] == nm) rhsRead = true;
                                const auto applyD = [&](int d) {
                                    if (decision == 3) return;
                                    if (d == 3) decision = 3;
                                    else if (decision == 0) decision = d;
                                };
                                if (rhsD == 3) applyD(3);
                                else if (rhsD == 2) applyD(2);
                                else if (rhsRead || rhsD == 1) applyD(1);
                                if (decision == 3) break;
                                if (effName(w) != nm) continue;
                                if (w.unique) { applyD(3); break; }
                                if (w.lhsParts.size() <= 1) {
                                    if (w.form == VarForm::Assign || w.form == VarForm::GlobalAssign ||
                                        w.form == VarForm::ExternAssign)
                                        applyD(cond ? 3 : 2);
                                    else applyD(1);
                                } else applyD(3);
                                if (decision == 3) break;
                            } else {
                                if (!started) continue;
                                const Stmt& s = pf.stmts[(size_t)ev.stmtIdx];
                                if (stmtDead[(size_t)ev.stmtIdx]) continue;
                                const bool cond = stmtCond[(size_t)ev.stmtIdx] != 0;
                                const auto noteExpr2 = [&](int eidx, bool c) {
                                    if (decision == 2 || decision == 3 || eidx < 0) return;
                                    std::set<int> seen;
                                    const int d = scanExpr(eidx, c, seen);
                                    if (d == 3) decision = 3;
                                    else if (d == 2) decision = 2;
                                    else if (d == 1 && decision == 0) decision = 1;
                                    invalidateExprWrites(eidx);
                                };
                                switch (s.kind) {
                                    case StmtKind::IfStmt: {
                                        const int cst = constCondOf(s.cond);
                                        noteExpr2(s.cond, cond);
                                        if (cst == 1 && s.elseBegin >= 0)
                                            markDeadRange(s.elseBegin, stmtSpanEnd(pf.stmts, s.elseBegin));
                                        else if (cst == 0 && s.thenBegin >= 0)
                                            markDeadRange(s.thenBegin, s.thenEnd);
                                        break;
                                    }
                                    case StmtKind::WhileStmt: {
                                        const int cst = constCondOf(s.cond);
                                        noteExpr2(s.cond, cond);
                                        if (cst == 0 && s.thenBegin >= 0) markDeadRange(s.thenBegin, s.thenEnd);
                                        for (int re : s.rangeEnds) noteExpr2(re, cond);
                                        if (decision == 0 && s.rangeVarExpr >= 0 && rootNameOf(s.rangeVarExpr) == nm)
                                            decision = 1;
                                        break;
                                    }
                                    case StmtKind::SwitchStmt:
                                        noteExpr2(s.expr, cond);
                                        for (const auto& cs : s.cases)
                                            for (int ce : cs.exprs) noteExpr2(ce, cond);
                                        break;
                                    case StmtKind::DeleteStmt:
                                        liveConst.erase(s.deleteName);
                                        if (s.deleteName == nm && decision != 2) decision = 3;
                                        break;
                                    case StmtKind::BindStmt:
                                        noteExpr2(s.expr, cond);
                                        liveConst.erase(s.bindName);
                                        if (decision != 2 && decision != 3 && s.bindName == nm) decision = 3;
                                        break;
                                    case StmtKind::DestructureStmt:
                                        noteExpr2(s.expr, cond);
                                        for (int ni : s.destructureNames) {
                                            const std::string rn = rootNameOf(ni);
                                            if (!rn.empty()) liveConst.erase(rn);
                                        }
                                        if (decision != 2 && decision != 3) {
                                            for (int ni : s.destructureNames)
                                                if (rootNameOf(ni) == nm) { if (decision == 0) decision = cond ? 3 : 2; break; }
                                        }
                                        break;
                                    case StmtKind::ReturnStmt: if (decision != 2) decision = 3; break;
                                    default: noteExpr2(s.expr, cond); break;
                                }
                            }
                        }
                    }
                    vs.addrDeadInit = (decision == 2);
                    vs.addrPoolBind = (decision == 1);
                    vs.addrEscaped = (decision == 3);
                }
            }
        };

        // ---- 主遍：按执行处理序逐文件、逐块处理块顶层语句与函数定义点快照 ----
        std::unordered_map<int, int> topNextSlotByFile;   // 文件顶层初始化函数的槽位计数（语句内局部跨块续号）
        for (const std::filesystem::path& path : linkOrder()) {
            ResolvedFile& file = resolvedFiles.at(path);
            ParsedFile& pf = file.parsed;
            const int fid = pf.fileId;
            analyzeAddrBind(pf);
            int& topNextSlot = topNextSlotByFile[fid];
            // 本文件块 priority（每块实例属性，第 4 篇 §4.6；与 Codegen 顶层排序同口径）：
            // 写了 priority 的块在前、按浮点值升序；未写的排最后；同值按书写序。
            const auto prioKeyOf = [&](int blockId) {
                const auto it = pf.blockPrios.find(blockId);
                return it == pf.blockPrios.end() ? std::pair<int, double>{1, 0.0} : std::pair<int, double>{0, it->second};
            };
            struct TopEv { int rank; int idx; int prioPhase; double prio; int line; int col; };   // 0 变量 / 1 语句根 / 2 函数
            std::vector<TopEv> events;
            // 顶层语句体内（if/while/switch/init 区间内）的变量记录归语句行走绑定，不进块顶层事件
            std::unordered_set<int> ownedTopVars;
            std::vector<int> topStmtRoots;
            {
                std::vector<char> covered(pf.stmts.size(), 0);
                const auto markRange = [&](int b2, int e2) {
                    if (b2 < 0) return;
                    for (int i = b2; i < e2 && i < (int)pf.stmts.size(); ++i) covered[(size_t)i] = 1;
                };
                for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                    const Stmt& s2 = pf.stmts[(size_t)i];
                    if (s2.enclosingFunc >= 0) continue;
                    markRange(s2.initBegin, s2.initEnd);
                    markRange(s2.thenBegin, s2.thenEnd);
                    markRange(s2.elseBegin, s2.elseEnd);
                    for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
                }
                for (int i = 0; i < (int)pf.stmts.size(); ++i) {
                    const Stmt& s2 = pf.stmts[(size_t)i];
                    if (s2.enclosingFunc >= 0) continue;
                    if (covered[(size_t)i]) {
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                            ownedTopVars.insert(s2.varIndex);
                    } else if (s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) {
                        topStmtRoots.push_back(i);   // 根级 VarDeclStmt 由块顶层变量事件处理
                    }
                }
            }
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& st = pf.variables[(size_t)vi];
                if (st.enclosingFunc < 0 && !ownedTopVars.count(vi)) {
                    const auto pk = prioKeyOf(st.blockId);
                    events.push_back({0, vi, pk.first, pk.second, st.location.line, st.location.col});
                }
            }
            for (const int si : topStmtRoots) {
                const Stmt& s2 = pf.stmts[(size_t)si];
                const auto pk = prioKeyOf(s2.blockId);
                events.push_back({1, si, pk.first, pk.second, s2.location.line, s2.location.col});
            }
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.parentFunc < 0) {
                    const auto pk = prioKeyOf(fn.blockId);
                    events.push_back({2, fi, pk.first, pk.second, fn.location.line, fn.location.col});
                }
            }
            // 同上：输入序为变量、函数各按下标记升序，平局键 (isFunc,idx) 复刻稳定序，免临时缓冲
            std::sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
                if (a.prioPhase != b.prioPhase) return a.prioPhase < b.prioPhase;
                if (a.prio != b.prio) return a.prio < b.prio;
                if (a.line != b.line) return a.line < b.line;
                if (a.col != b.col) return a.col < b.col;
                if (a.rank != b.rank) return a.rank < b.rank;
                return a.idx < b.idx;
            });
            std::unordered_map<int, std::unordered_map<std::string, BlockBoundEntry>> blockBound;  // blockId -> 名 -> 归属/导入记录
            std::unordered_set<std::string> topModuleNames;   // seg\x1fname：已处理到的整模块导入名（顶层语句行走判模块值用）
            // 块顶层名字查找：本块已绑 -> 该归属；真全局已声明（先处理块）-> 真全局；否则在本块建块变量。
            // 导入绑定已在本块登记（rec>=0）时直接沿用源单元（本块不另建影子单元）。
            const auto topLookup = [&](int blockId, const std::string& scope, const std::string& name, bool exported,
                                       const Location& loc) -> std::pair<CellRef, int> {
                auto& bb = blockBound[blockId];
                const auto bit = bb.find(name);
                if (bit != bb.end()) {
                    if (exported && bit->second.rec < 0)
                        markExported(bit->second.ref.kind, scope, fid, blockId, name, loc);
                    return {bit->second.ref, bit->second.rec};
                }
                const std::string tk = trueKey(scope, name);
                if (trueCells.count(tk)) {
                    if (exported) markExported(VarBinding::TrueGlobal, scope, fid, blockId, name, loc);
                    const CellRef ref = cellRefOf(VarBinding::TrueGlobal, scope, fid, blockId, name);
                    bb[name] = {ref, -1};
                    return {ref, -1};
                }
                BlockCell& cell = blockCells[blockKey(fid, blockId, name)];
                cell.scope = scope;
                cell.createSeq = curSeq;
                cell.exported = exported;
                if (exported) { cell.exportLoc = loc; cell.hasExportLoc = true; }
                const CellRef ref{VarBinding::BlockGlobal, fid, blockId, scope, name};
                bb[name] = {ref, -1};
                return {ref, -1};
            };
            // 真全局声明落格（同段同名只能声明一次）；importFrom 记共享导入来源以便同名导入比对。
            const auto declareTrueGlobal = [&](VarStmt& stmt, const std::string& scope, const std::string& importFrom, bool byGlobalKeyword) {
                const std::string tk = trueKey(scope, stmt.name);
                const auto tit = trueCells.find(tk);
                if (tit != trueCells.end() && (importFrom.empty() || tit->second.importFrom != importFrom))
                    throw Error(stmt.location, "变量 '" + stmt.name + "' 重复声明：真全局变量只能声明一次");
                if (tit == trueCells.end())
                    trueCells.emplace(tk, TrueCell{fid, stmt.exported, curSeq, importFrom, byGlobalKeyword ? curSeq : -1});
                else if (byGlobalKeyword && tit->second.globalSeq < 0)
                    tit->second.globalSeq = curSeq;
                stmt.binding = VarBinding::TrueGlobal;
                stmt.cellScope = scope;
                stmt.cellFile = fid;
                stmt.cellBlock = -1;
                stmt.cellName = stmt.name;
                blockBound[stmt.blockId][stmt.name] = {{VarBinding::TrueGlobal, fid, -1, scope, stmt.name}, -1};
            };

            // ---- 顶层语句行走（段落顶层 if/while/print 等语句根；语句内变量为语句局部）----
            const auto makeTopOuter = [&](const std::string& seg, int blockId) {
                return std::function<bool(const std::string&, const Location&, CellRef&, int&, bool&)>(
                    [&, seg, blockId](const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& modOut) {
                        const std::string scope = scopeKeyOf(fid, seg);
                        const auto [ref, lrec] = topLookup(blockId, scope, name, false, loc);
                        refOut = ref;
                        recOut = lrec;
                        modOut = topModuleNames.count(seg + '\x1f' + name) > 0;
                        if (!modOut) {
                            // 纯 import M 不建 VarStmt（Parser 跳过），整模块名只在 Resolve 绑定表：非函数绑定即模块值
                            const Binding* bnd = file.bindings.find({seg, name});
                            modOut = bnd != nullptr && !bnd->isFunction;
                        }
                        return true;
                    });
            };
            const auto makeTopCtx = [&](NameStateMap& env, const std::string& seg, int blockId, int mode) {
                BindCtx c;
                c.fid = fid;
                c.funcIdx = -1;
                c.blockId = blockId;
                c.seg = seg;
                c.state = &env;
                c.nextSlot = &topNextSlot;
                c.mode = mode;
                c.topLevel = true;
                c.outer = makeTopOuter(seg, blockId);
                c.varExistsHere = [&, seg, blockId](const std::string& n) {
                    const std::string sc = scopeKeyOf(fid, seg);
                    return blockBound[blockId].count(n) > 0 || trueCells.count(trueKey(sc, n)) > 0;
                };
                return c;
            };
            // 单条顶层语句内变量记录绑定（env 为当前语句作用域；mode 1 循环体 / 2 语句内）
            const std::function<void(VarStmt&, int, NameStateMap&, int, bool)> bindOneTopVar =
                [&](VarStmt& stmt, int stmtIdx, NameStateMap& env, int mode, bool initCtx) {
                    const std::string& seg = stmt.segment;
                    const std::string scope = scopeKeyOf(fid, seg);
                    if (stmt.valueKind == VarValueKind::Ref) {
                        if (stmt.valueParts.size() == 1) {
                            const std::string& rname = stmt.valueParts[0];
                            const auto eit = env.find(rname);
                            if (eit != env.end() && eit->second.kind != VarBinding::Unresolved) {
                                if (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)
                                    setOuterCellsTop(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                     stmt.valueCellName, stmt.valueImportRec, eit->second.ref, eit->second.rec);
                                else {
                                    stmt.valueBinding = eit->second.kind;
                                    stmt.valueSlot = eit->second.slot;
                                }
                            } else {
                                const Binding* mb = file.bindings.find({seg, rname});
                                if (!(mb != nullptr && !mb->isFunction) &&
                                    blockBound[stmt.blockId].count(rname) == 0 &&
                                    trueCells.count(trueKey(scope, rname)) == 0 &&
                                    scopeFuncMember(scope, rname, false).first >= 0)
                                    throw Error(stmt.location, "函数 '" + rname + "' 不能作值");
                                const auto [ref, vrec] = topLookup(stmt.blockId, scope, rname, false, stmt.location);
                                setOuterCellsTop(stmt.valueBinding, stmt.valueScope, stmt.valueCellFile, stmt.valueCellBlock,
                                                 stmt.valueCellName, stmt.valueImportRec, ref, vrec);
                            }
                        } else {
                            deferred.emplace_back(&stmt, fid);
                        }
                    } else if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
                        BindCtx c = makeTopCtx(env, seg, stmt.blockId, mode);
                        bindExpr(pf, stmt.exprIndex, c);
                    }
                    if (stmt.form == VarForm::ImportBind) {
                        // 语句内 import：同函数内口径，只在本作用域顺序绑定
                        const ImpClass cls = classifyImport(file, stmt);
                        const std::string effName = stmt.nameImplicit
                            ? (cls.kind == 2 ? stmt.lhsParts.back()
                                             : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                            : stmt.name;
                        stmt.name = effName;
                        const VarBinding localKind = mode == 1 ? VarBinding::LoopLocal : VarBinding::InitLocal;
                        if (cls.kind == 2) {
                            ImportBindRec rec;
                            rec.kind = VarBinding::BlockGlobal;
                            rec.scope = cls.scope;
                            rec.member = stmt.lhsParts.back();
                            rec.bindName = effName;
                            rec.seq = 0;
                            rec.fid = fid;
                            rec.blockId = stmt.blockId;
                            rec.loc = stmt.location;
                            rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                            const int ridx = (int)importBinds.size();
                            importBinds.push_back(rec);
                            stmt.binding = VarBinding::BlockGlobal;
                            stmt.cellScope = cls.scope;
                            stmt.cellFile = -1;
                            stmt.cellBlock = -1;
                            stmt.cellName = rec.member;
                            stmt.importRec = ridx;
                            env[effName] = {VarBinding::BlockGlobal, ridx, rec.ref};
                        } else if (cls.kind == 1) {
                            stmt.binding = localKind;
                            stmt.cellName = effName;
                            stmt.slot = topNextSlot++;
                            env[effName] = {localKind, -1, {}, stmtIdx, stmt.slot, true};
                            topModuleNames.insert(seg + '\x1f' + effName);
                        } else {
                            stmt.binding = VarBinding::Unresolved;   // 单个函数导入：裸名变量不绑
                        }
                        return;
                    }
                    // address(getaddress(目标))：LHS 直绑目标格/字面量格（第 8 篇，顶层语句内口径）
                    if (stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size() &&
                        stmt.lhsParts.size() == 1) {
                        const Expr& te = pf.exprs[(size_t)stmt.addrTargetExpr];
                        bool addrHandled = false;
                        int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
                        if (!stmt.addrEscaped && !stmt.addrDeadInit && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                            litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
                        }
                        else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                    (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                                    te.args[0] < (int)pf.exprs.size()) {
                            // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                            const Expr& ae = pf.exprs[(size_t)te.args[0]];
                            if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                                litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                            }
                        }
                        if (litText != nullptr) {
                            stmt.binding = VarBinding::LiteralGlobal;
                            stmt.cellScope = "LIT";
                            stmt.cellFile = fid;
                            stmt.cellBlock = -1;
                            stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                            env[stmt.name] = {VarBinding::LiteralGlobal, -1,
                                               CellRef{VarBinding::LiteralGlobal, fid, -1, "LIT", stmt.cellName},
                                               -1, -1, false, -1};
                            addrHandled = true;
                        } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                                   te.bindKind != VarBinding::Unresolved) {
                            const auto rit = env.find(te.parts[0]);
                            const bool ritOk = rit != env.end() && rit->second.kind != VarBinding::Unresolved;
                            if (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal) {
                                CellRef tref{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName};
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, tref, te.bindRec);
                                env[stmt.name] = ritOk ? rit->second
                                    : NameState{te.bindKind, te.bindRec, tref, -1, -1, false, -1};
                                addrHandled = true;
                            } else if (te.bindKind == VarBinding::LiteralGlobal) {
                                stmt.binding = VarBinding::LiteralGlobal;
                                stmt.cellScope = te.bindScope;
                                stmt.cellFile = te.bindFile;
                                stmt.cellBlock = -1;
                                stmt.cellName = te.bindCellName;
                                env[stmt.name] = ritOk ? rit->second
                                    : NameState{VarBinding::LiteralGlobal, -1,
                                                CellRef{VarBinding::LiteralGlobal, te.bindFile, -1, te.bindScope, te.bindCellName},
                                                -1, -1, false, -1};
                                addrHandled = true;
                            } else {
                                stmt.binding = te.bindKind;
                                stmt.slot = te.bindParam;
                                env[stmt.name] = ritOk ? rit->second
                                    : NameState{te.bindKind, -1, {}, stmtIdx, te.bindParam, false, -1};
                                addrHandled = true;
                            }
                        }
                        if (addrHandled) { stmt.addrAliased = true; return; }
                    }
                    if (stmt.lhsParts.size() > 1) {
                        if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                            deferred.emplace_back(&stmt, fid);
                        return;
                    }
                    const std::string& name = stmt.name;
                    const auto eit = env.find(name);
                    const VarBinding localKind = mode == 1 ? VarBinding::LoopLocal : VarBinding::InitLocal;
                    switch (stmt.form) {
                        case VarForm::DeclSemi:   // 语句内单独声明：本语句块新建局部
                            stmt.binding = localKind;
                            stmt.slot = topNextSlot++;
                            env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                            break;
                        case VarForm::ColonEq:   // 语句内 := 重声明：非 init 时已有格（env 外层格/块已绑/真全局）与 = 同绑该格，无绑定才在本块新建局部（真全局只在块顶层 := 成，见主遍；init 区间保持影子新建）
                            if (!initCtx && eit != env.end() && eit->second.kind != VarBinding::Unresolved &&
                                (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)) {
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, eit->second.ref, eit->second.rec);
                            } else if (!initCtx && (blockBound[stmt.blockId].count(name) || trueCells.count(trueKey(scope, name)))) {
                                const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, false, stmt.location);
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, ref, lrec);
                            } else {
                                stmt.binding = localKind;
                                stmt.slot = topNextSlot++;
                                env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                            }
                            break;
                        case VarForm::Assign:
                            if (stmt.weak && stmt.valueKind == VarValueKind::Ref && !stmt.valueParts.empty() &&
                                stmt.valueBinding != VarBinding::Unresolved) {
                                const std::string& rname = stmt.valueParts[0];
                                const auto rit = env.find(rname);
                                if (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal) {
                                    CellRef tref{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock,
                                                 stmt.valueScope, stmt.valueCellName};
                                    setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                     stmt.cellName, stmt.importRec, tref, stmt.valueImportRec);
                                    env[name] = (rit != env.end() && rit->second.kind != VarBinding::Unresolved)
                                        ? rit->second
                                        : NameState{stmt.valueBinding, stmt.valueImportRec, tref, -1, -1, false, -1};
                                } else {
                                    stmt.binding = stmt.valueBinding;
                                    stmt.slot = stmt.valueSlot;
                                    env[name] = (rit != env.end() && rit->second.kind != VarBinding::Unresolved)
                                        ? rit->second
                                        : NameState{stmt.binding, -1, {}, stmtIdx, stmt.slot, false, -1};
                                }
                            } else if (eit != env.end() && eit->second.kind != VarBinding::Unresolved) {
                                if (eit->second.kind == VarBinding::BlockGlobal || eit->second.kind == VarBinding::TrueGlobal)
                                    setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                     stmt.cellName, stmt.importRec, eit->second.ref, eit->second.rec);
                                else {
                                    stmt.binding = eit->second.kind;
                                    stmt.slot = eit->second.slot;
                                }
                            } else if (blockBound[stmt.blockId].count(name) || trueCells.count(trueKey(scope, name))) {
                                const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, false, stmt.location);
                                setOuterCellsTop(stmt.binding, stmt.cellScope, stmt.cellFile, stmt.cellBlock,
                                                 stmt.cellName, stmt.importRec, ref, lrec);
                            } else {
                                stmt.binding = localKind;
                                stmt.slot = topNextSlot++;
                                env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                            }
                            break;
                        case VarForm::GlobalSemi:
                        case VarForm::GlobalAssign:   // 顶层语句内 global：语句局部、只执行一次（Codegen 按形态加守卫）
                            stmt.binding = localKind;
                            stmt.slot = topNextSlot++;
                            env[name] = {localKind, -1, {}, stmtIdx, stmt.slot, false};
                            break;
                        case VarForm::ExternDecl:
                        case VarForm::ExternAssign:
                            throw Error(stmt.location, "extern 只能在函数体内声明");
                        case VarForm::ImportBind:
                            break;   // 已在上方处理
                    }
                };
            // 顶层 init 影子：新建 InitLocal 若本块/真全局同名已绑，记拷贝入来源（test 同 topLookup 口径）
            const auto recordTopShadows = [&](Stmt& owner, int b, int e2, const std::string& seg, int blockId,
                                              const std::string& prefix) {
                if (b < 0) return;
                const std::string scope = scopeKeyOf(fid, seg);
                for (int i = b; i < e2 && i < (int)pf.stmts.size(); ++i) {
                    const Stmt& s2 = pf.stmts[(size_t)i];
                    if ((s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) || s2.varIndex < 0) continue;
                    const VarStmt& vs = pf.variables[(size_t)s2.varIndex];
                    if (vs.binding != VarBinding::InitLocal) continue;
                    const auto bit = blockBound[blockId].find(vs.name);
                    const auto tit = trueCells.find(trueKey(scope, vs.name));
                    if (bit == blockBound[blockId].end() && tit == trueCells.end()) continue;
                    InitShadowInfo info;
                    info.name = vs.name;
                    if (bit != blockBound[blockId].end()) {
                        info.outerKind = bit->second.ref.kind;
                        info.outerScope = bit->second.ref.scope;
                        info.outerFile = bit->second.ref.fileId;
                        info.outerBlock = bit->second.ref.block;
                        info.outerCellName = bit->second.ref.cellName;
                        info.outerRec = bit->second.rec;
                    } else {
                        info.outerKind = VarBinding::TrueGlobal;
                        info.outerScope = scope;
                        info.outerFile = fid;
                        info.outerBlock = -1;
                        info.outerCellName = vs.name;
                        info.outerRec = -1;
                    }
                    info.shadowCellName = prefix + "$" + vs.name;
                    info.shadowRec = s2.varIndex;
                    owner.initShadows.push_back(std::move(info));
                }
            };
            std::function<void(int, NameStateMap&, int, bool)> walkTopOne;
            const std::function<void(int, int, NameStateMap&, int, bool)> walkTopList =
                [&](int b, int e2, NameStateMap& env, int mode, bool initCtx) {
                    // 直接子节点迭代：区间内的嵌套语句由其父语句行走负责，扁平逐个访问会随深度指数重复
                    for (int i = b; i < e2;) {
                        walkTopOne(i, env, mode, initCtx);
                        const int nx = stmtSpanEnd(pf.stmts, i);
                        i = nx > i ? nx : i + 1;
                    }
                };
            walkTopOne = [&](int sidx, NameStateMap& env, int mode, bool initCtx) {
                if (sidx < 0 || sidx >= (int)pf.stmts.size()) return;
                Stmt& s = pf.stmts[(size_t)sidx];
                const auto bindE2 = [&](int ei, NameStateMap& m, int md) {
                    if (ei < 0) return;
                    BindCtx c = makeTopCtx(m, s.segment, s.blockId, md);
                    bindExpr(pf, ei, c);
                };
                switch (s.kind) {
                    case StmtKind::ExprStmt:
                    case StmtKind::PrintStmt:
                    case StmtKind::BindStmt:
                        bindE2(s.expr, env, mode);
                        break;
                    case StmtKind::DestructureStmt: {
                        bindE2(s.expr, env, mode);
                        for (const int ni : s.destructureNames) {
                            BindCtx c = makeTopCtx(env, s.segment, s.blockId, mode);
                            bindTarget(pf, ni, c);
                        }
                        break;
                    }
                    case StmtKind::ReturnStmt:
                        break;
                    case StmtKind::DeleteStmt:
                        bindE2(s.expr, env, mode);
                        break;
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt:
                        if (s.varIndex >= 0) bindOneTopVar(pf.variables[(size_t)s.varIndex], s.varIndex, env, mode, initCtx);
                        break;
                    case StmtKind::IfStmt: {
                        NameStateMap chain;
                        chain.parent = &env;   // 覆盖层链：累积 env 皆子层（原整表拷贝多分支×多局部为平方）
                        int cur = sidx;
                        const int branchMode = mode == 1 ? 1 : 2;
                        for (;;) {
                            Stmt& cs = pf.stmts[(size_t)cur];
                            NameStateMap s2;
                            s2.parent = &chain;
                            if (cs.initBegin >= 0) walkTopList(cs.initBegin, cs.initEnd, s2, 2, true);
                            recordTopShadows(cs, cs.initBegin, cs.initEnd, cs.segment, cs.blockId,
                                             "sh$f" + std::to_string(fid) + "s" + std::to_string(cur));
                            bindE2(cs.cond, s2, 2);
                            { NameStateMap sb; sb.parent = &s2; walkTopList(cs.thenBegin, cs.thenEnd, sb, branchMode, false); }
                            bool chained = false;
                            if (cs.elseBegin >= 0 && cs.elseEnd == cs.elseBegin + 1 &&
                                cs.elseBegin < (int)pf.stmts.size() &&
                                pf.stmts[(size_t)cs.elseBegin].kind == StmtKind::IfStmt) {
                                chain = std::move(s2);
                                cur = cs.elseBegin;
                                chained = true;
                            }
                            if (chained) continue;
                            if (cs.elseBegin >= 0) { NameStateMap sb; sb.parent = &s2; walkTopList(cs.elseBegin, cs.elseEnd, sb, branchMode, false); }
                            break;
                        }
                        break;
                    }
                    case StmtKind::WhileStmt: {
                        NameStateMap s2;
                        s2.parent = &env;   // 覆盖层：init/条件写只进本层，体子 env 再子层（原整表拷贝多循环×多局部为平方）
                        if (s.initBegin >= 0) walkTopList(s.initBegin, s.initEnd, s2, 2, true);
                        recordTopShadows(s, s.initBegin, s.initEnd, s.segment, s.blockId,
                                         "sh$f" + std::to_string(fid) + "s" + std::to_string(sidx));
                        if (!s.rangeVar.empty()) {
                            for (const int ei : s.rangeEnds) bindE2(ei, s2, 2);
                            const int slot = topNextSlot++;
                            s2[s.rangeVar] = {VarBinding::LoopLocal, -1, {}, -1, slot, false};
                            if (s.rangeVarExpr >= 0) {
                                Expr& re = pf.exprs[(size_t)s.rangeVarExpr];
                                re.bindKind = VarBinding::LoopLocal;
                                re.bindParam = slot;
                                re.bindScope = "T";
                            }
                        } else {
                            bindE2(s.cond, s2, 2);
                        }
                        { NameStateMap sb; sb.parent = &s2; walkTopList(s.thenBegin, s.thenEnd, sb, 1, false); }
                        break;
                    }
                    case StmtKind::SwitchStmt: {
                        bindE2(s.expr, env, mode);
                        const int branchMode = mode == 1 ? 1 : 2;
                        for (auto& cs2 : s.cases) {
                            for (const int ei : cs2.exprs) bindE2(ei, env, mode);
                            NameStateMap sb;   // 覆盖层子 env：读回退 env、写只进本层，case 绑定不外泄（原整表拷贝多 case×多局部为平方）
                            sb.parent = &env;
                            walkTopList(cs2.begin, cs2.end, sb, branchMode, false);
                        }
                        break;
                    }
                }
            };

            for (const TopEv& ev : events) {
                ++curSeq;
                if (ev.rank == 1) {   // 顶层语句根：语句内绑定（块变量同口径经 topLookup）
                    NameStateMap env;
                    walkTopOne(ev.idx, env, 0, false);
                    continue;
                }
                if (ev.rank == 2) {
                    const FunctionDecl& fn = pf.functions[(size_t)ev.idx];
                    FuncSnap snap{scopeKeyOf(fid, fn.segment), fid, fn.blockId, curSeq};
                    snaps[((long long)fid << 32) | (unsigned int)ev.idx] = snap;
                    resolveFuncBody(fid, ev.idx, snaps[((long long)fid << 32) | (unsigned int)ev.idx]);
                    continue;
                }
                VarStmt& stmt = pf.variables[(size_t)ev.idx];
                const std::string scope = scopeKeyOf(fid, stmt.segment);
                // 右值先读（单名）：与左值同规则在本块查找/建块变量
                if (stmt.valueKind == VarValueKind::Ref) {
                    if (stmt.valueParts.size() == 1) {
                        const std::string& rname = stmt.valueParts[0];
                        const Binding* mb = file.bindings.find({stmt.segment, rname});
                        if (!(mb != nullptr && !mb->isFunction) &&
                            blockBound[stmt.blockId].count(rname) == 0 &&
                            trueCells.count(trueKey(scope, rname)) == 0 &&
                            scopeFuncMember(scope, rname, false).first >= 0)
                            throw Error(stmt.location, "函数 '" + rname + "' 不能作值");
                        const auto [ref, vrec] = topLookup(stmt.blockId, scope, rname, false, stmt.location);
                        stmt.valueBinding = ref.kind;
                        stmt.valueScope = ref.scope;
                        stmt.valueCellFile = ref.fileId;
                        stmt.valueCellBlock = ref.block;
                        stmt.valueCellName = ref.cellName;
                        stmt.valueImportRec = vrec;
                    } else {
                        deferred.emplace_back(&stmt, fid);
                    }
                }
                if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
                    NameStateMap emptyEnv;
                    BindCtx c = makeTopCtx(emptyEnv, stmt.segment, stmt.blockId, 0);
                    bindExpr(pf, stmt.exprIndex, c);
                }
                if (stmt.form == VarForm::ImportBind) {
                    // 段落顶层 import：整模块已先行导入（Resolve），此处按分类绑入本块/真全局。
                    const ImpClass cls = classifyImport(file, stmt);
                    const std::string effName = stmt.nameImplicit
                        ? (cls.kind == 2 ? stmt.lhsParts.back()
                                         : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                        : stmt.name;
                    stmt.name = effName;
                    if (cls.kind == 2) {
                        // 变量成员：本块绑定指向源单元（掩盖其余成员），存储归源模块
                        ImportBindRec rec;
                        rec.kind = VarBinding::BlockGlobal;
                        rec.scope = cls.scope;
                        rec.member = stmt.lhsParts.back();
                        rec.bindName = effName;
                        rec.seq = curSeq;
                        rec.fid = fid;
                        rec.blockId = stmt.blockId;
                        rec.loc = stmt.location;
                        rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                        const int ridx = (int)importBinds.size();
                        importBinds.push_back(rec);
                        impByBlock[blockKey(fid, stmt.blockId, "")].push_back(ridx);
                        blockBound[stmt.blockId][effName] = {{VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member}, ridx};
                        stmt.binding = VarBinding::BlockGlobal;
                        stmt.cellScope = cls.scope;
                        stmt.cellFile = -1;
                        stmt.cellBlock = -1;
                        stmt.cellName = rec.member;
                        stmt.importRec = ridx;
                    } else if (cls.kind == 1 && stmt.shared) {
                        // ↑([global] shared) import 的模块值：本模块真全局单元，全模块唯一
                        declareTrueGlobal(stmt, scope, cls.identity, true);
                        topModuleNames.insert(stmt.segment + '\x1f' + effName);
                    } else if (cls.kind == 1) {
                        // 普通/global 模块值导入：本块变量占位（点分读写走段落 bindings 定源）；shared 不在此
                        topModuleNames.insert(stmt.segment + '\x1f' + effName);
                        const auto [ref, lrec] = topLookup(stmt.blockId, scope, effName, stmt.exported, stmt.location);
                        stmt.binding = ref.kind;
                        stmt.cellScope = ref.scope;
                        stmt.cellFile = ref.fileId;
                        stmt.cellBlock = ref.block;
                        stmt.cellName = ref.cellName;
                        stmt.importRec = lrec;
                    } else {
                        stmt.binding = VarBinding::Unresolved;  // 单个函数导入
                    }
                    continue;
                }
                if (stmt.lhsParts.size() > 1) {
                    if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                        deferred.emplace_back(&stmt, fid);
                    continue;
                }
                const std::string& name = stmt.name;
                if (stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size()) {
                    // address(getaddress(目标))：段落顶层绑定直指目标格，不另建块格（第 8 篇）
                    const Expr& te = pf.exprs[(size_t)stmt.addrTargetExpr];
                    bool addrHandled = false;
                    int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
                    if (!stmt.addrEscaped && !stmt.addrDeadInit && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                        litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
                    }
                    else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                                (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                                te.args[0] < (int)pf.exprs.size()) {
                        // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                        const Expr& ae = pf.exprs[(size_t)te.args[0]];
                        if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                            litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                        }
                    }
                    if (litText != nullptr) {
                        stmt.binding = VarBinding::LiteralGlobal;
                        stmt.cellScope = "LIT";
                        stmt.cellFile = fid;
                        stmt.cellBlock = -1;
                        stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                        stmt.importRec = -1;
                        blockBound[stmt.blockId][name] =
                            {{VarBinding::LiteralGlobal, fid, -1, "LIT", stmt.cellName}, -1};
                        addrHandled = true;
                    } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                               te.bindKind != VarBinding::Unresolved &&
                               (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal ||
                                te.bindKind == VarBinding::LiteralGlobal)) {
                        stmt.binding = te.bindKind;
                        stmt.cellScope = te.bindScope;
                        stmt.cellFile = te.bindFile;
                        stmt.cellBlock = te.bindBlock;
                        stmt.cellName = te.bindCellName;
                        stmt.importRec = te.bindRec;
                        blockBound[stmt.blockId][name] =
                            {{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName}, te.bindRec};
                        addrHandled = true;
                    }
                    if (addrHandled) { stmt.addrAliased = true; continue; }
                }
                switch (stmt.form) {
                    case VarForm::ColonEq:  // := 只提供 shared：段落顶层无 global 时仍是真全局声明（无 global 关键字，函数内无访问权限）
                        declareTrueGlobal(stmt, scope, "", false);
                        break;
                    case VarForm::GlobalSemi:
                    case VarForm::GlobalAssign:
                        // 带 shared（global shared a=v）或带 :=（global a:=v）时真全局；
                        // 只写普通 global（无 shared、无 :=）只是本块变量的显式声明。
                        if (stmt.shared || stmt.colonEq) {
                            declareTrueGlobal(stmt, scope, "", true);
                        } else {
                            const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, stmt.exported, stmt.location);
                            stmt.binding = ref.kind;
                            stmt.cellScope = ref.scope;
                            stmt.cellFile = ref.fileId;
                            stmt.cellBlock = ref.block;
                            stmt.cellName = ref.cellName;
                            stmt.importRec = lrec;
                            // 纯 global 声明：本块变量自此对函数有访问权限（真全局同理，topLookup 已命中其格时）
                            if (stmt.binding == VarBinding::TrueGlobal) {
                                TrueCell& tc = trueCells[trueKey(scope, name)];
                                if (tc.globalSeq < 0) tc.globalSeq = curSeq;
                            } else if (stmt.binding == VarBinding::BlockGlobal) {
                                BlockCell& bc = blockCells[blockKey(fid, stmt.blockId, name)];
                                if (bc.globalSeq < 0) bc.globalSeq = curSeq;
                            }
                        }
                        break;
                    case VarForm::DeclSemi:
                    case VarForm::Assign: {
                        if (stmt.weak && stmt.form == VarForm::Assign && stmt.valueKind == VarValueKind::Ref &&
                            (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)) {
                            // 弱名不建自己的块格：blockBound 中直接指向目标格，后续读写与目标同格。
                            stmt.binding = stmt.valueBinding;
                            stmt.cellScope = stmt.valueScope;
                            stmt.cellFile = stmt.valueCellFile;
                            stmt.cellBlock = stmt.valueCellBlock;
                            stmt.cellName = stmt.valueCellName;
                            stmt.importRec = stmt.valueImportRec;
                            blockBound[stmt.blockId][name] =
                                {{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock, stmt.valueScope, stmt.valueCellName},
                                 stmt.valueImportRec};
                            break;
                        }
                        const auto [ref, lrec] = topLookup(stmt.blockId, scope, name, stmt.exported, stmt.location);
                        stmt.binding = ref.kind;
                        stmt.cellScope = ref.scope;
                        stmt.cellFile = ref.fileId;
                        stmt.cellBlock = ref.block;
                        stmt.cellName = ref.cellName;
                        stmt.importRec = lrec;
                        break;
                    }
                    case VarForm::ExternDecl:
                    case VarForm::ExternAssign:
                        throw Error(stmt.location, "extern 只能在函数体内声明");
                    case VarForm::ImportBind:
                        break;  // 已在上方预处理
                }
            }
        }

        // ---- 导出同名唯一（第二遍前）：同作用域两个导出的块变量报错 ----
        std::map<std::string, std::vector<std::pair<Location, std::string>>> exportedBlocks;  // scope\1fname -> [(导出位置, 名)]
        {
            for (const auto& [key, cell] : blockCells) {
                if (!cell.exported) continue;
                const size_t p2 = key.rfind('\x1f');
                const std::string name = key.substr(p2 + 1);
                exportedBlocks[trueKey(cell.scope, name)].push_back({cell.exportLoc, name});
            }
            for (auto& [key, locs] : exportedBlocks) {
                if (locs.size() < 2) continue;
                std::sort(locs.begin(), locs.end(), [](const auto& a, const auto& b) {
                    if (a.first.file != b.first.file) return a.first.file < b.first.file;
                    if (a.first.line != b.first.line) return a.first.line < b.first.line;
                    return a.first.col < b.first.col;
                });
                throw Error(locs[1].first, "变量 '" + locs[1].second + "' 有两个导出的模块代码块全局变量");
            }
        }
        // 导出块变量索引：scope\x1fname -> (fid, blockId)（唯一性已查）
        std::unordered_map<std::string, std::pair<int, int>> exportedBlockIdx;
        for (const auto& [key, cell] : blockCells) {
            if (!cell.exported) continue;
            const size_t p2 = key.rfind('\x1f');
            const size_t p1 = key.find('\x1f');
            const std::string name = key.substr(p2 + 1);
            exportedBlockIdx[trueKey(cell.scope, name)] = {std::stoi(key.substr(0, p1)), std::stoi(key.substr(p1 + 1, p2 - p1 - 1))};
        }

        // ---- 第二遍：点分路径（限定模块的读/写落到导出单元）----
        const auto scopeDisplay = [&](const std::string& scope) {
            if (scope.rfind("@f", 0) == 0) {
                const int tfid = std::stoi(scope.substr(2));
                if (tfid >= 0 && tfid < (int)filePaths_.size()) return filePaths_[(size_t)tfid].stem().string();
            }
            return scope;
        };
        struct ExpVarInfo { CellRef ref; int locIdx = -1; };
        // 再导出面位置驻留池：FaceEntry/ExpVarInfo 只存下标，条目拷贝不复制 Location 字符串
        std::vector<Location> faceLocs;
        std::unordered_map<std::string, int> faceLocIdx;
        const auto internFaceLoc = [&](const Location& loc) -> int {
            std::string key = loc.file + '\x1f' + std::to_string(loc.line) + '\x1f' + std::to_string(loc.col);
            const auto it = faceLocIdx.find(key);
            if (it != faceLocIdx.end()) return it->second;
            const int idx = (int)faceLocs.size();
            faceLocs.push_back(loc);
            faceLocIdx.emplace(std::move(key), idx);
            return idx;
        };
        std::unordered_map<std::string, ExpVarInfo> reexportedVarIdx;  // scope\x1fname -> 源单元（↑ 再导出摊入）
        // 由点分路径（末段为变量名）定目标作用域；throwOnError=false 时失败返回空串（供 import 检查试探）
        const auto dottedScope = [&](ResolvedFile& file, const std::string& stmtSegment,
                                     const std::vector<std::string>& parts, const Location& loc, bool throwOnError,
                                     int enclosingFunc = -1) -> std::string {
            const std::vector<std::string> modParts(parts.begin(), parts.end() - 1);
            const std::vector<std::string> mid(parts.begin() + 1, parts.end() - 1);
            const Binding* binding = file.bindings.find({stmtSegment, parts[0]});
            Binding funcBind;
            bool hasFuncBind = false;
            if (!binding && enclosingFunc >= 0) {
                // 函数体内 import 的模块绑定只在所在函数（含其嵌套后代）有效：沿外层链查 funcBindings
                for (int anc = enclosingFunc; anc >= 0 && anc < (int)file.parsed.functions.size();) {
                    const auto fit = file.funcBindings.find({anc, parts[0]});
                    if (fit != file.funcBindings.end()) { funcBind = fit->second; hasFuncBind = true; break; }
                    anc = file.parsed.functions[(size_t)anc].parentFunc;
                }
                if (hasFuncBind) binding = &funcBind;
            }
            const auto failWith = [&](const std::string& msg) -> std::string {
                if (throwOnError) throw Error(loc, msg);
                return {};
            };
            if (binding && binding->isFunction)
                return failWith("'" + parts[0] + "' 是函数，不能接变量路径");
            if (binding && binding->named) {
                std::vector<std::string> globalParts = splitDotted(named_.fullName(binding->nodeIndex));
                globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                if (named_.lookup(globalParts) < 0) {
                    // ↑别名再导出的虚作用域（<段落>.<别名>[.子段]）不在登记树中：面上已有该变量时放行
                    const std::string joined = joinParts(globalParts, globalParts.size());
                    if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                    return failWith("模块 '" + parts[0] + "' 中没有 '" + (mid.empty() ? std::string{} : mid.back() + ".") + parts.back() + "'");
                }
                if (throwOnError) validatePublicChain(globalParts, loc, stmtSegment);
                return joinParts(globalParts, globalParts.size());
            }
            if (binding) {  // 文件模块：只允许直达该文件顶层变量（段落须整名 import）
                if (!mid.empty())
                    return failWith("模块 '" + parts[0] + "' 中没有公有的 '" + mid.back() + "'");
                return "@f" + std::to_string(binding->fileId);
            }
            // 变量成员导入登记直达（import p.a 后 print p.a）：成员导入不建模块绑定，查登记表定源作用域
            {
                const auto mit = file.memberVarScopes.find({stmtSegment, joinParts(parts, parts.size())});
                if (mit != file.memberVarScopes.end()) return mit->second;
            }
            // 函数成员导入过的点分路径作值读（import p.面积 后 print p.面积）：成员确已导入、只是函数不能作值
            if (const Binding* mb = file.bindings.find({stmtSegment, parts.back()});
                mb && mb->isFunction && mb->fileId >= 0 && mb->funcIndex >= 0) {
                const FunctionDecl& tf = resolvedFiles.at(filePaths_[(size_t)mb->fileId]).parsed.functions[(size_t)mb->funcIndex];
                const std::string modJoined = joinParts(std::vector<std::string>(parts.begin(), parts.end() - 1), parts.size() - 1);
                const bool belongs = tf.segment == modJoined ||
                    (tf.segment.empty() && parts.size() == 2 &&
                     resolvedFiles.at(filePaths_[(size_t)mb->fileId]).parsed.stem == parts[0]);
                if (belongs)
                    return failWith("'" + parts.back() + "' 是函数，不能作值（调用请写 " + joinParts(parts, parts.size()) + "()）");
            }
            if (!stmtSegment.empty()) {
                // 目标模块即本段落或其后代段落（段内子模块）时免 import（与函数限定调用同口径）
                const std::vector<std::string> segParts = splitDotted(stmtSegment);
                bool ownChain = modParts.size() >= segParts.size();
                for (size_t i = 0; ownChain && i < segParts.size(); ++i) ownChain = modParts[i] == segParts[i];
                if (ownChain && named_.lookup(modParts) >= 0) return joinParts(modParts, modParts.size());
            }
            if (!stmtSegment.empty()) {  // 无绑定：段内子模块短路径免 import（与函数限定调用同口径）
                std::vector<std::string> asLocal = splitDotted(stmtSegment);
                asLocal.insert(asLocal.end(), modParts.begin(), modParts.end());
                if (named_.lookup(asLocal) >= 0) return joinParts(asLocal, asLocal.size());
                const std::string joined = joinParts(asLocal, asLocal.size());
                if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量（先 import " + parts[0] + " 导入整个模块，或 import " + joinParts(parts, parts.size()) + " 导入该变量）");
            }
            return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量（先 import " + parts[0] + " 导入整个模块，或 import " + joinParts(parts, parts.size()) + " 导入该变量）");
        };
        // ---- ↑ 再导出变量面展开：目标模块导出变量扁平进登记段落（alias 走 <段落>.<别名> 前缀作用域）----
        {
            bool anyRec = false;
            for (const std::filesystem::path& fp : filePaths_)
                if (!resolvedFiles.at(fp).reexports.empty()) { anyRec = true; break; }
            if (anyRec) {
                // 各作用域自有导出变量（真全局优先于块变量在 exportedCell 判定，此处只枚举）
                std::unordered_map<std::string, std::vector<std::pair<std::string, CellRef>>> ownVarsByScope;
                for (const auto& [key, cell] : trueCells) {
                    if (!cell.exported) continue;
                    const size_t sep = key.find('\x1f');
                    ownVarsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1),
                        CellRef{VarBinding::TrueGlobal, cell.fileId, -1, key.substr(0, sep), key.substr(sep + 1)});
                }
                for (const auto& [key, pr] : exportedBlockIdx) {
                    const size_t sep = key.find('\x1f');
                    ownVarsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1),
                        CellRef{VarBinding::BlockGlobal, pr.first, pr.second, key.substr(0, sep), key.substr(sep + 1)});
                }
                std::unordered_map<std::string, std::vector<const ReexportRec*>> recsByDest;
                std::vector<const ReexportRec*> allRecs;
                // 再导出登记的作用域串预计算一次（展开逐边重算命名全名在深链上为平方级重复）。
                std::unordered_map<const ReexportRec*, std::string> recTargetScopeOf;
                std::unordered_map<const ReexportRec*, std::string> recDestScopeOf;
                for (const std::filesystem::path& fp : filePaths_) {
                    for (const ReexportRec& rec : resolvedFiles.at(fp).reexports) {
                        allRecs.push_back(&rec);
                        const std::string destScope = reexportDestScope(rec);
                        recDestScopeOf.emplace(&rec, destScope);
                        recTargetScopeOf.emplace(&rec, reexportTargetScope(rec, named_));
                        recsByDest[destScope].push_back(&rec);
                    }
                }
                // 直接子段落表：父段 -> (子段名, 子段全名)。
                std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> childrenOf;
                childrenOf.reserve(ownVarsByScope.size() * 2 + 1);
                for (const auto& kv : ownVarsByScope) {
                    const std::string& scope = kv.first;
                    const size_t dot = scope.rfind('.');
                    if (dot == std::string::npos) continue;
                    childrenOf[scope.substr(0, dot)].emplace_back(scope.substr(dot + 1), scope);
                }
                std::unordered_map<std::string, int> srcNodeCache;
                const auto srcNodeOf = [&](const std::string& scope) {
                    const auto it = srcNodeCache.find(scope);
                    if (it != srcNodeCache.end()) return it->second;
                    const int node = named_.lookup(splitDotted(scope));
                    srcNodeCache.emplace(scope, node);
                    return node;
                };
                using Face = std::vector<FaceEntry>;
                std::unordered_map<std::string, Face> faceCache;
                faceCache.reserve(allRecs.size() * 2 + 16);
                std::unordered_map<std::string, Face> faceFilteredCache;  // 键=作用域\x1f成员名
                faceFilteredCache.reserve(allRecs.size() * 2 + 16);
                std::unordered_set<std::string> faceInProgress;
                long long faceCacheTotal = 0;  // 两备忘表条目总量（超限整表淘汰，纯备忘语义不变）
                // Own 条目按作用域备忘（每作用域只建一次）+ (作用域,名) 索引（过滤面自身条目 O(1)）
                std::unordered_map<std::string, Face> ownFaceCache;
                std::unordered_map<std::string, FaceEntry> ownEntryIndex;
                for (const auto& [scope, vars] : ownVarsByScope)
                    for (const auto& [nm, ref] : vars)
                        ownEntryIndex.emplace(scope + '\x1f' + nm, FaceEntry{nm, ref, -1, true});
                const auto ownFaceOf = [&](const std::string& scope) -> const Face& {
                    const auto it = ownFaceCache.find(scope);
                    if (it != ownFaceCache.end()) return it->second;
                    Face face;
                    const auto oit = ownVarsByScope.find(scope);
                    if (oit != ownVarsByScope.end())
                        for (const auto& [nm, ref] : oit->second)
                            face.push_back(FaceEntry{nm, ref, -1, true});
                    return ownFaceCache.emplace(scope, std::move(face)).first->second;
                };
                const auto ownEntriesOf = [&](const std::string& scope, Face& out) {
                    for (const FaceEntry& e : ownFaceOf(scope)) out.push_back(e);
                };
                // appendContrib 定义于 FaceFrame 之后：接受帧引用增量维护 seen
                // 面求值迭代化（显式栈）：与旧递归版 faceFull/faceFiltered 逐项等价——条目顺序
                // （Own→子段摊平→各 rec 贡献）、环命中污染传播、未污染结果才入缓存、建面期同源
                // 去重（appendContrib）。递归版深度即再导出链深，万级深度默认栈即溢出段错误。
                struct FaceFrame {
                    std::string scope;
                    std::string member;   // 全面时为空
                    bool full = false;
                    Face out;
                    bool tainted = false;
                    std::vector<std::pair<std::string, std::string>> kids;  // 已导出直接子段（子名,子全名），仅全面构建
                    size_t kidIdx = 0;
                    bool recsLoaded = false;
                    const std::vector<const ReexportRec*>* recs = nullptr;
                    size_t recIdx = 0;
                    int pendKind = 0;     // 待并入子结果的类别：0 无 1 子段摊平 2 rec 贡献
                    std::string pendChild;
                    Location pendLoc;
                    std::unordered_set<FaceKey, FaceKeyHash> seen;  // 已并入 out 的条目键（增量维护）
                    bool seenReady = true;   // seen 是否与 out 同步（空表快路径并入后失效，下次并入前重建）
                    bool isRoot = false;     // evalFace 根帧：仅根帧结果入缓存（中间层全保留使总量 O(链深×面宽)）
                };
                // contrib 并入帧 out：空 out 快路径整表并入（各 Face 内部已去重）；seen 失效时先从 out 重建
                const auto appendContrib = [&](FaceFrame& fr, Face& contrib, const Location& recLoc) {
                    Face& out = fr.out;
                    const int locIdx = internFaceLoc(recLoc);
                    if (out.empty()) {
                        for (auto& e : contrib) {
                            if (e.own) { e.own = false; e.viaIdx = locIdx; }
                            out.push_back(std::move(e));
                        }
                        fr.seenReady = false;
                        return;
                    }
                    if (!fr.seenReady) {
                        fr.seen.clear();
                        fr.seen.reserve(out.size() + contrib.size());
                        for (const FaceEntry& e : out) fr.seen.insert(faceKeyOf(e));
                        fr.seenReady = true;
                    }
                    for (auto& e : contrib) {
                        if (!fr.seen.insert(faceKeyOf(e)).second) continue;
                        if (e.own) { e.own = false; e.viaIdx = locIdx; }
                        out.push_back(std::move(e));
                    }
                };
                const auto evalFace = [&](bool full, const std::string& scope, const std::string& member,
                                          bool& taintedOut) -> Face {
                    if (full) {
                        const auto it = faceCache.find(scope);
                        if (it != faceCache.end()) { taintedOut = false; return it->second; }
                    } else {
                        const auto it = faceFilteredCache.find(scope + '\x1f' + member);
                        if (it != faceFilteredCache.end()) { taintedOut = false; return it->second; }
                    }
                    const std::string rootKey = full ? scope + '\x1f' : scope + '\x1f' + member;
                    if (faceInProgress.count(rootKey)) { taintedOut = true; return Face{}; }
                    std::vector<FaceFrame> stack;
                    const auto pushFrame = [&](bool fFull, const std::string& fScope, const std::string& fMember, bool isRoot) {
                        FaceFrame fr;
                        fr.scope = fScope;
                        fr.member = fFull ? std::string{} : fMember;
                        fr.full = fFull;
                        fr.isRoot = isRoot;
                        faceInProgress.insert(fFull ? fScope + '\x1f' : fScope + '\x1f' + fMember);
                        if (fFull) {
                            ownEntriesOf(fScope, fr.out);
                            fr.seen.reserve(fr.out.size() + 16);
                            for (const FaceEntry& e : fr.out) fr.seen.insert(faceKeyOf(e));
                            // 子模块摊平：已导出直接子段落的面带 <子段名>. 前缀并入（名单预筛，顺序不变）
                            if (!fScope.empty() && fScope[0] != '@') {
                                const int srcNode = srcNodeOf(fScope);
                                if (srcNode >= 0) {
                                    const auto cit = childrenOf.find(fScope);
                                    if (cit != childrenOf.end())
                                        for (const auto& [childName, childScope] : cit->second) {
                                            const NamedChild* edge = named_.childEdge(srcNode, childName);
                                            if (edge && edge->exported)
                                                fr.kids.emplace_back(childName, childScope);
                                        }
                                }
                            }
                        } else {
                            const auto oit = ownEntryIndex.find(fScope + '\x1f' + fMember);
                            if (oit != ownEntryIndex.end()) {
                                fr.out.push_back(oit->second);
                                fr.seen.insert(faceKeyOf(oit->second));
                            }
                        }
                        stack.push_back(std::move(fr));
                    };
                    // 子请求即时解析：入缓存→拷贝结果（未污染）；环命中→空+污染；否则返回 false 须入栈。
                    Face subResult;
                    bool subTainted = false;
                    const auto trySub = [&](bool sFull, const std::string& sScope, const std::string& sMember) -> bool {
                        subResult.clear();
                        subTainted = false;
                        if (sFull) {
                            const auto it = faceCache.find(sScope);
                            if (it != faceCache.end()) { subResult = it->second; return true; }
                            if (faceInProgress.count(sScope + '\x1f')) { subTainted = true; return true; }
                        } else {
                            const std::string k = sScope + '\x1f' + sMember;
                            const auto it = faceFilteredCache.find(k);
                            if (it != faceFilteredCache.end()) { subResult = it->second; return true; }
                            if (faceInProgress.count(k)) { subTainted = true; return true; }
                        }
                        return false;
                    };
                    pushFrame(full, scope, member, true);
                    while (!stack.empty()) {
                        FaceFrame& fr = stack.back();
                        bool pushed = false;
                        if (fr.full) {
                            while (fr.kidIdx < fr.kids.size()) {
                                const std::string childName = fr.kids[fr.kidIdx].first;
                                const std::string childScope = fr.kids[fr.kidIdx].second;
                                ++fr.kidIdx;
                                if (trySub(true, childScope, {})) {
                                    if (subTainted) fr.tainted = true;
                                    for (auto& e : subResult) {
                                        e.rel = childName + '.' + e.rel;
                                        if (fr.seenReady) fr.seen.insert(faceKeyOf(e));
                                        fr.out.push_back(std::move(e));
                                    }
                                    continue;
                                }
                                fr.pendKind = 1;
                                fr.pendChild = childName;
                                pushFrame(true, childScope, {}, false);
                                pushed = true;
                                break;
                            }
                            if (pushed) continue;
                        }
                        if (!fr.recsLoaded) {
                            fr.recsLoaded = true;
                            const auto dit = recsByDest.find(fr.scope);
                            if (dit != recsByDest.end()) fr.recs = &dit->second;
                        }
                        if (fr.recs != nullptr) {
                            while (fr.recIdx < fr.recs->size()) {
                                const ReexportRec* r2 = (*fr.recs)[fr.recIdx++];
                                const std::string& target2 = recTargetScopeOf.at(r2);
                                if (target2.empty()) continue;
                                const bool sFull = r2->member.empty();
                                if (trySub(sFull, target2, r2->member)) {
                                    if (subTainted) fr.tainted = true;
                                    appendContrib(fr, subResult, r2->location);
                                    continue;
                                }
                                fr.pendKind = 2;
                                fr.pendLoc = r2->location;
                                pushFrame(sFull, target2, r2->member, false);
                                pushed = true;
                                break;
                            }
                            if (pushed) continue;
                        }
                        // 帧完成：出在途集、未污染入缓存；结果并入父帧待并入点（或作根结果返回）
                        const bool fFull = fr.full;
                        const std::string fKey = fFull ? fr.scope + '\x1f' : fr.scope + '\x1f' + fr.member;
                        const std::string fScope = fr.scope;
                        const bool fTainted = fr.tainted;
                        const bool fRoot = fr.isRoot;
                        Face result = std::move(fr.out);
                        stack.pop_back();
                        faceInProgress.erase(fKey);
                        if (!fTainted && fRoot) {
                            faceCacheTotal += (long long)result.size();
                            if (fFull) faceCache.emplace(fScope, result);
                            else faceFilteredCache.emplace(fKey, result);
                        }
                        if (stack.empty()) { taintedOut = fTainted; return result; }
                        FaceFrame& parent = stack.back();
                        if (fTainted) parent.tainted = true;
                        if (parent.pendKind == 1) {
                            for (auto& e : result) {
                                e.rel = parent.pendChild + '.' + e.rel;
                                if (parent.seenReady) parent.seen.insert(faceKeyOf(e));
                                parent.out.push_back(std::move(e));
                            }
                        } else {
                            appendContrib(parent, result, parent.pendLoc);
                        }
                        parent.pendKind = 0;
                    }
                    taintedOut = false;
                    return Face{};  // 不可达：根帧完成即返回
                };
                const auto faceFullCached = [&](const std::string& scope, bool& tainted) -> Face {
                    return evalFace(true, scope, {}, tainted);
                };
                const auto faceFiltered = [&](const std::string& scope, const std::string& member, bool& tainted) -> Face {
                    return evalFace(false, scope, member, tainted);
                };
                // 面应用：相对名拆为 (dest 子路径, 叶名) 逐条插入，判定逻辑与旧展开逐项一致。
                const auto applyFace = [&](const std::string& dest, const Face& face, const Location& applyVia) {
                    for (const FaceEntry& e : face) {
                        std::string ins = dest;
                        std::string leaf = e.rel;
                        const size_t dot = e.rel.rfind('.');
                        if (dot != std::string::npos) {
                            ins = dest + '.' + e.rel.substr(0, dot);
                            leaf = e.rel.substr(dot + 1);
                        }
                        const Location& via = e.own ? applyVia : faceLocs[(size_t)e.viaIdx];
                        const CellRef& ref = e.ref;
                        const std::string key = trueKey(ins, leaf);
                        const auto tit = trueCells.find(key);
                        if (tit != trueCells.end() && tit->second.exported) continue;  // 自有真全局优先
                        const auto bit = exportedBlockIdx.find(key);
                        if (bit != exportedBlockIdx.end()) {
                            if (ref.kind == VarBinding::BlockGlobal && ref.fileId == bit->second.first &&
                                ref.block == bit->second.second) continue;  // 同格已在面内（跨文件同段合并）
                            throw Error(via, "变量 '" + leaf + "' 在模块 '" + scopeDisplay(ins) +
                                                    "' 中有冲突的导出（再导出与本模块导出的块变量同名）");
                        }
                        const auto rit = reexportedVarIdx.find(key);
                        if (rit != reexportedVarIdx.end()) {
                            const CellRef& ex = rit->second.ref;
                            if (ex.kind == ref.kind && ex.fileId == ref.fileId && ex.block == ref.block &&
                                ex.cellName == ref.cellName) continue;  // 菱形同源只一份
                            throw Error(via, "变量 '" + leaf + "' 在模块 '" + scopeDisplay(ins) +
                                                    "' 中有冲突的再导出（此前在 " + describeLocation(faceLocs[(size_t)rit->second.locIdx]) + "）");
                        }
                        reexportedVarIdx.emplace(key, ExpVarInfo{ref, e.own ? internFaceLoc(applyVia) : e.viaIdx});
                    }
                };
                for (const ReexportRec* rec : allRecs) {
                    const std::string& target = recTargetScopeOf.at(rec);
                    if (target.empty()) continue;
                    bool tainted = false;
                    Face face = rec->member.empty() ? faceFullCached(target, tainted)
                                                    : faceFiltered(target, rec->member, tainted);
                    const bool found = !face.empty();  // 单成员面非空 ⇔ 旧 expandVars found（见上方注）
                    applyFace(recDestScopeOf.at(rec), face, rec->location);
                    if (faceCacheTotal > 2000000) {  // 面备忘超限整表淘汰（miss 重算，语义不变）
                        faceCache.clear();
                        faceFilteredCache.clear();
                        faceCacheTotal = 0;
                    }
                    if (!rec->member.empty() && !found) {
                        // 单成员再导出既无导出变量也无同作用域导出函数 -> 报错；传递层函数成员
                        // （目标经其自身 ↑import 再导出该函数、自身文件无声明）由 Resolve 定性时
                        // 已沿链查实并记入备忘（reexportMemberMemo_ 函数类），命中同样放行——
                        // 此前面仅查自身文件，函数成员再导出链第二跳即被误杀（变量链无此问题，
                        // 因变量面 faceFiltered 本身沿链求值）。
                        bool funcFound = scopeFuncMember(target, rec->member, true).first >= 0;
                        if (!funcFound) {
                            std::pair<int, int> memoOut;
                            funcFound = reexportMemberMemoHit(target, rec->member, true, memoOut);
                        }
                        if (!funcFound) {
                            throw Error(rec->location, "模块 '" + scopeDisplay(target) + "' 中没有公有的 '" + rec->member + "'，不能导入");
                        }
                    }
                }
            }
        }
        const auto exportedCell = [&](const std::string& scope, const std::string& name, const Location& loc) -> CellRef {
            const auto tit = trueCells.find(trueKey(scope, name));
            if (tit != trueCells.end() && tit->second.exported)  // 真全局与块变量都导出时认真全局
                return {VarBinding::TrueGlobal, tit->second.fileId, -1, scope, name};
            const auto rit = reexportedVarIdx.find(trueKey(scope, name));
            if (rit != reexportedVarIdx.end())  // ↑ 再导出摊入的变量：存储归源模块
                return rit->second.ref;
            const auto bit = exportedBlockIdx.find(trueKey(scope, name));
            if (bit != exportedBlockIdx.end())
                return {VarBinding::BlockGlobal, bit->second.first, bit->second.second, scope, name};
            throw Error(loc, "模块 '" + scopeDisplay(scope) + "' 中没有导出的变量 '" + name + "'");
        };
        // import 变量成员第二遍落格：先整模块导入已完成，此处把登记的绑定指向源导出单元并回填各语句
        for (auto& rec : importBinds) {
            rec.ref = exportedCell(rec.scope, rec.member, rec.loc);
            rec.filled = true;
        }
        for (const std::filesystem::path& fp : filePaths_) {
            ParsedFile& pf = resolvedFiles.at(fp).parsed;
            for (VarStmt& stmt : pf.variables) {
                if (stmt.importRec >= 0 && stmt.importRec < (int)importBinds.size()) {
                    const CellRef& ref = importBinds[(size_t)stmt.importRec].ref;
                    stmt.binding = ref.kind;
                    stmt.cellScope = ref.scope;
                    stmt.cellFile = ref.fileId;
                    stmt.cellBlock = ref.block;
                    stmt.cellName = ref.cellName;
                }
                if (stmt.valueImportRec >= 0 && stmt.valueImportRec < (int)importBinds.size()) {
                    const CellRef& ref = importBinds[(size_t)stmt.valueImportRec].ref;
                    stmt.valueBinding = ref.kind;
                    stmt.valueScope = ref.scope;
                    stmt.valueCellFile = ref.fileId;
                    stmt.valueCellBlock = ref.block;
                    stmt.valueCellName = ref.cellName;
                }
            }
        }
        // 表达式层导入绑定回填（bindRec>=0 者：源单元文件/块在第二遍落格后方知）
        for (const std::filesystem::path& fp : filePaths_) {
            ParsedFile& pf = resolvedFiles.at(fp).parsed;
            for (Expr& e : pf.exprs) {
                if (e.bindRec >= 0 && e.bindRec < (int)importBinds.size()) {
                    const CellRef& ref = importBinds[(size_t)e.bindRec].ref;
                    e.bindKind = ref.kind;
                    e.bindScope = ref.scope;
                    e.bindFile = ref.fileId;
                    e.bindBlock = ref.block;
                    e.bindCellName = ref.cellName;
                }
            }
        }
        // init 影子来源回填（导入记录落格后补 outerFile/Block）
        for (const std::filesystem::path& fp : filePaths_) {
            ParsedFile& pf = resolvedFiles.at(fp).parsed;
            for (Stmt& st2 : pf.stmts)
                for (InitShadowInfo& info : st2.initShadows)
                    if (info.outerRec >= 0 && info.outerRec < (int)importBinds.size() &&
                        (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)) {
                        const CellRef& ref = importBinds[(size_t)info.outerRec].ref;
                        info.outerScope = ref.scope;
                        info.outerFile = ref.fileId;
                        info.outerBlock = ref.block;
                        info.outerCellName = ref.cellName;
                    }
        }
        for (auto& [stmt, fid] : deferred) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
            if (stmt->valueKind == VarValueKind::Ref && stmt->valueParts.size() > 1) {
                const std::string scope = dottedScope(file, stmt->segment, stmt->valueParts, stmt->location, true, stmt->enclosingFunc);
                const CellRef ref = exportedCell(scope, stmt->valueParts.back(), stmt->location);
                stmt->valueBinding = ref.kind;
                stmt->valueScope = ref.scope;  // 单元作用域（再导出时为源作用域，符号据此）
                stmt->valueCellFile = ref.fileId;
                stmt->valueCellBlock = ref.block;
                stmt->valueCellName = ref.cellName;
            }
            if (stmt->lhsParts.size() > 1 && stmt->form != VarForm::ImportBind) {
                const std::string scope = dottedScope(file, stmt->segment, stmt->lhsParts, stmt->location, true, stmt->enclosingFunc);
                const CellRef ref = exportedCell(scope, stmt->name, stmt->location);
                stmt->binding = ref.kind;
                stmt->cellScope = ref.scope;
                stmt->cellFile = ref.fileId;
                stmt->cellBlock = ref.block;
                stmt->cellName = ref.cellName;
            }
        }

        // ---- 表达式层点分路径第二遍落格（与 deferred 变量语句同口径）----
        for (const auto& dd : deferredDotted) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)dd.fid]);
            ParsedFile& pf = file.parsed;
            if (dd.exprIdx < 0 || dd.exprIdx >= (int)pf.exprs.size() || dd.parts.empty()) continue;
            Expr& e = pf.exprs[(size_t)dd.exprIdx];
            const std::string scope = dottedScope(file, e.seg, dd.parts, e.location, true, dd.encFunc);
            const CellRef ref = exportedCell(scope, dd.parts.back(), e.location);
            e.bindKind = ref.kind;
            e.bindScope = ref.scope;
            e.bindFile = ref.fileId;
            e.bindBlock = ref.block;
            e.bindCellName = ref.cellName;
        }

        // ---- 依赖模块变量的函数禁单独 import（传递依赖沿已解析调用图）----
        {
            const int fileCount = (int)filePaths_.size();
            std::vector<size_t> funcBase((size_t)fileCount + 1, 0);
            for (int fid = 0; fid < fileCount; ++fid)
                funcBase[(size_t)fid + 1] = funcBase[(size_t)fid] + resolvedFiles.at(filePaths_[(size_t)fid]).parsed.functions.size();
            const size_t totalFuncs = funcBase.back();
            std::vector<char> dep(totalFuncs, 0);
            std::vector<std::vector<int>> callers(totalFuncs);
            const auto nodeOf = [&](int fid, int fi) { return (int)(funcBase[(size_t)fid] + (size_t)fi); };
            for (int fid = 0; fid < fileCount; ++fid) {
                const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (const VarStmt& stmt : pf.variables) {
                    if (stmt.enclosingFunc < 0) continue;
                    if (stmt.binding == VarBinding::BlockGlobal || stmt.binding == VarBinding::TrueGlobal ||
                        stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)
                        dep[(size_t)nodeOf(fid, stmt.enclosingFunc)] = 1;
                }
                for (const CallSite& call : pf.calls) {
                    if (call.enclosingFunc < 0 || call.targetFunc < 0) continue;
                    callers[(size_t)nodeOf(call.targetFile, call.targetFunc)].push_back(nodeOf(fid, call.enclosingFunc));
                }
            }
            std::queue<int> work;
            for (size_t i = 0; i < totalFuncs; ++i) if (dep[i]) work.push((int)i);
            while (!work.empty()) {
                const int cur = work.front(); work.pop();
                for (const int caller : callers[(size_t)cur]) {
                    if (!dep[(size_t)caller]) { dep[(size_t)caller] = 1; work.push(caller); }
                }
            }
            const auto dependsOnVars = [&](int fid, int fi) {
                return fi >= 0 && dep[(size_t)nodeOf(fid, fi)] != 0;
            };
            for (int fid = 0; fid < fileCount; ++fid) {
                ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
                const auto checkBinding = [&](const std::pair<std::string, std::string>& key, const Binding& binding) {
                    if (!binding.isFunction || !dependsOnVars(binding.fileId, binding.funcIndex)) return;
                    // 同文件同段落另有整模块绑定指向同一目标模块时，模块顶层已随整模块导入执行，依赖安全，放行
                    {
                        const ParsedFile& targetPf = resolvedFiles.at(filePaths_[(size_t)binding.fileId]).parsed;
                        const FunctionDecl& targetFn = targetPf.functions[(size_t)binding.funcIndex];
                        const int targetNode = targetFn.segment.empty() ? -1 : named_.lookup(splitDotted(targetFn.segment));
                        const auto hasWhole = [&](const std::pair<std::string, std::string>& k2, const Binding& b2) {
                            if (b2.isFunction || k2.first != key.first) return false;
                            // 整文件绑定导入（fileId 命中）时该文件顶层已执行，段落内函数同样安全
                            return b2.named ? (targetNode >= 0 && b2.nodeIndex == targetNode)
                                            : (b2.fileId == binding.fileId);
                        };
                        bool exempt = false;
                        if (file.bindings.big) {
                            for (const auto& [k2, b2] : *file.bindings.big) if (hasWhole(k2, b2)) { exempt = true; break; }
                        } else {
                            for (const auto& [k2, b2] : file.bindings.small) if (hasWhole(k2, b2)) { exempt = true; break; }
                        }
                        if (exempt) return;
                    }
                    Location loc{filePaths_[(size_t)fid].string(), 1, 1};
                    for (const Action& action : file.parsed.actions) {
                        if (!action.isImport || action.segment != key.first) continue;
                        const std::string& bound = !action.bindName.empty() ? action.bindName
                                                     : (!action.parts.empty() ? action.parts.back() : action.bindName);
                        if (bound == key.second) { loc = action.location; break; }
                    }
                    throw Error(loc, "函数 '" + key.second + "' 依赖模块变量，不能单独 import，请 import 整个模块");
                };
                if (file.bindings.big) {
                    for (const auto& [key, binding] : *file.bindings.big) checkBinding(key, binding);
                } else {
                    for (const auto& [key, binding] : file.bindings.small) checkBinding(key, binding);
                }
            }
            // 变量成员 import 本身已在第二遍落格时校验（整模块先行导入后绑定并掩盖其余成员），此处不再拒绝。
        }
    }

}  // namespace rp::modules
