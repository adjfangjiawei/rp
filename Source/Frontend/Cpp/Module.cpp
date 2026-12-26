#include "Module.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <utility>

namespace rp::modules {

    namespace {

        std::string joinParts(const std::vector<std::string>& parts, size_t count) {
            std::string result;
            for (size_t i = 0; i < count; ++i) {
                if (i) result += ".";
                result += parts[i];
            }
            return result;
        }

        std::vector<std::string> splitDotted(const std::string& dotted) {
            std::vector<std::string> parts;
            size_t begin = 0;
            while (begin <= dotted.size()) {
                const size_t dot = dotted.find('.', begin);
                parts.push_back(dotted.substr(begin, dot == std::string::npos ? std::string::npos : dot - begin));
                if (dot == std::string::npos) break;
                begin = dot + 1;
            }
            return parts;
        }

        int codepointLength(unsigned char c) {
            if (c < 0x80) return 1;
            if ((c & 0xE0) == 0xC0) return 2;
            if ((c & 0xF0) == 0xE0) return 3;
            if ((c & 0xF8) == 0xF0) return 4;
            return 1;
        }

        bool isWordCodepoint(const std::string& text, size_t i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            return c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        }

        // ---------------- 词法 ----------------

        struct Token {
            enum Kind { Word, Number, String, Symbol, End } kind = End;
            std::string text;
            Location location;
            bool spaced = true;  // 与前一个 token 之间有空白/注释/换行
        };

        std::vector<Token> tokenize(const std::string& source, const std::string& display) {
            std::vector<Token> tokens;
            size_t i = 0;
            int line = 1, col = 1;
            bool spaced = true;
            const size_t n = source.size();
            auto starts = [&](const char* s) {
                const size_t len = std::string(s).size();
                return i + len <= n && source.compare(i, len, s) == 0;
            };
            auto advanceOne = [&]() {
                if (i >= n) return;
                if (source[i] == '\n') { ++line; col = 1; i += 1; return; }
                i += (size_t)codepointLength(static_cast<unsigned char>(source[i]));
                ++col;
            };
            auto advanceBytes = [&](size_t count) {
                const size_t target = std::min(n, i + count);
                while (i < target) advanceOne();
            };
            while (i < n) {
                const unsigned char c = static_cast<unsigned char>(source[i]);
                if (c == ' ' || c == '\t' || c == '\r') { ++i; ++col; spaced = true; continue; }
                if (c == '\n') { ++i; ++line; col = 1; spaced = true; continue; }
                if (starts("/*")) {
                    const Location at{display, line, col};
                    const size_t close = source.find("*/", i + 2);
                    if (close == std::string::npos) throw Error(at, "注释未结束");
                    advanceBytes(close + 2 - i);
                    spaced = true;
                    continue;
                }
                if (starts("//") && spaced) {  // 紧挨着操作数的 // 是整除，前面有空白才是注释
                    while (i < n && source[i] != '\n') { ++i; ++col; }
                    continue;
                }
                Token token;
                token.location = {display, line, col};
                token.spaced = spaced;
                spaced = false;
                if (c == '"') {
                    token.kind = Token::String;
                    advanceBytes(1);
                    std::string value;
                    while (i < n && source[i] != '"') {
                        if (source[i] == '\\' && i + 1 < n) {
                            const char e = source[i + 1];
                            value += e == 'n' ? std::string("\n") : e == 't' ? std::string("\t") : e == 'r' ? std::string("\r") : std::string(1, e);
                            advanceBytes(2);
                        } else {
                            const int len = codepointLength(static_cast<unsigned char>(source[i]));
                            value.append(source, i, (size_t)len);
                            advanceBytes((size_t)len);
                        }
                    }
                    if (i >= n) throw Error(token.location, "字符串未结束");
                    advanceBytes(1);
                    token.text = value;
                } else if (c >= '0' && c <= '9') {
                    token.kind = Token::Number;
                    const size_t begin = i;
                    while (i < n && (isWordCodepoint(source, i) || source[i] == '.')) advanceBytes((size_t)codepointLength(static_cast<unsigned char>(source[i])));
                    token.text = source.substr(begin, i - begin);
                } else if (c >= 0x80 && (starts("↑") || starts("↓") || starts("→") || starts("←"))) {
                    token.kind = Token::Symbol;
                    const int len = codepointLength(c);
                    token.text = source.substr(i, (size_t)len);
                    advanceBytes((size_t)len);
                } else if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                    token.kind = Token::Word;
                    const size_t begin = i;
                    while (i < n && isWordCodepoint(source, i)) advanceBytes((size_t)codepointLength(static_cast<unsigned char>(source[i])));
                    token.text = source.substr(begin, i - begin);
                } else {
                    token.kind = Token::Symbol;
                    bool matched = false;
                    for (const char* op : {"**", "==", "!=", "<=", ">=", "&&", "||", "//"}) {
                        if (starts(op)) {
                            token.text = op;
                            advanceBytes(std::string(op).size());
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) {
                        const int len = codepointLength(c);
                        token.text = source.substr(i, (size_t)len);
                        advanceBytes((size_t)len);
                    }
                }
                tokens.push_back(std::move(token));
            }
            Token end;
            end.kind = Token::End;
            end.location = {display, line, col};
            tokens.push_back(end);
            return tokens;
        }

