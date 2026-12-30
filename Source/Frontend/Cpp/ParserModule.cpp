#include "ParserInternal.h"

// Parser 方法定义：module/import 声明与调用登记（类声明在 ParserInternal.h）。

namespace rp::modules {
    namespace detail {

        std::string Parser::stmtSegmentText() const {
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

        void Parser::recordCallsReachable() {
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

        bool Parser::isImportStart() const {
            return isWord("import") || (peek().kind == Token::Word && isSymbol("=", 1) && isWord("import", 2));
        }

        bool Parser::importStartAt(size_t off) const {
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

        bool Parser::isUnimportStart() const { return isWord("unimport") && peek(1).kind == Token::Word; }

        bool Parser::isModuleDeclStart() const { return isWord("module") && peek(1).kind == Token::Word && (isSymbol("{", 2) || isSymbol(":", 2)); }

        std::string Parser::unquotePath(std::string_view raw) {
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

        void Parser::parseImport(int enclosingFunc) {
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

        void Parser::parseUnimport() {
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

        Parser::Frame Parser::startModule(bool exported) {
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

    }  // namespace detail
}  // namespace rp::modules
