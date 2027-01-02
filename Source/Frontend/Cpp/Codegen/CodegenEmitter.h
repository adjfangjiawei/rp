#pragma once

// 发射器 Emitter 的类声明与文件级辅助（原与发射器定义同处 Codegen.cpp）。
// 方法定义按职责分置 CodegenKinds/Store/Value/Emit/Call/Stmt.cpp，基础件在本文件同名 cpp；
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
#include "FlatPiecesState.h"
#include "LiteralSourceState.h"

namespace rp::cli {
    namespace detail {

        // 段名/名字编码为 LLVM 安全标识符片段：`.` 与 `$` 转义，其余非 [$A-Za-z0-9_] 字节十六进制转义
        inline std::string escapeSymbol(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 4);
            char buf[8];
            for (const unsigned char c : text) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
                    out += (char)c;
                } else if (c == '.') {
                    out += "$d";
                } else if (c == '$') {
                    out += "$s";
                } else {
                    std::snprintf(buf, sizeof(buf), "$x%02x", (unsigned)c);
                    out += buf;
                }
            }
            return out;
        }

        // 数值类型名 -> field5 编码（进制低8位 | 位宽<<8；位宽0 = bigint/bigfloat；空名/缺省宽64进制10 得默认码）
        // int/float 值的 field5 平时空闲（len 只对 string/bytes tag 有意义），借它带静态类型，
        // 使运行期 typename 能区分 int-32/int-64、hex-int-64 等（模板份守卫、并集变量 type() 靠它）。
        inline long long typeCodeOf(const std::string& name) {
            if (name.empty()) return 0;
            long long base = 10;
            std::string rest = name;
            const auto pre = [&](const char* p) { return rest.rfind(p, 0) == 0; };
            if (pre("hex-")) { base = 16; rest.erase(0, 4); }
            else if (pre("binary-")) { base = 2; rest.erase(0, 7); }
            else if (pre("base-")) {
                const size_t d = rest.find('-', 5);
                if (d != std::string::npos) { base = std::atoll(rest.substr(5, d - 5).c_str()); rest.erase(0, d + 1); }
            }
            long long width = 64;
            if (pre("bigint") || rest.rfind("bigint", 0) == 0 || rest.rfind("bigfloat", 0) == 0) width = 0;
            else {
                const size_t dash = rest.rfind('-');
                if (dash != std::string::npos) {
                    const std::string num = rest.substr(dash + 1);
                    if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                        width = std::atoll(num.c_str());
                }
            }
            return base | (width << 8);
        }

        inline std::string pathTag(const std::filesystem::path& path) {
            return rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, path.string())).substr(0, 8);
        }

        // 函数的确定性符号名：段落顶层 rpF$<段落>$<名字>；文件顶层带文件路径短标签（同名文件
        // 分属不同目录时不冲突）；嵌套函数在外层符号后追加 $名字链。
        inline std::string functionSymbol(const rp::modules::System& system, int fileId, int funcIdx) {
            // 带参函数符号带方向序列键（方向重载区分，见 02 篇 9.2）
            const std::filesystem::path& path = system.filePaths()[(size_t)fileId];
            const rp::modules::ParsedFile& pf = system.file(path).parsed;
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)funcIdx];
            const std::string dk = fn.params.empty() ? std::string() : "$" + fn.dirKey();
            if (fn.parentFunc >= 0) {
                return functionSymbol(system, fileId, fn.parentFunc) + "$" + escapeSymbol(fn.name) + dk;
            }
            if (fn.segment.empty()) {
                return "rpF$" + escapeSymbol(pf.stem) + "$h" + pathTag(path) + "$" + escapeSymbol(fn.name) + dk;
            }
            return "rpF$" + escapeSymbol(fn.segment) + "$" + escapeSymbol(fn.name) + dk;
        }

        inline const rp::modules::FunctionDecl& functionAt(const rp::modules::System& system, int fileId, int funcIdx) {
            return system.file(system.filePaths()[(size_t)fileId]).parsed.functions[(size_t)funcIdx];
        }

        // ---------- 变量单元符号（#20） ----------
        // 值表示：i8 单元，0=none、1=false、2=true（bool/none 两型共用一格，赋值即写整格）。
        inline std::string trueCellSymbol(const std::string& scope, const std::string& name) {
            return "rpG$" + escapeSymbol(scope) + "$" + escapeSymbol(name);
        }
        inline std::string blockCellSymbol(int cellFile, int cellBlock, const std::string& name) {
            return "rpB$f" + std::to_string(cellFile) + "$" + std::to_string(cellBlock) + "$" + escapeSymbol(name);
        }
        inline std::string privateCellSymbol(int fileId, int funcIdx, const std::string& name) {
            return "rpP$f" + std::to_string(fileId) + "$" + std::to_string(funcIdx) + "$" + escapeSymbol(name);
        }
        // 字面量全局确定性命名（分类器自由函数与发射器共用同一公式）：
        // 共享池按文本哈希去重——同文本只存一份，string 与 bytes 视图共用同一池格
        // （isBytes 不进键；格的类型视图由分类器按绑定形态分别记在 cellName 编码里）；
        // address 私有副本按目标表达式下标。
        inline std::string litPooledSymbol(int file, const std::string& text, bool isBytes) {
            (void)isBytes;
            return "rpS$f" + std::to_string(file) + "$s" +
                   rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, std::string_view(text)));
        }
        inline std::string litPrivateSymbol(int file, int idx) {
            return "rpS$f" + std::to_string(file) + "$a" + std::to_string(idx);
        }
        // LiteralGlobal 格名编码 -> 字面量符号：LITM<b|s><文本> / LITP<下标><b|s><文本>
        inline std::string litEncodedSymbol(int file, const std::string& encName) {
            if (encName.rfind("LITP", 0) == 0) {
                size_t i = 4;
                long long idx = 0;
                bool any = false;
                while (i < encName.size() && encName[i] >= '0' && encName[i] <= '9') { idx = idx * 10 + (encName[i] - '0'); ++i; any = true; }
                if (any) return litPrivateSymbol(file, (int)idx);
                return {};
            }
            if (encName.rfind("LITM", 0) == 0 && encName.size() >= 5)
                return litPooledSymbol(file, encName.substr(5), encName[4] == 'B');
            return {};
        }

        inline std::string cellSymbol(rp::modules::VarBinding kind, const std::string& scope, int cellFile, int cellBlock,
                               const std::string& name, int fileId, int encFunc) {
            if (kind == rp::modules::VarBinding::LiteralGlobal) return litEncodedSymbol(cellFile, name);
            switch (kind) {
                case rp::modules::VarBinding::TrueGlobal: return trueCellSymbol(scope, name);
                case rp::modules::VarBinding::BlockGlobal: return blockCellSymbol(cellFile, cellBlock, name);
                case rp::modules::VarBinding::PrivateGlobal: return privateCellSymbol(fileId, encFunc, name);
                default: return {};
            }
        }


        inline std::string formatDoubleIr(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            std::string out = buf;
            if (out.find('.') == std::string::npos) {
                const size_t ep = out.find_first_of("eE");
                if (ep != std::string::npos) out.insert(ep, ".0");
                else if (out != "inf" && out != "-inf" && out != "nan" && out != "-nan") out += ".0";
            }
            return out;
        }
        // 打印显示形态（规范 02「打印取最短往返写法」）：先按 15 位有效数字写出，读回与原值完全
        // 一致就用之，否则按 17 位；整数形后补 .0，指数形原样（inf/nan 原样）。算法与 ExprCheck
        // 的 floatRepr 同口径。注意 formatDoubleIr 是 IR 字面量形态（%.17g 精确值），不可当显示
        // 文本：0.1 经它会印成 0.10000000000000001，规格要求 0.1。
        inline std::string formatDoubleDisplay(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.15g", v);
            std::string out = buf;
            if (std::strtod(buf, nullptr) != v) {
                std::snprintf(buf, sizeof(buf), "%.17g", v);
                out = buf;
            }
            if (out.find_first_of(".eEin") != std::string::npos) return out;
            return out + ".0";
        }
        inline bool splitI128Text(const std::string& text, uint64_t& lo, uint64_t& hi) {
            lo = 0; hi = 0;
            if (text.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (text[i] == '-') { neg = true; ++i; if (i >= text.size()) return false; }
            unsigned __int128 mag = 0;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (c < '0' || c > '9') return false;
                mag = mag * 10 + (unsigned __int128)(c - '0');
            }
            if (neg) mag = (~mag) + 1;
            lo = (uint64_t)mag;
            hi = (uint64_t)(mag >> 64);
            return true;
        }
        inline std::string llvmBytesConstant(const std::string& text) {
            static const char* hexd = "0123456789ABCDEF";
            std::string body;
            body.reserve(text.size() * 2);
            for (const unsigned char c : text) {
                if (c == '"') body += "\\22";
                else if (c == '\\') body += "\\5C";
                else if (c >= 0x20 && c < 0x7f) body.push_back((char)c);
                else { body.push_back('\\'); body.push_back(hexd[c >> 4]); body.push_back(hexd[c & 15]); }
            }
            return "[" + std::to_string(text.size()) + " x i8] c\"" + body + "\"";
        }
        // 带尾随 \0 槽的字面量池格常量：[N+1 x i8] c"...\00"（第 8 篇：读点长度不唯一时格带 \0）
        inline std::string llvmBytesConstantTerm(const std::string& text) {
            const std::string full = llvmBytesConstant(text);
            return "[" + std::to_string(text.size() + 1) + " x i8] c\"" +
                   full.substr(full.find('"') + 1, full.size() - full.find('"') - 2) + "\\00\"";
        }

        // ---------- 表达式层发射器（第 2/4/6 篇） ----------
        // 值按静态可能性集以原生/最小判别形态传递；函数签名：↓ 参数按签名定形、↑ 参数 ptr（调用方变量格地址，写回直达）。
        using namespace rp::modules;

        inline bool isLocalish(VarBinding k) {
            return k == VarBinding::Local || k == VarBinding::LoopLocal || k == VarBinding::InitLocal || k == VarBinding::Param;
        }

        // 格存储种类（02 篇：每个程序点变量只有编译期可能类型集，运行期只有值本身）：
        // 静态单类型格/参数按原生类型声明与传递，不带运行期类型信息；并集值只在 overhead
        // 允许的那一步（print/type()/模板选份/守卫求值/转出容器读出等）才按最小判别形态物化。
        enum class CellKind : int { Dyn = 0, I64 = 1, F64 = 2, Bool = 3, Str = 4, None = 5, I32 = 6, I128 = 7, F32 = 8, Bytes = 9, Tuple = 10, UnionCompact = 11, Tagged = 12 };

        // 函数值标签（8 = 函数，ptr 字段存跳转地址；原通用值布局已整段删除）
        inline constexpr long long kFuncValueTag = 8;


        using rp::modules::TInfo;
        using rp::modules::TKind;
        using rp::modules::normalizeTypeName;
        using rp::modules::parseTypeName;

        class ScanState;
        class KnownState;

        struct Emitter {
            const System* sys = nullptr;
            const ParsedFile* pf = nullptr;   // 当前表达式归属文件（默认值切换用）
            int fileId = -1;
            int curEnc = -1;   // 当前发射的函数下标（-1=顶层帧）；emitStmtRange 跳过异函数语句（嵌套函数体不内联执行）
            std::string ir;                   // 函数定义正文
            std::string pending;              // 字面量全局/单元/跨文件声明（模块级，发射中增补）
            int counter = 0;
            int labelCtr = 0;
            std::vector<std::string> slotPtr; // 槽号 -> 指针 SSA 名（%sN / 输出参数的入参 ptr）
            std::unordered_map<std::string, std::string> snapSlotByKey;  // 虚拟重复快照槽：变量格指针键 -> %sn*（假变长，beginFunc 清）
            std::unordered_map<int, std::string> repTotalRegByExpr;      // ArrowSeg 下标 -> 运行期总份数寄存器（同函数内）
            std::string repCtrSlot;                                     // 流式重复打印循环计数格（懒分配，入口提升）
            mutable bool scrUsed = false;     // %scr 临时槽被引用才在入口块补 alloca（未用则零占用）
            size_t scrPos = 0;                // 入口块起始插入点（finishScr 回填）
            bool outPosStatic = false;        // 当前直线段 @.rp.outcur 编译期已知（仅 rpInit 入口帧置位，直线累加）
            long long outPosStaticVal = 0;    // 已知光标值（0..65536）
            bool outPosGuard = false;         // emitOutKnownText 自身发射期间豁免 line() 失效扫描
            // 符号化游标（直线段区间追踪）：动态长度送货后静态精确跟踪失效，改持 SSA 游标 + 绝对区间 [lo,hi]；
            // 区间证明容纳时后续送货免 load/容量判定/写回（脏标记延迟落全局），任何逃逸（调用/刷出/块/分支）先写回。
            bool outSymValid = false;         // 符号游标有效（当前块可达其表达式，支配关系由 outSymDom 佐证）
            std::string outSymCur;            // 游标表达式（%tN 或十进制常量）；outPosStatic 时由 outPosStaticVal 刷新决定
            long long outSymLo = 0;           // 游标区间下界（绝对偏移，恒 lo<=真实游标<=hi）
            long long outSymHi = 0;           // 游标区间上界（hi+worst<=65536 时方可证明容纳并免判定）
            bool outSymDirty = false;         // 全局 @.rp.outcur 落后于符号游标（为真时逃逸点必须先写回）
            bool outSymGuard = false;         // 符号化送货自身发射期间豁免逃逸处理（内部块/分支不触发写回失效）
            std::vector<std::string> outSymDom;  // 当前游标表达式已证明支配入口的块名（block() 命中才保留）
            size_t outSymTermPos = std::string::npos;  // 最近块终止行在 ir 中的字节位（迟到写回插回其前；switch 续行保持首行位）
            std::string outPending;             // 编译期已知待落位文本（连续 print 合并器缓冲）
            long long outPendingStart = 0;    // outPending[0] 在 @.rp.outbuf 中的落位偏移（物理已写前缀之后）
            std::string outPendingUnknown;      // 光标未知时的已知文本缓冲（与静态段互斥；落位时整段一次池追加）
            bool outSyscallInline = false;      // 直写走内联 syscall（x86_64-linux 门控，Codegen.cpp 按后端三元组置位）；否则回退 libc @write
            bool outTopEntry = false;         // 本模块为可执行入口模块（rpInit 起点光标=0 的前提）
            bool rngOnce = false;             // 本文件唯一 random 调用点且顶层直线恰执行一次（scanRngOnce 判定）：种子无状态直取
            bool rngThread = false;           // 全部 random 位点顶层直线各恰一次（scanRngThread 判定）：状态 SSA 接力，无全局访存
            std::string rngThreadState;       // 线程化状态接力 SSA（最近位点的状态值；beginFunc 清空）
            int rngThreadRemain = 0;          // 线程化剩余位点数（含当前位点；最后位点只发哈希步、省状态加法）
            std::string outTailPos;           // 顶层静态融合段收尾游标表达式（入口光标 0 时记录；其后任何发射行经 line() 即失效，尾刷改整段直写）
            std::string outTailStoreLine;     // outTailPos 对应的 @.rp.outcur 写回行原文（尾直写时删除）
            long long outStackCap = 0;        // 栈缓冲候选上限（顶层钩子覆盖证明后置位，融合内复核后由钩子清零）
            std::string outStackBuf;          // 栈缓冲 alloca SSA 名（栈模式融合落位后记录，收尾直写）
            std::string outStackTy;           // 栈缓冲数组类型文本（与 alloca 同）
            std::string outStackPos;          // 栈模式融合段最终游标表达式（SSA 名或字面量）
            std::unordered_map<std::string, long long> constIntByKey;  // 格/槽键 -> 唯一字面量赋值常量（内容折叠用）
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
            std::unordered_map<std::string, ConstCellVal> constCellBySym;  // 格符号（去 $copy 后缀）-> 编译期常量值（全局格）
            std::unordered_set<std::string> ssaForwardKeys;  // SSA 直传准入键（去 $copy 后缀的格符号，kindsConstCells 判定）；
            // 性能纪律（全局）：准入只许因真实失效来源拒绝（条件写/索引写/别名绑/跨文件/函数内读写）；
            // 确定上下文的箭头写与赋值同等准入，禁止再无条件污染——↑/↓ 计数形态是直传域的第一公民，不是例外。
            std::unordered_set<std::string> fwdLoopWrittenKeys;  // 环携带写集（去 $copy 后缀）：其写点登记直传的同时必须落格，环头/出口发射侧统一擦除直传条目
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

            std::unordered_map<std::string, CellInfo> cellInfoBySym;   // 全局格符号（去 $k 份后缀）-> 存储信息
            std::unordered_map<std::string, CellInfo> slotInfoByKey;   // file:enc:slot -> 存储信息
            std::vector<CellInfo> curSlotInfo;                         // 当前函数槽号 -> 存储信息（beginFunc 定）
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
            std::unordered_map<long long, FnSig> fnSigByKey;           // (fid<<32)|fi -> 签名
            std::unordered_map<std::string, FnSig> fnSigBySym;         // 函数符号 -> 签名
            // 内层函数捕获（04 篇 4.3）：静态判定的最小捕获集，签名尾部以 ptr 参数传入
            struct CaptureInfo {
                int owner = -1;        // 属主函数下标（同文件）
                int slot = -1;         // 属主槽号
            };
            std::unordered_map<long long, std::vector<CaptureInfo>> capturesByKey;   // (fid<<32)|fi -> 捕获集
            std::unordered_map<std::string, std::vector<CaptureInfo>> capturesBySym; // 函数符号 -> 捕获集
            std::string ptrOfLocalish(int owner, int slot);  // 属主层走 slotAt、捕获层走 %c<owner>_<slot>
            std::string captureArgOf(const CaptureInfo& ci, int which);  // which 恒 0=格
            // 表达式值：静态单类型时为原生 LLVM 值（无 tag）。
            // aux：string 所有权（0=字面量/共享 1=堆引用计数 2=变量自有存储 3=参数借入）/ bytes own
            // （0=借入 1=堆自有）；未知 -1。%rp.Str 只存指针（第 8 篇）：长度不入格， 非 * 开头变量永远不能持有堆存储。
            // 由 lenVal 携带（常量文本 = 编译期已知长度，SSA = 动态值字段5），ExprCheck 注解兜底。
            // 流式重复发射策略（假变长打印 sink）：Direct=逐份直打；Chunked=指数倍增分块（块内倍增建块+整块发射+余数一次）
            struct RepPlan {
                enum class Mode { Direct, Chunked };
                Mode mode = Mode::Direct;
                long long blockCopies = 1;  // 块份数 B（2 的幂，建块拷贝次数 = ceil(log2 B)+1）
                long long blockBytes = 0;   // B*baseLen（<=8192）
                long long minFactor = 8;    // 启用倍增的最小总份数（静态直接判定；运行期发射比较回落）
            };
            RepPlan analyzeRepeat(long long baseLen, long long staticFactor) const;  // staticFactor<0=运行期未知
            struct TVal {
                CellKind kind = CellKind::Dyn;
                std::string typeName;
                std::string ty;
                std::string v = "zeroinitializer";
                TupleShape shape;
                int aux = -1;
                std::string lenVal;
                long long modBound = 0;  // 已知 0<=v<modBound（random 界归约事实，供 print 单数字直写判定；0=未知）
                std::string litText;       // 字面量字符串全文（litTextKnown 时有效；单类型字符串 print 已知文本直发判定）
                bool litTextKnown = false; // 编译期文本事实（makeLiteralT 字符串字面量置位；运行时字符串值永不置位）
                std::string repTotal;    // 运行期虚重复值携带的总份数 SSA（内联形参读点取用；静态份数时为空、走 lenVal）
                long long repBase = -1;  // 虚重复值基底长（>=0 时打印拦截可按基底+总份数流式直打）
                bool isDyn() const { return kind == CellKind::Dyn; }
            };
            FlatPiecesState flatPiecesState;  // F: FlatPieces 跟踪状态（类见 FlatPieces.h，逻辑全在 FlatPieces.cpp）
            LiteralSourceState litSourceState;  // 字面量来源跟踪（类见 LiteralSource.h，逻辑全在 LiteralSource.cpp）
            std::unordered_map<std::string, std::string> litPoolText;  // 池符号→文本注册表（litSymFor 登记，指针比较门禁）
            std::unordered_map<const ParsedFile*, std::unordered_set<std::string>> litEligByPf;  // 资格格集按文件缓存
            std::unordered_set<std::string> litNoLazy;  // 循环体内强制物化集（头 phi 不可行格整环抑制惰性直写，环后恢复）
            int litHeadPhiCtr = 0;                      // 头 phi 占位符编号（回边改写定位）
            std::unordered_map<std::string, TVal> ssaForwardBySym;  // 格符号 -> 当前 SSA 值（同函数直传域：写点登记、读点代入，须在 TVal 定义后）
            struct RegTagOption { int kind = 0; std::string text; };  // 寄存器 tag 选项：kind 0 none / 1 string 字面量文本 / 2 int 字面量文本 / 3 运行时 int-64（载荷 SSA 走 regPayloadBySym）；码 = 选项下标（≤2bit）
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
            bool inTopInit = false;  // emitModuleTopInit 事件期（rpInit 发射中）
            // 临时元组 SSA -> 各元素 (aux, lenVal)：buildTupleT 与 Dyn 元组转换时登记
            std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> tupleElemFacts;
            bool kindsComputed = false;
            std::vector<CellInfo> lastCallOutInfos;
            std::vector<std::string> lastCallOutPtrs;
            std::unordered_map<long long, std::string> symCache;
            // 数值打包值的载荷出处（packed SSA 名 -> (lo,hi) / double SSA 名）：落格窄存储用。
            // 只写 tag 与载荷字段，其余字段按 tag 分派永不读（既存字段残留无害），
            // 免整结构体存储在优化后变成逐轮 memset 常量尾部（fn_call_loop 实测瓶颈）。
            std::unordered_map<std::string, std::pair<std::string, std::string>> intPairOf;
            std::unordered_set<std::string> freshStr;   // 新产自有字符串临时值：落格为移动（不增引用计数）
            std::unordered_map<std::string, std::string> floatDblOf;
            std::unordered_set<std::string> ownSyms;
            std::unordered_set<std::string> declaredSyms;
            std::unordered_map<std::string, std::string> litByText;  // 字面量按文本去重（同文一份全局）
            std::unordered_set<std::string> termPoolSyms;  // 需尾随 \0 槽的池格符号（computeKinds 定型后填，litSymFor 发射时查）
            // 参数代入内联帧栈（CodegenCall tryEmitInlineCall）：窄口径内联时形参读直接取已求值实参值
            struct InlineFrame {
                int enc = -1;
                std::unordered_map<int, TVal> params;  // 形参槽号 -> 已求值实参
                std::unordered_map<int, std::pair<int, int>> funcConst;  // 函数值形参槽号 -> 常量候选 (file,func)
            };
            std::vector<InlineFrame> inlineStack;
            std::unordered_map<long long, char> inlineEligCache;  // (fid<<32|fi) -> 内联资格（0/1）
            std::unordered_map<std::string, std::string> litPrivByKey;  // address 字面量私有副本（文件:目标表达式 -> 符号）
            std::string curBlock = "entry";  // 当前基本块名（phi 前驱用）  // pending 里已输出的名字（单元/字面量/函数声明共用命名空间无冲突规则：字面量 rpS$、单元 rpG$/rpB$/rpP$、函数同形）
            std::unordered_map<int, int> slotMaxByEnc;     // encFunc+1 -> 最大槽号+1（本文件）
            // 模板份专有格（02 篇）：异类型实参各一份，专有变量每份独立。
            // 份键 = 各输入参数在全部调用点的静态类型名组合（笛卡尔积枚举，末尾恒有全空缺省份）；
            // 函数入口按输入参数的实际 typename 选份，专有格读写走选中份的槽。
            std::unordered_map<long long, std::vector<std::vector<std::string>>> privKeyCache;
            std::string retLabel;   // 当前函数统一出口标号（单独 ↑ 返回语句跳转至此）
            std::unordered_map<std::string, std::string> privPtrByBase;    // 专有格基符号 -> 当前份槽指针 SSA
            std::unordered_map<std::string, std::string> privInitByBase;   // 专有格基符号 -> 当前份初始化标志指针 SSA
            // 本文件辅助索引（按 pf 指针缓存，默认值发射会临时切换 pf）：专有格名按 encFunc 分桶 +
            // introLocals 首命中表。原 setupPrivSlots/emitWhile 每（函数/循环）全表扫 pf->variables/exprs，
            // 单文件 O(F·(V+E))；索引建一次后每查 O(1)/O(log n)，内容与原扫描逐项等价（桶序=表序、去重口径不变）。
            struct AuxIndex {
                std::unordered_map<int, std::vector<std::string>> privNamesByEnc;
                std::map<std::pair<int, std::string>, int> introLocalByKey;  // (enc,name) -> 首个匹配变量下标
            };
            std::unordered_map<const ParsedFile*, AuxIndex> auxByPf;
            const AuxIndex& auxIndex() {
                const auto found = auxByPf.find(pf);
                if (found != auxByPf.end()) return found->second;
                AuxIndex idx;
                if (pf) {
                    std::unordered_map<int, std::unordered_set<std::string>> seenByEnc;
                    const auto addName = [&](int enc, const std::string& nm) {
                        if (nm.empty()) return;
                        if (seenByEnc[enc].insert(nm).second) idx.privNamesByEnc[enc].push_back(nm);
                    };
                    for (int vi = 0; vi < (int)pf->variables.size(); ++vi) {
                        const VarStmt& vs = pf->variables[(size_t)vi];
                        if (vs.binding == VarBinding::PrivateGlobal) {
                            const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                            addName(ow, vs.name);
                            addName(ow, vs.cellName);
                        }
                        if (vs.slot >= 0 && isLocalish(vs.binding))
                            idx.introLocalByKey.emplace(std::make_pair(vs.enclosingFunc, vs.name), vi);
                    }
                    for (const Expr& e : pf->exprs)
                        if (e.bindKind == VarBinding::PrivateGlobal) {
                            addName(e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc, e.bindCellName);
                            if (!e.parts.empty()) addName(e.encFunc, e.parts.back());
                        }
                }
                return auxByPf.emplace(pf, std::move(idx)).first->second;
            }

            const std::string& symOf(int fid, int fi) {
                const long long key = ((long long)fid << 32) | (unsigned int)(fi + 1);
                const auto it = symCache.find(key);
                if (it != symCache.end()) return it->second;
                return symCache.emplace(key, functionSymbol(*sys, fid, fi)).first->second;
            }
            std::string fresh();
            std::string freshLabel();
            void line(const std::string& s);
            void block(const std::string& name);
            bool irReplaceFrom(const std::string& from, const std::string& to, size_t pos);  // ir 子串替换（头 phi 回边占位符改写）
            void br(const std::string& target);
            void brIf(const std::string& cond, const std::string& t, const std::string& f);
            std::string slotAt(int slot) const;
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
            void outSymInvalidate();  // 同步后失效符号游标（全局游标已最新，后续送货从全局重建/走旧路径）
            bool outSymAcquire(std::string& curExpr, long long& lo, long long& hi);  // 取当前符号游标（静态模式刷新为精确常量）；无效返回 false
            void outSymCommit(const std::string& newCur, long long addLo, long long addHi);  // 动态送货登记：区间按 [addLo,addHi] 推进、置脏、静态精确跟踪转动态
            void finishScr();
            void dceDeadStrInserts();  // 死字面量字符串聚合行消除（模块装配前按函数段计数删孤行）

            // ---- 原生值辅助（静态单类型：只有值本身）----
            static int tyBits(const std::string& ty);
            static std::string llvmTyForType(const std::string& name, const TupleShape& shape);
            static CellKind kindForType(const std::string& name);
            static TupleShape shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok);
            CellInfo infoForType(const std::string& nameIn);
            CellInfo tupleInfo(const TupleShape& sh);
            std::string tyForInfo(const CellInfo& info);
            std::string zeroTextForInfo(const CellInfo& info);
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
            // 表达式编译期已知字符串长度（ExprCheck 注解），-1 = 未知
            long long exprStrLen(int idx) const {
                if (!pf || idx < 0 || idx >= (int)pf->exprs.size()) return -1;
                const long long L = pf->exprs[(size_t)idx].strLen;
                if (L >= 0) return L;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bytes)
                    return (long long)e.textValue.size();
                return -1;
            }
            // lenVal 文本是否为非负整数常量（编译期长度）
            static bool parseConstLen(const std::string& t, long long& out);
            int provOf(const std::string& ptr) const;
            // 格长度事实：运行期长度文本为常量优先，其次表达式编译期注解，最后失效
            void setCellLen(const std::string& ptr, const std::string& lenText, int valExpr);
            void setCellStrLen(const std::string& ptr, const std::string& lenText, int valExpr);
            struct CellFacts {
                std::unordered_map<std::string, int> prov;
                std::unordered_map<std::string, long long> len;
                std::unordered_map<std::string, long long> slen;
                std::unordered_set<std::string> freshZero;
            };
            CellFacts snapFacts() const;
            void restoreFacts(const CellFacts& f);
            static void mergeFactMaps(auto& a, const auto& b);
            // 分支汇合：两侧一致才保留（与编译期长度的汇合纪律一致）
            CellFacts mergeFacts(CellFacts a, const CellFacts& b);
            // TCO（尾位置自递归转回边循环）：tcoLabel 非空当且仅当当前函数已在 beginFunc 备回边头（纯标量原生 ABI）；
            // stmtTailCtx/tailCallRootExpr 由 emitStmtRange 逐句设置并在嵌套区间存恢复，调用点门见 emitCallT（CodegenCallEmit.cpp）
            std::string tcoLabel;
            std::vector<int> tcoZeroSlots;
            CellFacts tcoEntryFacts;
            FlatPiecesState tcoEntryFp;
            std::unordered_map<std::string, std::string> tcoEntryTag, tcoEntryPayload;
            std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> tcoEntryTuple;
            bool stmtTailCtx = false;
            int tailCallRootExpr = -1;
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
            static bool isPlainNativeType(const std::string& name);
            static std::string stripCopySuffix(std::string sym);
            static std::string shapeSigOf(const TupleShape& sh);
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
            std::vector<char> stmtDone;
            int litGlobalCtr = 0;
            void emitStmtRange(int b, int e, bool tail = false);
            void emitPrintRegTagRun(const std::string& key, int count);  // 寄存器 tag 连打分派：tag 只判一次，各选项块内连打 count 遍（单次 print 走 PrintStmt 同形分派）
            void emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline = false);  // i64 十进制：寄存器打包直发（见 emitDecimalPacked）
            void emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline);
            void emitDecimalSmall(const std::string& iv, const std::string& wty, long long bound, const std::string& Lexit, bool withNewline);
            void computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound, std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut);  // 小整数拆位计算段（两/四位数打包+位数）
            struct FusionAct { int type = 9; int idx = -1; };  // 融合步骤：0=print(stmt) 1=中间语句(stmt) 2=中间变量赋值(var) 9=断点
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
