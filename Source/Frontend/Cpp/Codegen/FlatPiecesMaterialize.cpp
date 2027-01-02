#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "StrCompare.h"
#include "LiteralSource.h"
#include "FlatPiecesInternal.h"

#include <algorithm>
#include <unordered_set>

// FlatPiecesEmitter 物化实现：字节操作、切片填充、栈物化与补丁写（声明见 FlatPieces.h）。
namespace rp::cli {
    namespace detail {

        std::string FlatPiecesEmitter::byteOpOf(const Emitter::TVal& val, int valExpr, bool& isConstByte,
                                                unsigned char& constByte) {
            isConstByte = false;
            constByte = 0;
            const auto asI8Lit = [](unsigned char b) {
                const int v = (int)b;
                return std::to_string(v > 127 ? v - 256 : v);
            };
            if (valExpr >= 0 && em_.isStringTypeSet(valExpr) && !em_.isInt64TypeSet(valExpr)) {
                std::string txt;
                StrCompareEmitter sc(em_);
                if (sc.knownTextOf(valExpr, txt) && txt.size() == 1) {
                    isConstByte = true;
                    constByte = (unsigned char)txt[0];
                    return asI8Lit(constByte);
                }
                if (val.kind != CellKind::Str) return "";
                const std::string p = ValueEmitter(em_).extractField("%rp.Str", val.v, 0);
                const std::string eb = em_.fresh();
                em_.line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 0");
                const std::string b0 = em_.fresh();
                em_.line(b0 + " = load i8, ptr " + eb);
                if (val.lenVal.empty()) return b0;
                if (val.lenVal == "0") return "0";
                const std::string isz = em_.fresh();
                em_.line(isz + " = icmp eq i64 " + val.lenVal + ", 0");
                const std::string bz = em_.fresh();
                em_.line(bz + " = select i1 " + isz + ", i8 0, i8 " + b0);
                return bz;
            }
            long long kk = 0;
            if (valExpr >= 0 && em_.constIntOf(valExpr, kk)) {
                isConstByte = true;
                constByte = (unsigned char)(kk & 0xFF);
                return asI8Lit(constByte);
            }
            const std::string x = ValueEmitter(em_).int64OfT(val, valExpr);
            if (x.empty()) return "";
            const std::string b8 = em_.fresh();
            em_.line(b8 + " = trunc i64 " + x + " to i8");
            return b8;
        }

        void FlatPiecesEmitter::storeByteToBuf(const std::string& buf, const std::string& iraw, const std::string& byteOp) {
            // 性能纪律：只失效被写行（指名来源=被写缓冲行），禁整批污染无关资格格；资格格先物化再摘条目
            {
                LiteralSourceEmitter lse(em_);
                for (auto& kv : em_.litSourceState.byPtr)
                    if (kv.second.ptr == buf && LiteralEmitter(em_).litEligible(kv.first)) { lse.materializeEntry(kv.first, kv.second); em_.litSourceState.byPtr.erase(kv.first); break; }
            }
            const std::string eb = em_.fresh();
            em_.line(eb + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + iraw);
            em_.line("store i8 " + byteOp + ", ptr " + eb);
        }

        void FlatPiecesEmitter::fillUnrolled(const std::string& dst, const std::string& basePtr, long long baseLen,
                                             long long total) {
            if (baseLen <= 0 || total <= 0) return;
            long long off = 0;
            while (off < total) {
                const long long take = std::min(baseLen, total - off);
                std::string d = dst;
                if (off > 0) {
                    d = em_.fresh();
                    em_.line(d + " = getelementptr inbounds i8, ptr " + dst + ", i64 " + std::to_string(off));
                }
                em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + d + ", ptr " + basePtr +
                         ", i64 " + std::to_string(take) + ")");
                off += take;
            }
        }

