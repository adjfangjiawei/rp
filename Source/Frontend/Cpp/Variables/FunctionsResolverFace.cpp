#include "FunctionsResolver.h"

#include "System.h"

#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

// FuncResolver 方法定义：面（Face）求值与应用（类声明在 FunctionsResolver.h；自 FunctionsResolver.cpp 拆出）。

namespace rp::modules {
    namespace functions {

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
