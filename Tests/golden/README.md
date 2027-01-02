# 封板金标准 IR（golden）

本目录存放**已封板例子**的源码与期望 IR，供本地校验脚本把关（GitHub Actions 远端构建已关停，见 `.github/workflows/test.yml` 头注释）：
编译生成的 IR 只要与金标准不一致，`Tests/local_check.sh` 即失败，并由 `.githooks/pre-push` 在推送时拦下（故意变更并更新金标准后放行）。目的：发射形状（前端代码生成形态）
的任何漂移必须被显式审视，而不是被无声改动。每份封板例子还须完整链接运行并核对预期输出。

## literal_prints

- `literal_prints/lit.rp`：六条编译期已知打印的最小例子（输出 22B）。
- `literal_prints/lit.expected`：运行测试的逐字节预期输出（22B）。
- `literal_prints/lit.golden.ll`：金标准 IR。其形态即封板基准（全文仅 10 行）：
  已知文本编译期合并为单个池常量（`private unnamed_addr constant`，入 `.rodata`）；
  单模块程序零外部引用时，入口直接以裸函数 `define void @_start() naked` 出现
  （无 `@main`、无 `rpInit`、无 `@llvm.global_ctors`）：体内先内联
  `syscall` 写出 22 字节（`rax=1`，约束
  `={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}`），随即内联
  `sys_exit(60, 0)` 退出。未被引用的运行时声明面（外部 `declare`、`%rp.Str`/
  `%rp.Bytes` 类型、`.rp.s.*` 内置常量）经按需收集裁剪后不进 IR。
  链接层对零未定义符号且无构造器表的 x86_64-linux 程序直连 `-nostdlib`
  静态可执行（无 INTERP、跳过 ld.so 与 libc 初始化）。
- `literal_prints/check.sh`：校验脚本（由 `Tests/local_check.sh` 调用，推送前自动执行）。
  先以**可执行模式** `-O0` 编译并 `--emit-ir`，归一化后逐行 diff；IR 比对时
  使用 `--no-link-stdlib` 并容忍链接失败，只要 IR 已产出。随后完整链接运行，
  并与 `lit.expected` 逐字节比对。
  （`.o`/`.so` 模式 `forExecutable=false`：顶层初始化走 `rpInit`+`global_ctors`、
  已知打印走旧缓冲路径、且无裸入口形态，非封板形态，故必须可执行模式。）

## random_prints

- `random_prints/rnd.rp`：`a=100; a=random(100); print a; a="hello"; print a; print "hello"`
  ——优化定版例子：同名变量先后持有随机整数与字符串字面量，窄门 SSA 直传后
  全程零格零栈。
- `random_prints/rnd.expected`：运行测试的预期输出形态（首行 `0..99`，后两行逐字 `hello`）。
- `random_prints/rnd.golden.ll`：金标准 IR（45 行）。其形态即封板基准：
  `define void @_start() naked` 入口；32B 栈缓冲 alloca；种子
  `@llvm.readcyclecounter()` 经两步加常数合并（无状态化准入：全文件唯一
  random 调用点恰执行一次）与 wyhash 雪崩后以 Lemire 高位映射
  （128 位乘法取高半部分，无 `urem`）归约到界；两位数打包定宽存储；
  两遍 `"hello\\n"` 合并为一条 `store i128` 立即数直写；整段一次内联
  syscall 写出并 `sys_exit(60)`；无全局缓冲/游标、无 `@.rp.rng`、无池常量。
- `random_prints/check.sh`：校验脚本（口径同 literal_prints；运行测试只核对上行预期形态，
  不把随机首行当作固定字节比对）。

## ex2_prints

- `ex2_prints/ex2.rp`：双随机数、分段文本与字符串变量打印的融合例子
  （`a=random(50000)`、`b=random(500)`，随后打印 `a=`、`a`、`, b=`、`b`、空行后的
  `res=` 与字符串变量 `ok`）——覆盖数字包与后随文本的换行融合、纯 i64 双路移位
  拼后缀、以及小栈缓冲整段直写。
- `ex2_prints/ex2.golden.ll`：金标准 IR（134 行）。其形态即封板基准：裸 `_start`
  入口、32B 栈缓冲、两次 `readcyclecounter`、无 `udiv/urem` 与无单独换行存储，
  文本与数字按融合段以宽存储一次落盘，整段一次内联 syscall 写出并 `sys_exit(60)`。
