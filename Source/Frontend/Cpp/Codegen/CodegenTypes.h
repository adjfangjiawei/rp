#pragma once

// Emitter 值类型（原嵌套于 Emitter：常量格记录/元组形态/存储信息/签名/表达式值等）。
// Emitter 以别名保持 Emitter::TVal 等原拼写；实体只在此处定义。

#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ModuleInternal.h"
#include "CodegenUtil.h"

namespace rp::cli {
    namespace detail {

        struct ConstCellVal {  // 编译期常量格的值记录（零存储：不落格、读点代入；字段与 makeLiteralT 入参同口径）
            BasicKind bk = BasicKind::None;
            std::string intText;
            double floatValue = 0.0;
            bool boolValue = false;
            std::string text;
            std::string typeName;
            int fileId = 0;
        };
        struct ConstCellScan {  // kindsConstCells 各阶段共享扫描状态（写计数/污染集/顺序追踪表）
            std::unordered_map<std::string, int> writeCnt;
            std::unordered_set<std::string> bad, globalKeys;
            std::unordered_map<std::string, ConstCellVal> curVal;
            long long seqCtr = 0;
            std::unordered_map<std::string, long long> lastWriteSeq, lastReadSeq, firstReadSeq, fwdFirstWriteSeq, fwdLastWriteSeq;
            // 性能纪律：失效必须指名真实来源（别名写/跨界写/控制流汇合/回边携带）；禁止无条件整批污染或清空，
            // 禁止以"保守"为由把可直传的格踢出寄存器域；确需放弃快路径时走崩溃桩报错，不得静默落入慢路径。
            std::unordered_set<std::string> seqTaint, fwdTaint;
            std::unordered_set<std::string> fwdBad;  // 直传专属排除集（与常量折叠的 bad 分立）：函数内读写/索引面/输出参/取址仍排除，顶层箭头写不排除
            std::unordered_set<std::string> fwdLoopWritten;  // While 体内写过的格键：发射侧对其写点强制落格（环头重装载须读到当前值）
            std::unordered_map<std::string, int> fwdFile;
        };
        struct TupleShape {
            std::string llvmTy;
            std::vector<std::string> elemTypes;
            std::vector<std::string> elemTys;
            bool empty() const { return llvmTy.empty(); }
        };
        struct CellInfo {
            CellKind kind = CellKind::Dyn;
            std::string typeName;   // 单类型名（Dyn 时空）
            long long inlineLen = -1;  // kind==Str 且 >=0：内容编译期已知，按内容字节数内联 [N x i8] 存放（无指针/伴随格、无终止符）
            bool nulTerm = false;      // kind==Str 且 inlineLen<0：长度编译期不可决定且读取点之前声明过别的变量，自有存储末尾带 \0
            bool inlineTerm = false;   // kind==Str 且 inlineLen>=0：内联格带尾随 \0 槽（格宽 inlineLen+1；仅供借用传递与 C 字符串接口收尾，rp 长度只取编译期事实，禁扫描定长）
            TupleShape shape;       // kind==Tuple 时有效
            std::string unionTypes; // kind==UnionCompact 时有效：逗号分隔的成员规范类型名（payload 定长、tag 为成员码：0 none/3 int/4 float/5 string）
            std::vector<std::string> tagAlts; // kind==Tagged 时：字面量来源集（格内 1B 下标即序；读点 select 池格）
            bool native() const { return kind != CellKind::Dyn; }
        };
        struct Acc {
            std::set<std::string> types;
            std::set<std::string> readTypes;
            bool hasRead = false, bad = false, hasAssign = false;
            bool strInlineBad = false; long long inlineLen = -1;  // 内容已知字符串内联候选（见 promote）
            bool needsTerminator = false;  // 有读点长度不唯一（ExprCheck 标记 VarStmt.cellTerminator）：内联格带尾随 \0 槽
            long long bytesInlineLen = -1;  // 纯 bytes 格内联宽（全部 bytes 赋值最大长度，见 noteBytesAssign）
            bool bytesLenVaries = false;  // bytes 赋值长度不一：格宽取最大，当前长度靠读点事实；扫描证明不了则回退描述符格
            bool arrowWrite = false;  // 有箭头写回（s↑ 等）：目标按结果类型原生计数
            bool arrowBareInt = false;  // 有裸单箭头写回（s↑/s↓ 无右操作数）
            bool arrowSameCell = false;  // 箭头右操作数与左目标同格（逐步重读，须动态格）
            std::vector<TupleShape> shapes;
        };
        struct Edge { bool dstCell; std::string dst; bool srcCell; std::string src; };
        struct FnSig {
            std::vector<CellKind> inKinds;
            std::vector<std::string> inTypes;
            std::vector<TupleShape> inShapes;
            std::vector<char> inAlias;   // 输入参数只读别名（ptr 形参直指调用方格，无拷贝槽）
            std::vector<long long> inInlineLens;  // 输入字符串内联内容宽（-1 无；签名只带种类时靠此定格宽）
            std::vector<char> inInlineTerms;      // 输入字符串借终止符格（格宽 = 内容宽 + 1B \0 槽；长度取编译期事实）
            std::vector<std::vector<std::string>> inTagAlts; // 输入 Tagged 参数的字面量来源集（空 = 非 tag）
            std::vector<char> inRepSnap;   // 输入参数运行期虚重复：签名尾随隐藏 i64 快照参数（规范 3.2）
            std::vector<CellKind> outKinds;
            std::vector<std::string> outTypes;
            std::vector<TupleShape> outShapes;
        };
        struct CaptureInfo {
            int owner = -1;        // 属主函数下标（同文件）
            int slot = -1;         // 属主槽号
        };
        struct RepPlan {
            enum class Mode { Direct, Chunked };
            Mode mode = Mode::Direct;
            long long blockCopies = 1;  // 块份数 B（2 的幂，建块拷贝次数 = ceil(log2 B)+1）
            long long blockBytes = 0;   // B*baseLen（<=8192）
            long long minFactor = 8;    // 启用倍增的最小总份数（静态直接判定；运行期发射比较回落）
        };
        struct TVal {
            CellKind kind = CellKind::Dyn;
            std::string typeName;
            std::string ty;
            std::string v = "zeroinitializer";
            TupleShape shape;
            int aux = -1;
            std::string lenVal;
            long long modBound = 0;  // 已知 0<=v<modBound（random 界归约事实，供 print 单数字直写判定；0=未知）
            long long absBound = 0;  // 已知 |v|<=absBound<=99999999（字面量/random/算术对称传播；0=未知），供有符号窄界 print 判定
            bool ivKnown = false; long long ivLo = 0, ivHi = 0;  // 编译期精确区间 [ivLo, ivHi]（字面量/random/取负/加减乘无溢出传播；ivKnown 时有效）
            bool fintKnown = false; long long fintExp2 = 0;  // 缩放浮点事实（fintKnown 时有效）：double 值恰为源整数 fintSrc * 2^fintExp2，源区间 [fintLo, fintHi]（sitofp 建档、乘除 2 的幂传播）
            std::string fintSrc, fintSrcTy; long long fintLo = 0, fintHi = 0;
            std::string litText;       // 字面量字符串全文（litTextKnown 时有效；单类型字符串 print 已知文本直发判定）
            bool litTextKnown = false; // 编译期文本事实（makeLiteralT 字符串字面量置位；运行时字符串值永不置位）
            std::string repTotal;    // 运行期虚重复值携带的总份数 SSA（内联形参读点取用；静态份数时为空、走 lenVal）
            long long repBase = -1;  // 虚重复值基底长（>=0 时打印拦截可按基底+总份数流式直打）
            bool isDyn() const { return kind == CellKind::Dyn; }
        };
        struct RegTagOption { int kind = 0; std::string text; };  // 寄存器 tag 选项：kind 0 none / 1 string 字面量文本 / 2 int 字面量文本 / 3 运行时 int-64（载荷 SSA 走 regPayloadBySym）；码 = 选项下标（≤2bit）
        struct InlineFrame {
            int enc = -1;
            std::unordered_map<int, TVal> params;  // 形参槽号 -> 已求值实参
            std::unordered_map<int, std::pair<int, int>> funcConst;  // 函数值形参槽号 -> 常量候选 (file,func)
        };
        struct AuxIndex {
            std::unordered_map<int, std::vector<std::string>> privNamesByEnc;
            std::map<std::pair<int, std::string>, int> introLocalByKey;  // (enc,name) -> 首个匹配变量下标
        };
        struct CellFacts {
            std::unordered_map<std::string, int> prov;
            std::unordered_map<std::string, long long> len;
            std::unordered_map<std::string, long long> slen;
            std::unordered_set<std::string> freshZero;
        };
        struct FusionItem {
            bool isText = false;
            std::string bytes;                    // 静态文本（含尾换行）
            std::string word, word2, lenNum, storeTy;    // 小整数 payload（computeSmallDecimal 产出；word2 非空=双寄存器档第二字）
            long long worstDigits = 0;              // 界内最坏位数（容量核算；storeTy=i64 兼五/六/七/八位数须由此区分）
            bool isSigned = false;                    // 有符号小整数项：signVal 为 isNeg 的 zext 表达式（运行期 0/1）
            bool isBool = false;                      // 动态 bool 项：word/lenNum 为 select 打包立即数与长度（worstDigits=5）
            std::string signVal;                    // 负号位移（送货期偏移）；worstDigits 为绝对值位数（不含负号）
            bool isScaledFloat = false;             // 缩放浮点项：word/lenNum 为整数部数字包，sufWord/sufLen 为小数后缀（含换行）select 包
            std::string sufWord, sufLen; long long sufMax = 0;  // 后缀最长字节数（容量核算；worstDigits 已含之）
            bool isDynFloat = false;              // 通用动态 double 项：floatVal 为 SSA double 表达式，送货期调 @rp.rt.fmt_f64 直写目标位置（最坏 26B，worstDigits 登记之）
            std::string floatVal;
        };
        struct FusionMirror { int kind = 3; std::string bytes; };  // 1=字符串文本 2=整数字面量文本（均含尾换行）
        using FusionMirrorMap = std::unordered_map<std::string, FusionMirror>;
        struct FusionAct { int type = 9; int idx = -1; };  // 融合步骤：0=print(stmt) 1=中间语句(stmt) 2=中间变量赋值(var) 9=断点
    }  // namespace detail
}  // namespace rp::cli
