#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {


        // SSA 直传可准入谓词：与 kindsConstAdmitForward 的准入闸逐项同口径——全局键、合法键
        // 前缀、非 fwdBad、非 fwdTaint、已有直传写入记录（fwdFirstWriteSeq）、首读不早于首写。
        // Final/Repeat 阶段对满足谓词的键放弃常量准入（continue，不 abort）：其每个写点由 Forward
        // 的 SSA 直传逐点登记寄存器值、读点取当时值，顺序多版本语义逐点正确（如 a=100 后
        // a=random(100)、a="hello" 依次写、逐点读，全程零格零存储）；不满足谓词的键仍走原慢
        // 路径桩 abort，行为与改前逐字一致（桩不拆、禁静默落入未实现路径）。
        static bool fwdAdmissible(const Emitter::ConstCellScan& st, const std::string& k) {
            if (!st.globalKeys.count(k)) return false;
            if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) return false;
            if (st.fwdBad.count(k) || st.fwdTaint.count(k)) return false;
            const auto fw = st.fwdFirstWriteSeq.find(k);
            if (fw == st.fwdFirstWriteSeq.end()) return false;
            const auto fr = st.firstReadSeq.find(k);
            if (fr != st.firstReadSeq.end() && fr->second < fw->second) return false;
            return true;
        }

        void KindsEmitter::kindsConstAdmitFinal(const ConstCellScan& st) {
            // 准入（终值口径）：顺序终值编译期可确定、无污染（条件写/不可评写/清空/未定读/顶层调用读均污染）、
            // 无早读（末读序号不早于末定写序号）、非 bad（函数内读写/索引基/取址/输出参等）→ 终值入常量格。
            // 多写顺序场景（如 a="a" 后 a=15）按终值零存储：中间写不落格、读点代入终值；单写场景与旧口径等价。
            for (const auto& kv : st.curVal) {
                const std::string& k = kv.first;
                if (!st.globalKeys.count(k)) { em_.dynGone<void>("slowpath-constfinal-nonglobal"); continue; }
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) { em_.dynGone<void>("slowpath-constfinal-prefix"); continue; }
                // 直传可准入键：常量终值口径不适用（顺序多版本须逐点取值），放弃本级准入交 Forward；
                // 其余拒绝项保持慢路径桩（谓词不满足 ⇒ 与改前逐字相同的 abort）。
                const bool fwdOk = fwdAdmissible(st, k);
                if (st.bad.count(k)) { if (!fwdOk) em_.dynGone<void>("slowpath-constfinal-bad"); continue; }
                if (st.seqTaint.count(k)) { if (!fwdOk) em_.dynGone<void>("slowpath-constfinal-taint"); continue; }
                const auto lw = st.lastWriteSeq.find(k);
                if (lw == st.lastWriteSeq.end()) { if (!fwdOk) em_.dynGone<void>("slowpath-constfinal-nowrite"); continue; }
                const auto fr = st.firstReadSeq.find(k);
                if (fr != st.firstReadSeq.end() && fr->second < lw->second) { if (!fwdOk) em_.dynGone<void>("slowpath-constfinal-earlyread"); continue; }  // 早读存在：终值代入会改变早期读点的值
                const auto lr = st.lastReadSeq.find(k);
                if (lr != st.lastReadSeq.end() && lr->second < lw->second) { if (!fwdOk) em_.dynGone<void>("slowpath-constfinal-lateread"); continue; }
                em_.constCellBySym[em_.stripCopySuffix(k)] = kv.second;
            }
        }

        void KindsEmitter::kindsConstAdmitRepeat(const ConstCellScan& st) {
            // 重复打印常量字符串准入（P11）：全局变量声明值为已知字符串字面量、同键 VarStmt 恰一条、
            // 全程序无对该键的 Assign 写、全部读仅出现在顶层 print 的 ↑ 整数字面量重复基位置时，
            // 入常量格（零存储；箭头基读在顺序扫描中污染终值准入，此处按读点形态单独放行）。
            // print 读点按常量文本同一池指针连打 count+1 份直写输出（见 CodegenStmt PrintStmt）。
            {
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.enclosingFunc >= 0 || vs.addrBind || vs.addrAliased || vs.addrDeadInit) continue;
                        const auto dk = dstOfVar(vs, fid);
                        if (!dk.first || dk.second.empty()) continue;
                        const std::string& key = dk.second;
                        if (key.rfind("rpG$", 0) != 0 && key.rfind("rpB$", 0) != 0) continue;
                        const std::string skey = em_.stripCopySuffix(key);
                        if (em_.constCellBySym.count(skey)) continue;
                        if (fwdAdmissible(st, key)) continue;  // SSA 直传域接管（顺序多写逐版本直传）：重复常量准入不插手
                        int sameKey = 0;
                        for (const VarStmt& vs2 : pf2.variables) {
                            const auto dk2 = dstOfVar(vs2, fid);
                            if (dk2.first && dk2.second == key) ++sameKey;
                        }
                        if (sameKey != 1) { em_.dynGone<void>("slowpath-repeatconst-multikey"); continue; }  // 慢路径桩：同键多声明使重复打印常量候选被否决
                        std::string text;
                        bool ok = false;
                        if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::String) { text = vs.textValue; ok = true; }
                        else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 && vs.exprIndex < (int)pf2.exprs.size()) {
                            const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                            if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::String) { text = ve.textValue; ok = true; }
                        }
                        if (!ok) continue;
                        std::set<int> allowedNameIdx;
                        for (const Stmt& st : pf2.stmts) {
                            if (st.enclosingFunc >= 0 || st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)pf2.exprs.size()) continue;
                            const Expr& pe = pf2.exprs[(size_t)st.expr];
                            if (pe.kind != ExprKind::ArrowSeg || pe.arrowRun != "\xE2\x86\x91") continue;
                            if (pe.a < 0 || pe.b < 0 || pe.b >= (int)pf2.exprs.size()) continue;
                            const Expr& ce = pf2.exprs[(size_t)pe.b];
                            if (ce.kind != ExprKind::Literal || ce.basicKind != BasicKind::Int) continue;
                            long long cnt = -1;
                            try { cnt = std::stoll(ce.intText); } catch (...) { continue; }
                            if (cnt < 0 || cnt > 4096) continue;
                            const Expr& be = pf2.exprs[(size_t)pe.a];
                            if (be.kind == ExprKind::Name) {
                                const auto dk3 = resolveName(be, fid);
                                if (dk3.first && dk3.second == key) allowedNameIdx.insert(pe.a);
                            }
                        }
                        if (allowedNameIdx.empty()) continue;
                        bool bad2 = false;
                        for (int ei = 0; ei < (int)pf2.exprs.size() && !bad2; ++ei) {
                            const Expr& e = pf2.exprs[(size_t)ei];
                            if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                                const Expr& tgt = pf2.exprs[(size_t)e.a];
                                if (tgt.kind == ExprKind::Name) {
                                    const auto dk4 = resolveName(tgt, fid);
                                    if (dk4.first && dk4.second == key) bad2 = true;
                                }
                            }
                            if (!bad2 && e.kind == ExprKind::Name && !allowedNameIdx.count(ei)) {
                                const auto dk5 = resolveName(e, fid);
                                if (dk5.first && dk5.second == key) bad2 = true;
                            }
                        }
                        if (bad2) { em_.dynGone<void>("slowpath-repeatconst-disqualified"); continue; }  // 慢路径桩：存在写/额外读点使重复打印常量候选被否决
                        em_.constCellBySym[skey] = ConstCellVal{BasicKind::String, "", 0.0, false, text, "string", fid};
                    }
                }
            }
        }

        void KindsEmitter::kindsConstAdmitForward(const ConstCellScan& st) {
            // SSA 直传准入：全局键、非 fwdBad、非 fwdTaint（条件写/索引写/清空/别名绑/跨文件）、首写前无读
            // （firstReadSeq 不早于 fwdFirstWriteSeq）→ 写点登记 SSA、读点同函数直传，零格零存储。
            // 多写场景按写点逐次更新直传值；运行期值（如 random(10) 结果）亦然。
            // 性能纪律：排除集 fwdBad 只收指名来源（函数内读写/索引面/输出参/取址/跨文件），顶层箭头写与常量折叠的 bad 集解耦。
            for (const auto& kv : st.fwdFirstWriteSeq) {
                const std::string& k = kv.first;
                if (!st.globalKeys.count(k)) { em_.dynGone<void>("slowpath-forward-nonglobal"); continue; }
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) { em_.dynGone<void>("slowpath-forward-prefix"); continue; }
                if (st.fwdBad.count(k)) { em_.dynGone<void>("slowpath-forward-fwdbad"); continue; }
                if (st.fwdTaint.count(k)) { em_.dynGone<void>("slowpath-forward-taint"); continue; }
                if (em_.constCellBySym.count(em_.stripCopySuffix(k))) continue;
                const auto fr = st.firstReadSeq.find(k);
                if (fr != st.firstReadSeq.end() && fr->second < kv.second) { em_.dynGone<void>("slowpath-forward-earlyread"); continue; }
                em_.ssaForwardKeys.insert(em_.stripCopySuffix(k));
            }
            // 环携带写集转交发射侧：其写点须登记直传的同时落格（环头重装载读格），且只保留已准入的键
            for (const std::string& k : st.fwdLoopWritten)
                if (em_.ssaForwardKeys.count(em_.stripCopySuffix(k))) em_.fwdLoopWrittenKeys.insert(em_.stripCopySuffix(k));
        }

    }  // namespace detail
}  // namespace rp::cli
