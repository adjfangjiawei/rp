#pragma once

// 发射器 Emitter 的类声明与文件级辅助（原与发射器定义同处 Codegen.cpp）。
// 上帝结构体已按面拆分：值类型在 CodegenTypes.h，状态字段分置 EmitterCore（核心/装配）、
// EmitterOut（输出游标）、EmitterKinds（kinds/存储）、EmitterCall（内联/TCO）四基底；
// Emitter 继承四面并保留跨面方法。方法定义按职责分置 CodegenKinds/Store/Value/Emit/Call/Stmt.cpp；
// 模块装配 moduleIr 在 Codegen.cpp。

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <map>
#include <set>
#include <stdexcept>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"
#include "CodegenUtil.h"
#include "FlatPiecesState.h"
#include "LiteralSourceState.h"
#include "CodegenTypes.h"
#include "EmitterCore.h"
#include "EmitterOut.h"
#include "EmitterKinds.h"
#include "EmitterCall.h"

namespace rp::cli {
    namespace detail {

        // ---------- 表达式层发射器（第 2/4/6 篇） ----------
        // 值按静态可能性集以原生/最小判别形态传递；函数签名：↓ 参数按签名定形、↑ 参数 ptr（调用方变量格地址，写回直达）。
        using namespace rp::modules;

        using rp::modules::TInfo;
        using rp::modules::TKind;
        using rp::modules::normalizeTypeName;
        using rp::modules::parseTypeName;

        class ScanState;
        class KnownState;

        struct Emitter : EmitterCore, EmitterOut, EmitterKinds, EmitterCall {
            // 值类型别名（实体在 CodegenTypes.h；保持 Emitter::TVal 等原拼写）
            using ConstCellVal = ::rp::cli::detail::ConstCellVal;
            using ConstCellScan = ::rp::cli::detail::ConstCellScan;
            using TupleShape = ::rp::cli::detail::TupleShape;
            using CellInfo = ::rp::cli::detail::CellInfo;
            using Acc = ::rp::cli::detail::Acc;
            using Edge = ::rp::cli::detail::Edge;
            using FnSig = ::rp::cli::detail::FnSig;
            using CaptureInfo = ::rp::cli::detail::CaptureInfo;
            using RepPlan = ::rp::cli::detail::RepPlan;
            using TVal = ::rp::cli::detail::TVal;
            using RegTagOption = ::rp::cli::detail::RegTagOption;
            using InlineFrame = ::rp::cli::detail::InlineFrame;
            using AuxIndex = ::rp::cli::detail::AuxIndex;
            using CellFacts = ::rp::cli::detail::CellFacts;
            using FusionItem = ::rp::cli::detail::FusionItem;
            using FusionMirror = ::rp::cli::detail::FusionMirror;
            using FusionAct = ::rp::cli::detail::FusionAct;
            using FusionMirrorMap = ::rp::cli::detail::FusionMirrorMap;
            // 符号化游标（直线段区间追踪）：动态长度送货后静态精确跟踪失效，改持 SSA 游标 + 绝对区间 [lo,hi]；
            // 区间证明容纳时后续送货免 load/容量判定/写回（脏标记延迟落全局），任何逃逸（调用/刷出/块/分支）先写回。
            // 性能纪律（全局）：准入只许因真实失效来源拒绝（条件写/索引写/别名绑/跨文件/函数内读写）；
            // 确定上下文的箭头写与赋值同等准入，禁止再无条件污染——↑/↓ 计数形态是直传域的第一公民，不是例外。


            // 内层函数捕获（04 篇 4.3）：静态判定的最小捕获集，签名尾部以 ptr 参数传入
            std::string ptrOfLocalish(int owner, int slot);  // 属主层走 slotAt、捕获层走 %c<owner>_<slot>
            std::string captureArgOf(const CaptureInfo& ci, int which);  // which 恒 0=格
            // 表达式值：静态单类型时为原生 LLVM 值（无 tag）。
            // aux：string 所有权（0=字面量/共享 1=堆引用计数 2=变量自有存储 3=参数借入）/ bytes own
            // （0=借入 1=堆自有）；未知 -1。%rp.Str 只存指针（第 8 篇）：长度不入格， 非 * 开头变量永远不能持有堆存储。
            // 由 lenVal 携带（常量文本 = 编译期已知长度，SSA = 动态值字段5），ExprCheck 注解兜底。
            // 流式重复发射策略（假变长打印 sink）：Direct=逐份直打；Chunked=指数倍增分块（块内倍增建块+整块发射+余数一次）
            RepPlan analyzeRepeat(long long baseLen, long long staticFactor) const;  // staticFactor<0=运行期未知

