#include "FlatPieces.h"
#include "StrCompare.h"
#include "LiteralSource.h"

#include <algorithm>
#include <unordered_set>

// F: FlatPieces 发射器实现（声明与定版语义见 FlatPieces.h）。
// 方案 A 短串栈物化 / 长串三片补丁 / 第二次写与控制流入口统一物化，全在本文件；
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

        namespace {
            constexpr long long kStackSliceMax = 64;              // 方案 A 短串物化阈值（总长字节）
            constexpr long long kKnownTextCapF = 1LL << 20;       // 与 StrCompare kKnownTextCap 同口径
            constexpr long long kStackMaterializeMaxF = 1LL << 20;  // 定长栈物化上限（与上同口径；超限拒绝跟踪）
            constexpr long long kArrowPrintCopiesMax = 256;       // print 根 ↑ 展开份数上限（超限回落旧路径）
            const char* kUpRun = "\xE2\x86\x91";                   // ↑ 的 UTF-8
        }

        std::string FlatPiecesEmitter::cellKeyOf(const Expr& e) {
            if (e.bindKind == VarBinding::Param) {
                Emitter::TVal ov;
                if (em_.inlineParamOf(e, ov)) return "";  // 内联形参无自有格，禁止 addrOfName 落 %scr
            }
            const std::string p = em_.addrOfName(e);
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
            if (em_.constIntOfExpr(seg.b, cnt))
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

        namespace {
            // 跟随 Index/DotIndex 的 a 链找根 Name 是否为指定简单名
            bool rootNameIs(const ParsedFile* pf, int idx, const std::string& name) {
                if (!pf) return false;
                int guard = 0;
                while (idx >= 0 && idx < (int)pf->exprs.size() && guard++ < 64) {
                    const Expr& e = pf->exprs[(size_t)idx];
                    if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex) {
                        idx = e.a;
                        continue;
                    }
                    return e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name;
                }
                return false;
            }
            // 树内是否含指定简单名 Name 节点
            bool treeContainsName(const ParsedFile* pf, int root, const std::string& name) {
                if (!pf || root < 0) return false;
                std::unordered_set<int> seen;
                std::vector<int> stack{root};
                while (!stack.empty()) {
                    const int ei = stack.back();
                    stack.pop_back();
                    if (ei < 0 || ei >= (int)pf->exprs.size() || !seen.insert(ei).second) continue;
                    const Expr& e = pf->exprs[(size_t)ei];
                    if (e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name) return true;
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (const int ai : e.args) stack.push_back(ai);
                }
                return false;
            }
            void walkTree(const ParsedFile* pf, int root, std::vector<int>& out) {
                if (!pf || root < 0) return;
                std::unordered_set<int> seen;
                std::vector<int> stack{root};
                while (!stack.empty()) {
                    const int ei = stack.back();
                    stack.pop_back();
                    if (ei < 0 || ei >= (int)pf->exprs.size() || !seen.insert(ei).second) continue;
                    out.push_back(ei);
                    const Expr& e = pf->exprs[(size_t)ei];
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (const int ai : e.args) stack.push_back(ai);
                }
            }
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
                            if (e.b < 0 || !em_.constIntOfExpr(e.b, cc) || cc < 0) fl.arrowValue = true;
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
                const std::string p = em_.extractField("%rp.Str", val.v, 0);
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
            const std::string x = em_.int64OfT(val, valExpr);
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
                    if (kv.second.ptr == buf && em_.litEligible(kv.first)) { lse.materializeEntry(kv.first, kv.second); em_.litSourceState.byPtr.erase(kv.first); break; }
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
            const Emitter::CellInfo ci = em_.infoForPtr(cellPtr);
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
            Emitter::TVal bt = em_.loadTyped(cellPtr, ci);
            std::string knd;
            if (!em_.strFieldsOf(bt, baseExprIdx, p, lenOp, knd)) return false;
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
                const std::string cp0 = em_.addrOfName(em_.pf->exprs[(size_t)baseExprIdx]);
                auto it = em_.litSourceState.byPtr.find(cp0);
                if (it != em_.litSourceState.byPtr.end()) { if (em_.litEligible(cp0)) lse.materializeEntry(cp0, it->second); em_.litSourceState.byPtr.erase(it); }
            }
            const Expr& baseNameE = em_.pf->exprs[(size_t)baseExprIdx];
            const std::string cellPtr = em_.addrOfName(baseNameE);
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
                if (it != em_.litSourceState.byPtr.end()) { if (em_.litEligible(key)) lse.materializeEntry(key, it->second); em_.litSourceState.byPtr.erase(it); }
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
                    const std::string sym = em_.litSymFor(em_.fileId, 't', 0, pc.text, false);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(pc.text.size()) +
                             " x i8], ptr @" + sym + ", i64 0, i64 0");
                    em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + gp +
                             ", i64 " + std::to_string(pc.len) + ")");
                } else {
                    const long long bl = (long long)pc.text.size();
                    const std::string sym = em_.litSymFor(em_.fileId, 't', 0, pc.text, false);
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
            const std::string cellPtr = em_.addrOfName(baseE);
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

        void FlatPiecesEmitter::printRepeatSlice(const FlatPiece& pc) {
            if (pc.len <= 0) return;
            const long long bl = (long long)pc.text.size();
            if (bl <= 0) return;
            const std::string sym = em_.litSymFor(em_.fileId, 't', 0, pc.text, false);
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
                em_.emitOutBytes(src, std::to_string(first));
                rem -= first;
            }
            const long long full = bl > 0 ? rem / bl : 0;
            if (full > 0) em_.printRepLoop(basePtr, bl, std::to_string(full));
            const long long tail = bl > 0 ? rem % bl : 0;
            if (tail > 0) em_.emitOutBytes(basePtr, std::to_string(tail));
        }

        void FlatPiecesEmitter::printEntryValue(const FlatEntry& en) {
            if (en.kind == FlatEntry::Kind::Pieces) {
                for (const FlatPiece& pc : en.pieces) {
                    if (pc.len <= 0) continue;
                    if (pc.kind == FlatPiece::Kind::Raw) {
                        const std::string sym = em_.litSymFor(em_.fileId, 't', 0, pc.text, false);
                        const std::string gp = em_.fresh();
                        em_.line(gp + " = getelementptr inbounds [" + std::to_string(pc.text.size()) +
                                 " x i8], ptr @" + sym + ", i64 0, i64 0");
                        em_.emitOutBytes(gp, std::to_string(pc.len));
                    } else if (pc.kind == FlatPiece::Kind::PatchByte) {
                        em_.emitOutAppendByte(pc.patchByteOp);  // 单字节：光标编译期已知直落位，否则一次判定
                    } else {
                        printRepeatSlice(pc);
                    }
                }
                return;
            }
            if (!en.bufPtr.empty() && en.totalOp != "0") em_.emitOutBytes(en.bufPtr, en.totalOp);
        }

        bool FlatPiecesEmitter::tryPrintPieces(const Stmt& s) {
            if (!em_.pf || s.expr < 0 || s.expr >= (int)em_.pf->exprs.size()) return false;
            const Expr& e = em_.pf->exprs[(size_t)s.expr];
            if (e.kind == ExprKind::Name && e.parts.size() == 1) {
                const std::string key = cellKeyOf(e);
                FlatEntry* en = entryOf(key);
                if (!en) return false;
                printEntryValue(*en);
                em_.emitOutTextChunk("\n");
                return true;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == kUpRun && e.b >= 0 && e.a >= 0 &&
                e.a < (int)em_.pf->exprs.size()) {
                const Expr& baseE = em_.pf->exprs[(size_t)e.a];
                if (baseE.kind != ExprKind::Name || baseE.parts.size() != 1) { Emitter::dynGone<void>("slowpath-flat-print-baseform"); return false; }  // 慢路径桩：重复打印基底非单名走通用打印路径
                long long cnt = 0;
                if (!em_.constIntOfExpr(e.b, cnt) || cnt < 0 || cnt + 1 > kArrowPrintCopiesMax) { Emitter::dynGone<void>("slowpath-flat-print-copies"); return false; }  // 慢路径桩：print 根 ↑ 份数非常量/超上限，回落旧打印路径
                const std::string key = cellKeyOf(baseE);
                FlatEntry* en = entryOf(key);
                if (!en) { Emitter::dynGone<void>("slowpath-flat-print-noentry"); return false; }  // 慢路径桩：重复打印基底无跟踪条目走通用打印路径
                for (long long r = 0; r <= cnt; ++r) printEntryValue(*en);
                em_.emitOutTextChunk("\n");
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
            out = em_.makeStrFromParts(en->bufPtr, en->totalOp, 2);  // 栈自有缓冲（aux=2；禁上堆） 非 * 开头变量永远不能持有堆存储。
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
                if (it != em_.litSourceState.byPtr.end()) { if (em_.litEligible(tgtKey)) lse.materializeEntry(tgtKey, it->second); em_.litSourceState.byPtr.erase(it); }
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
