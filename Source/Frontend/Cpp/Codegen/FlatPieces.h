#pragma once

#include <string>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        // F: 下标写虚拟重复字符串的 FlatPieces 发射器（独立类，与 IndexAccessEmitter/StrCompareEmitter 同构）。
        //
        // 定版语义（优化文档 F 节）：
        // - 未被下标写触碰时，重复视图变量仍是格中基底字节的假变长视图（s/t 都不建、只有字面量）；
        // - 首次下标写 s[idx]=val 按总长分流：
        //   * 总长 <=64（方案 A 推荐）：当前函数栈帧私有缓冲展开物化，改缓冲字节；
        //     此后 s 是普通 ContiguousSlice，后续多次写直写缓冲，比较/传参/读取全走切片；
        //   * 总长 >64：单点补丁三片视图 [HeadRepeat, Patch, TailRepeat]（ModifiedRepeatView 的
        //     FlatPieces 形态，零分配），打印流式三段；第二次写触发全量物化（堆展开）；
        // - 进入循环（体内写/读三片变量）、if 分支写入、switch 体写入：统一在控制流入口预物化；
        // - t=s 按值拷贝：写前拷贝的是未物化视图（t 不变、不连带），写后拷贝走切片/物化路径；
        // - 写按全局下标落逻辑位置（不按取模落基底），别名不连带。越界常数下标仍由 ExprCheck
        //   编译期报错；运行期下标越界按总则为未定行为，本类不生成任何运行期越界检查。
        //
        // 实现纪律：新类单独文件；现有文件只留分派点。跟踪状态住 Emitter::flatPiecesState，
        // 函数入口（beginFunc）与内联调用边界由分派点清空/快照恢复，条目 SSA 不跨函数体发射沿用。
        class FlatPiecesEmitter {
          public:
            explicit FlatPiecesEmitter(Emitter& em) : em_(em) {}

            // 下标写主分派（CodegenStoreWrite storeNativeIndexWrite 的 string 分支入口调用）：
            // 已跟踪变量直写切片缓冲（Pieces 则先物化）；未跟踪重复视图按总长走方案 A 栈物化/
            // 三片补丁/堆物化。成功处理（已发射补丁写或已登记前端三片）返回 true。
            bool tryPatchWrite(const Expr& indexExpr, const Emitter::TVal& val, int valExpr, const std::string& iraw);
            // print 语句拦截（PrintStmt 分发首位调用）：Name 变量带跟踪条目时按切片/三片流式直打；
            // 根为单 ↑ 且基底是带条目 Name、次数为编译期常量时整值重复直打。成功返回 true。
            bool tryPrintPieces(const Stmt& s);
            // 普通名字读点拦截（emitValueTName 调用，前折叠之后）：切片条目返回切片 TVal；
            // 三片条目先全量物化再返回堆切片 TVal。无条目返回 false 走原读路径。
            bool valueOfName(int exprIdx, const Expr& e, Emitter::TVal& out);
            // 该名字表达式是否带跟踪条目（StrCompare 虚拟比较守卫调用）。
            bool hasEntry(int nameExprIdx);
            // 别名/Ref 拷贝声明快照（emitVarStmtByIndex 别名分支与 storeVarInit 头部分派调用）：
            // 拷贝语义按值——源带条目时把当前逻辑值复制为目标自有条目（缓冲深拷贝/三片深拷贝），
            // 此后互不系联；写前拷贝无条目直接返回 false（目标保持未物化视图原路径）。
            bool snapshotAliasEntry(const VarStmt& st);
            // 编译期已知全文本（StrCompare resolveKnownText 的 Name 分支调用，条目文本合法时返回）。
            bool knownTextOfName(int nameExprIdx, std::string& out);
            // 控制流入口准备：循环（体内写/读）、if 分支（体内写）、switch（case 体写）。
            void prepareLoop(const Stmt& s);
            void prepareBranch(const Stmt& s);
            void prepareSwitch(const Stmt& s);
            // 控制流汇合：循环（pop=弹快照栈合并 / peek=仅按栈顶合并）、if 三态合并、switch 合并。
            void mergeLoopTop(bool pop, bool keepAll = false);
            void mergeBranch(const FlatPiecesState& pre, const FlatPiecesState& thenSt, const FlatPiecesState* elseSt);
            void mergeSwitch(const FlatPiecesState& pre);

          private:
            Emitter& em_;
            struct Describe {
                bool ok = false;
                long long baseLen = -1;     // 基底长（注解 repBase 优先，其次基底文本/长度）
                long long copies = -1;      // 总份数（↑n 为 n+1）
                long long totalConst = -1;  // 总长编译期值（-1=运行期未知）
                bool baseTextKnown = false;
                std::string baseText;
                int baseExprIdx = -1;       // 初始化 ↑ 的基底表达式下标（查询文本用）
            };
            struct ScanFlags {
                bool hard = false;         // 取址/删除等硬逃逸：拒绝跟踪
                bool whole = false;        // 整体写回（赋值/箭头写回/追加/解构）：拒绝跟踪
                bool afterRhs = false;     // 补丁后整体赋值 RHS 拷贝/嵌套语句内拷贝：拒绝跟踪
                bool arrowValue = false;   // 值位置整串 ↑ 使用（打印根除外）：拒绝跟踪
                bool heapReq = false;      // 元组存放等需堆切片：短串改走堆物化
                bool loopWrite = false;
                bool branchWrite = false;
                bool switchWrite = false;
            };
            std::string cellKeyOf(const Expr& e);
            FlatEntry* entryOf(const std::string& key);
            Describe describeRepeatVar(const Expr& baseNameE);
            ScanFlags scanVar(const std::string& name, long long patchLine);
            std::string expandedText(const Describe& d, bool& ok);
            bool piecesText(const std::vector<FlatPiece>& pieces, long long total, std::string& out);
            std::string byteOpOf(const Emitter::TVal& val, int valExpr, bool& isConstByte, unsigned char& constByte);
            void storeByteToBuf(const std::string& buf, const std::string& iraw, const std::string& byteOp);
            void fillUnrolled(const std::string& dst, const std::string& basePtr, long long baseLen, long long total);
            void fillDoubling(const std::string& dst, const std::string& filledInitOp, const std::string& totalOp);
            void fillSliceDst(const std::string& dst, const std::string& basePtr, long long baseLen,
                              const std::string& totalOp, long long totalConst);
            bool viewBasePtr(int baseExprIdx, const std::string& cellPtr, std::string& p, std::string& lenOp);
            bool createSlice(const std::string& key, int baseExprIdx, const Describe& d, bool useStack,
                             bool doStoreByte, const std::string& iraw, const std::string& byteOp,
                             const std::string* knownText);
            bool heapMaterializeView(const std::string& key, const Expr& baseNameE, const Describe& d,
                                     const std::string& iraw, const std::string& byteOp, bool allowKnownText);
            bool heapMaterializePieces(const std::string& key);
            void printEntryValue(const FlatEntry& en);
            void printRepeatSlice(const FlatPiece& pc);
            void collectLoopBranchNames(const Stmt& s, bool includeCond,
                                        std::unordered_map<std::string, int>& writeSample,
                                        std::unordered_map<std::string, int>& readSample, bool switchMode);
            void prepareControlFlow(const Stmt& s, int mode);  // mode: 0=loop 1=branch 2=switch
            bool entryEquals(const FlatEntry& a, const FlatEntry& b);
        };

    }  // namespace detail
}  // namespace rp::cli
