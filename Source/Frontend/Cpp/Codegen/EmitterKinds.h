#pragma once

// Emitter kinds/存储状态面：常量格与 SSA 直传域、格存储信息与函数签名、
// 捕获集、字面量池登记、寄存器 tag 域、原生格流事实（CellFacts 三表）与模板份缓存。

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CodegenTypes.h"
#include "FlatPiecesState.h"
#include "LiteralSourceState.h"

namespace rp::cli {
    namespace detail {

        struct EmitterKinds {
            std::unordered_map<std::string, long long> constIntByKey;  // 格/槽键 -> 唯一字面量赋值常量（内容折叠用）
            std::unordered_map<std::string, ConstCellVal> constCellBySym;  // 格符号（去 $copy 后缀）-> 编译期常量值（全局格）
            std::unordered_set<std::string> ssaForwardKeys;  // SSA 直传准入键（去 $copy 后缀的格符号，kindsConstCells 判定）；
            // 性能纪律（全局）：准入只许因真实失效来源拒绝（条件写/索引写/别名绑/跨文件/函数内读写）；
            // 确定上下文的箭头写与赋值同等准入，禁止再无条件污染——↑/↓ 计数形态是直传域的第一公民，不是例外。
            std::unordered_set<std::string> fwdLoopWrittenKeys;  // 环携带写集（去 $copy 后缀）：其写点登记直传的同时必须落格，环头/出口发射侧统一擦除直传条目
            std::unordered_map<std::string, CellInfo> cellInfoBySym;   // 全局格符号（去 $k 份后缀）-> 存储信息
            std::unordered_map<std::string, CellInfo> slotInfoByKey;   // file:enc:slot -> 存储信息
            std::vector<CellInfo> curSlotInfo;                         // 当前函数槽号 -> 存储信息（beginFunc 定）
            std::unordered_map<long long, FnSig> fnSigByKey;           // (fid<<32)|fi -> 签名
            std::unordered_map<std::string, FnSig> fnSigBySym;         // 函数符号 -> 签名
            std::unordered_map<long long, std::vector<CaptureInfo>> capturesByKey;   // (fid<<32)|fi -> 捕获集
            std::unordered_map<std::string, std::vector<CaptureInfo>> capturesBySym; // 函数符号 -> 捕获集
            FlatPiecesState flatPiecesState;  // F: FlatPieces 跟踪状态（类见 FlatPieces.h，逻辑全在 FlatPieces.cpp）
            LiteralSourceState litSourceState;  // 字面量来源跟踪（类见 LiteralSource.h，逻辑全在 LiteralSource.cpp）
            std::unordered_map<std::string, std::string> litPoolText;  // 池符号→文本注册表（litSymFor 登记，指针比较门禁）
            std::unordered_map<const ParsedFile*, std::unordered_set<std::string>> litEligByPf;  // 资格格集按文件缓存
            std::unordered_set<std::string> litNoLazy;  // 循环体内强制物化集（头 phi 不可行格整环抑制惰性直写，环后恢复）
            int litHeadPhiCtr = 0;                      // 头 phi 占位符编号（回边改写定位）
            std::unordered_map<std::string, TVal> ssaForwardBySym;  // 格符号 -> 当前 SSA 值（同函数直传域：写点登记、读点代入，须在 TVal 定义后）
            std::unordered_set<std::string> regTagKeys;  // 寄存器 tag 变量键（零存储：值选项码直入寄存器，准入见 kindsConstCells 寄存器 tag 准入）
            std::unordered_map<std::string, std::vector<RegTagOption>> regTagOptions;  // 键 -> 选项表（下标即 tag 码）
            std::unordered_map<std::string, std::string> regTagBySym;  // 格符号 -> 当前 tag 寄存器值（i64 SSA 名或常量文本）
            std::unordered_map<std::string, std::string> regPayloadBySym;  // 键 -> kind3 选项当前 int-64 载荷寄存器（与 tag 同汇合点 phi；无运行时写时为 "0"）
            std::unordered_set<std::string> freshTypedStr;
            std::unordered_set<std::string> freshTypedBytes;
            // 原生字符串格事实（流敏感，分支/循环汇合时合并不一致即失效）：
            // cellProv：格 ptr -> 当前所有权类（0 静态/借入 1 堆 2 自有存储 3 参数借入）；
            // cellLen：格 ptr -> 编译期已知长度。跨函数读全局格无事实（aux=-1，逃逸时按长度转堆副本）。 非 * 开头变量永远不能持有堆存储。
            std::unordered_map<std::string, int> cellProv;
            std::unordered_map<std::string, long long> cellLen;
            std::unordered_map<std::string, long long> cellStrLen;  // 并集紧凑格字符串成员的编译期长度事实：非字符串成员写不擦（汇合取交），与 cellLen（全体写一致长度）分开维护
            std::unordered_set<std::string> unionFreshZero;  // UnionCompact 全局格新鲜零集：zeroinitializer 建格后未被存入（并入 CellFacts 流事实，汇合取交、循环回边失效）
            // 临时元组 SSA -> 各元素 (aux, lenVal)：buildTupleT 与 Dyn 元组转换时登记
            std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> tupleElemFacts;
            bool kindsComputed = false;
            std::vector<CellInfo> lastCallOutInfos;
            std::vector<std::string> lastCallOutPtrs;
            // 数值打包值的载荷出处（packed SSA 名 -> (lo,hi) / double SSA 名）：落格窄存储用。
            // 只写 tag 与载荷字段，其余字段按 tag 分派永不读（既存字段残留无害），
            // 免整结构体存储在优化后变成逐轮 memset 常量尾部（fn_call_loop 实测瓶颈）。
            std::unordered_map<std::string, std::pair<std::string, std::string>> intPairOf;
            std::unordered_set<std::string> freshStr;   // 新产自有字符串临时值：落格为移动（不增引用计数）
            std::unordered_map<std::string, std::string> floatDblOf;
            std::unordered_map<std::string, std::string> litByText;  // 字面量按文本去重（同文一份全局）
            std::unordered_set<std::string> termPoolSyms;  // 需尾随 \0 槽的池格符号（computeKinds 定型后填，litSymFor 发射时查）
            std::unordered_map<std::string, std::string> litPrivByKey;  // address 字面量私有副本（文件:目标表达式 -> 符号）
            // 模板份专有格（02 篇）：异类型实参各一份，专有变量每份独立。
            // 份键 = 各输入参数在全部调用点的静态类型名组合（笛卡尔积枚举，末尾恒有全空缺省份）；
            // 函数入口按输入参数的实际 typename 选份，专有格读写走选中份的槽。
            std::unordered_map<long long, std::vector<std::vector<std::string>>> privKeyCache;
            std::unordered_map<std::string, std::string> privPtrByBase;    // 专有格基符号 -> 当前份槽指针 SSA
            std::unordered_map<std::string, std::string> privInitByBase;   // 专有格基符号 -> 当前份初始化标志指针 SSA
            int litGlobalCtr = 0;

            static int tyBits(const std::string& ty);
            static CellKind kindForType(const std::string& name);
            CellInfo infoForType(const std::string& nameIn);
            CellInfo tupleInfo(const TupleShape& sh);
            std::string zeroTextForInfo(const CellInfo& info);
            static bool parseConstLen(const std::string& t, long long& out);
            int provOf(const std::string& ptr) const;
            CellFacts snapFacts() const;
            void restoreFacts(const CellFacts& f);
            static void mergeFactMaps(auto& a, const auto& b);
            CellFacts mergeFacts(CellFacts a, const CellFacts& b);
            static bool isPlainNativeType(const std::string& name);
            static std::string stripCopySuffix(std::string sym);
            static std::string shapeSigOf(const TupleShape& sh);

            void detachFreshForCellLoad(const std::string& v);
            bool sigIsNativeAbi(const long long key, const FunctionDecl& fn);
            bool sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn);
        };

    }  // namespace detail
}  // namespace rp::cli
