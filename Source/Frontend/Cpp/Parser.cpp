#include "Parser.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace rp::modules {

    namespace {

    // ---------------- 语法分析（import/module 声明 + 无参函数扫描 + 变量扫描） ----------------
    // 本解析器实现 import/unimport/module 声明及其导出标记，并按 #18 识别无参函数
    // 定义（顶层/段落顶层/函数体内嵌套）与无参调用成句形态、登记进 ParsedFile；
    // 按 #20 另扫描变量声明/赋值语句（块顶层与函数体内，见变量小节）；函数体内其余
    // 内容只按括号配对扫描、不判定。带参形态不登记（未定义行为）。
    // 结构体、枚举等声明仍不在此处理（顶层出现即拒绝）。

    class Parser {
      public:
        Parser(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& fileDisplay)
            : tokens(tokens), out(out), named(named), fileDisplay(&fileDisplay) {
            // 只对大文件预留：小文件逐个预留的容量会被 ParsedFile 长驻内存放大（chain 十万文件实测虚增百 MB）
            if (tokens.size() > 4096) {
                const size_t declReserve = tokens.size() / 4 + 16;
                out.declared.reserve(declReserve);
                out.childArena.reserve(declReserve);
                named.reserveForAdditional(declReserve);
                // 记录向量同窗口预留：大文件逐条 push_back 的增长搬移与元素数同量级
                // （VarStmt 数十万条时移动构造占解析尾部可见份额）；比例为粗估，宁少勿滥存常驻内存。
                out.variables.reserve(declReserve / 2);
                out.functions.reserve(declReserve / 4);
                out.calls.reserve(declReserve / 4);
                out.actions.reserve(declReserve / 8);
            }
        }

        void parse() {
            stack.push_back({"", npos, -1, false, 0});
            while (true) {
                if (peek().kind == Token::End) {
                    if (stack.size() > 1) fail(locOf(peek()), "应为 '}'");
                    break;
                }
                if (isSymbol("}")) {
                    if (stack.size() == 1) fail(locOf(peek()), "多余的 '}'");
                    ++pos;
                    stack.pop_back();
                    currentFull.resize(stack.back().fullLength);
                    continue;
                }
                if (importStartAt(0)) {
                    parseImport(-1);
                    continue;
                }
                if (isUnimportStart()) {
                    parseUnimport();
                    continue;
                }
                {
                    bool defExported = false;
                    if (functionDefStart(defExported)) {
                        parseTopFunction();
                        continue;
                    }
                }
                if (varPatternAt(0)) {
                    parseVarStmt(-1, stack.back().sectionPublic);
                    continue;
                }
                bool exported = stack.back().sectionPublic;
                if (isSymbol("↑")) {
                    const Token& next = peek(1);
                    if (next.kind == Token::End || next.line != peek().line || next.text == "}") {
                        stack.back().sectionPublic = !stack.back().sectionPublic;
                        ++pos;
                        continue;
                    }
                    if (next.spaced) { exported = true; ++pos; }
                }
                if (isModuleDeclStart()) {
                    Frame frame = startModule(exported);
                    stack.push_back(std::move(frame));
                    continue;
                }
                if (scanParenCall(-1)) continue;
                if (scanBareCall(-1, false)) continue;
                fail(locOf(peek()), "文件里只能有 import、unimport、module、函数定义、无参函数调用和变量声明/赋值");
            }
            // 子项收尾排序：按段名升序重挂链，与旧 std::map 迭代序一致（接口记录与内容哈希字节不变）
            {
                std::vector<int> chain;
                for (DeclaredModule& decl : out.declared) {
                    if (decl.childHead < 0 || out.childArena[(size_t)decl.childHead].nextSibling < 0) continue;
                    chain.clear();
                    for (int ci = decl.childHead; ci >= 0; ci = out.childArena[(size_t)ci].nextSibling) chain.push_back(ci);
                    std::sort(chain.begin(), chain.end(),
                              [&](int a, int b) { return out.childArena[(size_t)a].name < out.childArena[(size_t)b].name; });
                    for (size_t k = 0; k < chain.size(); ++k) {
                        out.childArena[(size_t)chain[k]].nextSibling = k + 1 < chain.size() ? chain[k + 1] : -1;
                    }
                    decl.childHead = chain.front();
                    decl.childTail = chain.back();
                }
            }
        }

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

        const Token& peek(size_t k = 0) const { return tokens[std::min(pos + k, tokens.size() - 1)]; }
        Token take() { return tokens[pos++]; }
        bool isSymbol(const char* s, size_t k = 0) const { return peek(k).kind == Token::Symbol && peek(k).text == s; }
        bool isWord(const char* s, size_t k = 0) const { return peek(k).kind == Token::Word && peek(k).text == s; }
        // Token 只存行列(视图): 需要落盘的 Location 在此物化拷贝显示名
        Location locOf(const Token& token) const { return Location{*fileDisplay, token.line, token.col}; }
        [[noreturn]] void fail(const Location& at, const std::string& message) const { throw Error(at, message); }
        void expectSymbol(const char* s) {
            if (!isSymbol(s)) fail(locOf(peek()), std::string("应为 '") + s + "'");
            ++pos;
        }

        // ------- 无参函数扫描（#18） -------
        // 保留字不能作函数名/裸调用名（02 篇保留字，另加位置关键字 module/as/unimport）。
        static bool isReservedName(std::string_view text) {
            return text == "print" || text == "json" || text == "while" || text == "if" || text == "else" ||
                   text == "bind" || text == "unbind" || text == "global" || text == "struct" || text == "enum" ||
                   text == "import" || text == "meta" || text == "extern" || text == "true" || text == "false" ||
                   text == "null" || text == "none" || text == "module" || text == "as" || text == "unimport";
        }
        bool isNameAt(size_t k) const { return peek(k).kind == Token::Word && !isReservedName(peek(k).text); }
        // 语句边界（函数体扫描）：前 token 为 { ; , } 或与本 token 不在同一行
        bool atStatementBoundary(size_t at) const {
            if (at == 0) return true;
            const Token& prev = tokens[at - 1];
            if (prev.line < tokens[at].line) return true;
            return prev.kind == Token::Symbol && (prev.text == "{" || prev.text == ";" || prev.text == "," || prev.text == "}");
        }
        // 同名判定键：嵌套作用域只看 (外层,名)，顶层看 (段落,名)，与旧线性扫描条件逐项一致。
        static std::string funcKey(const std::string& name, const std::string& segment, int parent) {
            return parent >= 0 ? "N" + std::to_string(parent) + '\x1f' + name : "T" + segment + '\x1f' + name;
        }
        std::unordered_map<std::string, int> funcIndex;  // >=64 定义后启用（小文件线性扫免哈希开销）
        bool funcIndexReady = false;
        int registerFunction(const std::string& name, const std::string& segment, int parent, bool exported, const Location& loc, int blockId) {
            if (!funcIndexReady && out.functions.size() >= 64) {
                funcIndex.reserve(out.functions.size() * 2);
                for (int i = 0; i < (int)out.functions.size(); ++i) {
                    const FunctionDecl& f = out.functions[(size_t)i];
                    funcIndex.emplace(funcKey(f.name, f.segment, f.parentFunc), i);
                }
                funcIndexReady = true;
            }
            if (funcIndexReady) {
                std::string key = funcKey(name, segment, parent);
                const auto it = funcIndex.find(key);
                if (it != funcIndex.end()) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(out.functions[(size_t)it->second].location) + "）");
                }
                const int idx = (int)out.functions.size();
                out.functions.push_back({name, segment, parent, exported, loc, blockId});
                funcIndex.emplace(std::move(key), idx);
                return idx;
            }
            for (const FunctionDecl& f : out.functions) {
                if (f.name == name && f.parentFunc == parent && (parent >= 0 || f.segment == segment)) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(f.location) + "）");
                }
            }
            out.functions.push_back({name, segment, parent, exported, loc, blockId});
            return (int)out.functions.size() - 1;
        }
        // 顶层/段落顶层定义起点：[↑]名字{（↑ 与名字须同行；名字后直接跟 {，带参形态不在此列）
        bool functionDefStart(bool& exportedOut) const {
            exportedOut = stack.back().sectionPublic;
            if (isSymbol("↑") && isNameAt(1) && isSymbol("{", 2) && peek(1).line == peek().line) {
                exportedOut = true;
                return true;
            }
            return isNameAt(0) && isSymbol("{", 1);
        }
        void parseTopFunction() {
            bool exported = false;
            functionDefStart(exported);
            if (isSymbol("↑")) ++pos;
            const Token nameTok = take();
            expectSymbol("{");
            const int idx = registerFunction(std::string(nameTok.text), currentFull, -1, exported, locOf(nameTok), stack.back().blockId);
            scanFunctionBody(idx);
        }
        // 带括号调用：[模块.]名字()（左括号紧挨名字、括号内为空）。带参形态（括号内非空）
        // 只跳过括号不登记。命中返回 true 并已消费 token。
        bool scanParenCall(int enclosingFunc) {
            if (!isNameAt(0)) return false;
            std::vector<std::string> parts;
            size_t off = 0;  // peek/isSymbol 取相对 pos 的偏移
            parts.emplace_back(peek(off).text);
            while (isSymbol(".", off + 1) && peek(off + 2).kind == Token::Word) {
                parts.emplace_back(peek(off + 2).text);
                off += 2;
            }
            if (!isSymbol("(", off + 1) || peek(off + 1).spaced) return false;
            if (isSymbol(")", off + 2)) {
                CallSite call;
                call.enclosingFunc = enclosingFunc;
                call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
                call.parts = std::move(parts);
                call.paren = true;
                call.location = locOf(peek());
                out.calls.push_back(std::move(call));
                pos += off + 3;
                return true;
            }
            pos += off + 1;  // 跳过带参括号（不登记、不判定）
            int depth = 0;
            while (peek().kind != Token::End) {
                const Token t = take();
                if (t.kind == Token::Symbol && t.text == "(") ++depth;
                else if (t.kind == Token::Symbol && t.text == ")") {
                    if (--depth == 0) break;
                }
            }
            return true;
        }
        // 省括号裸名调用：名字处于语句边界、其后不是构成其它形态的 token。只登记候选，
        // 解析到函数才成调用（解析在 System，见 Functions 解析）。needBoundary=false 只用于
        // 顶层/段落顶层主循环（循环头即语句位置）。
        bool scanBareCall(int enclosingFunc, bool needBoundary) {
            if (!isNameAt(0)) return false;
            if (needBoundary && !atStatementBoundary(pos)) return false;
            const Token& next = peek(1);
            if (next.kind == Token::String) return false;
            if (next.kind == Token::Symbol && !(next.text == "}" || next.text == ";" || next.text == "," ||
                                                 next.line > peek().line)) {
                return false;
            }
            CallSite call;
            call.enclosingFunc = enclosingFunc;
            call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
            call.parts.push_back(std::string(peek().text));
            call.paren = false;
            call.location = locOf(peek());
            out.calls.push_back(std::move(call));
            ++pos;
            return true;
        }
        // 函数体单趟扫描：只定向找嵌套无参定义（显式栈下钻）与无参调用，其余 token 照常
        // 推进并配平括号；嵌套层舞台上维护（enclosing 栈），深嵌套不吃调用栈。
        void scanFunctionBody(int firstFunc) {
            struct BodyFrame {
                int func;
                int depth;  // 本函数体内未闭合的 { 深度（自体计 1）
            };
            std::vector<BodyFrame> bodyStack;
            bodyStack.push_back({firstFunc, 1});
            bool stmtBoundary = true;  // 扫描状态：刚消费完一条完整语句形态（{ ; , } 或调用）后为真
            while (!bodyStack.empty()) {
                if (peek().kind == Token::End) fail(locOf(peek()), "应为 '}'");
                const int enclosing = bodyStack.back().func;
                const bool boundary = stmtBoundary || atStatementBoundary(pos);
                // 嵌套定义：语句边界处的 [↑]名字{
                bool isDef = false;
                bool defExported = false;
                bool defArrow = false;
                if (isSymbol("↑") && isNameAt(1) && isSymbol("{", 2) && peek(1).line == peek().line && boundary) {
                    isDef = true;
                    defArrow = true;
                    defExported = true;
                } else if (isNameAt(0) && isSymbol("{", 1) && boundary) {
                    isDef = true;
                }
                if (isDef) {
                    if (defArrow) ++pos;
                    const Token nameTok = take();
                    expectSymbol("{");
                    const int idx = registerFunction(std::string(nameTok.text), out.functions[(size_t)enclosing].segment,
                                                     enclosing, defExported, locOf(nameTok), out.functions[(size_t)enclosing].blockId);
                    bodyStack.push_back({idx, 1});
                    stmtBoundary = true;
                    continue;
                }
                if (boundary && importStartAt(0)) {
                    parseImport(enclosing);
                    stmtBoundary = true;
                    continue;
                }
                if (boundary && varPatternAt(0)) {
                    parseVarStmt(enclosing, false);
                    stmtBoundary = true;
                    continue;
                }
                if (scanParenCall(enclosing)) {
                    stmtBoundary = true;
                    continue;
                }
                if (scanBareCall(enclosing, !boundary)) {
                    stmtBoundary = true;
                    continue;
                }
                const Token t = take();
                if (t.kind == Token::Symbol && t.text == "{") {
                    ++bodyStack.back().depth;
                    stmtBoundary = true;
                } else if (t.kind == Token::Symbol && t.text == "}") {
                    stmtBoundary = true;
                    if (--bodyStack.back().depth == 0) bodyStack.pop_back();
                } else if (t.kind == Token::Symbol && (t.text == ";" || t.text == ",")) {
                    stmtBoundary = true;
                } else {
                    stmtBoundary = false;
                }
            }
        }


        // ------- 变量声明/赋值扫描（#20） -------
        // 形态（第 17 篇）：[↑]名字; / 名字:=值 / 名字=值 / global 名字[;|=值|:=值] /
        // extern 名字[;|=值|:=值]（extern 只在函数体内，顶层由本小节拒绝）/ 点分写入 名字.名=值。
        // 值只限字面量 true/false/none 与变量名（点分路径）。右值后可选一个 ';'。
        // 归属（块变量/真全局/局部/专有）不在此判，登记后由 Variables.cpp 按处理序回填。
        bool varPatternAt(size_t off) const {
            size_t i = off;
            bool arrow = false;
            if (isSymbol("↑", i)) { arrow = true; ++i; }
            // ↑ 与名字不在同一行时不是变量声明（↑ 单独一行是段落导出开关，见主循环），不劫持
            if (arrow && peek(i).line > peek(off).line) return false;
            if (peek(i).kind == Token::Word && peek(i).text == "global") return isNameAt(i + 1);
            if (peek(i).kind == Token::Word && peek(i).text == "extern") return isNameAt(i + 1);
            if (!isNameAt(i)) return false;
            size_t j = i + 1;
            while (isSymbol(".", j) && peek(j + 1).kind == Token::Word) j += 2;
            if (isSymbol(";", j) || isSymbol("=", j)) return true;
            if (isSymbol(":", j) && isSymbol("=", j + 1)) return true;
            // ↑a 型导出声明（无分号、直接跟块尾/行尾）：a 初始化为 none 并导出（第 17 篇）
            if (arrow && j == i + 1 && (isSymbol("}", j) || peek(j).kind == Token::End || peek(j).line > peek(i).line)) return true;
            return false;
        }
        void parseVarValue(VarStmt& stmt) {
            const Token& t = peek();
            if (t.kind == Token::Word && t.text == "true") { stmt.valueKind = VarValueKind::TrueLit; ++pos; }
            else if (t.kind == Token::Word && t.text == "false") { stmt.valueKind = VarValueKind::FalseLit; ++pos; }
            else if (t.kind == Token::Word && t.text == "none") { stmt.valueKind = VarValueKind::NoneLit; ++pos; }
            else if (t.kind == Token::Word) {
                stmt.valueKind = VarValueKind::Ref;
                stmt.valueParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.valueParts.push_back(std::string(take().text));
                }
            } else {
                fail(locOf(t), "赋的值只能写 true、false、none 或变量名");
            }
            if (isSymbol(";")) ++pos;
        }
        void parseVarStmt(int enclosingFunc, bool exportedFlag) {
            VarStmt stmt;
            stmt.enclosingFunc = enclosingFunc;
            stmt.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
            stmt.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
            stmt.location = locOf(peek());
            if (isSymbol("↑")) { stmt.exported = true; ++pos; } else stmt.exported = exportedFlag;
            const bool atTop = enclosingFunc < 0;
            if (isWord("global")) {
                ++pos;
                // global shared：shared 上下文敏感（未保留字），只在后跟变量名且同行时作真全局标记；
                // 否则 shared 本身是变量名（如 global shared; / global shared:=v）。
                // := 只提供 shared 语义、不自带 global：global a:=v 的真全局来自 global+:= 组合（见 Variables）。
                if (isWord("shared") && isNameAt(1) && peek(1).line == peek().line) {
                    ++pos;
                    stmt.shared = true;
                    if (!atTop) fail(stmt.location, "shared 只能在段落顶层写");
                }
                if (!isNameAt(0)) fail(locOf(peek()), "global 后应为变量名");
                stmt.name = std::string(take().text);
                stmt.lhsParts.push_back(stmt.name);
                if (isSymbol(":")) {
                    ++pos;
                    expectSymbol("=");
                    stmt.form = VarForm::GlobalAssign;
                    stmt.colonEq = true;
                    parseVarValue(stmt);
                } else if (isSymbol("=")) {
                    ++pos;
                    stmt.form = VarForm::GlobalAssign;
                    parseVarValue(stmt);
                } else {
                    stmt.form = VarForm::GlobalSemi;
                    if (isSymbol(";")) ++pos;
                }
            } else if (isWord("extern")) {
                const Location at = locOf(peek());
                ++pos;
                if (!isNameAt(0)) fail(locOf(peek()), "extern 后应为变量名");
                if (atTop) fail(at, "extern 只能在函数体内声明");
                stmt.name = std::string(take().text);
                stmt.lhsParts.push_back(stmt.name);
                if (isSymbol(".")) fail(stmt.location, "extern 只能写简单变量名");
                if (isSymbol(":")) {
                    ++pos;
                    expectSymbol("=");
                    stmt.form = VarForm::ExternAssign;
                    stmt.colonEq = true;
                    parseVarValue(stmt);
                } else if (isSymbol("=")) {
                    ++pos;
                    stmt.form = VarForm::ExternAssign;
                    parseVarValue(stmt);
                } else {
                    stmt.form = VarForm::ExternDecl;
                    if (isSymbol(";")) ++pos;
                }
            } else {
                stmt.lhsParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.lhsParts.push_back(std::string(take().text));
                }
                stmt.name = stmt.lhsParts.back();
                if (isSymbol(":")) {
                    ++pos;
                    expectSymbol("=");
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "真全局声明只能写简单变量名");
                    stmt.form = VarForm::ColonEq;
                    stmt.colonEq = true;
                    parseVarValue(stmt);
                } else if (isSymbol("=")) {
                    ++pos;
                    stmt.form = VarForm::Assign;
                    parseVarValue(stmt);
                } else if (isSymbol(";")) {
                    ++pos;
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "变量声明只能写简单变量名");
                    stmt.form = VarForm::DeclSemi;
                } else {
                    // ↑a 型：无分号导出声明
                    if (stmt.lhsParts.size() > 1) fail(stmt.location, "变量声明只能写简单变量名");
                    stmt.form = VarForm::DeclSemi;
                }
            }
            out.variables.push_back(std::move(stmt));
        }

        // ------- 各声明 -------
        bool isImportStart() const {
            return isWord("import") || (peek().kind == Token::Word && isSymbol("=", 1) && isWord("import", 2));
        }
        // 带前缀的 import 起点：[↑] [global [shared]] import（前缀链须同行相邻；name=import 形态不带前缀）。
        // ↑ 单独成行仍是段落导出开关（不在此命中，归主循环处理）。
        bool importStartAt(size_t off) const {
            size_t i = off;
            bool arrow = false;
            if (isSymbol("↑", i)) {
                if (peek(i + 1).line != peek(i).line) return false;
                arrow = true;
                ++i;
            }
            if (peek(i).kind == Token::Word && peek(i).text == "global") {
                size_t j = i + 1;
                if (peek(j).kind == Token::Word && peek(j).text == "shared") {
                    if (peek(j + 1).line != peek(j).line) return false;
                    ++j;
                }
                if (peek(j).kind == Token::Word && peek(j).text == "import" && peek(j).line == peek(i).line) return true;
                return false;  // global 后不是 import：归变量声明形态
            }
            if (arrow) return isWord("import", i);
            return isImportStart();
        }
        bool isUnimportStart() const { return isWord("unimport") && peek(1).kind == Token::Word; }
        bool isModuleDeclStart() const { return isWord("module") && peek(1).kind == Token::Word && (isSymbol("{", 2) || isSymbol(":", 2)); }

        // 引号路径内容反转义: \" 与 \\ 还原为字符本身, 其余反斜杠原样保留(路径分隔归一化由文件系统层负责)
        static std::string unquotePath(std::string_view raw) {
            std::string result;
            result.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] == '\\' && i + 1 < raw.size() && (raw[i + 1] == '"' || raw[i + 1] == '\\')) {
                    result += raw[++i];
                } else {
                    result += raw[i];
                }
            }
            return result;
        }

        void parseImport(int enclosingFunc) {
            const Location at = locOf(peek());
            Action request;
            request.isImport = true;
            request.location = at;
            request.segment = currentFull;  // 所在模块段落路径（文件顶层为空）
            bool reexport = false, glob = false, shr = false;
            if (isSymbol("↑")) { reexport = true; ++pos; }
            if (isWord("global")) {
                glob = true;
                ++pos;
                if (isWord("shared") && isWord("import", 1)) { shr = true; ++pos; }
            }
            if (enclosingFunc >= 0 && reexport) fail(at, "↑ 再导出只能在段落顶层写");
            if (enclosingFunc >= 0 && (glob || shr)) fail(at, "函数内 import 不能写 global/shared");
            request.reexported = reexport;
            request.globalImport = glob;
            request.sharedImport = shr;
            request.enclosingFunc = enclosingFunc;
            // 变量成员/别名模块/函数内 import 同步登记 ImportBind 语句（绑定单元由 Variables 按源分类落）；
            // 纯 ↑import（无 global/shared）只登记再导出动作、不建裸名绑定语句。
            const auto emitImportVarStmt = [&]() {
                const bool explicitName = !request.bindName.empty();
                if (!(enclosingFunc >= 0 || glob || shr || explicitName || request.parts.size() >= 2)) return;
                if (reexport && !glob && !shr && enclosingFunc < 0) return;
                VarStmt stmt;
                stmt.enclosingFunc = enclosingFunc;
                stmt.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
                stmt.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
                stmt.location = at;
                stmt.form = VarForm::ImportBind;
                stmt.valueKind = VarValueKind::NoneLit;
                stmt.lhsParts = request.parts;
                stmt.shared = shr;
                stmt.importGlobal = glob;
                stmt.nameImplicit = !explicitName;
                stmt.exported = reexport;
                if (explicitName) {
                    stmt.name = request.bindName;
                } else if (!request.parts.empty()) {
                    stmt.name = request.parts.back();
                } else {
                    std::string simple = request.path;
                    const size_t slash = simple.find_last_of("/\\");
                    if (slash != std::string::npos) simple = simple.substr(slash + 1);
                    if (simple.size() >= 3 && simple.compare(simple.size() - 3, 3, ".rp") == 0) simple.resize(simple.size() - 3);
                    stmt.name = simple;
                }
                out.variables.push_back(std::move(stmt));
            };
            if (peek().kind == Token::Word && isSymbol("=", 1)) {
                request.bindName = std::string(take().text);
                ++pos;  // =
            }
            ++pos;  // import
            if (peek().kind == Token::String) {
                // 引号路径: 使用其他目录文件的写法(名字=import "..." 或 import "..."), 路径相对本文件; .rp 可省略(解析时补)
                const Token pathToken = take();
                if (pathToken.unterminated) fail(locOf(pathToken), "字符串没有结束（缺少结束的引号）");
                request.path = unquotePath(pathToken.text);
                if (isWord("as")) {
                    if (!request.bindName.empty()) fail(locOf(peek()), "导入已起了名字，不能再写 as 别名");
                    ++pos;
                    if (peek().kind != Token::Word) fail(locOf(peek()), "as 后应为别名");
                    request.bindName = std::string(take().text);
                }
                emitImportVarStmt();
                out.actions.push_back(std::move(request));
                return;
            }
            if (peek().kind != Token::Word) fail(locOf(peek()), "import 后只能接模块名或引号路径");
            request.parts.push_back(std::string(take().text));
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(std::string(take().text));
            }
            if (isWord("as")) {
                if (!request.bindName.empty()) fail(locOf(peek()), "导入已起了名字，不能再写 as 别名");
                ++pos;
                if (peek().kind != Token::Word) fail(locOf(peek()), "as 后应为别名");
                request.bindName = std::string(take().text);
            }
            emitImportVarStmt();
            out.actions.push_back(std::move(request));
        }

        void parseUnimport() {
            const Location at = locOf(peek());
            ++pos;  // unimport
            if (peek().kind != Token::Word) fail(locOf(peek()), "unimport 后应为导入的名字");
            Action request;
            request.isImport = false;
            request.location = at;
            request.segment = currentFull;  // 所在模块段落路径（文件顶层为空）
            request.parts.push_back(std::string(take().text));
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(std::string(take().text));
            }
            out.actions.push_back(std::move(request));
        }

        // 深嵌套优化：父模块记录下标与父模块对象指针随显式栈下传，子记录查询只看
        // 父记录的 children（下标存在 DeclaredChild 里），不再线性扫 out.declared——
        // 旧实现每层全表扫描且全名串随深度变长比较，总代价约 O(深度^3)（万层即卡死），
        // 且递归下降在万层量级会栈溢出，故嵌套改堆上显式栈迭代。
        Frame startModule(bool exported) {
            ++pos;  // module
            const Token nameToken = take();
            const std::string segmentName(nameToken.text);  // 段名物化一次: 登记/比较用 owning string
            int priority = -1;  // 可选 :priority 数字（块处理顺序，数字小者先；块内语义不在此判）
            if (isSymbol(":")) {
                ++pos;
                if (!isWord("priority")) fail(locOf(peek()), "module 名后只能写 :priority，后接数字");
                ++pos;
                // 数字在词法层是逐字符 Symbol token，连续数字（中间无空格）拼成整数
                const Token& numTok = peek();
                if (numTok.kind != Token::Symbol || numTok.text.size() != 1 || numTok.text[0] < '0' || numTok.text[0] > '9')
                    fail(locOf(numTok), "priority 后应为数字");
                long long value = 0;
                while (peek().kind == Token::Symbol && peek().text.size() == 1 && peek().text[0] >= '0' && peek().text[0] <= '9' &&
                       (value == 0 && &peek() == &numTok || !peek().spaced)) {
                    value = value * 10 + (peek().text[0] - '0');
                    if (value > 1000000000LL) fail(locOf(numTok), "priority 太大");
                    ++pos;
                }
                priority = (int)value;
            }
            expectSymbol("{");
            Frame& parent = stack.back();
            if (parent.nodeIndex >= 0) currentFull += '.';  // 仅已有父层时补分隔点（诊断/长度回退用）
            currentFull += segmentName;
            const std::string& full = currentFull;
            const int parentNode = parent.nodeIndex < 0 ? 0 : parent.nodeIndex;
            bool created = false;
            NamedChild* childRecPtr = nullptr;
            const int myNode = named.intern(parentNode, segmentName, &created, &childRecPtr);
            NamedModule& module = named[myNode];
            named.addFile(myNode, out.path);
            module.declLine = nameToken.line;
            module.declCol = nameToken.col;
            // 父节点登记子导出标志（边记录由 intern 回带，免同键二次查找）
            NamedChild& childRec = *childRecPtr;
            childRec.childIndex = myNode;
            const bool firstDeclaration = childRec.declaration.file.empty();
            if (firstDeclaration) childRec.declaration = locOf(nameToken);
            if (!firstDeclaration && childRec.exported != exported && parent.nodeIndex >= 0) {
                const std::string previous = childRec.declaration.file.empty()
                                              ? "声明位置未知"
                                              : "在 " + childRec.declaration.file + ":" + std::to_string(childRec.declaration.line) + ":" + std::to_string(childRec.declaration.col) + " 声明";
                throw Error(locOf(nameToken), "子模块 '" + full + "' 导出标志冲突：此前" + previous + "为" +
                                                     (childRec.exported ? "导出" : "私有") + "，此处声明为" + (exported ? "导出" : "私有") +
                                                     "，不能合并");
            }
            childRec.exported = exported;
            size_t self;
            if (parent.nodeIndex < 0) {
                const auto top = topDeclared.find(segmentName);
                if (top != topDeclared.end()) {
                    self = top->second;
                    out.declared[self].line = nameToken.line;
                    out.declared[self].col = nameToken.col;
                } else {
                    self = out.declared.size();
                    out.declared.push_back({segmentName, -1, nameToken.line, nameToken.col});
                    topDeclared[segmentName] = self;
                }
            } else {
                // 小 fanout（深嵌套链每父至多一子项）线性扫描即可，哈希纯开销；
                // fanout 达阈值时把已有子项一次灌入 childPos，此后该父走哈希路径（宽父防平方退化）。
                if (out.declared[parent.declared].childCount < 16) {
                    DeclaredModule& parentDecl = out.declared[parent.declared];
                    int foundIdx = -1;
                    for (int ci = parentDecl.childHead; ci >= 0; ci = out.childArena[(size_t)ci].nextSibling) {
                        if (out.childArena[(size_t)ci].name == segmentName) { foundIdx = ci; break; }
                    }
                    if (foundIdx >= 0) {
                        self = out.childArena[(size_t)foundIdx].declaredIndex;
                        out.declared[self].line = nameToken.line;
                        out.declared[self].col = nameToken.col;
                    } else {
                        self = out.declared.size();
                        out.declared.push_back({segmentName, (int)parent.declared, nameToken.line, nameToken.col});
                        const int childIdx = (int)out.childArena.size();
                        out.childArena.push_back({segmentName, exported, nameToken.line, nameToken.col, self});
                        DeclaredModule& pd = out.declared[parent.declared];
                        if (pd.childHead < 0) pd.childHead = childIdx;
                        else out.childArena[(size_t)pd.childTail].nextSibling = childIdx;
                        pd.childTail = childIdx;
                        if (++pd.childCount == 16) {
                            for (int ci = pd.childHead; ci >= 0; ci = out.childArena[(size_t)ci].nextSibling) {
                                childPos.emplace(ChildPosKey{parent.declared, out.childArena[(size_t)ci].name}, (size_t)ci);
                            }
                        }
                    }
                } else {
                    const ChildPosKey key{parent.declared, segmentName};
                    const auto found = childPos.find(key);
                    if (found != childPos.end()) {
                        self = out.childArena[found->second].declaredIndex;
                        out.declared[self].line = nameToken.line;
                        out.declared[self].col = nameToken.col;
                    } else {
                        self = out.declared.size();
                        out.declared.push_back({segmentName, (int)parent.declared, nameToken.line, nameToken.col});
                        const int childIdx = (int)out.childArena.size();
                        out.childArena.push_back({segmentName, exported, nameToken.line, nameToken.col, self});
                        childPos.emplace(key, (size_t)childIdx);
                        DeclaredModule& pd = out.declared[parent.declared];
                        if (pd.childHead < 0) pd.childHead = childIdx;
                        else out.childArena[(size_t)pd.childTail].nextSibling = childIdx;
                        pd.childTail = childIdx;
                        ++pd.childCount;
                    }
                }
            }
            if (priority >= 0) {
                DeclaredModule& selfDecl = out.declared[self];
                if (selfDecl.priority < 0) {
                    selfDecl.priority = priority;
                } else if (selfDecl.priority != priority) {
                    fail(locOf(nameToken), "模块 '" + full + "' priority 冲突：此前为 " + std::to_string(selfDecl.priority) +
                                              "，此处为 " + std::to_string(priority) + "，不能合并");
                }
            }
            return {segmentName, self, myNode, false, currentFull.size(), nextBlockId++};
        }

    };

    }  // namespace

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display) {
        Parser(tokens, out, named, display).parse();
    }

}  // namespace rp::modules
