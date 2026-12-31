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
            // ---- 长度元数据纪律（第 8 篇「长度元数据不得绑定」）----
            // 普通字符串格（函数局部/参数与静态存储区全局同规）只存指针、绝无长度元数据：一切须读长度的使用点（拼接/比较/取 len/打印/存入原生格/
            // 传参/下标写入/负索引）要求该值编译期长度已知。违例不立即抛（类型集在迭代轮次间增长，
            // 中间轮判定不可靠）——记入 pendingLenErr，每轮开始清零，收敛后统一抛。
            std::optional<Error> pendingLenErr;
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
            // 存活函数集（模板实例化可达性）：顶层语句调用与导出函数为根，传递闭包；
            // 死函数（从未被实例化）的调用点不参与参数事实、其函数体内长度错误不报（泛型体未被单态化）。
            std::set<std::pair<int, int>> liveFuncs;
            bool liveFuncsBuilt = false;
            const std::set<std::pair<int, int>>& liveFunctions();
            bool locInDeadFunc(const Location& loc);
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
            TypeSet checkExprArrowSeg(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid);
            TypeSet checkExprAssign(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprTuple(ParsedFile& pf, Expr& e, TypeEnv& env, int fid);
            TypeSet checkExprCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);
            TypeSet checkBuiltinCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, const std::string& last);
            TypeSet checkUserCall(ParsedFile& pf, Expr& e, int idx, TypeEnv& env, int fid, bool valuePos);

            void checkVarStmt(ParsedFile& pf, VarStmt& vs, TypeEnv& env, int fid);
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