- `ex2_prints/ex2.expected`：运行测试的预期输出形态（a 为 `0..49999`、b 为
  `0..499`，其余行逐字一致）。
- `ex2_prints/check.sh`：校验脚本（口径同 random_prints；运行测试按上行预期形态
  校验两行随机数，不把随机值当作固定字节比对）。

## random_pair_prints

- `random_pair_prints/pair.rp`：`a=random(50000000)`、`b=random(123456)` 后相继打印
  `a`、单个空格与 `b`——覆盖大界八位数档的后缀融合与值域裁剪、较小界六位数档的
  尾换行前向融合、以及单空格文本项的相邻融合。
- `random_pair_prints/pair.golden.ll`：金标准 IR（187 行）。其形态即封板基准：裸
  `_start` 入口、32B 栈缓冲、两次 `readcyclecounter`，无单独的换行单字节存储；
  首段以纯 i64 双路拼后缀并在八位数边界以单 select 清零低路，末段数字与换行
  同字落盘，整段一次内联 syscall 写出并 `sys_exit(60)`。
- `random_pair_prints/pair.expected`：运行测试的预期输出形态（a 为 `0..49999999`、
  中间行单个空格、b 为 `0..123455`）。
- `random_pair_prints/check.sh`：校验脚本（口径同 ex2_prints；运行测试按上行预期
  形态校验两行随机数与空格行，不把随机值当作固定字节比对）。

## signed_head_prints

- `signed_head_prints/head.rp`：`a=random(200)-100` 后打印 `val=`、有符号窄界变量与 `end`
  ——覆盖文本+有符号项头部合并（文本常数、负号与数字包在寄存器内拼接，一次 i64 加一次
  i16 非重叠写入，替代三处重叠存储）。
- `signed_head_prints/head.golden.ll`：金标准 IR（80 行）。其形态即封板基准：裸 `_start`
  入口、32B 栈缓冲，头部为 `43980185974 | sign*49478023249920 | withNl<<((5+sign)*8)`
  的 `store i64` 加偏移 8 的 `store i16` 尾，无文本常数直存、无负号单字节存、无数字包
  直存，整段一次内联 syscall 写出并 `sys_exit(60)`。
- `signed_head_prints/head.expected`：运行测试的预期输出形态（首行 `val=`，第二行
  `-100..99`，第三行 `end`）。
- `signed_head_prints/check.sh`：校验脚本（口径同 random_prints；运行测试按预期形态校验
  有符号行，不把随机值当作固定字节比对）。

## dual_prints

- `dual_prints/big.rp`：`x=random(50000)+100000000`、`y=x*3+7` 后打印 `big1=`、x、`, big2=`、y
  ——覆盖精确区间事实（x、y 恒正恒 9 位）驱动的 9~16 位双寄存器档、前端魔数乘法拆 `10^8`、融合跨界后缀精确宽度尾字。
- `dual_prints/big.golden.ll`：金标准 IR（161 行）。其形态即封板基准：裸 `_start`
  入口、`[48 x i8]` 栈缓冲（逻辑长 34B，round16 余量 14B 大于双寄存器过冲上限 6B 故不补档），无全局缓冲/游标、无
  查表、无单独换行/符号字节存储；`10^8` 拆分走 `mul i128` ×12379400392853802749、`lshr 90` 取商再乘减得余数
  （无 `udiv/urem 100000000`）；x 后缀 `"\n, big2=\n"` 前 7 字节拼入第二字、余 2 字节以 `store i16 2621`
  精确收尾（无 i64 整写重叠），y 尾换行常数并入第二字，全段六次宽存储一次内联 syscall 写出并 `sys_exit(60)`。
- `dual_prints/big.expected`：运行测试的预期输出形态（`big1=` 行、x 为 `100000000..100049999`、`, big2=` 行、
  y 为 `300000007..300149997` 且满足 `y=3x+7`）。
- `dual_prints/check.sh`：校验脚本（口径同 signed_head_prints；运行测试按预期形态校验两行随机数与恒等关系，
  不把随机值当作固定字节比对）。

## float_runtime_prints

