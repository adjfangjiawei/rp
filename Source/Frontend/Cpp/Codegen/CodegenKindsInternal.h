#pragma once
// CodegenKinds 三拆（Type/KnownContent 主文件/Scan）共享的 detail 助手声明（定义在 CodegenKindsType.cpp）。
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        void addTypes(Emitter::Acc& a, const std::vector<std::string>& ts);
        void addShapeFrom(Emitter::Acc& a, const ParsedFile& pf2, int exprIdx);
        std::pair<bool, std::string> resolveName(const Expr& e, int fid);
        Emitter::Acc* accFor(std::map<std::string, Emitter::Acc>& cells, std::map<std::string, Emitter::Acc>& slots,
                             bool isCell, const std::string& key);
        std::pair<bool, std::string> dstOfVar(const VarStmt& vs, int fid);
        std::string basicTypeOfVar(const VarStmt& vs);
        std::string slotKeyOf(int fid, int enc, int slot);

    }  // namespace detail
}  // namespace rp::cli
