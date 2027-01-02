// System 的加载与求值驱动：规范路径缓存、接口命中/解析的事务化加载（含登记回滚）、
// 命令行文件登记、显式栈迭代求值（resolveFile）、resolve 收尾（环检测触发与索引落盘）。
#include "ModuleInternal.h"

#include "Lexer.h"
#include "Parser.h"

#include <chrono>
#include <cstdlib>
#include <iostream>

namespace rp::modules {

    std::filesystem::path System::canonical(const std::filesystem::path& path) const {
        const auto cached = canonicalCache.find(path);
        if (cached != canonicalCache.end()) return cached->second;
        std::error_code error;
        std::filesystem::path result = std::filesystem::canonical(path, error);
        if (error) {
            // 失败（如文件不存在）不缓存：调用方随后可能创建/再探测该路径
            return std::filesystem::absolute(path, error).lexically_normal();
        }
        canonicalCache[path] = result;
        return result;
    }

    void System::ensureInterfaceIndexLoaded() {
        if (interfaceIndexLoaded) return;
        interfaceIndex = readIndex(configCacheDir() / "index.tsv");
        interfaceIndexLoaded = true;
    }

    void System::ensureDirectoryMapsLoaded() {
        if (directoryMapsLoaded) return;
        directoryMaps = readDirectoryMapsFile();
        directoryMapsLoaded = true;
    }

    void System::persistDirectoryMaps() { writeDirectoryMapsFile(directoryMaps); }

