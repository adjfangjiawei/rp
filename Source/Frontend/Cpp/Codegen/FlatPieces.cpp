#include "ValueEmitter.h"
#include "FlatPieces.h"
#include "StrCompare.h"
#include "LiteralSource.h"
#include "FlatPiecesInternal.h"

#include <algorithm>
#include <unordered_set>

// F: FlatPieces 发射器实现（声明与定版语义见 FlatPieces.h）。
// 方案 A 短串栈物化 / 长串三片补丁 / 第二次写与控制流入口统一物化，全在本文件；
// 扫描/描述在本文件；物化与补丁写见 FlatPiecesMaterialize.cpp，打印与控制流汇合见 FlatPiecesPrint.cpp。
// 其余文件仅分派调用（下标写入口、print 首位、名字读点、StrCompare 折叠/守卫、控制流入口与汇合）。
//
// 发射方言 nsw 纪律（本仓规范，2026-12-29 用户定案）：
// - 本文件一切 add/sub 等数术发射，能带 nsw 必须带 nsw，永远不得去掉；
// - 仅 sdiv/srem/ashr/udiv/urem/lshr 六类指令禁止带 nsw（方言映射层 w* 助手承担）；
// - 长度算术可由程序构造的 i64 溢出即 UB——这与「不做越界检查」同源：不运行期拦截，
//   已知静态范围在编译期以事实判定；绝不以去掉 nsw 换取回绕语义。
//
// 栈字符串恒不上堆、恒不定长之外（2026-12-29 用户定案，极恶低级bug 防复发）：
// - 非 * 开头变量永远不能持有堆存储（堆存储仅 * 变量持有）；一切物化恒当前函数栈帧
//   定长 alloca（编译期常量尺寸）；运行期尺寸的 alloca 与 @malloc 同为禁发射，
//   一律拒绝跟踪走旧通道或前端三片，禁以任何形态凑数；
// - 逃逸场景（元组存放/Return）栈缓冲不可逃逸：scanVar heapReq 在写入口与控制流预物化处
//   双双拒绝跟踪、走旧通道。

namespace rp::cli {
    namespace detail {


        std::string FlatPiecesEmitter::cellKeyOf(const Expr& e) {
            if (e.bindKind == VarBinding::Param) {
                Emitter::TVal ov;
                if (em_.inlineParamOf(e, ov)) return "";  // 内联形参无自有格，禁止 addrOfName 落 %scr
            }
            const std::string p = ValueEmitter(em_).addrOfName(e);
            if (p.empty()) return "";
            if (p[0] == '@') return Emitter::stripCopySuffix(p.substr(1));
            return p;
        }

        FlatEntry* FlatPiecesEmitter::entryOf(const std::string& key) {
            if (key.empty()) return nullptr;
            const auto it = em_.flatPiecesState.byCell.find(key);
            return it == em_.flatPiecesState.byCell.end() ? nullptr : &it->second;
        }

        bool FlatPiecesEmitter::entryEquals(const FlatEntry& a, const FlatEntry& b) {
            if (a.kind != b.kind || a.bufPtr != b.bufPtr || a.totalOp != b.totalOp ||
                a.totalConst != b.totalConst || a.hasKnownText != b.hasKnownText ||
                a.knownText != b.knownText || a.pieces.size() != b.pieces.size())
                return false;
            for (size_t i = 0; i < a.pieces.size(); ++i) {
                const FlatPiece& x = a.pieces[i];
                const FlatPiece& y = b.pieces[i];
                if (x.kind != y.kind || x.text != y.text || x.len != y.len || x.offset != y.offset ||
                    x.patchByteOp != y.patchByteOp)
                    return false;
            }
            return true;
        }

