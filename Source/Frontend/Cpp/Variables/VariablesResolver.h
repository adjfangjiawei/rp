#pragma once
// 变量解析器（原 System::resolveVariables 正文）：状态与全部绑定/走查逻辑的宿主。
// 经 System 的 friend 访问其成员（sys_）；resolveVariables 仅薄封装 run()。
#include "VariablesInternal.h"

#include <functional>

namespace rp::modules {
    class System;

    namespace variables {

        // 嵌套函数名查找（函数值绑定回退，定义在 VariablesResolverBind.cpp）
        std::pair<int, int> nestedFuncMember(const ParsedFile& pf, int fid, int encFunc, const std::string& name);

        class VarResolver {
          public:
            explicit VarResolver(System& sys) : sys_(sys) {}
            void run();

          private:
            System& sys_;

        struct TrueCell { int fileId; bool exported = false; long long declSeq = 0; std::string importFrom; long long globalSeq = -1; };
        struct BlockCell { std::string scope; bool exported = false; Location exportLoc; bool hasExportLoc = false; long long createSeq = 0; long long globalSeq = -1; };
        struct VisRef { CellRef ref; int rec = -1; };  // rec>=0：导入绑定，ref 为预置值（file/block/cellName 第二遍回填）
        struct BlockBoundEntry { CellRef ref; int rec = -1; };
        // import 变量成员绑定记录：主遍登记（顺序与快照序号在此确定），第二遍出口表齐全后落到源单元。
        struct ImportBindRec {
            VarBinding kind = VarBinding::BlockGlobal;
            std::string scope;     // 源模块作用域键
            std::string member;    // 源导出成员名
            std::string bindName;  // 本地绑定名
            long long seq = 0;
            int fid = -1;
            int blockId = -1;
            Location loc;
            CellRef ref;
            bool filled = false;
        };
        std::vector<ImportBindRec> importBinds;
        std::unordered_map<std::string, std::vector<int>> impByBlock;  // blockKey(fid,block,"") -> 记录下标（快照可见性）
        long long curSeq = 0;  // 处理序 event 序号（主遍每事件递增）

        std::unordered_map<std::string, TrueCell> trueCells;    // scope\x1fname -> 真全局单元
        std::unordered_map<std::string, BlockCell> blockCells;  // fid\x1fblock\x1fname -> 块变量单元
        std::vector<std::pair<VarStmt*, int>> deferred;         // 点分路径语句第二遍处理（出口表齐全后）