        // ---------------- 语法 ----------------

        enum class Context { FileTop, ModuleBlock, StructBlock };

        class Parser {
          public:
            Parser(const std::vector<Token>& tokens, ParsedFile& out, std::map<std::string, NamedModule>& named, bool isMain)
                : tokens(tokens), out(out), named(named), isMainFile(isMain) {}

            void parse() { parseItems(Context::FileTop, "", &out.members); }

          private:
            const std::vector<Token>& tokens;
            ParsedFile& out;
            std::map<std::string, NamedModule>& named;
            bool isMainFile;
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

            void recordMember(std::map<std::string, MemberInfo>* sink, const std::string& modulePath,
                              const std::string& name, const MemberInfo& info) {
                if (sink->count(name)) {
                    fail(info.location, modulePath.empty() ? "'" + name + "' 已定义"
                                                           : "模块 '" + modulePath + "' 中已有 '" + name + "'");
                }
                (*sink)[name] = info;
                if (!modulePath.empty()) out.contributions[modulePath][name] = info;
            }

            // 读一个（形式）名字：紧挨着的 ↑/↓ 与其后的字/数一并并进名字（如 a↑b、a↑5）
            std::string readFormalName() {
                const Location at = peek().location;
                std::string name;
                if ((isSymbol("↑") || isSymbol("↓")) && peek(1).kind != Token::End && !peek(1).spaced) name += take().text;
                if (peek().kind != Token::Word && peek().kind != Token::Number) fail(at, "应为名字");
                name += take().text;
                while ((isSymbol("↑") || isSymbol("↓")) && !peek().spaced) {
                    name += take().text;
                    if ((peek().kind == Token::Word || peek().kind == Token::Number) && !peek().spaced) name += take().text;
                }
                return name;
            }

            size_t skipFormalAt(size_t j) const {
                ++j;
                while (j < tokens.size() && tokens[j].kind == Token::Symbol && (tokens[j].text == "↑" || tokens[j].text == "↓") && !tokens[j].spaced) {
                    ++j;
                    if (j < tokens.size() && (tokens[j].kind == Token::Word || tokens[j].kind == Token::Number) && !tokens[j].spaced) ++j;
                }
                return j;
            }

            bool isFunctionAhead() const {
                size_t j = pos;
                if (tokens[j].kind == Token::Symbol && tokens[j].text == "{") return true;
                for (int steps = 0; steps < 10000; ++steps) {
                    if (tokens[j].kind == Token::End) return false;
                    if (tokens[j].kind == Token::Symbol && tokens[j].text == "{") return true;
                    if (tokens[j].kind != Token::Word) return false;
                    j = skipFormalAt(j);
                    if (j < tokens.size() && tokens[j].kind == Token::Symbol && (tokens[j].text == "↓" || tokens[j].text == "↑") && tokens[j].spaced) ++j;
                    if (j < tokens.size() && tokens[j].kind == Token::Symbol && tokens[j].text == ",") { ++j; continue; }
                    return j < tokens.size() && tokens[j].kind == Token::Symbol && tokens[j].text == "{";
                }
                return false;
            }

            void skipBlockRest(const Location& at) {  // '{' 已消耗
                int depth = 1;
                while (depth > 0 && peek().kind != Token::End) {
                    if (isSymbol("{")) ++depth;
                    else if (isSymbol("}")) --depth;
                    ++pos;
                }
                if (depth > 0) fail(at, "缺 '}'");
            }
            void skipBlock() {
                const Location at = peek().location;
                expectSymbol("{");
                skipBlockRest(at);
            }

