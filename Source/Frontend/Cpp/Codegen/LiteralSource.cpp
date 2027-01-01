#include "LiteralSource.h"

#include <set>
#include <utility>

// Emitter 方法定义：字面量来源跟踪（类声明在 LiteralSource.h，状态在 LiteralSourceState.h）。
// 比较读点在 StrCompare.cpp（emitCompare 的来源替代），本类只维护跟踪表与汇合纪律。

namespace rp::cli {
    namespace detail {

        void LiteralSourceEmitter::noteStoreTypedStr(const std::string& ptr, const Emitter::TVal& val, int valExpr) {
            auto& mp = em_.litSourceState.byPtr;
            mp.erase(ptr);  // 本次写入先失效，登记成功才重新入表
            if (!em_.pf || valExpr < 0 || valExpr >= (int)em_.pf->exprs.size()) return;
            std::string text;
            if (em_.constStringOfExpr(valExpr, text)) {
                if (val.kind != CellKind::Str) return;
                const std::string pp = em_.extractField("%rp.Str", val.v, 0);
                LiteralSourceState::Entry en;
                en.ptr = pp;
                en.len = (long long)text.size();
                mp.emplace(ptr, en);
                return;
            }
            const Expr& ae = em_.pf->exprs[(size_t)valExpr];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string src = em_.addrOfName(ae);
                const auto it = mp.find(src);
                if (it != mp.end()) mp.emplace(ptr, it->second);  // 同内容拷贝：来源同指针有效
            }
        }

        void LiteralSourceEmitter::erasePtr(const std::string& ptr) { em_.litSourceState.byPtr.erase(ptr); }

        void LiteralSourceEmitter::clearAll() { em_.litSourceState.byPtr.clear(); }

        namespace {
            const LiteralSourceState::Entry* findEntry(const LiteralSourceState& s, const std::string& k) {
                const auto it = s.byPtr.find(k);
                return it == s.byPtr.end() ? nullptr : &it->second;
            }
        }  // namespace

        void LiteralSourceEmitter::mergeIf(const LiteralSourceState& pre, const LiteralSourceState& thenSt,
                                           const LiteralSourceState* elseSt, const std::string& blkThenEnd,
                                           const std::string& blkElseEnd, const std::string& blkPre) {
            const bool hasElse = elseSt != nullptr;
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& kv : thenSt.byPtr) keys.insert(kv.first);
            if (elseSt) for (const auto& kv : elseSt->byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                const LiteralSourceState::Entry* thE = findEntry(thenSt, k);
                if (!thE) thE = preE;
                const LiteralSourceState::Entry* elE = preE;
                if (hasElse) {
                    elE = findEntry(*elseSt, k);
                    if (!elE) elE = preE;
                }
                if (thE && elE && thE->same(*elE)) { out.byPtr.emplace(k, *thE); continue; }
                if (thE && elE && thE->len == elE->len && thE->len >= 0) {
                    const std::string ph = em_.fresh();
                    if (hasElse)
                        em_.line(ph + " = phi ptr [ " + thE->ptr + ", %" + blkThenEnd + " ], [ " + elE->ptr + ", %" + blkElseEnd + " ]");
                    else
                        em_.line(ph + " = phi ptr [ " + preE->ptr + ", %" + blkPre + " ], [ " + thE->ptr + ", %" + blkThenEnd + " ]");
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = thE->len;
                    out.byPtr.emplace(k, en);
                }
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::mergeSwitch(const LiteralSourceState& pre,
                                               const std::vector<LiteralSourceState>& ends,
                                               const std::vector<std::string>& endBlocks,
                                               const std::string& blkNoMatch) {
            std::set<std::string> keys;
            for (const auto& kv : pre.byPtr) keys.insert(kv.first);
            for (const auto& st : ends) for (const auto& kv : st.byPtr) keys.insert(kv.first);
            LiteralSourceState out;
            for (const std::string& k : keys) {
                const LiteralSourceState::Entry* preE = findEntry(pre, k);
                bool allSame = preE != nullptr;
                bool allLen = preE != nullptr;
                const LiteralSourceState::Entry* firstE = preE;
                std::vector<const LiteralSourceState::Entry*> vals;
                vals.reserve(ends.size());
                for (const auto& st : ends) {
                    const LiteralSourceState::Entry* e = findEntry(st, k);
                    if (!e) e = preE;
                    vals.push_back(e);
                    if (!e) { allSame = false; allLen = false; continue; }
                    if (!firstE) firstE = e;
                    if (!e->same(*firstE)) allSame = false;
                    if (e->len != firstE->len || e->len < 0) allLen = false;
                }
                if (allSame && firstE) { out.byPtr.emplace(k, *firstE); continue; }
                if (allLen && preE && firstE) {
                    const std::string ph = em_.fresh();
                    std::string inc = "[ " + preE->ptr + ", %" + blkNoMatch + " ]";
                    for (size_t i = 0; i < vals.size(); ++i)
                        inc += ", [ " + vals[i]->ptr + ", %" + endBlocks[i] + " ]";
                    em_.line(ph + " = phi ptr " + inc);
                    LiteralSourceState::Entry en;
                    en.ptr = ph;
                    en.len = firstE->len;
                    out.byPtr.emplace(k, en);
                }
            }
            em_.litSourceState = std::move(out);
        }

        void LiteralSourceEmitter::restoreDropChanged(const LiteralSourceState& saved) {
            const LiteralSourceState cur = em_.litSourceState;
            em_.litSourceState = saved;
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto cit = cur.byPtr.find(it->first);
                if (cit == cur.byPtr.end() || !cit->second.same(it->second)) it = mp.erase(it);
                else ++it;
            }
        }

        void LiteralSourceEmitter::intersectWith(const LiteralSourceState& o) {
            auto& mp = em_.litSourceState.byPtr;
            for (auto it = mp.begin(); it != mp.end();) {
                const auto oit = o.byPtr.find(it->first);
                if (oit == o.byPtr.end() || !oit->second.same(it->second)) it = mp.erase(it);
                else ++it;
            }
        }

    }  // namespace detail
}  // namespace rp::cli
