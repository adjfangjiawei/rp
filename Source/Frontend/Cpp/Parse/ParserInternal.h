#pragma once

// Parser 类声明（原与定义同处 Parser.cpp 的匿名命名空间）：定义按职责拆在
// Parser.cpp（核心）、ParserStmt.cpp、ParserExpr.cpp、ParserValue.cpp、ParserModule.cpp。

#include "Parser.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace rp::modules {
    namespace detail {

        // ---------------- 语法分析（import/module 声明 + 无参函数扫描 + 变量扫描） ----------------
        // 本解析器实现 import/unimport/module 声明及其导出标记，并按 #18 识别无参函数
        // 定义（顶层/段落顶层/函数体内嵌套）与无参调用成句形态、登记进 ParsedFile；
        // 按 #20 另扫描变量声明/赋值语句（块顶层与函数体内，见变量小节）；函数体内其余
        // 内容只按括号配对扫描、不判定。带参形态不登记（未定义行为）。
        // 结构体、枚举等声明仍不在此处理（顶层出现即拒绝）。

        class Parser {
      public:
        Parser(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& fileDisplay);

        // 当前语句整段文本（同行；块未闭合时可跨行），供无法解析时的整段报错引用
        std::string stmtSegmentText() const;

        void parse();

      private:
        static constexpr size_t npos = (size_t)-1;
        const std::vector<Token>& tokens;
        ParsedFile& out;
        NamedRegistry& named;
        const std::string* fileDisplay;  // 整文件同一显示名（原每 token 的 file 指针收敛于此）
        std::map<std::string, size_t> topDeclared;  // 顶层 module 名 -> out.declared 下标（重复顶层声明复用同一记录）
        // （父声明下标，子段名）-> 该父 children 向量中的位置：解析期按名定位重开的子块，
        // 免 children 向量线性找（宽父声明万级子项时退化平方）；收尾排序后即弃。
        struct ChildPosKey {
            size_t parent;
            std::string name;
            bool operator==(const ChildPosKey& o) const { return parent == o.parent && name == o.name; }
        };
        struct ChildPosKeyHash {
            size_t operator()(const ChildPosKey& k) const {
                return std::hash<size_t>{}(k.parent * 1315423911u) ^ std::hash<std::string>{}(k.name);
            }
        };
        std::unordered_map<ChildPosKey, size_t, ChildPosKeyHash> childPos;
        // 显式嵌套栈（堆上）：每层只存本段名与全名长度，不存全名字符串，避免递归深度
        // 溢出与 O(深度^2) 的栈内全名副本；全名在登记时由各层段名临时拼出。
        struct Frame {
            std::string segment;
            size_t declared = npos;
            int nodeIndex = -1;         // 登记表节点下标（-1 为文件根）
            bool sectionPublic = false;
            size_t fullLength = 0;  // 本层全名长度，供回退时截断 currentFull
            int blockId = 0;        // 本块实例号（#20：每出现一次 module 块递增，文件顶层为 0）
        };
        int nextBlockId = 1;
        std::vector<Frame> stack;
        std::string currentFull;  // 当前嵌套链的全名：下行 append 段名、上行 resize 回退，避免每层重拼祖先链
        size_t pos = 0;

        // token 访问器热点内联（每语句数十次 peek/isWord/isSymbol 跨 TU 调用开销显著）：
        // 语义与原 Parser.cpp 定义逐字一致（isSymbol/isWord 原同一偏移 peek 两次，现取引用一次）
        const Token& peek(size_t k = 0) const { return tokens[std::min(pos + k, tokens.size() - 1)]; }
        Token take() { return tokens[pos++]; }
        bool isSymbol(const char* s, size_t k = 0) const { const Token& t = peek(k); return t.kind == Token::Symbol && t.text == s; }
        bool isWord(const char* s, size_t k = 0) const { const Token& t = peek(k); return t.kind == Token::Word && t.text == s; }
        // Token 只存行列(视图): 需要落盘的 Location 在此物化拷贝显示名
        Location locOf(const Token& token) const;
        [[noreturn]] void fail(const Location& at, const std::string& message) const;
        void expectSymbol(const char* s);

        // ------- 无参函数扫描（#18） -------
        // 保留字不能作函数名/裸调用名（02 篇保留字，另加位置关键字 module/as/unimport）。
        static bool isReservedName(std::string_view text);
        bool isNameAt(size_t k) const;
        // 语句边界（函数体扫描）：前 token 为 { ; , } 或与本 token 不在同一行
        bool atStatementBoundary(size_t at) const;
        // 同名判定键：嵌套作用域只看 (外层,名)，顶层看 (段落,名)，与旧线性扫描条件逐项一致。
        static std::string funcKey(const std::string& name, const std::string& segment, int parent);
        std::unordered_map<std::string, int> funcIndex;  // >=64 定义后启用（小文件线性扫免哈希开销）
        bool funcIndexReady = false;
        int registerFunction(const std::string& name, const std::string& segment, int parent, bool exported, const Location& loc, int blockId,
                             const std::vector<FuncParam>& params = {});
        // 带括号无参调用（顶层口径）：[模块.]名字()（左括号紧挨名字、括号内为空）
        bool scanParenCall(int enclosingFunc);
        // 省括号裸名调用（顶层口径）：名字处于语句边界、其后不是构成其它形态的 token
        bool scanBareCall(int enclosingFunc, bool needBoundary);
        // 顶层/段落顶层/函数体内定义起点：[↑]名字 [参数表] {（参数 = 名 ↓/↑[=默认式]，逗号分隔）
        bool functionDefStartV2() const;
        struct StmtCtx { bool allowDef = false; bool initMode = false; bool stopAtCase = false; };
        void parseFunctionDef();

        // ------- 变量声明/赋值扫描（#20） -------
        // 形态（第 17 篇）：[↑]名字; / 名字:=值 / 名字=值 / global 名字[;|=值|:=值] /
        // extern 名字[;|=值|:=值]（extern 只在函数体内，顶层由本小节拒绝）/ 点分写入 名字.名=值。
        // 值可写基本字面量、字面量转换（含 true/false/none）与变量名（点分路径）。右值后可选一个 ';'。
        // 归属（块变量/真全局/局部/专有）不在此判，登记后由 Variables.cpp 按处理序回填。
        bool varPatternAt(size_t off) const;
        // ------- 基本字面量与字面量转换（第 2 篇子集） -------
        // 本阶段只处理变量值里的字面量与字面量转换：整数（十/十六/二进制/任意进制，至多
        // 128 位存储）、浮点、字符串、字节、布尔、none，以及它们的字面量转换。引用赋值
        // 仍按 #20 绑定回填；表达式运算与引用类型集合判定不在本小节。
        struct BasicValue {
            BasicKind kind = BasicKind::None;
            std::string type = "none";
            std::string intText;
            double floatValue = 0.0;
            bool boolValue = false;
            std::string text;
        };
        struct NumericType {
            bool isFloat = false;
            int base = 10;
            int width = 64;
            bool arbitrary = false;
            std::string canonical;
        };

        static int digitValue(char c);
        static std::vector<std::string> splitDash(std::string_view s);
        static bool parseDecimalInt(std::string_view s, int& out);
        static std::string i128ToString(__int128 v);
        static bool parseI128Text(const std::string& s, __int128& out);
        static bool fitsIntWidth(__int128 v, const NumericType& ti);
        static std::string formatDouble(double v);
        static bool decodeFirstCodepoint(std::string_view s, uint32_t& cp, size_t& len);
        static bool validUtf8(std::string_view s, size_t* countOut = nullptr);
        static std::string encodeUtf8(uint32_t cp);
        static BasicValue makeIntValue(__int128 v, const std::string& type);
        static BasicValue makeFloatValue(double v, const std::string& type);
        static BasicValue makeStringValue(const std::string& text);
        static BasicValue makeBytesValue(const std::string& text);

        std::optional<NumericType> parseNumericType(std::string_view name) const;

        BasicValue parseBaseNumber(std::string_view digits, int base, const std::string& intPrefix,
                                   const std::string& floatType, const Location& loc, bool neg);

        BasicValue parseBasicNumberText(std::string_view raw, const Location& loc, bool neg);

        std::string decodeStringToken(const Token& token);

        BasicValue negateBasicValue(const BasicValue& v, const Location& loc);

        BasicValue parseNumericText(const std::string& text, const Location& loc);

        BasicValue convertToNumeric(const BasicValue& arg, const NumericType& ti, const Location& loc);

        bool isConversionStart() const;

        BasicValue parseConversionCall();
        std::optional<BasicValue> parseBasicPrimary();


        // ------- 表达式层（第 1、2、6 篇） -------
        int stmtFunc_ = -1;  // 当前语句解析所在函数（-1 = 段落顶层/文件顶层），表达式上下文用
        int exprNest_ = 0;   // parseExpression 下降递归层数（括号/调用/索引/一元嵌套）
        std::vector<int> exprDepth_;  // 与 out.exprs 平行：每表达式子树深度（mkExpr 时按子节点算）
        std::vector<std::pair<std::string, std::vector<std::string>>> importAliases_;  // 解析期 import 别名表（from 语法展开用）
        std::string ctxSeg() const;
        int ctxBlock() const;
        int mkExpr(Expr&& e);
        int mkLiteral(const BasicValue& v, const Location& at);
        // 箭头运行 token 的箭头串（全由 ↑/↓ 码点组成的 Symbol 文本）；非运行返回空串
        static std::string arrowRunText(std::string_view t);
        static int countArrowChar(const std::string& run, char ty);
        bool isArrowRunAt(size_t k) const;
        // 绝对下标访问（扫描函数用；peek/isSymbol 是相对 pos 的偏移，勿混用）
        const Token& tokAt(size_t i) const;
        bool symAt(size_t i, const char* t) const;
        bool nameAtAbs(size_t i) const;
        bool arrowRunAtAbs(size_t i) const;
        // 语句起始词（表达式右值/操作数不能以它开头）：print/if/while/switch/json/global/…
        bool isStmtStarterWord(std::string_view w) const;
        bool canStartExprAt(size_t k) const;
        // 从 pos 起扫描一个「单位」（主表达式 + []/./移位后缀，但不含 ↑↓ 箭头链）的结束下标；
        // 扫不完整返回 npos。用于箭头链的「操作数是否被后续箭头截断」判定。
        size_t scanUnitEnd(size_t p) const;
        bool unitFollowedByArrow(size_t p) const;
        struct ExprOpts {
            bool condArrows = false;   // if 条件中单个 →/← 是比较（> 与 <）
            bool eqIsCompare = true;   // 单个 = 是相等比较（条件）；句子层为 false（赋值在外层判）
            bool rangeArrows = false;  // while 条件里单个 →/← 是范围方向符，箭头链不得吃
            bool noArrowTail = false;  // 参数默认式在方向箭头前：结尾的 ↓/↑ 是方向符，不得作移位链吃掉
        };
        int parseExpression(const ExprOpts& opts);
        int parseOrLevel(const ExprOpts& opts);
        int parseAndLevel(const ExprOpts& opts);
        // == / != 一层（低于关系层）；单 = 在 eqIsCompare 时同 ==（条件中）
        int parseEqLevel(const ExprOpts& opts);
        // < <= > >= 与（条件中）→← 连续比较链：每一对都要同类型
        int parseRelLevel(const ExprOpts& opts);
        int parseAddLevel(const ExprOpts& opts);
        // * / // % 与 /↑（整除）、*↑（乘方，见 parsePowLevel）
        int parseMulLevel(const ExprOpts& opts);
        int parseUnaryLevel(const ExprOpts& opts);
        // **（与 *↑）右结合，且先于取负：-2**2 = -(2**2)
        int parsePowLevel(const ExprOpts& opts);
        int parsePostfixPrimary(const ExprOpts& opts);
        // 实参括号：peek 在 '('（已确认紧挨）；具名实参 名=表达式
        std::pair<std::vector<int>, std::vector<std::string>> parseCallArgs();
        int parsePrimaryCore(const ExprOpts& opts);
        // 形式名字表达式（variable(…) 内、赋值左值）：名字 + 紧挨的 ↑ 段链，展开为单个_variable 名；
        // 其后可带 [] 下标与 .名步（a↑b["x"]）。返回 Name（fromVariable）或上层 Index 节点。
        int parseFormalNameExpr();
        // 后缀链：[]、.名、移位（←←/→→/←←←/→→→）、↑↓ 箭头链（arrows=true 时）
        int parsePostfixTail(int node, bool arrows, bool rangeArrows = false);

        void assignBasicValue(VarStmt& stmt, const BasicValue& v);

        // 值是字面量/字面量转换/引用且紧跟语句尾时走旧字面量通道（错误文案与旧行为一致）；
        // 其余是一般表达式层（Expr 形态）。
        bool stmtEndAt(size_t k) const;
        bool isConversionStartAt(size_t p) const;
        size_t basicLiteralSpanEnd(size_t p) const;
        bool valueLooksBasic() const;
        void parseVarValue(VarStmt& stmt);
        void parseVarStmt(int enclosingFunc, bool exportedFlag);

        void checkNotDoc02Reserved(const std::string& name, const Location& at, const char* what) const;
        bool inStmtCtx_ = false;  // 正在语句列表内解析（函数体/if/while/init/switch 体）
        void appendVarDeclStmt(int varIndex);

        bool parenCallAhead() const;
        int pushStmtPlaceholder(StmtKind kind, const Location& at);
        int mkStmt(StmtKind kind, const Location& at, int expr);
        // 条件头扫描：返回首个深度 0 的 ';'（初始化分隔）或 '{' 的下标与「; 是否存在」
        std::pair<size_t, bool> scanHeaderSep() const;
        bool switchFall_ = false;  // switch 体内的单独 ↓（继续下一个 case）标记
        void parseStmtList(const StmtCtx& cx);
        void parseOneStmt(const StmtCtx& cx);
        void parseInitStmtList();
        void parseIfStmt();
        void parseIfHead(int si);
        void parseElseRest(int si);
        void parseWhileStmt();
        void parseForeverStmt();
        void parseSwitchStmt();
        void parseUniqueStmt();
        // unsafe *名[=值|;]：堆变量手动管理声明（第 8 篇）
        void parseUnsafeStmt();
        // weak *名=已有堆变量：弱引用声明（第 8 篇）
        void parseWeakStmt();
        // *名[=值|;]：裸 * 默认堆变量声明（是否堆变量只看左侧 *，shared 不参与）
        void parseStarStmt();
        bool isLvalueExprIdx(int ei) const;
        // 赋值右值：; / } / 换行 / 语句起始词处结束（清空）；否则一般表达式
        int parseAssignRhs();
        // 形式左值试解析：紧挨 ↑ 链展开名 + 下标步后是单 = 时返回目标表达式下标（'=' 不消费），
        // 否则还原位置返回 -1
        int tryFormalAssignTarget();
        void parseBareExprStmt(bool initMode);
        bool isUserCallExpr(const Expr& e) const;
        // 收尾：从语句与变量记录可达的表达式中，把用户函数调用登记为 CallSite（内建/转换跳过，检查层处理）；
        // 裸名 ExprStmt 额外登记省括号无参调用候选
        void recordCallsReachable();

        // ------- 各声明 -------
        bool isImportStart() const;
        // 带前缀的 import 起点：[↑] [global [shared]] import（前缀链须同行相邻；name=import 形态不带前缀）。
        // ↑ 单独成行仍是段落导出开关（不在此命中，归主循环处理）。
        bool importStartAt(size_t off) const;
        bool isUnimportStart() const;
        bool isModuleDeclStart() const;

        // 引号路径内容反转义: \" 与 \\ 还原为字符本身, 其余反斜杠原样保留(路径分隔归一化由文件系统层负责)
        static std::string unquotePath(std::string_view raw);

        void parseImport(int enclosingFunc);

        void parseUnimport();

        // 深嵌套优化：父模块记录下标与父模块对象指针随显式栈下传，子记录查询只看
        // 父记录的 children（下标存在 DeclaredChild 里），不再线性扫 out.declared——
        // 旧实现每层全表扫描且全名串随深度变长比较，总代价约 O(深度^3)（万层即卡死），
        // 且递归下降在万层量级会栈溢出，故嵌套改堆上显式栈迭代。
        Frame startModule(bool exported);

        };
    }  // namespace detail
}  // namespace rp::modules
