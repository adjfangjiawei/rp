#pragma once
// 函数解析器（原 System::resolveFunctions 正文）：跨文件函数校验与调用目标解析的宿主。
// 经 System 的 friend 访问其成员（sys_）；resolveFunctions 仅薄封装 run()。
#include "ModuleInternal.h"

#include <functional>
#include <memory>
#include <unordered_set>

namespace rp::modules {
    class System;

    namespace functions {

        class FuncResolver {
          public:
            explicit FuncResolver(System& sys) : sys_(sys) {}
            void run();

          private:
            System& sys_;

            struct FileFuncIndex {
                std::unordered_map<std::string, int> topByName;
                std::unordered_map<std::string, int> nestedByParentName;
            };
            std::vector<std::unique_ptr<FileFuncIndex>> fileIndexes;
            std::unordered_map<std::string, std::pair<int, int>> segmentScope;
            struct ExpFuncInfo { std::pair<int, int> origin; int locIdx = -1; };
            std::vector<Location> faceLocs;
            std::unordered_map<std::string, int> faceLocIdx;
            std::unordered_map<std::string, ExpFuncInfo> reexportedFuncs;  // dest\x1fname -> 源函数
            std::unordered_map<int, std::unordered_map<std::string, ExpFuncInfo>> reexportedTopFuncs;  // dest 文件 -> 名 -> 源
            std::unordered_map<std::string, std::vector<std::pair<std::string, std::pair<int, int>>>> ownFuncsByScope;
            std::unordered_map<std::string, std::vector<const ReexportRec*>> recsByDest;
            std::vector<const ReexportRec*> allRecs;
            std::unordered_map<const ReexportRec*, std::string> recTargetScopeOf;
            std::unordered_map<const ReexportRec*, std::string> recDestScopeOf;
            std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> childrenOf;
            std::unordered_map<std::string, int> srcNodeCache;
            struct FaceEntry {
                std::string rel;              // 相对源作用域的点分名（子段摊平带子段名前缀）
                std::pair<int, int> origin;   // (fileId, funcIdx)
                int viaIdx = -1;        // Via 条目引入层 rec 位置下标（faceLocs；Own 条目不用）                 // Via 条目引入层 rec 位置（Own 条目不用）
                bool own = false;
            };
            using Face = std::vector<FaceEntry>;
            struct FaceKey {
                std::string rel;
                int fileId = 0, funcIdx = 0;
                bool operator==(const FaceKey& o) const {
                return fileId == o.fileId && funcIdx == o.funcIdx && rel == o.rel;
                }
            };
            struct FaceKeyHash {
                size_t operator()(const FaceKey& k) const {
                size_t h = std::hash<std::string>{}(k.rel);
                h ^= (size_t)(unsigned)(k.fileId * 2654435761u) + (size_t)(unsigned)(k.funcIdx * 40503u) + (h << 6) + (h >> 2);
                return h;
                }
            };
            struct FaceFrame {
                std::string scope;
                std::string member;   // 全面时为空
                bool full = false;
                Face out;
                bool tainted = false;
                std::vector<std::pair<std::string, std::string>> kids;  // 已导出直接子段（子名,子全名），仅全面构建
                size_t kidIdx = 0;
                bool recsLoaded = false;
                const std::vector<const ReexportRec*>* recs = nullptr;
                size_t recIdx = 0;
                int pendKind = 0;     // 待并入子结果的类别：0 无 1 子段摊平 2 rec 贡献
                std::string pendChild;
                Location pendLoc;
                std::unordered_set<FaceKey, FaceKeyHash> seen;  // 已并入 out 的条目键（增量维护）
                bool seenReady = true;   // seen 是否与 out 同步（空表快路径并入后失效）
                bool isRoot = false;     // evalFace 根帧：仅根帧结果入缓存
            };
            std::unordered_map<std::string, Face> faceCache;
            std::unordered_map<std::string, Face> faceFilteredCache;  // 键=作用域\x1f成员名
            std::unordered_set<std::string> faceInProgress;
            long long faceCacheTotal = 0;  // 两备忘表条目总量（超限整表淘汰，纯备忘语义不变）
            std::unordered_map<std::string, Face> ownFaceCache;
            std::unordered_map<std::string, FaceEntry> ownEntryIndex;
            void checkDuplicateDefs();
            void buildSegmentScope();
            void expandReexports();
            void resolveAllCalls();
            void resolveQualifiedCall(int fid, ResolvedFile& file, const ParsedFile& callerParsed,
                                      CallSite& call, int& outFile, int& outFunc);
            bool resolveBareCall(int fid, ResolvedFile& file, const ParsedFile& callerParsed,
                                 CallSite& call, int& outFile, int& outFunc, bool& viaLocal);
            void finishCallResolution(CallSite& call, int outFile, int outFunc);
            const FileFuncIndex& fileIndex(int fid);
            int internFaceLoc(const Location& loc);
            std::string destDisplay(const std::string& dest);
            int srcNodeOf(const std::string& scope);
            const Face& ownFaceOf(const std::string& scope);
            void ownEntriesOf(const std::string& scope, Face& out);
            FaceKey faceKeyOf(const FaceEntry& e);
            void appendContrib(FaceFrame& fr, Face& contrib, const Location& recLoc);
            Face evalFace(bool full, const std::string& scope, const std::string& member, bool& taintedOut);
            Face faceFullCached(const std::string& scope, bool& tainted);
            Face faceFiltered(const std::string& scope, const std::string& member, bool& tainted);
            void applyFace(const std::string& dest, const Face& face, const Location& applyVia);
            bool findInModule(const std::string& segmentKey, bool fileModule, int fileId, const std::string& name, int& outFile, int& outFunc);
        };

    }  // namespace functions
}  // namespace rp::modules
