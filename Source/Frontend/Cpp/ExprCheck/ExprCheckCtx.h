#pragma once
// 表达式检查上下文：可变状态（参数/返回事实向量、跨文件全局环境、堆键集、候选索引）与求值成员。
// 原为 checkExpressions 内的局部状态与捕获 lambda 群，现抽为本类；checkExpressions 只剩编排与主循环。
#include "ExprCheckInternal.h"
#include "PerfEval.h"

#include <filesystem>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

namespace rp::modules {
    namespace exprcheck {

        // ---- 类型守卫：type(a)=="T" / type(a)!="T"（第 2 篇）----
        struct Guard {
            bool present = false;
            std::string envKey;   // 被收窄变量的 env 键
            std::string typeName;
            bool eq = true;
        };

        struct WalkCtx { int fid; int funcIdx; int recheck = 0; int wdepth = 0; };  // recheck：已处于外层循环回边第二遍重查的层数；wdepth：while 嵌套层数（回边两遍深度封顶用）

        class ExprCheckCtx {
        public:
            ExprCheckCtx(const std::vector<std::filesystem::path>& filePaths,
                         std::unordered_map<std::filesystem::path, ResolvedFile>& resolvedFiles);

            // ---- 状态（形状与原局部变量一致）----
            std::vector<std::vector<std::vector<TypeSet>>> parTypes;
            std::vector<std::vector<std::vector<ParSeqFact>>> parSeqs;
            std::vector<std::vector<std::vector<ParIntFact>>> parInts;
            std::vector<std::vector<std::vector<ParElemFact>>> parElems;
            std::vector<std::vector<ParSeqFact>> retSeqs;
            std::vector<std::vector<std::vector<ParSeqFact>>> retElems;
            // 堆变量（*名，含裸 * 以及 unique/unsafe/weak 修饰形式）格键集：代码生成中恒 Dyn 格（见 computeKinds bad 标记），
            // 长度规则上豁免——运行时长度字段可读。
            std::vector<std::unordered_set<std::string>> heapKeysByFile;
            std::unordered_set<std::string> allHeapKeys;  // 跨文件 weak 目标校验用（键内已含归属文件）
            std::vector<std::unordered_map<std::string, std::vector<int>>> funcsByName;
            std::vector<std::unordered_map<int, std::vector<int>>> uniqVarsByEnc;
            TypeEnv gEnv;          // 跨文件全局格类型集（键含文件/块/作用域，天然隔离）
            bool changed = false;  // 参数类型集本轮是否增长（迭代收敛判定）
            bool inPrint = false;  // 当前是否处于 PrintStmt 检查中（函数值普通读的报错文案分流：print 语境报「函数不能被print打印」）
            // ---- 长度元数据纪律（第 8 篇「长度元数据不得绑定」）----
            // 普通字符串格（函数局部/参数与静态存储区全局同规）只存指针、绝无长度元数据：一切须读长度的使用点（拼接/比较/取 len/打印/存入原生格/
            // 传参/下标写入/负索引）要求该值编译期长度已知。违例不立即抛（类型集在迭代轮次间增长，
            // 中间轮判定不可靠）——记入 pendingLenErr，每轮开始清零，收敛后统一抛。
            std::optional<Error> pendingLenErr;
            int iterRounds = 0;  // RP_TIMING 观测：runCheckIterations 实际迭代轮数（不含冻结轮）
            // 参数表示决策（前端 PerfEval）：计划按轮缓存（迭代开始清）， busy 防再传环。
            PerfEvaluator perfEval;
            std::map<std::tuple<int, int, int>, PerfDecision> paramPlanCache;
            std::set<std::tuple<int, int, int>> paramPlanBusy;
            // 整型参数上界跨轮不动点（模板语义：参数事实按调用点实例化收集，递归字面量逐轮算出，
            // 如 q(3)→q(n-1) 的值域 {3,2,1,0}）：maxPart 为已算出调用点的上界最大值（迭代候选），
            // allKnown 为存活调用点是否全部已知；冻结后（收敛轮）仅 allKnown 者可用，未全已知回不可知。
            struct ParamIntFact { long long maxPart = -1; bool allKnown = false; };
            std::map<std::tuple<int, int, int>, ParamIntFact> paramIntCache;
            bool paramIntFrozen = false;
            // 整型事实重算顺序：调用图拓扑序（入口→叶）参数键列，链式传播一扫到底；
            // 递归环靠多扫收敛，扫数有界（发散判 ⊤，见 updateParamIntFacts）。
            std::vector<std::tuple<int, int, int>> paramIntOrder;
            bool paramIntOrderBuilt = false;
            void buildParamIntOrder();
            // 守卫区间（值集分析的截断界）：if/while 条件对参数给出的简单区间界
            // （n<5 → hi=4 等），按调用点支配关系预计算到 guardByExpr；
            // collectParamFacts 评估实参时把支配界装入 intClamp，maxKnownIntOfExpr 参数分支
            // 与 clamp 取交——递归参数上界由此在守卫处截断收敛（如 q(n+1) 在 n<5 内 ≤5），
            // 无守卫的发散链（q(n+1) 裸递归）仍逐轮增长、末轮冻结不可知（预算封顶判 ⊤）。
            // 块内对参数的写（赋值/箭头/输出实参）使该参数的界失效（后续语句不再带界）。
            struct GuardBound {
                int file = -1, func = -1, idx = -1;  // 参数键 (file, func, 参数下标)
                bool hasLo = false, hasHi = false;
                long long lo = -(1LL << 60), hi = (1LL << 60);  // 缺侧取全区间哨兵（求交安全）
            };
            std::map<std::pair<int, int>, std::vector<GuardBound>> guardByExpr;  // (file, 表达式下标) -> 支配界
            std::map<std::tuple<int, int, int>, std::pair<long long, long long>> intClamp;  // 评估中的临时界 [lo,hi]
            void collectGuardClamps();
            // 存活函数集（模板实例化可达性）：顶层语句调用与导出函数为根，传递闭包；
            // 死函数（从未被实例化）的调用点不参与参数事实、其函数体内长度错误不报（泛型体未被单态化）。
            std::set<std::pair<int, int>> liveFuncs;
            bool liveFuncsBuilt = false;
            const std::set<std::pair<int, int>>& liveFunctions();
            bool locInDeadFunc(const Location& loc);
            // locInDeadFunc 查询缓存（buildFuncRanges 一次算尽，见 ExprCheckEval.cpp）
            bool funcRangesBuilt = false;
            std::vector<std::string> fileBaseNames;  // 每文件 filename（与 filePaths_ 平行）
            std::map<int, std::vector<std::pair<int, int>>> funcLineRanges;  // fid -> 每函数 (lo,hi) 行区间
            std::unordered_map<std::string, std::string> locBaseCache;  // loc.file -> filename
            void buildFuncRanges();
            // 编译期复杂度缓存（一次构建、只读复用；collectParamFacts 旧实现逐参数全文件扫描）
            std::vector<ParsedFile*> pfPtrCache;  // pfOf 按 fid 直查（免 path 哈希）
            bool callsByTargetBuilt = false;
            std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> callsByTarget;  // (目标文件,目标函数) -> (调用方文件, 调用表达式下标)
            const std::map<std::pair<int, int>, std::vector<std::pair<int, int>>>& callsByTargetOf();
            struct FileIndex {
                std::vector<std::vector<int>> exprsByFunc;   // encFunc -> 表达式下标
                std::vector<std::vector<int>> varsByFunc;    // enclosingFunc -> 变量下标
                std::vector<std::vector<int>> funcChildren;  // parentFunc -> 直接子函数
                std::unordered_map<std::string, std::vector<int>> varIdxByKey;  // keyOfVarLhs -> 变量下标
                std::vector<int> funcLoopDepth;              // 每函数体内 While 最大嵌套重数
            };
            bool fileIndexBuilt = false;
            std::vector<FileIndex> fileIndex;  // 与 filePaths_ 平行
            const FileIndex& fileIndexOf(int fid);
            void buildFileIndex();
            bool updateParamIntFacts(bool lastRound);  // 返回整型事实本轮是否有变化（驱动收敛判定用）

