#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Diag.h"
#include "VariableModel.h"

// 表达式层记录（第 1、2、4、6 篇）：表达式 AST、语句池。
// Parser 登记进 ParsedFile.exprs/stmts；绑定回填在 Variables.cpp（名字归属、作用域），
// 类型检查在 ExprCheck.cpp（类型集成员对、守卫收窄），IR 生成在 Codegen.cpp。
// 含表达式层记录的文件不写模块接口、逐次重解析（见 ModuleSystem.cpp）。
namespace rp::modules {

    enum class ExprKind : uint8_t {
        Literal = 0,     // 基本字面量（值字段复用 VarStmt 字面量组）
        Name = 1,        // 点分路径（parts）
        Index = 2,       // 下标：a=基、b=下标（[] 或 .名字以外的 [..] 形态）
        DotIndex = 3,    // a.名字：a=基、parts=[名字]（对象/模块成员的点取，检查期区分）
        Unary = 4,       // 一元：op + a（取负/!）
        Binary = 5,      // 二元：op + a/b（b=-1 为无右操作数形态）
        Compare = 6,     // 连续比较链：args 操作数、ops 相邻比较（逐对查）
        ArrowChain = 7,  // ↑/↓ 箭头链：args 为各段下标（每段 ArrowSeg）
        ArrowSeg = 8,    // 一段箭头：a=左、b=右操作数（-1 无）、arrowRun 为箭头串（如 "↓↑↑"）
        Call = 9,        // 调用：parts 点分名、args 实参（内建/转换/用户函数由检查区分）
        Assign = 10,     // 赋值：a=目标、b=值（b=-1 为 a=; 清空）
        Tuple = 11       // 元组：args 为元素（@…@、←→/→← 链、多输出调用结果在运行期）
    };

    enum class BinOp : uint8_t {
        Add = 0, Sub = 1, Mul = 2, DivReal = 3, DivInt = 4, Mod = 5, Pow = 6,
        ShiftL = 7, ShiftR = 8,                    // ←← / →→（b 为位数表达式，-1 为默认 1 位）
        Append = 9, RemoveFirst = 10,              // ←←←（追加）/ →→→（移除首个，b=-1 为移除末尾）
        And = 11, Or = 12
    };

    enum class UnOp : uint8_t { Neg = 0, Not = 1 };

    enum class CmpOp : uint8_t { Eq = 0, Ne = 1, Lt = 2, Gt = 3, Le = 4, Ge = 5 };

