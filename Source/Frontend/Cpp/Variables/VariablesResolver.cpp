#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <chrono>
#include <iostream>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace rp::modules {
    namespace variables {


        void VarResolver::run() {
        size_t totalVars = 0;
        bool anyExprLayer = false;
        for (const auto& path : sys_.filePaths_) {
            const ParsedFile& pf0 = sys_.resolvedFiles.at(path).parsed;
            totalVars += pf0.variables.size();
            if (pf0.hasExprLayer()) anyExprLayer = true;
        }
        if (totalVars == 0 && !anyExprLayer) return;






        // if/while 初始化影子清单：init 里新建的 InitLocal 若外层同名已绑，记拷贝入来源（第 6 篇）

        findEnclosingLocal = [this](int fid, int fromFunc, const std::string& name, const Location& defLoc,
                                 VarBinding& kindOut, int& slotOut, int& ownerOut) -> bool {
            return findEnclosingLocalImpl(fid, fromFunc, name, defLoc, kindOut, slotOut, ownerOut);
        };
        // enclosing 链上同名声明查找：沿 parentFunc 链逐层——先本层位置序在定义点前的最晚声明（VarStmt），




        // ---- 主遍：按执行处理序逐文件、逐块处理块顶层语句与函数定义点快照 ----
        std::unordered_map<int, int> topNextSlotByFile;   // 文件顶层初始化函数的槽位计数（语句内局部跨块续号）
        static const bool timingV = std::getenv("RP_TIMING") != nullptr;
        using vClk = std::chrono::steady_clock;
        const auto vT0 = vClk::now();
        for (const std::filesystem::path& path : sys_.linkOrder())
            resolveTopFileMainPass(path, topNextSlotByFile);
        const auto vT1 = vClk::now();

        checkExportedBlockUniqueness();
        buildExportedBlockIndex();
        expandVarReexports();
        fillImportBinds();
        backfillImportRecs();
        resolveDeferredDottedVars();
        resolveDeferredDottedExprs();

        checkFuncVarDeps();
        if (timingV)
            std::cerr << "计时 varresolver: mainPass=" << (long long)std::chrono::duration_cast<std::chrono::milliseconds>(vT1 - vT0).count()
                      << "ms post=" << (long long)std::chrono::duration_cast<std::chrono::milliseconds>(vClk::now() - vT1).count() << "ms\n";
        }

        void VarResolver::resolveTopFileMainPass(const std::filesystem::path& pathToFile,
                                               std::unordered_map<int, int>& topNextSlotByFile) {
            ResolvedFile& file = sys_.resolvedFiles.at(pathToFile);
            ParsedFile& pf = file.parsed;
            const int fid = pf.fileId;
            static const bool timingV2 = std::getenv("RP_TIMING") != nullptr;
            using vClk = std::chrono::steady_clock;
            const auto vT0 = vClk::now();
            analyzeAddrBind(pf);
            const auto vT1 = vClk::now();
            int& topNextSlot = topNextSlotByFile[fid];
            std::unordered_set<int> ownedTopVars;
            std::vector<int> topStmtRoots;
            collectTopStmtRoots(pf, ownedTopVars, topStmtRoots);
            std::vector<TopEv> events = buildTopEvents(pf, ownedTopVars, topStmtRoots);
            std::unordered_map<int, std::unordered_map<std::string, BlockBoundEntry>> blockBound;  // blockId -> 名 -> 归属/导入记录
            std::unordered_set<std::string> topModuleNames;   // seg\x1fname：已处理到的整模块导入名（顶层语句行走判模块值用）
            TopFileCtx tc{pf, file, fid, blockBound, topModuleNames, topNextSlot};
            const auto vT2 = vClk::now();
            for (const TopEv& ev : events) {
                ++curSeq;
                if (ev.rank == 1) {   // 顶层语句根：语句内绑定（块变量同口径经 topLookup）
                    NameStateMap env;
                    walkTopOne(tc, ev.idx, env, 0, false);
                    continue;
                }
                if (ev.rank == 2) {
                    const FunctionDecl& fn = pf.functions[(size_t)ev.idx];
                    FuncSnap snap{scopeKeyOf(fid, fn.segment), fid, fn.blockId, curSeq};
                    snaps[((long long)fid << 32) | (unsigned int)ev.idx] = snap;
                    resolveFuncBody(fid, ev.idx, snaps[((long long)fid << 32) | (unsigned int)ev.idx]);
                    continue;
                }
                handleTopVarEvent(tc, file, pf.variables[(size_t)ev.idx], blockBound, topModuleNames);
            }
            if (timingV2)
                std::cerr << "计时 topfile: addrBind=" << (long long)std::chrono::duration_cast<std::chrono::milliseconds>(vT1 - vT0).count()
                          << "ms collectEvents=" << (long long)std::chrono::duration_cast<std::chrono::milliseconds>(vT2 - vT1).count()
                          << "ms walk=" << (long long)std::chrono::duration_cast<std::chrono::milliseconds>(vClk::now() - vT2).count() << "ms\n";
        }

        void VarResolver::collectTopStmtRoots(ParsedFile& pf, std::unordered_set<int>& ownedTopVars,
                                              std::vector<int>& topStmtRoots) {
    {
        std::vector<char> covered(pf.stmts.size(), 0);
        const auto markRange = [&](int b2, int e2) {
            if (b2 < 0) return;
            for (int i = b2; i < e2 && i < (int)pf.stmts.size(); ++i) covered[(size_t)i] = 1;
        };
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s2 = pf.stmts[(size_t)i];
            if (s2.enclosingFunc >= 0) continue;
            markRange(s2.initBegin, s2.initEnd);
            markRange(s2.thenBegin, s2.thenEnd);
            markRange(s2.elseBegin, s2.elseEnd);
            for (const auto& cs3 : s2.cases) markRange(cs3.begin, cs3.end);
        }
        for (int i = 0; i < (int)pf.stmts.size(); ++i) {
            const Stmt& s2 = pf.stmts[(size_t)i];
            if (s2.enclosingFunc >= 0) continue;
            if (covered[(size_t)i]) {
                if ((s2.kind == StmtKind::VarDeclStmt || s2.kind == StmtKind::UniqueStmt) && s2.varIndex >= 0)
                    ownedTopVars.insert(s2.varIndex);
            } else if (s2.kind != StmtKind::VarDeclStmt && s2.kind != StmtKind::UniqueStmt) {
                topStmtRoots.push_back(i);   // 根级 VarDeclStmt 由块顶层变量事件处理
            }
        }
    }
        }

        std::vector<VarResolver::TopEv> VarResolver::buildTopEvents(
        ParsedFile& pf, const std::unordered_set<int>& ownedTopVars, const std::vector<int>& topStmtRoots) {
    const auto prioKeyOf = [&](int blockId) {
        const auto it = pf.blockPrios.find(blockId);
        return it == pf.blockPrios.end() ? std::pair<int, double>{1, 0.0} : std::pair<int, double>{0, it->second};
    };
    std::vector<TopEv> events;
    for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
        const VarStmt& st = pf.variables[(size_t)vi];
        if (st.enclosingFunc < 0 && !ownedTopVars.count(vi)) {
            const auto pk = prioKeyOf(st.blockId);
            events.push_back({0, vi, pk.first, pk.second, st.location.line, st.location.col});
        }
    }
    for (const int si : topStmtRoots) {
        const Stmt& s2 = pf.stmts[(size_t)si];
        const auto pk = prioKeyOf(s2.blockId);
        events.push_back({1, si, pk.first, pk.second, s2.location.line, s2.location.col});
    }
    for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
        const FunctionDecl& fn = pf.functions[(size_t)fi];
        if (fn.parentFunc < 0) {
            const auto pk = prioKeyOf(fn.blockId);
            events.push_back({2, fi, pk.first, pk.second, fn.location.line, fn.location.col});
        }
    }
    // 同上：输入序为变量、函数各按下标记升序，平局键 (isFunc,idx) 复刻稳定序，免临时缓冲
    std::sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
        if (a.prioPhase != b.prioPhase) return a.prioPhase < b.prioPhase;
        if (a.prio != b.prio) return a.prio < b.prio;
        if (a.line != b.line) return a.line < b.line;
        if (a.col != b.col) return a.col < b.col;
        if (a.rank != b.rank) return a.rank < b.rank;
        return a.idx < b.idx;
    });
            return events;
        }

        void VarResolver::handleTopVarEvent(TopFileCtx& tc, ResolvedFile& file, VarStmt& stmt,
                                          BlockBoundMap& blockBound, std::unordered_set<std::string>& topModuleNames) {
            ParsedFile& pf = tc.pf;
            const std::string scope = scopeKeyOf(tc.fid, stmt.segment);
        // 右值先读（单名）：与左值同规则在本块查找/建块变量
        if (stmt.valueKind == VarValueKind::Ref) {
            if (stmt.valueParts.size() == 1) {
                const std::string& rname = stmt.valueParts[0];
                const Binding* mb = file.bindings.find({stmt.segment, rname});
                const auto fm = sys_.scopeFuncMember(scope, rname, false);
                bool funcOnlyRhs = false;
                if (!(mb != nullptr && !mb->isFunction) &&
                    blockBound[stmt.blockId].count(rname) == 0 &&
                    trueCells.count(trueKey(scope, rname)) == 0 &&
                    fm.first >= 0)
                    funcOnlyRhs = true;  // 右值是同作用域函数名：函数值赋值（合法形态由 FuncAddrAnalyzer 判定槽位形态）
                if (funcOnlyRhs) {
                    stmt.funcValueFile = fm.first;
                    stmt.funcValueFunc = fm.second;
                } else {
                    const auto [ref, vrec] = topLookup(tc, stmt.blockId, scope, rname, false, stmt.location);
                    stmt.valueBinding = ref.kind;
                    stmt.valueScope = ref.scope;
                    stmt.valueCellFile = ref.fileId;
                    stmt.valueCellBlock = ref.block;
                    stmt.valueCellName = ref.cellName;
                    stmt.valueImportRec = vrec;
                }
            } else {
                deferred.emplace_back(&stmt, tc.fid);
            }
        }
        if (stmt.valueKind == VarValueKind::Expr && stmt.exprIndex >= 0) {
            NameStateMap emptyEnv;
            BindCtx c = makeTopCtx(tc, emptyEnv, stmt.segment, stmt.blockId, 0);
            bindExpr(pf, stmt.exprIndex, c);
        }
        if (stmt.form == VarForm::ImportBind) {
            // 段落顶层 import：整模块已先行导入（Resolve），此处按分类绑入本块/真全局。
            const ImpClass cls = classifyImport(file, stmt);
            const std::string effName = stmt.nameImplicit
                ? (cls.kind == 2 ? stmt.lhsParts.back()
                                 : (stmt.lhsParts.empty() ? stmt.name : stmt.lhsParts[0]))
                : stmt.name;
            stmt.name = effName;
            if (cls.kind == 2) {
                // 变量成员：本块绑定指向源单元（掩盖其余成员），存储归源模块
                ImportBindRec rec;
                rec.kind = VarBinding::BlockGlobal;
                rec.scope = cls.scope;
                rec.member = stmt.lhsParts.back();
                rec.bindName = effName;
                rec.seq = curSeq;
                rec.fid = tc.fid;
                rec.blockId = stmt.blockId;
                rec.loc = stmt.location;
                rec.ref = {VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member};
                const int ridx = (int)importBinds.size();
                importBinds.push_back(rec);
                impByBlock[blockKey(tc.fid, stmt.blockId, "")].push_back(ridx);
                blockBound[stmt.blockId][effName] = {{VarBinding::BlockGlobal, -1, -1, cls.scope, rec.member}, ridx};
                stmt.binding = VarBinding::BlockGlobal;
                stmt.cellScope = cls.scope;
                stmt.cellFile = -1;
                stmt.cellBlock = -1;
                stmt.cellName = rec.member;
                stmt.importRec = ridx;
            } else if (cls.kind == 1 && stmt.shared) {
                // ↑([global] shared) import 的模块值：本模块真全局单元，全模块唯一
                declareTrueGlobal(tc, stmt, scope, cls.identity, true);
                topModuleNames.insert(stmt.segment + '\x1f' + effName);
            } else if (cls.kind == 1) {
                // 普通/global 模块值导入：本块变量占位（点分读写走段落 bindings 定源）；shared 不在此
                topModuleNames.insert(stmt.segment + '\x1f' + effName);
                const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, effName, stmt.exported, stmt.location);
                stmt.binding = ref.kind;
                stmt.cellScope = ref.scope;
                stmt.cellFile = ref.fileId;
                stmt.cellBlock = ref.block;
                stmt.cellName = ref.cellName;
                stmt.importRec = lrec;
            } else {
                stmt.binding = VarBinding::Unresolved;  // 单个函数导入
            }
            return;
        }
        if (stmt.lhsParts.size() > 1) {
            if (stmt.valueKind != VarValueKind::Ref || stmt.valueParts.size() <= 1)
                deferred.emplace_back(&stmt, tc.fid);
            return;
        }
        const std::string& name = stmt.name;
        if (stmt.addrBind && stmt.addrTargetExpr >= 0 && stmt.addrTargetExpr < (int)pf.exprs.size()) {
            // address(getaddress(目标))：段落顶层绑定直指目标格，不另建块格（第 8 篇）
            const Expr& te = pf.exprs[(size_t)stmt.addrTargetExpr];
            bool addrHandled = false;
            int litB = -1; int litIdx = -1; const std::string* litText = nullptr;
            if ((!stmt.addrDeadInit || addrDirectOverwriteFits(pf, stmt)) && te.kind == ExprKind::Literal && (te.basicKind == BasicKind::String || te.basicKind == BasicKind::Bytes)) {
                litB = te.basicKind == BasicKind::Bytes ? 1 : 0; litIdx = stmt.addrTargetExpr; litText = &te.textValue;
            }
            else if (stmt.addrPoolBind && te.kind == ExprKind::Call && te.parts.size() == 1 &&
                        (te.parts[0] == "bytes" || te.parts[0] == "str") && te.args.size() == 1 && te.args[0] >= 0 &&
                        te.args[0] < (int)pf.exprs.size()) {
                // 只读不改（读后可被整体覆盖）：不逃逸，直绑字面量池格（第 8 篇）
                const Expr& ae = pf.exprs[(size_t)te.args[0]];
                if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String) {
                    litB = te.parts[0] == "bytes" ? 1 : 0; litText = &ae.textValue;
                }
            }
            if (litText != nullptr) {
                stmt.binding = VarBinding::LiteralGlobal;
                stmt.cellScope = "LIT";
                stmt.cellFile = tc.fid;
                stmt.cellBlock = -1;
                stmt.cellName = std::string("LITM") + (litB ? "B" : "S") + *litText;
                stmt.importRec = -1;
                blockBound[stmt.blockId][name] =
                    {{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName}, -1};
                addrHandled = true;
            } else if (te.kind == ExprKind::Name && te.parts.size() == 1 &&
                       te.bindKind != VarBinding::Unresolved &&
                       (te.bindKind == VarBinding::BlockGlobal || te.bindKind == VarBinding::TrueGlobal ||
                        te.bindKind == VarBinding::LiteralGlobal)) {
                stmt.binding = te.bindKind;
                stmt.cellScope = te.bindScope;
                stmt.cellFile = te.bindFile;
                stmt.cellBlock = te.bindBlock;
                stmt.cellName = te.bindCellName;
                stmt.importRec = te.bindRec;
                blockBound[stmt.blockId][name] =
                    {{te.bindKind, te.bindFile, te.bindBlock, te.bindScope, te.bindCellName}, te.bindRec};
                addrHandled = true;
            }
            if (addrHandled) { stmt.addrAliased = true; return; }
        }
        switch (stmt.form) {
            case VarForm::ColonEq:  // := 只提供 shared：段落顶层无 global 时仍是真全局声明（无 global 关键字，函数内无访问权限）
                declareTrueGlobal(tc, stmt, scope, "", false);
                break;
            case VarForm::GlobalSemi:
            case VarForm::GlobalAssign:
                // 带 shared（global shared a=v）或带 :=（global a:=v）时真全局；
                // 只写普通 global（无 shared、无 :=）只是本块变量的显式声明。
                if (stmt.shared || stmt.colonEq) {
                    declareTrueGlobal(tc, stmt, scope, "", true);
                } else {
                    const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, stmt.exported, stmt.location);
                    stmt.binding = ref.kind;
                    stmt.cellScope = ref.scope;
                    stmt.cellFile = ref.fileId;
                    stmt.cellBlock = ref.block;
                    stmt.cellName = ref.cellName;
                    stmt.importRec = lrec;
                    // 纯 global 声明：本块变量自此对函数有访问权限（真全局同理，topLookup 已命中其格时）
                    if (stmt.binding == VarBinding::TrueGlobal) {
                        TrueCell& tc = trueCells[trueKey(scope, name)];
                        if (tc.globalSeq < 0) tc.globalSeq = curSeq;
                    } else if (stmt.binding == VarBinding::BlockGlobal) {
                        BlockCell& bc = blockCells[blockKey(tc.fid, stmt.blockId, name)];
                        if (bc.globalSeq < 0) bc.globalSeq = curSeq;
                    }
                }
                break;
            case VarForm::DeclSemi:
            case VarForm::Assign: {
                if (stmt.weak && stmt.form == VarForm::Assign && stmt.valueKind == VarValueKind::Ref &&
                    (stmt.valueBinding == VarBinding::BlockGlobal || stmt.valueBinding == VarBinding::TrueGlobal)) {
                    // 弱名不建自己的块格：blockBound 中直接指向目标格，后续读写与目标同格。
                    stmt.binding = stmt.valueBinding;
                    stmt.cellScope = stmt.valueScope;
                    stmt.cellFile = stmt.valueCellFile;
                    stmt.cellBlock = stmt.valueCellBlock;
                    stmt.cellName = stmt.valueCellName;
                    stmt.importRec = stmt.valueImportRec;
                    blockBound[stmt.blockId][name] =
                        {{stmt.valueBinding, stmt.valueCellFile, stmt.valueCellBlock, stmt.valueScope, stmt.valueCellName},
                         stmt.valueImportRec};
                    break;
                }
                if (stmt.litPoolBind) {
                    stmt.binding = VarBinding::LiteralGlobal;
                    stmt.cellScope = "LIT";
                    stmt.cellFile = tc.fid;
                    stmt.cellBlock = -1;
                    stmt.cellName = stmt.litPoolCell;
                    stmt.importRec = -1;
                    stmt.addrAliased = true;
                    blockBound[stmt.blockId][name] =
                        {{VarBinding::LiteralGlobal, tc.fid, -1, "LIT", stmt.cellName}, -1};
                    break;
                }
                const auto [ref, lrec] = topLookup(tc, stmt.blockId, scope, name, stmt.exported, stmt.location);
                stmt.binding = ref.kind;
                stmt.cellScope = ref.scope;
                stmt.cellFile = ref.fileId;
                stmt.cellBlock = ref.block;
                stmt.cellName = ref.cellName;
                stmt.importRec = lrec;
                break;
            }
            case VarForm::ExternDecl:
            case VarForm::ExternAssign:
                throw Error(stmt.location, "extern 只能在函数体内声明");
            case VarForm::ImportBind:
                break;  // 已在上方预处理
        }
        }

    }  // namespace variables
}  // namespace rp::modules