            struct ImpClass { int kind = 0; std::string scope; std::string identity; };  // 0 未知 1 模块 2 变量成员
            void markExported(VarBinding kind, const std::string& scope, int fid, int block,
                              const std::string& name, const Location& loc);
            CellRef cellRefOf(VarBinding kind, const std::string& scope, int fid, int block,
                              const std::string& name);
            VisRef visibleBinding(const FuncSnap& snap, const std::string& name, bool arrowStrict);
            ImpClass classifyImport(ResolvedFile& file, const VarStmt& stmt);
            struct DeferredDotted { int exprIdx; int fid; int encFunc; std::vector<std::string> parts; };
            std::vector<DeferredDotted> deferredDotted;   // 点分路径表达式第二遍落格（出口表齐全后）
            // enclosing 函数局部捕获查找（实现在 bucketsOf 之后赋值；签名：fid,内层函数,名,定义点位置 → kind/槽/属主）
            std::function<bool(int, int, const std::string&, const Location&, VarBinding&, int&, int&)> findEnclosingLocal;
            void bindEnclosingHit(const std::string& name, Expr& e, BindCtx& ctx, VarBinding k, int slot, int owner);
            void resolveReadSingle(const std::string& name, Expr& e, BindCtx& ctx);
            void resolveWriteSingle(const std::string& name, Expr& e, BindCtx& ctx);
            void resolveArrowLeft(const std::string& name, Expr& e, BindCtx& ctx);
            void bindExpr(ParsedFile& pf, int idx, BindCtx& ctx);
            void bindTarget(ParsedFile& pf, int idx, BindCtx& ctx);
            // 函数体递归解析（须在含快照的上下文中调用；定义点快照已由块顶层处理时存入 snaps）
            std::unordered_map<long long, FuncSnap> snaps;
            // 按文件预分桶（变量语句按所在函数、嵌套函数按外层）：逐函数全量扫变量表在万级函数程序上是平方项
            struct FuncBuckets { std::vector<std::vector<int>> varsByFunc; std::vector<std::vector<int>> childrenByParent; };
            std::unordered_map<int, FuncBuckets> bucketsByFile;
            const FuncBuckets& bucketsOf(int fid);
            struct FuncBodyCtx {
                int fid = -1;
                int fi = -1;
                ParsedFile* pf = nullptr;
                const FuncSnap* snap = nullptr;
                int nextSlot = 0;
            };
            bool funcOuter(FuncBodyCtx& ctx, const std::string& name, const Location& loc, CellRef& refOut, int& recOut, bool& modOut);
            static void setOuterCells(VarBinding& bindOut, std::string& scopeOut, int& fileOut, int& blockOut,
                                      std::string& cellNameOut, int& recOut, const CellRef& ref, int rec);
            BindCtx makeFuncCtx(FuncBodyCtx& ctx, NameStateMap& st, int mode, const std::string& seg);
            void bindFuncVar(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st, int mode);
            void bindFuncImport(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st);
            bool bindFuncAddr(FuncBodyCtx& ctx, VarStmt& stmt, int stmtIdx, NameStateMap& st);
            void walkFuncList(FuncBodyCtx& ctx, int b, int e2, NameStateMap& st, int mode);
            void walkFuncOne(FuncBodyCtx& ctx, int sidx, NameStateMap& st, int mode);
            void resolveFuncBody(int fid, int fi, const FuncSnap& snap);
            void analyzeAddrBind(ParsedFile& pf);
            void analyzeLitPoolBind(ParsedFile& pf);
            bool addrDirectOverwriteFits(ParsedFile& pf, const VarStmt& vs);
            struct AddrScanCtx {
                ParsedFile* pf = nullptr;
                VarStmt* vs = nullptr;
                int vi = -1;
                std::string nm;
                int enc = -1;
                std::string knownLitText;
                bool knownLitValid = false;
                std::map<std::string, int> liveConst;
                bool started = false;
                int decision = 0;
                std::vector<std::pair<int, int>> funcBodies;
            };
            static std::string addrRootNameOf(ParsedFile& pf, int idx);
            static std::string addrEffName(const VarStmt& vs);
            int addrTargetOf(ParsedFile& pf, int exprIdx);
            static int addrLitBoolOfExpr(ParsedFile& pf, int eidx);
            static int addrLitBoolOfVar(ParsedFile& pf, const VarStmt& w);
            bool addrExprReads(AddrScanCtx& c, int idx, std::set<int>& seen);
            int addrScanExpr(AddrScanCtx& c, int idx, bool cond, std::set<int>& seen);
            bool addrExprTreeHas(ParsedFile& pf, int idx, std::set<int>& seen, int mode, const std::string& nm, const std::string& litText, const std::set<std::string>& aliasNames);
            bool addrConvMutSafeToAlias(ParsedFile& pf, const VarStmt& vs, int vi);
            static void addrCollectWrites(ParsedFile& pf, int idx, std::set<int>& seen, std::vector<std::string>& out);
            void addrInvalidateExprWrites(AddrScanCtx& c, int eidx);
            int addrConstCondOf(AddrScanCtx& c, int eidx);
            void addrNoteVarWriteConst(AddrScanCtx& c, const VarStmt& w, bool cond);
            void addrNoteExpr(AddrScanCtx& c, int eidx, bool cond, bool requireStarted);
            void addrWalkRange(AddrScanCtx& c, int begin, int end, bool cond);
            void addrScanTopEvents(AddrScanCtx& c);
            void analyzeAddrVar(AddrScanCtx& c);

