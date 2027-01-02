#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StrCompare.h"
#include "StrCompareInternal.h"
#include "FlatPieces.h"

#include <cctype>
#include <numeric>
#include <unordered_set>

namespace rp::cli {
    namespace detail {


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
            out = ValueEmitter(em_).makeBoolT(res ? "true" : "false");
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
            const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, isBytes ? 'B' : 'S', 0, text, isBytes);
            out = ValueEmitter(em_).makeLiteralT(isBytes ? BasicKind::Bytes : BasicKind::String, "", 0.0, false, text, sym,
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
                out = ValueEmitter(em_).makeLiteralT(BasicKind::Int, std::to_string((unsigned char)content[(size_t)k]), 0.0, false, "", "", "int-64");
                return true;
            }
            const std::string ch(1, content[(size_t)k]);
            const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 'S', 0, ch, false);
            out = ValueEmitter(em_).makeLiteralT(BasicKind::String, "", 0.0, false, ch, sym, "string");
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
                if (!ValueEmitter(em_).strFieldsOf(a, ai, pa, la, ka) || !ValueEmitter(em_).strFieldsOf(b, bi, pb, lb, kb)) return false;
            } else if (a.kind == CellKind::Bytes) {
                std::string oa, ob, pa0, pb0;
                if (!ValueEmitter(em_).bytesFieldsOf(a, ai, pa0, oa, la) || !ValueEmitter(em_).bytesFieldsOf(b, bi, pb0, ob, lb)) return false;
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
                    const std::string slot = ValueEmitter(em_).addrOfName(ae);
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
                            out.insert(LiteralEmitter(em_).litSymFor(em_.fileId, 'e', eidx, ae.textValue, false));
                            return true;
                        }
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                            if (FlatPiecesEmitter(em_).hasEntry(eidx)) return false;
                            const std::string slot = ValueEmitter(em_).addrOfName(ae);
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
                                out.insert(LiteralEmitter(em_).litSymFor(em_.fileId, 'e', eidx, kt, false));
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
            out = ValueEmitter(em_).cmpFromOrd(code, ord);
            return true;
        }

    }  // namespace detail
}  // namespace rp::cli