            // ------- 表达式跳读（只定位 token 范围，语义在后续步骤） -------
            static int binaryPrecedence(const Token& token, bool& rightAssoc) {
                rightAssoc = false;
                if (token.kind == Token::Word && token.text == "bind") { rightAssoc = true; return 1; }
                if (token.kind != Token::Symbol) return 0;
                const std::string& s = token.text;
                if (s == "=") { rightAssoc = true; return 1; }
                if (s == "||") return 2;
                if (s == "&&") return 3;
                if (s == "==" || s == "!=") return 4;
                if (s == "<" || s == ">" || s == "<=" || s == ">=") return 5;
                if (s == "+" || s == "-" || s == "→" || s == "←") return 6;
                if (s == "*" || s == "/" || s == "//" || s == "%") return 7;
                if (s == "**") { rightAssoc = true; return 8; }
                if (s == "↑" || s == "↓") return 9;
                return 0;
            }
            void skipExpression() { skipExpr(1); }
            void skipExpr(int minPrec) {
                skipUnary();
                while (true) {
                    bool right = false;
                    const int prec = binaryPrecedence(peek(), right);
                    if (prec < minPrec) break;
                    ++pos;
                    skipExpr(right ? prec : prec + 1);
                }
            }
            void skipUnary() {
                if (isSymbol("-") || isSymbol("!") || isSymbol("↑") || isSymbol("↓")) {
                    ++pos;
                    skipUnary();
                    return;
                }
                skipPrimary();
            }
            void skipPrimary() {
                const Token& token = peek();
                if (token.kind == Token::Number || token.kind == Token::String) {
                    ++pos;
                } else if (token.kind == Token::Word) {
                    const bool block = token.text == "json" || token.text == "meta";
                    ++pos;
                    if (block && isSymbol("{")) skipBlock();
                } else if (isSymbol("(")) {
                    ++pos;
                    if (!isSymbol(")")) {
                        while (true) {
                            skipExpr(1);
                            if (isSymbol(",")) { ++pos; continue; }
                            break;
                        }
                    }
                    expectSymbol(")");
                } else if (isSymbol("[")) {
                    ++pos;
                    if (!isSymbol("]")) {
                        while (true) {
                            skipExpr(1);
                            if (isSymbol(",")) { ++pos; continue; }
                            break;
                        }
                    }
                    expectSymbol("]");
                } else if (isSymbol("{")) {
                    skipBlock();
                } else {
                    fail(token.location, "应为表达式");
                }
                while (true) {  // 后缀：.成员 / [下标] / (实参)
                    if (isSymbol(".") && peek(1).kind == Token::Word) { pos += 2; continue; }
                    if (isSymbol("[")) {
                        ++pos;
                        if (!isSymbol("]")) skipExpr(1);
                        expectSymbol("]");
                        continue;
                    }
                    if (isSymbol("(")) {
                        ++pos;
                        if (!isSymbol(")")) {
                            while (true) {
                                skipExpr(1);
                                if (isSymbol(",")) { ++pos; continue; }
                                break;
                            }
                        }
                        expectSymbol(")");
                        continue;
                    }
                    break;
                }
            }

            void skipStatement() {
                if (isWord("while") || isWord("if")) {
                    const bool isIf = isWord("if");
                    ++pos;
                    skipExpr(1);
                    while (isSymbol(";")) { ++pos; skipExpr(1); }
                    if (isSymbol("{")) skipBlock();
                    if (isIf) {
                        while (isWord("else")) {
                            ++pos;
                            if (!isSymbol("{")) {
                                skipExpr(1);
                                while (isSymbol(";")) { ++pos; skipExpr(1); }
                            }
                            if (isSymbol("{")) skipBlock();
                        }
                    }
                    return;
                }
                if (isWord("print")) { ++pos; skipExpr(1); return; }
                skipExpr(1);
                if (isSymbol("{")) skipBlock();
            }