    struct Expr {
        ExprKind kind = ExprKind::Literal;
        Location location;
        // ---- Literal 载荷（与 VarStmt 字面量组同形）----
        BasicKind basicKind = BasicKind::None;
        std::string basicType = "none";
        std::string intText;
        double floatValue = 0.0;
        bool boolValue = false;
        std::string textValue;
        // ---- Name / Call ----
        std::vector<std::string> parts;
        bool pathStringArg = false;  // Call 的末段 parts 是字符串字面量解码内容（A.str("x") 形态）
        bool fromVariable = false;   // Name 来自 variable(…)：按形式名字整体绑变量
        std::vector<int> args;       // Call 实参 / Compare 操作数 / Tuple 元素 / ArrowChain 段
        std::vector<std::string> argNames;  // Call 具名实参名（与 args 平行，"" 为位置实参）
        std::vector<uint8_t> ops;    // Compare 相邻比较（CmpOp）
        int a = -1;                  // Unary 操作数 / Binary 左 / Index 基 / Assign 目标 / DotIndex 基 / ArrowSeg 左
        int b = -1;                  // Binary 右 / Index 下标 / Assign 值 / ArrowSeg 右操作数
        uint8_t op = 0;              // Binary: BinOp / Unary: UnOp
        std::string arrowRun;        // ArrowSeg 的箭头串（UTF-8 的 ↑/↓ 序列）
        // ---- 解析上下文（绑定与检查定位用）----
        std::string seg;             // 所在段落全名（语义同 VarStmt.segment）
        int blockId = 0;
        int encFunc = -1;            // 直接所在函数下标（-1 = 段落顶层/文件顶层）
        // ---- 绑定回填（Variables.cpp，只在内存）----
        VarBinding bindKind = VarBinding::Unresolved;
        std::string bindScope;       // Block/True 单元作用域键；Local/Param 时为函数键
        int bindFile = -1;
        int bindBlock = -1;
        std::string bindCellName;
        int bindRec = -1;            // 导入绑定记录（第二遍回填 bindFile/bindBlock/bindCellName）
        int bindParam = -1;          // Param 时的参数下标
        int bindOwnerFunc = -1;      // Local 系：槽的属主函数下标（-1 = 按 encFunc 同层兜底；捕获时为外层函数）
        bool bindModule = false;     // 绑到模块值占位格（如 type(M) 的 M、多段路径的首段模块）
        bool bindFuncOnly = false;   // 只有函数没有同名变量（值位置读报错 函数不能作值）
        int funcRefFile = -1;        // bindFuncOnly 时解析到的函数（文件号，VariablesResolver 回填）
        int funcRefFunc = -1;        // bindFuncOnly 时解析到的函数下标
        bool funcValue = false;      // FuncAddrAnalyzer 标：该名字读是合法函数值位置（传参/赋函数值变量）
        int funcSlotConstFile = -1;  // funcValue 且来源为槽位（参数/变量）时该槽的常量化目标（FuncAddrAnalyzer 回填）
        int funcSlotConstFunc = -1;
        bool funcSlotStored = false; // funcValue 来源槽位走存储形态（值在格内是跳转地址）
        // ---- 检查回填（ExprCheck.cpp，只在内存）----
        std::vector<std::string> typeSet;  // 静态类型集（排序去重后的类型名）
        bool dead = false;           // 所在 if 分支编译期可决定且未被检查（typeSet 空；CodegenKinds 跳过空 typeSet 的判坏）
        long long strLen = -1;
        long long repBase = -1;           // 虚拟重复基底长（-1 = 非虚拟值；假变长规范，ExprCheck 回填）
        long long repFactor = -1;         // 虚拟重复静态总份数（repRuntime 时 -1）
        bool repRuntime = false;          // 总份数含运行期次数快照
        int repCountParam = -1;           // 运行期次数来源形参下标（return 传播用，ExprCheck 回填）
        // 编译期已知字符串长度（-1 = 未知；栈上/静态字符串格不存运行时长度，读出长度须由此算出，第 8 篇）
        long long strMaxLen = -1;          // 编译期已知最大字符串长度（-1 = 未知；唯一长未知时按最大宽定格，ExprCheck 回填）
        std::vector<long long> strElemLens;  // 元组值各元素编译期已知长度（-1 = 未知，与元素序对齐）
        struct PairInfo {
            std::string typeA;
            std::string typeB;       // 无右操作数时为空
            std::string resultType;  // 该成员对（含各步）的结果类型名
            bool operator==(const PairInfo&) const = default;
        };
        std::vector<PairInfo> pairs; // Binary/Compare/ArrowSeg 通过的成员对（代码生成逐对分派）
        int callSite = -1;           // Call 在 ParsedFile.calls 中的下标（用户函数调用时）
        std::vector<int> callArgParams;  // 实参 -> 输入参数下标（与 args 平行；缺省参数不在内）
        bool foldedBasic = false;    // Call 是字面量转换且已折叠：字面量字段即结果
        std::vector<int> rangeEnds;  // WhileStmt 用不到 Expr；保留（Compare 链的端点在 args）
        bool movedFrom = false;      // unique 实参调用后源格清 none（代码生成在调用后写）
    };

    enum class StmtKind : uint8_t {
        ExprStmt = 0,      // 裸表达式语句（含赋值/调用/箭头链，单独成句只有箭头与赋值有效）
        PrintStmt = 1,     // print 表达式
        IfStmt = 2,        // if/else 链：cond + then；else 为 elseBegin..elseEnd（首句可为嵌套 If）
        WhileStmt = 3,     // while：cond 或范围（rangeVar 非空）
        VarDeclStmt = 4,   // 变量声明/赋值语句（varIndex 指向 ParsedFile.variables）
        UniqueStmt = 5,    // unique *名 声明（varIndex 指向变量记录，unique 标记在 VarStmt）
        BindStmt = 6,      // 表达式 bind 名（doc09，本阶段仅解析并按检查报错）
        SwitchStmt = 7,    // switch 操作数 {case …}
        DestructureStmt = 8,  // 表达式 → @名,名@：多输出/元组解构到变量
        ReturnStmt = 9,     // 函数体内单独 ↑：按函数头输出直接返回（早退）
        DeleteStmt = 10     // delete 名：释放名（deleteName）的堆指针并置 none（第 8 篇）
    };

    struct SwitchCase {
        std::vector<int> exprs;      // 候选表达式（||/单 | 分隔的多个）
        int begin = -1, end = -1;    // 语句体区间（stmts 下标）
        bool fallthrough = false;    // 体内出现单独 ↓ 行（继续执行下一个 case）
    };

