#include "Cpp.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

// 只找出 C++ 源码中导出的内容，构建时 Embed.cpp 也用它编译标准库

namespace rp {

    namespace {

        // ---- 查找导出的函数 ----

        struct CppToken {
            enum Kind { Word, String, Symbol } kind;
            std::string text;  // 字符串为空
            size_t begin;
            size_t end;
            int depth;  // 外面花括号的层数，extern "C"{} 不算；花括号本身算在外面

            bool is(const std::string& expected) const { return kind != String && text == expected; }
            bool isAny(const char* symbols) const { return kind == Symbol && std::strchr(symbols, text[0]); }
        };

        struct CppScan {
            std::vector<CppToken> tokens;
            size_t end = std::string::npos;  // 多余的 '}' 的位置
            bool includes = false;           // #include
            bool includesLocal = false;      // #include "…"
        };

        bool isCppWord(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80; }

        // 粗略地分成 token，数字也算单词，每个符号各成一个
        CppScan scanCpp(const std::string& source, size_t begin) {
            CppScan scan;
            std::vector<bool> open;  // 各层花括号是否计入 depth
            int depth = 0;
            bool lineStart = true;
            size_t i = begin;
            const auto peek = [&](size_t offset = 0) { return i + offset < source.size() ? source[i + offset] : '\0'; };
            const auto skipComment = [&] {
                if (peek() != '/') return false;
                if (peek(1) == '/') {
                    while (i < source.size() && !(source[i] == '\n' && source[i - 1] != '\\')) ++i;
                    return true;
                }
                if (peek(1) != '*') return false;
                const size_t end = source.find("*/", i + 2);
                i = end == std::string::npos ? source.size() : end + 2;
                return true;
            };
            const auto add = [&](CppToken::Kind kind, size_t start) {
                scan.tokens.push_back({kind, kind == CppToken::String ? "" : source.substr(start, i - start), start, i, depth});
            };
            while (i < source.size()) {
                const size_t start = i;
                const char c = source[i];
                if (c == '\n') {
                    lineStart = true;
                    ++i;
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(c))) {
                    ++i;
                    continue;
                }
                if (skipComment()) continue;
                if (c == '#' && lineStart) {
                    while (i < source.size() && source[i] != '\n') {
                        if (skipComment()) continue;
                        i += peek() == '\\' && peek(1) == '\r' ? 3 : peek() == '\\' ? 2 : 1;
                    }
                    i = std::min(i, source.size());
                    std::istringstream line(source.substr(start + 1, i - start - 1));
                    std::string directive;
                    char quote = 0;
                    line >> std::ws;
                    while (std::isalpha(line.peek())) directive += static_cast<char>(line.get());
                    line >> quote;
                    scan.includes = scan.includes || directive == "include";
                    scan.includesLocal = scan.includesLocal || (directive == "include" && quote != '<');
                    continue;
                }
                lineStart = false;
                if (c == '"' || c == '\'') {
                    const CppToken* last = scan.tokens.empty() ? nullptr : &scan.tokens.back();
                    const bool prefixed = last && last->end == start;
                    if (c == '"' && prefixed && (last->is("R") || last->is("LR") || last->is("uR") || last->is("UR") || last->is("u8R"))) {
                        const size_t bracket = source.find('(', i);
                        size_t end = std::string::npos;
                        if (bracket != std::string::npos) {
                            std::string closing = ")";
                            closing += source.substr(i + 1, bracket - i - 1);
                            closing += '"';
                            end = source.find(closing, bracket);
                            if (end != std::string::npos) end += closing.size();
                        }
                        i = std::min(end, source.size());
                    } else {
                        for (++i; i < source.size() && source[i] != c && source[i] != '\n'; ++i) i += source[i] == '\\';
                        i = std::min(i + 1, source.size());
                    }
                    add(CppToken::String, start);
                } else if (isCppWord(c)) {
                    const bool number = std::isdigit(static_cast<unsigned char>(c));
                    while (isCppWord(peek()) || (number && (peek() == '.' || (peek() == '\'' && isCppWord(peek(1)))))) ++i;
                    add(CppToken::Word, start);
                } else {
                    ++i;
                    if (c == '}') {
                        if (open.empty()) {
                            scan.end = start;
                            return scan;
                        }
                        depth -= open.back();
                        open.pop_back();
                    }
                    const size_t count = scan.tokens.size();
                    add(CppToken::Symbol, start);
                    if (c == '{') {
                        const bool linkage = count >= 2 && scan.tokens[count - 1].kind == CppToken::String && scan.tokens[count - 2].is("extern");
                        open.push_back(!linkage);
                        depth += !linkage;
                    }
                }
            }
            return scan;
        }

