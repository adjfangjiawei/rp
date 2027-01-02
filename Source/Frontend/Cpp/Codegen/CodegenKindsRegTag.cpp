#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include <functional>
#include <cstdlib>
#include <cstdio>
#include "CodegenKindsKnownState.h"
#include "CodegenKindsInternal.h"

namespace rp::cli {
    namespace detail {


        // kindsConstRegTag 单文件上下文：准入探针 lambda 群 + 逐变量准入主体（原内联段）。
        struct RegTagCtx {
            Emitter& em;
            const ParsedFile& pf2;
            int fid;
            // 三个下标集为只读成员查询：以位图向量替代 std::set（建表 O(N log N)+逐节点分配
            // 在大文件上显著），inSet 与 set.count()>0 逐点等价（含越界返 false）。
            const std::vector<char>& printExprs;
            const std::vector<char>& inSwitchSpan;
            const std::vector<char>& inCondSpan;

            static bool inSet(const std::vector<char>& bs, int i) {
                return i >= 0 && i < (int)bs.size() && bs[(size_t)i] != 0;
            }
            std::set<std::string>& processedRegTagKeys;
            using RegTagOption = Emitter::RegTagOption;

            static bool knownFromParts(BasicKind bk, const std::string& text, const std::string& itext, RegTagOption& out) {
            if (bk == BasicKind::None) { out = {0, ""}; return true; }
            if (bk == BasicKind::String) { out = {1, text}; return true; }
            if (bk == BasicKind::Int) {
                if (itext.empty() || itext.find_first_not_of("0123456789-") != std::string::npos ||
                    std::count(itext.begin(), itext.end(), '-') > 1 ||
                    (itext[0] == '-' && itext.size() < 2)) return false;
                try { (void)std::stoll(itext); } catch (...) { return false; }
                out = {2, itext}; return true;
            }
            return false;
            }

            bool knownLit(const Expr& e, RegTagOption& out) {
                return e.kind == ExprKind::Literal && knownFromParts(e.basicKind, e.textValue, e.intText, out);
            }

            bool isRuntimeI64(int ei) {
                // 运行时 int-64 表达式（random()/整数变量/运算式）：静态类型单成员 int-64 时作 kind3 载荷选项
                if (ei < 0 || ei >= (int)pf2.exprs.size()) return false;
                const auto& ts = pf2.exprs[(size_t)ei].typeSet;
                return ts.size() == 1 && ts[0] == "int-64";
            }

            bool refRecI64(const VarStmt& rv, std::set<std::string>& seen, int depth) {
                    // 简单名引用右值（a=n，Parser 记 Ref 形态、无表达式节点）：源格全部值记录须为 int-64
                    if (depth > 8) return false;
                    VarStmt sv = rv;
                    sv.binding = rv.valueBinding; sv.cellScope = rv.valueScope;
                    sv.cellFile = rv.valueCellFile; sv.cellBlock = rv.valueCellBlock;
                    sv.cellName = rv.valueCellName; sv.slot = rv.valueSlot; sv.ownerFunc = rv.valueOwnerFunc;
                    if (sv.cellName.empty() && !rv.valueParts.empty()) sv.name = rv.valueParts.back();
                    const auto sdk = dstOfVar(sv, fid);
                    if (!sdk.first || sdk.second.empty()) return false;
                    if (!seen.insert(sdk.second).second) return false;  // 自引用/环引用拒绝
                    // 已检查 Name 读点口径：同路径同绑定的读点静态类型单成员 int-64（参数等无写记录形态入口）
                    for (const Expr& ne : pf2.exprs) {
                        if (ne.kind != ExprKind::Name || ne.parts != rv.valueParts || ne.bindKind != rv.valueBinding) continue;
                        if (isLocalish(ne.bindKind)) { if (ne.bindParam != rv.valueSlot) continue; }
                        else if (!rv.valueCellName.empty() && ne.bindCellName != rv.valueCellName) continue;
                        const auto& nts = ne.typeSet;
                        if (nts.size() == 1 && nts[0] == "int-64") return true;
                    }
                    bool any = false;
                    for (const VarStmt& r : pf2.variables) {
                        const auto dk = dstOfVar(r, fid);
                        if (!dk.first || dk.second != sdk.second) continue;
                        switch (r.valueKind) {
                            case VarValueKind::ImplicitNone: continue;  // 裸声明记录不贡献类型
                            case VarValueKind::BasicLit:
                                if (r.basicKind == BasicKind::Int && normalizeTypeName(r.basicType) == "int-64") { any = true; continue; }
                                return false;
                            case VarValueKind::Expr:
                                if (isRuntimeI64(r.exprIndex)) { any = true; continue; }
                                return false;
                            case VarValueKind::Ref:
                                if (refRecI64(r, seen, depth + 1)) { any = true; continue; }
                                return false;
                            default: return false;  // TrueLit/FalseLit/NoneLit：非 int-64
                        }
                    }
                    return any;
            }

