#include "StrCompare.h"

#include <cctype>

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
            for (const Expr& e : pf->exprs) {
                switch (e.kind) {
                    case ExprKind::Assign:
                        if (e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
                        break;
                    case ExprKind::ArrowSeg:  // ↑/↓ 就地重复写回
                        if (e.a >= 0 && baseNameOf(pf, e.a, 0) == name) return true;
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
                    return resolveVarByName(e.parts[0], e, depth, out);
                case ExprKind::Binary: {
                    if ((BinOp)e.op != BinOp::Add || e.a < 0 || e.b < 0) return false;
                    std::string a, b;
                    if (!resolveKnownText(e.a, depth + 1, a) || !resolveKnownText(e.b, depth + 1, b)) return false;
                    if (a.size() + b.size() > kKnownTextCap) return false;
                    out = a + b;
                    return true;
                }
                default:
                    return false;
            }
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
            // 1..7 字节逐字节读：掩码宽读会越界读出逻辑尾部之后，不可取
            std::string acc = "0";
            for (long long i = 0; i < len; ++i) {
                const std::string xa = load("i8", gep(pa, i)), xb = load("i8", gep(pb, i));
                const std::string d = em_.fresh();
                em_.line(d + " = xor i8 " + xa + ", " + xb);
                const std::string o = em_.fresh();
                em_.line(o + " = or i8 " + acc + ", " + d);
                acc = o;
            }
            const std::string eq = em_.fresh();
            em_.line(eq + " = icmp eq i8 " + acc + ", 0");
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
                const std::string pe = em_.fresh();
                em_.line(pe + " = icmp eq ptr " + pa + ", " + pb);
                const std::string ce = emitBcmpEq(pa, pb, la);
                const std::string o = em_.fresh();
                em_.line(o + " = or i1 " + pe + ", " + ce);
                return o;
            }
            // 运行期长度：先廉价整型检查（长度等 + 同指针皆可短路内容比较），
            // 内容比较长度取 min 以保无条件 bcmp 不越界（与旧 memcmp 路同法）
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
                const bool virtA = a.repBase >= 0 || (ai >= 0 && em_.pf && ai < (int)em_.pf->exprs.size() &&
                                                      em_.pf->exprs[(size_t)ai].repBase >= 0);
                const bool virtB = b.repBase >= 0 || (bi >= 0 && em_.pf && bi < (int)em_.pf->exprs.size() &&
                                                      em_.pf->exprs[(size_t)bi].repBase >= 0);
                const std::string eq = emitEq(pa, la, pb, lb, !virtA && !virtB);
                if (code == 0) {
                    out = eq;
                } else {
                    out = em_.fresh();
                    em_.line(out + " = xor i1 " + eq + ", true");
                }
                return true;
            }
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
