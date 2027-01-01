#pragma once
// 函数值槽位分析器（专用文件）：唯一职责是决定每个函数值槽位（函数参数 / 变量格）
// 是否把函数的跳转地址真实存储到格内。
//
// 事实模型：槽位在全部存活实例化点的可能目标集（模板口径，只收存活调用点/赋值）：
//   目标集恰一个确定函数 → 常量化（Constantized）：不存储跳转地址，经该槽位的调用在
//     编译期改写为对目标函数的直达调用，槽位不落格（传入的函数只是糖）；
//   目标集多个函数       → 存储（Stored）：调用点把跳转地址真实写入槽位格，体内经格内地址间接调用
//     （各目标函数的参数形态须一致，间接调用签名统一）；
//   无目标或混有非函数值 → 经该槽位的调用编译期报错（函数值不/不可确定）。
//
// 与字符串表示的 PerfEvaluator（借格/tag/物化）分工独立：本分析器只决定函数跳转地址的
// 存与不存，不参与字符串形态计价。决策回填到 FuncParam / VarStmt / CallSite / Expr
// 的函数值字段，后端只执行。
#include "ExprCheckCtx.h"

namespace rp::modules::exprcheck {

    class FuncAddrAnalyzer {
    public:
        explicit FuncAddrAnalyzer(ExprCheckCtx& ctx) : ctx_(ctx) {}
        void analyze();

    private:
        struct SlotInfo {
            std::string key;
            bool isParam = false;
            int paramFile = -1, paramFunc = -1, paramIdx = -1;  // 参数槽位定位
            std::string name;                                   // 显示名（报错用）
            std::set<std::pair<int, int>> cands;                // 可能目标（文件号，函数下标）
            bool hasNonFunc = false;                            // 有非函数值写入（与函数值混杂）
        };
        struct HeadSlot {
            bool found = false;
            bool isParam = false;
            int paramFile = -1, paramFunc = -1, paramIdx = -1;
            int varIdx = -1;                                    // 变量槽位代表 VarStmt 下标（本文件）
            std::string name;
        };
        struct CollectOut {
            std::map<std::string, SlotInfo> slots;
            std::map<std::string, std::set<std::string>> edges;  // 转发边：目标槽 <- 来源槽
        };

        ExprCheckCtx& ctx_;

        static std::string paramKeyOf(int fid, int func, int pi) {
            return "L" + std::to_string(fid) + ":" + std::to_string(func) + ":" + std::to_string(pi);
        }
        // 精确解析调用头名字到槽位（参数链 > 同层局部/专有 > 全局），在绑定已回填后按记录扫描。
        HeadSlot resolveHead(int fid, const std::string& name, int encFunc, const std::string& seg, int blockId);
        // 经槽位调用的头解析（Expr 形态）：返回槽位键并记录定位；解析不到返回空键。
        std::string slotKeyOfHead(HeadSlot& hs, int fid, const Expr& e);
        // 单个名字表达式的函数值来源分类：直指函数记候选；绑定的槽位记转发边；其余记非函数。
        void classifyNameSource(ParsedFile& pf, int fid, const Expr& e, SlotInfo& dst, CollectOut& out);
        void collect(bool filterLive, CollectOut& out);
        void propagate(CollectOut& out);
        void analyzePreCollect();
        bool tryMarkFuncValue(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf, ParsedFile& pf, int fid, Expr& ae);
        void analyzeMarkFuncValues(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf);
        void analyzeSlotCalls(const CollectOut& out, const std::map<std::string, std::pair<int, int>>& constOf, std::map<std::string, std::vector<std::pair<int, int>>>& storedOf);
        bool viaContributions(CollectOut& out, bool filterLive);  // 经槽位调用把实参计入候选参数；返回本轮集合是否有增长

        SlotInfo& ensureSlotAt(CollectOut& out, const std::string& key, bool isParam,
                               int paramFile, int paramFunc, int paramIdx, const std::string& name);
        bool isViaCallHead(const Expr& e);  // 单段裸名、非内建/转换、未被 refine 定为直达调用
        const SlotInfo* slotOf(const CollectOut& out, const std::string& key) const;
        static bool slotPure(const SlotInfo* s) { return s && !s->cands.empty() && !s->hasNonFunc; }
    };

}  // namespace rp::modules::exprcheck
