#include "ModuleInternal.h"

#include <set>

// import 步进处理：单段/点分/引号路径三形态与函数导入回退绑定（System 方法定义；类声明在 ModuleInternal.h；自 Resolve.cpp 拆出）。

namespace rp::modules {

    bool System::processImportStep(ResolvedFile& file, const Action& request, ImportPending& pending,
                                   std::filesystem::path& depCanon, Location& depLocation) {
        pending = ImportPending{};
        pending.segment = request.segment;
        pending.enclosingFunc = request.enclosingFunc;
        pending.aliasExplicit = !request.bindName.empty();
        pending.reexport = request.reexported;
        if (request.path.empty() && !request.parts.empty()) {
            const std::string target = joinParts(request.parts, request.parts.size());
            importBanCheck(file, request, target);
        }
        const std::filesystem::path directory = file.parsed.path.parent_path();
        if (!request.path.empty()) {
            processImportQuoted(file, request, pending, depCanon, depLocation, directory);
            return false;
        }
        if (request.parts.size() == 1)
            return processImportSingle(file, request, pending, depCanon, depLocation, directory);
        const std::string dotted = joinParts(request.parts, request.parts.size());
        if (importDuplicateHit(file, request, dotted)) return true;
        int targetNode = -1;
        if (!ensureNamedParts(request.parts, file.parsed.path, request.location, &targetNode))
            return processImportFuncFallback(file, request, pending, depCanon, depLocation, directory, dotted);
        validatePublicChain(request.parts, request.location, request.segment);
        pending.targetNode = targetNode;
        pending.targetName = dotted;
        pending.deps = collectNamedFiles(targetNode, file);
        if (request.bindName.empty()) {
            pending.bindName = request.parts[0];
            // 无别名点分导入绑定根名到根节点(旧语义 full=parts[0]): 多条 std.x 导入共用
            // 同一 'std' 绑定不冲突, unimport std.x 的行走也从根节点起步。
            pending.binding = {true, false, -1, named_.lookup({request.parts[0]})};
        } else {
            pending.bindName = request.bindName;
            pending.binding = {true, false, -1, targetNode};
        }
        pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
        if (pending.deps.empty()) {
            finishImport(file, pending, request.location);
            return true;
        }
        depCanon = pending.deps.front();
        depLocation = request.location;
        return false;
    }

    // 导入禁令：模块不能导入自己/祖先（target 为本次导入全名）
    void System::importBanCheck(const ResolvedFile& file, const Action& request, const std::string& target) {
        // 禁令校验（仅声明层）：模块不能导入自己；子模块不能导入祖先模块——沿父链上溯的
        // 父、祖父、曾祖父等任何一级都不许导入（不只是紧挨着的那一层）。兄弟、父的兄弟、
        // 兄弟的子模块等不在祖先链上的模块可全名导入。本校验在导出链校验之前，禁令优先。
        // 所在段落全名：命名段落为段落路径，文件顶层段为本文件 stem（未具名模块名），顶层段无祖先。
        const std::string containing = request.segment.empty() ? file.parsed.stem : request.segment;
        if (target == containing) {
            throw Error(request.location, "模块不能导入自己（" + target + "）");
        }
        if (!request.segment.empty() && target.size() < request.segment.size() &&
            request.segment.compare(0, target.size(), target) == 0 && request.segment[target.size()] == '.') {
            throw Error(request.location, "子模块不能导入祖先模块（" + target + "）");
        }
    }

    void System::processImportQuoted(ResolvedFile& file, const Action& request, ImportPending& pending,
                                       std::filesystem::path& depCanon, Location& depLocation,
                                       const std::filesystem::path& directory) {
        // 引号路径导入: 相对本文件所在目录(写有 import 的文件)解析, .rp 可省略时补齐;
        // 绑定名取 = 前的名字/as 别名, 否则目标文件 stem。走子帧 resolve: 环检测与依赖登记与普通文件导入一致。
        std::filesystem::path candidate = directory / std::filesystem::path(request.path);
        if (candidate.extension() != ".rp") candidate += ".rp";
        depCanon = canonical(candidate);
        loadParsed(depCanon, request.location, candidate.lexically_normal().string());
        depLocation = request.location;
        pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
        pending.targetFile = pending.binding.fileId;
        pending.deps = {depCanon};
        pending.bindName = request.bindName.empty() ? candidate.stem().string() : request.bindName;
        return;
    }

