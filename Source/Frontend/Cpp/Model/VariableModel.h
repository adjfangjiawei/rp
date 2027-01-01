#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Diag.h"

// 变量声明/赋值记录（#20）：Parser 按出现顺序登记进 ParsedFile.variables。
// 跨文件绑定判定（块变量/真全局/局部/专有）在 Variables.cpp 回填 binding 系列字段；
// IR 生成在 Codegen.cpp，接口记录在 Interface.cpp（v12：ImportBind 形态与 shared/导入标志）。
namespace rp::modules {

    // 语句形态（Parser 按记号形态分类，Variables.cpp 按所在层解释）：
    // DeclSemi `a;`；ColonEq `a:=v`；Assign `a=v`；
    // GlobalSemi `global a`；GlobalAssign `global a=v`（colonEq 记是否带 :=）；
    // ExternDecl `extern a`；ExternAssign `extern a=v`（同上）；
    // ImportBind import 绑入语句（[↑][global[shared]] import … [as 名]，lhsParts 为源路径，
    // name 为绑定名占位，effectiveName 由 Variables 分类时算出）。
    enum class VarForm : uint8_t { DeclSemi = 0, ColonEq = 1, Assign = 2, GlobalSemi = 3, GlobalAssign = 4, ExternDecl = 5, ExternAssign = 6, ImportBind = 7 };

    // 右值形态：无值（声明语句）/字面量 true/false/none/变量名引用（点分路径）/基本字面量。
    enum class VarValueKind : uint8_t { ImplicitNone = 0, TrueLit = 1, FalseLit = 2, NoneLit = 3, Ref = 4, BasicLit = 5, Expr = 6 };

    // 基本字面量的种类（第 2 篇子集）：整数/浮点存规范值，字符串/字节存解码后的字节串。
    // basicType 存静态类型名（int-64、hex-float-64、string 等），供接口与内容哈希使用。
    enum class BasicKind : uint8_t { None = 0, Bool = 1, Int = 2, Float = 3, String = 4, Bytes = 5 };

    // 绑定归属（Variables.cpp 解析后回填）：BlockGlobal 模块代码块全局变量、
    // TrueGlobal 真全局变量、Local 函数局部变量、PrivateGlobal 函数专有变量（global）。
    enum class VarBinding : uint8_t { Unresolved = 0, BlockGlobal = 1, TrueGlobal = 2, Local = 3, PrivateGlobal = 4, Param = 5, LoopLocal = 6, InitLocal = 7, LiteralGlobal = 8 };  // LiteralGlobal: address(getaddress(字面量)) 绑定的字面量格（静态池格直绑，永不逃逸）

