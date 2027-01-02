#include "StrCompare.h"
#include "FlatPieces.h"

#include <cctype>
#include <numeric>
#include <unordered_set>

namespace rp::cli {
    namespace detail {
        namespace {
            constexpr size_t kKnownTextCap = 1u << 20;  // 可决定内容物化上限（防编译期爆炸）

            // 表达式子树是否含对 name 的简单名读（取址逃逸判定用）
            bool containsName(const ParsedFile* pf, int idx, const std::string& name, int depth) {
                if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Name && e.parts.size() == 1 && e.parts[0] == name) return true;
                if (containsName(pf, e.a, name, depth + 1) || containsName(pf, e.b, name, depth + 1)) return true;
                for (const int ai : e.args)
                    if (containsName(pf, ai, name, depth + 1)) return true;
                return false;
            }

            // 写目标的基名：沿 Index/DotIndex 的基链下探（s[0]=… 这类就地改写也算写 s）
            std::string baseNameOf(const ParsedFile* pf, int idx, int depth) {
                if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return {};
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Name)
                    return e.parts.size() == 1 ? e.parts[0] : std::string();
                if (e.kind == ExprKind::Index || e.kind == ExprKind::DotIndex)
                    return baseNameOf(pf, e.a, depth + 1);
                return {};
            }
            // 子树是否含以 name 为根的 ↑/↑链（作实参时可能经形参写回，保守判写）
            bool containsArrowOn(const ParsedFile* pf, int idx, const std::string& name, int depth) {
                if (!pf || idx < 0 || idx >= (int)pf->exprs.size() || depth > 32) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
                if (e.kind == ExprKind::ArrowChain && !e.args.empty() && baseNameOf(pf, e.args[0], 0) == name) return true;
                if (containsArrowOn(pf, e.a, name, depth + 1) || containsArrowOn(pf, e.b, name, depth + 1)) return true;
                for (const int ai : e.args)
                    if (containsArrowOn(pf, ai, name, depth + 1)) return true;
                return false;
            }
        }  // namespace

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
                    if (em_.constIntOfExpr(e.b, cnt)) {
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

        std::string StrCompareEmitter::emitPatternEq(const std::string& p, const std::string& pattern) {
            const long long len = (long long)pattern.size();
            const auto load = [&](const char* ty, const std::string& ptr) {
                const std::string r = em_.fresh();
                em_.line(r + " = load " + ty + ", ptr " + ptr + ", align 1");
                return r;
            };
            const auto gep = [&](const std::string& ptr, long long off) {
                if (off == 0) return ptr;
                const std::string r = em_.fresh();
                em_.line(r + " = getelementptr i8, ptr " + ptr + ", i64 " + std::to_string(off));
                return r;
            };
            if (len >= 8) {
                // 已知图案常量: 两次重叠 i64 读与图案常量异或, 小端序打包(目标均为小端机型)
                const auto pack = [&](size_t off) {
                    unsigned long long v = 0;
                    for (int i = 7; i >= 0; --i) v = (v << 8) | (unsigned char)pattern[off + (size_t)i];
                    return v;
                };
                const std::string ha = load("i64", p);
                std::string d = em_.fresh();
                em_.line(d + " = xor i64 " + ha + ", " + std::to_string((long long)pack(0)));
                if (len > 8) {
                    const std::string ta = load("i64", gep(p, len - 8));
                    const std::string d2 = em_.fresh();
                    em_.line(d2 + " = xor i64 " + ta + ", " + std::to_string((long long)pack((size_t)(len - 8))));
                    const std::string o = em_.fresh();
                    em_.line(o + " = or i64 " + d + ", " + d2);
                    d = o;
                }
                const std::string eq = em_.fresh();
                em_.line(eq + " = icmp eq i64 " + d + ", 0");
                return eq;
            }
            std::string acc = "0";
            for (long long i = 0; i < len; ++i) {
                const std::string xa = load("i8", gep(p, i));
                long long bv = (unsigned char)pattern[(size_t)i];
                if (bv > 127) bv -= 256;
                const std::string d = em_.fresh();
                em_.line(d + " = xor i8 " + xa + ", " + std::to_string(bv));
                const std::string o = em_.fresh();
                em_.line(o + " = or i8 " + acc + ", " + d);
                acc = o;
            }
            const std::string eq = em_.fresh();
            em_.line(eq + " = icmp eq i8 " + acc + ", 0");
            return eq;
        }

        bool StrCompareEmitter::emitVirtVsDynEq(const std::string& repPtr, const std::string& repLen,
                                                const std::string& dynPtr, const std::string& dynLen,
                                                const RepFacts& fr, std::string& eq) {
            if (fr.baseLen < 0) return false;
            if (fr.baseLen == 0) {
                eq = em_.fresh();
                em_.line(eq + " = icmp eq i64 " + dynLen + ", 0");
                return true;
            }
            long long totalConst = -1;
            const bool totalKnown = Emitter::parseConstLen(repLen, totalConst) && totalConst > 0;
            if (totalKnown && totalConst <= 16 && fr.baseKnown) {
                // 基底字节已知且总长小: 图案在编译期展开为常量, 只读对侧内存(其分配足长)
                std::string pat;
                while ((long long)pat.size() < totalConst) pat += fr.baseText;
                pat.resize((size_t)totalConst);
                const std::string le = em_.fresh();
                em_.line(le + " = icmp eq i64 " + dynLen + ", " + std::to_string(totalConst));
                const std::string ce = emitPatternEq(dynPtr, pat);
                eq = em_.fresh();
                em_.line(eq + " = and i1 " + le + ", " + ce);
                return true;
            }
            // 自周期比对: 对侧 == 基底重复 k 份  ⇔  对侧首块 == 基底 且 对侧[baseLen:] 与对侧[:-baseLen] 逐字节同
            // 只读基底首块(足长)与对侧自身, 虚拟侧永不被展开读; 长度参数全部钳制非负/不越短侧
            const std::string bl = std::to_string(fr.baseLen);
            const std::string lenEq = em_.fresh();
            em_.line(lenEq + " = icmp eq i64 " + repLen + ", " + dynLen);
            const std::string lt = em_.fresh();
            em_.line(lt + " = icmp ult i64 " + dynLen + ", " + bl);
            const std::string firstLen = em_.fresh();
            em_.line(firstLen + " = select i1 " + lt + ", i64 " + dynLen + ", i64 " + bl);
            const std::string c1 = emitBcmpEq(dynPtr, repPtr, firstLen);
            const std::string df = em_.fresh();
            em_.line(df + " = sub i64 " + dynLen + ", " + bl);
            const std::string pos = em_.fresh();
            em_.line(pos + " = icmp sgt i64 " + df + ", 0");
            const std::string len2 = em_.fresh();
            em_.line(len2 + " = select i1 " + pos + ", i64 " + df + ", i64 0");
            const std::string tailPtr = em_.fresh();
            em_.line(tailPtr + " = getelementptr i8, ptr " + dynPtr + ", i64 " + bl);
            const std::string c2 = emitBcmpEq(dynPtr, tailPtr, len2);
            const std::string a1 = em_.fresh();
            em_.line(a1 + " = and i1 " + lenEq + ", " + c1);
            eq = em_.fresh();
            em_.line(eq + " = and i1 " + a1 + ", " + c2);
            return true;
        }

        bool StrCompareEmitter::emitBothVirtualEq(const std::string& pa, const std::string& la,
                                                  const std::string& pb, const std::string& lb,
                                                  const RepFacts& ra, const RepFacts& rb, std::string& eq) {
            const long long p = ra.baseLen, q = rb.baseLen;
            if (p <= 0 || q <= 0) return false;
            long long ta = -1, tb = -1;
            const bool ka = Emitter::parseConstLen(la, ta) && ta >= 0;
            const bool kb = Emitter::parseConstLen(lb, tb) && tb >= 0;
            if (ka && kb && ta != tb) { eq = "false"; return true; }
            // Fine-Wilf: 两侧周期分别为 p、q, 只需在前 p+q-gcd(p,q) 个位置上一致即全长一致
            long long m = p + q - std::gcd(p, q);
            bool runtimeMask = false;
            if (ka && kb) {
                if (ta < m) m = ta;
            } else {
                runtimeMask = true;  // 总长运行期: 超出逻辑长的位置以 select 掩掉
            }
            if (m > 64) return false;  // 前缀过长回退旧路(既有容忍度), 不逐字节展开
            const std::string lenEq = em_.fresh();
            em_.line(lenEq + " = icmp eq i64 " + la + ", " + lb);
            const auto load = [&](const std::string& ptr, long long off) {
                std::string gp = ptr;
                if (off > 0) {
                    gp = em_.fresh();
                    em_.line(gp + " = getelementptr i8, ptr " + ptr + ", i64 " + std::to_string(off));
                }
                const std::string r = em_.fresh();
                em_.line(r + " = load i8, ptr " + gp + ", align 1");
                return r;
            };
            std::string acc = "0";
            for (long long i = 0; i < m; ++i) {
                const std::string xa = load(pa, i % p), xb = load(pb, i % q);
                std::string d = em_.fresh();
                em_.line(d + " = xor i8 " + xa + ", " + xb);
                if (runtimeMask) {
                    const std::string cond = em_.fresh();
                    em_.line(cond + " = icmp ult i64 " + std::to_string(i) + ", " + la);
                    const std::string sd = em_.fresh();
                    em_.line(sd + " = select i1 " + cond + ", i8 " + d + ", i8 0");
                    d = sd;
                }
                const std::string o = em_.fresh();
                em_.line(o + " = or i8 " + acc + ", " + d);
                acc = o;
            }
            const std::string ce = em_.fresh();
            em_.line(ce + " = icmp eq i8 " + acc + ", 0");
            eq = em_.fresh();
            em_.line(eq + " = and i1 " + lenEq + ", " + ce);
            return true;
        }

        bool StrCompareEmitter::samePureVarRead(int x, int y) const {
            if (!em_.pf || x < 0 || y < 0 || x >= (int)em_.pf->exprs.size() || y >= (int)em_.pf->exprs.size())
                return false;
            const Expr& a = em_.pf->exprs[(size_t)x];
            const Expr& b = em_.pf->exprs[(size_t)y];
            return a.kind == ExprKind::Name && b.kind == ExprKind::Name && !a.parts.empty() &&
                   a.parts == b.parts && a.bindCellName == b.bindCellName && a.bindKind == b.bindKind &&
                   a.encFunc == b.encFunc;
        }

        bool StrCompareEmitter::tryEmitDecidable(int cmpIdx, const Expr& e, Emitter::TVal& out) {
            if (!em_.pf || e.args.size() != 2 || e.ops.size() != 1) return false;
            if (em_.singleTypeOf(cmpIdx) != "bool") return false;
            const std::string ta = em_.singleTypeOf(e.args[0]), tb = em_.singleTypeOf(e.args[1]);
            if (ta != tb || (ta != "string" && ta != "bytes")) return false;
            const int code = e.ops[0];  // CmpOp: 0=Eq 1=Ne 2=Lt 3=Gt 4=Le 5=Ge
            int ord = 0;
            std::string a, b;
            if (resolveKnownText(e.args[0], 0, a) && resolveKnownText(e.args[1], 0, b)) {
                ord = knownOrd(a, b);
            } else if (samePureVarRead(e.args[0], e.args[1])) {
                ord = 0;  // 同一纯变量自比：无中间写入，两次读得同值
            } else {
                return false;
            }
            bool res = false;
            switch (code) {
                case 0: res = ord == 0; break;
                case 1: res = ord != 0; break;
                case 2: res = ord < 0; break;
                case 3: res = ord > 0; break;
                case 4: res = ord <= 0; break;
                case 5: res = ord >= 0; break;
                default: return false;
            }
            out = em_.makeBoolT(res ? "true" : "false");
            return true;
        }

        bool StrCompareEmitter::evalConstIndex(int idx, long long& out, int depth) {
            if (depth > 16 || idx < 0 || !em_.pf || idx >= (int)em_.pf->exprs.size()) return false;
            if (em_.constIntOf(idx, out)) return true;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Unary && e.op == (uint8_t)UnOp::Neg && e.a >= 0) {
                long long v = 0;
                if (!evalConstIndex(e.a, v, depth + 1) || v == LLONG_MIN) return false;
                out = -v;
                return true;
            }
            if (e.kind != ExprKind::Binary || e.a < 0 || e.b < 0) return false;
            long long x = 0, y = 0;
            if (!evalConstIndex(e.a, x, depth + 1) || !evalConstIndex(e.b, y, depth + 1)) return false;
            __int128 r = 0;
            switch ((BinOp)e.op) {
                case BinOp::Add: r = (__int128)x + y; break;
                case BinOp::Sub: r = (__int128)x - y; break;
                case BinOp::Mul: r = (__int128)x * y; break;
                case BinOp::DivInt: if (y == 0) return false; r = (__int128)x / y; break;
                case BinOp::Mod: if (y == 0) return false; r = (__int128)x % y; break;
                default: return false;
            }
            if (r < (__int128)LLONG_MIN || r > (__int128)LLONG_MAX) return false;
            out = (long long)r;
            return true;
        }

        bool StrCompareEmitter::knownTextOf(int idx, std::string& out) {
            return resolveKnownText(idx, 0, out);
        }

        bool StrCompareEmitter::tryEmitKnownString(int exprIdx, Emitter::TVal& out) {
            std::string text;
            if (!resolveKnownText(exprIdx, 0, text)) return false;
            const bool isBytes = em_.singleTypeOf(exprIdx) == "bytes";
            const std::string sym = em_.litSymFor(em_.fileId, isBytes ? 'B' : 'S', 0, text, isBytes);
            out = em_.makeLiteralT(isBytes ? BasicKind::Bytes : BasicKind::String, "", 0.0, false, text, sym,
                                   isBytes ? "bytes" : "string");
            return true;
        }

        bool StrCompareEmitter::tryEmitConstIndex(const Expr& e, Emitter::TVal& out) {
            if (!em_.pf || e.a < 0 || e.b < 0) return false;
            std::string content;
            if (!resolveKnownText(e.a, 0, content)) return false;
            long long k = 0;
            if (!evalConstIndex(e.b, k, 0)) return false;
            if (k < 0 || (unsigned long long)k >= content.size()) return false;
            if (em_.singleTypeOf(e.a) == "bytes") {
                // bytes 常量下标读折叠为整数字面量(print 98 形态, 与 string 单字符折叠同口径)
                out = em_.makeLiteralT(BasicKind::Int, std::to_string((unsigned char)content[(size_t)k]), 0.0, false, "", "", "int-64");
                return true;
            }
            const std::string ch(1, content[(size_t)k]);
            const std::string sym = em_.litSymFor(em_.fileId, 'S', 0, ch, false);
            out = em_.makeLiteralT(BasicKind::String, "", 0.0, false, ch, sym, "string");
            return true;
        }

        void StrCompareEmitter::ensureBcmpDecl() {
            // 不用 @llvm.bcmp 内建：LLVM 20.1.8 的 SelectionDAG 不降级该内建（llc 实测留
            // 未定义符号 llvm.bcmp.p0.p0.i64，链接必失败），改用普通 bcmp 库调用（glibc 导出）。
            if (em_.declaredSyms.insert("bcmp").second)
                em_.pending += "declare i32 @bcmp(ptr, ptr, i64)\n";
        }

        std::string StrCompareEmitter::emitBcmpEq(const std::string& pa, const std::string& pb,
                                                  const std::string& n) {
            ensureBcmpDecl();
            const std::string r = em_.fresh();
            em_.line(r + " = call i32 @bcmp(ptr " + pa + ", ptr " + pb + ", i64 " + n + ")");
            const std::string eq = em_.fresh();
            em_.line(eq + " = icmp eq i32 " + r + ", 0");
            return eq;
        }

        std::string StrCompareEmitter::emitInlineShortEq(const std::string& pa, const std::string& pb,
                                                         long long len) {
            const auto load = [&](const char* ty, const std::string& p) {
                const std::string r = em_.fresh();
                em_.line(r + " = load " + ty + ", ptr " + p + ", align 1");
                return r;
            };
            const auto gep = [&](const std::string& p, long long off) {
                if (off == 0) return p;
                const std::string r = em_.fresh();
                // 不带 inbounds：虚拟重复值的描述符基底可能短于逻辑长度，inbounds 越界即 poison，
                // O2 passes 会据此删后续打印；普通 gep 与旧 memcmp 路的容忍度一致
                em_.line(r + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string(off));
                return r;
            };
            if (len >= 8) {
                // 重叠宽读：首 8 字节 + 尾 8 字节全覆盖 [0,len)，永不越界（len==8 时尾读即首读）
                const std::string ha = load("i64", pa), hb = load("i64", pb);
                std::string d = em_.fresh();
                em_.line(d + " = xor i64 " + ha + ", " + hb);
                if (len > 8) {
                    const std::string ta = load("i64", gep(pa, len - 8)), tb = load("i64", gep(pb, len - 8));
                    const std::string d2 = em_.fresh();
                    em_.line(d2 + " = xor i64 " + ta + ", " + tb);
                    const std::string o = em_.fresh();
                    em_.line(o + " = or i64 " + d + ", " + d2);
                    d = o;
                }
                const std::string eq = em_.fresh();
                em_.line(eq + " = icmp eq i64 " + d + ", 0");
                return eq;
            }
            // 1..7 字节首尾重叠宽读（4..7 用 i32、2..3 用 i16、1 用 i8）：覆盖 [0,len) 且永不越界
            const char* wty = len >= 4 ? "i32" : (len >= 2 ? "i16" : "i8");
            const long long wlen = len >= 4 ? 4 : (len >= 2 ? 2 : 1);
            const std::string ha = load(wty, pa), hb = load(wty, pb);
            std::string d = em_.fresh();
            em_.line(d + " = xor " + wty + " " + ha + ", " + hb);
            if (len > wlen) {
                const std::string ta = load(wty, gep(pa, len - wlen)), tb = load(wty, gep(pb, len - wlen));
                const std::string d2 = em_.fresh();
                em_.line(d2 + " = xor " + wty + " " + ta + ", " + tb);
                const std::string o = em_.fresh();
                em_.line(o + " = or " + wty + " " + d + ", " + d2);
                d = o;
            }
            const std::string eq = em_.fresh();
            em_.line(eq + " = icmp eq " + wty + " " + d + ", 0");
            return eq;
        }

        std::string StrCompareEmitter::emitEq(const std::string& pa, const std::string& la,
                                              const std::string& pb, const std::string& lb, bool allowInline) {
            long long ca = -1, cb = -1;
            const bool ka = Emitter::parseConstLen(la, ca) && ca >= 0;
            const bool kb = Emitter::parseConstLen(lb, cb) && cb >= 0;
            if (ka && kb) {
                if (ca != cb) return "false";  // 长度已知不等：等值比较直接假
                if (ca == 0) return "true";
                // 虚拟重复值的描述符基底可能短于逻辑长度：内联读会越出基底分配
                // （O2 passes 按全局尺寸判 poison 并删后续代码），回退 bcmp（与旧 memcmp 路同容忍度）
                if (ca <= 16 && allowInline) return emitInlineShortEq(pa, pb, ca);
                Emitter::dynGone<void>("slowpath-strcompare-long-bcmp");  // 慢路径桩：长串/不允许内联时走指针或+bcmp，命中即崩溃
                const std::string pe = em_.fresh();
                em_.line(pe + " = icmp eq ptr " + pa + ", " + pb);
                const std::string ce = emitBcmpEq(pa, pb, la);
                const std::string o = em_.fresh();
                em_.line(o + " = or i1 " + pe + ", " + ce);
                return o;
            }
            // 运行期长度：先廉价整型检查（长度等 + 同指针皆可短路内容比较），
            // 内容比较长度取 min 以保无条件 bcmp 不越界（与旧 memcmp 路同法）
            Emitter::dynGone<void>("slowpath-strcompare-runtime-len");  // 慢路径桩：运行期长走 min+bcmp 通用比较，命中即崩溃
            const std::string le = em_.fresh();
            em_.line(le + " = icmp eq i64 " + la + ", " + lb);
            const std::string pe = em_.fresh();
            em_.line(pe + " = icmp eq ptr " + pa + ", " + pb);
            const std::string lt = em_.fresh();
            em_.line(lt + " = icmp ult i64 " + la + ", " + lb);
            const std::string mn = em_.fresh();
            em_.line(mn + " = select i1 " + lt + ", i64 " + la + ", i64 " + lb);
            const std::string ce = emitBcmpEq(pa, pb, mn);
            const std::string co = em_.fresh();
            em_.line(co + " = or i1 " + pe + ", " + ce);
            const std::string eq = em_.fresh();
            em_.line(eq + " = and i1 " + le + ", " + co);
            return eq;
        }

        bool StrCompareEmitter::emitCompare(const Emitter::TVal& a, int ai, const Emitter::TVal& b, int bi,
                                            int code, std::string& out) {
            std::string pa, la, pb, lb;
            if (a.kind == CellKind::Str) {
                std::string ka, kb;
                if (!em_.strFieldsOf(a, ai, pa, la, ka) || !em_.strFieldsOf(b, bi, pb, lb, kb)) return false;
            } else if (a.kind == CellKind::Bytes) {
                std::string oa, ob, pa0, pb0;
                if (!em_.bytesFieldsOf(a, ai, pa0, oa, la) || !em_.bytesFieldsOf(b, bi, pb0, ob, lb)) return false;
                pa = em_.fresh();
                pb = em_.fresh();
                em_.line(pa + " = getelementptr inbounds i8, ptr " + pa0 + ", i64 " + oa);
                em_.line(pb + " = getelementptr inbounds i8, ptr " + pb0 + ", i64 " + ob);
            } else {
                return false;
            }
            if (la.empty() || lb.empty()) return false;
            if (code == 0 || code == 1) {
                const RepFacts ra = repFactsOf(a, ai), rb = repFactsOf(b, bi);
                std::string eq;
                bool done = false;
                // 字面量来源替代：名字读点若有在册来源（登记于 LiteralSource）则直读字面量池，
                // 免经格缓冲往返；长度须与登记一致，虚拟重复侧与 FlatPieces 跟踪变量不替代。
                const auto subProv = [&](int eidx, std::string& p, const std::string& l, bool virt) {
                    if (virt || eidx < 0 || eidx >= (int)em_.pf->exprs.size()) return;
                    const Expr& ae = em_.pf->exprs[(size_t)eidx];
                    if (ae.kind != ExprKind::Name && ae.kind != ExprKind::DotIndex) return;
                    if (FlatPiecesEmitter(em_).hasEntry(eidx)) return;
                    long long cl = -1;
                    if (!Emitter::parseConstLen(l, cl) || cl < 0) return;
                    const std::string slot = em_.addrOfName(ae);
                    const auto it = em_.litSourceState.byPtr.find(slot);
                    if (it != em_.litSourceState.byPtr.end() && it->second.len == cl) p = it->second.ptr;
                };
                if (a.kind == CellKind::Str) subProv(ai, pa, la, ra.virt);
                if (b.kind == CellKind::Str) subProv(bi, pb, lb, rb.virt);
                if (ra.virt && rb.virt)
                    done = emitBothVirtualEq(pa, la, pb, lb, ra, rb, eq);
                else if (ra.virt)
                    done = emitVirtVsDynEq(pa, la, pb, lb, ra, eq);
                else if (rb.virt)
                    done = emitVirtVsDynEq(pb, lb, pa, la, rb, eq);
                if (!done) {
                    // 指针相等快捷路：双边池背书（字面量/在册来源/声明级已知文本）且同已知长时，
                    // 池符号相等即内容相等（litSymFor 按 (file,text) 去重；注册表验双边符号文本单射后
                    // icmp ptr 足够，省全部字节加载）。门禁不过回落原字节路径。
                    const auto poolSymsOf = [&](int eidx, long long expectLen, std::set<std::string>& out) {
                        if (eidx < 0 || eidx >= (int)em_.pf->exprs.size()) return false;
                        const Expr& ae = em_.pf->exprs[(size_t)eidx];
                        if (ae.kind == ExprKind::Literal) {
                            if (ae.basicKind != BasicKind::String) return false;
                            if ((long long)ae.textValue.size() != expectLen) return false;
                            out.insert(em_.litSymFor(em_.fileId, 'e', eidx, ae.textValue, false));
                            return true;
                        }
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                            if (FlatPiecesEmitter(em_).hasEntry(eidx)) return false;
                            const std::string slot = em_.addrOfName(ae);
                            if (!slot.empty()) {
                                const auto it = em_.litSourceState.byPtr.find(slot);
                                if (it != em_.litSourceState.byPtr.end() && !it->second.syms.empty() &&
                                    it->second.len == expectLen) {
                                    out = it->second.syms;
                                    return true;
                                }
                            }
                            // 声明级已知文本兜底（resolveKnownText：声明文本+全文件唯一写，与 tryEmitKnownString 同证据面）
                            std::string kt;
                            if (knownTextOf(eidx, kt) && (long long)kt.size() == expectLen) {
                                out.insert(em_.litSymFor(em_.fileId, 'e', eidx, kt, false));
                                return true;
                            }
                            return false;
                        }
                        return false;
                    };
                    long long cla = -1, clb = -1;
                    std::set<std::string> symA, symB;
                    if (a.kind == CellKind::Str && b.kind == CellKind::Str && !ra.virt && !rb.virt &&
                        Emitter::parseConstLen(la, cla) && Emitter::parseConstLen(lb, clb) &&
                        cla >= 1 && cla == clb &&
                        poolSymsOf(ai, cla, symA) && poolSymsOf(bi, clb, symB)) {
                        std::set<std::string> allSyms = symA;
                        allSyms.insert(symB.begin(), symB.end());
                        std::set<std::string> allTexts;
                        bool gateOk = true;
                        for (const std::string& sm : allSyms) {
                            const auto tit = em_.litPoolText.find(sm);
                            if (tit == em_.litPoolText.end()) { gateOk = false; break; }
                            if (!allTexts.insert(tit->second).second) { gateOk = false; break; }
                        }
                        if (gateOk) {
                            if (pa == pb) { eq = "true"; done = true; }
                            else {
                                eq = em_.fresh();
                                em_.line(eq + " = icmp eq ptr " + pa + ", " + pb);
                                done = true;
                            }
                        }
                    }
                }
                if (!done) eq = emitEq(pa, la, pb, lb, !ra.virt && !rb.virt);
                if (code == 0) {
                    out = eq;
                } else {
                    out = em_.fresh();
                    em_.line(out + " = xor i1 " + eq + ", true");
                }
                return true;
            }
            Emitter::dynGone<void>("slowpath-strcompare-order-generic");  // 慢路径桩：序比较走 memcmp 三路通用展开，命中即崩溃
            // 序比较：保留旧三路序语义（memcmp 符号 + 长度破平），逐项与原路径一致
            const std::string lalt = em_.fresh(), minlen = em_.fresh(), m = em_.fresh();
            const std::string meq = em_.fresh(), leneq = em_.fresh();
            em_.line(lalt + " = icmp ult i64 " + la + ", " + lb);
            em_.line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
            em_.line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
            em_.line(meq + " = icmp eq i32 " + m + ", 0");
            em_.line(leneq + " = icmp eq i64 " + la + ", " + lb);
            const std::string mneg = em_.fresh(), slt = em_.fresh(), seq = em_.fresh(), o1 = em_.fresh(),
                              ord = em_.fresh();
            em_.line(mneg + " = icmp slt i32 " + m + ", 0");
            const std::string t1 = em_.fresh();
            em_.line(t1 + " = and i1 " + meq + ", " + lalt);
            em_.line(slt + " = or i1 " + mneg + ", " + t1);
            em_.line(seq + " = and i1 " + meq + ", " + leneq);
            em_.line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
            em_.line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
            out = em_.cmpFromOrd(code, ord);
            return true;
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