    struct InitShadowInfo {
        std::string name;
        // 外层变量引用（拷贝入用）；外层不存在时 bindKind=Unresolved，拷贝入 none
        VarBinding outerKind = VarBinding::Unresolved;
        std::string outerScope;
        int outerFile = -1;
        int outerBlock = -1;
        std::string outerCellName;
        int outerRec = -1;
        int outerOwnerFunc = -1;    // 本地类外层来源的属主函数下标（-1 = 同层兜底，捕获时为外层函数）
        std::string shadowCellName;  // 影子格符号名（本语句私有）
        int shadowRec = -1;
    };

    struct Stmt {
        StmtKind kind = StmtKind::ExprStmt;
        Location location;
        std::string segment;
        int blockId = 0;
        int enclosingFunc = -1;
        int expr = -1;                       // Expr/Print/Bind/Destructure 根；Switch 操作数
        int cond = -1;                       // If/While 条件表达式
        int initBegin = -1, initEnd = -1;    // if/while 初始化语句区间 [begin,end)
        int thenBegin = -1, thenEnd = -1;    // If 两支 / While 体 / Switch 不用
        int elseBegin = -1, elseEnd = -1;    // If 的 else 链（嵌套 IfStmt 或普通语句）
        std::string rangeVar;                // While 范围循环变量名（空 = 普通条件）
        int rangeVarExpr = -1;               // 范围变量的 Name 表达式下标（绑定回填用）
        std::vector<int> rangeEnds;          // While 范围端点表达式
        std::vector<char> rangeDirs;         // 每段方向：'→'（正）/'←'（自右端起）
        std::vector<SwitchCase> cases;       // Switch 的 case（顺序即书写序）
        int varIndex = -1;                   // VarDeclStmt/UniqueStmt 的变量记录下标
        std::string bindName;                // BindStmt 目标名
        std::string deleteName;              // DeleteStmt 目标名
        std::vector<int> destructureNames;   // DestructureStmt 的目标 Name 表达式下标
        std::vector<std::string> introLocals;  // 循环体内首次出现的局部名（代码生成在语句首建格）
        std::vector<InitShadowInfo> initShadows;  // if/while 初始化影子变量（拷贝入清单）
        bool dead = false;                          // 编译期可决定死分支内的语句（ExprCheck 未检查，发射跳过）
    };

    // 语句子树跨度右端（不含）：语句表按深度优先扁平排列，直接子节点迭代靠它跳过 stmt i 的全部子树区间；
    // else-if 链的子树越过 elseEnd 伸向链内各环节的区间，须跟到链尾取最大值
    inline int stmtSpanEnd(const std::vector<Stmt>& stmts, int i) {
        int end = i + 1;
        int cur = i;
        for (;;) {
            const Stmt& s = stmts[(size_t)cur];
            if (s.initEnd > end) end = s.initEnd;
            if (s.thenEnd > end) end = s.thenEnd;
            if (s.elseEnd > end) end = s.elseEnd;
            for (const auto& c : s.cases)
                if (c.end > end) end = c.end;
            if (s.kind == StmtKind::IfStmt && s.elseBegin >= 0 && s.elseEnd == s.elseBegin + 1 &&
                s.elseBegin < (int)stmts.size() && stmts[(size_t)s.elseBegin].kind == StmtKind::IfStmt)
                cur = s.elseBegin;
            else
                break;
        }
        return end;
    }

    // while{}「循环一次」编码：WhileStmt 且 cond=-1 且无范围变量（普通 while 必有条件或范围端点）
    inline bool stmtIsOnce(const Stmt& s) {
        return s.kind == StmtKind::WhileStmt && s.cond < 0 && s.rangeVar.empty() && s.rangeEnds.empty();
    }

    // 函数参数（第 4 篇）：名字 参数…{ }，↓ 输入、↑ 输出，参数名后可写 =初始值。
    struct FuncParam {
        std::string name;
        bool output = false;       // ↑ 输出（false = ↓ 输入）
        bool hasDefault = false;
        int defaultExpr = -1;      // 表达式池下标（定义文件内）
        bool paramBorrowTerminated = false;  // ExprCheck PerfEval 回填：输入字符串参数可借终止符缓冲（只读打印类）
        long long paramBorrowMaxLen = -1;    // 借用统一最大内容长度（全部调用点实参最大）
        long long paramOwnMaxLen = -1;       // ExprCheck PerfEval 回填：物化参数自有格最大内容宽（写参/存入等，全部调用点实参最大）
        bool paramRepSnap = false;           // ExprCheck 回填：调用点实参含运行期虚重复，快照经描述符长度字段穿透（规范 3.2）
        long long paramRepBase = -1;         // 对应基底长（多调用点不一致置 -2）
        bool paramTagged = false;              // ExprCheck PerfEval 回填：参数走来源 tag 表示（只读、实参同组字面量来源）
        std::vector<std::string> paramTagAlts;  // Tagged 字面量序（按 tag 下标）
        // 函数值形态（FuncAddrAnalyzer 回填）：该参数只接收函数值时二选一——
        // 全部存活调用点传入同一确定函数 → 常量化（paramFuncConstFile/Func，全局不存跳转地址，
        // 体内经该参数的调用直达目标）；多个可能目标 → 真实存储（paramFuncStored + paramFuncCands，
        // 调用方把跳转地址写入该参数格，体内间接调用）。
        bool paramFuncValue = false;
        int paramFuncConstFile = -1;
        int paramFuncConstFunc = -1;
        bool paramFuncStored = false;
        std::vector<std::pair<int, int>> paramFuncCands;
        Location location;
    };