            // ------- 各声明 -------
            static bool isStatementKeyword(const std::string& word) {
                static const std::set<std::string> keywords = {"print", "json", "while", "if", "else", "bind", "unbind", "extern", "true", "false", "null", "none", "meta"};
                return keywords.count(word) != 0;
            }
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
                if (peek().kind == Token::String) {
                    request.isString = true;
                    request.pathText = take().text;
                } else {
                    if (peek().kind != Token::Word) fail(peek().location, "import 后应为模块的名字，或加引号的路径");
                    request.parts.push_back(take().text);
                    while (isSymbol(".") && peek(1).kind == Token::Word) {
                        ++pos;
                        request.parts.push_back(take().text);
                    }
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

            void parseModuleDecl(bool exported, const std::string& parentPath, std::map<std::string, MemberInfo>* parentSink) {
                const Location at = peek().location;
                ++pos;  // module
                const Token nameToken = take();
                expectSymbol("{");
                const std::string full = parentPath.empty() ? nameToken.text : parentPath + "." + nameToken.text;
                NamedModule& module = named[full];
                module.full = full;
                module.files.insert(out.path);
                out.contributions.try_emplace(full);
                if (!parentPath.empty()) {
                    NamedModule& parent = named[parentPath];
                    parent.children[nameToken.text] = full;
                    const auto it = parent.childExported.find(nameToken.text);
                    parent.childExported[nameToken.text] = exported || (it != parent.childExported.end() && it->second);
                    auto existing = parentSink->find(nameToken.text);
                    if (existing != parentSink->end() && existing->second.kind == "module") {
                        existing->second.exported = existing->second.exported || exported;
                    } else {
                        recordMember(parentSink, parentPath, nameToken.text, {"module", exported, nameToken.location});
                    }
                }
                parseItems(Context::ModuleBlock, full, &module.members);
                expectSymbol("}");
                (void)at;
            }

            void parseStruct() {
                ++pos;  // struct
                std::string name;
                Location nameAt = peek().location;
                if (peek().kind == Token::Word) {
                    nameAt = peek().location;
                    name = take().text;
                }
                expectSymbol("{");
                if (name.empty()) {  // 无名结构体：跳过整块
                    skipBlockRest(nameAt);
                    return;
                }
                std::map<std::string, MemberInfo> local;
                parseItems(Context::StructBlock, "", &local);
                expectSymbol("}");
                // 调用方记录（记录进当前 sink 需要上下文信息，见 parseItems 中的处理）
                pendingStruct = MemberInfo{"struct", true, nameAt};
                pendingStructName = name;
            }

            void parseEnum() {
                ++pos;  // enum
                if (peek().kind != Token::Word) fail(peek().location, "enum 后应为名字");
                const Token nameToken = take();
                expectSymbol("{");
                int depth = 1;
                while (peek().kind != Token::End && depth > 0) {
                    if (isSymbol("{")) ++depth;
                    else if (isSymbol("}")) --depth;
                    ++pos;
                }
                if (depth > 0) fail(nameToken.location, "缺 '}'");
                pendingStruct = MemberInfo{"enum", true, nameToken.location};
                pendingStructName = nameToken.text;
            }

            // 变量尾部：可选的右侧 ↑（导出）、可选的 = 表达式（缺省赋值时 = 后同行无表达式）
            bool parseVarTail(bool exported) {
                if (isSymbol("↑") && peek().spaced) {
                    const Token& after = peek(1);
                    if (after.kind == Token::End || after.text == "=" || after.text == "}" || after.text == ";" || after.text == ",") {
                        exported = true;
                        ++pos;
                    }
                }
                if (isSymbol("=")) {
                    const Token eq = take();
                    if (peek().kind != Token::End && peek().location.line == eq.location.line &&
                        (peek().kind == Token::Word || peek().kind == Token::Number || peek().kind == Token::String || isSymbol("(") ||
                         isSymbol("[") || isSymbol("{") || isSymbol("-") || isSymbol("!"))) {
                        skipExpression();
                    }
                }
                return exported;
            }

            void parseFuncOrVar(Context context, const std::string& modulePath, std::map<std::string, MemberInfo>* sink, bool exported) {
                const Location at = peek().location;
                std::string first = readFormalName();
                if (isFunctionAhead()) {
                    while (!isSymbol("{")) {
                        if (peek().kind == Token::End) fail(at, "应为 '{'");
                        (void)readFormalName();
                        if ((isSymbol("↓") || isSymbol("↑")) && peek().spaced) ++pos;
                        if (isSymbol(",")) ++pos;
                    }
                    skipBlock();
                    recordMember(sink, modulePath, first, {"func", exported, at});
                    return;
                }
                std::string varName = first;
                Location varAt = at;
                const bool typedContext = context == Context::StructBlock || context == Context::ModuleBlock || !isMainFile;
                if (typedContext && peek().kind == Token::Word && !isStatementKeyword(peek().text) && !isWord("struct") &&
                    !isWord("enum") && !isWord("import") && !isWord("unimport") && !isWord("module") && !isWord("global")) {  // 类型 变量
                    varAt = peek().location;
                    varName = readFormalName();
                }
                exported = parseVarTail(exported);
                recordMember(sink, modulePath, varName, {"var", exported, varAt});
            }

            void parseItems(Context context, const std::string& modulePath, std::map<std::string, MemberInfo>* sink) {
                bool sectionPublic = false;  // 单独一行的 ↑ 使此后默认导出
                while (true) {
                    while (isSymbol(";") || isSymbol(",")) ++pos;
                    if (peek().kind == Token::End) break;
                    if (isSymbol("}")) {
                        if (context == Context::FileTop) fail(peek().location, "多余的 '}'");
                        break;
                    }
                    if (isImportStart()) {
                        if (context == Context::StructBlock) fail(peek().location, "import 只能写在文件的最外层");
                        parseImport();
                        continue;
                    }
                    if (isUnimportStart()) {
                        if (context == Context::StructBlock) fail(peek().location, "unimport 只能写在文件的最外层");
                        parseUnimport();
                        continue;
                    }
                    bool exported = sectionPublic;
                    bool leadingDown = false;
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
                        leadingDown = true;
                        ++pos;
                    }
                    if (isModuleDeclStart()) {
                        if (context == Context::StructBlock) fail(peek().location, "module 只能写在模块中");
                        parseModuleDecl(exported, modulePath, sink);
                        continue;
                    }
                    if (isWord("struct") || isWord("enum")) {
                        if (leadingDown) fail(peek().location, "定义在结构体中的结构体和枚举总是公有的");
                        if (isWord("struct")) parseStruct(); else parseEnum();
                        if (!pendingStructName.empty()) {
                            // 结构体/枚举总是公有的，记录进当前 sink
                            const std::string nm = pendingStructName;
                            const MemberInfo info = pendingStruct;
                            pendingStructName.clear();
                            recordMember(sink, modulePath, nm, info);
                        }
                        continue;
                    }
                    if (isWord("global")) {
                        ++pos;
                        const Location at = peek().location;
                        std::string name = readFormalName();
                        const bool pub = parseVarTail(exported);
                        recordMember(sink, modulePath, name, {"var", pub, at});
                        continue;
                    }
                    if (peek().kind == Token::Word && !isStatementKeyword(peek().text)) {
                        parseFuncOrVar(context, modulePath, sink, exported);
                        continue;
                    }
                    // 语句：只有主程序文件最外层可以有
                    if (context != Context::FileTop || !isMainFile) {
                        fail(peek().location, "模块中只能有变量、函数、结构体、枚举、import 和 module 声明");
                    }
                    skipStatement();
                }
            }

