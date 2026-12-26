#include "Parser.h"

#include <algorithm>

namespace rp::modules {

    namespace {

    // ---------------- 语法分析（只解析 import 与 module 声明） ----------------
    // 本解析器只实现 import/unimport/module 声明及其导出标记；变量、函数、结构体、
    // 枚举等声明一律不在此处理（出现即拒绝），其它语法没有解析代码。

    enum class Context { FileTop, ModuleBlock };

    class Parser {
      public:
        Parser(const std::vector<Token>& tokens, ParsedFile& out, std::map<std::string, NamedModule>& named)
            : tokens(tokens), out(out), named(named) {}

        void parse() { parseItems(Context::FileTop, ""); }

      private:
        const std::vector<Token>& tokens;
        ParsedFile& out;
        std::map<std::string, NamedModule>& named;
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

        void parseModuleDecl(bool exported, const std::string& parentPath) {
            ++pos;  // module
            const Token nameToken = take();
            expectSymbol("{");
            const std::string full = parentPath.empty() ? nameToken.text : parentPath + "." + nameToken.text;
            NamedModule& module = named[full];
            module.full = full;
            module.files.insert(out.path);
            if (!parentPath.empty()) {
                NamedModule& parent = named[parentPath];
                parent.children[nameToken.text] = full;
                const auto it = parent.childExported.find(nameToken.text);
                parent.childExported[nameToken.text] = exported || (it != parent.childExported.end() && it->second);
            }
            parseItems(Context::ModuleBlock, full);
            expectSymbol("}");
        }

        void parseItems(Context context, const std::string& modulePath) {
            bool sectionPublic = false;  // 单独一行的 ↑ 使此后的 module 默认导出
            while (true) {
                while (isSymbol(";") || isSymbol(",")) ++pos;
                if (peek().kind == Token::End) break;
                if (isSymbol("}")) {
                    if (context == Context::FileTop) fail(peek().location, "多余的 '}'");
                    break;
                }
                if (isImportStart()) {
                    parseImport();
                    continue;
                }
                if (isUnimportStart()) {
                    parseUnimport();
                    continue;
                }
                bool exported = sectionPublic;
                if (isSymbol("↑")) {
                    const Token& next = peek(1);
                    if (next.kind == Token::End || next.location.line != peek().location.line || next.text == "}") {
                        sectionPublic = !sectionPublic;
                        ++pos;
                        continue;
                    }
                    if (next.spaced) { exported = true; ++pos; }
                } else if (isSymbol("↓") && peek(1).spaced) {
                    exported = false;
                    ++pos;
                }
                if (isModuleDeclStart()) {
                    parseModuleDecl(exported, modulePath);
                    continue;
                }
                fail(peek().location, "文件里只能有 import、unimport 和 module 声明");
            }
        }

    };

    }  // namespace

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, std::map<std::string, NamedModule>& named) {
        Parser(tokens, out, named).parse();
    }

}  // namespace rp::modules
