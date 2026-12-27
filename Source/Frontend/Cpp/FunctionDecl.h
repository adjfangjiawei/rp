#pragma once

#include <string>
#include <vector>

#include "Diag.h"

// 未实现（GitHub #18 存档）：全局函数声明记录的拟落点。
//
// 拟职责（仅声明层）：记录一次全局函数定义（空壳）的声明层事实——函数名、所在段落
// （模块节点下标）、参数列表（参数名 + 方向：↓ 输入 / ↑ 输出）、导出标志（函数名
// 左侧 ↑）、定义位置（行列）。登记表按模块节点建函数平表（名→本记录），设计照
// Registry.h 的子边平表式，字段细节以 #18 的 F1 阶段定案为准，本头只是落点占位。
//
// 边界（与 #18「工作边界」一致，勿在本头预留下列内容）：
// - 不存参数类型（规格无参数类型语法）、不存函数体（空壳定义之外一律拒绝）、
//   不存任何调用点信息（调用语义不在界内）；
// - 只登记"全局"位置的定义（文件顶层或模块段顶层）；函数体内嵌套定义、结构体方法
//   不在此登记（属边界外，连形态一律拒绝）；
// - 不生成 IR：Codegen 的 moduleIr 仍为空模块桩，直到真实代码生成另行立项。
// 现状：Parser 对函数形态一律拒绝（"文件里只能有 import、unimport 和 module 声明"），
// 本结构未被任何 TU 使用。
namespace rp::modules {

    struct GlobalFunctionParam {
        std::string name;
        bool output = false;  // false: ↓ 输入参数；true: ↑ 输出参数（方向箭头无可见性含义）
    };

    struct GlobalFunctionDecl {
        std::string name;                       // 函数名
        int segmentNode = -1;                   // 所在模块段的登记表节点下标（0=文件顶层段）
        std::vector<GlobalFunctionParam> params;  // 参数列表（按书写序）
        bool exported = false;                  // 函数名左侧 ↑（导出）与否；无 ↑ 私有
        Location location;                      // 定义位置（诊断用）
    };

}  // namespace rp::modules