    bool System::processImportSingle(ResolvedFile& file, const Action& request, ImportPending& pending,
                                     std::filesystem::path& depCanon, Location& depLocation,
                                     const std::filesystem::path& directory) {
        // 先按模块名查已加载文件(一起编译的/已导入过的, 见 loadedByStem): 与命令行顺序、
        // 是否同目录无关(文档次序: 已声明过的在按路径查找之前); 未加载才按路径在同目录找文件。
        const auto stemIt = loadedByStem.find(request.parts[0]);
        if (stemIt != loadedByStem.end()) {
            depCanon = stemIt->second;
            loadParsed(depCanon, request.location, depCanon.lexically_normal().string());
            depLocation = request.location;
            pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
            pending.targetFile = pending.binding.fileId;
            pending.deps = {depCanon};
            pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
            return false;
        }
        const std::string leafName = request.parts[0] + ".rp";
        const std::filesystem::path candidate = directory / leafName;
        if (directoryFileNames(directory).count(leafName)) {
            depCanon = canonical(candidate);
            loadParsed(depCanon, request.location, candidate.lexically_normal().string());
            depLocation = request.location;
            pending.binding = {false, false, resolvedFiles.at(depCanon).parsed.fileId, -1};
            pending.targetFile = pending.binding.fileId;
            pending.deps = {depCanon};
            pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
            return false;
        }
        int nodeIdx = -1;
        if (ensureNamedParts(request.parts, file.parsed.path, request.location, &nodeIdx)) {
            pending.binding = {true, false, -1, nodeIdx};
            pending.targetNode = nodeIdx;
            pending.targetName = request.parts[0];
            pending.deps = collectNamedFiles(nodeIdx, file);
            pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
            pending.bindName = request.bindName.empty() ? request.parts[0] : request.bindName;
            if (pending.deps.empty()) {
                finishImport(file, pending, request.location);
                return true;
            }
            depCanon = pending.deps.front();
            depLocation = request.location;
            return false;
        }
        // 给出原来的“找不到”报错：loadParsed 对不存在的文件抛错；文件存在则 resolve 后结束本条
        depCanon = canonical(candidate);
        loadParsed(depCanon, request.location, candidate.lexically_normal().string());
        depLocation = request.location;
        pending.deps = {depCanon};
        recordImportEdges(file.parsed.path, pending, request.location);
        pending.noop = true;
        return false;
    }

    bool System::importDuplicateHit(ResolvedFile& file, const Action& request, const std::string& dotted) {
        const std::string& effBind = request.bindName.empty() ? request.parts[0] : request.bindName;
        std::string cacheKey = file.parsed.path.string();
        cacheKey += '\0'; cacheKey += request.segment;
        cacheKey += '\0'; cacheKey += effBind;
        cacheKey += '\0'; cacheKey += dotted;
        const auto cached = dottedImportCache.find(cacheKey);
        if (cached != dottedImportCache.end() && cached->second.second == named_.generation &&
            request.enclosingFunc < 0 && !request.reexported) {
            const ImportPending& done = cached->second.first;
            const std::pair<std::string, std::string> bkey{done.segment, done.bindName};
            const Binding* existing = file.bindings.find(bkey);
            if (existing && !(*existing == done.binding)) {
                throw Error(request.location, "'" + done.bindName + "' 已定义");
            }
            file.bindings.insertOrAssign(bkey, done.binding);
            file.removed.erase(bkey);
            return true;
        }
        return false;
    }