        // open 处的 '(' 或 '<' 与哪里配对，没有时为 tokens 的个数
        size_t findClosing(const std::vector<CppToken>& tokens, size_t open) {
            const bool angle = tokens[open].is("<");
            int depth = 0;
            int nested = 0;  // <> 中的其他括号，其中的 > 是大于号
            for (size_t i = open; i < tokens.size(); ++i) {
                if (angle) {
                    if (nested == 0 && tokens[i].is(">") && !tokens[i - 1].is("-")) --depth;
                    if (nested == 0 && tokens[i].is("<")) ++depth;
                    nested += tokens[i].isAny("([{");
                    nested -= tokens[i].isAny(")]}");
                } else {
                    depth += tokens[i].is("(");
                    depth -= tokens[i].is(")");
                }
                if (depth == 0) return i;
            }
            return tokens.size();
        }

        // template 后的 <…>，open 和 close 是两个尖括号
        std::vector<CppFunction::Parameter> parseTemplate(const std::string& source, const std::vector<CppToken>& tokens, size_t open, size_t close) {
            std::vector<CppFunction::Parameter> result;
            int depth = 0;
            for (size_t i = open + 1, begin = i; close > open + 1 && i <= close; ++i) {
                if (i < close) {
                    depth += tokens[i].isAny("([{<");
                    depth -= tokens[i].isAny(")]}>");
                    if (depth > 0 || !tokens[i].is(",")) continue;
                }
                CppFunction::Parameter parameter{"", tokens[begin].is("class") || tokens[begin].is("typename"), "", false};
                size_t end = begin;
                for (int inside = 0; end < i && (inside > 0 || !tokens[end].is("=")); ++end) {
                    inside += tokens[end].is("<");
                    inside -= tokens[end].is(">");
                    parameter.pack = parameter.pack || (inside == 0 && tokens[end].is("."));
                }
                if (end > begin + 1 && tokens[end - 1].kind == CppToken::Word) parameter.name = tokens[end - 1].text;
                if (end + 1 < i) parameter.fallback = source.substr(tokens[end + 1].begin, tokens[i - 1].end - tokens[end + 1].begin);
                result.push_back(std::move(parameter));
                begin = i + 1;
            }
            return result;
        }

        // 参数的写法，不含名字和缺省值，用来区分重载。open 是 '('
        std::string parameterForm(const std::vector<CppToken>& tokens, size_t open, size_t close) {
            std::string result;
            size_t begin = open + 1;
            int depth = 0;
            for (size_t i = begin; i <= close && i < tokens.size(); ++i) {
                if (i < close) {
                    depth += tokens[i].isAny("([{<");
                    depth -= tokens[i].isAny(")]}>");
                    if (depth > 0 || !tokens[i].is(",")) continue;
                }
                size_t end = begin;
                while (end < i && !tokens[end].is("=")) ++end;
                // 最后一个单词是名字，除非它就是类型
                if (end > begin + 1 && tokens[end - 1].kind == CppToken::Word && !tokens[end - 2].is(":") && !tokens[end - 2].is("const") &&
                    !tokens[end - 2].is("unsigned") && !tokens[end - 2].is("long")) {
                    --end;
                }
                for (size_t k = begin; k < end; ++k) result += tokens[k].text + ' ';
                result += ',';
                begin = i + 1;
            }
            return result;
        }

