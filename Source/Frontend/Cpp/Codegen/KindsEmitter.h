#pragma once

// 静态种类计算卫星类（自 Emitter 拆出）：computeKinds 编排、常量格表与三阶段准入、
// 已知内容扫描（kindsKnown*）、格长事实登记（setCellLen/setCellStrLen）与格类型名（tyForInfo）。
// 状态经 Emitter& 访问；外部调用点以 KindsEmitter(*this).method(...) 临时对象形式调用。
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;
        class KnownState;

        struct KindsEmitter {
            explicit KindsEmitter(Emitter& em) : em_(em) {}

            void computeKinds();
            void kindsConstTable();
            void kindsConstCells();
            void kindsConstAdmitRepeat(const ConstCellScan& st);  // 重复打印常量字符串准入（P11）
            void kindsKnownContent(std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots, std::map<std::string, Acc>& paramIn,
                                     std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys, std::set<std::pair<bool, std::string>>& indexBases,
                                     std::vector<Edge>& edges);
            void kindsKnownContentFile(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, int fid);
            void kindsKnownVars(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownExprs(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownStmts(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void kindsKnownDefaults(KnownState& ks, std::map<std::string, Acc>& cells, std::map<std::string, Acc>& slots,
                                       std::map<std::string, Acc>& paramIn,
                                       std::map<std::string, std::vector<std::pair<bool, std::string>>>& nameKeys,
                                       std::set<std::pair<bool, std::string>>& indexBases,
                                       std::vector<Edge>& edges, const ParsedFile& pf2, int fid);
            void setCellLen(const std::string& ptr, const std::string& lenText, int valExpr);
            void setCellStrLen(const std::string& ptr, const std::string& lenText, int valExpr);
            std::string tyForInfo(const CellInfo& info);
            void kindsConstAdmitFinal(const ConstCellScan& st);  // 终值准入：顺序终值入常量格
            void kindsConstAdmitForward(const ConstCellScan& st);  // SSA 直传准入
            void kindsConstBadScan(ConstCellScan& st);  // 阶段一：全局键收集与 bad 污染标记
            void kindsConstRegTag();  // 寄存器 tag 变量准入

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
