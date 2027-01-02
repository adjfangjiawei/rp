#include "CodegenEmitter.h"
#include "CallEmitter.h"
#include "LiteralEmitter.h"
#include "KindsScanEmitter.h"
#include "CodegenKindsScanState.h"
#include "CodegenKindsInternal.h"

// KindsScanEmitter 方法定义：扫描后信息调整（kindsAdjustInfo/参数槽键判定/信息键与 promote；类声明在 KindsScanEmitter.h；自 CodegenKindsScan.cpp 拆出）。

namespace rp::cli {
    namespace detail {

        CellInfo KindsScanEmitter::kindsAdjustInfo(ScanState& st, const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot) {
            // 箭头写回格：只被本函数触碰、结果类型为单一原生数值时按原生格定型；
            // 类型集为空但只有裸单箭头写回（隐式局部 s↑/s↓）时按检查期规则（none 裸箭头得 int-64）定型 8B。
            // 右操作数与左目标同格须逐步重读，不在此提升。
            if (!isParamSlot && a.arrowWrite && !a.arrowSameCell && a.shapes.empty()) {
                const auto tit0 = st.touched.find(key);
                if (tit0 != st.touched.end() && tit0->second.size() == 1 &&
                    !st.taintedFuncs.count(*tit0->second.begin())) {
                    if (a.types.size() == 1 && !a.bad) {
                        const std::string tn0 = normalizeTypeName(*a.types.begin());
                        if (tn0 == "int-64" || tn0 == "float-64" || tn0 == "bool")
                            return em_.infoForType(tn0);
                    } else if (a.types.empty() && a.arrowBareInt) {
                        return em_.infoForType("int-64");
                    }
                }
            }
            if (isParamSlot) {
                if (ci.kind == CellKind::UnionCompact) { em_.dynGone<void>("slowpath-promote-union-reset-stamp"); ci = CellInfo{}; }  // 慢路径桩：形参槽并集紧凑形态重置为空形态
                return ci;
            }
            if (a.bad || !a.hasAssign) return ci;
            const auto tit = st.touched.find(key);
            if (tit == st.touched.end() || tit->second.size() != 1) return ci;
            if (st.taintedFuncs.count(*tit->second.begin())) return ci;
            if (a.bytesLenVaries && ci.kind == CellKind::Bytes && st.lenUncertainRead.count(key) &&
                key.find("rpS$") == std::string::npos) {  // 池格（rpS$）恒内联：字面量存储单元不回退描述符
                // 变长 bytes 且有读点长度不定：内联格无长度元数据，回退描述符格带运行时长度
                em_.dynGone<void>("slowpath-bytes-descriptor");  // 慢路径桩：变长 bytes 回退描述符格，命中即崩溃
                return em_.infoForType("bytes");
            }
            const auto colIt = st.collapsedType.find(key);
            if (colIt != st.collapsedType.end()) {
                const std::string& ft = colIt->second;
                if (ft == "string") {
                    if (!a.strInlineBad && a.inlineLen > 0) {
                        CellInfo r = em_.infoForType("string");
                        r.inlineLen = a.inlineLen;
                        r.inlineTerm = a.needsTerminator;
                        if (r.inlineTerm) em_.termGone("termadd:scan565-collapsed-inlineTerm");
                        return r;
                    }
                    return ci;
                }
                if (ft == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) {
                    CellInfo r = em_.infoForType("bytes");
                    r.inlineLen = a.bytesInlineLen;
                    return r;
                }
                if (em_.isPlainNativeType(ft)) return em_.infoForType(ft);
                return ci;
            }
            if (ci.kind != CellKind::Dyn) return ci;
            {   // 实型只有 string（或 string/bytes 混合，赋值内容全部编译期已知）且 none 从不被读观察：
                // 内容字节格按最大赋值内容长度一次定型（string 与 bytes 同为字节序列载荷，格宽不带 tag）
                std::set<std::string> real;
                for (const std::string& t : a.types) {
                    const std::string nt = normalizeTypeName(t);
                    if (nt != "none") real.insert(nt);
                }
                bool onlySB = !real.empty(), hasStrR = false;
                for (const std::string& nt : real) {
                    if (nt == "string") hasStrR = true;
                    else if (nt != "bytes") onlySB = false;
                }
                if (onlySB && hasStrR && !a.strInlineBad && a.inlineLen > 0 &&
                    !st.noneObs[key]) {
                    CellInfo r = em_.infoForType("string");
                    r.inlineLen = a.inlineLen;
                    r.inlineTerm = a.needsTerminator;
                    if (r.inlineTerm) em_.termGone("termadd:scan595-onlySB-inlineTerm");
                    return r;
                }
            }
            if (a.shapes.empty()) {  // 紧凑并集：最大成员载荷 + 1B tag
                long long payload = 0;
                std::set<std::string> members;
                bool ok = true, hasStr = false;
                for (const std::string& t : a.types) {
                    const std::string nt = normalizeTypeName(t);
                    members.insert(nt);
                    if (nt == "none") {}
                    else if (nt == "string") {
                        hasStr = true;
                        if (a.strInlineBad || a.inlineLen < 0) ok = false;
                        else payload = std::max(payload, a.inlineLen);
                    } else {
                        const TInfo tp = parseTypeName(nt);
                        if (tp.kind == TKind::Int && tp.bits == 64 && !tp.big) payload = std::max(payload, 8LL);
                        else if (tp.kind == TKind::Float && tp.bits == 64) payload = std::max(payload, 8LL);
                        else ok = false;
                    }
                }
                (void)hasStr;
                if (ok && members.size() >= 2 && payload > 0) {
                    CellInfo r;
                    r.kind = CellKind::UnionCompact;
                    r.inlineLen = payload;
                    for (const std::string& m : members) {
                        if (!r.unionTypes.empty()) r.unionTypes += ",";
                        r.unionTypes += m;
                    }
                    return r;
                }
            }
            return ci;
        }

