#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {

        bool KnownState::constStrPF(const ParsedFile& pf2, int fid, int idx, std::string& out) {
            if (idx < 0 || idx >= (int)pf2.exprs.size()) return false;
            const Expr& e = pf2.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                out = e.textValue;
                return true;
            }
            if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                std::string L, R;
                if (!constStrPF(pf2, fid, e.a, L) || !constStrPF(pf2, fid, e.b, R)) return false;
                if (L.size() + R.size() > Emitter::kFoldStrMax) { Emitter::dynGone<void>("slowpath-fold-cap-knownstate"); return false; }  // 慢路径桩：编译期折叠超上限回退运行时路径
                out = L + R;
                return true;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                std::string base;
                if (!constStrPF(pf2, fid, e.a, base)) return false;
                if (e.b < 0) {
                    out = base.empty() ? std::string(" ") : base + base;
                    return out.size() <= Emitter::kFoldStrMax;
                }
                if (e.b >= (int)pf2.exprs.size()) return false;
                const Expr& re = pf2.exprs[(size_t)e.b];
                long long n = 0;
                bool haveN = false;
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) {
                    uint64_t lo = 0, hi = 0;
                    if (splitI128Text(re.intText.empty() ? "0" : re.intText, lo, hi)) {
                        const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                        if (hi == se) { n = (long long)lo; haveN = true; }
                    }
                } else if (re.kind == ExprKind::Name && !re.bindModule && !re.bindFuncOnly) {
                    const auto rk = resolveName(re, fid);
                    if (!rk.second.empty()) {
                        const auto it = constIntByKey_->find(rk.second);
                        if (it != constIntByKey_->end()) { n = it->second; haveN = true; }
                    }
                }
                if (haveN) {
                    if (n < 0) return false;
                    const __int128 tot = (__int128)base.size() * (n + 1);
                    if (tot > (__int128)Emitter::kFoldStrMax) { Emitter::dynGone<void>("slowpath-fold-cap-knownstate-rep"); return false; }  // 慢路径桩：重复折叠超上限回退运行时路径
                    out.clear();
                    for (long long i = 0; i <= n; ++i) out += base;
                    return true;
                }
                std::string rhs;
                if (constStrPF(pf2, fid, e.b, rhs) && base.size() + rhs.size() <= Emitter::kFoldStrMax) {
                    out = base + rhs;
                    return true;
                }
                return false;
            }
            return false;
        }

        std::string KnownState::dstKeyOf(const std::pair<bool, std::string>& dk) {
            return std::string(dk.first ? "C|" : "S|") + dk.second;
        }

        void KnownState::noteExactStrLen(const std::pair<bool, std::string>& dk, long long L) {
            if (dk.second.empty() || L < 0) return;
            const std::string k = dstKeyOf(dk);
            if (exactStrLenBad.count(k)) return;
            const auto it = exactStrLen.find(k);
            if (it == exactStrLen.end()) exactStrLen[k] = L;
            else if (it->second != L) { exactStrLen.erase(it); exactStrLenBad.insert(k); }
        }

        void KnownState::noteStrAssign(Emitter::Acc& a, bool haveConst, const std::string& text) {
            // 格按全部赋值的最大内容长度一次定型（预分配、运行期不增长）：
            // 较短赋值只写自身内容、其余字节零填充
            if (!haveConst) { Emitter::dynGone<void>("slowpath-string-assign-nonconst"); a.strInlineBad = true; return; }  // 慢路径桩：字符串非常量赋值整格取消内联资格
            const long long L = (long long)text.size();
            if (L > a.inlineLen) a.inlineLen = L;
        }

        void KnownState::noteBytesAssign(Emitter::Acc& a, bool haveConst, const std::string& text) {
            // bytes 格宽按全部赋值最大长度定型（短写只写自身内容、其余补零，与字符串同规）：
            // bytesInlineLen 记最大赋值长度；长度不一记 bytesLenVaries，当前长度由读点 cellLen 事实提供，
            // 扫描精化证明不了（存在长度不定的读点）时回退描述符格，不内联（见 kindsScanAndStamp）；
            // inlineLen 仍按最大长度更新，供混合 string/bytes 格走 string 最大长度口径（见 promote）
            if (!haveConst) { Emitter::dynGone<void>("slowpath-bytes-assign-nonconst"); a.strInlineBad = true; return; }  // 慢路径桩：bytes 非常量赋值整格取消内联资格
            const long long L = (long long)text.size();
            if (L > a.inlineLen) a.inlineLen = L;
            if (a.bytesInlineLen < 0) a.bytesInlineLen = L;
            else if (a.bytesInlineLen != L) a.bytesLenVaries = true;
            if (L > a.bytesInlineLen) a.bytesInlineLen = L;
        }

        void KnownState::noteRepAssign(Emitter::Acc& a, const std::pair<bool, std::string>& dk, const Expr& ve) {
            // 虚拟重复赋值（假变长）：格内只存基底字节，格宽按基底长定型；静态份数时确切长度为基底×份数
            if (ve.repBase > a.inlineLen) a.inlineLen = ve.repBase;
            if (!ve.repRuntime && ve.repFactor >= 0) noteExactStrLen(dk, ve.repBase * ve.repFactor);
            else if (ve.repRuntime) { const std::string k = dstKeyOf(dk); exactStrLen.erase(k); exactStrLenBad.insert(k); }
        }

        void KnownState::noteRepAssignBytes(Emitter::Acc& a, const Expr& ve) {
            if (ve.repBase > a.inlineLen) a.inlineLen = ve.repBase;
            if (a.bytesInlineLen < 0) a.bytesInlineLen = ve.repBase;
            else if (a.bytesInlineLen != ve.repBase) a.bytesLenVaries = true;
            if (ve.repBase > a.bytesInlineLen) a.bytesInlineLen = ve.repBase;
        }

        void KnownState::noteBytesAssignLen(Emitter::Acc& a, bool haveConst, long long L) {
            // 已知长度的 bytes 赋值（bytes(s) 等）：格宽取最大长度，长度不一记 bytesLenVaries
            if (!haveConst || L < 0) { Emitter::dynGone<void>("slowpath-bytes-assignlen-unknown"); a.strInlineBad = true; return; }  // 慢路径桩：bytes 长度不定整格取消内联资格
            if (L > a.inlineLen) a.inlineLen = L;
            if (a.bytesInlineLen < 0) a.bytesInlineLen = L;
            else if (a.bytesInlineLen != L) a.bytesLenVaries = true;
            if (L > a.bytesInlineLen) a.bytesInlineLen = L;
        }

                // 表达式的确切字符串长度（-1 = 编译期决定不了）：字面量、确切长度的名字、拼接/重复组合
        long long KnownState::lenOfPF(const ParsedFile& pf2, int fid, int idx, int depth) {
            if (idx < 0 || depth > 32 || idx >= (int)pf2.exprs.size()) return -1;
            const Expr& e = pf2.exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String)
                return (long long)e.textValue.size();
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                if (e.bindModule || e.bindFuncOnly) return -1;
                const auto rk = resolveName(e, fid);
                if (rk.second.empty() || exactStrLenBad.count(dstKeyOf(rk))) return -1;
                const auto it = exactStrLen.find(dstKeyOf(rk));
                return it == exactStrLen.end() ? -1 : it->second;
            }
            if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                const long long la = lenOfPF(pf2, fid, e.a, depth + 1), lb = lenOfPF(pf2, fid, e.b, depth + 1);
                if (la < 0 || lb < 0 || la > (1LL << 40) - lb) return -1;
                return la + lb;
            }
            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                const long long base = lenOfPF(pf2, fid, e.a, depth + 1);
                if (base < 0) return -1;
                if (e.b < 0) { const long long r = base == 0 ? 1 : base * 2; return r > (1LL << 40) ? -1 : r; }
                if (e.b >= (int)pf2.exprs.size()) return -1;
                const Expr& re = pf2.exprs[(size_t)e.b];
                long long n = 0;
                bool haveN = false;
                if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) {
                    uint64_t lo = 0, hi = 0;
                    if (splitI128Text(re.intText.empty() ? "0" : re.intText, lo, hi)) {
                        const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                        if (hi == se) { n = (long long)lo; haveN = true; }
                    }
                } else if (re.kind == ExprKind::Name && !re.bindModule && !re.bindFuncOnly) {
                    const auto rk = resolveName(re, fid);
                    if (!rk.second.empty()) {
                        const auto it = constIntByKey_->find(rk.second);
                        if (it != constIntByKey_->end()) { n = it->second; haveN = true; }
                    }
                }
                if (haveN) {
                    if (n < 0) return -1;
                    const __int128 tot = (__int128)base * (n + 1);
                    return tot > (__int128)(1LL << 40) ? -1 : (long long)tot;
                }
                const long long lb = lenOfPF(pf2, fid, e.b, depth + 1);
                if (lb >= 0) { if (base > (1LL << 40) - lb) return -1; return base + lb; }
                return -1;
            }
            if (e.kind == ExprKind::Call && e.parts.size() == 1 && e.args.size() == 1 &&
                (e.parts[0] == "bytes" || e.parts[0] == "str" || e.parts[0] == "getaddress" || e.parts[0] == "address"))
                return lenOfPF(pf2, fid, e.args[0], depth + 1);
            return -1;
        }
    }  // namespace detail
}  // namespace rp::cli
