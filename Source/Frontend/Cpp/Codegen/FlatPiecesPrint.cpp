#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "FlatPieces.h"
#include "StrCompare.h"
#include "LiteralSource.h"
#include "FlatPiecesInternal.h"

#include <algorithm>
#include <unordered_set>

// FlatPiecesEmitter 打印与汇合实现：重复切片打印、条目值打印、控制流预物化与汇合（声明见 FlatPieces.h）。
namespace rp::cli {
    namespace detail {

        void FlatPiecesEmitter::printRepeatSlice(const FlatPiece& pc) {
            if (pc.len <= 0) return;
            const long long bl = (long long)pc.text.size();
            if (bl <= 0) return;
            const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, pc.text, false);
            const std::string basePtr = em_.fresh();
            em_.line(basePtr + " = getelementptr inbounds [" + std::to_string(bl) +
                     " x i8], ptr @" + sym + ", i64 0, i64 0");
            const long long first = std::min(pc.len, bl - pc.offset);
            long long rem = pc.len;
            if (first > 0) {
                std::string src = basePtr;
                if (pc.offset > 0) {
                    src = em_.fresh();
                    em_.line(src + " = getelementptr inbounds i8, ptr " + basePtr +
                             ", i64 " + std::to_string(pc.offset));
                }
                em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + src + ", ptr " + src + ", i64 0)");
                // 上行占位删除：三段打印第一段为基底偏移处直写输出缓冲（见下 emitOutBytes）
                em_.ir.pop_back();
                OutEmitter(em_).emitOutBytes(src, std::to_string(first));
                rem -= first;
            }
            const long long full = bl > 0 ? rem / bl : 0;
            if (full > 0) PrintEmitter(em_).printRepLoop(basePtr, bl, std::to_string(full));
            const long long tail = bl > 0 ? rem % bl : 0;
            if (tail > 0) OutEmitter(em_).emitOutBytes(basePtr, std::to_string(tail));
        }

        void FlatPiecesEmitter::printEntryValue(const FlatEntry& en) {
            if (en.kind == FlatEntry::Kind::Pieces) {
                for (const FlatPiece& pc : en.pieces) {
                    if (pc.len <= 0) continue;
                    if (pc.kind == FlatPiece::Kind::Raw) {
                        const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, pc.text, false);
                        const std::string gp = em_.fresh();
                        em_.line(gp + " = getelementptr inbounds [" + std::to_string(pc.text.size()) +
                                 " x i8], ptr @" + sym + ", i64 0, i64 0");
                        OutEmitter(em_).emitOutBytes(gp, std::to_string(pc.len));
                    } else if (pc.kind == FlatPiece::Kind::PatchByte) {
                        OutEmitter(em_).emitOutAppendByte(pc.patchByteOp);  // 单字节：光标编译期已知直落位，否则一次判定
                    } else {
                        printRepeatSlice(pc);
                    }
                }
                return;
            }
            if (!en.bufPtr.empty() && en.totalOp != "0") OutEmitter(em_).emitOutBytes(en.bufPtr, en.totalOp);
        }

        bool FlatPiecesEmitter::tryPrintPieces(const Stmt& s) {
            if (!em_.pf || s.expr < 0 || s.expr >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)s.expr];
            if (e.kind == ExprKind::Name && e.parts.size() == 1) {
                const std::string key = cellKeyOf(e);
                FlatEntry* en = entryOf(key);
                if (!en) return false;
                printEntryValue(*en);
                OutEmitter(em_).emitOutTextChunk("\n");
                return true;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == kUpRun && e.b >= 0 && e.a >= 0 &&
                e.a < (int)em_.pf->exprs.size()) {
                const Expr& baseE = em_.pf->exprs[(size_t)e.a];
                if (baseE.kind != ExprKind::Name || baseE.parts.size() != 1) { Emitter::dynGone<void>("slowpath-flat-print-baseform"); return false; }  // 慢路径桩：重复打印基底非单名走通用打印路径
                long long cnt = 0;
                if (!ValueEmitter(em_).constIntOfExpr(e.b, cnt) || cnt < 0 || cnt + 1 > kArrowPrintCopiesMax) { Emitter::dynGone<void>("slowpath-flat-print-copies"); return false; }  // 慢路径桩：print 根 ↑ 份数非常量/超上限，回落旧打印路径
                const std::string key = cellKeyOf(baseE);
                FlatEntry* en = entryOf(key);
                if (!en) { Emitter::dynGone<void>("slowpath-flat-print-noentry"); return false; }  // 慢路径桩：重复打印基底无跟踪条目走通用打印路径
                for (long long r = 0; r <= cnt; ++r) printEntryValue(*en);
                OutEmitter(em_).emitOutTextChunk("\n");
                return true;
            }
            return false;
        }

        bool FlatPiecesEmitter::valueOfName(int exprIdx, const Expr& e, Emitter::TVal& out) {
            (void)exprIdx;
            if (!em_.pf || e.parts.size() != 1) return false;
            const std::string key = cellKeyOf(e);
            FlatEntry* en = entryOf(key);
            if (!en) return false;
            if (en->kind == FlatEntry::Kind::Pieces && !stackMaterializePieces(key)) { Emitter::dynGone<void>("slowpath-flat-materialize-fail"); return false; }  // 慢路径桩：三片物化失败走旧通道读格
            en = entryOf(key);
            if (!en) return false;
            if (en->bufPtr.empty()) { Emitter::dynGone<void>("slowpath-flat-value-nobuf"); return false; }  // 慢路径桩：已有条目无缓冲走旧通道读格
            out = ValueEmitter(em_).makeStrFromParts(en->bufPtr, en->totalOp, 2);  // 栈自有缓冲（aux=2；禁上堆） 非 * 开头变量永远不能持有堆存储。
            out.lenVal = en->totalOp;
            out.repBase = -1;
            out.repTotal.clear();
            return true;
        }

        bool FlatPiecesEmitter::hasEntry(int nameExprIdx) {
            if (!em_.pf || nameExprIdx < 0 || nameExprIdx >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)nameExprIdx];
            if (e.kind != ExprKind::Name || e.parts.size() != 1) return false;
            return entryOf(cellKeyOf(e)) != nullptr;
        }

        bool FlatPiecesEmitter::knownTextOfName(int nameExprIdx, std::string& out) {
            if (!em_.pf || nameExprIdx < 0 || nameExprIdx >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)nameExprIdx];
            if (e.kind != ExprKind::Name || e.parts.size() != 1) return false;
            FlatEntry* en = entryOf(cellKeyOf(e));
            if (!en) return false;
            if (en->hasKnownText) {
                out = en->knownText;
                return true;
            }
            if (en->kind == FlatEntry::Kind::Pieces) {
                std::string t;
                if (piecesText(en->pieces, en->totalConst, t)) {
                    en->hasKnownText = true;
                    en->knownText = t;
                    out = t;
                    return true;
                }
            }
            return false;
        }

        bool FlatPiecesEmitter::snapshotAliasEntry(const VarStmt& st) {
            if (!em_.pf || st.valueKind != VarValueKind::Ref || st.valueParts.size() != 1) return false;
            const std::string& srcName = st.valueParts[0];
            FlatEntry* src = nullptr;
            std::string tgtKey;
            for (const Expr& ce : em_.pf->exprs) {
                if (ce.kind != ExprKind::Name || ce.parts.size() != 1) continue;
                // 同名异格防误配：声明格名非空时只认 bindCellName 一致的读点表达式
                if (!src && ce.parts[0] == srcName &&
                    (st.valueCellName.empty() || ce.bindCellName == st.valueCellName)) {
                    const std::string k = cellKeyOf(ce);
                    if (!k.empty()) src = entryOf(k);
                }
                if (tgtKey.empty() && ce.parts[0] == st.name &&
                    (st.cellName.empty() || ce.bindCellName == st.cellName))
                    tgtKey = cellKeyOf(ce);
                if (src && !tgtKey.empty()) break;
            }
            if (!src || tgtKey.empty()) return false;
            // 性能纪律：快照只改写目标格跟踪——只物化并摘除目标格来源条目；源格条目不受影响，禁整批清空
            {
                LiteralSourceEmitter lse(em_);
                auto it = em_.litSourceState.byPtr.find(tgtKey);
                if (it != em_.litSourceState.byPtr.end()) { if (LiteralEmitter(em_).litEligible(tgtKey)) lse.materializeEntry(tgtKey, it->second); em_.litSourceState.byPtr.erase(it); }
            }
            if (src->kind == FlatEntry::Kind::Pieces) {
                em_.flatPiecesState.byCell[tgtKey] = *src;  // 三片深拷贝（文本/补丁按值）；补丁字节 SSA 同片沿用
                return true;
            }
            if (src->bufPtr.empty()) return false;
            FlatEntry cp = *src;
            const std::string buf = em_.fresh();
            if (cp.totalConst <= 0 || cp.totalConst > kStackMaterializeMaxF) return false;  // 运行期尺寸无法定长副本，拒绝建条目（禁运行期尺寸栈分配）
            em_.line(buf + " = alloca [" + std::to_string(cp.totalConst) + " x i8]");
            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + buf + ", ptr " + cp.bufPtr + ", i64 " + cp.totalOp + ")");
            cp.bufPtr = buf;
            em_.flatPiecesState.byCell[tgtKey] = cp;
            return true;
        }

        // 控制流区域收集：区域内下标写变量（writeSample：名 -> 基底 Name 表达式下标）与名字读取（readSample）。
        void FlatPiecesEmitter::collectLoopBranchNames(const Stmt& s, bool includeCond,
                                                       std::unordered_map<std::string, int>& writeSample,
                                                       std::unordered_map<std::string, int>& readSample,
                                                       bool switchMode) {
            if (!em_.pf) return;
            std::vector<std::pair<int, int>> ranges;  // (begin,end) 语句区间
            if (switchMode) {
                for (const auto& c : s.cases) ranges.emplace_back(c.begin, c.end);
            } else if (s.kind == StmtKind::WhileStmt) {
                ranges.emplace_back(s.thenBegin, s.thenEnd);
            } else {
                ranges.emplace_back(s.thenBegin, s.thenEnd);
                if (s.elseBegin >= 0) ranges.emplace_back(s.elseBegin, s.elseEnd);
            }
            const auto scanTree = [&](int root) {
                std::vector<int> nodes;
                walkTree(em_.pf, root, nodes);
                for (const int ei : nodes) {
                    const Expr& e = em_.pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Name && e.parts.size() == 1) {
                        if (!readSample.count(e.parts[0])) readSample[e.parts[0]] = ei;
                    }
                    if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)em_.pf->exprs.size()) {
                        int t = e.a;
                        int guard = 0;
                        while (t >= 0 && t < (int)em_.pf->exprs.size() && guard++ < 64 &&
                               em_.pf->exprs[(size_t)t].kind == ExprKind::Index)
                            t = em_.pf->exprs[(size_t)t].a;
                        if (t >= 0 && t < (int)em_.pf->exprs.size()) {
                            const Expr& be = em_.pf->exprs[(size_t)t];
                            if (be.kind == ExprKind::Name && be.parts.size() == 1 &&
                                em_.pf->exprs[(size_t)e.a].kind == ExprKind::Index &&
                                !writeSample.count(be.parts[0]))
                                writeSample[be.parts[0]] = t;
                        }
                    }
                }
            };
            if (includeCond && s.cond >= 0) scanTree(s.cond);
            for (const auto& rg : ranges) {
                for (int si = rg.first; si < rg.second && si >= 0 && si < (int)em_.pf->stmts.size(); ++si) {
                    const Stmt& st = em_.pf->stmts[(size_t)si];
                    if (st.expr >= 0) scanTree(st.expr);
                    if (st.cond >= 0) scanTree(st.cond);
                    if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                        st.varIndex >= 0 && st.varIndex < (int)em_.pf->variables.size()) {
                        const VarStmt& vs = em_.pf->variables[(size_t)st.varIndex];
                        if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) scanTree(vs.exprIndex);
                    }
                    for (const int ni : st.destructureNames) scanTree(ni);
                }
            }
        }

        void FlatPiecesEmitter::prepareControlFlow(const Stmt& s, int mode) {
            // mode: 0=loop 1=branch 2=switch（本函数只物化 FlatPieces 跟踪条目，非跟踪槽来源登记由 hasEntry 门隔离，不在此清）

            if (!em_.pf) return;
            std::unordered_map<std::string, int> writeSample, readSample;
            collectLoopBranchNames(s, mode == 0, writeSample, readSample, mode == 2);
            std::unordered_set<std::string> names;
            for (const auto& kv : writeSample) names.insert(kv.first);
            for (const auto& kv : readSample) names.insert(kv.first);
            for (const std::string& name : names) {
                const bool inWrite = writeSample.count(name) > 0;
                const int sampleIdx = inWrite ? writeSample[name] : readSample[name];
                if (sampleIdx < 0 || sampleIdx >= (int)em_.pf->exprs.size()) continue;
                const Expr& sampleE = em_.pf->exprs[(size_t)sampleIdx];
                const std::string key = cellKeyOf(sampleE);
                if (key.empty()) { Emitter::dynGone<void>("slowpath-flat-prepare-unkeyed"); continue; }  // 慢路径桩：控制流样本格键不可得跳过准备
                FlatEntry* en = entryOf(key);
                if (en) {
                    if (en->kind == FlatEntry::Kind::Pieces) stackMaterializePieces(key);
                    en = entryOf(key);
                    if (en && inWrite) {
                        en->hasKnownText = false;
                        en->knownText.clear();
                        en->rev++;
                    }
                    continue;
                }
                if (!inWrite) continue;  // switch 体写等价直线：入口预建条目、case 体直写缓冲，汇合保留同缓冲条目
                const ScanFlags fl = scanVar(name, sampleE.location.line);
                if (fl.hard || fl.whole || fl.arrowValue) { Emitter::dynGone<void>("slowpath-flat-prepare-hardform"); continue; }  // 慢路径桩：硬形态写跳过入口预物化（afterRhs/switchWrite 已放行口径除外）
                if (fl.heapReq) { Emitter::dynGone<void>("slowpath-flat-prepare-escape"); continue; }  // 慢路径桩：逃逸场景跳过入口预物化（禁上堆且栈不可逃逸）
                Describe d = describeRepeatVar(sampleE);
                if (!d.ok) { Emitter::dynGone<void>("slowpath-flat-prepare-undescribed"); continue; }  // 慢路径桩：控制流写样本不可描述跳过入口预物化
                createSlice(key, sampleIdx, d, false, "", "", nullptr);
            }
            if (mode == 0) em_.flatPiecesState.loopSnaps.push_back(em_.flatPiecesState.byCell);
        }

        void FlatPiecesEmitter::prepareLoop(const Stmt& s) { prepareControlFlow(s, 0); }
        void FlatPiecesEmitter::prepareBranch(const Stmt& s) { prepareControlFlow(s, 1); }
        void FlatPiecesEmitter::prepareSwitch(const Stmt& s) { prepareControlFlow(s, 2); }

        void FlatPiecesEmitter::mergeLoopTop(bool pop, bool keepAll) {
            FlatPiecesState& st = em_.flatPiecesState;
            if (st.loopSnaps.empty()) return;
            const std::unordered_map<std::string, FlatEntry> pre = st.loopSnaps.back();
            if (pop) st.loopSnaps.pop_back();
            if (keepAll) return;
            std::unordered_map<std::string, FlatEntry> merged;
            for (const auto& kv : st.byCell) {
                const auto it = pre.find(kv.first);
                if (it == pre.end()) { Emitter::dynGone<void>("slowpath-flat-merge-loop-newentry"); continue; }  // 慢路径桩：循环体内新建条目不跨循环沿用而丢弃
                if (entryEquals(it->second, kv.second)) {
                    merged[kv.first] = kv.second;
                    continue;
                }
                if (!kv.second.bufPtr.empty() && kv.second.bufPtr == it->second.bufPtr &&
                    kv.second.kind == it->second.kind) {
                    FlatEntry m = kv.second;
                    if (m.rev != it->second.rev) {
                        m.hasKnownText = false;
                        m.knownText.clear();
                    }
                    merged[kv.first] = m;
                } else { Emitter::dynGone<void>("slowpath-flat-merge-loop-conflict"); }  // 慢路径桩：循环头条目与体内条目冲突丢弃跟踪
            }
            st.byCell = merged;
        }

        void FlatPiecesEmitter::mergeBranch(const FlatPiecesState& pre, const FlatPiecesState& thenSt,
                                            const FlatPiecesState* elseSt) {
            std::unordered_map<std::string, FlatEntry> merged;
            for (const auto& kv : pre.byCell) {
                const auto tit = thenSt.byCell.find(kv.first);
                if (tit == thenSt.byCell.end()) { Emitter::dynGone<void>("slowpath-flat-merge-branch-then-missing"); continue; }  // 慢路径桩：then 体缺条目丢弃跟踪
                const FlatEntry* ev = &kv.second;
                FlatEntry elseEnt;
                if (elseSt) {
                    const auto eit = elseSt->byCell.find(kv.first);
                    if (eit == elseSt->byCell.end()) { Emitter::dynGone<void>("slowpath-flat-merge-branch-else-missing"); continue; }  // 慢路径桩：else 体缺条目丢弃跟踪
                    elseEnt = eit->second;
                    ev = &elseEnt;
                }
                if (entryEquals(kv.second, tit->second) && entryEquals(kv.second, *ev)) {
                    merged[kv.first] = kv.second;
                    continue;
                }
                if (!kv.second.bufPtr.empty() && tit->second.bufPtr == kv.second.bufPtr &&
                    ev->bufPtr == kv.second.bufPtr && tit->second.kind == kv.second.kind &&
                    ev->kind == kv.second.kind) {
                    FlatEntry m = tit->second;
                    if (tit->second.rev != kv.second.rev || ev->rev != kv.second.rev) {
                        m.hasKnownText = false;
                        m.knownText.clear();
                    }
                    merged[kv.first] = m;
                } else { Emitter::dynGone<void>("slowpath-flat-merge-branch-conflict"); }  // 慢路径桩：分支条目冲突丢弃跟踪
            }
            em_.flatPiecesState.byCell = merged;
        }

        void FlatPiecesEmitter::mergeSwitch(const FlatPiecesState& pre) {
            std::unordered_map<std::string, FlatEntry> merged;
            for (const auto& kv : em_.flatPiecesState.byCell) {
                const auto it = pre.byCell.find(kv.first);
                if (it == pre.byCell.end()) { Emitter::dynGone<void>("slowpath-flat-merge-switch-newentry"); continue; }  // 慢路径桩：switch 体内新建条目丢弃跟踪
                if (entryEquals(it->second, kv.second)) {
                    merged[kv.first] = kv.second;
                    continue;
                }
                if (!kv.second.bufPtr.empty() && kv.second.bufPtr == it->second.bufPtr &&
                    kv.second.kind == it->second.kind) {
                    FlatEntry m = kv.second;
                    if (m.rev != it->second.rev) {
                        m.hasKnownText = false;
                        m.knownText.clear();
                    }
                    merged[kv.first] = m;
                } else { Emitter::dynGone<void>("slowpath-flat-merge-switch-conflict"); }  // 慢路径桩：switch 汇合条目冲突丢弃跟踪
            }
            em_.flatPiecesState.byCell = merged;
        }


    }  // namespace detail
}  // namespace rp::cli
