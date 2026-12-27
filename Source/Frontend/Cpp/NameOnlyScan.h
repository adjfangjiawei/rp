#pragma once

// 未实现（GitHub #17 第 3 节第 6 项存档）：只问名扫描模式（对应 GCC mapper 的 NameOnly
// 与 Clang clang-scan-deps 的 directives-only 模式）。
//
// 拟职责（仅声明层）：给定一组模块名，只回答"名→声明文件"映射，不加载动作记录、
// 不求值绑定、不建模块图；实现上复用目录指纹映射与 Lexer 的 peekTopLevelRoots
// 流式声明探测。现 --scan 已独立输出完整依赖图（走全量加载求值），本模式供
// "先问名、后按需全量扫描"的两阶段客户端在未来接入真实代码生成时使用。
//
// 边界：只答模块名映射；成员查询（某模块是否有某变量/函数及其导出）属使用点求值，
// 在 #17 边界外，本文件不得提供成员级查询接口。
namespace rp::modules {

    struct NameOnlyScan {
        NameOnlyScan() = delete;  // 未实现：骨架阶段仅占位，勿实例化
    };

}  // namespace rp::modules