    ResolvedFile& System::loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display) {
        const auto existing = resolvedFiles.find(canonicalPath);
        if (existing != resolvedFiles.end()) return existing->second;
        // 大小写不敏感文件系统（9p 挂 Windows 卷）上同一文件可按不同大小写拼写打开（模块名拼出
        // M.rp、命令行传的却是 m.rp），canonical 保留请求拼写不归一，按字符串登记会把同一文件
        // 算成两个文件（重复定义误报）。同目录且文件名仅大小写不同者以 equivalent() 核验，
        // 确为同一文件则直接复用已加载记录（常见路径只多一次同目录名比较）。
        {
            const auto equalFoldAscii = [](const std::string& a, const std::string& b) {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i) {
                    char ca = a[i], cb = b[i];
                    if (ca >= 'A' && ca <= 'Z') ca = char(ca - 'A' + 'a');
                    if (cb >= 'A' && cb <= 'Z') cb = char(cb - 'A' + 'a');
                    if (ca != cb) return false;
                }
                return true;
            };
            const std::string wantName = canonicalPath.filename().string();
            for (const std::filesystem::path& other : filePaths_) {
                if (other.parent_path() == canonicalPath.parent_path() &&
                    equalFoldAscii(other.filename().string(), wantName)) {
                    std::error_code ec;
                    if (std::filesystem::equivalent(other, canonicalPath, ec) && !ec)
                        return resolvedFiles.at(other);
                }
            }
        }
        const std::string stem = canonicalPath.stem().string();
        uint64_t fileSize = 0;
        const unsigned long long mtime = statMtimeTicks(canonicalPath, &fileSize);  // 会话级备忘：与指纹统计同源复用
        const std::filesystem::path cfgDir = configCacheDir();
        ensureInterfaceIndexLoaded();
        InterfaceData data;
        bool hit = false;
        std::string hitHash;
        std::string source;
        const auto idx = interfaceIndex.find(canonicalPath.string());
        if (idx != interfaceIndex.end()) {  // 先按 stat 账本命中：不读源码、不词法、不解析
            InterfaceData bndData;
            const bool pairOk = readInterface(cfgDir / interfaceFileName(idx->second.content, stem), data, true) &&
                                readInterface(cfgDir / bindingFileName(idx->second.content, stem), bndData, false, true) &&
                                bndData.stem == stem && bndData.content == idx->second.content && bndData.size == fileSize;
            if (pairOk && data.stem == stem &&
                data.size == fileSize && idx->second.size == fileSize && idx->second.mtime == mtime && data.content == idx->second.content) {
                data.actions = std::move(bndData.actions);  // .rpmod 与 .bnd 成对命中才算命中（任一损坏走重解析并重写两文件）
                hit = true;
                hitHash = idx->second.content;
            }
        }
        std::string contentHash;
        if (!hit) {
            if (!readTextFile(canonicalPath, source)) throw Error(location, "找不到模块 " + display);
            contentHash = fnvHex(fnvMix(14695981039346656037ULL, source));
            InterfaceData bndData;
            const bool pairOk = readInterface(cfgDir / interfaceFileName(contentHash, stem), data) &&
                                readInterface(cfgDir / bindingFileName(contentHash, stem), bndData, false, true) &&
                                bndData.stem == stem && bndData.content == contentHash && bndData.size == source.size();
            if (pairOk && data.stem == stem && data.size == source.size() && data.content == contentHash) {  // 内容哈希命中（mtime 变了也认）
                data.actions = std::move(bndData.actions);
                hit = true;
                hitHash = contentHash;
            }
        }
        if (hit) contentHash = hitHash;  // 账本命中走 hitHash：局部 contentHash 只在未命中分支赋值，公共尾部的索引登记须用它，防空串毒化
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = stem;
        // 登记回滚快照: 解析/接口合并中途失败(如导出标志冲突)时, 本文件已 insert 进若干
        // 节点的 files 集且可能 intern 出新节点——不回滚则失败文件会以"幽灵依赖"形态留在
        // 登记表里, 后续 collectNamedFiles 带出它而 cacheKey 按未加载文件查表崩溃。
        // 发现阶段的试探加载(tryFiles)正是靠捕获失败继续找其他文件, 故必须事务化。
        const size_t registryBefore = named_.size();
        named_.beginLoad();  // 回滚轨迹自本次加载起算（新建/补全的边记入 loadTrail）
        const auto rollbackRegistration = [&]() {
            ++named_.generation;  // 登记虽回滚，代际只增不减（短路缓存至多多失效一次，保守）
            for (const auto& key : named_.loadEdges()) {
                const NamedChild* edge = named_.childEdge(key.parent, key.name);
                if (!edge) continue;
                // 与旧回滚等价：父在旧区且子下标 = 本次新节点 -> 摘边；父本身是本次新节点 -> 边随父节点失效摘除；
                // 父在旧区、仅占位（childIndex=-1 或旧节点）的边不摘，与旧 map 行为逐字一致。
                if ((size_t)key.parent >= registryBefore || edge->childIndex >= (int)registryBefore)
                    named_.eraseChild(key.parent, key.name);
            }
            named_.nodes.resize(registryBefore);
            named_.segments.resize(registryBefore);
            named_.parents.resize(registryBefore);
            for (size_t i = 0; i < registryBefore; ++i) {
                std::vector<std::filesystem::path>& files = named_[i].files;
                if (!files.empty() && files.back() == canonicalPath) {
                    files.pop_back();  // 本次加载的登记必在尾部(加载事件连续无交错)
                } else {
                    const auto it = std::find(files.begin(), files.end(), canonicalPath);
                    if (it != files.end()) files.erase(it);
                }
            }
        };
        if (hit) {
            loaded.parsed.contentHash = hitHash;
            loaded.parsed.functions = std::move(data.functions);  // v9 函数/调用记录随接口命中恢复（位置在下方统一补显示名）
            for (auto& fn : loaded.parsed.functions) fn.location.file = display;
            loaded.parsed.calls = std::move(data.calls);
            for (auto& call : loaded.parsed.calls) call.location.file = display;
            loaded.parsed.variables = std::move(data.variables);  // v11 变量记录随接口命中恢复
            loaded.parsed.blockPrios = std::move(data.blockPrios);  // v16 块 priority 表随接口命中恢复
            for (auto& var : loaded.parsed.variables) var.location.file = display;
            loaded.parsed.actions = std::move(data.actions);  // data.modules 后续仍用，actions 只此一处消费，移动免一份深拷贝
            for (auto& action : loaded.parsed.actions) {
                Location& loc = action.isImport ? action.location : action.location;
                loc.file = display;
            }
            // 接口命中：逐条 intern 登记（父下标即已登记节点），不再物化全名表——
            // 深嵌套接口文件每层全名副本曾是 O(深度^2) 内存主因
            std::vector<int> nodeOf;
            nodeOf.reserve(data.modules.size());
            try {
            for (const auto& decl : data.modules) {
                const int parentNode = decl.parent >= 0 ? nodeOf[(size_t)decl.parent] : 0;
                const int myNode = named_.intern(parentNode, decl.segment);
                nodeOf.push_back(myNode);
                DeclaredModule record;
                record.segment = decl.segment;
                record.parent = decl.parent;
                record.line = decl.line;
                record.col = decl.col;
                // 子项顺序入竞技场挂链（NamedDecl 子项已按段名有序，与解析收尾序一致）
                for (const DeclaredChild& child : decl.children) {
                    const int ci = (int)loaded.parsed.childArena.size();
                    loaded.parsed.childArena.push_back(child);
                    if (record.childHead < 0) record.childHead = ci;
                    else loaded.parsed.childArena[(size_t)record.childTail].nextSibling = ci;
                    record.childTail = ci;
                    ++record.childCount;
                }
                loaded.parsed.declared.push_back(record);
                NamedModule& module = named_[myNode];
                module.declLine = decl.line;
                module.declCol = decl.col;
                named_.addFile(myNode, canonicalPath);
            }
            for (size_t di = 0; di < data.modules.size(); ++di) {
                const auto& decl = data.modules[di];
                const int myNode = nodeOf[di];
                for (const DeclaredChild& child : decl.children) {
                    mergeChildModule(*this, myNode, child.name, child.exported, {display, child.line, child.col});
                }
            }
            } catch (...) {
                rollbackRegistration();
                throw;
            }
            if (idx == interfaceIndex.end() || idx->second.mtime != mtime || idx->second.content != hitHash) {
                interfaceIndex[canonicalPath.string()] = {hitHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 延迟落盘：resolve 结束统一写，避免每文件全量重写 O(N^2)
            }
        } else {
            loaded.parsed.contentHash = contentHash;
            static const bool timingLoad = std::getenv("RP_TIMING") != nullptr;
            using loadClk = std::chrono::steady_clock;
            const auto loadT0 = loadClk::now();
            const std::vector<Token> tokens = tokenize(source);
            const auto loadT1 = loadClk::now();
            try {
                parseModuleFile(tokens, loaded.parsed, named_, display);
                if (timingLoad) {
                    const auto msOf = [](loadClk::time_point a, loadClk::time_point b) {
                        return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
                    };
                    std::cerr << "计时 load: lex=" << msOf(loadT0, loadT1) << "ms parse=" << msOf(loadT1, loadClk::now())
                              << "ms tokens=" << tokens.size() << '\n';
                }
            } catch (...) {
                rollbackRegistration();
                throw;
            }
            try {  // 接口落盘失败不影响本次编译，只损失下次命中
                // 表达式层（exprs/stmts）无序列化形态：含表达式层的文件禁止写接口——命中恢复会把
                // 语句整体丢掉（print big.dog 热编译绕过未导入检查、链接缺 main），故逐次重解析。
                if (!loaded.parsed.hasExprLayer()) {
                const auto texts = serializeInterface(loaded.parsed, contentHash, source.size(), mtime);
                writeInterfacePair(cfgDir / interfaceFileName(contentHash, stem), texts.first,
                                   cfgDir / bindingFileName(contentHash, stem), texts.second);
                interfaceIndex[canonicalPath.string()] = {contentHash, fileSize, mtime};
                interfaceIndexDirty = true;  // 同上，延迟到 resolve 结束一次落盘
                }
            } catch (...) {
            }
        }
        globalModuleIndex_.recordFile(loaded.parsed, canonicalPath, contentHash, fileSize, mtime);
        loaded.parsed.fileId = (int)filePaths_.size();
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        if (inserted) filePaths_.push_back(canonicalPath);
        loadedByStem.emplace(canonicalPath.stem().string(), canonicalPath);  // 按模块名登记已加载文件(首次为准): 单段 import 先查此处, 与目录/顺序无关
        return it->second;
    }

    void System::addArgumentFile(const std::filesystem::path& path) {
        const std::filesystem::path canon = canonical(path);
        loadParsed(canon, {path.lexically_normal().string(), 1, 1}, path.lexically_normal().string());  // 加载时已在 loadedByStem 按名登记
        argumentFiles.push_back(canon);
    }

    void System::resolveFile(const std::filesystem::path& canonicalPath, const Location& location) {
        // 显式栈迭代解析（与 Parser 的深嵌套处理同一策略）：导入链上万层时
        // 递归 resolveFile 会爆栈（benchmark chain_5000 实测 SIGSEGV）。
        struct Frame {
            std::filesystem::path path;
            // 指向 ResolvedFile::parsed.actions: unordered_map 节点不随插入/扩容移动,
            // 向量缓冲区亦稳定, 故无需拷贝; 帧向量扩容只搬 Frame 本身(指针原样复制)。
            const std::vector<Action>* actions = nullptr;
            size_t next = 0;
            bool started = false;
            bool hasPending = false;
            ImportPending pending;
            Location pendingLocation{};
        };
        std::vector<Frame> stack;
        const auto pushFrame = [&](const std::filesystem::path& path, const Location&) {
            // 已 resolve 或正在 resolve（栈上祖先帧）都不重入：前者续跑尾部，后者是模块图中的回边。
            // 环与否在 resolve 末尾按模块图统一判定（checkImportCycles），不再按文件帧判环——
            // 同一文件不同模块段落经第三方互指不会再被误判成环，报告也直接用模块全名。
            if (resolved.count(path) || resolving.count(path)) return false;
            resolving.insert(path);
            Frame frame;
            frame.path = path;
            frame.actions = &resolvedFiles.at(path).parsed.actions;
            stack.push_back(std::move(frame));
            return true;
        };
        try {
            if (!pushFrame(canonicalPath, location)) return;
            while (!stack.empty()) {
                Frame& fr = stack.back();
                if (!fr.started) {
                    fr.started = true;
                    ResolvedFile& file = resolvedFiles.at(fr.path);
                    // 本文件的绑定只来自它自己的显式 import: 命令行顺序不产生任何隐含绑定——
                    // 主程序用模块、模块用模块都必须按名写 import(模块内用其导出的内层模块除外, 那是
                    // 名字解析规则而非命令行顺序); 文件在不在、同目录与否、排在第几位都不影响可用性。
                    file.bindings.clear();
                }
                if (fr.hasPending) {
                    fr.hasPending = false;
                    ImportPending pending = std::move(fr.pending);
                    const Location loc = fr.pendingLocation;
                    bool pushed = false;
                    while (!pending.noop && pending.depIndex < pending.deps.size()) {
                        const std::filesystem::path dep = pending.deps[pending.depIndex++];
                        if (resolved.count(dep) || resolving.count(dep)) continue;  // 在途祖先帧的回边：绑定照常完成，环由模块图判定
                        fr.pending = std::move(pending);  // deps 向量移动赋值：逐个拷贝会在万级依赖下成平方开销
                        fr.hasPending = true;
                        fr.pendingLocation = loc;
                        pushFrame(dep, loc);  // 子帧完成后从这里续跑（已 resolve 的依赖直接跳过）
                        pushed = true;
                        break;
                    }
                    if (pushed) continue;
                    ++fr.next;
                    if (!pending.noop) finishImport(resolvedFiles.at(fr.path), pending, loc);
                    continue;
                }
                if (fr.next >= fr.actions->size()) {
                    const std::filesystem::path done = fr.path;
                    resolving.erase(done);
                    resolved.insert(done);
                    stack.pop_back();
                    continue;
                }
                const Action& action = (*fr.actions)[fr.next];
                if (!action.isImport) {
                    processUnimport(resolvedFiles.at(fr.path), action);
                    ++fr.next;
                    continue;
                }
                std::filesystem::path depCanon;
                Location depLocation{};
                const bool done = processImportStep(resolvedFiles.at(fr.path), action, fr.pending, depCanon, depLocation);
                if (done) {
                    ++fr.next;
                    continue;
                }
                fr.hasPending = true;
                fr.pendingLocation = depLocation;
                pushFrame(depCanon, depLocation);  // 已 resolve 时返回 false：下一轮直接续跑尾部
            }
        } catch (...) {
            for (auto it = stack.rbegin(); it != stack.rend(); ++it) resolving.erase(it->path);
            throw;
        }
    }

    void System::persistInterfaceIndex() {
        // writeIndex 内部在咨询锁内读现有索引合并后全量重写；每文件调用一次是
        // O(文件数^2) 字节读写（5000 文件实测逾百秒）。改为 resolve 结束/出错时
        // 只调用一次：合并语义不变，只是落盘粒度从单文件变为整轮运行。
        if (interfaceIndexDirty) {
            writeIndex(configCacheDir() / "index.tsv", interfaceIndex);
            interfaceIndexDirty = false;
            pruneStaleInterfaces(interfaceIndex.size(), interfaceIndexLoaded ? &interfaceIndex : nullptr);  // 落盘后顺带剪掉超期孤儿接口（见 pruneStaleInterfaces）
        }
        globalModuleIndex_.saveIfDirty();  // 全局按名索引与账本同一落盘点（#17 §3.5）
        if (directoryMapsDirty_) {         // 目录发现映射同址落盘：运行期只维护内存表，收尾整份写一次
            persistDirectoryMaps();
            directoryMapsDirty_ = false;
        }
    }

    void System::resolve() {
        // RP_TIMING=1: 分阶段计时打到 stderr（热点分析用，正常运行零开销路径只多一次 getenv 缓存读）
        static const bool timing = std::getenv("RP_TIMING") != nullptr;
        using clk = std::chrono::steady_clock;
        const auto msOf = [](clk::time_point a, clk::time_point b) {
            return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
        };
        const auto t0 = clk::now();
        try {
            for (const std::filesystem::path& argument : argumentFiles) {
                resolveFile(argument, {argumentFiles.front().string(), 1, 1});
            }
            const auto t1 = clk::now();
            checkImportCycles();  // 模块图环检测：处理帧只防重入，文件帧回边是否成环在此按模块全名判定并报告
            const auto t2 = clk::now();
            resolveFunctions();   // 无参函数校验（#18）：全部文件加载与绑定落实后统一判定
            const auto t3 = clk::now();
            resolveVariables();   // 变量绑定判定（#20）：处理序与出口/单独 import 三查在 Variables.cpp
            const auto t4 = clk::now();
            checkExpressions();   // 表达式层静态检查：类型集推断与调用签名精化（ExprCheck.cpp）
            const auto t5 = clk::now();
            if (timing)
                std::cerr << "计时 resolve: load=" << msOf(t0, t1) << "ms cycles=" << msOf(t1, t2)
                          << "ms functions=" << msOf(t2, t3) << "ms variables=" << msOf(t3, t4)
                          << "ms exprcheck=" << msOf(t4, t5) << "ms\n";
        } catch (...) {
            persistInterfaceIndex();
            throw;
        }
        persistInterfaceIndex();
    }

}  // namespace rp::modules