        // 每个 token 在哪个名字空间或类中，如 "a::b::"，在函数体等处时为 "{"
        std::vector<std::string> scopesOf(const std::vector<CppToken>& tokens) {
            std::vector<std::string> result;
            std::vector<std::string> open{""};
            size_t begin = 0;  // 语句的开头
            for (size_t i = 0; i < tokens.size(); ++i) {
                if (tokens[i].is("}") && open.size() > 1) open.pop_back();
                result.push_back(open.back());
                if (tokens[i].is("{")) {
                    size_t k = begin;
                    while (tokens[k].is("inline") || tokens[k].is("exportrp")) ++k;
                    std::string scope = "{";
                    if (tokens[k].is("extern")) {
                        scope = open.back();
                    } else if (tokens[k].is("namespace")) {
                        scope = open.back();
                        for (++k; k < i; ++k) scope += tokens[k].text;
                        if (!tokens[i - 1].is("namespace")) scope += "::";
                    } else if (tokens[k].is("struct") || tokens[k].is("class")) {
                        scope = open.back() + tokens[k + 1].text + "::";
                    }
                    open.push_back(open.back() == "{" ? "{" : scope);
                }
                if (tokens[i].isAny("{};")) begin = i + 1;
            }
            return result;
        }

        // 各个参数的名字，以及有几个没有缺省值
        void readInputs(CppFunction& function, const std::vector<CppToken>& tokens, size_t open, size_t close) {
            int depth = 0;
            bool hasDefault = false;
            for (size_t i = open + 1; i <= close && close > open + 1 && i < tokens.size(); ++i) {
                depth += tokens[i].isAny("([{<");
                depth -= tokens[i].isAny(")]}>") && i < close;
                if (depth > 0) continue;
                const bool isEnd = i == close || tokens[i].is(",");
                if ((isEnd && !hasDefault) || tokens[i].is("=")) {
                    function.inputs.push_back(tokens[i - 1].text);
                    function.least += isEnd;
                }
                hasDefault = !isEnd && (hasDefault || tokens[i].is("="));
            }
        }

        // struct 名字 之后、'{' 之前的公有基类
        std::vector<std::string> parseBases(const std::string& source, const std::vector<CppToken>& tokens, size_t begin, size_t open, bool isPublic) {
            std::vector<std::string> result;
            while (begin < open && !tokens[begin].is(":")) ++begin;
            while (++begin < open) {
                bool isVisible = isPublic;
                for (; begin < open && (tokens[begin].is("public") || tokens[begin].is("private") || tokens[begin].is("protected") || tokens[begin].is("virtual")); ++begin) {
                    if (!tokens[begin].is("virtual")) isVisible = tokens[begin].is("public");
                }
                size_t end = begin;
                for (int angle = 0; end < open && (angle > 0 || !tokens[end].is(",")); ++end) {
                    angle += tokens[end].is("<");
                    angle -= tokens[end].is(">");
                }
                if (isVisible && end > begin) result.push_back(source.substr(tokens[begin].begin, tokens[end - 1].end - tokens[begin].begin));
                begin = end;
            }
            return result;
        }

