#include "CodegenEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {


        void Emitter::kindsConstAdmitFinal(const ConstCellScan& st) {
            // 准入（终值口径）：顺序终值编译期可确定、无污染（条件写/不可评写/清空/未定读/顶层调用读均污染）、
            // 无早读（末读序号不早于末定写序号）、非 bad（函数内读写/索引基/取址/输出参等）→ 终值入常量格。
            // 多写顺序场景（如 a="a" 后 a=15）按终值零存储：中间写不落格、读点代入终值；单写场景与旧口径等价。
            for (const auto& kv : st.curVal) {
                const std::string& k = kv.first;
                if (!st.globalKeys.count(k)) { dynGone<void>("slowpath-constfinal-nonglobal"); continue; }
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) { dynGone<void>("slowpath-constfinal-prefix"); continue; }
                if (st.bad.count(k)) { dynGone<void>("slowpath-constfinal-bad"); continue; }
                if (st.seqTaint.count(k)) { dynGone<void>("slowpath-constfinal-taint"); continue; }
                const auto lw = st.lastWriteSeq.find(k);
                if (lw == st.lastWriteSeq.end()) { dynGone<void>("slowpath-constfinal-nowrite"); continue; }
                const auto fr = st.firstReadSeq.find(k);
                if (fr != st.firstReadSeq.end() && fr->second < lw->second) { dynGone<void>("slowpath-constfinal-earlyread"); continue; }  // 早读存在：终值代入会改变早期读点的值
                const auto lr = st.lastReadSeq.find(k);
                if (lr != st.lastReadSeq.end() && lr->second < lw->second) { dynGone<void>("slowpath-constfinal-lateread"); continue; }
                constCellBySym[stripCopySuffix(k)] = kv.second;
            }
        }

        void Emitter::kindsConstAdmitRepeat() {
            // 重复打印常量字符串准入（P11）：全局变量声明值为已知字符串字面量、同键 VarStmt 恰一条、
            // 全程序无对该键的 Assign 写、全部读仅出现在顶层 print 的 ↑ 整数字面量重复基位置时，
            // 入常量格（零存储；箭头基读在顺序扫描中污染终值准入，此处按读点形态单独放行）。
            // print 读点按常量文本同一池指针连打 count+1 份直写输出（见 CodegenStmt PrintStmt）。
            {
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (const VarStmt& vs : pf2.variables) {
                        if (vs.enclosingFunc >= 0 || vs.addrBind || vs.addrAliased || vs.addrDeadInit) continue;
                        const auto dk = dstOfVar(vs, fid);
                        if (!dk.first || dk.second.empty()) continue;
                        const std::string& key = dk.second;
                        if (key.rfind("rpG$", 0) != 0 && key.rfind("rpB$", 0) != 0) continue;
                        const std::string skey = stripCopySuffix(key);
                        if (constCellBySym.count(skey)) continue;
                        int sameKey = 0;
                        for (const VarStmt& vs2 : pf2.variables) {
                            const auto dk2 = dstOfVar(vs2, fid);
                            if (dk2.first && dk2.second == key) ++sameKey;
                        }
                        if (sameKey != 1) { dynGone<void>("slowpath-repeatconst-multikey"); continue; }  // 慢路径桩：同键多声明使重复打印常量候选被否决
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
                        if (bad2) { dynGone<void>("slowpath-repeatconst-disqualified"); continue; }  // 慢路径桩：存在写/额外读点使重复打印常量候选被否决
                        constCellBySym[skey] = ConstCellVal{BasicKind::String, "", 0.0, false, text, "string", fid};
                    }
                }
            }
        }

        void Emitter::kindsConstAdmitForward(const ConstCellScan& st) {
            // SSA 直传准入：全局键、非 fwdBad、非 fwdTaint（条件写/索引写/清空/别名绑/跨文件）、首写前无读
            // （firstReadSeq 不早于 fwdFirstWriteSeq）→ 写点登记 SSA、读点同函数直传，零格零存储。
            // 多写场景按写点逐次更新直传值；运行期值（如 random(10) 结果）亦然。
            // 性能纪律：排除集 fwdBad 只收指名来源（函数内读写/索引面/输出参/取址/跨文件），顶层箭头写与常量折叠的 bad 集解耦。
            for (const auto& kv : st.fwdFirstWriteSeq) {
                const std::string& k = kv.first;
                if (!st.globalKeys.count(k)) { dynGone<void>("slowpath-forward-nonglobal"); continue; }
                if (k.rfind("rpG$", 0) != 0 && k.rfind("rpB$", 0) != 0 && k.rfind("rpS$", 0) != 0) { dynGone<void>("slowpath-forward-prefix"); continue; }
                if (st.fwdBad.count(k)) { dynGone<void>("slowpath-forward-fwdbad"); continue; }
                if (st.fwdTaint.count(k)) { dynGone<void>("slowpath-forward-taint"); continue; }
                if (constCellBySym.count(stripCopySuffix(k))) continue;
                const auto fr = st.firstReadSeq.find(k);
                if (fr != st.firstReadSeq.end() && fr->second < kv.second) { dynGone<void>("slowpath-forward-earlyread"); continue; }
                ssaForwardKeys.insert(stripCopySuffix(k));
            }
            // 环携带写集转交发射侧：其写点须登记直传的同时落格（环头重装载读格），且只保留已准入的键
            for (const std::string& k : st.fwdLoopWritten)
                if (ssaForwardKeys.count(stripCopySuffix(k))) fwdLoopWrittenKeys.insert(stripCopySuffix(k));
        }

    }  // namespace detail
}  // namespace rp::cli
