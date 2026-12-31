#pragma once

#include <string>
#include <vector>

#include "Diag.h"
#include "ExprModel.h"

// 无参函数声明层记录（#18）：定义与调用的解析产物，按文件存于 ParsedFile。
// 跨文件校验在 Functions.cpp，IR 生成在 Codegen.cpp，接口记录在 Interface.cpp。
namespace rp::modules {

    // 一条无参函数定义记录（#18）：只存声明层事实与扫描位置。segment 为定义所在模块段落
    // 全名（空 = 文件顶层段）；parentFunc 为直接外层函数在本文件 functions 中的下标
    // （-1 = 段落顶层/文件顶层）。带参形态不登记（未定义行为，见 #18 工作边界第 2 条）。
    struct FunctionDecl {
        std::string name;
        std::string segment;
        int parentFunc = -1;
        bool exported = false;
        Location location;
        int blockId = 0;  // 定义所在模块代码块实例号（本文件内，变量可见性快照用，#20）
        std::vector<FuncParam> params;  // 第 4 篇带参形态（无参为旧扫描形态、空）
        int bodyBegin = -1, bodyEnd = -1;  // 语句池中函数体语句区间（-1 = 旧扫描形态）
        bool funcAddrStoredTarget = false;  // FuncAddrAnalyzer 回填：本函数是某存储形态槽位的可能目标，签名走统一 %rp.Value 形态供间接调用
        std::string dirKey() const {  // 方向序列键：↓='i'、↑='o'（重载区分用）
            std::string k;
            k.reserve(params.size());
            for (const FuncParam& pm : params) k.push_back(pm.output ? 'o' : 'i');
            return k;
        }
    };

    // 一条无参调用记录（#18）：parser 在顶层/段落顶层与函数体内扫描到的成句形态。
    // parts 为点分名字（单段为裸名，多段为限定路径，末段为函数名）；paren 为带括号形态
    // （省括号的已定义前提只对 bare 形态生效）。targetFile/targetFunc 由 System 解析
    // （文件号 + 该文件 functions 下标，-1 为未解析到登记函数：函数体内不判定）。
    struct CallSite {
        int enclosingFunc = -1;   // 直接所在函数下标（-1 = 顶层/段落顶层）
        int blockId = 0;          // 调用所在模块代码块实例号（本文件内，块 priority 排序用）
        std::string segment;      // 调用所在模块段落全名（空 = 文件顶层段）
        std::vector<std::string> parts;
        bool paren = false;
        Location location;
        int targetFile = -1;
        int targetFunc = -1;
        // 经函数值槽位调用（FuncAddrAnalyzer 回填）：常量化形态直接改写 targetFile/targetFunc；
        // 存储形态置 viaFuncStored 并记候选集与槽位定位（参数：viaFuncParam*；变量：viaFuncVarIdx 指向其文件 variables 记录）。
        bool viaFuncStored = false;
        std::vector<std::pair<int, int>> viaFuncCands;
        int viaFuncParamFile = -1;
        int viaFuncParamFunc = -1;
        int viaFuncParamIdx = -1;
        int viaFuncVarFile = -1;
        int viaFuncVarIdx = -1;
        // 带参调用补充（第 4 篇）：argCount=-1 为旧扫描的无参形态；exprIndex 指向实参表达式节点。
        int argCount = -1;
        int exprIndex = -1;
    };

}  // namespace rp::modules