    bool System::processImportFuncFallback(ResolvedFile& file, const Action& request, ImportPending& pending,
                                           std::filesystem::path& depCanon, Location& depLocation,
                                           const std::filesystem::path& directory, const std::string& dotted) {
        // 按模块导入找不到，再按函数导入试（#18 F3）：prefix 为模块路径、末段为函数名
        std::vector<std::string> prefix(request.parts.begin(), request.parts.end() - 1);
        const std::string& fname = request.parts.back();
        const std::string prefixDotted = joinParts(prefix, prefix.size());
        importBanCheck(file, request, prefixDotted);
        int prefixNode = -1;
        const bool namedPrefix = ensureNamedParts(prefix, file.parsed.path, request.location, &prefixNode);
        if (namedPrefix) {
            validatePublicChain(prefix, request.location, request.segment);
            // 同段多文件时把声明了该根模块的候选文件全部加载（ensure 定位成功即停，
            // 定义函数的那份文件可能尚未加载）；加载失败的候选跳过，最终找不到仍报错
            const auto& roots = directoryRoots(directory);
            const auto rit = roots.find(prefix[0]);
            if (rit != roots.end()) {
                for (const std::filesystem::path& cand : rit->second) {
                    if (cand == file.parsed.path || resolvedFiles.count(cand)) continue;
                    try {
                        loadParsed(canonical(cand), request.location, cand.lexically_normal().string());
                    } catch (const Error&) {
                    }
                }
            }
            pending.deps = collectNamedFiles(prefixNode, file);
        } else if (prefix.size() == 1) {
            // 文件模块：已加载同名文件优先，否则同目录 <stem>.rp
            const auto stemIt = loadedByStem.find(prefix[0]);
            if (stemIt != loadedByStem.end()) {
                pending.deps = {stemIt->second};
            } else if (directoryFileNames(directory).count(prefix[0] + ".rp")) {
                const std::filesystem::path cand = canonical(directory / (prefix[0] + ".rp"));
                loadParsed(cand, request.location, cand.lexically_normal().string());
                pending.deps = {cand};
            }
        }
        // 变量成员优先（新口径）：源模块已有同名导出变量记号时按变量导入——整模块先行加载，
        // 绑定名到导出单元由 Variables 的 ImportBind 语句落（此处不进 bindings）。
        const int prefixFileId = (!namedPrefix && prefix.size() == 1 && !pending.deps.empty())
                                     ? resolvedFiles.at(pending.deps.front()).parsed.fileId : -1;
        const std::string prefixScope = namedPrefix ? prefixDotted
                                                    : (prefixFileId >= 0 ? "@f" + std::to_string(prefixFileId) : std::string{});
        bool hasOwnVarNow = false;
        if (!prefixScope.empty()) {
            for (const std::filesystem::path& depPath : pending.deps) {
                const auto dit = resolvedFiles.find(depPath);
                if (dit == resolvedFiles.end()) continue;
                const int tfid = dit->second.parsed.fileId;
                if (prefixScope[0] == '@' && tfid != prefixFileId) continue;
                if (varMemberExists(tfid, prefixScope, fname)) { hasOwnVarNow = true; break; }
            }
        }
        if (hasOwnVarNow) {
            pending.noBind = true;
            // 变量成员导入登记（段落级）：限定名读变量（print p.a）时 dottedScope 直达源作用域
            if (pending.enclosingFunc < 0)
                file.memberVarScopes[{pending.segment, prefixDotted + "." + fname}] = prefixScope;
            pending.targetName = prefixDotted;
            pending.bindName = request.bindName.empty() ? fname : request.bindName;
            pending.reexportMember = fname;
            pending.targetNode = namedPrefix ? prefixNode : -1;
            pending.targetFile = namedPrefix ? -1 : prefixFileId;
            pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
            if (pending.deps.empty()) {
                finishImport(file, pending, request.location);
                return true;
            }
            depCanon = pending.deps.front();
            depLocation = request.location;
            return false;
        }
        // 找定义：段落函数优先于同名文件顶层函数（文件模块）。增量索引与旧双重
        // 线性扫描逐项一致（加载序首次命中优先，段落遍在文件顶层遍之前）。
        indexNewFuncFiles();
        int foundFile = -1, foundFunc = -1;
        if (namedPrefix) {
            const auto it = funcImportSegIndex.find(prefixDotted + '\x1f' + fname);
            if (it != funcImportSegIndex.end()) { foundFile = it->second.first; foundFunc = it->second.second; }
        }
        if (foundFile < 0 && prefix.size() == 1) {
            const auto it = funcImportTopIndex.find(prefix[0] + '\x1f' + fname);
            if (it != funcImportTopIndex.end()) { foundFile = it->second.first; foundFunc = it->second.second; }
        }
        if (foundFile < 0) {
            // 虚作用域前缀（如 ↑别名再导出的 big.h）：不在登记树中，根节点先行求值后沿再导出登记定性
            const int virtualRoot = (prefixScope.empty() && prefix.size() > 1)
                                        ? named_.lookup({prefix[0]}) : -1;
            if (virtualRoot >= 0) pending.deps = collectNamedFiles(virtualRoot, file);
            if (!prefixScope.empty() || virtualRoot >= 0) {
                // 直接定义找不到：成员可能由源模块 ↑ 再导出摊入——先把整模块求值完，
                // finishImport 时再定性（变量/函数/仍无则报错）。
                pending.deferredMember = true;
                pending.deferredPrefix = prefixDotted;
                pending.deferredMemberName = fname;
                pending.deferredNamed = namedPrefix || virtualRoot >= 0;
                pending.deferredNode = namedPrefix ? prefixNode : -1;
                pending.deferredFile = namedPrefix ? -1 : prefixFileId;
                pending.targetName = prefixDotted;
                pending.bindName = request.bindName.empty() ? fname : request.bindName;
                pending.reexportMember = fname;
                pending.targetNode = pending.deferredNode;
                pending.targetFile = pending.deferredFile;
                pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
                if (pending.deps.empty()) {
                    finishImport(file, pending, request.location);
                    return true;
                }
                depCanon = pending.deps.front();
                depLocation = request.location;
                return false;
            }
            throw Error(request.location, "找不到模块 " + dotted);
        }
        const FunctionDecl& fn = resolvedFiles.at(filePaths_[(size_t)foundFile]).parsed.functions[(size_t)foundFunc];
        if (!fn.exported) {
            throw Error(request.location, "模块 '" + prefixDotted + "' 中没有公有的函数 '" + fname + "'，不能导入（声明在 " +
                                              describeLocation(fn.location) + "）");
        }
        const std::filesystem::path& foundPath = filePaths_[(size_t)foundFile];
        if (std::find(pending.deps.begin(), pending.deps.end(), foundPath) == pending.deps.end()) {
            pending.deps.push_back(foundPath);
        }
        pending.targetName = prefixDotted;
        pending.reexportMember = fname;
        pending.targetNode = namedPrefix ? prefixNode : -1;
        pending.targetFile = namedPrefix ? -1 : foundFile;
        pending.binding = {false, true, foundFile, -1, foundFunc};
        pending.bindName = request.bindName.empty() ? fname : request.bindName;
        pending.deps.erase(std::remove(pending.deps.begin(), pending.deps.end(), file.parsed.path), pending.deps.end());
        if (pending.deps.empty()) {
            finishImport(file, pending, request.location);
            return true;
        }
        depCanon = pending.deps.front();
        depLocation = request.location;
        return false;
    }

}  // namespace rp::modules