        // 类的公有成员函数和变量，不含构造函数、模板、运算符和内部的类型；operator() 的名字为 call
        std::vector<CppFunction::Member> parseMembers(const std::vector<CppToken>& tokens, size_t open, const std::string& type, bool isPublic) {
            std::vector<CppFunction::Member> result;
            const int depth = tokens[open].depth + 1;
            const auto add = [&](const std::string& name, bool isField) {
                if (!isPublic) return;
                for (CppFunction::Member& member : result) {
                    if (member.name != name) continue;
                    member.isOverloaded = true;
                    return;
                }
                result.push_back({name, isField, false});
            };
            for (size_t i = open + 1; i < tokens.size() && tokens[i].depth >= depth;) {
                if ((tokens[i].is("public") || tokens[i].is("private") || tokens[i].is("protected")) && i + 1 < tokens.size() && tokens[i + 1].is(":")) {
                    isPublic = tokens[i].is("public");
                    i += 2;
                    continue;
                }
                const size_t begin = i;
                size_t call = 0;  // 参数的 '('
                int angle = 0;
                bool isSkipped = false;
                for (; i < tokens.size() && tokens[i].depth >= depth && !(angle <= 0 && tokens[i].isAny("(;{=")); ++i) {
                    for (const char* word : {"using", "typedef", "friend", "enum", "struct", "class", "union", "static_assert", "template", "~"}) {
                        isSkipped = isSkipped || tokens[i].is(word);
                    }
                    angle += tokens[i].is("<");
                    angle -= tokens[i].is(">");
                    if (tokens[i].is("operator")) {
                        const bool isCall = i + 2 < tokens.size() && tokens[i + 1].is("(") && tokens[i + 2].is(")");
                        isSkipped = isSkipped || !isCall;
                        i += isCall ? 2 : 1;
                        while (!isCall && i < tokens.size() && !tokens[i].is("(")) ++i;
                        if (!isCall) --i;
                        angle = 0;
                    }
                }
                if (i < tokens.size() && tokens[i].is("(")) {
                    call = i;
                    const bool isOperator = tokens[i - 1].is(")");
                    const std::string name = isOperator ? "call" : tokens[i - 1].text;
                    i = findClosing(tokens, i) + 1;
                    bool isDeleted = false;
                    bool initializing = false;
                    for (; i < tokens.size() && tokens[i].depth >= depth && !(tokens[i].depth == depth && tokens[i].is(";")); ++i) {
                        initializing = initializing || (tokens[i].depth == depth && tokens[i].is(":"));
                        isDeleted = isDeleted || (tokens[i].is("delete") && tokens[i - 1].is("="));
                        if (tokens[i].depth != depth || !tokens[i].is("{")) continue;
                        const bool isBody = !initializing || tokens[i - 1].isAny("})");
                        while (++i < tokens.size() && tokens[i].depth > depth) {
                        }
                        if (isBody) break;
                    }
                    ++i;
                    if (i < tokens.size() && tokens[i].depth == depth && tokens[i].is(";")) ++i;
                    if (!isSkipped && !isDeleted && name != type && call > begin + 1) add(name, false);
                    continue;
                }
                // 变量，可以有多个
                std::vector<std::string> names;
                if (i < tokens.size() && i > begin && tokens[i - 1].kind == CppToken::Word) names.push_back(tokens[i - 1].text);
                angle = 0;
                for (size_t k = begin; k < i; ++k) {
                    angle += tokens[k].is("<");
                    angle -= tokens[k].is(">");
                    const bool isName = angle == 0 && k > begin && tokens[k].isAny(",[:") && tokens[k - 1].kind == CppToken::Word && !tokens[k + 1].is(":") && !tokens[k - 1].is(":");
                    if (isName && (names.empty() || names.back() != tokens[k - 1].text) && !(k > begin + 1 && tokens[k - 2].is(":"))) names.push_back(tokens[k - 1].text);
                }
                while (i < tokens.size() && tokens[i].depth >= depth && !(tokens[i].depth == depth && tokens[i].is(";"))) ++i;
                ++i;
                for (const std::string& name : names) {
                    if (!isSkipped && !std::isdigit(static_cast<unsigned char>(name[0]))) add(name, true);
                }
            }
            return result;
        }

        Location advance(Location location, const std::string& text, size_t end) {
            for (size_t i = 0; i < end; ++i) {
                if (text[i] == '\n') {
                    ++location.line;
                    location.column = 1;
                } else if ((text[i] & 0xC0) != 0x80) {
                    ++location.column;
                }
            }
            return location;
        }