            void line(const std::string& s);
            void block(const std::string& name);
            void br(const std::string& target);
            void brIf(const std::string& cond, const std::string& t, const std::string& f);
            void emitOutAppendI8(const std::string& v8);
            void emitOutAppendByte(const std::string& v8);  // 单运行期字节（长度 1 已知）：光标编译期已知直落位，否则一次满界判定  // 字节（i8 名/字面量文本）寄存器直拷 .bss 输出缓冲槽，光标满 65536 即调 @rp.rt.outflush 写出
            void emitOutFlush();  // 调 @rp.rt.outflush 写出缓冲尾批并清零光标（空缓冲时函数内自判）
            void emitOutBytes(const std::string& ptrVal, const std::string& lenVal);  // 冷热分离：调用点仅内联快路径 memcpy，溢出/超长转冷慢路径运行时函数（零 alloca）
            bool emitOutKnownText(const std::string& text);  // 编译期已知文本入合并器缓冲（连续输出整段一次落位，65536 边界编译期切段），光标未知返回 false
            void flushOutPending(bool directFinal = false);  // 合并器落位：整段立即数存储+末尾一次写回游标；directFinal（rpInit 收尾确定点）改走池直写跳过缓冲
            void emitOutPendingStores(long long take);  // 合并器落位发射：前 take 字节立即数存储（显式对齐按已知偏移算）
            void emitOutImmStores(const std::string& bytes, const std::string& baseExpr, const std::string& bufPtr = "@.rp.outbuf", const std::string& bufTy = "[65536 x i8]", long long slackAfter = 0);  // 已知字节立即数整字写入 bufPtr[baseExpr..]（slackAfter：块尾已证明可覆写余量，准许 9..15B 块 i128 过冲写）
            void emitDirectWrite(const std::string& bufPtr, const std::string& bufTy, const std::string& lenExpr);  // 缓冲整段一次直写（内联 syscall 门控同 flushOutPending 直写口径）
            void emitOutTextChunk(const std::string& text);  // 已知文本整段送货：光标已知直发，不知走 emitOutBytes 单次判定（禁逐字节）
            void outSymSync();  // 符号游标脏则直写一条 store 回 @.rp.outcur 并清脏（不走 line()：调用方须处于目标块文本位置）
            bool outSymAcquire(std::string& curExpr, long long& lo, long long& hi);  // 取当前符号游标（静态模式刷新为精确常量）；无效返回 false
            void outSymCommit(const std::string& newCur, long long addLo, long long addHi);  // 动态送货登记：区间按 [addLo,addHi] 推进、置脏、静态精确跟踪转动态
            void finishScr();
            void dceDeadStrInserts();  // 死字面量字符串聚合行消除（模块装配前按函数段计数删孤行）

