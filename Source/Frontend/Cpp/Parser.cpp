#include "Parser.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace rp::modules {

    namespace {

    // ---------------- 语法分析（只解析 import 与 module 声明） ----------------
    // 本解析器只实现 import/unimport/module 声明及其导出标记；变量、函数、结构体、
    // 枚举等声明一律不在此处理（出现即拒绝），其它语法没有解析代码。

    class Parser {
      public:
        Parser(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& fileDisplay)
            : tokens(tokens), out(out), named(named), fileDisplay(&fileDisplay) {
            // 只对大文件预留：小文件逐个预留的容量会被 ParsedFile 长驻内存放大（chain 十万文件实测虚增百 MB）
            if (tokens.size() > 4096) {
                const size_t declReserve = tokens.size() / 4 + 16;
                out.declared.reserve(declReserve);
                named.reserveForAdditional(declReserve);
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
                fail(locOf(peek()), "文件里只能有 import、unimport 和 module 声明");
            }
            // 子项收尾排序：按段名升序，与旧 std::map 迭代序一致（接口记录与内容哈希字节不变）
            for (DeclaredModule& decl : out.declared) {
                std::sort(decl.children.begin(), decl.children.end(),
                          [](const DeclaredChild& a, const DeclaredChild& b) { return a.name < b.name; });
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
        };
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

        // ------- 各声明 -------
        bool isImportStart() const {
            return isWord("import") || (peek().kind == Token::Word && isSymbol("=", 1) && isWord("import", 2));
        }
        bool isUnimportStart() const { return isWord("unimport") && peek(1).kind == Token::Word; }
        bool isModuleDeclStart() const { return isWord("module") && peek(1).kind == Token::Word && isSymbol("{", 2); }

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

        void parseImport() {
            const Location at = locOf(peek());
            ImportRequest request;
            request.location = at;
            request.segment = currentFull;  // 所在模块段落路径（文件顶层为空）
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
                Action action;
                action.isImport = true;
                action.import = std::move(request);
                out.actions.push_back(std::move(action));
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
            Action action;
            action.isImport = true;
            action.import = std::move(request);
            out.actions.push_back(std::move(action));
        }

        void parseUnimport() {
            const Location at = locOf(peek());
            ++pos;  // unimport
            if (peek().kind != Token::Word) fail(locOf(peek()), "unimport 后应为导入的名字");
            UnimportRequest request;
            request.location = at;
            request.segment = currentFull;  // 所在模块段落路径（文件顶层为空）
            request.parts.push_back(std::string(take().text));
            while (isSymbol(".") && peek(1).kind == Token::Word) {
                ++pos;
                request.parts.push_back(std::string(take().text));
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
            const std::string segmentName(nameToken.text);  // 段名物化一次: 登记/比较用 owning string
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
                    out.declared.push_back({segmentName, -1, nameToken.line, nameToken.col, {}});
                    topDeclared[segmentName] = self;
                }
            } else {
                // 小 fanout（深嵌套链每父至多一子项）线性扫描即可，哈希纯开销；
                // fanout 达阈值时把已有子项一次灌入 childPos，此后该父走哈希路径（宽父防平方退化）。
                if (out.declared[parent.declared].children.size() < 16) {
                    DeclaredModule& parentDecl = out.declared[parent.declared];
                    size_t pos = parentDecl.children.size();
                    for (size_t i = 0; i < parentDecl.children.size(); ++i) {
                        if (parentDecl.children[i].name == segmentName) { pos = i; break; }
                    }
                    if (pos < parentDecl.children.size()) {
                        self = parentDecl.children[pos].declaredIndex;
                        out.declared[self].line = nameToken.line;
                        out.declared[self].col = nameToken.col;
                    } else {
                        self = out.declared.size();
                        out.declared.push_back({segmentName, (int)parent.declared, nameToken.line, nameToken.col, {}});
                        DeclaredModule& pd = out.declared[parent.declared];
                        pd.children.push_back({segmentName, exported, nameToken.line, nameToken.col, self});
                        if (pd.children.size() == 16) {
                            for (size_t i = 0; i < pd.children.size(); ++i) {
                                childPos.emplace(ChildPosKey{parent.declared, pd.children[i].name}, i);
                            }
                        }
                    }
                } else {
                    const ChildPosKey key{parent.declared, segmentName};
                    const auto found = childPos.find(key);
                    if (found != childPos.end()) {
                        self = out.declared[parent.declared].children[found->second].declaredIndex;
                        out.declared[self].line = nameToken.line;
                        out.declared[self].col = nameToken.col;
                    } else {
                        self = out.declared.size();
                        out.declared.push_back({segmentName, (int)parent.declared, nameToken.line, nameToken.col, {}});
                        childPos.emplace(key, out.declared[parent.declared].children.size());
                        out.declared[parent.declared].children.push_back(
                            {segmentName, exported, nameToken.line, nameToken.col, self});
                    }
                }
            }
            return {segmentName, self, myNode, false, currentFull.size()};
        }

    };

    }  // namespace

    void parseModuleFile(const std::vector<Token>& tokens, ParsedFile& out, NamedRegistry& named, const std::string& display) {
        Parser(tokens, out, named, display).parse();
    }

}  // namespace rp::modules
