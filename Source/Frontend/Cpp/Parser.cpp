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
            exprDepth_.assign(out.exprs.size(), 1);  // 平行表对齐（解析期新文件通常为空）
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

        // 当前语句整段文本（同行；块未闭合时可跨行），供无法解析时的整段报错引用
        std::string stmtSegmentText() const {
            std::string text;
            int depth = 0;
            const int startLine = peek().line;
            for (size_t i = pos; i < tokens.size(); ++i) {
                const Token& t = tokens[i];
                if (t.kind == Token::End) break;
                if (depth == 0 && t.line != startLine) break;
                const std::string_view tx = t.text;
                if (tx == "{") ++depth;
                else if (tx == "}") {
                    if (depth == 0) break;
                    --depth;
                }
                if (!text.empty() && t.spaced) text += ' ';
                text.append(tx);
                if (text.size() > 80) { text += "…"; break; }
            }
            return text;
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
                if (isWord("forever") && isSymbol("{", 1)) { parseOneStmt(StmtCtx{}); continue; }
                if (functionDefStartV2()) {
                    parseFunctionDef();
                    continue;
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
                if (isWord("module") && peek(1).kind != Token::Word) {
                    fail(locOf(peek()), "module 需要名字，如 module p{ … }");
                }
                if (isWord("module") && peek(1).kind == Token::Word && !isSymbol("{", 2) && !isSymbol(":", 2)) {
                    fail(locOf(peek()), "module 名字后应为 '{'");
                }
                if (isModuleDeclStart()) {
                    Frame frame = startModule(exported);
                    stack.push_back(std::move(frame));
                    continue;
                }
                if (isWord("print") || isWord("if") || isWord("while") || isWord("switch")) {
                    parseOneStmt(StmtCtx{});
                    continue;
                }
                if (isNameAt(0) && (isSymbol("[", 1) || isArrowRunAt(1))) {
                    parseBareExprStmt(false);
                    continue;
                }
                if (parenCallAhead()) { parseBareExprStmt(false); continue; }
                if (scanParenCall(-1)) continue;
                if (scanBareCall(-1, false)) continue;
                if (isWord("unique") && (isSymbol("*", 1) || isWord("unsafe", 1))) { parseUniqueStmt(); continue; }
                if (isWord("unsafe") && (isSymbol("*", 1) || isWord("unique", 1))) { parseUnsafeStmt(); continue; }
                if (isWord("delete") && peek(1).kind == Token::Word && peek(1).line == peek().line) { parseOneStmt(StmtCtx{}); continue; }
                {
                    std::string hint;
                    if (isWord("global") && isSymbol("↑", 1))
                        hint = "；global 后不能接 ↑：导出真全局请写 ↑ global <名>=<值>，引入外层变量请写 global extern <名>";
                    fail(locOf(peek()), "无法解析的语句：'" + stmtSegmentText() + "'（文件里只能有 import、unimport、module、函数定义、无参函数调用和变量声明/赋值）" + hint);
                }
            }
            recordCallsReachable();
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
        int registerFunction(const std::string& name, const std::string& segment, int parent, bool exported, const Location& loc, int blockId,
                             const std::vector<FuncParam>& params = {}) {
            std::string dirK;
            for (const FuncParam& pm : params) dirK.push_back(pm.output ? 'o' : 'i');
            if (!funcIndexReady && out.functions.size() >= 64) {
                funcIndex.reserve(out.functions.size() * 2);
                for (int i = 0; i < (int)out.functions.size(); ++i) {
                    const FunctionDecl& f = out.functions[(size_t)i];
                    funcIndex.emplace(funcKey(f.name, f.segment, f.parentFunc) + "|" + f.dirKey() + "#" + std::to_string(f.params.size()), i);
                }
                funcIndexReady = true;
            }
            if (funcIndexReady) {
                std::string key = funcKey(name, segment, parent) + "|" + dirK + "#" + std::to_string(params.size());
                const auto it = funcIndex.find(key);
                if (it != funcIndex.end()) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(out.functions[(size_t)it->second].location) + "）");
                }
                const int idx = (int)out.functions.size();
                out.functions.push_back(FunctionDecl{name, segment, parent, exported, loc, blockId, params, -1, -1});
                funcIndex.emplace(std::move(key), idx);
                return idx;
            }
            for (const FunctionDecl& f : out.functions) {
                if (f.name == name && f.parentFunc == parent && (parent >= 0 || f.segment == segment) &&
                    f.dirKey() == dirK && f.params.size() == params.size()) {
                    fail(loc, "函数 '" + name + "' 已定义（此前在 " + describeLocation(f.location) + "）");
                }
            }
            out.functions.push_back(FunctionDecl{name, segment, parent, exported, loc, blockId, params, -1, -1});
            return (int)out.functions.size() - 1;
        }
        // 带括号无参调用（顶层口径）：[模块.]名字()（左括号紧挨名字、括号内为空）
        bool scanParenCall(int enclosingFunc) {
            if (!isNameAt(0)) return false;
            std::vector<std::string> parts;
            size_t off = 0;
            parts.emplace_back(peek(off).text);
            while (isSymbol(".", off + 1) && peek(off + 2).kind == Token::Word) {
                parts.emplace_back(peek(off + 2).text);
                off += 2;
            }
            if (!isSymbol("(", off + 1) || peek(off + 1).spaced) return false;
            if (isSymbol(")", off + 2)) {
                CallSite call;
                call.enclosingFunc = enclosingFunc;
                call.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
                call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
                call.parts = std::move(parts);
                call.paren = true;
                call.location = locOf(peek());
                out.calls.push_back(std::move(call));
                pos += off + 3;
                return true;
            }
            return false;  // 带参形态由语句层处理，顶层裸出现带参括号不认
        }
        // 省括号裸名调用（顶层口径）：名字处于语句边界、其后不是构成其它形态的 token
        bool scanBareCall(int enclosingFunc, bool needBoundary) {
            if (isWord("delete")) return false;   // delete 名 是释放语句，不是裸调用
            if (!isNameAt(0)) return false;
            if (needBoundary && !atStatementBoundary(pos)) return false;
            // 点分路径裸调用（p.面积）：逐段吃 .名，末段后须是语句边界；带括号的走 scanParenCall
            size_t look = 0;
            while (isNameAt(look) && isSymbol(".", look + 1) && isNameAt(look + 2)) look += 2;
            const Token& next = peek(look + 1);
            if (next.kind == Token::String) return false;
            if (next.kind == Token::Symbol && !(next.text == "}" || next.text == ";" || next.text == "," ||
                                                 next.line > peek(look).line)) {
                return false;
            }
            CallSite call;
            call.enclosingFunc = enclosingFunc;
            call.blockId = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].blockId : stack.back().blockId;
            call.segment = enclosingFunc >= 0 ? out.functions[(size_t)enclosingFunc].segment : currentFull;
            for (size_t k = 0; k <= look; k += 2) call.parts.push_back(std::string(peek(k).text));
            call.paren = false;
            call.location = locOf(peek());
            call.argCount = 0;
            out.calls.push_back(std::move(call));
            pos += look + 1;
            return true;
        }
        // 顶层/段落顶层/函数体内定义起点：[↑]名字 [参数表] {（参数 = 名 ↓/↑[=默认式]，逗号分隔）
        bool functionDefStartV2() const {
            size_t i = pos;
            if (symAt(i, "↑")) {
                if (tokAt(i + 1).line != tokAt(i).line) return false;
                ++i;
            }
            if (!nameAtAbs(i)) return false;
            if (symAt(i + 1, "{")) return true;
            size_t j = i + 1;
            bool anyParam = false;
            while (true) {
                bool preDir = false;
                if (symAt(j, "↓") || symAt(j, "↑")) {
                    // 前缀方向（↓名 输入 / ↑名 输出）：箭头必须紧贴参数名，空格形不认（仍归后缀风格）
                    if (tokAt(j + 1).kind != Token::Word || tokAt(j + 1).spaced) return false;
                    preDir = true;
                    ++j;
                }
                if (tokAt(j).kind != Token::Word) return false;
                ++j;
                if (symAt(j, "=")) {
                    ++j;
                    int depth = 0;
                    while (tokAt(j).kind != Token::End) {
                        if (symAt(j, "(") || symAt(j, "[")) ++depth;
                        else if (symAt(j, ")") || symAt(j, "]")) --depth;
                        else if (depth == 0 && (symAt(j, "↓") || symAt(j, "↑"))) break;
                        ++j;
                    }
                }
                // 参数名后箭头归属：已带前缀方向且箭头紧贴下一参数名时，箭头是下一参数的前缀，不吃
                if ((symAt(j, "↑") || symAt(j, "↓")) &&
                    !(preDir && tokAt(j + 1).kind == Token::Word && !tokAt(j + 1).spaced)) ++j;
                else if (!preDir) return false;
                anyParam = true;
                if (symAt(j, "=")) {
                    ++j;
                    int depth = 0;
                    while (tokAt(j).kind != Token::End) {
                        if (symAt(j, "(") || symAt(j, "[")) ++depth;
                        else if (symAt(j, ")") || symAt(j, "]")) --depth;
                        else if (depth == 0 && (symAt(j, ",") || symAt(j, "{"))) break;
                        ++j;
                    }
                }
                if (symAt(j, ",")) { ++j; continue; }
                if (tokAt(j).kind == Token::Word && (symAt(j + 1, "↑") || symAt(j + 1, "↓"))) continue;   // 空格分隔的下一参数
                if ((symAt(j, "↓") || symAt(j, "↑")) && tokAt(j + 1).kind == Token::Word && !tokAt(j + 1).spaced) continue;   // 紧贴前缀形的下一参数
                break;
            }
            return anyParam && symAt(j, "{");
        }
        struct StmtCtx { bool allowDef = false; bool initMode = false; bool stopAtCase = false; };
        void parseFunctionDef() {
            bool exported = stmtFunc_ < 0 && stack.back().sectionPublic;
            if (isSymbol("↑")) { exported = true; ++pos; }
            const Token nameTok = take();
            const std::string fname(nameTok.text);
            checkNotDoc02Reserved(fname, locOf(nameTok), "函数名");
            std::vector<FuncParam> params;
            if (!isSymbol("{")) {
                while (true) {
                    // 前缀方向：↓名 = 输入参数、↑名 = 输出参数（箭头紧贴参数名）
                    bool preDir = false, preOut = false;
                    if ((isSymbol("↓") || isSymbol("↑")) && peek(1).kind == Token::Word && !peek(1).spaced) {
                        preOut = isSymbol("↑");
                        ++pos;
                        preDir = true;
                    }
                    if (peek().kind != Token::Word) fail(locOf(peek()), "参数应为名字");
                    const Token pTok = take();
                    FuncParam pm;
                    pm.name = std::string(pTok.text);
                    pm.location = locOf(pTok);
                    checkNotDoc02Reserved(pm.name, pm.location, "变量名");
                    for (const FuncParam& prev : params)
                        if (prev.name == pm.name) fail(pm.location, "参数名 " + pm.name + " 重复");
                    if (isSymbol("=")) {
                        ++pos;
                        ExprOpts dopts; dopts.noArrowTail = true;
                        pm.defaultExpr = parseExpression(dopts);
                        pm.hasDefault = true;
                    }
                    // 紧贴下一参数名的箭头归下一参数（前缀），不算本参数后缀
                    const bool mineArrow = (isSymbol("↓") || isSymbol("↑")) &&
                        !(preDir && peek(1).kind == Token::Word && !peek(1).spaced);
                    if (mineArrow && !peek().spaced) fail(locOf(peek()), "参数后缺少箭头（↓ 输入 / ↑ 输出）");
                    if (mineArrow) {
                        if (preDir) fail(locOf(peek()), "参数方向只能写一处");
                        pm.output = isSymbol("↑");
                        ++pos;
                    } else if (preDir) {
                        pm.output = preOut;
                    } else fail(locOf(peek()), "参数后应为 ↓（输入）或 ↑（输出）");
                    if (isSymbol("=")) {
                        ++pos;
                        pm.defaultExpr = parseExpression(ExprOpts{});
                        pm.hasDefault = true;
                    }
                    params.push_back(std::move(pm));
                    if (isSymbol(",")) { ++pos; continue; }
                    if (!isSymbol("{") && peek().kind == Token::Word && (isSymbol("↓", 1) || isSymbol("↑", 1))) continue;   // 空格分隔的下一参数
                    if ((isSymbol("↓") || isSymbol("↑")) && peek(1).kind == Token::Word && !peek(1).spaced) continue;   // 紧贴前缀形的下一参数
                    break;
                }
            }
            expectSymbol("{");
            const int parent = stmtFunc_;
            const std::string seg = parent >= 0 ? out.functions[(size_t)parent].segment : currentFull;
            const int blk = parent >= 0 ? out.functions[(size_t)parent].blockId : stack.back().blockId;
            const int idx = registerFunction(fname, seg, parent, exported, locOf(nameTok), blk, params);
            const int savedFunc = stmtFunc_;
            stmtFunc_ = idx;
            out.functions[(size_t)idx].bodyBegin = (int)out.stmts.size();
            parseStmtList(StmtCtx{true, false, false});
            out.functions[(size_t)idx].bodyEnd = (int)out.stmts.size();
            stmtFunc_ = savedFunc;
            expectSymbol("}");
        }

        // ------- 变量声明/赋值扫描（#20） -------
        // 形态（第 17 篇）：[↑]名字; / 名字:=值 / 名字=值 / global 名字[;|=值|:=值] /
        // extern 名字[;|=值|:=值]（extern 只在函数体内，顶层由本小节拒绝）/ 点分写入 名字.名=值。
        // 值可写基本字面量、字面量转换（含 true/false/none）与变量名（点分路径）。右值后可选一个 ';'。
        // 归属（块变量/真全局/局部/专有）不在此判，登记后由 Variables.cpp 按处理序回填。
        bool varPatternAt(size_t off) const {
            size_t i = off;
            bool arrow = false;
            if (isSymbol("↑", i)) { arrow = true; ++i; }
            // ↑ 与名字不在同一行时不是变量声明（↑ 单独一行是段落导出开关，见主循环），不劫持
            if (arrow && peek(i).line > peek(off).line) return false;
            if (peek(i).kind == Token::Word && peek(i).text == "global")
                return isNameAt(i + 1) || (peek(i + 1).kind == Token::Word && peek(i + 1).text == "extern" && isNameAt(i + 2));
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

        static int digitValue(char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'z') return c - 'a' + 10;
            if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
            return -1;
        }
        static std::vector<std::string> splitDash(std::string_view s) {
            std::vector<std::string> parts;
            size_t begin = 0;
            while (true) {
                const size_t dash = s.find('-', begin);
                if (dash == std::string_view::npos) { parts.emplace_back(s.substr(begin)); break; }
                parts.emplace_back(s.substr(begin, dash - begin));
                begin = dash + 1;
            }
            return parts;
        }
        static bool parseDecimalInt(std::string_view s, int& out) {
            if (s.empty() || s.size() > 9) return false;
            long long v = 0;
            for (char c : s) {
                if (c < '0' || c > '9') return false;
                v = v * 10 + (c - '0');
            }
            out = (int)v;
            return true;
        }
        static std::string i128ToString(__int128 v) {
            if (v == 0) return "0";
            const bool neg = v < 0;
            unsigned __int128 mag = neg ? (unsigned __int128)(-(v + 1)) + 1 : (unsigned __int128)v;
            std::string digits;
            while (mag > 0) {
                digits.push_back(char('0' + (int)(mag % 10)));
                mag /= 10;
            }
            if (neg) digits.push_back('-');
            std::reverse(digits.begin(), digits.end());
            return digits;
        }
        static bool parseI128Text(const std::string& s, __int128& out) {
            if (s.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (s[i] == '-') { neg = true; ++i; if (i >= s.size()) return false; }
            const unsigned __int128 limit = neg ? ((unsigned __int128)1 << 127) : (((unsigned __int128)1 << 127) - 1);
            unsigned __int128 mag = 0;
            for (; i < s.size(); ++i) {
                const int d = digitValue(s[i]);
                if (d < 0 || d > 9) return false;
                if (mag > (limit - (unsigned __int128)d) / 10) return false;
                mag = mag * 10 + (unsigned __int128)d;
            }
            out = neg ? -(__int128)mag : (__int128)mag;
            if (neg && mag == ((unsigned __int128)1 << 127)) out = -(__int128)(((unsigned __int128)1 << 127) - 1) - 1;
            return true;
        }
        static bool fitsIntWidth(__int128 v, const NumericType& ti) {
            if (ti.arbitrary || ti.width >= 128) return true;
            const unsigned __int128 magLimit = (unsigned __int128)1 << (ti.width - 1);
            if (v >= 0) return (unsigned __int128)v < magLimit;
            const unsigned __int128 mag = (unsigned __int128)(-(v + 1)) + 1;
            return mag <= magLimit;
        }
        static std::string formatDouble(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            std::string out = buf;
            if (out.find_first_of(".eE") == std::string::npos && out != "inf" && out != "-inf" && out != "nan" && out != "-nan") out += ".0";
            return out;
        }
        static bool decodeFirstCodepoint(std::string_view s, uint32_t& cp, size_t& len) {
            if (s.empty()) return false;
            const unsigned char c0 = (unsigned char)s[0];
            if (c0 < 0x80) { cp = c0; len = 1; return true; }
            int need = 0;
            uint32_t value = 0;
            uint32_t minValue = 0;
            if ((c0 & 0xE0) == 0xC0) { need = 1; value = c0 & 0x1F; minValue = 0x80; }
            else if ((c0 & 0xF0) == 0xE0) { need = 2; value = c0 & 0x0F; minValue = 0x800; }
            else if ((c0 & 0xF8) == 0xF0) { need = 3; value = c0 & 0x07; minValue = 0x10000; }
            else return false;
            if (s.size() < (size_t)need + 1) return false;
            for (int k = 1; k <= need; ++k) {
                const unsigned char c = (unsigned char)s[(size_t)k];
                if ((c & 0xC0) != 0x80) return false;
                value = (value << 6) | (c & 0x3F);
            }
            if (value < minValue || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return false;
            cp = value;
            len = (size_t)need + 1;
            return true;
        }
        static bool validUtf8(std::string_view s, size_t* countOut = nullptr) {
            size_t i = 0;
            size_t count = 0;
            while (i < s.size()) {
                uint32_t cp = 0;
                size_t len = 0;
                if (!decodeFirstCodepoint(s.substr(i), cp, len)) return false;
                i += len;
                ++count;
            }
            if (countOut) *countOut = count;
            return true;
        }
        static std::string encodeUtf8(uint32_t cp) {
            std::string out;
            if (cp < 0x80) {
                out.push_back((char)cp);
            } else if (cp < 0x800) {
                out.push_back((char)(0xC0 | (cp >> 6)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                out.push_back((char)(0xE0 | (cp >> 12)));
                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            } else {
                out.push_back((char)(0xF0 | (cp >> 18)));
                out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            }
            return out;
        }
        static BasicValue makeIntValue(__int128 v, const std::string& type) {
            BasicValue out;
            out.kind = BasicKind::Int;
            out.type = type;
            out.intText = i128ToString(v);
            return out;
        }
        static BasicValue makeFloatValue(double v, const std::string& type) {
            BasicValue out;
            out.kind = BasicKind::Float;
            out.type = type;
            out.floatValue = v;
            return out;
        }
        static BasicValue makeStringValue(const std::string& text) {
            BasicValue out;
            out.kind = BasicKind::String;
            out.type = "string";
            out.text = text;
            return out;
        }
        static BasicValue makeBytesValue(const std::string& text) {
            BasicValue out;
            out.kind = BasicKind::Bytes;
            out.type = "bytes";
            out.text = text;
            return out;
        }

        std::optional<NumericType> parseNumericType(std::string_view name) const {
            const std::vector<std::string> parts = splitDash(name);
            if (parts.empty() || parts[0].empty()) return std::nullopt;
            if (parts.size() == 1 && parts[0] == "double") {
                return NumericType{true, 10, 64, false, "float-64"};
            }
            int base = 10;
            size_t idx = 0;
            std::string prefix;
            if (parts[0] == "hex" || parts[0] == "binary") {
                base = parts[0] == "hex" ? 16 : 2;
                prefix = parts[0] + "-";
                idx = 1;
            } else if (parts[0] == "base") {
                if (parts.size() < 4) return std::nullopt;
                int b = 0;
                if (!parseDecimalInt(parts[1], b) || b < 2 || b > 36) return std::nullopt;
                base = b;
                prefix = "base-" + std::to_string(b) + "-";
                idx = 2;
            }
            if (idx + 2 != parts.size()) return std::nullopt;
            int width = 0;
            if (!parseDecimalInt(parts[idx + 1], width) || width <= 0) return std::nullopt;
            if (parts[idx] == "int") {
                if (width != 32 && width != 64 && width != 128) return std::nullopt;
                return NumericType{false, base, width, false, prefix + "int-" + std::to_string(width)};
            }
            if (parts[idx] == "bigint") {
                return NumericType{false, base, width, true, prefix + "bigint-" + std::to_string(width)};
            }
            if (parts[idx] == "float") {
                if (width != 16 && width != 32 && width != 64) return std::nullopt;
                return NumericType{true, base, width, false, prefix + "float-" + std::to_string(width)};
            }
            if (parts[idx] == "bigfloat") {
                return NumericType{true, base, width, true, prefix + "bigfloat-" + std::to_string(width)};
            }
            return std::nullopt;
        }

        BasicValue parseBaseNumber(std::string_view digits, int base, const std::string& intType,
                                   const std::string& floatType, const Location& loc, bool neg, bool checkInt64) {
            if (digits.empty()) fail(loc, "数字写得不对");
            const size_t dot = digits.find('.');
            if (dot != std::string_view::npos) {
                if (digits.find('.', dot + 1) != std::string_view::npos) fail(loc, "数字写得不对");
                const std::string_view intPart = digits.substr(0, dot);
                const std::string_view fracPart = digits.substr(dot + 1);
                if (intPart.empty() || fracPart.empty()) fail(loc, "浮点数的小数点两边都要有数字");
                double value = 0.0;
                for (char c : intPart) {
                    const int d = digitValue(c);
                    if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                    value = value * (double)base + (double)d;
                }
                double place = 1.0 / (double)base;
                for (char c : fracPart) {
                    const int d = digitValue(c);
                    if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                    value += (double)d * place;
                    place /= (double)base;
                }
                if (!std::isfinite(value)) fail(loc, "浮点数超出范围");
                return makeFloatValue(neg ? -value : value, floatType);
            }
            const unsigned __int128 limit = checkInt64
                ? (neg ? (unsigned __int128)9223372036854775808ULL : (unsigned __int128)9223372036854775807ULL)
                : (neg ? ((unsigned __int128)1 << 127) : (((unsigned __int128)1 << 127) - 1));
            unsigned __int128 mag = 0;
            for (char c : digits) {
                const int d = digitValue(c);
                if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                if (mag > (limit - (unsigned __int128)d) / (unsigned __int128)base) {
                    fail(loc, checkInt64 ? "整数超出 int-64 范围" : "整数超出本阶段 128 位范围");
                }
                mag = mag * (unsigned __int128)base + (unsigned __int128)d;
            }
            __int128 value = neg ? -(__int128)mag : (__int128)mag;
            if (neg && mag == ((unsigned __int128)1 << 127)) value = -(__int128)(((unsigned __int128)1 << 127) - 1) - 1;
            return makeIntValue(value, intType);
        }

        BasicValue parseBasicNumberText(std::string_view raw, const Location& loc, bool neg) {
            if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X' || raw[1] == 'b' || raw[1] == 'B')) {
                const bool hex = raw[1] == 'x' || raw[1] == 'X';
                const std::string prefix = hex ? "hex-" : "binary-";
                return parseBaseNumber(raw.substr(2), hex ? 16 : 2, prefix + "int-64", prefix + "float-64", loc, neg, true);
            }
            const size_t hash = raw.find('#');
            if (hash != std::string_view::npos) {
                int base = 0;
                if (!parseDecimalInt(raw.substr(0, hash), base) || base < 2 || base > 36) fail(loc, "任意进制的底数应为 2 到 36");
                const std::string prefix = "base-" + std::to_string(base) + "-";
                return parseBaseNumber(raw.substr(hash + 1), base, prefix + "int-64", prefix + "float-64", loc, neg, true);
            }
            if (raw.find('.') != std::string_view::npos) {
                const size_t dot = raw.find('.');
                if (dot == 0 || dot + 1 >= raw.size() || raw.find('.', dot + 1) != std::string_view::npos) {
                    fail(loc, "浮点数的小数点两边都要有数字");
                }
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (i == dot) continue;
                    if (raw[i] < '0' || raw[i] > '9') fail(loc, "数字写得不对");
                }
                const std::string text(raw);
                char* end = nullptr;
                const double value = std::strtod(text.c_str(), &end);
                if (end != text.c_str() + text.size() || !std::isfinite(value)) fail(loc, "浮点数超出范围");
                return makeFloatValue(neg ? -value : value, "float-64");
            }
            if (raw.empty()) fail(loc, "数字写得不对");
            for (char c : raw) if (c < '0' || c > '9') fail(loc, "数字写得不对");
            return parseBaseNumber(raw, 10, "int-64", "float-64", loc, neg, true);
        }

        std::string decodeStringToken(const Token& token) {
            if (token.unterminated) fail(locOf(token), "字符串没有结束（缺少结束的引号）");
            const std::string_view raw = token.text;
            std::string out;
            out.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] != '\\') { out.push_back(raw[i]); continue; }
                if (i + 1 >= raw.size()) fail(locOf(token), "字符串没有结束（缺少结束的引号）");
                const char e = raw[++i];
                switch (e) {
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case '0': out.push_back('\0'); break;
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 39: out.push_back(39); break;
                    default: fail(locOf(token), "字符串里不认识的转义");
                }
            }
            return out;
        }

        BasicValue negateBasicValue(const BasicValue& v, const Location& loc) {
            if (v.kind == BasicKind::Int) {
                __int128 x = 0;
                if (!parseI128Text(v.intText, x)) fail(loc, "整数超出范围");
                if (x == -(__int128)(((unsigned __int128)1 << 127) - 1) - 1) fail(loc, "整数超出范围");
                return makeIntValue(-x, v.type);
            }
            if (v.kind == BasicKind::Float) return makeFloatValue(-v.floatValue, v.type);
            fail(loc, "赋的值只能写字面量、变量名或字面量转换");
        }

        BasicValue parseNumericText(const std::string& text, const Location& loc) {
            if (text.empty()) fail(loc, "文字不是数字");
            if (text[0] == '-') return parseBasicNumberText(std::string_view(text).substr(1), loc, true);
            if (text[0] == '+') return parseBasicNumberText(std::string_view(text).substr(1), loc, false);
            return parseBasicNumberText(text, loc, false);
        }

        BasicValue convertToNumeric(const BasicValue& arg, const NumericType& ti, const Location& loc) {
            BasicValue cur = arg;
            if (cur.kind == BasicKind::String) cur = parseNumericText(cur.text, loc);
            if (ti.isFloat) {
                double v = 0.0;
                if (cur.kind == BasicKind::Int) {
                    __int128 x = 0;
                    if (!parseI128Text(cur.intText, x)) fail(loc, "超出 " + ti.canonical + " 范围");
                    v = (double)x;
                } else if (cur.kind == BasicKind::Float) {
                    v = cur.floatValue;
                } else if (cur.kind == BasicKind::Bool) {
                    v = cur.boolValue ? 1.0 : 0.0;
                } else if (cur.kind == BasicKind::None) {
                    v = 0.0;
                } else {
                    fail(loc, "这个值不能转成 " + ti.canonical);
                }
                if (ti.width == 16 && (v > 65504.0 || v < -65504.0)) fail(loc, "超出 " + ti.canonical + " 范围");
                if (ti.width == 32) v = (double)(float)v;
                if (!std::isfinite(v)) fail(loc, "超出 " + ti.canonical + " 范围");
                return makeFloatValue(v, ti.canonical);
            }
            __int128 v = 0;
            if (cur.kind == BasicKind::Int) {
                if (!parseI128Text(cur.intText, v)) fail(loc, "超出 " + ti.canonical + " 范围");
            } else if (cur.kind == BasicKind::Float) {
                const double d = cur.floatValue;
                const double hi = 170141183460469231731687303715884105728.0;
                if (!std::isfinite(d) || d >= hi || d < -hi) fail(loc, "超出 " + ti.canonical + " 范围");
                v = (__int128)d;
            } else if (cur.kind == BasicKind::Bool) {
                v = cur.boolValue ? 1 : 0;
            } else if (cur.kind == BasicKind::None) {
                v = 0;
            } else {
                fail(loc, "这个值不能转成 " + ti.canonical);
            }
            if (!fitsIntWidth(v, ti)) fail(loc, "超出 " + ti.canonical + " 范围");
            return makeIntValue(v, ti.canonical);
        }

        bool isConversionStart() const {
            if (peek().kind != Token::Word || !isSymbol("(", 1) || peek(1).spaced) return false;
            const std::string_view name = peek().text;
            if (name == "bool" || name == "str" || name == "type" || name == "number" || name == "bytes" || name == "len" ||
                name == "chr" || name == "ord" || name == "hex" || name == "bin" || name == "frombase" || name == "tobase") {
                return true;
            }
            return parseNumericType(name).has_value();
        }

        BasicValue parseConversionCall() {
            const Location at = locOf(peek());
            const std::string name(take().text);
            expectSymbol("(");
            std::vector<BasicValue> args;
            if (!isSymbol(")")) {
                while (true) {
                    std::optional<BasicValue> arg = parseBasicPrimary();
                    if (!arg) fail(locOf(peek()), "转换的参数只能写字面量");
                    args.push_back(std::move(*arg));
                    if (!isSymbol(",")) break;
                    ++pos;
                }
            }
            expectSymbol(")");
            const auto needArgs = [&](size_t n) {
                if (args.size() != n) fail(at, name + " 需要 " + std::to_string(n) + " 个参数");
            };
            if (const std::optional<NumericType> ti = parseNumericType(name)) {
                needArgs(1);
                return convertToNumeric(args[0], *ti, at);
            }
            if (name == "bool") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String) fail(at, "无法将字符串转化为bool");
                BasicValue out;
                out.kind = BasicKind::Bool;
                out.type = "bool";
                if (a.kind == BasicKind::Bool) out.boolValue = a.boolValue;
                else if (a.kind == BasicKind::None) out.boolValue = false;
                else if (a.kind == BasicKind::Int) { __int128 x = 0; out.boolValue = parseI128Text(a.intText, x) && x != 0; }
                else if (a.kind == BasicKind::Float) out.boolValue = a.floatValue != 0.0;
                else fail(at, "这个值不能转成 bool");
                return out;
            }
            if (name == "str") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String || a.kind == BasicKind::Int) return makeStringValue(a.kind == BasicKind::String ? a.text : a.intText);
                if (a.kind == BasicKind::Float) return makeStringValue(formatDouble(a.floatValue));
                if (a.kind == BasicKind::Bytes) {
                    if (!validUtf8(a.text)) fail(at, "字节不是合法 UTF-8");
                    return makeStringValue(a.text);
                }
                if (a.kind == BasicKind::Bool) return makeStringValue(a.boolValue ? "true" : "false");
                return makeStringValue("none");
            }
            if (name == "type") {
                needArgs(1);
                return makeStringValue(args[0].type);
            }
            if (name == "number") {
                needArgs(1);
                if (args[0].kind != BasicKind::String) fail(at, "number 的参数应为字符串");
                try {
                    return parseNumericText(args[0].text, at);
                } catch (const Error&) {
                    BasicValue out;
                    return out;
                }
            }
            if (name == "bytes") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::String || a.kind == BasicKind::Bytes) return makeBytesValue(a.text);
                if (a.kind == BasicKind::Int) {
                    __int128 x = 0;
                    if (!parseI128Text(a.intText, x) || x < 0 || x > 1000000) fail(at, "bytes 的整数参数应为 0 到 1000000");
                    return makeBytesValue(std::string((size_t)x, '\0'));
                }
                fail(at, "这个值不能转成 bytes");
            }
            if (name == "len") {
                needArgs(1);
                const BasicValue& a = args[0];
                if (a.kind == BasicKind::Bytes) return makeIntValue((__int128)a.text.size(), "int-64");
                if (a.kind == BasicKind::String) {
                    size_t count = 0;
                    if (!validUtf8(a.text, &count)) fail(at, "字符串不是合法 UTF-8");
                    return makeIntValue((__int128)count, "int-64");
                }
                fail(at, "len 的参数应为字符串或字节");
            }
            if (name == "chr") {
                needArgs(1);
                if (args[0].kind != BasicKind::Int) fail(at, "chr 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x) || x < 0 || x > 0x10FFFF) fail(at, "chr 的参数超出字符范围");
                const uint32_t cp = (uint32_t)x;
                if (cp >= 0xD800 && cp <= 0xDFFF) fail(at, "chr 的参数超出字符范围");
                return makeStringValue(encodeUtf8(cp));
            }
            if (name == "ord") {
                needArgs(1);
                if (args[0].kind != BasicKind::String) fail(at, "ord 的参数应为字符串");
                uint32_t cp = 0;
                size_t len = 0;
                if (!decodeFirstCodepoint(args[0].text, cp, len)) fail(at, "ord 的参数应为非空的合法 UTF-8 字符串");
                return makeIntValue((__int128)cp, "int-64");
            }
            if (name == "hex" || name == "bin") {
                needArgs(1);
                if (args[0].kind != BasicKind::Int) fail(at, name + " 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x)) fail(at, name + " 的参数超出范围");
                const bool neg = x < 0;
                unsigned __int128 mag = neg ? (unsigned __int128)(-(x + 1)) + 1 : (unsigned __int128)x;
                const unsigned base = name == "hex" ? 16 : 2;
                std::string digits = "0";
                if (mag != 0) {
                    digits.clear();
                    while (mag > 0) {
                        const unsigned d = (unsigned)(mag % base);
                        digits.push_back(d < 10 ? char('0' + d) : char('a' + d - 10));
                        mag /= base;
                    }
                    std::reverse(digits.begin(), digits.end());
                }
                return makeStringValue(neg ? "-" + digits : digits);
            }
            if (name == "frombase" || name == "tobase") {
                needArgs(2);
                if (args[1].kind != BasicKind::Int) fail(at, name + " 的底数应为整数");
                __int128 bx = 0;
                if (!parseI128Text(args[1].intText, bx) || bx < 2 || bx > 36) fail(at, name + " 的底数应为 2 到 36");
                const int base = (int)bx;
                if (name == "frombase") {
                    if (args[0].kind != BasicKind::String) fail(at, "frombase 的参数应为字符串");
                    std::string text = args[0].text;
                    bool neg = false;
                    if (!text.empty() && text[0] == '-') { neg = true; text.erase(text.begin()); }
                    const unsigned __int128 limit = neg ? (unsigned __int128)9223372036854775808ULL : (unsigned __int128)9223372036854775807ULL;
                    unsigned __int128 mag = 0;
                    if (text.empty()) fail(at, "frombase 的文字写得不对");
                    for (char c : text) {
                        const int d = digitValue(c);
                        if (d < 0 || d >= base) fail(at, "frombase 的数字超出这个进制的范围");
                        if (mag > (limit - (unsigned __int128)d) / (unsigned __int128)base) fail(at, "整数超出 int-64 范围");
                        mag = mag * (unsigned __int128)base + (unsigned __int128)d;
                    }
                    __int128 v = neg ? -(__int128)mag : (__int128)mag;
                    return makeIntValue(v, "int-64");
                }
                if (args[0].kind != BasicKind::Int) fail(at, "tobase 的参数应为整数");
                __int128 x = 0;
                if (!parseI128Text(args[0].intText, x)) fail(at, "tobase 的参数超出范围");
                const bool neg = x < 0;
                unsigned __int128 mag = neg ? (unsigned __int128)(-(x + 1)) + 1 : (unsigned __int128)x;
                std::string digits = "0";
                if (mag != 0) {
                    digits.clear();
                    while (mag > 0) {
                        const unsigned d = (unsigned)(mag % (unsigned)base);
                        digits.push_back(d < 10 ? char('0' + d) : char('a' + d - 10));
                        mag /= (unsigned)base;
                    }
                    std::reverse(digits.begin(), digits.end());
                }
                return makeStringValue(neg ? "-" + digits : digits);
            }
            fail(at, "赋的值只能写字面量、变量名或字面量转换");
        }
        std::optional<BasicValue> parseBasicPrimary() {
            if (isSymbol("-")) {
                const Location at = locOf(peek());
                ++pos;
                std::optional<BasicValue> inner = parseBasicPrimary();
                if (!inner) fail(at, "赋的值只能写字面量、变量名或字面量转换");
                return negateBasicValue(*inner, at);
            }
            const Token& t = peek();
            if (t.kind == Token::Number) {
                const Location at = locOf(t);
                const std::string raw(take().text);
                return parseBasicNumberText(raw, at, false);
            }
            if (t.kind == Token::String) {
                const Token st = take();
                return makeStringValue(decodeStringToken(st));
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false") {
                    BasicValue out;
                    out.kind = BasicKind::Bool;
                    out.type = "bool";
                    out.boolValue = t.text == "true";
                    ++pos;
                    return out;
                }
                if (t.text == "none") {
                    ++pos;
                    return BasicValue{};
                }
                if (isConversionStart()) return parseConversionCall();
            }
            return std::nullopt;
        }


        // ------- 表达式层（第 1、2、6 篇） -------
        int stmtFunc_ = -1;  // 当前语句解析所在函数（-1 = 段落顶层/文件顶层），表达式上下文用
        int exprNest_ = 0;   // parseExpression 下降递归层数（括号/调用/索引/一元嵌套）
        std::vector<int> exprDepth_;  // 与 out.exprs 平行：每表达式子树深度（mkExpr 时按子节点算）
        std::vector<std::pair<std::string, std::vector<std::string>>> importAliases_;  // 解析期 import 别名表（from 语法展开用）
        std::string ctxSeg() const {
            return stmtFunc_ >= 0 ? out.functions[(size_t)stmtFunc_].segment : currentFull;
        }
        int ctxBlock() const {
            return stmtFunc_ >= 0 ? out.functions[(size_t)stmtFunc_].blockId : stack.back().blockId;
        }
        int mkExpr(Expr&& e) {
            e.seg = ctxSeg();
            e.blockId = ctxBlock();
            e.encFunc = stmtFunc_;
            // 子树深度：子节点先建后挂（a/b/args 下标必小于本节点）。下游检查/代码生成按 AST 递归走，
            // 无括号长链（1+1+…）解析不吃层数、深度可达数千——建树时超限即干净报错，免栈溢出崩溃。
            // 括号类下降深度另由 parseExpression 的 exprNest_ 守卫（下降先于建树触底）。
            int depth = 1;
            const auto childDepth = [&](int c) {
                if (c >= 0 && c < (int)exprDepth_.size()) depth = std::max(depth, exprDepth_[(size_t)c] + 1);
            };
            childDepth(e.a);
            childDepth(e.b);
            for (const int c : e.args) childDepth(c);
            if (depth > 1000) fail(e.location, "表达式嵌套过深（超过 1000 层）");
            exprDepth_.push_back(depth);
            out.exprs.push_back(std::move(e));
            return (int)out.exprs.size() - 1;
        }
        int mkLiteral(const BasicValue& v, const Location& at) {
            Expr e;
            e.kind = ExprKind::Literal;
            e.location = at;
            e.basicKind = v.kind;
            e.basicType = v.type;
            e.intText = v.intText;
            e.floatValue = v.floatValue;
            e.boolValue = v.boolValue;
            e.textValue = v.text;
            return mkExpr(std::move(e));
        }
        // 箭头运行 token 的箭头串（全由 ↑/↓ 码点组成的 Symbol 文本）；非运行返回空串
        static std::string arrowRunText(std::string_view t) {
            if (t.empty()) return {};
            std::string out;
            for (size_t i = 0; i < t.size();) {
                const auto c = static_cast<unsigned char>(t[i]);
                if (c == 0xE2 && i + 2 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x86) {
                    const unsigned char d = static_cast<unsigned char>(t[i + 2]);
                    if (d == 0x90 || d == 0x91 || d == 0x92 || d == 0x93) { out.append(t.substr(i, 3)); i += 3; continue; }
                }
                return {};
            }
            return out;
        }
        static int countArrowChar(const std::string& run, char ty) {
            // ty: 'u' 只数 ↑，'d' 只数 ↓
            int n = 0;
            for (size_t i = 0; i + 2 < run.size(); i += 3) {
                const unsigned char d = static_cast<unsigned char>(run[i + 2]);
                if ((ty == 'u' && d == 0x91) || (ty == 'd' && d == 0x93)) ++n;
            }
            return n;
        }
        bool isArrowRunAt(size_t k) const { return peek(k).kind == Token::Symbol && !arrowRunText(peek(k).text).empty(); }
        // 绝对下标访问（扫描函数用；peek/isSymbol 是相对 pos 的偏移，勿混用）
        const Token& tokAt(size_t i) const { return tokens[std::min(i, tokens.size() - 1)]; }
        bool symAt(size_t i, const char* t) const { const Token& tk = tokAt(i); return tk.kind == Token::Symbol && tk.text == t; }
        bool nameAtAbs(size_t i) const { const Token& tk = tokAt(i); return tk.kind == Token::Word && !isReservedName(tk.text); }
        bool arrowRunAtAbs(size_t i) const { const Token& tk = tokAt(i); return tk.kind == Token::Symbol && !arrowRunText(tk.text).empty(); }
        // 语句起始词（表达式右值/操作数不能以它开头）：print/if/while/switch/json/global/…
        bool isStmtStarterWord(std::string_view w) const {
            return w == "print" || w == "if" || w == "while" || w == "switch" || w == "else" || w == "json" ||
                   w == "global" || w == "struct" || w == "enum" || w == "module" || w == "import" ||
                   w == "unimport" || w == "extern" || w == "case";
        }
        bool canStartExprAt(size_t k) const {
            const Token& t = peek(k);
            if (t.kind == Token::Number || t.kind == Token::String) return true;
            if (t.kind == Token::Word) return !isStmtStarterWord(t.text);
            if (t.kind == Token::Symbol) {
                return t.text == "(" || t.text == "@" || t.text == "-" || t.text == "!";
            }
            return false;
        }
        // 从 pos 起扫描一个「单位」（主表达式 + []/./移位后缀，但不含 ↑↓ 箭头链）的结束下标；
        // 扫不完整返回 npos。用于箭头链的「操作数是否被后续箭头截断」判定。
        size_t scanUnitEnd(size_t p) const {
            const Token& t = tokAt(p);
            size_t q = npos;
            if (t.kind == Token::Number || t.kind == Token::String) {
                q = p + 1;
            } else if (t.kind == Token::Word) {
                q = p + 1;
                while (symAt(q, ".") && tokAt(q + 1).kind == Token::Word) q += 2;
                if (symAt(q, "(") && !tokAt(q).spaced) {
                    int depth = 0;
                    size_t r = q;
                    while (tokAt(r).kind != Token::End) {
                        if (symAt(r, "(")) ++depth;
                        else if (symAt(r, ")") && --depth == 0) { ++r; break; }
                        ++r;
                    }
                    if (depth != 0) return npos;
                    q = r;
                }
            } else if (t.kind == Token::Symbol && t.text == "(") {
                int depth = 0;
                size_t r = p;
                while (tokAt(r).kind != Token::End) {
                    if (symAt(r, "(")) ++depth;
                    else if (symAt(r, ")") && --depth == 0) { ++r; break; }
                    ++r;
                }
                if (depth != 0) return npos;
                q = r;
            } else if (t.kind == Token::Symbol && t.text == "@") {
                q = p + 1;
                while (tokAt(q).kind != Token::End && !symAt(q, "@")) ++q;
                if (!symAt(q, "@")) return npos;
                ++q;
            } else if (t.kind == Token::Symbol && t.text == "-") {
                return scanUnitEnd(p + 1);
            } else {
                return npos;
            }
            while (true) {
                if (symAt(q, "[")) {
                    int depth = 0;
                    size_t r = q;
                    while (tokAt(r).kind != Token::End) {
                        if (symAt(r, "[")) ++depth;
                        else if (symAt(r, "]") && --depth == 0) { ++r; break; }
                        ++r;
                    }
                    if (depth != 0) return npos;
                    q = r;
                    continue;
                }
                if (symAt(q, ".") && tokAt(q + 1).kind == Token::Word) { q += 2; continue; }
                if (tokAt(q).kind == Token::Symbol) {
                    const std::string_view tx = tokAt(q).text;
                    if (tx == "←←" || tx == "→→" || tx == "←←←" || tx == "→→→") {
                        ++q;
                        if (tokAt(q).kind == Token::Number && !tokAt(q).spaced) ++q;
                        continue;
                    }
                }
                break;
            }
            return q;
        }
        bool unitFollowedByArrow(size_t p) const {
            const size_t q = scanUnitEnd(p);
            return q != npos && arrowRunAtAbs(q);
        }
        struct ExprOpts {
            bool condArrows = false;   // if 条件中单个 →/← 是比较（> 与 <）
            bool eqIsCompare = true;   // 单个 = 是相等比较（条件）；句子层为 false（赋值在外层判）
            bool rangeArrows = false;  // while 条件里单个 →/← 是范围方向符，箭头链不得吃
            bool noArrowTail = false;  // 参数默认式在方向箭头前：结尾的 ↓/↑ 是方向符，不得作移位链吃掉
        };
        int parseExpression(const ExprOpts& opts) {
            // 下降递归守卫：括号/实参/下标/一元层层递归调用本函数，深度 ~900 即栈溢出（实测）；
            // 超 512 干净报错（正常代码嵌套远小于此；子树总深度在 mkExpr 另限 1000 覆盖长链）。
            struct NestGuard {
                Parser& p;
                ~NestGuard() { --p.exprNest_; }
            };
            if (++exprNest_ > 512) fail(locOf(peek()), "表达式嵌套过深（超过 512 层）");
            NestGuard guard{*this};
            return parseOrLevel(opts);
        }
        int parseOrLevel(const ExprOpts& opts) {
            int left = parseAndLevel(opts);
            while (isSymbol("|") && isSymbol("|", 1)) {
                const Location at = locOf(peek());
                pos += 2;
                const int right = parseAndLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::Or; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }
        int parseAndLevel(const ExprOpts& opts) {
            int left = parseEqLevel(opts);
            while (isSymbol("&") && isSymbol("&", 1)) {
                const Location at = locOf(peek());
                pos += 2;
                const int right = parseEqLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::And; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }
        // == / != 一层（低于关系层）；单 = 在 eqIsCompare 时同 ==（条件中）
        int parseEqLevel(const ExprOpts& opts) {
            int left = parseRelLevel(opts);
            while (true) {
                uint8_t cmp = 0;
                bool take = false;
                if (isSymbol("=") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Eq; take = true; }
                else if (isSymbol("!") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Ne; take = true; }
                else if (opts.eqIsCompare && isSymbol("=")) { cmp = (uint8_t)CmpOp::Eq; take = true; }
                if (!take) break;
                const Location at = locOf(peek());
                pos += (cmp == (uint8_t)CmpOp::Eq && isSymbol("=", 1) && peek().text == "=") ? 2 : (isSymbol("!", 0) ? 2 : 1);
                // 上面取法对单 = 不进 == 分支；若误入 == 而实为单 =，两分支条件已互斥，这里按实际记号复核：
                const int right = parseRelLevel(opts);
                Expr e; e.kind = ExprKind::Compare; e.location = at; e.args = {left, right};
                e.ops = {cmp};
                left = mkExpr(std::move(e));
            }
            return left;
        }
        // < <= > >= 与（条件中）→← 连续比较链：每一对都要同类型
        int parseRelLevel(const ExprOpts& opts) {
            int first = parseAddLevel(opts);
            std::vector<int> operands{first};
            std::vector<uint8_t> cmps;
            while (true) {
                uint8_t cmp = 0;
                size_t takeN = 0;
                if (isSymbol("<") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Le; takeN = 2; }
                else if (isSymbol(">") && isSymbol("=", 1)) { cmp = (uint8_t)CmpOp::Ge; takeN = 2; }
                else if (isSymbol("<")) { cmp = (uint8_t)CmpOp::Lt; takeN = 1; }
                else if (isSymbol(">")) { cmp = (uint8_t)CmpOp::Gt; takeN = 1; }
                else if (opts.condArrows && isSymbol("→")) { cmp = (uint8_t)CmpOp::Gt; takeN = 1; }
                else if (opts.condArrows && isSymbol("←")) { cmp = (uint8_t)CmpOp::Lt; takeN = 1; }
                if (takeN == 0) break;
                const Location at = locOf(peek());
                (void)at;
                pos += takeN;
                cmps.push_back(cmp);
                operands.push_back(parseAddLevel(opts));
            }
            if (cmps.empty()) return first;
            Expr e; e.kind = ExprKind::Compare; e.location = out.exprs[(size_t)first].location;
            e.args = std::move(operands);
            e.ops = std::move(cmps);
            return mkExpr(std::move(e));
        }
        int parseAddLevel(const ExprOpts& opts) {
            int left = parseMulLevel(opts);
            while (isSymbol("+") || isSymbol("-")) {
                const Location at = locOf(peek());
                const bool sub = isSymbol("-");
                ++pos;
                const int right = parseMulLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)(sub ? BinOp::Sub : BinOp::Add); e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }
        // * / // % 与 /↑（整除）、*↑（乘方，见 parsePowLevel）
        int parseMulLevel(const ExprOpts& opts) {
            int left = parseUnaryLevel(opts);
            while (true) {
                BinOp op;
                size_t takeN = 1;
                if (isSymbol("*")) {
                    op = BinOp::Mul;
                } else if (isSymbol("/") && isArrowRunAt(1) && peek(1).text == "↑") {
                    op = BinOp::DivInt; takeN = 2;
                } else if (isSymbol("/") && isSymbol("/", 1) && !peek().spaced && !peek(1).spaced) {
                    op = BinOp::DivInt; takeN = 2;  // 7//2：// 两边紧挨操作数才是整除
                } else if (isSymbol("/")) {
                    op = BinOp::DivReal;
                } else if (isSymbol("%")) {
                    op = BinOp::Mod;
                } else {
                    break;
                }
                const Location at = locOf(peek());
                pos += takeN;
                const int right = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)op; e.location = at; e.a = left; e.b = right;
                left = mkExpr(std::move(e));
            }
            return left;
        }
        int parseUnaryLevel(const ExprOpts& opts) {
            if (isSymbol("-")) {
                const Location at = locOf(peek());
                ++pos;
                // -数字 直接折叠为负字面量（使 -9223372036854775808 可写）；
                // 后跟 ** 时不折叠，保持 -2**2 = -(2**2) 的优先级。
                if (peek().kind == Token::Number &&
                    !(isSymbol("*", 1) && (isSymbol("*", 2) || (isArrowRunAt(2) && peek(2).text == "↑")))) {
                    BasicValue v = parseBasicNumberText(peek().text, at, true);
                    ++pos;
                    return mkLiteral(v, at);
                }
                const int inner = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Unary; e.op = (uint8_t)UnOp::Neg; e.location = at; e.a = inner;
                return mkExpr(std::move(e));
            }
            if (isSymbol("!")) {
                const Location at = locOf(peek());
                ++pos;
                const int inner = parseUnaryLevel(opts);
                Expr e; e.kind = ExprKind::Unary; e.op = (uint8_t)UnOp::Not; e.location = at; e.a = inner;
                return mkExpr(std::move(e));
            }
            if (isArrowRunAt(0)) fail(locOf(peek()), "箭头不能写在表达式前面");
            return parsePowLevel(opts);
        }
        // **（与 *↑）右结合，且先于取负：-2**2 = -(2**2)
        int parsePowLevel(const ExprOpts& opts) {
            int left = parsePostfixPrimary(opts);
            size_t takeN = 0;
            if (isSymbol("*") && isSymbol("*", 1)) takeN = 2;
            else if (isSymbol("*") && isArrowRunAt(1) && peek(1).text == "↑") takeN = 2;
            if (takeN == 0) return left;
            const Location at = locOf(peek());
            pos += takeN;
            const int right = parseUnaryLevel(opts);
            Expr e; e.kind = ExprKind::Binary; e.op = (uint8_t)BinOp::Pow; e.location = at; e.a = left; e.b = right;
            return mkExpr(std::move(e));
        }
        int parsePostfixPrimary(const ExprOpts& opts) {
            int node = parsePrimaryCore(opts);
            return parsePostfixTail(node, !opts.noArrowTail, opts.rangeArrows);
        }
        // 实参括号：peek 在 '('（已确认紧挨）；具名实参 名=表达式
        std::pair<std::vector<int>, std::vector<std::string>> parseCallArgs() {
            expectSymbol("(");
            std::vector<int> args;
            std::vector<std::string> names;
            if (!isSymbol(")")) {
                while (true) {
                    if (peek().kind == Token::Word && isSymbol("=", 1) && !isSymbol("=", 2)) {
                        names.push_back(std::string(take().text));
                        ++pos;  // =
                    } else {
                        names.push_back("");
                    }
                    args.push_back(parseExpression(ExprOpts{}));
                    if (!isSymbol(",")) break;
                    ++pos;
                }
            }
            expectSymbol(")");
            return {std::move(args), std::move(names)};
        }
        int parsePrimaryCore(const ExprOpts& opts) {
            (void)opts;
            const Token& t = peek();
            const Location at = locOf(t);
            if (t.kind == Token::Number) {
                BasicValue v = parseBasicNumberText(t.text, at, false);
                ++pos;
                return mkLiteral(v, at);
            }
            if (t.kind == Token::String) {
                const Token st = take();
                return mkLiteral(makeStringValue(decodeStringToken(st)), at);
            }
            if (t.kind == Token::Symbol && t.text == "(") {
                ++pos;
                const int inner = parseExpression(ExprOpts{});
                expectSymbol(")");
                return inner;
            }
            if (t.kind == Token::Symbol && t.text == "@") {
                ++pos;
                Expr e; e.kind = ExprKind::Tuple; e.location = at;
                if (!isSymbol("@")) {
                    while (true) {
                        e.args.push_back(parseExpression(ExprOpts{}));
                        if (!isSymbol(",")) break;
                        ++pos;
                    }
                }
                expectSymbol("@");
                return mkExpr(std::move(e));
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false") {
                    BasicValue v; v.kind = BasicKind::Bool; v.type = "bool"; v.boolValue = t.text == "true";
                    ++pos;
                    return mkLiteral(v, at);
                }
                if (t.text == "none") {
                    ++pos;
                    return mkLiteral(BasicValue{}, at);
                }
                if (t.text == "variable" && isSymbol("(", 1) && !peek(1).spaced) {
                    pos += 2;
                    const int inner = parseFormalNameExpr();
                    expectSymbol(")");
                    return inner;
                }
                // 点分路径（名字步）与调用：步可以是名字或字符串字面量（A.str("x") 的转换形态）
                std::vector<std::string> parts;
                bool stringArgEnd = false;
                parts.push_back(std::string(take().text));
                while (true) {
                    if (isSymbol(".") && peek(1).kind == Token::Word) {
                        if (peek(1).spaced && false) break;
                        ++pos;
                        parts.push_back(std::string(take().text));
                        stringArgEnd = false;
                        continue;
                    }
                    if (isSymbol(".") && peek(1).kind == Token::String) {
                        ++pos;
                        parts.push_back(decodeStringToken(take()));
                        stringArgEnd = true;
                        continue;
                    }
                    break;
                }
                if (isSymbol("(") && !peek().spaced) {
                    auto [cargs, cnames] = parseCallArgs();
                    Expr e; e.kind = ExprKind::Call; e.location = at; e.parts = parts;
                    e.args = std::move(cargs); e.argNames = std::move(cnames);
                    e.pathStringArg = stringArgEnd;
                    int node = mkExpr(std::move(e));
                    // 链式方法步：type(x).len() —— 词后紧跟 .名字( 即以前结果为首参的调用
                    while (isSymbol(".") && peek(1).kind == Token::Word && isSymbol("(", 2) && !peek(2).spaced) {
                        ++pos;
                        const std::string mname(take().text);
                        auto [margs, mnames] = parseCallArgs();
                        Expr ce; ce.kind = ExprKind::Call; ce.location = at; ce.parts = {mname};
                        ce.args.push_back(node);
                        ce.argNames.push_back("");
                        for (size_t i = 0; i < margs.size(); ++i) { ce.args.push_back(margs[i]); ce.argNames.push_back(mnames[i]); }
                        node = mkExpr(std::move(ce));
                    }
                    return node;
                }
                if (stringArgEnd) fail(at, "点号后不能直接写字符串");
                Expr e; e.kind = ExprKind::Name; e.location = at; e.parts = std::move(parts);
                return mkExpr(std::move(e));
            }
            fail(at, "此处应为表达式");
        }
        // 形式名字表达式（variable(…) 内、赋值左值）：名字 + 紧挨的 ↑ 段链，展开为单个_variable 名；
        // 其后可带 [] 下标与 .名步（a↑b["x"]）。返回 Name（fromVariable）或上层 Index 节点。
        int parseFormalNameExpr() {
            if (!isNameAt(0)) fail(locOf(peek()), "应为变量名");
            const std::string base(take().text);
            struct Seg { std::string run; int num = -1; std::string ident; };
            std::vector<Seg> segs;
            while (isArrowRunAt(0) && !peek().spaced) {
                Seg sg;
                sg.run = std::string(take().text);
                if (countArrowChar(sg.run, 'd') > 0) fail(locOf(peek()), "左边的箭头只能有 ↑");
                if (peek().kind == Token::Number && !peek().spaced) {
                    const std::string numText(peek().text);
                    if (numText.find_first_not_of("0123456789") == std::string::npos) {
                        long long d = 0;
                        for (char c : numText) { d = d * 10 + (c - '0'); if (d > 1000000) fail(locOf(peek()), "形式名字太长"); }
                        sg.num = (int)d;
                        ++pos;
                    }
                } else if (peek().kind == Token::Word && !peek().spaced) {
                    sg.ident = std::string(take().text);
                }
                segs.push_back(std::move(sg));
            }
            std::string expanded = base;
            for (const Seg& sg : segs) {
                const int k = countArrowChar(sg.run, 'u');
                if (!sg.ident.empty()) {
                    expanded += sg.run + sg.ident;
                } else {
                    const int d = sg.num < 0 ? 1 : sg.num;
                    const int reps = (k == 1 ? d : d - 1);
                    std::string unit;
                    for (int i = 1; i < k; ++i) unit += "↑";
                    unit += base;
                    for (int i = 0; i < reps; ++i) expanded += unit;
                }
            }
            Expr e; e.kind = ExprKind::Name; e.location = locOf(peek());
            e.parts = {expanded};
            e.fromVariable = !segs.empty();
            int node = mkExpr(std::move(e));
            // 下标/点步（variable(a↑b["x"])）
            while (true) {
                if (isSymbol("[")) {
                    const Location sat = locOf(peek());
                    ++pos;
                    const int sub = parseExpression(ExprOpts{});
                    expectSymbol("]");
                    Expr ie; ie.kind = ExprKind::Index; ie.location = sat; ie.a = node; ie.b = sub;
                    node = mkExpr(std::move(ie));
                    continue;
                }
                if (isSymbol(".") && peek(1).kind == Token::Word) {
                    const Location sat = locOf(peek());
                    ++pos;
                    const std::string nm(take().text);
                    Expr ie; ie.kind = ExprKind::DotIndex; ie.location = sat; ie.a = node; ie.parts = {nm};
                    node = mkExpr(std::move(ie));
                    continue;
                }
                break;
            }
            return node;
        }
        // 后缀链：[]、.名、移位（←←/→→/←←←/→→→）、↑↓ 箭头链（arrows=true 时）
        int parsePostfixTail(int node, bool arrows, bool rangeArrows = false) {
            while (true) {
                if (isSymbol("[")) {
                    const Location at = locOf(peek());
                    ++pos;
                    const int sub = parseExpression(ExprOpts{});
                    expectSymbol("]");
                    Expr e; e.kind = ExprKind::Index; e.location = at; e.a = node; e.b = sub;
                    node = mkExpr(std::move(e));
                    continue;
                }
                if (isSymbol(".") && peek(1).kind == Token::Word) {
                    const Location at = locOf(peek());
                    ++pos;
                    const std::string nm(take().text);
                    Expr e; e.kind = ExprKind::DotIndex; e.location = at; e.a = node; e.parts = {nm};
                    node = mkExpr(std::move(e));
                    continue;
                }
                if (peek().kind == Token::Symbol) {
                    const std::string_view tx = peek().text;
                    const Location at = locOf(peek());
                    if (tx == "←←" || tx == "→→" || tx == "←←←" || tx == "→→→") {
                        const bool appendLike = tx == "←←←";
                        const bool removeLike = tx == "→→→";
                        ++pos;
                        Expr e; e.kind = ExprKind::Binary; e.location = at; e.a = node;
                        if (appendLike || removeLike) {
                            e.op = (uint8_t)(appendLike ? BinOp::Append : BinOp::RemoveFirst);
                            if (canStartExprAt(0) && !peek().spaced) e.b = parsePrimaryCore(ExprOpts{});
                        } else {
                            e.op = (uint8_t)(tx == "←←" ? BinOp::ShiftL : BinOp::ShiftR);
                            if (peek().kind == Token::Number && !peek().spaced) {
                                BasicValue v = parseBasicNumberText(peek().text, locOf(peek()), false);
                                ++pos;
                                e.b = mkLiteral(v, at);
                            }
                        }
                        node = mkExpr(std::move(e));
                        continue;
                    }
                }
                // 箭头链的箭头须与前一 token 同行：单独成行的 ↑（函数体内为返回语句）不被上一表达式吃掉；
                // 函数体内带空格的 ↑ 后紧跟 } / ; 时同样留给语句层（res=a/b ↑} 单行尾随返回形）。
                // 紧挨前一 token 的 ↑ 是运算符段：s↑} 为自增，不得被返回尾规则吃掉
                // （单语句函数体 inc{s↑} 曾因此只发 load 不写回，输出恒 0）。
                const bool arrowSameLine = pos == 0 || tokens[pos - 1].line == peek().line;
                const bool arrowReturnTail = inStmtCtx_ && stmtFunc_ >= 0 && peek().spaced && peek().text == "↑" &&
                    (peek(1).kind == Token::End || isSymbol("}", 1) || isSymbol(";", 1));
                if (arrows && arrowSameLine && !arrowReturnTail && isArrowRunAt(0) && !(rangeArrows && (peek().text == "→" || peek().text == "←"))) {
                    // 箭头链分段：段 = 左主式 + 箭头串 + 右操作数（紧挨、且该单位后没有续箭头时才 take）
                    std::vector<int> segs;
                    int lhs = node;
                    while (true) {
                        const Location at = locOf(peek());
                        const std::string run = std::string(take().text);
                        int operand = -1;
                        if (!peek().spaced && canStartExprAt(0) && !unitFollowedByArrow(pos)) {
                            operand = parsePrimaryCore(ExprOpts{});
                        }
                        Expr e; e.kind = ExprKind::ArrowSeg; e.location = at; e.a = lhs; e.b = operand; e.arrowRun = run;
                        const int segIdx = mkExpr(std::move(e));
                        segs.push_back(segIdx);
                        if (operand >= 0) break;
                        if (!canStartExprAt(0)) break;
                        // 下一段的左是下一个单位（主键 + []/点/移位后缀，不含箭头），
                        // 且该单位之后须紧跟箭头才续链：预读后无箭头则整单位退回，
                        // 否则独立语句（inc() 调用、b=false）会被链路预读吞掉丢失
                        // （fn_call_loop 的 inc() 曾因此不发、int 累加输出恒 0）。
                        const int savePos = pos;
                        const int saveExprs = (int)out.exprs.size();
                        const int saveCalls = (int)out.calls.size();
                        int nextLhs = parsePrimaryCore(ExprOpts{});
                        nextLhs = parsePostfixTail(nextLhs, false, rangeArrows);
                        if (!isArrowRunAt(0)) {
                            pos = savePos;
                            out.exprs.resize((size_t)saveExprs);
                            exprDepth_.resize((size_t)saveExprs);
                            out.calls.resize((size_t)saveCalls);
                            break;
                        }
                        lhs = nextLhs;
                        if (rangeArrows && (peek().text == "→" || peek().text == "←")) break;
                    }
                    if (segs.size() == 1) {
                        node = segs[0];
                    } else {
                        Expr e; e.kind = ExprKind::ArrowChain; e.location = out.exprs[(size_t)segs[0]].location;
                        e.args = std::move(segs);
                        node = mkExpr(std::move(e));
                    }
                    continue;
                }
                break;
            }
            return node;
        }

        void assignBasicValue(VarStmt& stmt, const BasicValue& v) {
            stmt.basicKind = v.kind;
            stmt.basicType = v.type;
            stmt.intText = v.intText;
            stmt.floatValue = v.floatValue;
            stmt.boolValue = v.boolValue;
            stmt.textValue = v.text;
            switch (v.kind) {
                case BasicKind::None: stmt.valueKind = VarValueKind::NoneLit; break;
                case BasicKind::Bool: stmt.valueKind = v.boolValue ? VarValueKind::TrueLit : VarValueKind::FalseLit; break;
                default: stmt.valueKind = VarValueKind::BasicLit; break;
            }
        }

        // 值是字面量/字面量转换/引用且紧跟语句尾时走旧字面量通道（错误文案与旧行为一致）；
        // 其余是一般表达式层（Expr 形态）。
        bool stmtEndAt(size_t k) const {
            if (k >= tokens.size()) return true;
            const Token& t = tokens[k];
            if (t.kind == Token::End) return true;
            if (t.kind == Token::Symbol && (t.text == ";" || t.text == "}" || t.text == ",")) return true;
            return k > 0 && t.line > tokens[k - 1].line;
        }
        bool isConversionStartAt(size_t p) const {
            if (tokAt(p).kind != Token::Word || !symAt(p + 1, "(") || tokAt(p + 1).spaced) return false;
            const std::string_view name = tokAt(p).text;
            if (name == "bool" || name == "str" || name == "type" || name == "number" || name == "bytes" || name == "len" ||
                name == "chr" || name == "ord" || name == "hex" || name == "bin" || name == "frombase" || name == "tobase") {
                return true;
            }
            return parseNumericType(name).has_value();
        }
        size_t basicLiteralSpanEnd(size_t p) const {
            const Token& t = tokAt(p);
            if (t.kind == Token::Number || t.kind == Token::String) return p + 1;
            if (t.kind == Token::Symbol && t.text == "-") return basicLiteralSpanEnd(p + 1);
            if (t.kind == Token::Symbol && t.text == "(") {
                const size_t inner = basicLiteralSpanEnd(p + 1);
                if (inner == npos) return npos;
                return symAt(inner, ")") ? inner + 1 : npos;
            }
            if (t.kind == Token::Word) {
                if (t.text == "true" || t.text == "false" || t.text == "none") return p + 1;
                if (isConversionStartAt(p)) {
                    if (basicLiteralSpanEnd(p + 2) == npos) return npos;
                    int depth = 0;
                    for (size_t r = p + 1; tokAt(r).kind != Token::End; ++r) {
                        if (symAt(r, "(")) ++depth;
                        else if (symAt(r, ")") && --depth == 0) return r + 1;
                    }
                    return npos;
                }
            }
            return npos;
        }
        bool valueLooksBasic() const {
            const size_t end = basicLiteralSpanEnd(pos);
            if (end != npos) return stmtEndAt(end);
            if (nameAtAbs(pos)) {
                size_t j = pos + 1;
                while (symAt(j, ".") && tokAt(j + 1).kind == Token::Word) j += 2;
                return stmtEndAt(j);
            }
            return false;
        }
        void parseVarValue(VarStmt& stmt) {
            const Location at = locOf(peek());
            const int eqLine = pos > 0 ? tokens[pos - 1].line : at.line;
            // 右值单写 global（同行、后不接变量名）：关键字作引用名（a=global 读变量 global）
            if (peek().kind == Token::Word && peek().text == "global" && peek().line == eqLine && !isNameAt(1)) {
                stmt.valueKind = VarValueKind::Ref;
                stmt.valueParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.valueParts.push_back(std::string(take().text));
                }
                if (isSymbol(";")) ++pos;
                return;
            }
            const bool clearPos = isSymbol(";") || isSymbol("}") || peek().kind == Token::End ||
                                  peek().line > eqLine ||
                                  (peek().kind == Token::Word && isStmtStarterWord(peek().text));
            if (clearPos) {  // a=; 清空
                stmt.valueKind = VarValueKind::Expr;
                stmt.clearValue = true;
                stmt.exprIndex = -1;
                if (isSymbol(";")) ++pos;
                return;
            }
            if (!valueLooksBasic()) {
                stmt.valueKind = VarValueKind::Expr;
                stmt.exprIndex = parseExpression(ExprOpts{});
                if (isSymbol(";")) ++pos;
                return;
            }
            if (std::optional<BasicValue> lit = parseBasicPrimary()) {
                assignBasicValue(stmt, *lit);
            } else if (peek().kind == Token::Word) {
                stmt.valueKind = VarValueKind::Ref;
                stmt.valueParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    stmt.valueParts.push_back(std::string(take().text));
                }
            } else {
                fail(at, "赋的值只能写字面量、变量名或字面量转换");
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
                if (isWord("extern")) {
                    // global extern 名：带 global 前缀的 extern 声明（函数体内直绑外层格）；
                    // 外层变量带 global 时函数内直接使用即可绑，extern 在此仅作显式声明
                    const Location at = locOf(peek());
                    ++pos;
                    if (!isNameAt(0)) fail(locOf(peek()), "extern 后应为变量名");
                    if (atTop) fail(at, "extern 只能在函数体内声明");
                    stmt.name = std::string(take().text);
                    checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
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
                    if (!isNameAt(0)) fail(locOf(peek()), "global 后应为变量名");
                    stmt.name = std::string(take().text);
                    checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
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
                }
            } else if (isWord("extern")) {
                const Location at = locOf(peek());
                ++pos;
                if (!isNameAt(0)) fail(locOf(peek()), "extern 后应为变量名");
                if (atTop) fail(at, "extern 只能在函数体内声明");
                stmt.name = std::string(take().text);
                checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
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
                if (stmt.lhsParts.size() == 1) checkNotDoc02Reserved(stmt.name, stmt.location, "变量名");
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
            if (inStmtCtx_) appendVarDeclStmt((int)out.variables.size() - 1);
        }

        void checkNotDoc02Reserved(const std::string& name, const Location& at, const char* what) const {
            if (isDoc02ReservedName(name)) fail(at, name + " 不能用作" + what);
        }
        bool inStmtCtx_ = false;  // 正在语句列表内解析（函数体/if/while/init/switch 体）
        void appendVarDeclStmt(int varIndex) {
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = out.variables[(size_t)varIndex].location;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = varIndex;
            out.stmts.push_back(std::move(st));
        }

        bool parenCallAhead() const {
            if (!isNameAt(0)) return false;
            size_t off = 0;
            off += 1;
            while (isSymbol(".", off) && peek(off + 1).kind == Token::Word) off += 2;
            return isSymbol("(", off) && !peek(off).spaced;
        }
        int pushStmtPlaceholder(StmtKind kind, const Location& at) {
            Stmt st;
            st.kind = kind;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            out.stmts.push_back(std::move(st));
            return (int)out.stmts.size() - 1;
        }
        int mkStmt(StmtKind kind, const Location& at, int expr) {
            const int idx = pushStmtPlaceholder(kind, at);
            out.stmts[(size_t)idx].expr = expr;
            return idx;
        }
        // 条件头扫描：返回首个深度 0 的 ';'（初始化分隔）或 '{' 的下标与「; 是否存在」
        std::pair<size_t, bool> scanHeaderSep() const {
            int depth = 0;
            for (size_t i = pos; tokAt(i).kind != Token::End; ++i) {
                const Token& t = tokAt(i);
                if (t.kind != Token::Symbol) continue;
                if (t.text == "(" || t.text == "[") ++depth;
                else if (t.text == "{") { if (depth == 0) return {i, false}; ++depth; }
                else if (t.text == ")" || t.text == "]" || t.text == "}") { if (depth == 0) return {i, false}; --depth; }
                else if (t.text == ";" && depth == 0) return {i, true};
            }
            return {npos, false};
        }
        bool switchFall_ = false;  // switch 体内的单独 ↓（继续下一个 case）标记
        void parseStmtList(const StmtCtx& cx) {
            const bool saved = inStmtCtx_;
            inStmtCtx_ = true;
            while (true) {
                while (isSymbol(";") || isSymbol(",")) ++pos;
                if (peek().kind == Token::End) fail(locOf(peek()), "应为 '}'");
                if (isSymbol("}")) break;
                if (cx.stopAtCase && isWord("case")) break;
                parseOneStmt(cx);
            }
            inStmtCtx_ = saved;
        }
        void parseOneStmt(const StmtCtx& cx) {
            if (isSymbol(";") || isSymbol(",")) { ++pos; return; }
            if (isSymbol("↓")) { ++pos; switchFall_ = true; return; }
            if (stmtFunc_ >= 0 && isSymbol("↑")) {
                // 函数体内单独一行 ↑（后无同行名字）= 按函数头输出直接返回（早退）；
                // ↑名 同行仍是导出变量声明，段落顶层单独 ↑ 仍是导出开关（走主循环），互不冲突
                const Token& nx = peek(1);
                if (nx.kind == Token::End || nx.line != peek().line || nx.text == "}" || isSymbol(";", 1)) {
                    const Location at2 = locOf(peek());
                    ++pos;
                    mkStmt(StmtKind::ReturnStmt, at2, -1);
                    return;
                }
            }
            const Location at = locOf(peek());
            if (isWord("delete") && peek(1).kind == Token::Word && peek(1).line == peek().line) {
                // delete 名：释放该变量堆指针并置 none（登记保留，再赋值重新分配；未声明变量无事发生）
                // 目标存为 Name 表达式，绑定解析与代码生成复用普通名字通道（局格/全局格）
                ++pos;
                Expr ne; ne.kind = ExprKind::Name; ne.location = locOf(peek());
                ne.parts = {std::string(take().text)};
                const int ni = mkExpr(std::move(ne));
                mkStmt(StmtKind::DeleteStmt, at, ni);
                out.stmts.back().deleteName = out.exprs[(size_t)ni].parts[0];
                return;
            }
            if (isWord("print")) {
                ++pos;
                const int e = parseExpression(ExprOpts{});
                mkStmt(StmtKind::PrintStmt, at, e);
                return;
            }
            if (isWord("if")) { parseIfStmt(); return; }
            if (isWord("while")) { parseWhileStmt(); return; }
            if (isWord("forever") && isSymbol("{", 1)) { parseForeverStmt(); return; }
            if (isWord("switch")) { parseSwitchStmt(); return; }
            if (functionDefStartV2()) {
                if (!cx.allowDef) fail(at, "if/while 块里不能定义函数");
                parseFunctionDef();
                return;
            }
            if (importStartAt(0)) { parseImport(stmtFunc_); return; }
            if (isWord("unique") && (isSymbol("*", 1) || isWord("unsafe", 1))) { parseUniqueStmt(); return; }
            if (isWord("unsafe") && (isSymbol("*", 1) || isWord("unique", 1))) { parseUnsafeStmt(); return; }
            if (isSymbol("{")) {
                // 裸块语句：块内语句按当前上下文展开（归属同外层）
                ++pos;
                parseStmtList(StmtCtx{cx.allowDef, cx.initMode, false});
                expectSymbol("}");
                return;
            }
            if (varPatternAt(0)) { parseVarStmt(stmtFunc_, false); return; }
            parseBareExprStmt(cx.initMode);
        }
        void parseInitStmtList() {
            while (true) {
                while (isSymbol(",")) ++pos;
                if (isSymbol(";") || isSymbol("{") || peek().kind == Token::End) return;
                parseOneStmt(StmtCtx{false, true, false});
            }
        }
        void parseIfStmt() {
            const Location at = locOf(peek());
            ++pos;  // if
            const int si = pushStmtPlaceholder(StmtKind::IfStmt, at);
            parseIfHead(si);
            parseElseRest(si);
        }
        void parseIfHead(int si) {
            const auto [sepPos, hasSemi] = scanHeaderSep();
            (void)sepPos;
            int initB = -1, initE = -1;
            if (hasSemi) {
                initB = (int)out.stmts.size();
                parseInitStmtList();
                initE = (int)out.stmts.size();
                expectSymbol(";");
            }
            const int cond = parseExpression(ExprOpts{true, true});
            // 条件后的杂散记号不解析：跳到块首 '{' 或块尾 '}' 为止
            while (!isSymbol("{") && !isSymbol("}") && peek().kind != Token::End) ++pos;
            const int thenB = (int)out.stmts.size();
            if (isSymbol("{")) {
                ++pos;
                parseStmtList(StmtCtx{});
                expectSymbol("}");
            } else if (isSymbol("}")) {
                // 无块体：空体，} 留给外层块作块尾，不消费
            } else {
                expectSymbol("{");  // EOF：保持原错误
            }
            const int thenE = (int)out.stmts.size();
            Stmt& st = out.stmts[(size_t)si];
            st.initBegin = initB; st.initEnd = initE; st.cond = cond; st.thenBegin = thenB; st.thenEnd = thenE;
        }
        void parseElseRest(int si) {
            if (!isWord("else")) return;
            const Location at = locOf(peek());
            ++pos;
            if (isWord("if")) {
                ++pos;
                const int ni = pushStmtPlaceholder(StmtKind::IfStmt, at);
                out.stmts[(size_t)si].elseBegin = ni;
                out.stmts[(size_t)si].elseEnd = ni + 1;
                parseIfHead(ni);
                parseElseRest(ni);
                return;
            }
            if (isSymbol("{")) {
                ++pos;
                const int B = (int)out.stmts.size();
                parseStmtList(StmtCtx{});
                const int E = (int)out.stmts.size();
                expectSymbol("}");
                out.stmts[(size_t)si].elseBegin = B;
                out.stmts[(size_t)si].elseEnd = E;
                return;
            }
            const int ni = pushStmtPlaceholder(StmtKind::IfStmt, at);
            out.stmts[(size_t)si].elseBegin = ni;
            out.stmts[(size_t)si].elseEnd = ni + 1;
            parseIfHead(ni);
            parseElseRest(ni);
        }
        void parseWhileStmt() {
            const Location at = locOf(peek());
            ++pos;  // while
            const int si = pushStmtPlaceholder(StmtKind::WhileStmt, at);
            if (isSymbol("{")) {
                // while{} 循环一次：省略条件（cond=-1 且无范围变量，见 ExprModel::stmtIsOnce）
                ++pos;  // {
                const int thenB = (int)out.stmts.size();
                parseStmtList(StmtCtx{});
                const int thenE = (int)out.stmts.size();
                expectSymbol("}");
                Stmt& st = out.stmts[(size_t)si];
                st.thenBegin = thenB; st.thenEnd = thenE;
                return;
            }
            const auto [sepPos, hasSemi] = scanHeaderSep();
            (void)sepPos;
            int initB = -1, initE = -1;
            if (hasSemi) {
                initB = (int)out.stmts.size();
                parseInitStmtList();
                initE = (int)out.stmts.size();
                expectSymbol(";");
            }
            std::string rangeVar;
            int rangeVarExpr = -1;
            if (peek().kind == Token::Word && isSymbol(":", 1) && !isSymbol("=", 2)) {
                rangeVar = std::string(take().text);
                checkNotDoc02Reserved(rangeVar, at, "变量名");
                ++pos;  // :
                Expr ne; ne.kind = ExprKind::Name; ne.location = at; ne.parts = {rangeVar};
                rangeVarExpr = mkExpr(std::move(ne));
            }
            ExprOpts whOpts; whOpts.condArrows = false; whOpts.rangeArrows = true;
            const int first = parseExpression(whOpts);
            int cond = first;
            std::vector<int> ends;
            std::vector<char> dirs;
            if (isSymbol("→") || isSymbol("←")) {
                cond = -1;
                ends.push_back(first);
                while (isSymbol("→") || isSymbol("←")) {
                    dirs.push_back(isSymbol("→") ? 'R' : 'L');
                    ++pos;
                    ends.push_back(parseExpression(whOpts));
                }
            } else if (!rangeVar.empty()) {
                fail(at, "范围循环应写成 名字:端点→端点");
            }
            expectSymbol("{");
            const int thenB = (int)out.stmts.size();
            parseStmtList(StmtCtx{});
            const int thenE = (int)out.stmts.size();
            expectSymbol("}");
            Stmt& st = out.stmts[(size_t)si];
            st.initBegin = initB; st.initEnd = initE; st.cond = cond;
            st.rangeVar = rangeVar; st.rangeVarExpr = rangeVarExpr;
            st.rangeEnds = std::move(ends); st.rangeDirs = std::move(dirs);
            st.thenBegin = thenB; st.thenEnd = thenE;
        }
        void parseForeverStmt() {
            const Location at = locOf(peek());
            ++pos;  // forever
            const int si = pushStmtPlaceholder(StmtKind::WhileStmt, at);
            expectSymbol("{");
            const int thenB = (int)out.stmts.size();
            parseStmtList(StmtCtx{});
            const int thenE = (int)out.stmts.size();
            expectSymbol("}");
            BasicValue bv;
            bv.kind = BasicKind::Bool;
            bv.type = "bool";
            bv.boolValue = true;
            const int cond = mkLiteral(bv, at);  // forever = 条件恒真的 while（无 break，仅函数内 ↑ 返回可出）
            Stmt& st = out.stmts[(size_t)si];
            st.cond = cond;
            st.thenBegin = thenB; st.thenEnd = thenE;
        }
        void parseSwitchStmt() {
            const Location at = locOf(peek());
            ++pos;  // switch
            const int si = pushStmtPlaceholder(StmtKind::SwitchStmt, at);
            const int operand = parseExpression(ExprOpts{});
            expectSymbol("{");
            std::vector<SwitchCase> cases;
            while (true) {
                while (isSymbol(";") || isSymbol(",")) ++pos;
                if (peek().kind == Token::End) fail(locOf(peek()), "应为 '}'");
                if (isSymbol("}")) break;
                if (!isWord("case")) fail(locOf(peek()), "switch 块里应为 case");
                ++pos;
                SwitchCase sc;
                sc.exprs.push_back(parseAndLevel(ExprOpts{}));
                while (isSymbol("|")) {
                    pos += isSymbol("|", 1) ? 2 : 1;
                    sc.exprs.push_back(parseAndLevel(ExprOpts{}));
                }
                expectSymbol(":");
                switchFall_ = false;
                sc.begin = (int)out.stmts.size();
                parseStmtList(StmtCtx{false, false, true});
                sc.end = (int)out.stmts.size();
                sc.fallthrough = switchFall_;
                switchFall_ = false;
                cases.push_back(std::move(sc));
            }
            expectSymbol("}");
            out.stmts[(size_t)si].expr = operand;
            out.stmts[(size_t)si].cases = std::move(cases);
        }
        void parseUniqueStmt() {
            const Location at = locOf(peek());
            if (isWord("unsafe", 1)) fail(at, "unique 不能和 unsafe 一起声明");
            pos += 2;  // unique *
            if (!isNameAt(0)) fail(locOf(peek()), "unique 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            stmt.unique = true;
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::UniqueStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }
        // unsafe *名[=值|;]：堆变量手动管理声明（第 8 篇规格登记；堆模型落地前只登记标记与校验）
        void parseUnsafeStmt() {
            const Location at = locOf(peek());
            if (isWord("unique", 1)) fail(at, "unique 不能和 unsafe 一起声明");
            pos += 2;  // unsafe *
            if (!isNameAt(0)) fail(locOf(peek()), "unsafe 后应为变量名");
            VarStmt stmt;
            stmt.enclosingFunc = stmtFunc_;
            stmt.segment = ctxSeg();
            stmt.blockId = ctxBlock();
            stmt.location = at;
            stmt.name = std::string(take().text);
            checkNotDoc02Reserved(stmt.name, at, "变量名");
            stmt.lhsParts = {stmt.name};
            stmt.unsafe = true;
            if (isSymbol("=")) {
                ++pos;
                stmt.form = VarForm::Assign;
                parseVarValue(stmt);
            } else {
                stmt.form = VarForm::DeclSemi;
                if (isSymbol(";")) ++pos;
            }
            out.variables.push_back(std::move(stmt));
            Stmt st;
            st.kind = StmtKind::VarDeclStmt;
            st.location = at;
            st.segment = ctxSeg();
            st.blockId = ctxBlock();
            st.enclosingFunc = stmtFunc_;
            st.varIndex = (int)out.variables.size() - 1;
            out.stmts.push_back(std::move(st));
        }
        bool isLvalueExprIdx(int ei) const {
            const ExprKind k = out.exprs[(size_t)ei].kind;
            return k == ExprKind::Name || k == ExprKind::Index || k == ExprKind::DotIndex;
        }
        // 赋值右值：; / } / 换行 / 语句起始词处结束（清空）；否则一般表达式
        int parseAssignRhs() {
            if (isSymbol(";") || isSymbol("}") || peek().kind == Token::End) return -1;
            if (pos > 0 && peek().line > tokens[pos - 1].line) return -1;
            if (peek().kind == Token::Word && isStmtStarterWord(peek().text)) return -1;
            return parseExpression(ExprOpts{});
        }
        // 形式左值试解析：紧挨 ↑ 链展开名 + 下标步后是单 = 时返回目标表达式下标（'=' 不消费），
        // 否则还原位置返回 -1
        int tryFormalAssignTarget() {
            if (!isNameAt(0)) return -1;
            const size_t save = pos;
            int node = -1;
            try {
                node = parseFormalNameExpr();
            } catch (...) {
                pos = save;
                return -1;
            }
            if (!(isSymbol("=") && !isSymbol("=", 1))) {
                pos = save;
                return -1;
            }
            return node;
        }
        void parseBareExprStmt(bool initMode) {
            const Location at = locOf(peek());
            {
                const int target = tryFormalAssignTarget();
                if (target >= 0) {
                    ++pos;  // =
                    const int rhs = parseAssignRhs();
                    Expr e; e.kind = ExprKind::Assign; e.location = at; e.a = target; e.b = rhs;
                    mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(e)));
                    return;
                }
            }
            const int e = parseExpression(ExprOpts{false, false});
            if (initMode && isSymbol("←")) {
                if (!isLvalueExprIdx(e)) fail(at, "赋值目标必须是变量或下标");
                ++pos;
                const int rhs = parseExpression(ExprOpts{});
                Expr ae; ae.kind = ExprKind::Assign; ae.location = at; ae.a = e; ae.b = rhs;
                mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(ae)));
                return;
            }
            if (initMode && isSymbol("→")) {  // a→ 空操作
                ++pos;
                mkStmt(StmtKind::ExprStmt, at, e);
                return;
            }
            if (isWord("bind")) {
                ++pos;
                Stmt bs;
                bs.kind = StmtKind::BindStmt;
                bs.location = at;
                bs.segment = ctxSeg();
                bs.blockId = ctxBlock();
                bs.enclosingFunc = stmtFunc_;
                bs.expr = e;
                if (isWord("variable") && isSymbol("(", 1) && !peek(1).spaced) {
                    const int tgt = parsePrimaryCore(ExprOpts{});
                    const Expr& te = out.exprs[(size_t)tgt];
                    if (te.kind != ExprKind::Name || te.parts.size() != 1) fail(at, "bind 的右边应为变量名");
                    bs.bindName = te.parts[0];
                } else if (peek().kind == Token::Word) {
                    bs.bindName = std::string(take().text);
                    while (isSymbol(".") && peek(1).kind == Token::Word) {
                        ++pos;
                        bs.bindName += ".";
                        bs.bindName += std::string(take().text);
                    }
                } else {
                    fail(locOf(peek()), "bind 的右边应为变量名");
                }
                out.stmts.push_back(std::move(bs));
                return;
            }
            if (isSymbol("=") && !isSymbol("=", 1)) {
                if (!isLvalueExprIdx(e)) fail(at, "赋值目标必须是变量或下标");
                ++pos;
                const int rhs = parseAssignRhs();
                Expr ae; ae.kind = ExprKind::Assign; ae.location = at; ae.a = e; ae.b = rhs;
                mkStmt(StmtKind::ExprStmt, at, mkExpr(std::move(ae)));
                return;
            }
            if (isSymbol("→") && isSymbol("@", 1) && !peek().spaced) {
                ++pos;  // →
                expectSymbol("@");
                Stmt ds;
                ds.kind = StmtKind::DestructureStmt;
                ds.location = at;
                ds.segment = ctxSeg();
                ds.blockId = ctxBlock();
                ds.enclosingFunc = stmtFunc_;
                ds.expr = e;
                if (!isSymbol("@")) {
                    while (true) {
                        if (!isNameAt(0)) fail(locOf(peek()), "解构目标应为变量名");
                        Expr ne; ne.kind = ExprKind::Name; ne.location = locOf(peek());
                        ne.parts = {std::string(take().text)};
                        ds.destructureNames.push_back(mkExpr(std::move(ne)));
                        if (!isSymbol(",")) break;
                        ++pos;
                    }
                }
                expectSymbol("@");
                out.stmts.push_back(std::move(ds));
                return;
            }
            mkStmt(StmtKind::ExprStmt, at, e);
        }
        bool isUserCallExpr(const Expr& e) const {
            if (e.kind != ExprKind::Call || e.pathStringArg) return false;
            if (e.parts.size() == 1) {
                if (isExprBuiltinName(e.parts[0])) return false;
                std::string canon;
                if (isConversionCallName(e.parts[0], canon)) return false;
                return true;
            }
            if (!e.parts.empty() && isExprBuiltinName(e.parts.back())) return false;
            std::string canon;
            if (!e.parts.empty() && isConversionCallName(e.parts.back(), canon)) return false;
            return true;
        }
        // 收尾：从语句与变量记录可达的表达式中，把用户函数调用登记为 CallSite（内建/转换跳过，检查层处理）；
        // 裸名 ExprStmt 额外登记省括号无参调用候选
        void recordCallsReachable() {
            std::vector<char> seen(out.exprs.size(), 0);
            std::vector<int> work;
            const auto visit = [&](int ei) {
                if (ei >= 0 && ei < (int)seen.size() && !seen[(size_t)ei]) {
                    seen[(size_t)ei] = 1;
                    work.push_back(ei);
                }
            };
            for (const Stmt& st : out.stmts) {
                visit(st.expr);
                visit(st.cond);
                visit(st.rangeVarExpr);
                for (int e : st.rangeEnds) visit(e);
                for (const SwitchCase& c : st.cases) for (int e : c.exprs) visit(e);
                if (st.varIndex >= 0 && (st.kind == StmtKind::VarDeclStmt || st.kind == StmtKind::UniqueStmt)) {
                    const VarStmt& vs = out.variables[(size_t)st.varIndex];
                    if (vs.valueKind == VarValueKind::Expr) visit(vs.exprIndex);
                }
                if (st.kind == StmtKind::ExprStmt && st.expr >= 0) {
                    const Expr& root = out.exprs[(size_t)st.expr];
                    if (root.kind == ExprKind::Name && root.parts.size() == 1 && !root.fromVariable && root.callSite < 0) {
                        CallSite call;
                        call.enclosingFunc = st.enclosingFunc;
                        call.blockId = st.blockId;
                        call.segment = st.segment;
                        call.parts = root.parts;
                        call.paren = false;
                        call.location = root.location;
                        call.argCount = 0;
                        call.exprIndex = st.expr;
                        out.exprs[(size_t)st.expr].callSite = (int)out.calls.size();
                        out.calls.push_back(std::move(call));
                    }
                }
            }
            for (const VarStmt& vs : out.variables) {
                if (vs.valueKind == VarValueKind::Expr) visit(vs.exprIndex);
            }
            for (const FunctionDecl& fn : out.functions) {
                for (const FuncParam& pm : fn.params) visit(pm.defaultExpr);
            }
            while (!work.empty()) {
                const int ei = work.back();
                work.pop_back();
                Expr& e = out.exprs[(size_t)ei];
                for (int a : e.args) visit(a);
                visit(e.a);
                visit(e.b);
                if (e.kind == ExprKind::Call && e.callSite < 0 && isUserCallExpr(e)) {
                    CallSite call;
                    call.enclosingFunc = e.encFunc;
                    call.blockId = e.blockId;
                    call.segment = e.seg;
                    call.parts = e.parts;
                    call.paren = true;
                    call.location = e.location;
                    call.argCount = (int)e.args.size();
                    call.exprIndex = ei;
                    e.callSite = (int)out.calls.size();
                    out.calls.push_back(std::move(call));
                }
            }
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
            const auto emitImportVarStmt = [&]() -> int {
                const bool explicitName = !request.bindName.empty();
                if (!(enclosingFunc >= 0 || glob || shr || explicitName || request.parts.size() >= 2)) return -1;
                if (reexport && !glob && !shr && enclosingFunc < 0) return -1;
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
                if (inStmtCtx_) appendVarDeclStmt((int)out.variables.size() - 1);
                return (int)out.variables.size() - 1;
            };
            if (peek().kind == Token::Word && isSymbol("=", 1)) {
                const Location bindAt = locOf(peek());
                request.bindName = std::string(take().text);
                checkNotDoc02Reserved(request.bindName, bindAt, "变量名");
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
                    { const Location bindAt = locOf(peek()); request.bindName = std::string(take().text); checkNotDoc02Reserved(request.bindName, bindAt, "变量名"); }
                }
                const int impVi = emitImportVarStmt();
                if (impVi >= 0 && isSymbol("=")) {
                    ++pos;
                    VarStmt tmp = out.variables[(size_t)impVi];
                    parseVarValue(tmp);
                    out.variables[(size_t)impVi] = std::move(tmp);
                }
                out.actions.push_back(std::move(request));
                return;
            }
            if (peek().kind != Token::Word) fail(locOf(peek()), "import 后只能接模块名或引号路径");
            request.parts.push_back(std::string(take().text));
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(std::string(take().text));
            }
            bool fromForm = false;
            if (isWord("from") && pos > 0 && tokens[pos - 1].line == peek().line) {
                // from 语法：import <成员路径> from <模块路径>（模块路径单段时先按此前 import 别名展开）
                fromForm = true;
                ++pos;  // from
                if (peek().kind != Token::Word) fail(locOf(peek()), "from 后应为模块名");
                std::vector<std::string> fromParts;
                fromParts.push_back(std::string(take().text));
                while (isSymbol(".") && peek(1).kind == Token::Word) {
                    ++pos;
                    fromParts.push_back(std::string(take().text));
                }
                for (int hop = 0; hop < 8 && fromParts.size() == 1; ++hop) {
                    bool expanded = false;
                    for (const auto& al : importAliases_) {
                        if (al.first == fromParts[0]) { fromParts = al.second; expanded = true; break; }
                    }
                    if (!expanded) break;
                }
                std::vector<std::string> full = fromParts;
                full.insert(full.end(), request.parts.begin(), request.parts.end());
                request.parts = std::move(full);
            }
            if (isWord("as")) {
                if (!request.bindName.empty()) fail(locOf(peek()), "导入已起了名字，不能再写 as 别名");
                ++pos;
                if (peek().kind != Token::Word) fail(locOf(peek()), "as 后应为别名");
                { const Location bindAt = locOf(peek()); request.bindName = std::string(take().text); checkNotDoc02Reserved(request.bindName, bindAt, "变量名"); }
            }
            if (!fromForm && !request.bindName.empty())
                importAliases_.push_back({request.bindName, request.parts});  // 供后续 from 语法按别名展开
            const int impVi = emitImportVarStmt();
            if (impVi >= 0 && isSymbol("=")) {
                ++pos;
                VarStmt tmp = out.variables[(size_t)impVi];
                parseVarValue(tmp);
                out.variables[(size_t)impVi] = std::move(tmp);
            }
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
            checkNotDoc02Reserved(segmentName, locOf(nameToken), "模块名");
            // 可选 :priority 值（第 4 篇 §4.6：每块属性，值统一视作浮点数比大小；
            // 值须常数式——字面量或带字面量参数的转换调用，普通变量报错）
            double priority = 0.0;
            bool hasPriority = false;
            if (isSymbol(":")) {
                ++pos;
                if (!isWord("priority")) fail(locOf(peek()), "module 名后只能写 :priority，后接数字");
                ++pos;
                const Token& tok = peek();
                const Location at = locOf(tok);
                if (tok.kind == Token::Number) {
                    const std::string text(tok.text);
                    ++pos;
                    const bool digitsOnly = text.find_first_not_of("0123456789") == std::string::npos;
                    BasicValue bv = digitsOnly ? BasicValue{} : parseBasicNumberText(text, at, false);
                    if (digitsOnly) {
                        long long value = 0;
                        for (char c : text) {
                            value = value * 10 + (c - '0');
                            if (value > 1000000000LL) fail(at, "priority 太大");
                        }
                        priority = (double)value;
                    } else if (bv.kind == BasicKind::Int) {
                        __int128 x = 0;
                        if (!parseI128Text(bv.intText, x)) fail(at, "priority 太大");
                        priority = (double)x;
                    } else {
                        priority = bv.floatValue;
                    }
                    hasPriority = true;
                } else if (isConversionStart()) {
                    std::optional<BasicValue> bv = parseBasicPrimary();  // 带字面量参数的转换即字面量，范围内才折叠成功
                    if (!bv || (bv->kind != BasicKind::Int && bv->kind != BasicKind::Float))
                        fail(at, "priority 只能是 const 或字面量");
                    if (bv->kind == BasicKind::Int) {
                        __int128 x = 0;
                        if (!parseI128Text(bv->intText, x)) fail(at, "priority 太大");
                        priority = (double)x;
                    } else {
                        priority = bv->floatValue;
                    }
                    hasPriority = true;
                } else if (tok.kind == Token::Word) {
                    fail(at, "priority 只能是 const 或字面量");
                } else {
                    fail(at, "priority 后应为数字");
                }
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
            const int frameBlockId = nextBlockId++;
            if (hasPriority) out.blockPrios[frameBlockId] = priority;  // priority 每块一份，同段不同块互不冲突（第 4 篇 §4.6）
            return {segmentName, self, myNode, false, currentFull.size(), frameBlockId};
        }

    };

    }  // namespace

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display) {
        Parser(tokens, out, named, display).parse();
    }

}  // namespace rp::modules
