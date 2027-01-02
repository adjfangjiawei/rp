#pragma once

// Codegen.cpp 模块装配层自由函数声明：实现分置 CodegenModuleFuncs.cpp（帧搭建/覆盖记账/
// 函数发射/顶层初始化）与 CodegenPrune.cpp（符号裁剪/裸入口转换/rng 准入扫描）。
// Codegen.cpp 只剩 moduleIr 主装配。

#include <string>
#include <unordered_set>
#include <vector>

#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        struct Emitter;

        void beginFunc(Emitter& em, int encFunc, const FunctionDecl* fn);
        void collectCovered(const rp::modules::ParsedFile& pf, std::vector<char>& coveredStmt,
                            std::unordered_set<int>& coveredVars, std::unordered_set<int>& coveredCalls);
        void moduleTopFlags(const rp::modules::ParsedFile& pf, const std::vector<char>& coveredStmt,
                            bool& hasTopCall, bool& hasTopVar, bool& hasTopStmt);
        void moduleNoteSlots(Emitter& em, const rp::modules::ParsedFile& pf);
        void emitLegacyCall(Emitter& em, const rp::modules::System& system, const CallSite& call);
        void emitLegacyBody(Emitter& em, const rp::modules::System& system, const rp::modules::ParsedFile& pf, int fi,
                            const std::vector<std::vector<int>>& callsByFunc, const std::vector<std::vector<int>>& varsByFunc,
                            const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls);
        void emitModuleFunctions(Emitter& em, const rp::modules::System& system, const rp::modules::ParsedFile& pf,
                                 const std::vector<std::vector<int>>& callsByFunc, const std::vector<std::vector<int>>& varsByFunc,
                                 const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls);
        void emitModuleTopInit(Emitter& em, const rp::modules::System& system, const rp::modules::ParsedFile& pf,
                               const std::vector<char>& coveredStmt,
                               const std::unordered_set<int>& coveredVars, const std::unordered_set<int>& coveredCalls,
                               bool intoMain);
        std::string pruneUnreferencedRtSyms(const std::string& text);
        void tryNakedStart(std::string& ir);
        bool scanRngOnce(const rp::modules::ParsedFile& pf);
        bool scanRngThread(const rp::modules::ParsedFile& pf, int& siteCount);

    }  // namespace detail
}  // namespace rp::cli
