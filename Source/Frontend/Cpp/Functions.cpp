// 无参函数跨文件面（#18）：函数导入增量索引（indexNewFuncFiles，供 processImportStep
// 的函数导入回退查询）、resolve 末尾统一校验（resolveFunctions：同作用域重复定义、
// 调用目标解析、限定路径导出链、省括号已定义前提，结果写回 CallSite.targetFile/targetFunc；
// 其开头的 priority 跨文件一致性校验随本函数同行，resolve 无条件调用故不受无函数短路影响）、
// 以及内容哈希的函数/调用记录混合（hashFunctionRecords，供 CacheKey.cpp 调用）。
#include "ModuleInternal.h"

namespace rp::modules {

    uint64_t hashFunctionRecords(uint64_t hash, const ParsedFile& parsed) {
        // 记录混合的字节序列与 CacheKey.cpp 旧内联段逐字一致（键值不变）；数字串复用缓冲。
        std::string number;
        for (const FunctionDecl& fn : parsed.functions) {
            hash = fnvMix(hash, "function ");
            hash = fnvMix(hash, fn.name);
            hash = fnvMix(hash, " ");
            hash = fnvMix(hash, fn.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(fn.parentFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, fn.exported ? ":1:" : ":0:");
            number.clear(); appendUint(number, (uint64_t)fn.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)fn.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(fn.blockId + 1)); hash = fnvMix(hash, number);  // v11：块实例号
            hash = fnvMix(hash, "\n");
        }
        for (const CallSite& call : parsed.calls) {
            hash = fnvMix(hash, "call ");
            hash = fnvMix(hash, call.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(call.enclosingFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, call.paren ? ":1:" : ":0:");
            hash = fnvMix(hash, joinParts(call.parts, call.parts.size()));
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)call.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)call.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }

