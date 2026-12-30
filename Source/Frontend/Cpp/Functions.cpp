// 无参函数跨文件面（#18）：函数导入增量索引（indexNewFuncFiles，供 processImportStep
// 的函数导入回退查询）、resolve 末尾统一校验（resolveFunctions：同作用域重复定义、
// 调用目标解析、限定路径导出链、省括号已定义前提，结果写回 CallSite.targetFile/targetFunc；
// 其开头的 priority 跨文件一致性校验随本函数同行，resolve 无条件调用故不受无函数短路影响）、
// 以及内容哈希的函数/调用记录混合（hashFunctionRecords，供 CacheKey.cpp 调用）。
#include "ModuleInternal.h"
#include "FunctionsResolver.h"

#include <set>
#include <unordered_set>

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
            for (size_t pi = 0; pi < call.parts.size(); ++pi) {  // 逐段混合与 joinParts 整串混合字节流逐字一致，免每调用拼串分配
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, call.parts[pi]);
            }
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)call.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)call.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }

    // 导出成员索引懒建（见 System.h）：首命中优先，与旧线性扫描逐项一致。
    void System::ensureMemberIndexes(int fid) {
        if (fid < 0) return;
        if ((int)memberIndexBuilt_.size() <= fid) {
            memberIndexBuilt_.resize((size_t)fid + 1, 0);
            varMemberIndex_.resize((size_t)fid + 1);
            funcMemberIndexAny_.resize((size_t)fid + 1);
            funcMemberIndexExported_.resize((size_t)fid + 1);
        }
        if (memberIndexBuilt_[(size_t)fid]) return;
        memberIndexBuilt_[(size_t)fid] = 1;
        const ParsedFile& pf = resolvedFiles.at(filePaths_[(size_t)fid]).parsed;
        auto& varIdx = varMemberIndex_[(size_t)fid];
        varIdx.reserve(pf.variables.size() * 2 + 1);
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const VarStmt& stmt = pf.variables[(size_t)vi];
            if (stmt.enclosingFunc >= 0 || !stmt.exported || stmt.lhsParts.size() != 1) continue;
            varIdx.emplace(stmt.segment + '\x1f' + stmt.name, vi);
        }
        auto& funcAny = funcMemberIndexAny_[(size_t)fid];
        auto& funcExp = funcMemberIndexExported_[(size_t)fid];
        funcAny.reserve(pf.functions.size() * 2 + 1);
        funcExp.reserve(pf.functions.size() + 1);
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
            const FunctionDecl& fn = pf.functions[(size_t)fi];
            if (fn.parentFunc >= 0) continue;
            const std::string key = fn.segment + '\x1f' + fn.name;
            funcAny.emplace(key, fi);
            if (fn.exported) funcExp.emplace(key, fi);
        }
    }

    bool System::varMemberExists(int fid, const std::string& scopeKey, const std::string& name) {
        ensureMemberIndexes(fid);
        static const std::string kEmpty;
        const std::string key = (scopeKey.rfind("@f", 0) == 0 ? kEmpty : scopeKey) + '\x1f' + name;
        const auto& idx = varMemberIndex_[(size_t)fid];
        return idx.find(key) != idx.end();
    }

    int System::funcMemberFind(int fid, const std::string& scopeKey, const std::string& name, bool exportedOnly) {
        ensureMemberIndexes(fid);
        static const std::string kEmpty;
        const std::string key = (scopeKey.rfind("@f", 0) == 0 ? kEmpty : scopeKey) + '\x1f' + name;
        const auto& idx = exportedOnly ? funcMemberIndexExported_[(size_t)fid] : funcMemberIndexAny_[(size_t)fid];
        const auto it = idx.find(key);
        return it == idx.end() ? -1 : it->second;
    }

    void System::ensureScopeMemberIndex(const std::string& scopeKey) {
        ScopeMemberIndex& entry = scopeMemberIndex_[scopeKey];
        const bool isFileScope = scopeKey.rfind("@f", 0) == 0;
        int nodeIdx = -1;
        int tfid = -1;
        size_t totalFiles = 0;
        if (isFileScope) {
            tfid = std::stoi(scopeKey.substr(2));
            if (tfid >= 0 && tfid < (int)filePaths_.size() && resolvedFiles.count(filePaths_[(size_t)tfid]))
                totalFiles = 1;
        } else {
            nodeIdx = named_.lookup(splitDotted(scopeKey));
            if (nodeIdx < 0) return;
            totalFiles = named_[(size_t)nodeIdx].files.size();
        }
        if (entry.nodeIdx == nodeIdx && entry.filesCovered == totalFiles) return;
        size_t start = 0;
        if (entry.nodeIdx == nodeIdx && entry.filesCovered < totalFiles) {
            start = entry.filesCovered;  // 文件表只增：只并入新增尾部，先写入者仍首命中
        } else {
            entry.vars.clear();
            entry.funcsAny.clear();
            entry.funcsExported.clear();
        }
        const std::string prefix = (isFileScope ? std::string() : scopeKey) + '\x1f';
        bool skipped = false;
        const auto addFile = [&](int fid) {
            ensureMemberIndexes(fid);
            for (const auto& [k, vi] : varMemberIndex_[(size_t)fid]) {
                (void)vi;
                if (k.rfind(prefix, 0) == 0) entry.vars.emplace(k.substr(prefix.size()), fid);
            }
            for (const auto& [k, fi] : funcMemberIndexAny_[(size_t)fid])
                if (k.rfind(prefix, 0) == 0) entry.funcsAny.emplace(k.substr(prefix.size()), std::make_pair(fid, fi));
            for (const auto& [k, fi] : funcMemberIndexExported_[(size_t)fid])
                if (k.rfind(prefix, 0) == 0) entry.funcsExported.emplace(k.substr(prefix.size()), std::make_pair(fid, fi));
        };
        if (isFileScope) {
            if (totalFiles == 1 && start == 0) addFile(tfid);
        } else {
            const auto& files = named_[(size_t)nodeIdx].files;
            for (size_t i = start; i < files.size(); ++i) {
                const auto it = resolvedFiles.find(files[i]);
                if (it == resolvedFiles.end()) { skipped = true; continue; }
                addFile(it->second.parsed.fileId);
            }
        }
        entry.nodeIdx = nodeIdx;
        entry.filesCovered = skipped ? start : totalFiles;
    }

    bool System::scopeVarMemberExists(const std::string& scopeKey, const std::string& name) {
        ensureScopeMemberIndex(scopeKey);
        const auto& vars = scopeMemberIndex_.at(scopeKey).vars;
        return vars.find(name) != vars.end();
    }

    std::pair<int, int> System::scopeFuncMember(const std::string& scopeKey, const std::string& name, bool exportedOnly) {
        ensureScopeMemberIndex(scopeKey);
        const auto& idx = scopeMemberIndex_.at(scopeKey);
        const auto& m = exportedOnly ? idx.funcsExported : idx.funcsAny;
        const auto it = m.find(name);
        return it == m.end() ? std::make_pair(-1, -1) : it->second;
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
        functions::FuncResolver resolver(*this);
        resolver.run();
    }

}  // namespace rp::modules
