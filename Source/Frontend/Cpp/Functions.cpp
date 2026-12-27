// 无参函数跨文件面（#18）：函数导入增量索引（indexNewFuncFiles，供 processImportStep
// 的函数导入回退查询）、resolve 末尾统一校验（resolveFunctions：同作用域重复定义、
// 调用目标解析、限定路径导出链、省括号已定义前提，结果写回 CallSite.targetFile/targetFunc；
// 其开头的 priority 跨文件一致性校验随本函数同行，resolve 无条件调用故不受无函数短路影响）、
// 以及内容哈希的函数/调用记录混合（hashFunctionRecords，供 CacheKey.cpp 调用）。
#include "ModuleInternal.h"

#include <set>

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
        // ---- ↑ 再导出函数面展开：目标模块函数视为登记段落定义（同名异源报错），存储/符号归源文件 ----
        struct ExpFuncInfo { std::pair<int, int> origin; Location loc; };
        std::unordered_map<std::string, ExpFuncInfo> reexportedFuncs;  // dest\x1fname -> 源函数
        std::unordered_map<int, std::unordered_map<std::string, ExpFuncInfo>> reexportedTopFuncs;  // dest 文件 -> 名 -> 源
        {
            bool anyRec = false;
            for (const std::filesystem::path& fp : filePaths_)
                if (!resolvedFiles.at(fp).reexports.empty()) { anyRec = true; break; }
            if (anyRec) {
                std::unordered_map<std::string, std::vector<std::pair<std::string, std::pair<int, int>>>> ownFuncsByScope;
                for (const auto& [key, pr] : segmentScope) {
                    const size_t sep = key.find('\x1f');
                    ownFuncsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1), pr);
                }
                const auto ownFuncsOf = [&](const std::string& scope, const std::string& onlyMember) {
                    std::vector<std::pair<std::string, std::pair<int, int>>> out;
                    if (scope.rfind("@f", 0) == 0) {
                        const int tfid = std::stoi(scope.substr(2));
                        if (tfid < 0 || tfid >= (int)filePaths_.size()) return out;
                        for (const auto& [nm, fi] : fileIndex(tfid).topByName)
                            if (onlyMember.empty() || nm == onlyMember) out.emplace_back(nm, std::make_pair(tfid, fi));
                        return out;
                    }
                    const auto it = ownFuncsByScope.find(scope);
                    if (it != ownFuncsByScope.end()) {
                        for (const auto& [nm, pr] : it->second)
                            if (onlyMember.empty() || nm == onlyMember) out.push_back({nm, pr});
                    }
                    return out;
                };
                const auto destDisplay = [&](const std::string& dest) {
                    if (dest.rfind("@f", 0) == 0) {
                        const int tfid = std::stoi(dest.substr(2));
                        if (tfid >= 0 && tfid < (int)filePaths_.size()) return filePaths_[(size_t)tfid].stem().string();
                    }
                    return dest;
                };
                std::unordered_map<std::string, std::vector<const ReexportRec*>> recsByDest;
                std::vector<const ReexportRec*> allRecs;
                for (const std::filesystem::path& fp : filePaths_) {
                    for (const ReexportRec& rec : resolvedFiles.at(fp).reexports) {
                        allRecs.push_back(&rec);
                        recsByDest[reexportDestScope(rec)].push_back(&rec);
                    }
                }
                const std::function<void(const std::string&, const std::string&, const std::string&, const Location&,
                                         std::set<std::string>&)> expandFuncs =
                    [&](const std::string& dest, const std::string& src, const std::string& onlyMember,
                        const Location& viaLoc, std::set<std::string>& visited) {
                    if (!visited.insert(dest + '\x1f' + src + '\x1f' + onlyMember).second) return;
                    for (const auto& [fname2, origin] : ownFuncsOf(src, onlyMember)) {
                        if (dest.rfind("@f", 0) == 0) {
                            const int dfid = std::stoi(dest.substr(2));
                            const auto ownIt = fileIndex(dfid).topByName.find(fname2);
                            if (ownIt != fileIndex(dfid).topByName.end()) {
                                if (origin.first == dfid && origin.second == ownIt->second) continue;
                                const FunctionDecl& prev = resolvedFiles.at(filePaths_[(size_t)dfid]).parsed.functions[(size_t)ownIt->second];
                                throw Error(viaLoc, "再导出的函数 '" + fname2 + "' 与模块 '" + destDisplay(dest) +
                                                        "' 中的函数冲突（此前定义在 " + describeLocation(prev.location) + "）");
                            }
                            auto& topMap = reexportedTopFuncs[dfid];
                            const auto rit = topMap.find(fname2);
                            if (rit != topMap.end()) {
                                if (rit->second.origin == origin) continue;
                                throw Error(viaLoc, "再导出的函数 '" + fname2 + "' 在模块 '" + destDisplay(dest) +
                                                        "' 中有冲突的再导出（此前在 " + describeLocation(rit->second.loc) + "）");
                            }
                            topMap.emplace(fname2, ExpFuncInfo{origin, viaLoc});
                        } else {
                            const std::string key = dest + '\x1f' + fname2;
                            const auto sit = segmentScope.find(key);
                            if (sit != segmentScope.end()) {
                                if (sit->second == origin) continue;
                                const FunctionDecl& prev = resolvedFiles.at(filePaths_[(size_t)sit->second.first]).parsed.functions[(size_t)sit->second.second];
                                throw Error(viaLoc, "再导出的函数 '" + fname2 + "' 与模块 '" + destDisplay(dest) +
                                                        "' 中的函数冲突（此前定义在 " + describeLocation(prev.location) + "）");
                            }
                            const auto rit = reexportedFuncs.find(key);
                            if (rit != reexportedFuncs.end()) {
                                if (rit->second.origin == origin) continue;
                                throw Error(viaLoc, "再导出的函数 '" + fname2 + "' 在模块 '" + destDisplay(dest) +
                                                        "' 中有冲突的再导出（此前在 " + describeLocation(rit->second.loc) + "）");
                            }
                            reexportedFuncs.emplace(key, ExpFuncInfo{origin, viaLoc});
                        }
                    }
                    // 子模块摊平：源模块已导出的直接子段落一并带到 dest.<子段名>（递归含更深层）
                    if (onlyMember.empty() && !src.empty() && src[0] != '@') {
                        const int srcNode = named_.lookup(splitDotted(src));
                        if (srcNode >= 0) {
                            for (const auto& [childScope, childFuncs] : ownFuncsByScope) {
                                (void)childFuncs;
                                if (childScope.size() <= src.size() + 1 || childScope.compare(0, src.size(), src) != 0 ||
                                    childScope[src.size()] != '.') continue;
                                const std::string childName = childScope.substr(src.size() + 1);
                                if (childName.find('.') != std::string::npos) continue;
                                const NamedChild* edge = named_.childEdge(srcNode, childName);
                                if (!edge || !edge->exported) continue;
                                expandFuncs(dest + "." + childName, childScope, "", viaLoc, visited);
                            }
                        }
                    }
                    const auto dit = recsByDest.find(src);
                    if (dit != recsByDest.end()) {
                        for (const ReexportRec* r2 : dit->second) {
                            const std::string d2 = reexportDestScope(*r2);
                            const std::string suffix = (d2.size() >= src.size() && d2.compare(0, src.size(), src) == 0)
                                                           ? d2.substr(src.size()) : std::string{};
                            const std::string target2 = reexportTargetScope(*r2, named_);
                            if (target2.empty()) continue;
                            expandFuncs(dest + suffix, target2, r2->member, r2->location, visited);
                        }
                    }
                };
                std::set<std::string> expandVisited;
                for (const ReexportRec* rec : allRecs) {
                    const std::string target = reexportTargetScope(*rec, named_);
                    if (target.empty()) continue;
                    expandFuncs(reexportDestScope(*rec), target, rec->member, rec->location, expandVisited);
                }
            }
        }
        const auto findInModule = [&](const std::string& segmentKey, bool fileModule, int fileId, const std::string& name,
                                      int& outFile, int& outFunc) -> bool {
            if (!fileModule) {
                const auto it = segmentScope.find(segmentKey + '\x1f' + name);
                if (it != segmentScope.end()) {
                    outFile = it->second.first;
                    outFunc = it->second.second;
                    return true;
                }
            const auto rit = reexportedFuncs.find(segmentKey + '\x1f' + name);
                if (rit == reexportedFuncs.end()) return false;
                outFile = rit->second.origin.first;
                outFunc = rit->second.origin.second;
                return true;
            }
            const FileFuncIndex& idx = fileIndex(fileId);
            const auto it = idx.topByName.find(name);
            if (it != idx.topByName.end()) {
                outFile = fileId;
                outFunc = it->second;
                return true;
            }
            const auto fit = reexportedTopFuncs.find(fileId);
            if (fit == reexportedTopFuncs.end()) return false;
            const auto rit = fit->second.find(name);
            if (rit == fit->second.end()) return false;
            outFile = rit->second.origin.first;
            outFunc = rit->second.origin.second;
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
                    Binding funcBind;
                    bool hasFuncBind = false;
                    if (!binding && call.enclosingFunc >= 0) {
                        // 函数内 import 的模块绑定只在所在函数（含嵌套后代）有效
                        for (int anc = call.enclosingFunc; anc >= 0 && anc < (int)callerParsed.functions.size();) {
                            const auto fit = file.funcBindings.find({anc, call.parts[0]});
                            if (fit != file.funcBindings.end()) { funcBind = fit->second; hasFuncBind = true; break; }
                            anc = callerParsed.functions[(size_t)anc].parentFunc;
                        }
                        if (hasFuncBind) binding = &funcBind;
                    }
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
                            // ↑别名再导出的虚作用域不在登记树中：函数面已有该函数时放行（跳过导出链登记树校验）
                            const std::string joined = joinParts(globalParts, globalParts.size());
                            if (reexportedFuncs.find(joined + '\x1f' + fname) == reexportedFuncs.end()) {
                                throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + (mid.empty() ? fname : mid.back()) + "'，不能导入");
                            }
                        } else {
                            validatePublicChain(globalParts, call.location, call.segment);
                        }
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
                        } else if (reexportedFuncs.find(joinParts(asLocal, asLocal.size()) + '\x1f' + fname) != reexportedFuncs.end()) {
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
                        } else {
                            // ↑ 再导出摊入的函数在登记段落内按本段落定义解析（含裸名）
                            const auto rit = reexportedFuncs.find(call.segment + '\x1f' + fname);
                            if (rit != reexportedFuncs.end()) {
                                outFile = rit->second.origin.first; outFunc = rit->second.origin.second;
                                found = true; viaLocal = true;
                            }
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
                    if (!found && call.enclosingFunc >= 0) {
                        for (int anc = call.enclosingFunc; anc >= 0 && anc < (int)callerParsed.functions.size() && !found;) {
                            const auto fit = file.funcBindings.find({anc, fname});
                            if (fit != file.funcBindings.end() && fit->second.isFunction) {
                                outFile = fit->second.fileId; outFunc = fit->second.funcIndex; found = true;
                            }
                            if (!found) anc = callerParsed.functions[(size_t)anc].parentFunc;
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
