# C++ 编译版前端重构骨架

本目录是重构分支（`refactor/cpp-frontend-skeleton`）中新 C++ 编译版前端的起点。
现在特性越来越多，因此不在旧的单体前端上继续堆功能，而是从这个架子起，一点一点按明确顺序实现；每完成一项，都在重构 issue 中记录。

## 当前状态（骨架阶段）

- 只有 `Main.cpp` 一个桩：能构建出 `rp-refactor` 可执行文件，支持 `--help` / `--version`；任何编译请求都明确报“尚未实现”。
- 旧后端未改：`Source/Backend`（LLVM 后端、`rpbackend` 目标）保持原样，本分支不碰。
- 本分支已清空：
  - `Library/` 下的 `.rp` 标准库文件已删，只留 `.gitkeep` 占位；
  - `Source/Frontend/Rp/` 下的 rp 写前端 `.rp` 已删，只留 `.gitkeep` 占位。
- 构建：CMake 选项 `RP_REFACTOR_SKELETON`（本分支默认 `ON`）开启时，跳过依赖 Rp 前端与 Library 的目标（`rpc-rp0` / `rpc-rp` / `RpCompare`）与对应测试；旧 C++ 目标（`rp`、`rpbackend`、`rpc`、`rprun`、`RpTests`）仍可构建，证明后端链路未受删空影响。

## 实现方式

- 顺序不预先定死，由逐项指示决定；每次只做一项，完成后在重构 issue 里记录：做了什么、对应提交、如何验证。
- 重点先做 C++ 编译版（编译路径），不带入旧 Rp 前端的自举链。
- 旧后端（`Source/Backend`）在整个重构中保持不改；需要与后端对接的新接口放在前端一侧适配。