        bool KindsScanEmitter::kindsIsParamSlotKey(const std::string& key) {
            int f1 = -1, e1 = -1, s1 = -1;
            if (std::sscanf(key.c_str(), "%d:%d:%d", &f1, &e1, &s1) != 3) return false;
            if (f1 < 0 || f1 >= em_.filePathsSize() || e1 < 0 || s1 < 0) return false;
            const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)f1]).parsed;
            if (e1 >= (int)pf2.functions.size()) return false;
            return s1 < (int)pf2.functions[(size_t)e1].params.size();
        }

        std::string KindsScanEmitter::kindsInfoKeyOf(bool isCell, const std::string& key) {
            if (key.empty()) return "?";
            if (isCell) {
                const auto it = em_.cellInfoBySym.find(key);
                if (it == em_.cellInfoBySym.end()) return "dyn";
                return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + em_.shapeSigOf(it->second.shape);
            }
            const auto it = em_.slotInfoByKey.find(key);
            if (it == em_.slotInfoByKey.end()) return "dyn";
            return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + em_.shapeSigOf(it->second.shape);
        }

        CellInfo KindsScanEmitter::promote(const Acc& a) {
                CellInfo info;
                if (a.bad || !a.hasAssign || a.types.size() != 1) return info;
                const std::string tn = normalizeTypeName(*a.types.begin());
                for (const std::string& rt : a.readTypes)
                    if (normalizeTypeName(rt) != tn) return info;
                if (tn == "tuple") {
                    std::set<std::string> sigs;
                    TupleShape one;
                    for (const TupleShape& sh : a.shapes) {
                        if (sigs.insert(em_.shapeSigOf(sh)).second) one = sh;
                    }
                    if (sigs.size() != 1) return info;
                    for (const std::string& et : one.elemTypes)
                        if (!em_.isPlainNativeType(et) || et == "tuple") return info;
                    return em_.tupleInfo(one);
                }
                if (!em_.isPlainNativeType(tn)) return info;
                info = em_.infoForType(tn);
                // 内容恒定已知字符串按字节数内联存放、末尾无 \0（08 篇：编译期已知字面量长度
                // 非运行时元数据）；长度编译期不可决定者末尾必带 \0——包括末尾变量，
                // 不得靠栈底/RSP 位置定长（后端优化与寄存器溢出会破坏位置假设）
                if (tn == "string" && !a.strInlineBad && a.inlineLen > 0) { info.inlineLen = a.inlineLen; info.inlineTerm = a.needsTerminator; if (info.inlineTerm) em_.termGone("termadd:scan676-acc-inlineTerm"); }
                else if (tn == "bytes" && !a.strInlineBad && a.bytesInlineLen > 0) info.inlineLen = a.bytesInlineLen;
                else if (tn == "string") { info.nulTerm = true; em_.termGone("termadd:scan678-nulTerm-stamp"); }
                return info;
            }

    }  // namespace detail
}  // namespace rp::cli