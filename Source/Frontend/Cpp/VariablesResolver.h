#pragma once
// 变量解析器（原 System::resolveVariables 正文）：状态与全部绑定/走查逻辑的宿主。
// 经 System 的 friend 访问其成员（sys_）；resolveVariables 仅薄封装 run()。
#include "VariablesInternal.h"

#include <functional>

namespace rp::modules {
    class System;

    namespace variables {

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
            void resolveFuncBody(int fid, int fi, const FuncSnap& snap);
            void analyzeAddrBind(ParsedFile& pf);
        };

    }  // namespace variables
}  // namespace rp::modules