    struct VarStmt {
        int enclosingFunc = -1;              // 直接所在函数下标（-1 = 块顶层）
        std::string segment;                 // 所在模块段落全名（空 = 文件顶层段）
        int blockId = 0;                     // 所在模块代码块实例号（本文件内，Parser 分配）
        std::string name;                    // 简单名（点分写入时为末段名）
        std::vector<std::string> lhsParts;   // 完整左值路径（长度 1 = 简单名）
        VarForm form = VarForm::DeclSemi;
        bool exported = false;               // ↑ 标记（块顶层声明时生效）
        bool colonEq = false;                // global/extern 赋值是否带 :=
        bool shared = false;                 // global shared（仅 global 后、段落顶层）；:= 只提供 shared 语义不自带 global
        bool importGlobal = false;           // ImportBind 的 global 前缀（shared 时同为 true）
        bool heap = false;                   // 左侧 * 声明的堆变量（裸 *、unique *、unsafe *、weak * 共用；shared 不表示堆）
        bool addrBind = false;               // address(...) 绑定声明（Variables 分析回填）
        int addrTargetExpr = -1;             // getaddress 目标表达式下标（同文件 exprs；addrBind 时有效）
        bool addrAliased = false;          // 别名绑定命中：格直指目标格，初始化不写（Variables 拦截置位）
        bool addrDeadInit = false;         // 初值从未被观察即被整体覆盖：不触发逃逸拷贝（Variables 死活分析回填）
        bool addrPoolBind = false;         // 初值只读不改（读后可被整体覆盖）：字面量包装直绑池格、不逃逸（Variables 死活分析回填）
        bool addrEscaped = false;          // 转换临时格初值被就地改/经用户调用：语义独立成自身格（直接字面量绑定不受此限、恒直绑池格；转换临时格源格不被重读时可降后验直绑，见 analyzeAddrVar）（Variables 死活分析回填）
        bool litPoolBind = false;          // 普通字符串字面量初始化变量直绑字面量池格（全部赋值同字面量、赋值非条件执行、修改无可见效果且从未被调用/取址/捕获）（Variables analyzeLitPoolBind 回填）
        std::string litPoolCell;           // litPoolBind 时的池格 cellName（LITM 前缀拼池符号）
        bool cellTerminator = false;       // ExprCheck 标：该格有一读点长度不唯一但最大已知，格需末尾 \0 槽（第 8 篇逐例判定）
        std::vector<std::string> taggedAlts;  // ExprCheck PerfEval 标：该格走来源 tag 表示（字面量下标序；空 = 非 tag 格）
        bool unique = false;                 // unique *名 声明（第 4 篇移动语义标记）
        bool unsafe = false;                 // unsafe *名 声明（第 8 篇手动管理标记）
        bool weak = false;                   // weak *名 弱引用声明（第 8 篇）
        bool clearValue = false;             // Expr 且 exprIndex<0：a=; 清空（类型 none）
        bool nameImplicit = false;           // ImportBind 绑定名未显式写出（as/= 均无），按源路径推导
        VarValueKind valueKind = VarValueKind::ImplicitNone;
        std::vector<std::string> valueParts; // Ref 时的点分路径
        BasicKind basicKind = BasicKind::None; // BasicLit 时的字面量种类
        std::string basicType = "none";        // BasicLit 时的静态类型名
        std::string intText;                   // Int 时的规范十进制整数文字（可负，至多 128 位）
        double floatValue = 0.0;               // Float 时的数值
        bool boolValue = false;                // Bool 时的数值
        std::string textValue;                 // String/Bytes 时解码后的字节串
        int exprIndex = -1;                    // Expr 时表达式池下标（ParsedFile.exprs）
        Location location;
        // ---- 解析回填（Variables.cpp，只在内存，接口不落盘此组字段）----
        VarBinding binding = VarBinding::Unresolved;        // 左值归属
        std::string cellScope;                              // Block/True 单元作用域键（段落全名；文件顶层为内部键）
        int cellFile = -1;                                  // 单元所有者文件号
        int cellBlock = -1;                                 // BlockGlobal 时的块实例号
        VarBinding valueBinding = VarBinding::Unresolved;   // 右值引用归属
        std::string valueScope;
        int valueCellFile = -1;
        int valueCellBlock = -1;
        std::string cellName;                // 单元符号用的名字（导入别名时与 name 不同，默认回填为 name）
        std::string valueCellName;
        int importRec = -1;                  // 绑到导入源单元的记录下标（Variables 导入表，第二遍回填 cellFile 等）
        int valueImportRec = -1;
        long long knownStrLen = -1;          // Ref/BasicLit 取值编译期已知长度（-1 = 未知；代码生成原生落格用，ExprCheck 回填）
        long long strMaxLen = -1;            // 该赋值最大长度（唯一长未知、最大长已知时按最大宽定格用，ExprCheck 回填）
        long long repBase = -1;              // 右值虚重复溯源：基底长（-1 = 非虚重复右值；ExprCheck 回填）
        long long repFactor = -1;            // 静态总份数（repRuntime 时无效）
        bool repRuntime = false;             // 总份数含运行期次数
        int slot = -1;                       // Local/Param/LoopLocal/InitLocal 时语句格槽号（绑定期分配，Codegen 用）
        int ownerFunc = -1;                  // Local 系：槽的属主函数下标（-1 = enclosingFunc 同层兜底；捕获写外层时为属主）
        int valueSlot = -1;                  // valueBinding 为 Local 系时的来源槽号
        int valueOwnerFunc = -1;             // valueBinding 为 Local 系时的来源槽属主函数下标（-1 = 同层兜底）
        // 函数值赋值（VariablesResolver 回填右值直指函数时成立；FuncAddrAnalyzer 据此收集槽位候选）：
        int funcValueFile = -1;              // 右值函数名解析到的函数（文件号）
        int funcValueFunc = -1;              // 右值函数下标
        // 函数值槽位形态（FuncAddrAnalyzer 按格回填到该格全部记录）：常量化目标或存储形态（同 FuncParam 口径）
        bool funcSlotValue = false;
        int funcSlotConstFile = -1;
        int funcSlotConstFunc = -1;
        bool funcSlotStored = false;
        std::vector<std::pair<int, int>> funcSlotCands;
    };

}  // namespace rp::modules