        // dst 前缀已是周期序列：循环内每次 memcpy 已建前缀使长度翻倍（指数倍增填充）。
        void FlatPiecesEmitter::fillDoubling(const std::string& dst, const std::string& filledInitOp,
                                             const std::string& totalOp) {
            const std::string slot = em_.fresh();
            em_.line(slot + " = alloca i64");
            em_.line("store i64 " + filledInitOp + ", ptr " + slot);
            const std::string Lh = em_.freshLabel(), Lb = em_.freshLabel(), Ld = em_.freshLabel();
            em_.br(Lh);
            em_.block(Lh);
            const std::string f = em_.fresh();
            em_.line(f + " = load i64, ptr " + slot);
            const std::string cc = em_.fresh();
            em_.line(cc + " = icmp uge i64 " + f + ", " + totalOp);
            em_.brIf(cc, Ld, Lb);
            em_.block(Lb);
            const std::string rem = em_.fresh();
            em_.line(rem + " = sub nsw i64 " + totalOp + ", " + f);  // nsw 纪律：能带必带，见文件头
            const std::string c2 = em_.fresh();
            em_.line(c2 + " = icmp ult i64 " + rem + ", " + f);
            const std::string take = em_.fresh();
            em_.line(take + " = select i1 " + c2 + ", i64 " + rem + ", i64 " + f);
            const std::string doff = em_.fresh();
            em_.line(doff + " = getelementptr inbounds i8, ptr " + dst + ", i64 " + f);
            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + doff + ", ptr " + dst + ", i64 " + take + ")");
            const std::string nf = em_.fresh();
            em_.line(nf + " = add nsw i64 " + f + ", " + take);  // nsw 纪律：能带必带，见文件头
            em_.line("store i64 " + nf + ", ptr " + slot);
            em_.br(Lh);
            em_.block(Ld);
        }

        void FlatPiecesEmitter::fillSliceDst(const std::string& dst, const std::string& basePtr, long long baseLen,
                                             const std::string& totalOp, long long totalConst) {
            if (baseLen <= 0) return;
            if (totalConst >= 0) {
                if (totalConst <= 0) return;
                if (totalConst <= 512) {
                    fillUnrolled(dst, basePtr, baseLen, totalConst);
                    return;
                }
                const long long first = std::min(baseLen, totalConst);
                em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + basePtr +
                         ", i64 " + std::to_string(first) + ")");
                if (totalConst > first) fillDoubling(dst, std::to_string(first), std::to_string(totalConst));
                return;
            }
            const std::string c = em_.fresh();
            em_.line(c + " = icmp ult i64 " + totalOp + ", " + std::to_string(baseLen));
            const std::string first = em_.fresh();
            em_.line(first + " = select i1 " + c + ", i64 " + totalOp + ", i64 " + std::to_string(baseLen));
            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + basePtr + ", i64 " + first + ")");
            fillDoubling(dst, first, totalOp);
        }

        bool FlatPiecesEmitter::viewBasePtr(int baseExprIdx, const std::string& cellPtr, std::string& p,
                                            std::string& lenOp) {
            if (cellPtr.empty()) { Emitter::dynGone<void>("slowpath-flat-slice-baseptr-empty"); return false; }  // 慢路径桩：视图基底格不可分辨拒绝跟踪（createSlice 调用点已先崩，此为内层兜底）
            const Emitter::CellInfo ci = StoreEmitter(em_).infoForPtr(cellPtr);
            if (ci.kind == CellKind::Str && ci.inlineLen >= 0) {
                // 内联格：基字节就在格内直取（loadTyped 对终止槽格会 termGone、缺长度事实会 lenUndecidable）
                p = em_.fresh();
                em_.line(p + " = getelementptr inbounds [" + std::to_string(ci.inlineLen) +
                         " x i8], ptr " + cellPtr + ", i64 0, i64 0");
                const auto lit = em_.cellLen.find(cellPtr);
                if (lit != em_.cellLen.end())
                    lenOp = std::to_string(lit->second);
                else {
                    const long long L = em_.exprStrLen(baseExprIdx);
                    lenOp = L >= 0 ? std::to_string(L) : std::string();
                }
                return true;
            }
            Emitter::TVal bt = StoreEmitter(em_).loadTyped(cellPtr, ci);
            std::string knd;
            if (!ValueEmitter(em_).strFieldsOf(bt, baseExprIdx, p, lenOp, knd)) return false;
            return !p.empty();
        }

        // 物化展开（恒当前帧定长 alloca；运行期尺寸拒绝——栈形态本身即禁发射）。 非 * 开头变量永远不能持有堆存储。
        // doStoreByte 时随即写入补丁字节，knownText 非空指针时登记该已知全文本。
        bool FlatPiecesEmitter::createSlice(const std::string& key, int baseExprIdx, const Describe& d,
                                            bool doStoreByte, const std::string& iraw, const std::string& byteOp,
                                            const std::string* knownText) {
            // 性能纪律：建切片只写本格行——只物化并摘除本格字面量来源条目（cellPtr 名即条目键），禁整批清空
            {
                LiteralSourceEmitter lse(em_);
                const std::string cp0 = ValueEmitter(em_).addrOfName(em_.pf->exprs[(size_t)baseExprIdx]);
                auto it = em_.litSourceState.byPtr.find(cp0);
                if (it != em_.litSourceState.byPtr.end()) { if (LiteralEmitter(em_).litEligible(cp0)) lse.materializeEntry(cp0, it->second); em_.litSourceState.byPtr.erase(it); }
            }
            const Expr& baseNameE = em_.pf->exprs[(size_t)baseExprIdx];
            const std::string cellPtr = ValueEmitter(em_).addrOfName(baseNameE);
            if (cellPtr.empty() || d.baseLen < 0) { Emitter::dynGone<void>("slowpath-flat-slice-unresolved"); return false; }  // 慢路径桩：切片基底格不可分辨，拒绝跟踪走旧通道
            // 定长门：总长必须编译期已知且有界（运行期总量无法定长 alloca，拒绝跟踪走旧通道）
            if (d.totalConst <= 0 || d.totalConst > kStackMaterializeMaxF) { Emitter::dynGone<void>("slowpath-flat-slice-runtime-total"); return false; }  // 慢路径桩：总长运行期/超上限，定长门拒绝走旧通道
            std::string p, lenOp;
            if (!viewBasePtr(baseExprIdx, cellPtr, p, lenOp)) { Emitter::dynGone<void>("slowpath-flat-slice-baseptr"); return false; }  // 慢路径桩：基底指针不可得，拒绝跟踪走旧通道
            FlatEntry en;
            {
                const std::string alloc = em_.fresh();
                em_.line(alloc + " = alloca [" + std::to_string(d.totalConst) + " x i8]");
                const std::string buf = em_.fresh();
                em_.line(buf + " = getelementptr inbounds [" + std::to_string(d.totalConst) +
                         " x i8], ptr " + alloc + ", i64 0, i64 0");
                if (d.totalConst <= kStackSliceMax) fillUnrolled(buf, p, d.baseLen, d.totalConst);
                else { Emitter::dynGone<void>("slowpath-flat-slice-runtime-fill"); fillSliceDst(buf, p, d.baseLen, std::to_string(d.totalConst), d.totalConst); }  // 慢路径桩：超展开上限走运行期填充循环
                en.kind = FlatEntry::Kind::StackSlice;
                en.bufPtr = buf;
                en.totalOp = std::to_string(d.totalConst);
                en.totalConst = d.totalConst;
                if (doStoreByte) storeByteToBuf(buf, iraw, byteOp);
            }
            if (knownText) {
                en.hasKnownText = true;
                en.knownText = *knownText;
            }
            em_.flatPiecesState.byCell[key] = en;
            return true;
        }

        bool FlatPiecesEmitter::stackMaterializePieces(const std::string& key) {
            // 性能纪律：只失效本格行；其余资格格不受本格物化影响，禁连坐整批清空
            {
                LiteralSourceEmitter lse(em_);
                auto it = em_.litSourceState.byPtr.find(key);
                if (it != em_.litSourceState.byPtr.end()) { if (LiteralEmitter(em_).litEligible(key)) lse.materializeEntry(key, it->second); em_.litSourceState.byPtr.erase(it); }
            }
            FlatEntry* cur = entryOf(key);
            if (!cur) return false;
            if (cur->kind == FlatEntry::Kind::StackSlice) return true;  // 已栈物化（HeapSlice 已整删，禁上堆） 非 * 开头变量永远不能持有堆存储。
            if (cur->kind != FlatEntry::Kind::Pieces) return false;
            const std::vector<FlatPiece> pieces = cur->pieces;
            long long total = 0;
            for (const FlatPiece& pc : pieces) total += pc.len;
            if (total <= 0) { Emitter::dynGone<void>("slowpath-flat-materialize-total"); return false; }  // 慢路径桩：三片总长不可知拒绝物化走旧通道
            const std::string totalOp = std::to_string(total);
            if (total > kStackMaterializeMaxF) { Emitter::dynGone<void>("slowpath-flat-materialize-overmax"); return false; }  // 慢路径桩：超定长栈物化上限拒绝走旧通道（禁运行期尺寸栈分配、禁上堆）
            const std::string alloc = em_.fresh();
            em_.line(alloc + " = alloca [" + std::to_string(total) + " x i8]");
            const std::string buf = em_.fresh();
            em_.line(buf + " = getelementptr inbounds [" + std::to_string(total) +
                     " x i8], ptr " + alloc + ", i64 0, i64 0");  // 当前帧定长物化
            long long off = 0;
            for (const FlatPiece& pc : pieces) {
                if (pc.len <= 0) continue;
                std::string dst = buf;
                if (off > 0) {
                    dst = em_.fresh();
                    em_.line(dst + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + std::to_string(off));
                }
                if (pc.kind == FlatPiece::Kind::PatchByte) {
                    em_.line("store i8 " + pc.patchByteOp + ", ptr " + dst);
                } else if (pc.kind == FlatPiece::Kind::Raw) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, pc.text, false);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(pc.text.size()) +
                             " x i8], ptr @" + sym + ", i64 0, i64 0");
                    em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + gp +
                             ", i64 " + std::to_string(pc.len) + ")");
                } else {
                    const long long bl = (long long)pc.text.size();
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, pc.text, false);
                    const std::string basePtr = em_.fresh();
                    em_.line(basePtr + " = getelementptr inbounds [" + std::to_string(bl) +
                             " x i8], ptr @" + sym + ", i64 0, i64 0");
                    const long long first = std::min(pc.len, bl - pc.offset);
                    if (first > 0) {
                        std::string src = basePtr;
                        if (pc.offset > 0) {
                            src = em_.fresh();
                            em_.line(src + " = getelementptr inbounds i8, ptr " + basePtr +
                                     ", i64 " + std::to_string(pc.offset));
                        }
                        em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + src +
                                 ", i64 " + std::to_string(first) + ")");
                    }
                    long long filled0 = first;
                    if (pc.len > filled0 && filled0 < bl) {
                        const long long take2 = std::min(bl - filled0, pc.len - filled0);
                        std::string dd2 = dst;
                        if (filled0 > 0) {
                            dd2 = em_.fresh();
                            em_.line(dd2 + " = getelementptr inbounds i8, ptr " + dst +
                                     ", i64 " + std::to_string(filled0));
                        }
                        em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dd2 + ", ptr " + basePtr +
                                 ", i64 " + std::to_string(take2) + ")");
                        filled0 += take2;
                    }
                    if (pc.len > filled0) {
                        if (pc.len <= 512) {
                            long long cur = filled0;
                            while (cur < pc.len) {
                                const long long bo = (pc.offset + cur) % bl;
                                const long long take = std::min(bl - bo, pc.len - cur);
                                std::string dd = dst, ss = basePtr;
                                if (cur > 0) {
                                    dd = em_.fresh();
                                    em_.line(dd + " = getelementptr inbounds i8, ptr " + dst +
                                             ", i64 " + std::to_string(cur));
                                }
                                if (bo > 0) {
                                    ss = em_.fresh();
                                    em_.line(ss + " = getelementptr inbounds i8, ptr " + basePtr +
                                             ", i64 " + std::to_string(bo));
                                }
                                em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dd + ", ptr " + ss +
                                         ", i64 " + std::to_string(take) + ")");
                                cur += take;
                            }
                        } else {
                            fillDoubling(dst, std::to_string(filled0), std::to_string(pc.len));
                        }
                    }
                }
                off += pc.len;
            }
            FlatEntry en;
            en.kind = FlatEntry::Kind::StackSlice;
            en.bufPtr = buf;
            en.totalOp = totalOp;
            en.totalConst = total;
            en.rev = cur->rev + 1;
            std::string kt;
            if (piecesText(pieces, total, kt)) {
                en.hasKnownText = true;
                en.knownText = kt;
            }
            em_.flatPiecesState.byCell[key] = en;
            return true;
        }

        bool FlatPiecesEmitter::tryPatchWrite(const Expr& indexExpr, const Emitter::TVal& val, int valExpr,
                                              const std::string& iraw) {
            if (!em_.pf || iraw.empty()) { Emitter::dynGone<void>("slowpath-flat-write-nopf"); return false; }  // 慢路径桩：下标写索引不可用拒绝补丁走旧通道
            if (indexExpr.kind != ExprKind::Index || indexExpr.a < 0 || indexExpr.b < 0 ||
                indexExpr.a >= (int)em_.pf->exprs.size() || indexExpr.b >= (int)em_.pf->exprs.size())
                { Emitter::dynGone<void>("slowpath-flat-write-form"); return false; }  // 慢路径桩：下标写形态不可索引拒绝补丁走旧通道
            const Expr& baseE = em_.pf->exprs[(size_t)indexExpr.a];
            if (baseE.kind != ExprKind::Name || baseE.parts.size() != 1) { Emitter::dynGone<void>("slowpath-flat-write-baseform"); return false; }  // 慢路径桩：下标写基底非单名拒绝补丁走旧通道
            if (baseE.bindKind == VarBinding::Param) { Emitter::dynGone<void>("slowpath-flat-write-param"); return false; }  // 慢路径桩：形参下标写拒绝补丁走旧通道
            if (val.isDyn()) { Emitter::dynGone<void>("slowpath-flat-write-dynval"); return false; }  // 慢路径桩：动态值下标写拒绝补丁走旧通道
            const std::string cellPtr = ValueEmitter(em_).addrOfName(baseE);
            if (cellPtr.empty()) { Emitter::dynGone<void>("slowpath-flat-write-unresolved"); return false; }  // 慢路径桩：下标写基底格不可分辨拒绝补丁走旧通道
            if (cellPtr[0] == '@') {
                const std::string k0 = Emitter::stripCopySuffix(cellPtr.substr(1));
                if (em_.ssaForwardKeys.count(k0) || em_.constCellBySym.count(k0)) { Emitter::dynGone<void>("slowpath-flat-write-forwardcell"); return false; }  // 慢路径桩：直传/常量域格下标写拒绝补丁走旧通道
            }
            const std::string key = cellKeyOf(baseE);
            if (key.empty()) { Emitter::dynGone<void>("slowpath-flat-write-unkeyed"); return false; }  // 慢路径桩：下标写格键不可得拒绝补丁走旧通道
            FlatEntry* existing = entryOf(key);
            if (existing) {
                bool isConst = false;
                unsigned char cb = 0;
                const std::string byteOp = byteOpOf(val, valExpr, isConst, cb);
                if (byteOp.empty()) { Emitter::dynGone<void>("slowpath-flat-write-existing-byte"); return false; }  // 慢路径桩：已有条目字节不可得拒绝补丁走旧通道
                if (existing->kind == FlatEntry::Kind::Pieces && !stackMaterializePieces(key)) { Emitter::dynGone<void>("slowpath-flat-write-existing-materialize"); return false; }  // 慢路径桩：已有条目物化失败拒绝补丁走旧通道
                existing = entryOf(key);
                if (!existing || existing->bufPtr.empty()) { Emitter::dynGone<void>("slowpath-flat-write-existing-nobuf"); return false; }  // 慢路径桩：已有条目无缓冲拒绝补丁走旧通道
                storeByteToBuf(existing->bufPtr, iraw, byteOp);
                existing->hasKnownText = false;
                existing->knownText.clear();
                existing->rev++;
                return true;
            }
            const std::string& name = baseE.parts[0];
            const ScanFlags fl = scanVar(name, indexExpr.location.line);
            if (fl.hard || fl.whole || fl.arrowValue) { Emitter::dynGone<void>("slowpath-flat-write-hardform"); return false; }  // 慢路径桩：硬形态变量下标写拒绝补丁走旧通道（afterRhs/switchWrite 已放行：补丁后拷贝经读点物化、switch 体写等价直线（入口预物化））
            if (fl.heapReq) { Emitter::dynGone<void>("slowpath-flat-escape-heapreq"); return false; }  // 慢路径桩：逃逸场景栈缓冲不可逃逸且禁上堆，拒绝跟踪走旧通道
            if (fl.loopWrite || fl.branchWrite) { Emitter::dynGone<void>("slowpath-flat-write-loopbranch"); return false; }  // 慢路径桩：控制流内写未获入口准备拒绝补丁走旧通道
            Describe d = describeRepeatVar(baseE);
            if (!d.ok) { Emitter::dynGone<void>("slowpath-flat-write-undescribed"); return false; }  // 慢路径桩：基底不可描述为重复形态拒绝补丁走旧通道
            bool isConst = false;
            unsigned char cb = 0;
            const std::string byteOp = byteOpOf(val, valExpr, isConst, cb);
            if (byteOp.empty()) { Emitter::dynGone<void>("slowpath-flat-write-byte"); return false; }  // 慢路径桩：写值字节不可得拒绝补丁走旧通道
            // 修补后已知全文本：基底已知 + 下标与字节均常量时在展开文本上落补丁
            long long kIdx = -1;
            const bool idxConst = em_.constIntOf(indexExpr.b, kIdx);
            std::string patchedKnown;
            const std::string* knownPtr = nullptr;
            {
                bool eok = false;
                std::string exp = expandedText(d, eok);
                if (eok && idxConst && isConst && kIdx >= 0 && kIdx < (long long)exp.size()) {
                    exp[(size_t)kIdx] = (char)cb;
                    patchedKnown = exp;
                    knownPtr = &patchedKnown;
                }
            }
            if (d.totalConst > 0 && d.totalConst <= kStackSliceMax) {
                // 方案 A：短串栈帧私有缓冲展开物化
                return createSlice(key, indexExpr.a, d, true, iraw, byteOp, knownPtr);
            }
            if (d.totalConst > kStackSliceMax) {
                if (idxConst && kIdx >= 0 && kIdx < d.totalConst && d.baseTextKnown) {
                    // 长串单点补丁：三片零分配（[HeadRepeat, Patch, TailRepeat]，空片省略故 ≤3）
                    FlatEntry en;
                    en.kind = FlatEntry::Kind::Pieces;
                    en.totalOp = std::to_string(d.totalConst);
                    en.totalConst = d.totalConst;
                    if (kIdx > 0) {
                        FlatPiece head;
                        head.kind = FlatPiece::Kind::SlicedRepeat;
                        head.text = d.baseText;
                        head.len = kIdx;
                        head.offset = 0;
                        en.pieces.push_back(head);
                    }
                    FlatPiece patch;
                    if (isConst) {
                        patch.kind = FlatPiece::Kind::Raw;
                        patch.text.assign(1, (char)cb);
                        patch.len = 1;
                    } else {
                        patch.kind = FlatPiece::Kind::PatchByte;
                        patch.len = 1;
                        patch.patchByteOp = byteOp;
                    }
                    en.pieces.push_back(patch);
                    if (kIdx + 1 < d.totalConst) {
                        FlatPiece tail;
                        tail.kind = FlatPiece::Kind::SlicedRepeat;
                        tail.text = d.baseText;
                        tail.len = d.totalConst - kIdx - 1;
                        tail.offset = d.baseLen > 0 ? (kIdx + 1) % d.baseLen : 0;
                        en.pieces.push_back(tail);
                    }
                    if (knownPtr) {
                        en.hasKnownText = true;
                        en.knownText = *knownPtr;
                    }
                    em_.flatPiecesState.byCell[key] = en;
                    return true;
                }
                // 运行期下标/基底未知：总长已知时首次写即定长栈物化（运行期总量在 createSlice 定长门拒绝）
                return createSlice(key, indexExpr.a, d, true, iraw, byteOp, knownPtr);
            }
            // 总长运行期未知（含空串）：无法定长 alloca，拒绝跟踪走旧通道（禁运行期尺寸栈分配、禁上堆） 非 * 开头变量永远不能持有堆存储。
            Emitter::dynGone<void>("slowpath-flat-write-runtime-total");  // 慢路径桩：总长运行期未知（含空串）拒绝跟踪走旧通道，命中即崩溃
            return false;
        }


    }  // namespace detail
}  // namespace rp::cli
