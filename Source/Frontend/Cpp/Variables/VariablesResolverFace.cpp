#include "VariablesResolver.h"

#include "System.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace rp::modules {
    namespace variables {

        std::string VarResolver::scopeDisplay(const std::string& scope) {
            if (scope.rfind("@f", 0) == 0) {
                const int tfid = std::stoi(scope.substr(2));
                if (tfid >= 0 && tfid < (int)sys_.filePaths_.size()) return sys_.filePaths_[(size_t)tfid].stem().string();
            }
            return scope;
        }

        int VarResolver::internFaceLoc(const Location& loc) {
            std::string key = loc.file + '\x1f' + std::to_string(loc.line) + '\x1f' + std::to_string(loc.col);
            const auto it = faceLocIdx.find(key);
            if (it != faceLocIdx.end()) return it->second;
            const int idx = (int)faceLocs.size();
            faceLocs.push_back(loc);
            faceLocIdx.emplace(std::move(key), idx);
            return idx;
        }

        int VarResolver::srcNodeOf(const std::string& scope) {
                    const auto it = srcNodeCache.find(scope);
                    if (it != srcNodeCache.end()) return it->second;
                    const int node = sys_.named_.lookup(splitDotted(scope));
                    srcNodeCache.emplace(scope, node);
                    return node;
        }

        CellRef VarResolver::exportedCell(const std::string& scope, const std::string& name, const Location& loc) {
            const auto tit = trueCells.find(trueKey(scope, name));
            if (tit != trueCells.end() && tit->second.exported)  // 真全局与块变量都导出时认真全局
                return {VarBinding::TrueGlobal, tit->second.fileId, -1, scope, name};
            const auto rit = reexportedVarIdx.find(trueKey(scope, name));
            if (rit != reexportedVarIdx.end())  // ↑ 再导出摊入的变量：存储归源模块
                return rit->second.ref;
            const auto bit = exportedBlockIdx.find(trueKey(scope, name));
            if (bit != exportedBlockIdx.end())
                return {VarBinding::BlockGlobal, bit->second.first, bit->second.second, scope, name};
            throw Error(loc, "模块 '" + scopeDisplay(scope) + "' 中没有导出的变量 '" + name + "'");
        }

        std::string VarResolver::dottedScope(ResolvedFile& file, const std::string& stmtSegment,
                                    const std::vector<std::string>& parts, const Location& loc, bool throwOnError,
                                    int enclosingFunc) {
            const std::vector<std::string> modParts(parts.begin(), parts.end() - 1);
            const std::vector<std::string> mid(parts.begin() + 1, parts.end() - 1);
            const Binding* binding = file.bindings.find({stmtSegment, parts[0]});
            Binding funcBind;
            bool hasFuncBind = false;
            if (!binding && enclosingFunc >= 0) {
                // 函数体内 import 的模块绑定只在所在函数（含其嵌套后代）有效：沿外层链查 funcBindings
                for (int anc = enclosingFunc; anc >= 0 && anc < (int)file.parsed.functions.size();) {
                    const auto fit = file.funcBindings.find({anc, parts[0]});
                    if (fit != file.funcBindings.end()) { funcBind = fit->second; hasFuncBind = true; break; }
                    anc = file.parsed.functions[(size_t)anc].parentFunc;
                }
                if (hasFuncBind) binding = &funcBind;
            }
            const auto failWith = [&](const std::string& msg) -> std::string {
                if (throwOnError) throw Error(loc, msg);
                return {};
            };
            if (binding && binding->isFunction)
                return failWith("'" + parts[0] + "' 是函数，不能接变量路径");
            if (binding && binding->named) {
                std::vector<std::string> globalParts = splitDotted(sys_.named_.fullName(binding->nodeIndex));
                globalParts.insert(globalParts.end(), mid.begin(), mid.end());
                if (sys_.named_.lookup(globalParts) < 0) {
                    // ↑别名再导出的虚作用域（<段落>.<别名>[.子段]）不在登记树中：面上已有该变量时放行
                    const std::string joined = joinParts(globalParts, globalParts.size());
                    if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                    return failWith("模块 '" + parts[0] + "' 中没有 '" + (mid.empty() ? std::string{} : mid.back() + ".") + parts.back() + "'");
                }
                if (throwOnError) sys_.validatePublicChain(globalParts, loc, stmtSegment);
                return joinParts(globalParts, globalParts.size());
            }
            if (binding) {  // 文件模块：只允许直达该文件顶层变量（段落须整名 import）
                if (!mid.empty())
                    return failWith("模块 '" + parts[0] + "' 中没有公有的 '" + mid.back() + "'");
                return "@f" + std::to_string(binding->fileId);
            }
            // 变量成员导入登记直达（import p.a 后 print p.a）：成员导入不建模块绑定，查登记表定源作用域
            {
                const auto mit = file.memberVarScopes.find({stmtSegment, joinParts(parts, parts.size())});
                if (mit != file.memberVarScopes.end()) return mit->second;
            }
            // 函数成员导入过的点分路径作值读（import p.面积 后 print p.面积）：成员确已导入、只是函数不能作值
            if (const Binding* mb = file.bindings.find({stmtSegment, parts.back()});
                mb && mb->isFunction && mb->fileId >= 0 && mb->funcIndex >= 0) {
                const FunctionDecl& tf = sys_.resolvedFiles.at(sys_.filePaths_[(size_t)mb->fileId]).parsed.functions[(size_t)mb->funcIndex];
                const std::string modJoined = joinParts(std::vector<std::string>(parts.begin(), parts.end() - 1), parts.size() - 1);
                const bool belongs = tf.segment == modJoined ||
                    (tf.segment.empty() && parts.size() == 2 &&
                     sys_.resolvedFiles.at(sys_.filePaths_[(size_t)mb->fileId]).parsed.stem == parts[0]);
                if (belongs)
                    return failWith("'" + parts.back() + "' 是函数，不能作值（调用请写 " + joinParts(parts, parts.size()) + "()）");
            }
            if (!stmtSegment.empty()) {
                // 目标模块即本段落或其后代段落（段内子模块）时免 import（与函数限定调用同口径）
                const std::vector<std::string> segParts = splitDotted(stmtSegment);
                bool ownChain = modParts.size() >= segParts.size();
                for (size_t i = 0; ownChain && i < segParts.size(); ++i) ownChain = modParts[i] == segParts[i];
                if (ownChain && sys_.named_.lookup(modParts) >= 0) return joinParts(modParts, modParts.size());
            }
            if (!stmtSegment.empty()) {  // 无绑定：段内子模块短路径免 import（与函数限定调用同口径）
                std::vector<std::string> asLocal = splitDotted(stmtSegment);
                asLocal.insert(asLocal.end(), modParts.begin(), modParts.end());
                if (sys_.named_.lookup(asLocal) >= 0) return joinParts(asLocal, asLocal.size());
                const std::string joined = joinParts(asLocal, asLocal.size());
                if (reexportedVarIdx.count(trueKey(joined, parts.back()))) return joined;
                return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量（先 import " + parts[0] + " 导入整个模块，或 import " + joinParts(parts, parts.size()) + " 导入该变量）");
            }
            return failWith("还没有导入 '" + parts[0] + "'，不能使用它的变量（先 import " + parts[0] + " 导入整个模块，或 import " + joinParts(parts, parts.size()) + " 导入该变量）");
        }

        const VarResolver::Face& VarResolver::ownFaceOf(const std::string& scope) {
                    const auto it = ownFaceCache.find(scope);
                    if (it != ownFaceCache.end()) return it->second;
                    Face face;
                    const auto oit = ownVarsByScope.find(scope);
                    if (oit != ownVarsByScope.end())
                        for (const auto& [nm, ref] : oit->second)
                            face.push_back(FaceEntry{nm, ref, -1, true});
                    return ownFaceCache.emplace(scope, std::move(face)).first->second;
        }

        void VarResolver::ownEntriesOf(const std::string& scope, Face& out) {
                    for (const FaceEntry& e : ownFaceOf(scope)) out.push_back(e);
        }

                // appendContrib 定义于 FaceFrame 之后：接受帧引用增量维护 seen
                // 面求值迭代化（显式栈）：与旧递归版 faceFull/faceFiltered 逐项等价——条目顺序
                // （Own→子段摊平→各 rec 贡献）、环命中污染传播、未污染结果才入缓存、建面期同源
                // 去重（appendContrib）。递归版深度即再导出链深，万级深度默认栈即溢出段错误。
                // contrib 并入帧 out：空 out 快路径整表并入（各 Face 内部已去重）；seen 失效时先从 out 重建
        void VarResolver::appendContrib(FaceFrame& fr, Face& contrib, const Location& recLoc) {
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

        VarResolver::Face VarResolver::evalFace(bool full, const std::string& scope, const std::string& member, bool& taintedOut) {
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

        VarResolver::Face VarResolver::faceFullCached(const std::string& scope, bool& tainted) {
                    return evalFace(true, scope, {}, tainted);
        }

        VarResolver::Face VarResolver::faceFiltered(const std::string& scope, const std::string& member, bool& tainted) {
                    return evalFace(false, scope, member, tainted);
        }

                // 面应用：相对名拆为 (dest 子路径, 叶名) 逐条插入，判定逻辑与旧展开逐项一致。
        void VarResolver::applyFace(const std::string& dest, const Face& face, const Location& applyVia) {
                    for (const FaceEntry& e : face) {
                        std::string ins = dest;
                        std::string leaf = e.rel;
                        const size_t dot = e.rel.rfind('.');
                        if (dot != std::string::npos) {
                            ins = dest + '.' + e.rel.substr(0, dot);
                            leaf = e.rel.substr(dot + 1);
                        }
                        const Location& via = e.own ? applyVia : faceLocs[(size_t)e.viaIdx];
                        const CellRef& ref = e.ref;
                        const std::string key = trueKey(ins, leaf);
                        const auto tit = trueCells.find(key);
                        if (tit != trueCells.end() && tit->second.exported) continue;  // 自有真全局优先
                        const auto bit = exportedBlockIdx.find(key);
                        if (bit != exportedBlockIdx.end()) {
                            if (ref.kind == VarBinding::BlockGlobal && ref.fileId == bit->second.first &&
                                ref.block == bit->second.second) continue;  // 同格已在面内（跨文件同段合并）
                            throw Error(via, "变量 '" + leaf + "' 在模块 '" + scopeDisplay(ins) +
                                                    "' 中有冲突的导出（再导出与本模块导出的块变量同名）");
                        }
                        const auto rit = reexportedVarIdx.find(key);
                        if (rit != reexportedVarIdx.end()) {
                            const CellRef& ex = rit->second.ref;
                            if (ex.kind == ref.kind && ex.fileId == ref.fileId && ex.block == ref.block &&
                                ex.cellName == ref.cellName) continue;  // 菱形同源只一份
                            throw Error(via, "变量 '" + leaf + "' 在模块 '" + scopeDisplay(ins) +
                                                    "' 中有冲突的再导出（此前在 " + describeLocation(faceLocs[(size_t)rit->second.locIdx]) + "）");
                        }
                        reexportedVarIdx.emplace(key, ExpVarInfo{ref, e.own ? internFaceLoc(applyVia) : e.viaIdx});
                    }
        }

        // ---- 依赖模块变量的函数禁单独 import（传递依赖沿已解析调用图）----

    }  // namespace variables
}  // namespace rp::modules