- `float_runtime_prints/frt.rp`：`x=float-64(random(1000))*0.123`、`y=x/7.0` 后打印
  `f1=`、x、`, f2=`、y——×0.123 与 ÷7.0 均非 2 的幂，值无缩放整数事实，
  覆盖运行时 float-64 打印口径（32B 栈缓冲 `%.15g`→`strtod` 往返→不等改 `%.17g`→
  扫描查 `.eEin` 无命中补 `.0`→`emitOutBytes` 缓冲追加+换行），与缩放快路互为对照。
- `float_runtime_prints/frt.golden.ll`：金标准 IR（268 行）。其形态即封板基准：
  `@main` 入口（真实 libc 调用不入裸 `_start` 门）；种子经 Lemire 高位映射归约到界
  1000，`sitofp`+`fmul 0.123`、`fdiv 7.0`；文本行经全局 `@.rp.outbuf/@.rp.outcur`
  游标落位；两段运行时浮点块各自独立（%.15g 与 %.17g 两份格式常量
  `@.rp.s.fmt.g15/g17`，`fcmp oeq` 不等重写，逐字节扫描检测 `.eEin`，整数形补 `.0`，
  `memcpy` 追加或 `@__rt_write_slow` 慢路），收尾 `@rp.rt.outflush` 一次写出。
- `float_runtime_prints/frt.expected`：运行测试的预期输出形态（`f1=` 行、x 为
  `k*0.123`（k=0..999）的显示文本、`, f2=` 行、y 为 x/7 的显示文本）。
- `float_runtime_prints/check.sh`：校验脚本（口径同 random_prints；运行测试按预期形态
  校验两行浮点文本与 y*7≈x 恒等关系（容差覆盖显示往返），不把随机值当作固定字节比对）。

## 本地校验（推送门）

远端 CI 已关停（Actions 额度有限，push 不再触发任何 workflow），每次推送前必须自动校验：

- `Tests/local_check.sh`：直接用现成 rpc（`Build/bin/rpc`/`build/bin/rpc`，或 `RPC=` 指定）跑六份封板 `check.sh`：逐行比对生成 IR 与金标准，并把每份封板例子完整链接运行、核对预期输出；任一漂移/不符即非零退出（不构建 rpc 本身，不测 golden 之外的程序）。
- 启用推送钩子（每克隆一次）：`git config core.hooksPath .githooks`，之后每次 `git push` 自动执行上述校验，失败拒绝推送。
- 构建由开发者自行控制：先把 rpc 构建好再校验，本地校验不负责编译编译器（默认构建曾导致头文件变动/中断残留近乎整体重编，去除）；找不到现成 rpc 时脚本以 exit 2 中止并提示先构建。

## 裸入口准入（窄门）

前端仅在同时满足以下条件时把 `@main` 转为裸 `_start`：可执行入口模块、
单模块（无依赖）、目标三元组为 x86_64-linux、创建本模块后零残留非
intrinsic `declare`（`@llvm.*` 声明不产生 libc 符号依赖，允许）、函数体
无真实调用（仅内联 asm 与 `@llvm.readcyclecounter` 入围）、无
`invoke`/`landingpad` 且行数不大、恰一条末尾 `ret i32 0`。`alloca`
允许（无真实调用时栈缓冲仅 align 1 访存，裸函数内由 LLVM 按帧布局
发栈调整）。不满足即保持 `@main` 形态，由后端在链接前做同样的
零未定义符号 + 无构造器表自检，准入时以 stub `_start` 调用 `@main` 直连——
两级门的运行时收益相同，裸形态仅少一次直调与一个 `@main` 符号。

## 归一化口径（仅一处，防御性保留）

`@rpInit$lit$h<hex>` 的 `$h<hex>` 是源码路径哈希，checkout 路径不同必然不同，
比对时统一替换为 `$h<PATHHASH>`。本例改为裸入口后已无路径哈希符号，
归一化实际为恒等，但保留以防将来形态回引。其余符号（含池串内容哈希）
不归一化——文本或形态变动应触发漂移告警。

## 更新金标准（故意变更时）

1. 先人工审阅 check.sh 输出的 diff，确认新形态为期望行为；
2. 重生成：`sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > lit.golden.ll`；
3. 在提交说明中注明金标准更新及原因，与代码变更同提交。