        // 初始化描述：变量唯一声明 →（Ref 穿透）→ 单 ↑ 重复初始化的基底长/总份数/总长/基底文本。
        FlatPiecesEmitter::Describe FlatPiecesEmitter::describeRepeatVar(const Expr& baseNameE) {
            Describe d;
            if (!em_.pf || baseNameE.parts.size() != 1) return d;
            const std::string& name = baseNameE.parts[0];
            const VarStmt* cand = nullptr;
            int count = 0;
            for (const VarStmt& vs : em_.pf->variables) {
                if (vs.name != name || vs.lhsParts.size() != 1) continue;
                ++count;
                cand = &vs;
            }
            if (count != 1 || !cand) return d;
            if (cand->form == VarForm::ImportBind) return d;
            if (cand->binding == VarBinding::Param || baseNameE.bindKind == VarBinding::Param) return d;
            if (!baseNameE.bindCellName.empty() && !cand->cellName.empty() &&
                baseNameE.bindCellName != cand->cellName)
                return d;
            if (baseNameE.bindKind != VarBinding::Unresolved && cand->binding != VarBinding::Unresolved &&
                baseNameE.bindKind != cand->binding)
                return d;
            const VarStmt* vs = cand;
            for (int depth = 0; depth < 5; ++depth) {
                if (vs->valueKind == VarValueKind::Ref && vs->valueParts.size() == 1) {
                    const VarStmt* nxt = nullptr;
                    int n2 = 0;
                    for (const VarStmt& o : em_.pf->variables) {
                        if (o.name != vs->valueParts[0] || o.lhsParts.size() != 1) continue;
                        ++n2;
                        nxt = &o;
                    }
                    if (n2 != 1 || !nxt || nxt == vs) return d;
                    vs = nxt;
                    continue;
                }
                break;
            }
            if (vs->valueKind != VarValueKind::Expr || vs->exprIndex < 0 ||
                vs->exprIndex >= (int)em_.pf->exprs.size())
                return d;
            const Expr* initE = &em_.pf->exprs[(size_t)vs->exprIndex];
            if (initE->kind == ExprKind::ArrowChain && initE->args.size() == 1 &&
                initE->args[0] >= 0 && initE->args[0] < (int)em_.pf->exprs.size())
                initE = &em_.pf->exprs[(size_t)initE->args[0]];
            if (initE->kind != ExprKind::ArrowSeg || initE->arrowRun != kUpRun || initE->b < 0 || initE->a < 0)
                return d;
            const Expr& seg = *initE;
            long long cnt = 0;
            long long copies = -1;
            if (ValueEmitter(em_).constIntOfExpr(seg.b, cnt))
                copies = cnt < 0 ? 0 : cnt + 1;
            {
                StrCompareEmitter sc(em_);
                std::string txt;
                if (sc.knownTextOf(seg.a, txt)) {
                    d.baseTextKnown = true;
                    d.baseText = txt;
                }
            }
            long long baseLen = -1;
            if (baseNameE.repBase >= 0)
                baseLen = baseNameE.repBase;
            else if (d.baseTextKnown)
                baseLen = (long long)d.baseText.size();
            else
                baseLen = em_.exprStrLen(seg.a);
            if (baseLen < 0) return d;
            if (d.baseTextKnown && (long long)d.baseText.size() != baseLen) d.baseTextKnown = false;
            long long totalConst = -1;
            if (baseNameE.strLen >= 0)
                totalConst = baseNameE.strLen;
            else if (copies >= 0) {
                const __int128 tot = (__int128)baseLen * copies;
                if (tot > (__int128)4000000000000000000LL) return d;
                totalConst = (long long)tot;
            }
            d.baseLen = baseLen;
            d.copies = copies;
            d.totalConst = totalConst;
            d.baseExprIdx = seg.a;
            d.ok = true;
            return d;
        }


