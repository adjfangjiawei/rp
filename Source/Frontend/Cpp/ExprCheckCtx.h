#pragma once
// 表达式检查上下文：可变状态（参数/返回事实向量、跨文件全局环境、堆键集、候选索引）与求值成员。
// 原为 checkExpressions 内的局部状态与捕获 lambda 群，现抽为本类；checkExpressions 只剩编排与主循环。
#include "ExprCheckInternal.h"

#include <filesystem>
#include <unordered_map>

namespace rp::modules {
    namespace exprcheck {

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

        private:
            const std::vector<std::filesystem::path>& filePaths_;
            std::unordered_map<std::filesystem::path, ResolvedFile>& resolvedFiles_;
        };

    }  // namespace exprcheck
}  // namespace rp::modules