            ParsedFile& pfOf(int fid);
            const FunctionDecl& funcOf(int fid, int fi);
            std::string keyOfExpr(const Expr& e, int fid);
            std::string keyOfVarValue(const VarStmt& vs, int fid);
            std::string keyOfVarLhs(const VarStmt& vs, int fid);
            // 事实汇合：首见存入，后续不一致即死（dead 后恒死）。任一变化置 changed 驱动下一轮传播。
            void joinSeqFact(ParSeqFact& f, const std::optional<KnownSeq>& cand);
            void joinIntFact(ParIntFact& f, const std::optional<long long>& cand);
            void joinElemFact(ParElemFact& f, const std::vector<std::optional<KnownSeq>>& cand);
            void typeOfSet(TypeEnv& env, const std::string& key, const std::string& val);
            void typeOfErase(TypeEnv& env, const std::string& key);
            bool mergeEnvInto(TypeEnv& dst, const TypeEnv& src, bool skipLocals = false);

            // 编译期已知内容评估（相互递归，全程宽容：不可决定返回 nullopt）
            std::optional<KnownSeq> knownSeqOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            std::optional<KnownSeq> knownSeqArrow(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            std::optional<KnownSeq> knownSeqIndex(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            std::optional<KnownSeq> knownSeqCall(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            // 经函数值存储调用的结果序列：候选集（FuncAddrAnalyzer 定案）各目标的
            // 返回事实并集——全候选单输出且返回事实已知可达时取长度区间并集（内容不合取，
            // 只给 [0, maxHi] 区间序列），任一候选不可达/多输出不一致则无结果。
            std::optional<KnownSeq> viaCallResultSeq(const CallSite& cs);
            std::vector<std::optional<KnownSeq>> elemSeqsOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            std::optional<long long> knownIntOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            std::optional<std::pair<long long, long long>> intRangeOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            void noteLenErr(const Location& loc, const std::string& msg);
            long long seqLenOfExpr(ParsedFile& pf, int idx, const TypeEnv& env, int fid);
            bool isNativeBoundName(ParsedFile& pf, int idx, int fid);
            void requireNameStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid, const char* what);
            void requirePassStrLen(ParsedFile& pf, int idx, const TypeEnv& env, int fid, int targetFile, int targetFunc, int pi);
            PerfDecision paramPlan(int targetFile, int targetFunc, int pi);
            bool paramBorrowFeasible(ParsedFile& pf, const Expr& e, int fid);
            long long maxKnownStrLenOfExpr(ParsedFile& pf, int idx, int fid, int depth, const TypeEnv* env = nullptr);
            long long maxKnownStrLenOfKey(ParsedFile& pf, const std::string& key, int fid, int depth);
            long long maxKnownIntOfExpr(ParsedFile& pf, int idx, int fid, int depth);
            bool literalAltsOfKey(ParsedFile& pf, const std::string& key, int fid, int depth, std::vector<std::string>& alts);
            bool literalAltsOfExpr(ParsedFile& pf, int idx, int fid, int depth, std::vector<std::string>& alts);
            PerfParamFacts collectParamFacts(int targetFile, int targetFunc, int pi);
            void noteParamBorrowHint(int targetFile, int targetFunc, int pi, long long maxLen);
            void applyTaggedDecisions();
            void applyDeadWrites();  // 死写消除：未被读取即被无条件覆写的语句标 dead（发射/累积跳过）
            struct DeadScan { std::set<std::string> reads; std::set<std::string> writes; bool barrier = false; };
            std::string deadNormKey(const std::map<std::string, std::string>& aliasT, const std::string& k0);
            std::string deadRootKeyOf(ParsedFile& pf2, int fid2, int idx);
            DeadScan deadScanExpr(ParsedFile& pf, int fid, int root, const std::map<std::string, std::string>& aliasT);
            std::set<std::string> deadTaintedKeys(ParsedFile& pf, int fid, const std::vector<int>& varStmtIdx, const std::map<std::string, std::string>& aliasT);
            bool applyDeadWritesRefine(ParsedFile& pf, const std::set<int>& cand, const std::vector<int>& varStmtIdx, std::vector<std::vector<int>>& unitExprsOut, std::map<int, int>& exprUnitOut);
            void applyDeadWritesRebind(ParsedFile& pf, int fid, const std::map<std::string, std::string>& aliasT, const std::vector<int>& varStmtIdx, const std::vector<std::vector<int>>& unitExprs, const std::map<int, int>& exprUnit, const std::set<std::string>& taintedKeys);
            void refineCallTargets();
            void checkRecursionForm();
            TypeSet checkPairs(BinOpX op, const TypeSet& la, const TypeSet& rb, const Expr* L, const Expr* R, const Location& loc);
            void checkLitOverflow(const Expr& e, BinOpX op, const Expr* le, const Expr* re, const TypeSet& result);
            std::vector<TypeSet> callOutputSets(ParsedFile& pf, const Expr& e);
            std::vector<TypeSet> valueElemSets(ParsedFile& pf, int vIdx);
            const std::vector<int>& uniqVarsOf(int fid, int enc);
            void checkTarget(ParsedFile& pf, int idx, TypeEnv& env, int fid, const TypeSet& valueSet, int valueExprIdx, int elemIndex);
            std::optional<KnownSeq> applyTargetFacts(ParsedFile& pf, TypeEnv& env, int fid, const std::string& key, bool trueGlobal, int valueExprIdx, int elemIndex);
            void noteStoreLen(ParsedFile& pf, Expr& e, int fid, const TypeEnv& env, const TypeSet& valueSet, int valueExprIdx, const std::string& key, const std::optional<KnownSeq>& ks, const std::optional<KnownSeq>& oldKs);
            void distributeTarget(ParsedFile& pf, int tIdx, TypeEnv& env, int fid, const TypeSet& vset, int vExprIdx);
            TypeSet checkExpr(ParsedFile& pf, int idx, TypeEnv& env, int fid, bool valuePos);
            TypeSet checkExprIndex(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprUnary(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprBinary(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprCompare(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprArrowSeg(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);
            TypeSet checkExprAssign(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprTuple(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);
            TypeSet checkBuiltinCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, const std::string& last);
            TypeSet checkUserCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);
            TypeSet checkViaFuncCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);
            size_t fileCount() const { return filePaths_.size(); }

            void checkVarStmt(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid);
            struct VarFacts {
                std::optional<KnownSeq> ks;
                std::optional<long long> iv;
                std::vector<std::optional<KnownSeq>> elems;
                bool hasElems = false;
            };
            TypeSet varStmtValueSet(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid);
            void varStmtCheckStackConcat(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid, const TypeSet& vset);
            VarFacts varStmtFacts(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid);
            void varStmtApplyEnv(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid, const std::string& key, const TypeSet& vset, const VarFacts& f);
            void varStmtCheckLiteralWidth(ParsedFile& pf, VarStmt& vs, const std::string& key, const TypeSet& vset, const VarFacts& f);
            void varStmtCheckNativeStrLen(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid, const std::string& key, const TypeSet& vset, const VarFacts& f);
            void checkStmtOne(ParsedFile& pf, int idx, TypeEnv& env, const WalkCtx& ctx);
            void checkIfStmt(ParsedFile& pf, int idx, TypeEnv& env, const WalkCtx& ctx);
            void checkWhileStmt(ParsedFile& pf, int idx, TypeEnv& env, const WalkCtx& ctx);
            void checkSwitchStmt(ParsedFile& pf, int idx, TypeEnv& env, const WalkCtx& ctx);
            void checkStmtList(ParsedFile& pf, int b, int e2, TypeEnv& env, const WalkCtx& ctx);
            Guard extractGuard(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid);
            void applyGuard(ParsedFile& pf, TypeEnv& env, int fid, const Guard& g, bool positive);
            int decidableBool(ParsedFile& pf, int condIdx);
            int decidableBoolEnv(ParsedFile& pf, int condIdx, const TypeEnv& env, int fid);
            void overwriteEnvFrom(TypeEnv& dst, const TypeEnv& src);

            struct RootEvent { int line; int col; int rank; int idx; };
            using RootEvents = std::vector<std::vector<std::vector<RootEvent>>>;
            RootEvents buildRootEvents();
            void collectHeapKeys();
            void runCheckIterations(const RootEvents& rootEvents);
            void scanUnsafeWarnings();

        private:
            const std::vector<std::filesystem::path>& filePaths_;
            std::unordered_map<std::filesystem::path, ResolvedFile>& resolvedFiles_;
        };

    }  // namespace exprcheck
}  // namespace rp::modules