    void System::indexNewFuncFiles() {
        while (funcImportIndexedFiles < filePaths_.size()) {
            const int fid = (int)funcImportIndexedFiles++;
            const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
                const FunctionDecl& fn = pf.functions[(size_t)fi];
                if (fn.parentFunc >= 0) continue;
                if (fn.segment.empty()) {
                    funcImportTopIndex.emplace(pf.stem + '\x1f' + fn.name, std::make_pair(fid, fi));
                } else {
                    funcImportSegIndex.emplace(fn.segment + '\x1f' + fn.name, std::make_pair(fid, fi));
                }
            }
        }
    }

    // ---------------- 无参函数跨文件校验（#18 F1/F2） ----------------
    // Parser 只登记了本文件的定义与调用形态；跨文件作用域（同名模块段落合并）、
    // 调用查找链、省括号已定义前提与限定路径导出链须在全部文件加载后判（本函数）。
    // 判定结果写回 CallSite.targetFile/targetFunc；函数体内未解析到的裸名不判定。
    void System::resolveFunctions() {
        size_t totalFuncs = 0, totalCalls = 0;
        for (const auto& path : filePaths_) {
            const ParsedFile& parsed = resolvedFiles.at(path).parsed;
            totalFuncs += parsed.functions.size();
            totalCalls += parsed.calls.size();
        }
        // priority 跨文件一致性（同段跨文件合并，与导出标志冲突同口径）：同段全名显式数字
        // 必须唯一，不一致在后声明处报错。单文件内冲突已由 Parser 拒绝，这里管跨文件与接口恢复。
        {
            struct PrioPrev { int priority; Location location; };
            std::unordered_map<std::string, PrioPrev> seenPrio;
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (size_t di = 0; di < parsed.declared.size(); ++di) {
                    const DeclaredModule& decl = parsed.declared[di];
                    if (decl.priority < 0) continue;
                    std::string full = decl.segment;
                    for (int par = decl.parent; par >= 0; par = parsed.declared[(size_t)par].parent) {
                        full = parsed.declared[(size_t)par].segment + "." + full;
                    }
                    const Location here{filePaths_[(size_t)fid].string(), decl.line, decl.col};
                    const auto [it, inserted] = seenPrio.emplace(full, PrioPrev{decl.priority, here});
                    if (!inserted && it->second.priority != decl.priority) {
                        throw Error(here, "模块 '" + full + "' priority 冲突：此前为 " + std::to_string(it->second.priority) +
                                              "，在 " + describeLocation(it->second.location) + "；此处为 " +
                                              std::to_string(decl.priority) + "，不能合并");
                    }
                }
            }
        }
        if (totalFuncs == 0 && totalCalls == 0) return;

        // 同作用域同名重复定义（跨文件，段落顶层按段落全名合并判定；文件顶层按文件隔离；
        // 函数体内嵌套作用域只在本文件内，已由 Parser 在登记时拒绝）。第二定义处报错并给出两处位置。
        {
            std::unordered_map<std::string, std::pair<int, int>> seen;  // scopeKey+名 -> (fileId, funcIdx)
            for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                    const FunctionDecl& fn = parsed.functions[(size_t)fi];
                    if (fn.parentFunc >= 0) continue;
                    std::string key = fn.segment.empty() ? ("T\x1f" + std::to_string(fid)) : ("S\x1f" + fn.segment);
                    key += '\x1f';
                    key += fn.name;
                    const auto [it, inserted] = seen.emplace(key, std::make_pair(fid, fi));
                    if (!inserted) {
                        const FunctionDecl& prev = resolvedFiles.at(filePaths_[(size_t)it->second.first]).parsed.functions[(size_t)it->second.second];
                        throw Error(fn.location, "函数 '" + fn.name + "' 已定义（此前在 " + describeLocation(prev.location) + "）");
                    }
                }
            }
        }

        // 具名段落作用域索引：段落全名+名 -> (fileId, funcIdx)（重复已在上一步拒绝）
        std::unordered_map<std::string, std::pair<int, int>> segmentScope;
        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                const FunctionDecl& fn = parsed.functions[(size_t)fi];
                if (fn.parentFunc >= 0 || fn.segment.empty()) continue;
                segmentScope.emplace(fn.segment + '\x1f' + fn.name, std::make_pair(fid, fi));
            }
        }

        // 每文件懒建索引：文件顶层名 -> 下标、(外层函数,名) -> 下标。旧实现每条裸名/
        // 文件模块限定调用都线性扫调用方（或目标方）全部函数，万级定义即平方项。
        // 键内嵌套名与顶层名首命中与线性扫描一致（同作用域重名已由 Parser/上一步拒绝）。
        struct FileFuncIndex {
            std::unordered_map<std::string, int> topByName;
            std::unordered_map<std::string, int> nestedByParentName;
        };
        std::vector<std::unique_ptr<FileFuncIndex>> fileIndexes(filePaths_.size());
        const auto fileIndex = [&](int fid) -> const FileFuncIndex& {
            std::unique_ptr<FileFuncIndex>& slot = fileIndexes[(size_t)fid];
            if (!slot) {
                slot = std::make_unique<FileFuncIndex>();
                const ParsedFile& parsed = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                    const FunctionDecl& fn = parsed.functions[(size_t)fi];
                    if (fn.parentFunc >= 0) {
                        slot->nestedByParentName.emplace(std::to_string(fn.parentFunc) + '\x1f' + fn.name, fi);
                    } else if (fn.segment.empty()) {
                        slot->topByName.emplace(fn.name, fi);
                    }
                }
            }
            return *slot;
        };
        const auto findInModule = [&](const std::string& segmentKey, bool fileModule, int fileId, const std::string& name,
                                      int& outFile, int& outFunc) -> bool {
            if (!fileModule) {
                const auto it = segmentScope.find(segmentKey + '\x1f' + name);
                if (it == segmentScope.end()) return false;
                outFile = it->second.first;
                outFunc = it->second.second;
                return true;
            }
            const FileFuncIndex& idx = fileIndex(fileId);
            const auto it = idx.topByName.find(name);
            if (it == idx.topByName.end()) return false;
            outFile = fileId;
            outFunc = it->second;
            return true;
        };

        for (int fid = 0; fid < (int)filePaths_.size(); ++fid) {
            ResolvedFile& file = resolvedFiles.at(filePaths_[(size_t)fid]);
            const ParsedFile& callerParsed = file.parsed;
            for (CallSite& call : file.parsed.calls) {
                const std::string& fname = call.parts.back();
                int outFile = -1, outFunc = -1;
                bool viaLocal = false;
                if (call.parts.size() > 1) {
                    // ---- 限定路径调用：模块.函数()（导出链按 09.4/12 篇校验） ----
                    std::vector<std::string> mid(call.parts.begin() + 1, call.parts.end() - 1);
                    const Binding* binding = file.bindings.find({call.segment, call.parts[0]});
                    std::vector<std::string> globalParts;
                    bool isFileModule = false;
                    int fileModuleId = -1;
                    bool insideChain = false;  // 调用段落在目标模块内（同模块或其祖先段落用子模块）：免导出链
                    if (binding && binding->isFunction) {
                        throw Error(call.location, "'" + call.parts[0] + "' 是函数，不能接路径调用");
                    }
                    if (binding && binding->named) {
                        globalParts = splitDotted(named_.fullName(binding->nodeIndex));
                        globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                        if (named_.lookup(globalParts) < 0) {
                            throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + (mid.empty() ? fname : mid.back()) + "'，不能导入");
                        }
                        validatePublicChain(globalParts, call.location, call.segment);
                    } else if (binding) {
                        if (!mid.empty()) {
                            throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + mid.back() + "'，不能导入");
                        }
                        isFileModule = true;
                        fileModuleId = binding->fileId;
                    } else if (!call.segment.empty()) {
                        // 无绑定：父模块内用子模块（短路径或全名）免 import；其余须先 import
                        std::vector<std::string> asGlobal(call.parts.begin(), call.parts.end() - 1);
                        std::vector<std::string> asLocal = splitDotted(call.segment);
                        asLocal.insert(asLocal.end(), asGlobal.begin(), asGlobal.end());
                        if (named_.lookup(asLocal) >= 0) {
                            globalParts = std::move(asLocal);
                            insideChain = true;
                        } else if (named_.lookup(asGlobal) >= 0 &&
                                   (call.segment == joinParts(asGlobal, asGlobal.size()) ||
                                    (asGlobal.size() > splitDotted(call.segment).size() &&
                                     joinParts(asGlobal, splitDotted(call.segment).size()) == call.segment))) {
                            globalParts = std::move(asGlobal);
                            insideChain = true;
                        } else {
                            throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员");
                        }
                    } else {
                        throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员");
                    }
                    const std::string moduleKey = isFileModule ? std::string{} : joinParts(globalParts, globalParts.size());
                    if (!findInModule(moduleKey, isFileModule, fileModuleId, fname, outFile, outFunc)) {
                        throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有函数 '" + fname + "'");
                    }
                    const FunctionDecl& target = resolvedFiles.at(filePaths_[(size_t)outFile]).parsed.functions[(size_t)outFunc];
                    const bool sameOrAncestorModule =
                        !call.segment.empty() && !isFileModule &&
                        (moduleKey == call.segment || (moduleKey.size() > call.segment.size() &&
                                                       moduleKey.compare(0, call.segment.size(), call.segment) == 0 &&
                                                       moduleKey[call.segment.size()] == '.'));
                    if (!target.exported && !insideChain && !sameOrAncestorModule) {
                        throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有公有的函数 '" + fname +
                                                       "'（声明在 " + describeLocation(target.location) + "），不能调用");
                    }
                } else {
                    // ---- 裸名调用：内层函数作用域 -> 段落作用域 -> 本文件顶层 -> 函数导入绑定 ----
                    bool found = false;
                    const FileFuncIndex& callerIndex = fileIndex(fid);
                    for (int anc = call.enclosingFunc; anc >= 0 && !found;) {
                        const auto nit = callerIndex.nestedByParentName.find(std::to_string(anc) + '\x1f' + fname);
                        if (nit != callerIndex.nestedByParentName.end()) {
                            outFile = fid; outFunc = nit->second; found = true; viaLocal = true;
                        }
                        if (!found) anc = callerParsed.functions[(size_t)anc].parentFunc;
                    }
                    if (!found && !call.segment.empty()) {
                        const auto it = segmentScope.find(call.segment + '\x1f' + fname);
                        if (it != segmentScope.end()) {
                            outFile = it->second.first; outFunc = it->second.second; found = true; viaLocal = true;
                        }
                    }
                    if (!found) {
                        const auto tit = callerIndex.topByName.find(fname);
                        if (tit != callerIndex.topByName.end()) {
                            outFile = fid; outFunc = tit->second; found = true; viaLocal = true;
                        }
                    }
                    if (!found) {
                        if (const Binding* b = file.bindings.find({call.segment, fname}); b && b->isFunction) {
                            outFile = b->fileId; outFunc = b->funcIndex; found = true;
                        }
                    }
                    if (!found) {
                        if (call.enclosingFunc < 0) {
                            // 顶层/段落顶层只认得出的形态：无登记函数的裸名仍按骨架口径拒绝
                            throw Error(call.location, "文件里只能有 import、unimport、module、函数定义和无参函数调用");
                        }
                        continue;  // 函数体内未登记裸名不判定（第 3 条）
                    }
                    if (!call.paren && viaLocal && outFile == fid) {
                        const Location& defLoc = callerParsed.functions[(size_t)outFunc].location;
                        if (defLoc.line > call.location.line ||
                            (defLoc.line == call.location.line && defLoc.col > call.location.col)) {
                            throw Error(call.location, "函数 '" + fname + "' 还没有定义，不能省括号调用（须已在此前定义）");
                        }
                    }
                }
                call.targetFile = outFile;
                call.targetFunc = outFunc;
            }
        }
    }

}  // namespace rp::modules