            struct ExpVarInfo { CellRef ref; int locIdx = -1; };
            using Face = std::vector<FaceEntry>;
            struct FaceFrame {
                std::string scope;
                std::string member;   // 全面时为空
                bool full = false;
                Face out;
                bool tainted = false;
                std::vector<std::pair<std::string, std::string>> kids;  // 已导出直接子段（子名,子全名），仅全面构建
                size_t kidIdx = 0;
                bool recsLoaded = false;
                const std::vector<const ReexportRec*>* recs = nullptr;
                size_t recIdx = 0;
                int pendKind = 0;     // 待并入子结果的类别：0 无 1 子段摊平 2 rec 贡献
                std::string pendChild;
                Location pendLoc;
                std::unordered_set<FaceKey, FaceKeyHash> seen;  // 已并入 out 的条目键（增量维护）
                bool seenReady = true;   // seen 是否与 out 同步（空表快路径并入后失效，下次并入前重建）
                bool isRoot = false;     // evalFace 根帧：仅根帧结果入缓存（中间层全保留使总量 O(链深×面宽)）
            };
            std::unordered_map<std::string, std::pair<int, int>> exportedBlockIdx;
            std::vector<Location> faceLocs;
            std::unordered_map<std::string, int> faceLocIdx;
            std::unordered_map<std::string, ExpVarInfo> reexportedVarIdx;  // scope\x1fname -> 源单元（↑ 再导出摊入）
            std::unordered_map<std::string, std::vector<std::pair<std::string, CellRef>>> ownVarsByScope;
            std::unordered_map<std::string, std::vector<const ReexportRec*>> recsByDest;
            std::vector<const ReexportRec*> allRecs;
            std::unordered_map<const ReexportRec*, std::string> recTargetScopeOf;
            std::unordered_map<const ReexportRec*, std::string> recDestScopeOf;
            std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> childrenOf;
            std::unordered_map<std::string, int> srcNodeCache;
            std::unordered_map<std::string, Face> faceCache;
            std::unordered_map<std::string, Face> faceFilteredCache;  // 键=作用域\x1f成员名
            std::unordered_set<std::string> faceInProgress;
            long long faceCacheTotal = 0;  // 两备忘表条目总量（超限整表淘汰，纯备忘语义不变）
            std::unordered_map<std::string, Face> ownFaceCache;
            std::unordered_map<std::string, FaceEntry> ownEntryIndex;
            std::string scopeDisplay(const std::string& scope);
            int internFaceLoc(const Location& loc);
            int srcNodeOf(const std::string& scope);
            CellRef exportedCell(const std::string& scope, const std::string& name, const Location& loc);
            std::string dottedScope(ResolvedFile& file, const std::string& stmtSegment,
                                    const std::vector<std::string>& parts, const Location& loc, bool throwOnError,
                                    int enclosingFunc = -1);
            const Face& ownFaceOf(const std::string& scope);
            void ownEntriesOf(const std::string& scope, Face& out);
            void appendContrib(FaceFrame& fr, Face& contrib, const Location& recLoc);
            Face evalFace(bool full, const std::string& scope, const std::string& member, bool& taintedOut);
            Face faceFullCached(const std::string& scope, bool& tainted);
            Face faceFiltered(const std::string& scope, const std::string& member, bool& tainted);
            void applyFace(const std::string& dest, const Face& face, const Location& applyVia);
            void checkFuncVarDeps();
            using BlockBoundMap = std::unordered_map<int, std::unordered_map<std::string, BlockBoundEntry>>;
            struct TopFileCtx {
                ParsedFile& pf;
                ResolvedFile& file;
                int fid;
                BlockBoundMap& blockBound;
                std::unordered_set<std::string>& topModuleNames;
                int& topNextSlot;
            };
            std::pair<CellRef, int> topLookup(TopFileCtx& tc, int blockId, const std::string& scope, const std::string& name, bool exported, const Location& loc);
            void declareTrueGlobal(TopFileCtx& tc, VarStmt& stmt, const std::string& scope, const std::string& importFrom, bool byGlobalKeyword);
            std::function<bool(const std::string&, const Location&, CellRef&, int&, bool&)> makeTopOuter(TopFileCtx& tc, const std::string& seg, int blockId);
            BindCtx makeTopCtx(TopFileCtx& tc, NameStateMap& env, const std::string& seg, int blockId, int mode);
            void bindOneTopVar(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env, int mode, bool initCtx);
            void bindTopImport(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env, int mode);
            bool bindTopAddr(TopFileCtx& tc, VarStmt& stmt, int stmtIdx, NameStateMap& env);
            void recordTopShadows(TopFileCtx& tc, Stmt& owner, int b, int e2, const std::string& seg, int blockId, const std::string& prefix);
            void walkTopOne(TopFileCtx& tc, int sidx, NameStateMap& env, int mode, bool initCtx);
            void walkTopList(TopFileCtx& tc, int b, int e2, NameStateMap& env, int mode, bool initCtx);
            struct TopEv { int rank; int idx; int prioPhase; double prio; int line; int col; };   // 0 变量 / 1 语句根 / 2 函数
            void resolveTopFileMainPass(const std::filesystem::path& pathToFile, std::unordered_map<int, int>& topNextSlotByFile);
            void collectTopStmtRoots(ParsedFile& pf, std::unordered_set<int>& ownedTopVars, std::vector<int>& topStmtRoots);
            std::vector<TopEv> buildTopEvents(ParsedFile& pf, const std::unordered_set<int>& ownedTopVars, const std::vector<int>& topStmtRoots);
            void handleTopVarEvent(TopFileCtx& tc, ResolvedFile& file, VarStmt& stmt, BlockBoundMap& blockBound, std::unordered_set<std::string>& topModuleNames);
            void checkExportedBlockUniqueness();
            void buildExportedBlockIndex();
            void expandVarReexports();
            void fillImportBinds();
            void backfillImportRecs();
            void resolveDeferredDottedVars();
            void resolveDeferredDottedExprs();
            bool findEnclosingLocalImpl(int fid, int fromFunc, const std::string& name, const Location& defLoc, VarBinding& kindOut, int& slotOut, int& ownerOut);
        };

    }  // namespace variables
}  // namespace rp::modules
