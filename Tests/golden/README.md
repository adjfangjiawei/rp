# 封板金标准 IR（golden）

本目录存放**已封板例子**的源码与期望 IR，供 GitHub Actions 校验：
编译生成的 IR 只要与金标准不一致，CI 即失败。目的：发射形状（前端代码生成形态）
的任何漂移必须被显式审视，而不是被无声改动。

## literal_prints

- `literal_prints/lit.rp`：六条编译期已知打印的最小例子（输出 22B）。
- `literal_prints/lit.golden.ll`：金标准 IR。其形态即封板基准：
  已知文本编译期合并为单个池常量（`private unnamed_addr constant`，入 `.rodata`）；
  可执行入口模块的顶层初始化直接内联进 `@main`（无独立 `rpInit`、无
  `@llvm.global_ctors`）；未被引用的运行时声明面（外部 `declare`、`%rp.Str`/
  `%rp.Bytes` 类型、`.rp.s.*` 内置常量）经按需收集裁剪后不进 IR——本例裁剪后
  全模块仅剩池常量与 `@main` 函数体，输出为一条内联 syscall
  （`={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}`）后 `ret i32 0`。
- `literal_prints/check.sh`：校验脚本（CI 的 `test` workflow 在构建后调用）。
  以**可执行模式** `-O0` 编译并 `--emit-ir`，归一化后逐行 diff。
  （`.o`/`.so` 模式 `forExecutable=false`：顶层初始化走 `rpInit`+`global_ctors`、
  已知打印走旧缓冲路径，非封板形态，故必须可执行模式。）

## 归一化口径（仅一处，防御性保留）

`@rpInit$lit$h<hex>` 的 `$h<hex>` 是源码路径哈希，checkout 路径不同必然不同，
比对时统一替换为 `$h<PATHHASH>`。本例改为 main 内联后已无路径哈希符号，
归一化实际为恒等，但保留以防将来形态回引。其余符号（含池串内容哈希）
不归一化——文本或形态变动应触发漂移告警。

## 更新金标准（故意变更时）

1. 先人工审阅 check.sh 输出的 diff，确认新形态为期望行为；
2. 重生成：`sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > lit.golden.ll`；
3. 在提交说明中注明金标准更新及原因，与代码变更同提交。