    // 第 2 篇保留字：类型名（各种进制/宽度连字符形态）与内建名。
    // 不能作变量名/函数名/模块名/参数名/别名（各位置检查文案不同，判定共一处）。
    inline bool isDoc02ReservedName(std::string_view name) {
        if (name == "len" || name == "str" || name == "type" || name == "number" || name == "bytes" ||
            name == "frombase" || name == "tobase" || name == "hex" || name == "bin" || name == "chr" ||
            name == "ord" || name == "random" || name == "print" || name == "double" || name == "bool" ||
            name == "getaddress" || name == "address" ||
            name == "variable") {
            return true;
        }
        // 类型名形态：[hex-|binary-|base-N-](int|bigint|float|bigfloat)[-N]
        std::string_view s = name;
        if (s.substr(0, 4) == "hex-" || s.substr(0, 7) == "binary-") {
            s.remove_prefix(s.substr(0, 4) == "hex-" ? 4 : 7);
        } else if (s.substr(0, 5) == "base-") {
            const size_t dash = s.find('-', 5);
            if (dash == std::string_view::npos) return false;
            const std::string_view num = s.substr(5, dash - 5);
            if (num.empty() || num.find_first_not_of("0123456789") != std::string_view::npos) return false;
            s.remove_prefix(dash + 1);
        }
        const auto eatWord = [&](std::string_view w) {
            if (s.substr(0, w.size()) == w) { s.remove_prefix(w.size()); return true; }
            return false;
        };
        if (!eatWord("bigint") && !eatWord("bigfloat") && !eatWord("int") && !eatWord("float")) return false;
        if (s.empty()) return true;
        if (s[0] != '-') return false;
        s.remove_prefix(1);
        return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
    }

    // 表达式位置的内建调用名（转换族 + 取值族；print 是语句不是调用，variable 单独处理）
    inline bool isExprBuiltinName(std::string_view name) {
        return name == "str" || name == "type" || name == "number" || name == "bytes" ||
               name == "len" || name == "chr" || name == "ord" || name == "hex" || name == "bin" ||
               name == "frombase" || name == "tobase" || name == "random" || name == "bool" ||
               name == "getaddress" || name == "address" ||
               name == "double";
    }
    // 可作转换目标的类型名调用（int-32(x) 等形态，含 double）
    inline bool isConversionCallName(std::string_view name, std::string& canonicalOut) {
        if (name == "double") { canonicalOut = "float-64"; return true; }
        std::string_view s = name;
        std::string prefix;
        if (s.substr(0, 4) == "hex-") { prefix = "hex-"; s.remove_prefix(4); }
        else if (s.substr(0, 7) == "binary-") { prefix = "binary-"; s.remove_prefix(7); }
        else if (s.substr(0, 5) == "base-") {
            const size_t dash = s.find('-', 5);
            if (dash != std::string_view::npos) { prefix = std::string(s.substr(0, dash + 1)); s.remove_prefix(dash + 1); }
        }
        const auto eatWord = [&](std::string_view w) {
            if (s.substr(0, w.size()) == w) { s.remove_prefix(w.size()); return true; }
            return false;
        };
        bool isInt = true;
        std::string kind;
        if (eatWord("bigint")) kind = "bigint";
        else if (eatWord("bigfloat")) { kind = "bigfloat"; isInt = false; }
        else if (eatWord("int")) kind = "int";
        else if (eatWord("float")) { kind = "float"; isInt = false; }
        else return false;
        if (s.empty()) return false;  // 泛称 int/float 不是转换（int(1) 报错 没有这个函数）
        if (s[0] != '-') return false;
        s.remove_prefix(1);
        if (s.empty() || s.find_first_not_of("0123456789") != std::string_view::npos) return false;
        canonicalOut = prefix + kind + "-" + std::string(s);
        (void)isInt;
        return true;
    }

}  // namespace rp::modules