        // 使编译器报告的位置是 rp 源文件中的位置
        std::string lineMark(Location location) {
            return "\n#line " + std::to_string(location.line) + " \"rp\"\n" + std::string(static_cast<size_t>(location.column - 1), ' ');
        }

    }  // namespace

    size_t findCppEnd(const std::string& source, size_t begin) { return scanCpp(source, begin).end; }

    bool CppFunction::hasPack() const {
        return std::any_of(parameters.begin(), parameters.end(), [](const Parameter& parameter) { return parameter.pack; });
    }

    std::string CppFunction::argumentsOf(const std::vector<std::string>& types, bool& complete) const {
        std::string result;
        complete = true;
        for (size_t i = 0; i < parameters.size(); ++i) {
            const bool given = i < types.size() && !types[i].empty();
            complete = complete && !parameters[i].pack && (given || !parameters[i].fallback.empty());
            if (!given) continue;
            if (!result.empty()) result += ',';
            result += types[i];
        }
        return result;
    }

    std::shared_ptr<const CppBlock> parseCpp(const std::string& text, const std::string& flags, const std::string& directory, Location location, bool library) {
        auto block = std::make_shared<CppBlock>();
        block->library = library;
        block->source = text;
        block->flags = flags;
        block->directory = directory;
        block->location = location;
        const CppScan scan = scanCpp(text, 0);
        block->includes = scan.includesLocal;
        const std::vector<CppToken>& tokens = scan.tokens;
        const auto fail = [&](size_t i, const std::string& message) {
            throw Error(advance(location, text, i < tokens.size() ? tokens[i].begin : text.size()), message);
        };
        const auto isName = [&](size_t i) {
            return i < tokens.size() && tokens[i].kind == CppToken::Word && !std::isdigit(static_cast<unsigned char>(tokens[i].text[0]));
        };

        std::map<size_t, std::pair<size_t, std::string>> changes;  // 位置，去掉的长度，换成的内容
        std::vector<size_t> positions;                             // 各个名字所在的 token
        const auto add = [&](size_t i, std::string qualified, const std::string& name) {
            for (const CppFunction& function : block->functions) {
                if (function.name == name) fail(i, "重复导出函数 '" + name + "'");
            }
            CppFunction function;
            function.name = name;
            function.qualified = std::move(qualified);
            block->functions.push_back(std::move(function));
            positions.push_back(i);
        };
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (!tokens[i].is("exportrp")) continue;
            if (tokens[i].depth > 0) fail(i, "exportrp 只能写在最外层");
            const size_t begin = i++;
            // 名字 [as 名字] {',' 名字 [as 名字]} [';']，名字可以含有 ::
            struct Item {
                size_t position;
                std::string qualified;
                std::string name;
            };
            std::vector<Item> items;
            size_t k = i;
            bool isList = true;
            do {
                Item item{k, "", ""};
                while (isName(k)) {
                    item.qualified += tokens[k].text;
                    item.name = tokens[k++].text;
                    if (!(k + 1 < tokens.size() && tokens[k].is(":") && tokens[k + 1].is(":"))) break;
                    item.qualified += "::";
                    k += 2;
                }
                if (item.name.empty() || item.qualified.back() == ':') fail(k, "exportrp 后应为函数名");
                if (k < tokens.size() && tokens[k].is("as") && isName(k + 1)) {
                    item.name = tokens[k + 1].text;
                    k += 2;
                }
                items.push_back(std::move(item));
            } while (k < tokens.size() && tokens[k].is(",") && ++k);
            isList = k >= tokens.size() || tokens[k].is(";");
            if (isList) {
                for (Item& item : items) add(item.position, std::move(item.qualified), item.name);
                const size_t end = k < tokens.size() ? tokens[k].end : text.size();
                changes[tokens[begin].begin] = {end - tokens[begin].begin, lineMark(advance(location, text, end))};
                i = k;
                continue;
            }
            // 写在定义的前面：exportrp int f(int a){…}，名字在第一个括号、等号或花括号之前
            size_t end = i;
            while (tokens[end].is("template") && end + 1 < tokens.size() && tokens[end + 1].is("<")) end = findClosing(tokens, end + 1) + 1;
            const bool isClass = end < tokens.size() && (tokens[end].is("struct") || tokens[end].is("class"));
            if (isClass) {
                ++end;
            } else {
                for (int angle = 0; end < tokens.size() && (angle > 0 || !tokens[end].isAny("(={;[")); ++end) {
                    angle += tokens[end].is("<");
                    angle -= tokens[end].is(">");
                }
                --end;
            }
            if (!isName(end)) fail(i, "exportrp 后应为函数名，或函数、类、变量的定义");
            add(end, tokens[end].text, tokens[end].text);
            changes[tokens[begin].begin] = {tokens[begin].end - tokens[begin].begin, std::string(8, ' ')};
            i = end;
        }
        if (block->functions.empty()) throw Error(location, "extern \"cpp\" 中没有导出函数，请写 exportrp 函数名;");

        const std::vector<std::string> scopes = scopesOf(tokens);
        for (size_t k = 0; k < block->functions.size(); ++k) {
            CppFunction& function = block->functions[k];
            const size_t colon = function.qualified.rfind("::");
            const std::string last = colon == std::string::npos ? function.qualified : function.qualified.substr(colon + 2);
            const std::string scope = colon == std::string::npos ? "" : function.qualified.substr(0, colon + 2);
            bool found = false;
            std::set<std::string> forms;  // 各个声明的参数
            int parentheses = 0;
            for (size_t i = 0; i + 1 < tokens.size(); ++i) {
                if (scopes[i] != scope) continue;
                parentheses += tokens[i].is("(");
                parentheses -= tokens[i].is(")");
                if (parentheses > 0 || !tokens[i].is(last)) continue;
                const int depth = tokens[i].depth;
                size_t begin = i;  // 声明的开头
                while (begin > 0 && !((tokens[begin - 1].depth == depth && tokens[begin - 1].isAny(";{}")) || tokens[begin - 1].depth < depth)) --begin;
                if (tokens[begin].is("exportrp")) {
                    if (changes.at(tokens[begin].begin).first > 8) continue;  // 导出的列表
                    ++begin;
                }
                std::vector<CppFunction::Parameter> parameters;
                bool isTemplate = false;
                while (tokens[begin].is("template") && begin + 1 < tokens.size() && tokens[begin + 1].is("<")) {
                    const size_t close = findClosing(tokens, begin + 1);
                    if (close >= i) break;
                    parameters = parseTemplate(text, tokens, begin + 1, close);
                    isTemplate = true;
                    begin = close + 1;
                }
                const auto keep = [&] {
                    // 先声明后定义时，缺省的模板实参写在声明中
                    if (!found) function.parameters = std::move(parameters);
                    function.isTemplate = function.isTemplate || isTemplate;
                    found = true;
                };
                if (i == begin + 1 && (tokens[begin].is("struct") || tokens[begin].is("class"))) {
                    size_t open = i + 1;
                    while (open < tokens.size() && !tokens[open].isAny("{;")) ++open;
                    if (open == tokens.size() || tokens[open].is(";")) continue;
                    if (!isTemplate) function.bases = parseBases(text, tokens, i + 1, open, tokens[begin].is("struct"));
                    function.members = parseMembers(tokens, open, last, tokens[begin].is("struct"));
                    function.kind = CppFunction::Class;
                    keep();
                    continue;
                }
                bool hasResult = false;
                bool isCall = false;  // 如 int x = f(1);
                bool isScope = false;
                for (size_t p = begin; p < i; ++p) {
                    hasResult = hasResult || !(tokens[p].is("inline") || tokens[p].is("static") || tokens[p].is("constexpr"));
                    isCall = isCall || tokens[p].is("=");
                    isScope = isScope || tokens[p].is("using") || tokens[p].is("namespace") || tokens[p].is("typedef") || tokens[p].is("enum");
                }
                if (isCall || isScope || (i > 0 && tokens[i - 1].is(":"))) continue;
                if (!tokens[i + 1].is("(")) {
                    if (!hasResult || !tokens[i + 1].isAny("=;{[,")) continue;
                    function.kind = CppFunction::Variable;
                    keep();
                    continue;
                }
                if (!hasResult) changes[tokens[i].begin] = {0, "auto" + lineMark(advance(location, text, tokens[i].begin))};
                const size_t close = findClosing(tokens, i + 1);
                for (size_t p = i + 1; p < close; ++p) function.isDeduced = function.isDeduced || tokens[p].is("auto");
                forms.insert(parameterForm(tokens, i + 1, close));
                if (!found) readInputs(function, tokens, i + 1, close);
                function.isOverloaded = forms.size() > 1;
                keep();
            }
            if (found) continue;
            if (!scan.includes) fail(positions[k], "extern \"cpp\" 中没有定义函数 '" + function.name + "'");
            function.isDeduced = true;
        }

        block->text = lineMark(location);
        size_t copied = 0;
        for (const auto& [position, change] : changes) {
            block->text += text.substr(copied, position - copied) + change.second;
            copied = position + change.first;
        }
        block->text += text.substr(copied);
        return block;
    }

    std::string cppEntry(const CppFunction& function, size_t position, const std::string& suffix, bool isFixed, const std::string& deduced, const std::string& tag) {
        const std::string number = std::to_string(position) + tag;
        const std::string name = "::" + function.qualified + suffix;
        const std::string head = "RP_EXPORT int rp_call_" + number + "(RP_PARAMETERS) { return RP_GUARD(";
        const auto forward = [](const std::string& target, const std::string& name) {
            std::string text = "const auto function = [&](auto&&... x) -> decltype(" + target;
            text += "(static_cast<decltype(x)&&>(x)...)) { return ";
            text += name;
            return text + "(static_cast<decltype(x)&&>(x)...); };\n";
        };
        if (function.kind == CppFunction::Variable) return head + "return ::rp_bridge::runVariable(" + name + ", call);); }\n";
        if (function.kind == CppFunction::Function) {
            std::string text = "struct rp_function_" + number + " { template <class... RpX> auto operator()(RpX&&... rpX) const -> decltype(" + name +
                               "(static_cast<RpX&&>(rpX)...)) { return " + name + "(static_cast<RpX&&>(rpX)...); } };\n" + head;
            const std::string target = "rp_function_" + number;
            if (!isFixed) return text + "return ::rp_bridge::runDeduced<" + target + (deduced.empty() ? "" : "," + deduced) + ">({}, call);); }\n";
            if (function.isOverloaded) return text + target + " function; return ::rp_bridge::runAny(function, call);); }\n";
            return text + "return ::rp_bridge::runKnown<decltype(&" + name + ")>(" + target + "{}, call);); }\n";
        }

        // 类：列出成员，再加上构造对象的入口
        const std::string type = "rp_class_" + number;
        std::string text = "using " + type + " = " + name + ";\n";
        std::string methods;
        for (size_t i = 0; i < function.members.size(); ++i) {
            const CppFunction::Member& member = function.members[i];
            const std::string access = member.name == "call" ? "operator()" : member.name;
            const std::string method = "rp_method_" + number + "_" + std::to_string(i);
            text += "static int " + method + "(RP_PARAMETERS) { return RP_GUARD([[maybe_unused]] " + type + "& object = *static_cast<" + type + "*>(self);\n";
            if (member.isField) {
                text += "return ::rp_bridge::runVariable(object." + access + ", call);); }\n";
            } else {
                text += forward("object." + access, "object." + access);
                text += member.isOverloaded ? "return ::rp_bridge::runAny(function, call);); }\n"
                                            : "return ::rp_bridge::runKnown<decltype(&" + type + "::" + access + ")>(function, call);); }\n";
            }
            methods += "{\"" + member.name + "\", " + method + "},";
        }
        std::string bases;
        for (const std::string& base : function.bases) {
            bases += "{::rp_bridge::classOf<" + base + ">(), [](void* self) -> void* { return static_cast<" + base + "*>(static_cast<" + type + "*>(self)); }},";
        }
        text += "template <> struct rp_bridge::Members<" + type + "> {\nstatic constexpr const char* name = \"" + function.qualified + suffix + "\";\n";
        text += "static constexpr RpMethod methods[] = {" + methods + "{nullptr, nullptr}};\nstatic constexpr std::size_t count = " +
                std::to_string(function.members.size()) + ";\n";
        text += "inline static const RpBase bases[] = {" + bases + "{nullptr, nullptr}};\nstatic constexpr std::size_t baseCount = " +
                std::to_string(function.bases.size()) + ";\n};\n";
        return text + head + "return ::rp_bridge::construct<" + type + ">(call);); }\n";
    }

}  // namespace rp