            // ---- 原生值辅助（静态单类型：只有值本身）----
            static std::string llvmTyForType(const std::string& name, const TupleShape& shape);
            static TupleShape shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok);
            std::string tyForInfo(const CellInfo& info);
            // 已删除的通用值发射点：到达即编译器内部错误，立即崩溃（极严重：原路径把值塞进已删通用盒）
            template<typename T = void> [[noreturn]] static T dynGone(const char* what) {
                std::fprintf(stderr, "internal error: deleted generic-value path reached: %s\n", what);
                std::abort();
            }
            // 尾槽探针：任何给用户字符串预留尾随 \0 槽的落点到达即崩溃并报站点名；逐个放行某落点时删对应 termGone 调用
            [[noreturn]] static void termGone(const char* what) {
                std::fprintf(stderr, "internal error: string terminator slot requested: %s\n", what);
                std::abort();
            }
            // 堆分配探针：任何发射堆分配(malloc)的落点到达即崩溃并报站点名；修复/放行某落点时删对应 heapGone 调用 非 * 开头变量永远不能持有堆存储。
            [[noreturn]] static void heapGone(const char* what) {
                std::fprintf(stderr, "internal error: heap allocation emission requested: %s\n", what);
                std::abort();
            }
            // 栈上字符串长度严格 O(0)、必须编译期可判定：不可决定即正式编译错误（main 打印并返回 1，非崩溃桩）
            [[noreturn]] static std::string lenUndecidable() {
                throw std::runtime_error("字符串长度编译期不可决定");
            }
            // 已删通用值路径的唯一保留声明：原生直转、动态即崩溃（重写 typed 路径时删除）
            TVal fromDynToInfo(const TVal& t, const CellInfo& info);
            TVal makeNativeT(const CellInfo& info, const std::string& v, int aux = -1);
            TVal makeNoneT();
            TVal makeBoolT(const std::string& v);
            std::string extractField(const std::string& ty, const std::string& v, int idx);
            std::string castIntTo(const std::string& v, const std::string& fromTy, const std::string& toTy);
            std::string castFloatTo(const std::string& v, const std::string& fromTy, const std::string& toTy);
            TVal makeStrFromParts(const std::string& p, const std::string& lenVal, int aux);
            // lenVal 文本是否为非负整数常量（编译期长度）
            // 格长度事实：运行期长度文本为常量优先，其次表达式编译期注解，最后失效
            void setCellLen(const std::string& ptr, const std::string& lenText, int valExpr);
            void setCellStrLen(const std::string& ptr, const std::string& lenText, int valExpr);
            // 分支汇合：两侧一致才保留（与编译期长度的汇合纪律一致）
            // TCO（尾位置自递归转回边循环）：tcoLabel 非空当且仅当当前函数已在 beginFunc 备回边头（纯标量原生 ABI）；
            // stmtTailCtx/tailCallRootExpr 由 emitStmtRange 逐句设置并在嵌套区间存恢复，调用点门见 emitCallT（CodegenCallEmit.cpp）
            TVal makeBytesFromParts(const std::string& p, const std::string& off, const std::string& len, const std::string& ownText, int aux);
            TVal tupleElemTVal(const TVal& t, const TupleShape& sh, size_t i);
            TVal buildTupleT(const std::vector<TVal>& elems, const TupleShape& sh);
            void nativeStrIncrefPtr(const std::string& p);
            void nativeStrDecrefPtrVal(const std::string& p);
            void nativeStrIncrefPtrChecked(const std::string& p);
            void nativeStrDecrefPtrValChecked(const std::string& p);
            // 覆写原生字符串格：仅当格事实为堆所有权（1）才递减旧值；未知事实漏放不误放 非 * 开头变量永远不能持有堆存储。
            void nativeStrDecrefOld(const std::string& ptr);
            void freeOldBytes(const std::string& ptr);
            TVal copyBytesNative(const TVal& t);
            TVal heapCopyStringNative(const TVal& t);
            TVal escapeCopyNative(TVal t);
            TVal convertNativeToInfo(const TVal& t, const CellInfo& info);
            std::optional<TVal> nativeView(const TVal& t, int exprIdx);
            std::string typedInt64Val(const TVal& t, int exprIdx);
            bool strFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& len, std::string& knd);
            bool bytesFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& off, std::string& len);
            // 字符串长度严格 O(0)：内联格/并集格读点只取编译期长度事实（cellLen/cellStrLen），
            // 无事实即 lenUndecidable 正式编译错误。运行期扫描定长路径（对 \0 扫描求长）已彻底删除，
            // 含内嵌 \0 的串长度只认编译期事实。
            TVal loadTyped(const std::string& ptr, const CellInfo& info);
            CellInfo infoForPtr(const std::string& ptr);
            TVal copyForStoreNative(const TVal& t, const CellInfo& info);
            // 内容已知格直写：发常量存储 + 登记格事实，返回 %rp.Str 形态值（指针指向本格内容）
            TVal storeInlineText(const std::string& ptr, const CellInfo& info, const std::string& text);
            TVal storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr = -1, bool borrow = false);
            TVal storeUnionCompact(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow);
            TVal storeStrTyped(const std::string& ptr, TVal sv, const TVal& val, const CellInfo& target, int valExpr);
            TVal storeTagged(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr);
            TVal storeBytesInline(const std::string& ptr, const TVal& sv, const TVal& val, const CellInfo& target, int valExpr);
            // ---- 静态种类计算（02 篇：每程序点只有编译期可能类型集）----
            // 汇总全程序对每格/每槽的全部赋值来源（变量语句、赋值表达式、调用实参、
            // 缺省值、输出参数回填、名字引用边、影子拷贝、删除置 none 等）与全部读取点
            // 的静态类型集：赋值并集为单一原生类型、读取恒含于其内、且无未知来源时，
            // 该格/槽/参数按原生类型存储；否则动态格。并集只活在静态分析里。
            void computeKinds();
            void kindsConstTable();
            void kindsConstCells();
            void kindsConstBadScan(ConstCellScan& st);  // 阶段一：全局键收集与 bad 污染标记
            void kindsConstAdmitFinal(const ConstCellScan& st);  // 终值准入：顺序终值入常量格
            void kindsConstAdmitRepeat(const ConstCellScan& st);  // 重复打印常量字符串准入（P11）
            void kindsConstAdmitForward(const ConstCellScan& st);  // SSA 直传准入
            void kindsConstRegTag();  // 寄存器 tag 变量准入
            void kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                     std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                     std::vector<Edge>& edges);
            void kindsKnownContentFile(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, int fid);
            void kindsKnownVars(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownExprs(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownStmts(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownDefaults(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);

            void kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn);
            void kindsStampCells(ScanState& st, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn);
            std::set<std::string> kindsCollectWrittenSlots();
            void kindsBuildSignatures(std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn, const std::set<std::string>& writtenSlotKeys);
            void kindsCompatRounds();
            void kindsCaptureSets();
            void kindsScanRunAll(ScanState& st);
            CellInfo kindsAdjustInfo(ScanState& st, const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot);
            bool kindsIsParamSlotKey(const std::string& key);
            std::string kindsInfoKeyOf(bool isCell, const std::string& key);
            CellInfo promote(const Acc& a);
            CellInfo sigInfoOf(const long long key, bool output, int pi);
            bool sigIsNativeAbi(const long long key, const FunctionDecl& fn);
            // ---- 字面量常量文本 ----
            static const char* noneVal() { return "zeroinitializer"; }
            // 字符串/字节字面量全局（登记一次）；file 为归属文件号，tagLetter 'e' 表达式 / 'v' 变量
            std::string litSymFor(int file, char tagLetter, int idx, const std::string& text, bool isBytes);
            // address(getaddress(字面量)) 的私有副本全局（逃逸分析判不可合并时用：不与池共享）
            std::string litSymPrivateFor(int file, int idx, const std::string& text, bool isBytes);
            // LiteralGlobal 格名编码解析 -> 字面量全局符号（共享走池去重、私有走副本）
            std::string litSymForEncoded(int file, const std::string& encName);
            // ---- 单元登记 ----
            void ensureCell(const std::string& sym, bool owned, bool guard = false);
            std::string cellSymOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                                  const std::string& name, int encFunc);
            std::string cellOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                               const std::string& name, int encFunc);
            // 本函数全部调用点的实参类型 -> 份键枚举（跨文件扫描，缓存）
            const std::vector<std::vector<std::string>>& keysFor(int fid, int fi) {
                const long long cacheKey = ((long long)fid << 32) | (unsigned int)fi;
                const auto cit = privKeyCache.find(cacheKey);
                if (cit != privKeyCache.end()) return cit->second;
                std::vector<std::vector<std::string>> keys;
                const FunctionDecl& fn = functionAt(*sys, fid, fi);
                std::vector<int> inputs;
                for (int i = 0; i < (int)fn.params.size(); ++i)
                    if (!fn.params[(size_t)i].output) inputs.push_back(i);
                const int np = (int)inputs.size();
                std::vector<std::vector<std::string>> members((size_t)np);
                for (int t = 0; t < (int)filePathsSize(); ++t) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)t]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFile != fid || cs.targetFunc != fi) continue;
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                            int pos = -1;
                            for (int q = 0; q < np; ++q) if (inputs[(size_t)q] == pi) pos = q;
                            if (pos < 0 || e.args[j] < 0 || e.args[j] >= (int)pf2.exprs.size()) continue;
                            for (const std::string& tn : pf2.exprs[(size_t)e.args[j]].typeSet)
                                if (std::find(members[(size_t)pos].begin(), members[(size_t)pos].end(), tn) == members[(size_t)pos].end())
                                    members[(size_t)pos].push_back(tn);
                        }
                    }
                }
                long long total = 1;
                for (int q = 0; q < np; ++q) total *= members[(size_t)q].empty() ? 1 : (long long)members[(size_t)q].size();
                std::vector<std::string> dflt((size_t)np, "");
                if (total <= 24 && np > 0) {
                    std::vector<std::string> cur((size_t)np, "");
                    const std::function<void(int)> gen = [&](int q) {
                        if (q == np) { keys.push_back(cur); return; }
                        if (members[(size_t)q].empty()) { cur[(size_t)q] = ""; gen(q + 1); return; }
                        for (const std::string& tn : members[(size_t)q]) { cur[(size_t)q] = tn; gen(q + 1); }
                    };
                    gen(0);
                }
                bool hasDflt = false;
                for (const auto& k : keys) if (k == dflt) hasDflt = true;
                if (!hasDflt) keys.push_back(dflt);   // 缺省份恒在（无参/旧形态调用落此）
                return privKeyCache.emplace(cacheKey, std::move(keys)).first->second;
            }
            int filePathsSize() const;
            // 函数入口选份：按输入参数实际 typename 与份键逐项比对，算出份下标并备好各专有格槽指针
            void setupPrivSlots(int encFunc, const FunctionDecl* fn);
            bool sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn);
            void ensureFnDeclare(const std::string& sym, const FunctionDecl& fn);
            // ---- 基本构造 ----
            // 原生格直读（静态单类型：只有值本身）
            TVal loadNameTyped(const std::string& ptr);
            bool litEligible(const std::string& ptr);  // 字面量来源资格格查询（LiteralSource.cpp，文件级扫描缓存 litEligByPf）
            void litComputeEligible();                 // 资格格预扫描（beginFunc 时按 pf 懒计算）
            TVal constCellTVal(const ConstCellVal& rec);  // 常量格记录 -> TVal（读点代入）
            // 表达式静态类型可能含 string（含未知/空类型集）时才发引用计数增减；
            // 自有字符串以字段 2==1 标记、字符指针前 8 字节存引用计数，字面量/静态/共享值恒跳过。
            bool mayStr(int idx) const;
            void emitStrIncref(const std::string& v);
            void emitStrDecrefVal(const std::string& v);
            void emitStrDecrefSlot(const std::string& ptr);
            // 字段 2==2 的值离开普通变量格（进堆上结构）前转成堆副本；其余值经 deepcopy 非 * 开头变量永远不能持有堆存储。
            // 原样返回（字段 2==1 时 deepcopy 已增引用），结果登记为新产值，调用方不再增减。
            std::string emitStrEscapeCopy(const std::string& v);
            void storeTo(const std::string& ptr, const std::string& val, bool needCopy = true, int valExpr = -1, bool noStrRef = false);
            // 输入参数落格：只有 bytes/tuple 需要自有副本（值语义），其余标签直存。
            // rt.deepcopy 是递归运行时函数，后端不内联，逐调用无条件调用会留在循环里；
            // 这里按实际标签只在 6/7 时调用，调用点不再预拷贝（副本只做一份）。
            void storeInputParam(const std::string& ptr, const std::string& val);
            std::string truthy(const std::string& v);
            std::string boolFromCond(const std::string& c);
            // 静态类型不可能含 bytes/tuple 时 deepcopy 恒直通（见 @rp.rt.deepcopy），落格免调用。
            bool typeNeedsCopy(int idx) const;
            // 条件真值：比较表达式（标签恒 1/2）与单成员 int-64（lo|hi!=0）可内联判定，免 rt.tobool 调用，
            // 与 tobool 定义逐项一致；其余走通用 truthy。
            std::string truthyExpr(int idx, const std::string& v);
            // 表达式的 bool 标签（1/2）：And/Or 右操作数免 tobool 调用（口径同 truthyExpr）。
            std::string boolTagOf(int idx, const std::string& v);
            void shiftWriteback(const Expr& e, const std::string& v);
            std::string binopCall(int code, const std::string& a, const std::string& b, int mode = 0);
            // 静态单成员 int-64 表达式的内联快路径：il/ih 合并为 i128 运算、结果回.pack；
            // 超 i128 整除/模与变量除数除零走回退块；加减乘超 i128 为模 2^128 回绕（与 rt.binop 一致）。
            bool isInt64TypeSet(int idx) const;
            bool isFloat64TypeSet(int idx) const;
            bool isStringTypeSet(int idx) const;
            bool isBytesTypeSet(int idx) const;
            bool isBoolTypeSet(int idx) const;
            // rt.cmp 的 ord 口径（-1/0/1）落比较码：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
            std::string cmpFromOrd(int code, const std::string& ord);
            // 字符串单成员相加内联：malloc(总长)+两次 memcpy 打包（tag=5），
            // 免经 rt.binop 分发的调用；空串守卫逐字对齐 rt.concat（长度 0 不 memcpy）。
            std::string fastStringConcat(const std::string& av, const std::string& bv);
            // 字面量字符串折叠：左操作数/操作数全为字符串字面量（或整数计数字面量）时，
            // 结果在编译期建成只读常量，与语言拼接/重复语义逐字节一致。
            // 长度上限防编译期爆炸；超限回退运行时路径（不改变语义）。
            static constexpr size_t kFoldStrMax = 1u << 20;
            bool literalStringOf(int idx, std::string& out) const;
            bool literalInt64Of(int idx, long long& out) const;
            std::string foldedStringConst(const std::string& text);
            // 编译期常量整数求值（当前文件）：字面量，或 constIntByKey 中唯一字面量赋值且无写回的格/槽名。
            bool constIntOfExpr(int idx, long long& out);
            // 编译期已知内容求值（当前文件）：字面量、拼接、单 ↑ 重复/追加、自重复。
            // 语义与语言篇 ↑ 定版逐字一致（↑ 接整数再追加 cnt 份、接字符串拼接、
            // 无右操作数自重复一份、空串自重复成一个空格）。
            bool constStringOfExpr(int idx, std::string& out);
            // float-64 单成员内联：字段 3 (double) 直接 fadd/fsub/fmul/fdiv 打包（tag=4）;
            // IEEE 语义与 rt.binop 浮点分支一致（除零得 inf/nan、溢出得 inf、-0.0 保留）。
            // 静态单成员 int-64 直算（02 篇：溢出静默、类型不升；实现原则三/九：运行期零检查、
            // 静态已知就按静态走）：只取低字段发原生 i64 运算，结果符号扩展回填（packInt64）。
            // 字面量除零已在前端报错；变量除零与 INT64_MIN 除 -1 为静默未定义行为，不加安全除数。
            // code 与 binopCall 同口径（0 加 1 减 2 乘 3 整除 5 模）。
            // 移位按左操作数静态类型的进制乘/除（第 2 篇）；多成员同进制取之，混进制按十进制。
            int shiftBase(int exprIdx) const;
            // 名字/点路径的存储地址（已绑定时）；未绑定返回空
            std::string addrOfName(const Expr& e);
            std::string loadName(const Expr& e);
            // 锚定下标：直接取整数值（合法范围 [-左补齐数, 长度)，由检查期与运行时判）
            std::string idxRaw(const std::string& idxVal);
            // 表达式子树是否读到 ptr 所在变量（直写时源先于目标扩容/递减求值，读到目标则放弃直写走通用路径）
            bool exprReadsPtr(int idx, const std::string& ptr);
            // 拼接直写目标内联格的运行期量长路径（measureStrLen/writeStrInto/tryDestStringInline）已整链删除：
            // 长度一律编译期事实（O(0)），拼接初值走下方 typed 直存。
            void storeToExpr(int idx, const std::string& val, int valExpr = -1);
            // ---- 原生求值层：静态单类型表达式走原生 SSA（只有值本身）----
            std::string singleTypeOf(int ix) const;
            TVal makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv,
                              const std::string& text, const std::string& sym, const std::string& typeName);
            std::string intConstAreaValue(const std::string& intText);  // 超有符号 i128 的整数按有符号位宽分 i64 块存入整数常量区, 返回载入合成的 i128 位模式 SSA
            std::string truthyT(const TVal& t, int exprIdx);
            std::string int64OfT(const TVal& t, int exprIdx);
            std::string snapSlotFor(const std::string& key);
            std::string snapPtrOf(int exprIdx);
            void storeSnapVal(const std::string& key, const std::string& val);
            std::string loadSnapVal(const std::string& key);
            std::string i128OfT(const TVal& t);
            std::string f64OfT(const TVal& t);
            // 原生字符串运算消费新产临时值后释放其缓冲：原生临时（kind 恒 1）直减，
            // 已删旧路径临时（freshStr 登记）按运行时 kind==1 条件递减——
            // 拷贝完成后所有权不滞留，否则循环内每轮泄漏一份（030 篇值语义即时释放）。
            void decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/);
            TVal concatStrT(const TVal& a, const TVal& b, int ea, int eb);
            TVal concatBytesT(const TVal& a, const TVal& b, int ea, int eb);
            bool constIntOf(int ix, long long& out);
            void writebackT(const Expr& e, const TVal& v);
            void clearLoopCarriedFacts(int begin, int end);
            // 循环写集扫描（clearLoopCarriedFacts 与 emitWhile 直传失效共用）：返回被写格 ptr 集，blanket=不可判形态（调用/解构/未知目标）
            std::unordered_set<std::string> loopWrittenPtrs(int begin, int end, int& mode);  // mode: 0 精确写集 / 1 含调用（调用只可写全局格与实参格）/ 2 硬整批（目标不可分辨）
            TVal emitBinaryT(int idx, const Expr& e);
            TVal emitCompareT(int idx, const Expr& e);
            // 布尔表达式化简器（&&/||、!、布尔比较共用，实现在 CodegenEmit.cpp）：
            // 字面量恒等/湮灭、纯表达式重复/互补消除、与字面量布尔比较、双重否定。
            // 按短路求值义务保留或跳过操作数发射，不改变求值次数与快照事实。
            bool boolLiteralOf(int idx, bool& out, int depth) const;
            bool boolExprPure(int idx, int depth) const;
            bool boolExprStructEq(int x, int y, int depth) const;
            TVal asBoolT(const TVal& t, int exprIdx);
            TVal negateBoolT(const TVal& t, int exprIdx);
            bool trySimplifyBoolBinary(int idx, const Expr& e, TVal& out);
            bool trySimplifyBoolCompare(int idx, const Expr& e, TVal& out);
            bool storeNativeIndexWrite(const Expr& e, const TVal& val, int valExpr);
            TVal emitValueT(int idx);
            TVal emitValueTCore(int idx);
            TVal emitValueTLiteral(int idx, const Expr& e);
            TVal emitValueTName(int idx, const Expr& e);
            TVal emitValueTUnary(int idx, const Expr& e);
            TVal emitValueTAssign(int idx, const Expr& e);
            TVal emitValueTArrowChain(int idx, const Expr& e);
            TVal emitValueTArrowSeg(int idx, const Expr& e);
            TVal loadPoolViewT(const Expr& ex, const std::string& ptr);
            TVal emitValueTDotIndex(int idx, const Expr& e);
            TVal emitValueTIndex(int idx, const Expr& e);
            TVal emitValueTTuple(int idx, const Expr& e);
            std::string emitValue(int idx);
            std::string emitBinary(const Expr& e);
            std::string emitCompare(const Expr& e);
            std::string addrOfArg(int idx);
            std::string emitForeignDefault(int targetFile, int exprIdx);
            // ---- 调用原生层：单类型签名走原生参数/输出传递，其余回退动态 ABI ----
            TVal emitForeignDefaultT(int targetFile, int exprIdx);
            TVal emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            bool tryEmitInlineCall(const Expr& e, int eidx);
            bool tryEmitInlineCallFor(const Expr& e, int eidx, const CallSite& cs);
            bool inlineEligible(int fi);
            bool inlineParamOf(const Expr& e, TVal& out) const;
            bool inlineArgPure(int root) const;
            bool inlineFuncConstOf(const Expr& e, std::pair<int, int>& out) const;
            bool callSitesAllInlineFoldable(int fi);
            TVal emitDirectUserCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs, const CallSite& cs);
            bool tryEmitTcoRestart(const Expr& e, int eidx);
            void emitTcoRestart(const FunctionDecl& fn, long long sigKey, const std::vector<TVal>& paramArgT);
            TVal emitConversionCallT(const Expr& e, const std::string& canon);
            TVal emitBuiltinCallT(const Expr& e, const std::string& last);
            TVal emitBuiltinTypeT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinLenT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinOrdT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinFromBaseT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinToBaseT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinRandomT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinGetAddressT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitUserCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            TVal emitViaFuncStoredCall(const Expr& e, const CallSite& cs, std::vector<std::string>* outPtrs);
            // 函数值实参求值（FuncAddrAnalyzer 定案后）：目标参数常量化时不传地址（零值）；
            // 存储形态时构造 tag+跳转地址（直指函数用其地址，来源槽存储形态读格、常量形态用其目标）。
            TVal funcArgValueT(const Expr& ae, const FuncParam& pm);
            TVal funcPtrConstT(int targetFile, int targetFunc);
            std::string resolveUserOutPtr(int aidx, const CellInfo& oi, bool nativeAbi);
            void bindUserCallArgs(const Expr& e, const FunctionDecl& fn, const CallSite* cs, long long sigKey, bool nativeAbi, std::vector<TVal>& paramArgT, std::vector<int>& argExprOfParam, std::vector<char>& hasArgT, std::vector<std::string>& paramPtr, std::vector<char>& argUsed);
            std::string buildUserCallSig(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi, const std::vector<TVal>& paramArgT, const std::vector<int>& argExprOfParam, const std::vector<std::string>& paramPtr);
            TVal finishUserCall(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi, const std::vector<std::string>& paramPtr, std::vector<std::string>* outPtrs);
            std::string emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            void emitVarStmtByIndex(int vi);
            std::string varStmtValue(const VarStmt& st);
            void storeVarInit(const VarStmt& st, int vi, const std::string& ptr);
            bool storeVarInitRefRep(const VarStmt& st, int vi, const std::string& ptr);
            bool storeVarInitSsaForward(const VarStmt& st, int vi, const std::string& skey);
            bool storeVarInitRegTag(const VarStmt& st, int vi, const std::string& skey);
            bool storeVarInitAddrBind(const VarStmt& st, const std::string& ptr);
            void emitVarStmtImportBind(const VarStmt& st, int vi);
            void emitVarStmtPrivate(const VarStmt& st, int vi);
            void detachFreshForCellLoad(const std::string& v);
            void copyInShadows(const Stmt& s);
            void emitStmtRange(int b, int e, bool tail = false);
            void emitPrintRegTagRun(const std::string& key, int count);  // 寄存器 tag 连打分派：tag 只判一次，各选项块内连打 count 遍（单次 print 走 PrintStmt 同形分派）
            void emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline = false);  // i64 十进制：寄存器打包直发（见 emitDecimalPacked）
            void emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline);
            void emitDecimalSmall(const std::string& iv, const std::string& wty, long long bound, const std::string& Lexit, bool withNewline);
            void computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound, std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut);  // 小整数拆位计算段（两/四位数打包+位数）
            std::string packFourDigits(const std::string& x);  // 四位数字零填充打包（低字节=首位数字，≤8 位档与四/五位档共用）
            void computeSmallDecimal2(const std::string& uv, std::string& word, std::string& lenNum);  // bound<=100 两位数档（storeTy 由分派填 i16）
            void computeSmallDecimal45(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy);  // bound<=100000 四/五位数档
            void computeSmallDecimal8(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy);  // bound<=100000000 八位数档
            FusionMirror fusionMirrorRhs(const FusionMirrorMap& mirror, int ei);
            void fusionMirrorApplyStmt(FusionMirrorMap& mirror, const Stmt& ms);
            void fusionMirrorApplyVar(FusionMirrorMap& mirror, int vi);
            void classifyFusionItem(const Stmt& s, const FusionMirrorMap& mirror, FusionItem& it);
            int printFusionRunSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin);  // 连续 print 融合判定（步骤序列抽象，语句序/顶层事件序共用）
            void emitPrintFusionSteps(const std::function<bool(int, FusionAct&)>& stepAt, int begin, int count);  // 融合送货：一次容量判定+一次游标写回贯穿整段
            void ensureDecimalTabs();  // 十进制位数查表惰性发射一份（pending，declaredSyms 防重）  // 寄存器打包十进制直发：打包寄存器整字直存输出缓冲，一次边界判定（出口块 Lexit 由调用方开启）  // i64 值十进制直打输出缓冲：寄存器除数循环逐位取商直拷数字字节，出口块 Lexit 由调用方开启
            int regTagPrintRun(int i, int e, std::string& keyOut);  // 连续 print 同一寄存器 tag 变量的折叠游程（<2 返回 0）
            void emitStmt(const Stmt& s);
            // PrintStmt 分段拦截（原 emitStmt 内联段，返回 true=已发射；定义见 CodegenStmtPrint*.cpp）
            bool emitPrintRepeatLit(const Stmt& s);
            bool emitPrintRep(const Stmt& s);
            std::string printRepBasePtr(const TVal& tv);
            std::string printRepDirectPtr(int ei, long long baseLen);
            void printRepLoop(const std::string& basePtr, long long baseLen, const std::string& totalOp);
            bool emitPrintTypeOfTag(const Stmt& s);
            bool emitPrintConcat(const Stmt& s);
            bool emitPrintSingleString(const Stmt& s);
            bool emitPrintKnownText(const Stmt& s);
            bool emitPrintKnownInt(const Stmt& s);
            bool emitPrintRegTag(const Stmt& s);
            bool emitPrintUnionCell(const Stmt& s);
            bool emitPrintSingleInt(const Stmt& s);
            bool emitPrintBool(const Stmt& s);
            bool emitPrintKnownFloat(const Stmt& s);
            void emitDestructure(const Stmt& s);
            void emitIf(const Stmt& s);
            void emitWhile(const Stmt& s);
            void emitSwitch(const Stmt& s);
        };
    }  // namespace detail
}  // namespace rp::cli
