// 变量声明跨文件面（#20）：按执行处理序（文件 linkOrder、文件内段落 priority 稳定序）
// 逐块绑定每条声明/赋值（块变量/真全局/局部/专有，见第 17 篇），回填 VarStmt 的
// binding 组字段供 Codegen 生成 IR；并做三查：真全局同段重复、导出同名唯一、
// 依赖模块变量的函数禁单独 import。内容哈希混合（hashVariableRecords）供 CacheKey.cpp。
#include "ModuleInternal.h"
#include "VariablesInternal.h"
#include "VariablesResolver.h"

#include <bit>
#include <climits>
#include <queue>
#include <set>
#include <unordered_set>

namespace rp::modules {

    using namespace variables;


    uint64_t hashVariableRecords(uint64_t hash, const ParsedFile& parsed) {
        // 只混源形态字段（解析产物），不混绑定回填组（接口命中恢复后绑定重算，键须与解析路径一致）。
        std::string number;
        for (const VarStmt& stmt : parsed.variables) {
            hash = fnvMix(hash, "variable ");
            hash = fnvMix(hash, stmt.segment);
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)(stmt.enclosingFunc + 1)); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.blockId); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.form); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.valueKind); hash = fnvMix(hash, number);
            hash = fnvMix(hash, stmt.exported ? ":1:" : ":0:");
            number.clear(); appendUint(number, (uint64_t)((stmt.colonEq ? 1u : 0u) | (stmt.shared ? 2u : 0u) | (stmt.importGlobal ? 4u : 0u) | (stmt.nameImplicit ? 8u : 0u) |
             (stmt.unsafe ? 16u : 0u) | (stmt.unique ? 32u : 0u) | (stmt.heap ? 64u : 0u) | (stmt.weak ? 128u : 0u))); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.lhsParts.size(); ++pi) {  // 逐段混合与 joinParts 整串混合字节流逐字一致，免每语句两次拼串分配
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.lhsParts[pi]);
            }
            hash = fnvMix(hash, ":");
            for (size_t pi = 0; pi < stmt.valueParts.size(); ++pi) {
                if (pi) hash = fnvMix(hash, ".");
                hash = fnvMix(hash, stmt.valueParts[pi]);
            }
            number.clear(); appendUint(number, (uint64_t)(uint8_t)stmt.basicKind); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.basicType); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.intText); hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, std::bit_cast<unsigned long long>(stmt.floatValue)); hash = fnvMix(hash, number); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.boolValue ? "1" : "0"); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, stmt.textValue); hash = fnvMix(hash, ":");
            hash = fnvMix(hash, " ");
            number.clear(); appendUint(number, (uint64_t)stmt.location.line); hash = fnvMix(hash, number);
            hash = fnvMix(hash, ":");
            number.clear(); appendUint(number, (uint64_t)stmt.location.col); hash = fnvMix(hash, number);
            hash = fnvMix(hash, "\n");
        }
        return hash;
    }

    void System::resolveVariables() {
        VarResolver resolver(*this);
        resolver.run();
    }

}  // namespace rp::modules