            MemberInfo pendingStruct;
            std::string pendingStructName;
        };

        std::string readAll(const std::filesystem::path& path) {
            std::ifstream input(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(input), {}};
        }

        uint64_t fnvMix(uint64_t hash, const std::string& text) {
            for (const unsigned char c : text) {
                hash ^= c;
                hash *= 1099511628211ULL;
            }
            return hash;
        }

    }  // namespace

    // ---------------- System ----------------

    std::filesystem::path System::canonical(const std::filesystem::path& path) const {
        std::error_code error;
        std::filesystem::path result = std::filesystem::canonical(path, error);
        if (error) result = std::filesystem::absolute(path, error).lexically_normal();
        return result;
    }

    ResolvedFile& System::loadParsed(const std::filesystem::path& canonicalPath, const Location& location, bool isMain,
                                     const std::string& display) {
        const auto existing = resolvedFiles.find(canonicalPath);
        if (existing != resolvedFiles.end()) return existing->second;
        std::ifstream input(canonicalPath, std::ios::binary);
        if (!input) throw Error(location, "找不到模块 " + display);
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = canonicalPath.stem().string();
        loaded.parsed.source = {std::istreambuf_iterator<char>(input), {}};
        const std::vector<Token> tokens = tokenize(loaded.parsed.source, display);
        Parser(tokens, loaded.parsed, named, isMain).parse();
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        (void)inserted;
        return it->second;
    }

