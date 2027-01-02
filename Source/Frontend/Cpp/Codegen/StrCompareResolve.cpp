#include "ValueEmitter.h"
// 编译期已知文本解析（StrCompareEmitter 解析组）：变量/重复基底的已知文本回溯、
// ord 常量与 RepFacts；附字面量池修剪（pruneDeadLitPools，原在 StrCompare.cpp）。
// 比较发射组在 StrCompare.cpp，共享助手在 StrCompareInternal.h。
#include "StrCompare.h"
#include "StrCompareInternal.h"
#include "FlatPieces.h"

#include <cctype>
#include <numeric>
#include <unordered_set>

namespace rp::cli {
    namespace detail {

        int StrCompareEmitter::knownOrd(const std::string& a, const std::string& b) {
            const size_t n = a.size() < b.size() ? a.size() : b.size();
            for (size_t i = 0; i < n; ++i) {
                const auto ca = (unsigned char)a[i], cb = (unsigned char)b[i];
                if (ca != cb) return ca < cb ? -1 : 1;
            }
            if (a.size() == b.size()) return 0;
            return a.size() < b.size() ? -1 : 1;
        }

        bool StrCompareEmitter::varWrittenElsewhere(const std::string& name) const {
            if (!em_.pf) return true;
            const ParsedFile* pf = em_.pf;
            // 被其它表达式引用的 ArrowSeg 是以变量为基底的重复值视图(读);
            // 无人引用的 ArrowSeg 是语句形态重复写回(写); 裸 ↑(b<0) 恒为就地写回
            std::unordered_set<int> childIdxs;
            for (const Expr& ce : pf->exprs) {
                if (ce.a >= 0) childIdxs.insert(ce.a);
                if (ce.b >= 0) childIdxs.insert(ce.b);
                for (const int ai : ce.args)
                    if (ai >= 0) childIdxs.insert(ai);
            }
            for (size_t ei = 0; ei < pf->exprs.size(); ++ei) {
                const Expr& e = pf->exprs[ei];
                switch (e.kind) {
                    case ExprKind::Assign:
                        if (e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
                        break;
                    case ExprKind::ArrowSeg:
                        if (e.b >= 0 && childIdxs.count((int)ei)) break;  // 值视图读, 非写
                        // 下标读为基底的带次数 ↑ 是读重复（值位置定版: 读元素值重复, 不写基底变量）;
                        // 裸 ↑(b<0) 是就地自增写回, 仍判写
                        if (e.b >= 0 && e.a >= 0 && pf->exprs[(size_t)e.a].kind == ExprKind::Index) break;
                        if (e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
                        break;
                    case ExprKind::ArrowChain:
                        if (childIdxs.count((int)ei)) break;  // 值视图读, 非写
                        if (!e.args.empty() && baseNameOf(pf, e.args[0], 0) == name) return true;
                        break;
                    case ExprKind::Binary:  // ←←← 追加就地改写
                        if ((BinOp)e.op == BinOp::Append && e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
                        break;
                    case ExprKind::Call: {
                        bool isAddr = false;
                        for (const std::string& p : e.parts)
                            if (p == "getaddress") isAddr = true;
                        for (const int ai : e.args) {
                            if (ai < 0 || ai >= (int)pf->exprs.size()) continue;
                            const Expr& arg = pf->exprs[(size_t)ai];
                            // 作实参传递可能被 ↑ 引用参/unique 语义在调用外改写，保守判写；
                            // 取址同样判写（地址值可能被持有方观察/改写）
                            if (arg.kind == ExprKind::Name && arg.parts.size() == 1 && arg.parts[0] == name) return true;
                            if (containsArrowOn(pf, ai, name, 0)) return true;
                            if (isAddr && containsName(pf, ai, name, 0)) return true;
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
            return false;
        }

        bool StrCompareEmitter::resolveVarByName(const std::string& name, const Expr& read, int depth,
                                                 std::string& out) {
            if (!em_.pf || depth > 24) return false;
            const VarStmt* cand = nullptr;
            int count = 0;
            for (const VarStmt& vs : em_.pf->variables) {
                if (vs.name != name || vs.lhsParts.size() != 1) continue;
                ++count;
                cand = &vs;
            }
            if (count != 1 || !cand) return false;  // 多次声明/赋值同名 → 保守不可决定
            if (cand->form == VarForm::ImportBind) return false;
            if (cand->binding == VarBinding::Param || read.bindKind == VarBinding::Param) return false;  // 形参内容按实参定, 不静态折
            // 与读点绑定对齐（绑定回填存在时须一致，防同名异格误配）
            if (!read.bindCellName.empty() && !cand->cellName.empty() && read.bindCellName != cand->cellName)
                return false;
            if (read.bindKind != VarBinding::Unresolved && cand->binding != VarBinding::Unresolved &&
                read.bindKind != cand->binding)
                return false;
            if (varWrittenElsewhere(name)) return false;
            switch (cand->valueKind) {
                case VarValueKind::BasicLit:
                    if ((cand->basicKind == BasicKind::String || cand->basicKind == BasicKind::Bytes) &&
                        cand->textValue.size() <= kKnownTextCap) {
                        out = cand->textValue;
                        return true;
                    }
                    return false;
                case VarValueKind::Ref: {
                    if (cand->valueParts.size() != 1) return false;
                    static const Expr kNoRead{};
                    return resolveVarByName(cand->valueParts[0], kNoRead, depth + 1, out);
                }
                case VarValueKind::Expr:
                    return cand->exprIndex >= 0 && resolveKnownText(cand->exprIndex, depth + 1, out);
                default:
                    return false;
            }
        }

        bool StrCompareEmitter::resolveKnownText(int idx, int depth, std::string& out) {
            if (!em_.pf || idx < 0 || idx >= (int)em_.pf->exprs.size() || depth > 24) return false;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            switch (e.kind) {
                case ExprKind::Literal:
                    if ((e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes) &&
                        e.textValue.size() <= kKnownTextCap) {
                        out = e.textValue;
                        return true;
                    }
                    return false;
                case ExprKind::Name:
                    if (e.parts.size() != 1) return false;
                    if (FlatPiecesEmitter(em_).knownTextOfName(idx, out)) return true;  // F: 三片/切片已知文本
                    return resolveVarByName(e.parts[0], e, depth, out);
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add || e.a < 0 || e.b < 0) return false;
                    std::string a, b;
                    if (!resolveKnownText(e.a, depth + 1, a) || !resolveKnownText(e.b, depth + 1, b)) return false;
                    if (a.size() + b.size() > kKnownTextCap) return false;
                    out = a + b;
                    return true;
                }
                case ExprKind::Index: {
                    // 下标读内容: string 基底内容已知 + 常量下标界内 → 单字符（嵌套下标自递归）
                    if (e.a < 0 || e.b < 0 || em_.singleTypeOf(e.a) != "string") return false;
                    std::string base;
                    if (!resolveKnownText(e.a, depth + 1, base)) return false;
                    long long k = 0;
                    if (!evalConstIndex(e.b, k, 0)) return false;
                    if (k < 0 || (unsigned long long)k >= base.size()) return false;
                    out.assign(1, base[(size_t)k]);
                    return true;
                }
                case ExprKind::ArrowChain:
                    if (e.args.size() == 1) return resolveKnownText(e.args[0], depth + 1, out);
                    return false;
                case ExprKind::ArrowSeg: {
                    // 虚拟重复视图静态折叠: 单 ↑ 组、次数静态、基底内容已知时按总份数展开求内容。
                    // 裸 ↑(b<0) 是就地写回语句形态, 语义有副作用, 保守不折叠。
                    if (e.a < 0 || e.b < 0 || e.repRuntime) return false;
                    if (e.arrowRun.size() != 3 || (unsigned char)e.arrowRun[0] != 0xE2 || (unsigned char)e.arrowRun[1] != 0x86 || (unsigned char)e.arrowRun[2] != 0x91) return false;  // 仅单 ↑ 组
                    std::string base;
                    if (!resolveKnownText(e.a, depth + 1, base)) return false;
                    if (base.empty()) { out.clear(); return true; }  // 空基底重复恒为空
                    // 总长以计数直算为准: 基底内容已解析、次数静态时 |base|*(cnt+1) 即地面真值
                    // (注解 repFactor 在变量基底形态下有双倍计算的历史口径, 只作兜底)
                    long long total = -1;
                    long long cnt = 0;
                    if (ValueEmitter(em_).constIntOfExpr(e.b, cnt)) {
                        total = (long long)base.size() * (cnt < 0 ? 0 : cnt + 1);
                    } else if (e.strLen >= 0) {
                        total = e.strLen;
                    } else if (e.repFactor >= 0 && e.repBase >= 0) {
                        total = e.repBase * e.repFactor;
                    }
                    if (total < 0 || total % (long long)base.size() != 0) return false;
                    if (total > (long long)kKnownTextCap) return false;
                    out.clear();
                    out.reserve((size_t)total);
                    for (long long i = 0; i < total / (long long)base.size(); ++i) out += base;
                    return true;
                }
                default:
                    return false;
            }
        }

        bool StrCompareEmitter::resolveRepBaseText(int idx, int depth, std::string& out) {
            if (!em_.pf || idx < 0 || idx >= (int)em_.pf->exprs.size() || depth > 24) return false;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::ArrowSeg)
                return e.a >= 0 && resolveKnownText(e.a, depth + 1, out);
            if (e.kind == ExprKind::ArrowChain && e.args.size() == 1)
                return resolveRepBaseText(e.args[0], depth + 1, out);
            if (e.kind != ExprKind::Name || e.parts.size() != 1) return false;
            const std::string& name = e.parts[0];
            const VarStmt* cand = nullptr;
            int count = 0;
            for (const VarStmt& vs : em_.pf->variables) {
                if (vs.name != name || vs.lhsParts.size() != 1) continue;
                ++count;
                cand = &vs;
            }
            if (count != 1 || !cand || cand->form == VarForm::ImportBind) return false;
            if (!e.bindCellName.empty() && !cand->cellName.empty() && e.bindCellName != cand->cellName)
                return false;
            if (e.bindKind != VarBinding::Unresolved && cand->binding != VarBinding::Unresolved &&
                e.bindKind != cand->binding)
                return false;
            if (varWrittenElsewhere(name)) return false;
            if (cand->valueKind != VarValueKind::Expr || cand->exprIndex < 0) return false;
            const Expr& ie = em_.pf->exprs[(size_t)cand->exprIndex];
            if (ie.kind == ExprKind::ArrowSeg)
                return ie.a >= 0 && resolveKnownText(ie.a, depth + 1, out);
            if (ie.kind == ExprKind::ArrowChain && ie.args.size() == 1)
                return resolveRepBaseText(ie.args[0], depth + 1, out);
            return false;
        }

        StrCompareEmitter::RepFacts StrCompareEmitter::repFactsOf(const Emitter::TVal& t, int exprIdx) {
            RepFacts fr;
            if (FlatPiecesEmitter(em_).hasEntry(exprIdx)) return fr;  // F: 跟踪变量按切片比较，不走虚拟图案
            long long bl = t.repBase;
            if (bl < 0 && em_.pf && exprIdx >= 0 && exprIdx < (int)em_.pf->exprs.size())
                bl = em_.pf->exprs[(size_t)exprIdx].repBase;
            fr.baseLen = bl;
            fr.virt = bl >= 0;
            if (fr.virt && resolveRepBaseText(exprIdx, 0, fr.baseText) &&
                (long long)fr.baseText.size() == bl)
                fr.baseKnown = true;
            return fr;
        }

        std::string pruneDeadLitPools(const std::string& pending, const std::string& body) {
            if (pending.empty()) return pending;
            const auto refCount = [](const std::string& needle, const std::string& text) {
                size_t n = 0, p = 0;
                while ((p = text.find(needle, p)) != std::string::npos) {
                    const char c = p + needle.size() < text.size() ? text[p + needle.size()] : '\0';
                    const auto cu = (unsigned char)c;
                    if (!std::isalnum(cu) && c != '_' && c != '$') ++n;
                    p += needle.size();
                }
                return n;
            };
            std::string out;
            size_t pos = 0;
            while (pos <= pending.size()) {
                const size_t eol = pending.find('\n', pos);
                const std::string line =
                    pending.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
                bool keep = true;
                if (line.rfind("@rpS$", 0) == 0) {
                    const size_t sp = line.find(' ');
                    if (sp != std::string::npos) {
                        const std::string needle = line.substr(0, sp);  // "@符号"
                        // 本体零引用且 pending 内仅自身定义行一处出现 → 死池，整行裁掉
                        if (refCount(needle, body) == 0 && refCount(needle, pending) <= 1) keep = false;
                    }
                }
                if (keep) {
                    out += line;
                    out += '\n';
                }
                if (eol == std::string::npos) break;
                pos = eol + 1;
                if (pos == pending.size()) break;  // 末尾换行后无空行可处理
            }
            return out;
        }

    }  // namespace detail
}  // namespace rp::cli
