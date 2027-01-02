#pragma once

// kinds 扫描管线卫星类（自 Emitter 拆出）：扫描与盖章、签名构建、兼容轮、捕获集与
// promote/InfoKeyOf 等纯扫描逻辑；签名与类型见 CodegenTypes.h，状态经 Emitter& 访问。
// 入口只有 kindsScanAndStamp（computeKinds 调用），其余对管线外不可见。
#include <map>
#include <set>
#include <string>

#include "CodegenTypes.h"

namespace rp::cli {
    namespace detail {

        class Emitter;
        class ScanState;

        struct KindsScanEmitter {
            explicit KindsScanEmitter(Emitter& em) : em_(em) {}

            void kindsScanAndStamp(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn);
            void kindsStampCells(ScanState& st, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn);
            std::set<std::string> kindsCollectWrittenSlots();
            void kindsBuildSignatures(std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn, const std::set<std::string>& writtenSlotKeys);
            void kindsCompatRounds();
            void kindsCaptureSets();
            void kindsScanRunAll(ScanState& st);
            CellInfo kindsAdjustInfo(ScanState& st, const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot);
            bool kindsIsParamSlotKey(const std::string& key);
            std::string kindsInfoKeyOf(bool isCell, const std::string& key);
            CellInfo promote(const Acc& a);

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