    void System::addArgumentFile(const std::filesystem::path& path) {
        const std::filesystem::path canon = canonical(path);
        const bool isMain = argumentFiles.empty();
        loadParsed(canon, {path.lexically_normal().string(), 1, 1}, isMain, path.lexically_normal().string());
        argumentFiles.push_back(canon);
        if (isMain) mainFile = canon;
    }

    void System::attachModuleFile(const std::string& dotted, const std::filesystem::path& file) {
        if (named.count(dotted)) return;
        const std::vector<std::string> parts = splitDotted(dotted);
        for (size_t i = 0; i < parts.size(); ++i) {
            const std::string prefix = joinParts(parts, i + 1);
            if (!named.count(prefix)) {
                NamedModule module;
                module.full = prefix;
                if (i + 1 == parts.size()) {
                    module.files.insert(file);
                    module.members = resolvedFiles.at(file).parsed.members;
                }
                named[prefix] = module;
            }
            if (i > 0) {
                NamedModule& parent = named[joinParts(parts, i)];
                parent.children[parts[i]] = prefix;
                parent.childExported[parts[i]] = true;
            }
        }
    }

    bool System::ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location) {
        if (named.count(dotted)) return true;
        const std::vector<std::string> parts = splitDotted(dotted);
        std::error_code error;
        for (const std::filesystem::path& argument : argumentFiles) {
            if (argument == fromFile && fromFile != mainFile) break;  // 模块只能用排在它前面的文件里声明的
            loadParsed(argument, location, argument == mainFile, argument.string());
            if (named.count(dotted)) return true;
        }
        if (named.count(dotted)) return true;
        const std::filesystem::path directory = fromFile.parent_path();
        std::filesystem::path leaf;
        bool haveLeaf = false;
        for (size_t count = parts.size(); count > 0; --count) {
            std::filesystem::path candidate = directory;
            for (size_t i = 0; i < count; ++i) candidate /= parts[i];
            candidate += ".rp";
            if (!std::filesystem::is_regular_file(candidate, error)) continue;
            const std::filesystem::path canon = canonical(candidate);
            loadParsed(canon, location, false, candidate.lexically_normal().string());
            if (named.count(dotted)) return true;
            if (candidate.stem().string() == parts.back()) { leaf = canon; haveLeaf = true; }
        }
        std::optional<Error> failure;
        std::vector<std::filesystem::path> entries;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory.empty() ? std::filesystem::path(".") : directory, error)) {
            if (entry.path().extension() == ".rp") entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        for (const std::filesystem::path& entry : entries) {
            const std::filesystem::path canon = canonical(entry);
            if (canon == fromFile || resolvedFiles.count(canon)) continue;
            bool declares = false;  // 先看它是否声明了 module <根>{...}，无关文件不解析
            try {
                const std::vector<Token> scanned = tokenize(readAll(entry), entry.lexically_normal().string());
                for (size_t i = 0; i + 2 < scanned.size() && !declares; ++i) {
                    declares = scanned[i].kind == Token::Word && scanned[i].text == "module" && scanned[i + 1].kind == Token::Word &&
                               scanned[i + 1].text == parts[0] && scanned[i + 2].kind == Token::Symbol && scanned[i + 2].text == "{";
                }
            } catch (...) {
            }
            if (!declares) continue;
            try {
                loadParsed(canon, location, false, entry.lexically_normal().string());
            } catch (const Error& caught) {
                if (!failure) failure = caught;
            }
            if (named.count(dotted)) return true;
        }
        if (named.count(dotted)) return true;
        if (haveLeaf) {
            attachModuleFile(dotted, leaf);
            return true;
        }
        if (failure) throw *failure;
        return false;
    }

    void System::validatePublicChain(const std::vector<std::string>& parts, const Location& location) const {
        auto it = named.find(parts[0]);
        if (it == named.end()) throw Error(location, "找不到模块 " + parts[0]);
        const NamedModule* definition = &it->second;
        std::string prefix = parts[0];
        for (size_t i = 1; i < parts.size(); ++i) {
            const std::string full = prefix + "." + parts[i];
            const auto child = definition->children.find(parts[i]);
            const auto nested = named.find(full);
            if (child == definition->children.end() || !definition->childExported.at(parts[i]) || nested == named.end()) {
                throw Error(location, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            definition = &nested->second;
            prefix = full;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(const std::string& full) const {
        std::set<std::filesystem::path> result;
        const std::vector<std::string> parts = splitDotted(full);
        for (size_t i = 1; i <= parts.size(); ++i) {
            const auto it = named.find(joinParts(parts, i));
            if (it != named.end()) result.insert(it->second.files.begin(), it->second.files.end());
        }
        return {result.begin(), result.end()};
    }

    void System::processImport(ResolvedFile& file, const ImportRequest& request) {
        Binding binding;
        std::string bindName = request.bindName;
        std::vector<std::filesystem::path> deps;
        const std::filesystem::path directory = file.parsed.path.parent_path();
        auto loadAndResolve = [&](const std::filesystem::path& path, const std::string& display) {
            const std::filesystem::path canon = canonical(path);
            loadParsed(canon, request.location, false, display);
            resolveFile(canon, request.location);
            return canon;
        };
        if (request.isString) {
            std::filesystem::path path = directory / request.pathText;
            if (path.extension() != ".rp") path += ".rp";
            const std::filesystem::path canon = loadAndResolve(path, path.lexically_normal().string());
            binding = {false, canon, ""};
            deps = {canon};
            if (bindName.empty()) {
                bindName = path.stem().string();
                bool valid = !bindName.empty() && !(bindName[0] >= '0' && bindName[0] <= '9');
                for (size_t i = 0; valid && i < bindName.size();) {
                    if (!isWordCodepoint(bindName, i)) valid = false;
                    i += (size_t)codepointLength(static_cast<unsigned char>(bindName[i]));
                }
                if (!valid) {
                    throw Error(request.location, "'" + bindName + "' 不能作名字，应写作 名字=import \"" + request.pathText + "\"");
                }
            }
        } else if (request.parts.size() == 1) {
            const std::filesystem::path candidate = directory / (request.parts[0] + ".rp");
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) {
                const std::filesystem::path canon = loadAndResolve(candidate, candidate.lexically_normal().string());
                binding = {false, canon, ""};
                deps = {canon};
                if (bindName.empty()) bindName = request.parts[0];
            } else if (ensureNamed(request.parts[0], file.parsed.path, request.location)) {
                binding = {true, {}, request.parts[0]};
                deps = collectNamedFiles(request.parts[0]);
                if (bindName.empty()) bindName = request.parts[0];
            } else {
                loadAndResolve(candidate, candidate.lexically_normal().string());  // 给出原来的“找不到”报错
                return;
            }
        } else {
            const std::string dotted = joinParts(request.parts, request.parts.size());
            if (!ensureNamed(dotted, file.parsed.path, request.location)) {
                throw Error(request.location, "找不到模块 " + dotted);
            }
            validatePublicChain(request.parts, request.location);
            deps = collectNamedFiles(dotted);
            if (bindName.empty()) {
                bindName = request.parts[0];
                binding = {true, {}, request.parts[0]};
            } else {
                binding = {true, {}, dotted};
            }
        }
        for (const std::filesystem::path& dep : deps) {
            if (std::find(file.parsed.directDeps.begin(), file.parsed.directDeps.end(), dep) == file.parsed.directDeps.end()) {
                file.parsed.directDeps.push_back(dep);
            }
        }
        const auto existing = file.bindings.find(bindName);
        if (existing != file.bindings.end() && !(existing->second == binding)) {
            throw Error(request.location, "'" + bindName + "' 已定义");
        }
        file.bindings[bindName] = binding;
        file.removed.erase(bindName);
    }

    void System::processUnimport(ResolvedFile& file, const UnimportRequest& request) {
        const std::vector<std::string>& parts = request.parts;
        if (parts.size() == 1) {
            const auto it = file.bindings.find(parts[0]);
            if (it == file.bindings.end()) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(it);
            file.removed.insert(parts[0]);
            return;
        }
        const auto root = file.bindings.find(parts[0]);
        if (root == file.bindings.end()) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->second.named) {
            std::string full = root->second.full;
            for (size_t i = 1; i < parts.size(); ++i) {
                const NamedModule& definition = named.at(full);
                const bool exists = definition.members.count(parts[i]) || definition.children.count(parts[i]);
                if (!exists) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                if (i + 1 < parts.size()) {
                    const auto child = definition.children.find(parts[i]);
                    if (child == definition.children.end()) {
                        throw Error(request.location, "'" + prefix + "." + parts[i] + "' 中没有 '" + parts[i + 1] + "'，不能 unimport");
                    }
                    full = child->second;
                }
                prefix += "." + parts[i];
            }
        } else {
            const ResolvedFile& target = resolvedFiles.at(root->second.file);
            for (size_t i = 1; i < parts.size(); ++i) {
                if (!target.parsed.members.count(parts[i])) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                if (i + 1 < parts.size()) {
                    throw Error(request.location, "'" + prefix + "." + parts[i] + "' 中没有 '" + parts[i + 1] + "'，不能 unimport");
                }
                prefix += "." + parts[i];
            }
        }
        file.removedPaths.insert(joinParts(parts, parts.size()));
    }

    void System::resolveFile(const std::filesystem::path& canonicalPath, const Location& location) {
        if (resolved.count(canonicalPath)) return;
        if (resolving.count(canonicalPath)) {
            throw Error(location, "模块 " + canonicalPath.string() + " 正在导入，不能互相导入");
        }
        resolving.insert(canonicalPath);
        ResolvedFile& file = resolvedFiles.at(canonicalPath);
        file.bindings.clear();
        const bool isMain = canonicalPath == mainFile;
        const auto argumentIndex = std::find(argumentFiles.begin(), argumentFiles.end(), canonicalPath);
        const bool isArgument = argumentIndex != argumentFiles.end();
        for (const std::filesystem::path& argument : argumentFiles) {
            if (argument == canonicalPath) continue;
            const bool earlier = isArgument && std::find(argumentFiles.begin(), argumentIndex, argument) != argumentIndex;
            if (isMain || !isArgument || earlier) {
                file.bindings[argument.stem().string()] = {false, argument, ""};
            }
        }
        const std::vector<Action> actions = file.parsed.actions;
        for (const Action& action : actions) {
            ResolvedFile& current = resolvedFiles.at(canonicalPath);
            if (action.isImport) processImport(current, action.import);
            else processUnimport(current, action.unimport);
        }
        resolving.erase(canonicalPath);
        resolved.insert(canonicalPath);
    }

    void System::resolve() {
        for (const std::filesystem::path& argument : argumentFiles) {
            resolveFile(argument, {argumentFiles.front().string(), 1, 1});
        }
    }

    std::vector<std::filesystem::path> System::linkOrder() const {
        std::vector<std::filesystem::path> order;
        std::set<std::filesystem::path> visited;
        const std::function<void(const std::filesystem::path&)> visit = [&](const std::filesystem::path& path) {
            if (!visited.insert(path).second) return;
            const auto it = resolvedFiles.find(path);
            if (it != resolvedFiles.end()) {
                for (const std::filesystem::path& dep : it->second.parsed.directDeps) visit(dep);
            }
            order.push_back(path);
        };
        for (const std::filesystem::path& argument : argumentFiles) visit(argument);
        return order;
    }

    const ResolvedFile& System::file(const std::filesystem::path& canonicalPath) const { return resolvedFiles.at(canonicalPath); }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto cached = keys.find(canonicalPath);
        if (cached != keys.end()) return cached->second;
        const ResolvedFile& file = resolvedFiles.at(canonicalPath);
        uint64_t hash = fnvMix(14695981039346656037ULL, file.parsed.source);
        std::vector<std::filesystem::path> deps = file.parsed.directDeps;
        std::sort(deps.begin(), deps.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) { return a.string() < b.string(); });
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (const std::filesystem::path& dep : deps) {
            hash = fnvMix(hash, dep.string());
            hash = fnvMix(hash, cacheKey(dep));
        }
        char buffer[17];
        std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);
        keys[canonicalPath] = buffer;
        return keys[canonicalPath];
    }

    std::string System::interfaceText(const std::filesystem::path& canonicalPath) const {
        const ParsedFile& parsed = resolvedFiles.at(canonicalPath).parsed;
        std::string out = "module " + parsed.stem + "\n";
        for (const auto& [name, member] : parsed.members) {
            out += "member " + parsed.stem + "." + name + " " + member.kind + (member.exported ? " 1\n" : " 0\n");
        }
        for (const auto& [full, members] : parsed.contributions) {
            out += "module " + full + "\n";
            for (const auto& [name, member] : members) {
                out += "member " + full + "." + name + " " + member.kind + (member.exported ? " 1\n" : " 0\n");
            }
        }
        return out;
    }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
