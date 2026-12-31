#include "FunctionsResolver.h"

#include "System.h"

#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace rp::modules {
    namespace functions {

        void FuncResolver::run() {
        size_t totalFuncs = 0, totalCalls = 0;
        for (const auto& path : sys_.filePaths_) {
            const ParsedFile& parsed = sys_.resolvedFiles.at(path).parsed;
            totalFuncs += parsed.functions.size();
            totalCalls += parsed.calls.size();
        }
        // priority 按块实例判（第 4 篇 §4.6：同段不同块可带不同 priority），不存在跨块冲突
        // 一说，原同段合并冲突校验已删（块 priority 表见 Parser/Interface v16）。
        if (totalFuncs == 0 && totalCalls == 0) return;

        checkDuplicateDefs();

        buildSegmentScope();

        fileIndexes.resize(sys_.filePaths_.size());
        expandReexports();
        resolveAllCalls();
        }

        void FuncResolver::checkDuplicateDefs() {
        // 同作用域同名重复定义（跨文件，段落顶层按段落全名合并判定；文件顶层按文件隔离；
        // 函数体内嵌套作用域只在本文件内，已由 Parser 在登记时拒绝）。第二定义处报错并给出两处位置。
        {
            std::unordered_map<std::string, std::pair<int, int>> seen;  // scopeKey+名 -> (fileId, funcIdx)
            for (int fid = 0; fid < (int)sys_.filePaths_.size(); ++fid) {
                const ParsedFile& parsed = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
                for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                    const FunctionDecl& fn = parsed.functions[(size_t)fi];
                    if (fn.parentFunc >= 0) continue;
                    std::string key = fn.segment.empty() ? ("T\x1f" + std::to_string(fid)) : ("S\x1f" + fn.segment);
                    key += '\x1f';
                    key += fn.name;
                    key += '|' + fn.dirKey() + '#' + std::to_string(fn.params.size());   // 重载按方向序列+参数个数区分（第 4 篇）
                    const auto [it, inserted] = seen.emplace(key, std::make_pair(fid, fi));
                    if (!inserted) {
                        const FunctionDecl& prev = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)it->second.first]).parsed.functions[(size_t)it->second.second];
                        throw Error(fn.location, "函数 '" + fn.name + "' 已定义（此前在 " + describeLocation(prev.location) + "）");
                    }
                }
            }
        }
        }

        void FuncResolver::buildSegmentScope() {
        // 具名段落作用域索引：段落全名+名 -> (fileId, funcIdx)（重复已在上一步拒绝）
        for (int fid = 0; fid < (int)sys_.filePaths_.size(); ++fid) {
            const ParsedFile& parsed = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                const FunctionDecl& fn = parsed.functions[(size_t)fi];
                if (fn.parentFunc >= 0 || fn.segment.empty()) continue;
                {
                    const std::string skey = fn.segment + '\x1f' + fn.name;
                    const auto [sit, sins] = segmentScope.emplace(skey, std::make_pair(fid, fi));
                    if (!sins && !sys_.resolvedFiles.at(sys_.filePaths_[(size_t)sit->second.first]).parsed.functions[(size_t)sit->second.second].params.empty() && fn.params.empty())
                        sit->second = std::make_pair(fid, fi);   // 旧无参调用优先零参重载
                }
            }
        }
        }

        void FuncResolver::expandReexports() {
        // ---- ↑ 再导出函数面展开：目标模块函数视为登记段落定义（同名异源报错），存储/符号归源文件 ----
        // 再导出面位置驻留池（与 Variables 面同口径）：条目只存下标，拷贝不复制 Location 字符串
        {
            bool anyRec = false;
            for (const std::filesystem::path& fp : sys_.filePaths_)
                if (!sys_.resolvedFiles.at(fp).reexports.empty()) { anyRec = true; break; }
            if (anyRec) {
                for (const auto& [key, pr] : segmentScope) {
                    const size_t sep = key.find('\x1f');
                    ownFuncsByScope[key.substr(0, sep)].emplace_back(key.substr(sep + 1), pr);
                }
                // 再导出登记的作用域串预计算一次（展开逐边重算命名全名在深链上为平方级重复）。
                for (const std::filesystem::path& fp : sys_.filePaths_) {
                    for (const ReexportRec& rec : sys_.resolvedFiles.at(fp).reexports) {
                        allRecs.push_back(&rec);
                        const std::string destScope = reexportDestScope(rec);
                        recDestScopeOf.emplace(&rec, destScope);
                        recTargetScopeOf.emplace(&rec, reexportTargetScope(rec, sys_.named_));
                        recsByDest[destScope].push_back(&rec);
                    }
                }
                // 直接子段落表：父段 -> (子段名, 子段全名)。
                childrenOf.reserve(ownFuncsByScope.size() * 2 + 1);
                for (const auto& kv : ownFuncsByScope) {
                    const std::string& scope = kv.first;
                    const size_t dot = scope.rfind('.');
                    if (dot == std::string::npos) continue;
                    childrenOf[scope.substr(0, dot)].emplace_back(scope.substr(dot + 1), scope);
                }
                // ---- 作用域面备忘（旧逐 dest 全链展开为 entries × 链深）----
                // face(S)：S 导出函数面摊平为相对名条目表，只按源作用域计算一次并缓存；
                // 经 rec 应用到 dest 时逐条插入（冲突判定/同源去重与旧展开逐项一致）。
                // Own 条目 via 取应用 rec 位置；Via 条目携带引入层 rec 位置——报错定位与旧实现逐项一致。
                // 环路径（inProgress 命中）的构建结果不入缓存、按 demand 重算；同源重复条目
                // 建面期去重（appendContrib），异源同名保留、应用时判定。
                faceCache.reserve(allRecs.size() * 2 + 16);
                faceFilteredCache.reserve(allRecs.size() * 2 + 16);
                // Own 条目按作用域备忘 + (作用域,名) 索引（与 Variables 面同口径）
                for (const auto& [scope, fns] : ownFuncsByScope)
                    for (const auto& [nm, pr] : fns)
                        ownEntryIndex.emplace(scope + '\x1f' + nm, FaceEntry{nm, pr, -1, true});
                for (int tfid = 0; tfid < (int)sys_.filePaths_.size(); ++tfid) {
                    const std::string atScope = "@f" + std::to_string(tfid);
                    for (const auto& [nm, fi] : fileIndex(tfid).topByName)
                        ownEntryIndex.emplace(atScope + '\x1f' + nm, FaceEntry{nm, std::make_pair(tfid, fi), -1, true});
                }
                for (const ReexportRec* rec : allRecs) {
                    const std::string& target = recTargetScopeOf.at(rec);
                    if (target.empty()) continue;
                    bool tainted = false;
                    Face face = rec->member.empty() ? faceFullCached(target, tainted)
                                                    : faceFiltered(target, rec->member, tainted);
                    applyFace(recDestScopeOf.at(rec), face, rec->location);
                    if (faceCacheTotal > 2000000) {  // 面备忘超限整表淘汰（miss 重算，语义不变）
                        faceCache.clear();
                        faceFilteredCache.clear();
                        faceCacheTotal = 0;
                    }
                }
            }
        }
        }

        void FuncResolver::resolveAllCalls() {
        for (int fid = 0; fid < (int)sys_.filePaths_.size(); ++fid) {
            ResolvedFile& file = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]);
            const ParsedFile& callerParsed = file.parsed;
            for (CallSite& call : file.parsed.calls) {
                const std::string& fname = call.parts.back();
                int outFile = -1, outFunc = -1;
                bool proceed = true;
                if (call.parts.size() > 1) {
                    resolveQualifiedCall(fid, file, callerParsed, call, outFile, outFunc);
                } else {
                    bool viaLocal = false;
                    proceed = resolveBareCall(fid, file, callerParsed, call, outFile, outFunc, viaLocal);
                }
                if (!proceed) continue;
                finishCallResolution(call, outFile, outFunc);
            }
        }
        }

        void FuncResolver::resolveQualifiedCall(int fid, ResolvedFile& file, const ParsedFile& callerParsed,
                                              CallSite& call, int& outFile, int& outFunc) {
            (void)fid;
            const std::string& fname = call.parts.back();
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
            // 成员导入过的函数（import p.面积 后写 p.面积()）：模块名本身无绑定、只有成员绑定
            // （键为 {段落, 成员名}），先查它并核对目标函数确属本调用路径的模块，命中即定论
            // （成员存在且公有在导入完成时已验）；核对不上按未导入继续走下面导出链。
            bool viaMember = false;
            if (!binding) {
                const Binding* mb = file.bindings.find({call.segment, fname});
                Binding mfuncBind;
                bool hasMFuncBind = false;
                if (!mb && call.enclosingFunc >= 0) {
                    for (int anc = call.enclosingFunc; anc >= 0 && anc < (int)callerParsed.functions.size();) {
                        const auto fit = file.funcBindings.find({anc, fname});
                        if (fit != file.funcBindings.end()) { mfuncBind = fit->second; hasMFuncBind = true; break; }
                        anc = callerParsed.functions[(size_t)anc].parentFunc;
                    }
                    if (hasMFuncBind) mb = &mfuncBind;
                }
                if (mb && mb->isFunction && mb->fileId >= 0 && mb->funcIndex >= 0) {
                    const FunctionDecl& tf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)mb->fileId]).parsed.functions[(size_t)mb->funcIndex];
                    const std::vector<std::string> modParts(call.parts.begin(), call.parts.end() - 1);
                    const std::string modJoined = joinParts(modParts, modParts.size());
                    const bool belongs = tf.segment == modJoined ||
                        (tf.segment.empty() && call.parts.size() == 2 &&
                         sys_.resolvedFiles.at(sys_.filePaths_[(size_t)mb->fileId]).parsed.stem == call.parts[0]);
                    if (belongs) {
                        outFile = mb->fileId;
                        outFunc = mb->funcIndex;
                        viaMember = true;
                    }
                }
            }
            if (!viaMember && !binding) {
                // 成员已导入为变量（import p.a 后把 p.a 当函数调用）：直说类型不对，不误报未导入
                const std::string joinedAll = joinParts(call.parts, call.parts.size());
                if (file.memberVarScopes.count({call.segment, joinedAll}))
                    throw Error(call.location, "'" + fname + "' 是变量，不是函数，不能这样调用（读取值直接写 " + joinedAll + "）");
            }
            if (viaMember) {
                // 成员导入已定论，免导出链
            } else if (binding && binding->isFunction) {
                throw Error(call.location, "'" + call.parts[0] + "' 是函数，不能接路径调用");
            } else if (binding && binding->named) {
                globalParts = splitDotted(sys_.named_.fullName(binding->nodeIndex));
                globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                if (sys_.named_.lookup(globalParts) < 0) {
                    // ↑别名再导出的虚作用域不在登记树中：函数面已有该函数时放行（跳过导出链登记树校验）
                    const std::string joined = joinParts(globalParts, globalParts.size());
                    if (reexportedFuncs.find(joined + '\x1f' + fname) == reexportedFuncs.end()) {
                        throw Error(call.location, "模块 '" + call.parts[0] + "' 中没有公有的 '" + (mid.empty() ? fname : mid.back()) + "'，不能导入");
                    }
                } else {
                    sys_.validatePublicChain(globalParts, call.location, call.segment);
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
                if (sys_.named_.lookup(asLocal) >= 0) {
                    globalParts = std::move(asLocal);
                    insideChain = true;
                } else if (reexportedFuncs.find(joinParts(asLocal, asLocal.size()) + '\x1f' + fname) != reexportedFuncs.end()) {
                    globalParts = std::move(asLocal);
                    insideChain = true;
                } else if (sys_.named_.lookup(asGlobal) >= 0 &&
                           (call.segment == joinParts(asGlobal, asGlobal.size()) ||
                            (asGlobal.size() > splitDotted(call.segment).size() &&
                             joinParts(asGlobal, splitDotted(call.segment).size()) == call.segment))) {
                    globalParts = std::move(asGlobal);
                    insideChain = true;
                } else {
                    throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员（先 import " + call.parts[0] + " 导入整个模块，或 import " + joinParts(call.parts, call.parts.size()) + " 导入该成员）");
                }
            } else {
                throw Error(call.location, "还没有导入 '" + call.parts[0] + "'，不能使用它的成员（先 import " + call.parts[0] + " 导入整个模块，或 import " + joinParts(call.parts, call.parts.size()) + " 导入该成员）");
            }
            if (!viaMember) {
                const std::string moduleKey = isFileModule ? std::string{} : joinParts(globalParts, globalParts.size());
                if (!findInModule(moduleKey, isFileModule, fileModuleId, fname, outFile, outFunc)) {
                    throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有函数 '" + fname + "'");
                }
                const FunctionDecl& target = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)outFile]).parsed.functions[(size_t)outFunc];
                const bool sameOrAncestorModule =
                    !call.segment.empty() && !isFileModule &&
                    (moduleKey == call.segment || (moduleKey.size() > call.segment.size() &&
                                                   moduleKey.compare(0, call.segment.size(), call.segment) == 0 &&
                                                   moduleKey[call.segment.size()] == '.'));
                if (!target.exported && !insideChain && !sameOrAncestorModule) {
                    throw Error(call.location, "模块 '" + (isFileModule ? call.parts[0] : moduleKey) + "' 中没有公有的函数 '" + fname +
                                                   "'（声明在 " + describeLocation(target.location) + "），不能调用");
                }
            }
        }

        // 调用头名可能是函数值槽位（参数或被赋过函数值的变量）：函数解析不判定，留待 FuncAddrAnalyzer 按精确绑定解析。
        // 只做宽松 presence 扫描：参数链命中，或存在变量记录（右值 Ref 形态、作用域链可见）。
        static bool headNameMayBeFuncSlot(const ParsedFile& pf, const CallSite& call) {
            const std::string& fname = call.parts.back();
            for (int anc = call.enclosingFunc; anc >= 0 && anc < (int)pf.functions.size();) {
                for (const FuncParam& pm : pf.functions[(size_t)anc].params)
                    if (pm.name == fname) return true;
                anc = pf.functions[(size_t)anc].parentFunc;
            }
            const auto inChain = [&](int anc) {
                for (int a = call.enclosingFunc; a >= 0 && a < (int)pf.functions.size(); a = pf.functions[(size_t)a].parentFunc)
                    if (a == anc) return true;
                return false;
            };
            for (const VarStmt& vs : pf.variables) {
                if (vs.lhsParts.size() != 1 || vs.name != fname || vs.valueKind != VarValueKind::Ref) continue;
                if (vs.enclosingFunc < 0) {
                    if (vs.segment == call.segment) return true;
                } else if (inChain(vs.enclosingFunc)) {
                    return true;
                }
            }
            return false;
        }

        bool FuncResolver::resolveBareCall(int fid, ResolvedFile& file, const ParsedFile& callerParsed,
                                           CallSite& call, int& outFile, int& outFunc, bool& viaLocal) {
            const std::string& fname = call.parts.back();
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
                if (headNameMayBeFuncSlot(callerParsed, call))
                    return false;  // 调用头是参数/变量槽位：不判定，留待 FuncAddrAnalyzer 按绑定精确定位
                if (call.enclosingFunc < 0) {
                    // 顶层/段落顶层只认得出的形态：无登记函数的裸名仍按骨架口径拒绝
                    throw Error(call.location, "裸名 '" + fname + "' 未定义为函数、也未导入（文件里只能有 import、unimport、module、函数定义和无参函数调用）");
                }
                // 带括号的调用不可能是变量读：函数不存在必须编译期报错（裸名无括号仍按变量读回退，不判定）
                if (call.paren)
                    throw Error(call.location, "函数 '" + fname + "' 不存在（未定义或未导入），不能调用");
return false;  // 函数体内未登记裸名不判定（第 3 条）
            }
            if (!call.paren && viaLocal && outFile == fid) {
                const Location& defLoc = callerParsed.functions[(size_t)outFunc].location;
                if (defLoc.line > call.location.line ||
                    (defLoc.line == call.location.line && defLoc.col > call.location.col)) {
                    throw Error(call.location, "函数 '" + fname + "' 还没有定义，不能省括号调用（须已在此前定义）");
                }
            }
            return true;
        }

        void FuncResolver::finishCallResolution(CallSite& call, int outFile, int outFunc) {
        call.targetFile = outFile;
        call.targetFunc = outFunc;
        if (!call.paren && outFile >= 0 && outFunc >= 0) {
            // 无括号裸调用到带必填参数的函数：指明要写括号传参（旧口径无此校验、错误落到代码生成）
            const FunctionDecl& tf2 = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)outFile]).parsed.functions[(size_t)outFunc];
            int required = 0;
            for (const FuncParam& pm : tf2.params)
                if (!pm.output && !pm.hasDefault) ++required;
            if (required > call.argCount) {
                const std::string joined = joinParts(call.parts, call.parts.size());
                throw Error(call.location, "函数 '" + joined + "' 需要 " + std::to_string(required) +
                                               " 个参数，裸名调用不能省略括号，请写 " + joined + "(...) 并传入实参");
            }
        }


        }

        const FuncResolver::FileFuncIndex& FuncResolver::fileIndex(int fid) {
        std::unique_ptr<FileFuncIndex>& slot = fileIndexes[(size_t)fid];
        if (!slot) {
            slot = std::make_unique<FileFuncIndex>();
            const ParsedFile& parsed = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)fid]).parsed;
            for (int fi = 0; fi < (int)parsed.functions.size(); ++fi) {
                const FunctionDecl& fn = parsed.functions[(size_t)fi];
                const auto preferEmplace = [&](std::unordered_map<std::string, int>& m, const std::string& k2) {
                    const auto [it2, ins2] = m.emplace(k2, fi);
                    if (!ins2 && !parsed.functions[(size_t)it2->second].params.empty() && fn.params.empty())
                        it2->second = fi;   // 旧无参调用优先零参重载
                };
                if (fn.parentFunc >= 0) {
                    preferEmplace(slot->nestedByParentName, std::to_string(fn.parentFunc) + '\x1f' + fn.name);
                } else if (fn.segment.empty()) {
                    preferEmplace(slot->topByName, fn.name);
                }
            }
        }
        return *slot;
        }

        int FuncResolver::internFaceLoc(const Location& loc) {
            std::string key = loc.file + '\x1f' + std::to_string(loc.line) + '\x1f' + std::to_string(loc.col);
            const auto it = faceLocIdx.find(key);
            if (it != faceLocIdx.end()) return it->second;
            const int idx = (int)faceLocs.size();
            faceLocs.push_back(loc);
            faceLocIdx.emplace(std::move(key), idx);
            return idx;
        }

        std::string FuncResolver::destDisplay(const std::string& dest) {
            if (dest.rfind("@f", 0) == 0) {
                const int tfid = std::stoi(dest.substr(2));
                if (tfid >= 0 && tfid < (int)sys_.filePaths_.size()) return sys_.filePaths_[(size_t)tfid].stem().string();
            }
            return dest;
        }

        int FuncResolver::srcNodeOf(const std::string& scope) {
            const auto it = srcNodeCache.find(scope);
            if (it != srcNodeCache.end()) return it->second;
            const int node = sys_.named_.lookup(splitDotted(scope));
            srcNodeCache.emplace(scope, node);
            return node;
        }

        const FuncResolver::Face& FuncResolver::ownFaceOf(const std::string& scope) {
                    const auto it = ownFaceCache.find(scope);
                    if (it != ownFaceCache.end()) return it->second;
                    Face face;
                    if (scope.rfind("@f", 0) == 0) {
                        const int tfid = std::stoi(scope.substr(2));
                        if (tfid >= 0 && tfid < (int)sys_.filePaths_.size())
                            for (const auto& [nm, fi] : fileIndex(tfid).topByName)
                                face.push_back(FaceEntry{nm, std::make_pair(tfid, fi), -1, true});
                    } else {
                        const auto oit = ownFuncsByScope.find(scope);
                        if (oit != ownFuncsByScope.end())
                            for (const auto& [nm, pr] : oit->second)
                                face.push_back(FaceEntry{nm, pr, -1, true});
                    }
                    return ownFaceCache.emplace(scope, std::move(face)).first->second;
        }

        void FuncResolver::ownEntriesOf(const std::string& scope, Face& out) {
                    for (const FaceEntry& e : ownFaceOf(scope)) out.push_back(e);
        }

                // 把 contrib 条目并入 out：跨 rec 时 Own 转 Via（该 rec 位置），Via 保持原位置。
                // 建面期去重：同一 (相对名, 源函数) 重复条目保留只放大菱形路径数（面大小随路径数
                // 翻倍，深菱形即指数爆炸/OOM）；applyFace 对同源重复条目本就跳过，保留首见
                // （via 随首条）与旧逐条应用逐项等价。判等字段与 applyFace 同源判定一致。
                // 去重键 = 相对名 + 源函数（判等与 applyFace 同源判定一致）；按帧增量维护 seen
                // （appendContrib 定义于 FaceFrame 之后，与 Variables 面同构）
        FuncResolver::FaceKey FuncResolver::faceKeyOf(const FaceEntry& e) {
                    return FaceKey{e.rel, e.origin.first, e.origin.second};
        }

                // 面求值迭代化（显式栈）：与旧递归版 faceFull/faceFiltered 逐项等价——条目顺序
                // （Own→子段摊平→各 rec 贡献）、环命中污染传播、未污染结果才入缓存、建面期同源
                // 去重（appendContrib）。递归版深度即再导出链深，万级深度默认栈即溢出段错误。
                // contrib 并入帧 out：空 out 快路径整表并入（各 Face 内部已去重）；seen 失效时先从 out 重建
        void FuncResolver::appendContrib(FaceFrame& fr, Face& contrib, const Location& recLoc) {
                    Face& out = fr.out;
                    const int locIdx = internFaceLoc(recLoc);
                    if (out.empty()) {
                        for (auto& e : contrib) {
                            if (e.own) { e.own = false; e.viaIdx = locIdx; }
                            out.push_back(std::move(e));
                        }
                        fr.seenReady = false;
                        return;
                    }
                    if (!fr.seenReady) {
                        fr.seen.clear();
                        fr.seen.reserve(out.size() + contrib.size());
                        for (const FaceEntry& e : out) fr.seen.insert(faceKeyOf(e));
                        fr.seenReady = true;
                    }
                    for (auto& e : contrib) {
                        if (!fr.seen.insert(faceKeyOf(e)).second) continue;
                        if (e.own) { e.own = false; e.viaIdx = locIdx; }
                        out.push_back(std::move(e));
                    }
        }

        FuncResolver::Face FuncResolver::evalFace(bool full, const std::string& scope, const std::string& member, bool& taintedOut) {
                    if (full) {
                        const auto it = faceCache.find(scope);
                        if (it != faceCache.end()) { taintedOut = false; return it->second; }
                    } else {
                        const auto it = faceFilteredCache.find(scope + '\x1f' + member);
                        if (it != faceFilteredCache.end()) { taintedOut = false; return it->second; }
                    }
                    const std::string rootKey = full ? scope + '\x1f' : scope + '\x1f' + member;
                    if (faceInProgress.count(rootKey)) { taintedOut = true; return Face{}; }
                    std::vector<FaceFrame> stack;
                    const auto pushFrame = [&](bool fFull, const std::string& fScope, const std::string& fMember, bool isRoot) {
                        FaceFrame fr;
                        fr.scope = fScope;
                        fr.member = fFull ? std::string{} : fMember;
                        fr.full = fFull;
                        fr.isRoot = isRoot;
                        faceInProgress.insert(fFull ? fScope + '\x1f' : fScope + '\x1f' + fMember);
                        if (fFull) {
                            ownEntriesOf(fScope, fr.out);
                            fr.seen.reserve(fr.out.size() + 16);
                            for (const FaceEntry& e : fr.out) fr.seen.insert(faceKeyOf(e));
                            // 子模块摊平：已导出直接子段落的面带 <子段名>. 前缀并入（名单预筛，顺序不变）
                            if (!fScope.empty() && fScope[0] != '@') {
                                const int srcNode = srcNodeOf(fScope);
                                if (srcNode >= 0) {
                                    const auto cit = childrenOf.find(fScope);
                                    if (cit != childrenOf.end())
                                        for (const auto& [childName, childScope] : cit->second) {
                                            const NamedChild* edge = sys_.named_.childEdge(srcNode, childName);
                                            if (edge && edge->exported)
                                                fr.kids.emplace_back(childName, childScope);
                                        }
                                }
                            }
                        } else {
                            const auto oit = ownEntryIndex.find(fScope + '\x1f' + fMember);
                            if (oit != ownEntryIndex.end()) {
                                fr.out.push_back(oit->second);
                                fr.seen.insert(faceKeyOf(oit->second));
                            }
                        }
                        stack.push_back(std::move(fr));
                    };
                    // 子请求即时解析：入缓存→拷贝结果（未污染）；环命中→空+污染；否则返回 false 须入栈。
                    Face subResult;
                    bool subTainted = false;
                    const auto trySub = [&](bool sFull, const std::string& sScope, const std::string& sMember) -> bool {
                        subResult.clear();
                        subTainted = false;
                        if (sFull) {
                            const auto it = faceCache.find(sScope);
                            if (it != faceCache.end()) { subResult = it->second; return true; }
                            if (faceInProgress.count(sScope + '\x1f')) { subTainted = true; return true; }
                        } else {
                            const std::string k = sScope + '\x1f' + sMember;
                            const auto it = faceFilteredCache.find(k);
                            if (it != faceFilteredCache.end()) { subResult = it->second; return true; }
                            if (faceInProgress.count(k)) { subTainted = true; return true; }
                        }
                        return false;
                    };
                    pushFrame(full, scope, member, true);
                    while (!stack.empty()) {
                        FaceFrame& fr = stack.back();
                        bool pushed = false;
                        if (fr.full) {
                            while (fr.kidIdx < fr.kids.size()) {
                                const std::string childName = fr.kids[fr.kidIdx].first;
                                const std::string childScope = fr.kids[fr.kidIdx].second;
                                ++fr.kidIdx;
                                if (trySub(true, childScope, {})) {
                                    if (subTainted) fr.tainted = true;
                                    for (auto& e : subResult) {
                                        e.rel = childName + '.' + e.rel;
                                        if (fr.seenReady) fr.seen.insert(faceKeyOf(e));
                                        fr.out.push_back(std::move(e));
                                    }
                                    continue;
                                }
                                fr.pendKind = 1;
                                fr.pendChild = childName;
                                pushFrame(true, childScope, {}, false);
                                pushed = true;
                                break;
                            }
                            if (pushed) continue;
                        }
                        if (!fr.recsLoaded) {
                            fr.recsLoaded = true;
                            const auto dit = recsByDest.find(fr.scope);
                            if (dit != recsByDest.end()) fr.recs = &dit->second;
                        }
                        if (fr.recs != nullptr) {
                            while (fr.recIdx < fr.recs->size()) {
                                const ReexportRec* r2 = (*fr.recs)[fr.recIdx++];
                                const std::string& target2 = recTargetScopeOf.at(r2);
                                if (target2.empty()) continue;
                                const bool sFull = r2->member.empty();
                                if (trySub(sFull, target2, r2->member)) {
                                    if (subTainted) fr.tainted = true;
                                    appendContrib(fr, subResult, r2->location);
                                    continue;
                                }
                                fr.pendKind = 2;
                                fr.pendLoc = r2->location;
                                pushFrame(sFull, target2, r2->member, false);
                                pushed = true;
                                break;
                            }
                            if (pushed) continue;
                        }
                        // 帧完成：出在途集、未污染入缓存；结果并入父帧待并入点（或作根结果返回）
                        const bool fFull = fr.full;
                        const std::string fKey = fFull ? fr.scope + '\x1f' : fr.scope + '\x1f' + fr.member;
                        const std::string fScope = fr.scope;
                        const bool fTainted = fr.tainted;
                        const bool fRoot = fr.isRoot;
                        Face result = std::move(fr.out);
                        stack.pop_back();
                        faceInProgress.erase(fKey);
                        if (!fTainted && fRoot) {
                            faceCacheTotal += (long long)result.size();
                            if (fFull) faceCache.emplace(fScope, result);
                            else faceFilteredCache.emplace(fKey, result);
                        }
                        if (stack.empty()) { taintedOut = fTainted; return result; }
                        FaceFrame& parent = stack.back();
                        if (fTainted) parent.tainted = true;
                        if (parent.pendKind == 1) {
                            for (auto& e : result) {
                                e.rel = parent.pendChild + '.' + e.rel;
                                if (parent.seenReady) parent.seen.insert(faceKeyOf(e));
                                parent.out.push_back(std::move(e));
                            }
                        } else {
                            appendContrib(parent, result, parent.pendLoc);
                        }
                        parent.pendKind = 0;
                    }
                    taintedOut = false;
                    return Face{};  // 不可达：根帧完成即返回
        }

        FuncResolver::Face FuncResolver::faceFullCached(const std::string& scope, bool& tainted) {
                    return evalFace(true, scope, {}, tainted);
        }

        FuncResolver::Face FuncResolver::faceFiltered(const std::string& scope, const std::string& member, bool& tainted) {
                    return evalFace(false, scope, member, tainted);
        }

                // 面应用：相对名拆为 (dest 子路径, 叶名) 逐条插入，判定逻辑与旧展开逐项一致（含 @f 文件面）。
        void FuncResolver::applyFace(const std::string& dest, const Face& face, const Location& applyVia) {
                    for (const FaceEntry& e : face) {
                        std::string ins = dest;
                        std::string leaf = e.rel;
                        const size_t dot = e.rel.rfind('.');
                        if (dot != std::string::npos) {
                            ins = dest + '.' + e.rel.substr(0, dot);
                            leaf = e.rel.substr(dot + 1);
                        }
                        const Location& via = e.own ? applyVia : faceLocs[(size_t)e.viaIdx];
                        const auto& origin = e.origin;
                        if (ins.rfind("@f", 0) == 0) {
                            const int dfid = std::stoi(ins.substr(2));
                            const auto ownIt = fileIndex(dfid).topByName.find(leaf);
                            if (ownIt != fileIndex(dfid).topByName.end()) {
                                if (origin.first == dfid && origin.second == ownIt->second) continue;
                                const FunctionDecl& prev = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)dfid]).parsed.functions[(size_t)ownIt->second];
                                throw Error(via, "再导出的函数 '" + leaf + "' 与模块 '" + destDisplay(ins) +
                                                        "' 中的函数冲突（此前定义在 " + describeLocation(prev.location) + "）");
                            }
                            auto& topMap = reexportedTopFuncs[dfid];
                            const auto rit = topMap.find(leaf);
                            if (rit != topMap.end()) {
                                if (rit->second.origin == origin) continue;
                                throw Error(via, "再导出的函数 '" + leaf + "' 在模块 '" + destDisplay(ins) +
                                                        "' 中有冲突的再导出（此前在 " + describeLocation(faceLocs[(size_t)rit->second.locIdx]) + "）");
                            }
                            topMap.emplace(leaf, ExpFuncInfo{origin, e.own ? internFaceLoc(applyVia) : e.viaIdx});
                        } else {
                            const std::string key = ins + '\x1f' + leaf;
                            const auto sit = segmentScope.find(key);
                            if (sit != segmentScope.end()) {
                                if (sit->second == origin) continue;
                                const FunctionDecl& prev = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)sit->second.first]).parsed.functions[(size_t)sit->second.second];
                                throw Error(via, "再导出的函数 '" + leaf + "' 与模块 '" + destDisplay(ins) +
                                                        "' 中的函数冲突（此前定义在 " + describeLocation(prev.location) + "）");
                            }
                            const auto rit = reexportedFuncs.find(key);
                            if (rit != reexportedFuncs.end()) {
                                if (rit->second.origin == origin) continue;
                                throw Error(via, "再导出的函数 '" + leaf + "' 在模块 '" + destDisplay(ins) +
                                                        "' 中有冲突的再导出（此前在 " + describeLocation(faceLocs[(size_t)rit->second.locIdx]) + "）");
                            }
                            reexportedFuncs.emplace(key, ExpFuncInfo{origin, e.own ? internFaceLoc(applyVia) : e.viaIdx});
                        }
                    }
        }

        bool FuncResolver::findInModule(const std::string& segmentKey, bool fileModule, int fileId, const std::string& name, int& outFile, int& outFunc) {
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
        }

    }  // namespace functions
}  // namespace rp::modules
