#include "ValueEmitter.h"
#include "IndexAccess.h"
#include "FlatPieces.h"

namespace rp::cli {
    namespace detail {

        long long IndexAccessEmitter::repeatBaseLen(const Emitter::TVal& t, int exprIdx) const {
            if (t.repBase >= 0) return t.repBase;
            if (em_.pf && exprIdx >= 0 && exprIdx < (int)em_.pf->exprs.size())
                return em_.pf->exprs[(size_t)exprIdx].repBase;
            return -1;
        }

        std::string IndexAccessEmitter::adjustIndex(const Emitter::TVal& base, int baseExprIdx, const std::string& iraw) {
            if (iraw.empty()) return "";
            const long long bl = repeatBaseLen(base, baseExprIdx);
            if (bl < 0) return iraw;
            if (FlatPiecesEmitter(em_).hasEntry(baseExprIdx)) return iraw;  // F: 跟踪切片(栈)按直偏移读, 不取模基底；非 * 开头变量永远不能持有堆存储。
            if (bl == 0) return iraw;  // 空基底总长恒 0：任意下标皆未定行为（总则），不做除零取模
            const std::string r = em_.fresh();
            em_.line(r + " = srem i64 " + iraw + ", " + std::to_string(bl));
            return r;
        }

        bool IndexAccessEmitter::emitStringRead(const Emitter::TVal& base, int baseExprIdx, const std::string& iraw, Emitter::TVal& out) {
            std::string p, len, knd;
            if (!ValueEmitter(em_).strFieldsOf(base, baseExprIdx, p, len, knd)) return false;
            const std::string off = adjustIndex(base, baseExprIdx, iraw);
            if (off.empty()) return false;
            const std::string ep = em_.fresh();
            em_.line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + off);
            out = ValueEmitter(em_).makeStrFromParts(ep, "1", 0);
            return true;
        }

    }  // namespace detail
}  // namespace rp::cli
