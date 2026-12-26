#include "Parser.h"

#include <algorithm>
#include <utility>

namespace rp::modules {

    namespace {

    // ---------------- 语法分析（只解析 import 与 module 声明） ----------------
    // 本解析器只实现 import/unimport/module 声明及其导出标记；变量、函数、结构体、
    // 枚举等声明一律不在此处理（出现即拒绝），其它语法没有解析代码。

    class Parser {
      public:
        Parser(const std::vector<Token>& tokens, ParsedFile& out, std::map<std::string, NamedModule>& named)
            : tokens(tokens), out(out), named(named) {}

        void parse() {
            stack.push_back({"", npos, nullptr, false, 0});
            while (true) {
                if (peek().kind == Token::End) {
                    if (stack.size() > 1) fail(peek().location, "应为 '}'");
                    break;
                }
                if (isSymbol("}")) {
                    if (stack.size() == 1) fail(peek().location, "多余的 '}'");
                    ++pos;
                    stack.pop_back();
                    currentFull.resize(stack.back().fullLength);
                    continue;
                }
                if (isImportStart()) {
                    parseImport();
                    continue;
                }
                if (isUnimportStart()) {
                    parseUnimport();
                    continue;
                }
                bool exported = stack.back().sectionPublic;
                if (isSymbol("↑")) {
                    const Token& next = peek(1);
                    if (next.kind == Token::End || next.location.line != peek().location.line || next.text == "}") {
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
                fail(peek().location, "文件里只能有 import、unimport 和 module 声明");
            }
        }

      private:
        static constexpr size_t npos = (size_t)-1;
        const std::vector<Token>& tokens;
        ParsedFile& out;
        std::map<std::string, NamedModule>& named;
        std::map<std::string, size_t> topDeclared;  // 顶层 module 名 -> out.declared 下标（重复顶层声明复用同一记录）
        // 显式嵌套栈（堆上）：每层只存本段名与全名长度，不存全名字符串，避免递归深度
        // 溢出与 O(深度^2) 的栈内全名副本；全名在登记时由各层段名临时拼出。
        struct Frame {
            std::string segment;
            size_t declared = npos;
            NamedModule* module = nullptr;
            bool sectionPublic = false;
            size_t fullLength = 0;  // 本层全名长度，供回退时截断 currentFull
        };
        std::vector<Frame> stack;
        std::string currentFull;  // 当前嵌套链的全名：下行 append 段名、上行 resize 回退，避免每层重拼祖先链
        size_t pos = 0;

        const Token& peek(size_t k = 0) const { return tokens[std::min(pos + k, tokens.size() - 1)]; }
        Token take() { return tokens[pos++]; }
        bool isSymbol(const char* s, size_t k = 0) const { return peek(k).kind == Token::Symbol && peek(k).text == s; }
        bool isWord(const char* s, size_t k = 0) const { return peek(k).kind == Token::Word && peek(k).text == s; }
        [[noreturn]] void fail(const Location& at, const std::string& message) const { throw Error(at, message); }
        void expectSymbol(const char* s) {
            if (!isSymbol(s)) fail(peek().location, std::string("应为 '") + s + "'");
            ++pos;
        }

        // ------- 各声明 -------
        bool isImportStart() const {
            return isWord("import") || (peek().kind == Token::Word && isSymbol("=", 1) && isWord("import", 2));
        }
        bool isUnimportStart() const { return isWord("unimport") && peek(1).kind == Token::Word; }
        bool isModuleDeclStart() const { return isWord("module") && peek(1).kind == Token::Word && isSymbol("{", 2); }

        void parseImport() {
            const Location at = peek().location;
            ImportRequest request;
            request.location = at;
            if (peek().kind == Token::Word && isSymbol("=", 1)) {
                request.bindName = take().text;
                ++pos;  // =
            }
            ++pos;  // import
            if (peek().kind != Token::Word) fail(peek().location, "import 后只能接模块名");
            request.parts.push_back(take().text);
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(take().text);
            }
            if (isWord("as")) {
                if (!request.bindName.empty()) fail(peek().location, "导入已起了名字，不能再写 as 别名");
                ++pos;
                if (peek().kind != Token::Word) fail(peek().location, "as 后应为别名");
                request.bindName = take().text;
            }
            Action action;
            action.isImport = true;
            action.import = std::move(request);
            out.actions.push_back(std::move(action));
        }

        void parseUnimport() {
            const Location at = peek().location;
            ++pos;  // unimport
            if (peek().kind != Token::Word) fail(peek().location, "unimport 后应为导入的名字");
            UnimportRequest request;
            request.location = at;
            request.parts.push_back(take().text);
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(take().text);
            }
            Action action;
            action.isImport = false;
            action.unimport = std::move(request);
            out.actions.push_back(std::move(action));
        }

        // 深嵌套优化：父模块记录下标与父模块对象指针随显式栈下传，子记录查询只看
        // 父记录的 children（下标存在 DeclaredChild 里），不再线性扫 out.declared——
        // 旧实现每层全表扫描且全名串随深度变长比较，总代价约 O(深度^3)（万层即卡死），
        // 且递归下降在万层量级会栈溢出，故嵌套改堆上显式栈迭代。
        Frame startModule(bool exported) {
            ++pos;  // module
            const Token nameToken = take();
            expectSymbol("{");
            Frame& parent = stack.back();
            if (parent.module != nullptr) currentFull += '.';
            currentFull += nameToken.text;
            const std::string& full = currentFull;
            NamedModule& module = named.try_emplace(full).first->second;
            module.files.insert(out.path);
            module.declLine = nameToken.location.line;
            module.declCol = nameToken.location.col;
            size_t self;
            if (parent.module == nullptr) {
                const auto top = topDeclared.find(nameToken.text);
                if (top != topDeclared.end()) {
                    self = top->second;
                    out.declared[self].line = nameToken.location.line;
                    out.declared[self].col = nameToken.location.col;
                } else {
                    self = out.declared.size();
                    out.declared.push_back({nameToken.text, -1, nameToken.location.line, nameToken.location.col, {}});
                    topDeclared[nameToken.text] = self;
                }
            } else {
                size_t existing = npos;
                {
                    const auto child = out.declared[parent.declared].children.find(nameToken.text);
                    if (child != out.declared[parent.declared].children.end()) existing = child->second.declaredIndex;
                }
                // 全局合并：导出标志不一致在这里报错（mergeChildModule）；本文件记录跟随本次声明
                mergeChildModule(*parent.module, nameToken.text, full, exported, nameToken.location);
                if (existing != npos) {
                    self = existing;
                    out.declared[self].line = nameToken.location.line;
                    out.declared[self].col = nameToken.location.col;
                } else {
                    self = out.declared.size();
                    out.declared.push_back({nameToken.text, (int)parent.declared, nameToken.location.line, nameToken.location.col, {}});
                    out.declared[parent.declared].children[nameToken.text] =
                        {exported, nameToken.location.line, nameToken.location.col, self};
                }
            }
            return {nameToken.text, self, &module, false, currentFull.size()};
        }

    };

    }  // namespace

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, std::map<std::string, NamedModule>& named) {
        Parser(tokens, out, named).parse();
    }

}  // namespace rp::modules