        // 全文件保守扫描：跟踪准入否决项（整体写回/硬逃逸/补丁后拷贝/值位置整串 ↑）与写入上下文。
        FlatPiecesEmitter::ScanFlags FlatPiecesEmitter::scanVar(const std::string& name, long long patchLine) {
            ScanFlags fl;
            if (!em_.pf) {
                fl.hard = true;
                return fl;
            }
            const ParsedFile* pf = em_.pf;
            std::unordered_set<int> childIdxs;
            for (const Expr& ce : pf->exprs) {
                if (ce.a >= 0) childIdxs.insert(ce.a);
                if (ce.b >= 0) childIdxs.insert(ce.b);
                for (const int ai : ce.args)
                    if (ai >= 0) childIdxs.insert(ai);
            }
            std::unordered_set<int> printRoots;
            for (const Stmt& st : pf->stmts)
                if (st.kind == StmtKind::PrintStmt && st.expr >= 0) printRoots.insert(st.expr);
            // 语句上下文位：1=循环体 2=if 分支 4=switch case 体（扁平区间标记，嵌套自然叠加）
            std::vector<int> sctx(pf->stmts.size(), 0);
            const auto markRange = [&](int b, int e, int bit) {
                if (b < 0) return;
                for (int i = b; i < e && i < (int)sctx.size(); ++i) sctx[(size_t)i] |= bit;
            };
            for (const Stmt& st : pf->stmts) {
                if (st.kind == StmtKind::WhileStmt)
                    markRange(st.thenBegin, st.thenEnd, 1);
                else if (st.kind == StmtKind::IfStmt) {
                    markRange(st.thenBegin, st.thenEnd, 2);
                    markRange(st.elseBegin, st.elseEnd, 2);
                } else if (st.kind == StmtKind::SwitchStmt) {
                    for (const auto& c : st.cases) markRange(c.begin, c.end, 4);
                }
            }
            std::unordered_map<int, int> ectx;
            std::unordered_map<int, int> estmt;  // 表达式 -> 所在语句下标（根树归属，取首次）
            std::vector<int> nodes;
            const auto noteTree = [&](int root, int ctx, int stmtIdx) {
                nodes.clear();
                walkTree(pf, root, nodes);
                for (const int ei : nodes) {
                    ectx[ei] |= ctx;
                    if (!estmt.count(ei)) estmt[ei] = stmtIdx;
                }
            };
            for (size_t si = 0; si < pf->stmts.size(); ++si) {
                const Stmt& st = pf->stmts[si];
                const int base = sctx[si];
                const int sidx = (int)si;
                if (st.expr >= 0) noteTree(st.expr, base, sidx);
                if (st.cond >= 0) noteTree(st.cond, base | (st.kind == StmtKind::WhileStmt ? 1 : 0), sidx);
                for (const int ei : st.rangeEnds) noteTree(ei, base, sidx);
                for (const auto& c : st.cases)
                    for (const int ei : c.exprs) noteTree(ei, base, sidx);
                if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                    st.varIndex >= 0 && st.varIndex < (int)pf->variables.size()) {
                    const VarStmt& vs = pf->variables[(size_t)st.varIndex];
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) noteTree(vs.exprIndex, base, sidx);
                }
            }
            const auto ctxOf = [&](int ei) {
                const auto it = ectx.find(ei);
                return it == ectx.end() ? 0 : it->second;
            };
            // 首个下标写语句下标（扁平语句序 = 书写序）：直行拷贝在此之后才算补丁后拷贝（t=s 在写前不否决）
            int firstWriteStmt = -1;
            for (size_t si = 0; si < pf->stmts.size() && firstWriteStmt < 0; ++si) {
                const Stmt& st = pf->stmts[si];
                std::vector<int> roots;
                if (st.expr >= 0) roots.push_back(st.expr);
                if (st.cond >= 0) roots.push_back(st.cond);
                if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                    st.varIndex >= 0 && st.varIndex < (int)pf->variables.size()) {
                    const VarStmt& vs = pf->variables[(size_t)st.varIndex];
                    if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0) roots.push_back(vs.exprIndex);
                }
                for (const int r : roots) {
                    nodes.clear();
                    walkTree(pf, r, nodes);
                    for (const int ei : nodes) {
                        const Expr& e = pf->exprs[(size_t)ei];
                        if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf->exprs.size() &&
                            pf->exprs[(size_t)e.a].kind == ExprKind::Index && rootNameIs(pf, e.a, name)) {
                            firstWriteStmt = (int)si;
                            break;
                        }
                    }
                    if (firstWriteStmt >= 0) break;
                }
            }
            (void)patchLine;
            const auto recordRhs = [&](int stmtIdx, int ctx) {
                // 补丁后整体拷贝（x=s）已放行（原否决回落基底格通道错输出 Xb…）：补丁后读点经
                // valueOfName/entry 命中切片条目全宽承载，切片拷贝天然保留补丁字节，不再设 afterRhs。
                (void)stmtIdx; (void)ctx; (void)firstWriteStmt;
            };
            for (const Expr& e : pf->exprs) {
                switch (e.kind) {
                    case ExprKind::Assign: {
                        if (e.a >= 0 && rootNameIs(pf, e.a, name)) {
                            const Expr& tgt = pf->exprs[(size_t)e.a];
                            if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex)
                                fl.whole = true;
                            else if (tgt.kind == ExprKind::Index) {
                                const int c = ctxOf((int)(&e - &pf->exprs[0]));
                                if (c & 1) fl.loopWrite = true;
                                if (c & 2) fl.branchWrite = true;
                                if (c & 4) fl.switchWrite = true;
                            }
                        }
                        if (e.b >= 0 && e.b < (int)pf->exprs.size()) {
                            const Expr& rv = pf->exprs[(size_t)e.b];
                            if (rv.kind == ExprKind::Name && rv.parts.size() == 1 && rv.parts[0] == name) {
                                const int ei2 = (int)(&e - &pf->exprs[0]);
                                const auto sit = estmt.find(ei2);
                                recordRhs(sit == estmt.end() ? -1 : sit->second, ctxOf(ei2));
                            }
                        }
                        break;
                    }
                    case ExprKind::ArrowSeg: {
                        if (e.a < 0 || e.a >= (int)pf->exprs.size()) break;
                        const Expr& le = pf->exprs[(size_t)e.a];
                        if (le.kind != ExprKind::Name || le.parts.size() != 1 || le.parts[0] != name) break;
                        const int ei = (int)(&e - &pf->exprs[0]);
                        if (printRoots.count(ei)) {
                            long long cc = 0;
                            if (e.b < 0 || !ValueEmitter(em_).constIntOfExpr(e.b, cc) || cc < 0) fl.arrowValue = true;
                        } else if (!childIdxs.count(ei)) {
                            fl.whole = true;  // 语句写回形态
                        } else {
                            fl.arrowValue = true;  // 值位置整串重复（下标元素重复 a 为 Index 不在此列）
                        }
                        break;
                    }
                    case ExprKind::ArrowChain: {
                        const int ei = (int)(&e - &pf->exprs[0]);
                        for (const int ai : e.args) {
                            if (ai < 0 || ai >= (int)pf->exprs.size()) continue;
                            const Expr& sg = pf->exprs[(size_t)ai];
                            if (sg.kind != ExprKind::ArrowSeg || sg.a < 0 || sg.a >= (int)pf->exprs.size()) continue;
                            const Expr& le = pf->exprs[(size_t)sg.a];
                            if (le.kind == ExprKind::Name && le.parts.size() == 1 && le.parts[0] == name) {
                                if (childIdxs.count(ei)) fl.arrowValue = true;
                                else fl.whole = true;
                            }
                        }
                        break;
                    }
                    case ExprKind::Binary:
                        if ((BinOp)e.op == BinOp::Append && e.a >= 0 && rootNameIs(pf, e.a, name)) fl.whole = true;
                        break;
                    case ExprKind::Call: {
                        bool isAddr = false;
                        for (const std::string& p : e.parts)
                            if (p == "getaddress") isAddr = true;
                        if (isAddr)
                            for (const int ai : e.args)
                                if (treeContainsName(pf, ai, name)) fl.hard = true;
                        break;
                    }
                    case ExprKind::Tuple:
                        for (const int ai : e.args)
                            if (treeContainsName(pf, ai, name)) fl.heapReq = true;
                        break;
                    default:
                        break;
                }
            }
            for (size_t si = 0; si < pf->stmts.size(); ++si) {
                const Stmt& st = pf->stmts[si];
                const int ctx = sctx[si];
                if (st.kind == StmtKind::ReturnStmt && st.expr >= 0 && treeContainsName(pf, st.expr, name))
                    fl.heapReq = true;
                if (st.kind == StmtKind::DeleteStmt && st.deleteName == name) fl.hard = true;
                if (st.kind == StmtKind::DestructureStmt)
                    for (const int ni : st.destructureNames)
                        if (rootNameIs(pf, ni, name)) fl.whole = true;
                if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) &&
                    st.varIndex >= 0 && st.varIndex < (int)pf->variables.size()) {
                    const VarStmt& vs = pf->variables[(size_t)st.varIndex];
                    if (vs.valueKind == VarValueKind::Ref && vs.valueParts.size() == 1 &&
                        vs.valueParts[0] == name)
                        recordRhs((int)si, ctx);
                    else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                             vs.exprIndex < (int)pf->exprs.size()) {
                        const Expr& ie = pf->exprs[(size_t)vs.exprIndex];
                        if (ie.kind == ExprKind::Name && ie.parts.size() == 1 && ie.parts[0] == name)
                            recordRhs((int)si, ctx);
                    }
                }
            }
            // 变量表直扫：顶层变量语句不在 pf->stmts 中（无 VarDeclStmt 行），按变量位置行序判定补丁后拷贝
            for (size_t vi = 0; vi < pf->variables.size(); ++vi) {
                const VarStmt& vs = pf->variables[vi];
                bool rhsUse = false;
                if (vs.valueKind == VarValueKind::Ref && vs.valueParts.size() == 1 && vs.valueParts[0] == name)
                    rhsUse = true;
                else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                         vs.exprIndex < (int)pf->exprs.size()) {
                    const Expr& ie = pf->exprs[(size_t)vs.exprIndex];
                    rhsUse = ie.kind == ExprKind::Name && ie.parts.size() == 1 && ie.parts[0] == name;
                }
                if (!rhsUse) continue;
                int ctx = 0;
                for (size_t si = 0; si < pf->stmts.size(); ++si)
                    if (pf->stmts[si].varIndex == (int)vi) { ctx = sctx[si]; break; }
                (void)ctx; (void)patchLine;  // 补丁后拷贝放行（见 recordRhs 注释），不再否决
            }
            return fl;
        }

        std::string FlatPiecesEmitter::expandedText(const Describe& d, bool& ok) {
            ok = false;
            if (!d.baseTextKnown || d.copies < 0 || d.baseLen < 0) return "";
            const __int128 tot = (__int128)d.baseLen * d.copies;
            if (tot > kKnownTextCapF) return "";
            std::string out;
            out.reserve((size_t)tot);
            for (long long i = 0; i < d.copies; ++i) out += d.baseText;
            ok = true;
            return out;
        }

        bool FlatPiecesEmitter::piecesText(const std::vector<FlatPiece>& pieces, long long total, std::string& out) {
            if (total < 0 || total > kKnownTextCapF) return false;
            out.clear();
            out.reserve((size_t)total);
            for (const FlatPiece& pc : pieces) {
                if (pc.kind == FlatPiece::Kind::PatchByte) return false;
                if (pc.kind == FlatPiece::Kind::Raw) {
                    if ((long long)pc.text.size() != pc.len) return false;
                    out += pc.text;
                } else {
                    const long long bl = (long long)pc.text.size();
                    if (bl <= 0) {
                        if (pc.len > 0) return false;
                        continue;
                    }
                    for (long long i = 0; i < pc.len; ++i) out += pc.text[(size_t)((pc.offset + i) % bl)];
                }
            }
            return (long long)out.size() == total;
        }

        // 写入字节：字符串常量单字节/整数字面量在前端定值（返数字文本、isConstByte 置位），
        // 其余按原 byteOf 口径取运行期首字节/截断值；不可得返回空串（调用方拒绝跟踪走旧路径）。
    }  // namespace detail
}  // namespace rp::cli