            bool refIsRuntimeI64(const VarStmt& rv) {
                std::set<std::string> seen;
                return refRecI64(rv, seen, 0);
            }

            std::string targetKeyOf(const Expr& assignE) {
                if (assignE.a < 0 || assignE.a >= (int)pf2.exprs.size()) return "";
                const Expr& t = pf2.exprs[(size_t)assignE.a];
                if (t.kind != ExprKind::Name) return "";
                const auto dk = resolveName(t, fid);
                return dk.first ? dk.second : std::string();
            }

            void stmtAssigns(const Stmt& st, std::vector<int>& out) {
                out.clear();
                std::function<void(int)> rec = [&](int idx) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size()) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Assign) out.push_back(idx);
                    rec(e.a); rec(e.b);
                    for (int ai : e.args) rec(ai);
                };
                rec(st.expr); rec(st.cond);
            }

            bool readsBadRoot(int root, const std::string& key) {
                bool bad = false;
                const bool rootIsPrint = inSet(printExprs, root);  // print 根内读（含 type(a) 实参）为允许读点
                std::function<void(int, bool)> rec = [&](int idx, bool isTarget) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size() || bad) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Assign) {
                        rec(e.a, true); rec(e.b, false);
                        for (int ai : e.args) rec(ai, false);
                        return;
                    }
                    if (e.kind == ExprKind::Name && !isTarget) {
                        const auto dk = resolveName(e, fid);
                        if (dk.first && dk.second == key && !inSet(printExprs, idx) && !rootIsPrint) bad = true;
                    }
                    rec(e.a, isTarget); rec(e.b, isTarget);
                    for (int ai : e.args) rec(ai, isTarget);
                };
                rec(root, false);
                return bad;
            }

            bool scrutRange(int exprIdx, long long& n) {
                if (exprIdx < 0 || exprIdx >= (int)pf2.exprs.size()) return false;
                const Expr& e0 = pf2.exprs[(size_t)exprIdx];
                const Expr* ce = &e0;
                if (e0.kind == ExprKind::Name) {
                    const auto dk = resolveName(e0, fid);
                    if (!dk.first) return false;
                    const Expr* found = nullptr;
                    for (const auto& vs2 : pf2.variables) {
                        const auto dk2 = dstOfVar(vs2, fid);
                        if (dk2.first && dk2.second == dk.second && vs2.valueKind == VarValueKind::Expr &&
                            vs2.exprIndex >= 0 && vs2.exprIndex < (int)pf2.exprs.size()) { found = &pf2.exprs[(size_t)vs2.exprIndex]; break; }
                    }
                    if (!found) return false;
                    ce = found;
                }
                if (ce->kind != ExprKind::Call || ce->parts.size() != 1 || ce->parts[0] != "random" || ce->args.size() != 1) return false;
                const Expr& ae = pf2.exprs[(size_t)ce->args[0]];
                if (ae.kind != ExprKind::Literal || ae.basicKind != BasicKind::Int) return false;
                try { n = std::stoll(ae.intText); } catch (...) { return false; }
                return n > 0;
            }

            // 变量记录写值 → tag 选项（BasicLit/Expr/Ref/NoneLit；allowImplicitNone 时 ImplicitNone 同 NoneLit）。
            bool varWriteOption(const VarStmt& wv, RegTagOption& o, bool allowImplicitNone) {
                if (wv.valueKind == VarValueKind::BasicLit) return knownFromParts(wv.basicKind, wv.textValue, wv.intText, o);
                if (wv.valueKind == VarValueKind::Expr && wv.exprIndex >= 0 && wv.exprIndex < (int)pf2.exprs.size()) {
                    if (knownLit(pf2.exprs[(size_t)wv.exprIndex], o)) return true;
                    if (isRuntimeI64(wv.exprIndex)) { o = {3, ""}; return true; }  // 运行时 int-64 写：kind3 载荷选项
                    return false;
                }
                if (wv.valueKind == VarValueKind::Ref) {
                    if (refIsRuntimeI64(wv)) { o = {3, ""}; return true; }  // 简单名引用 int-64 变量：kind3 载荷选项
                    return false;
                }
                if (wv.valueKind == VarValueKind::NoneLit || (allowImplicitNone && wv.valueKind == VarValueKind::ImplicitNone)) { o = {0, ""}; return true; }
                return false;
            }

            // 赋值表达式右值 → tag 选项（字面量或运行时 int-64 kind3）。
            bool assignWriteOption(const Expr& ae, RegTagOption& o) {
                if (ae.b >= 0 && ae.b < (int)pf2.exprs.size()) {
                    if (knownLit(pf2.exprs[(size_t)ae.b], o)) return true;
                    if (isRuntimeI64(ae.b)) { o = {3, ""}; return true; }  // 运行时 int-64：kind3 载荷选项
                }
                return false;
            }

            // typed switch 快路径(寄存器操作数)可达性：scrutinee 与各 case 皆 int-64 单类型。
            bool switchTypedOk(int switchSi) {
                const Stmt& sws = pf2.stmts[(size_t)switchSi];
                const auto isI64ts = [&](int ei) -> bool {
                    if (ei < 0 || ei >= (int)pf2.exprs.size()) return false;
                    const auto& ts = pf2.exprs[(size_t)ei].typeSet;
                    return ts.size() == 1 && ts[0] == "int-64";
                };
                if (!isI64ts(sws.expr)) return false;  // typed switch 快路径(寄存器操作数)不可达：不准入
                for (const auto& sc : sws.cases)
                    if (sc.exprs.size() != 1 || !isI64ts(sc.exprs[0])) return false;
                return true;
            }

            void scanIfBranch(const std::string& key, int b0, int b1, int& wcnt, std::vector<RegTagOption>& armOpts, bool& bad) {
                for (int sj = b0; sj < b1 && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                    const Stmt& bs = pf2.stmts[(size_t)sj];
                    if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0 &&
                        bs.varIndex < (int)pf2.variables.size()) {
                        const auto dk2 = dstOfVar(pf2.variables[(size_t)bs.varIndex], fid);
                        if (dk2.first && dk2.second == key) {
                            const VarStmt& wv = pf2.variables[(size_t)bs.varIndex];
                            RegTagOption o;
                            if (!varWriteOption(wv, o, false)) bad = true;
                            else { armOpts.push_back(o); ++wcnt; }
                            continue;
                        }
                    }
                    if (bs.kind == StmtKind::IfStmt || bs.kind == StmtKind::WhileStmt || bs.kind == StmtKind::SwitchStmt) {
                        const int send2 = stmtSpanEnd(pf2.stmts, sj);
                        for (int sk = sj; sk < send2 && sk < (int)pf2.stmts.size() && !bad; ++sk) {
                            const Stmt& ns = pf2.stmts[(size_t)sk];
                            if ((ns.kind == StmtKind::VarDeclStmt || ns.kind == StmtKind::UniqueStmt) && ns.varIndex >= 0 &&
                                ns.varIndex < (int)pf2.variables.size()) {
                                const auto dk3 = dstOfVar(pf2.variables[(size_t)ns.varIndex], fid);
                                if (dk3.first && dk3.second == key) bad = true;
                            }
                            std::vector<int> tmp;
                            stmtAssigns(ns, tmp);
                            for (int ai : tmp)
                                if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                        }
                        continue;
                    }
                    std::vector<int> assigns;
                    stmtAssigns(bs, assigns);
                    for (int ai : assigns) {
                        const Expr& ae = pf2.exprs[(size_t)ai];
                        if (targetKeyOf(ae) != key) continue;
                        RegTagOption o;
                        if (assignWriteOption(ae, o)) { armOpts.push_back(o); ++wcnt; }
                        else bad = true;
                    }
                }
            }

            void scanArmWrites(const std::string& key, int declVar, int& switchSi, int& ifSi, int& ifSpanEnd, bool& ifExhaustive,
                               int& thenWrites, int& elseWrites, std::vector<RegTagOption>& armOpts,
                               std::vector<long long>& caseVals, bool& caseNonlit, bool& bad) {
            for (int si = 0; si < (int)pf2.stmts.size() && !bad; ++si) {
                const Stmt& st = pf2.stmts[(size_t)si];
                if (st.enclosingFunc >= 0) continue;
                if (ifSi >= 0 && si > ifSi && si < ifSpanEnd) continue;  // 指定 if 体内语句已在分支扫描收集
                if (st.kind == StmtKind::IfStmt) {
                    if (inSet(inSwitchSpan, si) || inSet(inCondSpan, si)) { bad = true; break; }
                    const int prevIfSi = ifSi;
                    ifSi = si;
                    ifSpanEnd = stmtSpanEnd(pf2.stmts, si);
                    for (int sj = st.initBegin; sj < st.initEnd && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                        const Stmt& is2 = pf2.stmts[(size_t)sj];
                        if ((is2.kind == StmtKind::VarDeclStmt || is2.kind == StmtKind::UniqueStmt) && is2.varIndex >= 0 &&
                            is2.varIndex < (int)pf2.variables.size()) {
                            const auto dk4 = dstOfVar(pf2.variables[(size_t)is2.varIndex], fid);
                            if (dk4.first && dk4.second == key) bad = true;
                        }
                        std::vector<int> ia;
                        stmtAssigns(is2, ia);
                        for (int ai : ia)
                            if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                    }
                    const int tw0 = thenWrites, ew0 = elseWrites;
                    scanIfBranch(key, st.thenBegin, st.thenEnd, thenWrites, armOpts, bad);
                    const bool hasElse2 = st.elseBegin >= 0 && st.elseEnd > st.elseBegin;
                    if (hasElse2) scanIfBranch(key, st.elseBegin, st.elseEnd, elseWrites, armOpts, bad);
                    if (!bad && thenWrites == tw0 && elseWrites == ew0) {
                        ifSi = prevIfSi;  // 本 if 无同键写：不指定，不拦截后续 switch 准入
                        ifSpanEnd = prevIfSi >= 0 ? stmtSpanEnd(pf2.stmts, prevIfSi) : -1;
                    } else if (!bad && (prevIfSi >= 0 || switchSi >= 0)) bad = true;
                    else if (!bad) ifExhaustive = hasElse2 && thenWrites > tw0 && elseWrites > ew0;
                    continue;
                }
                if (st.kind == StmtKind::SwitchStmt) {
                    for (const auto& sc : st.cases) {
                        if (sc.fallthrough) bad = true;
                        if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)pf2.exprs.size()) {
                            const Expr& ce = pf2.exprs[(size_t)sc.exprs[0]];
                            RegTagOption co;
                            if (knownLit(ce, co) && co.kind == 2) {
                                try { caseVals.push_back(std::stoll(co.text)); } catch (...) { caseNonlit = true; }
                            } else caseNonlit = true;
                        } else caseNonlit = true;
                        for (int sj = sc.begin; sj < sc.end && sj >= 0 && sj < (int)pf2.stmts.size() && !bad; ++sj) {
                            const Stmt& bs = pf2.stmts[(size_t)sj];
                            if ((bs.kind == StmtKind::VarDeclStmt || bs.kind == StmtKind::UniqueStmt) && bs.varIndex >= 0 &&
                                bs.varIndex < (int)pf2.variables.size()) {
                                // case 体写形态之一: VarDeclStmt + 影子 VarStmt（值在变量记录上）
                                const auto dk2 = dstOfVar(pf2.variables[(size_t)bs.varIndex], fid);
                                if (dk2.first && dk2.second == key) {
                                    if (switchSi < 0) switchSi = si;
                                    else if (switchSi != si) bad = true;
                                    const VarStmt& wv = pf2.variables[(size_t)bs.varIndex];
                                    RegTagOption o;
                                    if (!varWriteOption(wv, o, false)) bad = true;
                                    else armOpts.push_back(o);
                                    continue;
                                }
                            }
                            if (bs.kind == StmtKind::IfStmt || bs.kind == StmtKind::WhileStmt || bs.kind == StmtKind::SwitchStmt) {
                                const int send2 = stmtSpanEnd(pf2.stmts, sj);
                                std::vector<int> tmp;
                                for (int sk = sj; sk < send2 && sk < (int)pf2.stmts.size() && !bad; ++sk) {
                                    stmtAssigns(pf2.stmts[(size_t)sk], tmp);
                                    for (int ai : tmp)
                                        if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
                                }
                                continue;
                            }
                            std::vector<int> assigns;
                            stmtAssigns(bs, assigns);
                            for (int ai : assigns) {
                                const Expr& ae = pf2.exprs[(size_t)ai];
                                if (targetKeyOf(ae) != key) continue;
                                if (switchSi < 0) switchSi = si;
                                else if (switchSi != si) bad = true;
                                RegTagOption o;
                                if (assignWriteOption(ae, o)) armOpts.push_back(o);
                                else bad = true;
                            }
                        }
                    }
                    continue;
                }
                if (inSet(inSwitchSpan, si)) continue;
                if ((st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt) && st.varIndex >= 0 &&
                    st.varIndex != declVar && st.varIndex < (int)pf2.variables.size()) {
                    const auto dk2 = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                    if (dk2.first && dk2.second == key) bad = true;  // switch 外的同键声明写：不准入
                }
                std::vector<int> assigns;
                stmtAssigns(st, assigns);
                for (int ai : assigns)
                    if (targetKeyOf(pf2.exprs[(size_t)ai]) == key) bad = true;
            }
            }

            void collectSeqWrites(const std::string& key, int declVar, std::vector<RegTagOption>& seqOpts, bool& bad) {
                // 顶层顺序写（根级 VarDecl 记录不在 pf2.stmts 内，由顶层事件发射，如 if 之后的
                // a="hello1"）：同键、非声明初值、未被分支/switch 扫描覆盖（无对应 VarDeclStmt）的
                // 记录，其选项必须入表——此前漏收致发射端查无选项静默置 0 输出错值。形态不可判定则拒绝准入。
                if (!bad) {
                    std::set<int> coveredVar;
                    for (const Stmt& s2 : pf2.stmts)
                        if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0) coveredVar.insert(s2.varIndex);
                    for (int vi2 = 0; vi2 < (int)pf2.variables.size() && !bad; ++vi2) {
                        if (vi2 == declVar || coveredVar.count(vi2)) continue;
                        const VarStmt& wv = pf2.variables[(size_t)vi2];
                        if (wv.enclosingFunc >= 0) continue;
                        const auto dk5 = dstOfVar(wv, fid);
                        if (!dk5.first || dk5.second != key) continue;
                        RegTagOption o;
                        if (!varWriteOption(wv, o, true)) bad = true;
                        else seqOpts.push_back(o);
                }
            }
            }

            bool hasBadReads(const std::string& key) {
                bool bad = false;
                for (const Stmt& st : pf2.stmts) {
                    if (readsBadRoot(st.expr, key) || readsBadRoot(st.cond, key)) { bad = true; break; }
                    if (st.kind == StmtKind::SwitchStmt) {
                        for (const auto& sc : st.cases)
                            for (int ei : sc.exprs)
                                if (readsBadRoot(ei, key)) { bad = true; break; }
                    }
                }
                if (!bad) {
                    for (const auto& vs2 : pf2.variables)
                        if (vs2.valueKind == VarValueKind::Expr && vs2.exprIndex >= 0 && readsBadRoot(vs2.exprIndex, key)) { bad = true; break; }
                }
                return bad;
            }

            void processVar(const VarStmt& vs) {
                if (vs.enclosingFunc >= 0 || vs.addrBind || vs.addrAliased) return;  // addrDeadInit（初值未被观察）对寄存器 tag 无害：初值码仅作 phi 无匹配边，不在此过滤
                const auto dk = dstOfVar(vs, fid);
                if (!dk.first || dk.second.empty()) return;
                const std::string& key = dk.second;
                if (key.rfind("rpG$", 0) != 0 && key.rfind("rpB$", 0) != 0) return;
                if (!processedRegTagKeys.insert(key).second) return;  // 同键影子 VarStmt 只处理一次
                // 同键可有多条 VarStmt（case 体赋值各生成影子记录）：初值以源码位置最早的那条（真声明）为准
                int declVar = -1;
                for (int vi2 = 0; vi2 < (int)pf2.variables.size(); ++vi2) {
                    const auto dk2 = dstOfVar(pf2.variables[(size_t)vi2], fid);
                    if (!dk2.first || dk2.second != key) continue;
                    if (declVar < 0 ||
                        pf2.variables[(size_t)vi2].location.line < pf2.variables[(size_t)declVar].location.line ||
                        (pf2.variables[(size_t)vi2].location.line == pf2.variables[(size_t)declVar].location.line &&
                         pf2.variables[(size_t)vi2].location.col < pf2.variables[(size_t)declVar].location.col))
                        declVar = vi2;
                }
                if (declVar < 0) return;
                const VarStmt& dvs = pf2.variables[(size_t)declVar];
                RegTagOption initOpt;
                bool ok = true;
                if (dvs.valueKind == VarValueKind::BasicLit) ok = knownFromParts(dvs.basicKind, dvs.textValue, dvs.intText, initOpt);
                else if (dvs.valueKind == VarValueKind::Expr && dvs.exprIndex >= 0 && dvs.exprIndex < (int)pf2.exprs.size()) {
                    ok = knownLit(pf2.exprs[(size_t)dvs.exprIndex], initOpt);
                    if (!ok && isRuntimeI64(dvs.exprIndex)) { initOpt = {3, ""}; ok = true; }  // 运行时 int 初值 kind3（穷举不可达可舍；非穷举时载荷取初值 SSA，见 storeInit）
                }
                else if (dvs.valueKind == VarValueKind::Ref && refIsRuntimeI64(dvs)) { initOpt = {3, ""}; ok = true; }  // 简单名引用 int 初值 kind3
                else if (vs.valueKind == VarValueKind::NoneLit) initOpt = {0, ""};
                else ok = false;
                if (!ok) return;
                int switchSi = -1;
                int ifSi = -1, ifSpanEnd = -1;
                bool ifExhaustive = false;
                int thenWrites = 0, elseWrites = 0;
                bool bad = false;
                std::vector<RegTagOption> armOpts;
                std::vector<RegTagOption> seqOpts;  // 顶层顺序写记录（不在语句表内）的选项，入表见下
                std::vector<long long> caseVals;
                bool caseNonlit = false;
                scanArmWrites(key, declVar, switchSi, ifSi, ifSpanEnd, ifExhaustive, thenWrites, elseWrites, armOpts, caseVals, caseNonlit, bad);
                collectSeqWrites(key, declVar, seqOpts, bad);
                if (bad || armOpts.empty()) return;
                if (switchSi >= 0 && ifSi >= 0) return;  // 写点横跨 switch 与 if 两种汇合结构：不准入
                if (switchSi < 0 && ifSi < 0) return;
                if (switchSi >= 0 && inSet(inCondSpan, switchSi)) return;  // switch 嵌在 if/while 跨度内：tag 状态无汇合点，不准入
                if (switchSi >= 0 && !switchTypedOk(switchSi)) return;
                if (hasBadReads(key)) return;
                if (bad) return;
                bool exhaustive = false;
                {
                    long long rn = -1;
                    if (switchSi >= 0 && !caseNonlit && scrutRange(pf2.stmts[(size_t)switchSi].expr, rn)) {
                        std::set<long long> cs(caseVals.begin(), caseVals.end());
                        exhaustive = (long long)cs.size() == rn && (long long)caseVals.size() == rn;
                        if (exhaustive)
                            for (long long v : cs)
                                if (v < 0 || v >= rn) exhaustive = false;
                    }
                }
                if (ifSi >= 0 && ifExhaustive) exhaustive = true;  // if/else 两分支皆写：初值不可达
                std::vector<RegTagOption> opts;
                const auto addOpt = [&](const RegTagOption& o) {
                    for (const auto& x : opts)
                        if (x.kind == o.kind && x.text == o.text) return;
                    opts.push_back(o);
                };
                if (!exhaustive) addOpt(initOpt);
                for (const auto& o : armOpts) addOpt(o);
                for (const auto& o : seqOpts) addOpt(o);
                if (opts.empty() || opts.size() > 4) return;  // tag 限 2bit：至多 4 个值选项（同值写折叠为一个选项）
                em.regTagKeys.insert(em.stripCopySuffix(key));
                em.regTagOptions[em.stripCopySuffix(key)] = opts;
            }
        };

        void KindsEmitter::kindsConstRegTag() {
            // 寄存器 tag 准入：全局变量初值为编译期已知值（none/字符串字面量/i64 整数字面量），
            // 写为编译期已知值或运行时 int-64 表达式（kind3：tag 码与载荷 i64 寄存器各在汇合点 phi，
            // 如 if/else 一臂 a=random(10)、另一臂 a="hello" 时 1bit tag 按寄存器分派打印）、
            // 写仅在单个无穿透 switch 的 case 直属体内（switch 本身不在 if/while 跨度内），或单个顶层 if/else 的
            // 直属分支内（if 本身不嵌套于 if/while/switch 跨度、初始化段无同键写）、读仅出现在顶层 print
            // （含 print type(a) 只读选项类型、值内容不物化）、去重选项 ≤4（2bit tag 码）时入集：该变量零存储——
            // tag 码全程活在寄存器（写点直写码、汇合处 phi、无静态格无拷贝）、print 按 tag 寄存器分派。
            // switch 穷举操作数全域、或 if/else 两分支皆写时初值不可达可舍。
            {
                for (int fid = 0; fid < em_.filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = em_.sys->file(em_.sys->filePaths()[(size_t)fid]).parsed;
                    if (pf2.variables.empty()) continue;  // 无变量则无 processVar 调用：预扫描纯浪费，跳过整文件
                    std::vector<char> printExprs(pf2.exprs.size(), 0);
                    for (const Stmt& st : pf2.stmts)
                        if (st.enclosingFunc < 0 && st.kind == StmtKind::PrintStmt && st.expr >= 0 &&
                            st.expr < (int)printExprs.size()) printExprs[(size_t)st.expr] = 1;
                    std::vector<char> inSwitchSpan(pf2.stmts.size(), 0), inCondSpan(pf2.stmts.size(), 0);
                    for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                        const Stmt& st0 = pf2.stmts[(size_t)si];
                        if (st0.kind == StmtKind::SwitchStmt || st0.kind == StmtKind::IfStmt || st0.kind == StmtKind::WhileStmt) {
                            const int send = stmtSpanEnd(pf2.stmts, si);
                            for (int sj = si + 1; sj < send && sj < (int)pf2.stmts.size(); ++sj) {
                                if (st0.kind == StmtKind::SwitchStmt) inSwitchSpan[(size_t)sj] = 1;
                                else inCondSpan[(size_t)sj] = 1;
                            }
                        }
                    }
                    std::set<std::string> processedRegTagKeys;
                    RegTagCtx ctx{em_, pf2, fid, printExprs, inSwitchSpan, inCondSpan, processedRegTagKeys};
                    for (const VarStmt& vs : pf2.variables) ctx.processVar(vs);
                }
            }
        }


    }  // namespace detail
}  // namespace rp::cli
