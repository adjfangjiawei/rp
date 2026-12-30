# 非代码区存储逐例对照报告（2026-12-29）

范围：`benchmark/perf_compare.py` 全部 26 例，RP 二进制 vs 等价 C++ 静态型（有 variant 型的另列）。
量测对象是非代码区：`.rodata` / `.data.rel.ro` / `.data` / `.bss` 的节大小与节对齐、用户符号的大小与地址序。
复现：先跑 `perf_compare.py` 生成 `/tmp/rp-perfcompare/<case>/{rp,cpp,cppvar}`，再跑 `benchmark/static_compare.py`（无参汇总、传用例名看符号明细）。

## 已收敛（本轮修复）

格与伴随符号此前未写对齐，后端按大小默认给 16；现显式对齐：值格 `align 8`、伴随指针/容量 `align 8`、守卫字节格 `align 1`、静态 arena 基址 `align 8`。修复后 `.bss` 节对齐两侧一致（均为 8），格地址保证与 C++ 标量同为 8 对齐。节总大小不变（48 的倍数无填充差）。

## 全例对照（节字节 .rodata/.data/.bss；用户符号为定义符号大小合计）

| case | RP .rodata/.data/.bss | C++ 同 | RP 用户符号 | C++ 用户符号 |
|---|---|---|---|---|
| bool_loop | 102/4/144 | 10/16/32 | 格3x144B | 3x17B |
| bool_ops_loop | 102/4/160 | 10/16/32 | 格3x144B,伴随1x16B | 3x17B |
| bytes_write_loop | 118/4/144 | 10/19/24 | 格3x144B | 3x19B |
| dyn_overwrite | 214/4/144 | 23/16/40 | 格3x144B | 3x32B |
| float_arith_loop | 118/4/96 | 30/16/24 | 格2x96B | 2x16B |
| float_cmp_loop | 118/4/144 | 30/16/32 | 格3x144B | 3x24B |
| float_loop | 118/4/144 | 43/16/32 | 格3x144B | 3x24B |
| fn_arg_loop | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| fn_call_loop | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| fn_inner_loop | 102/4/48 | 10/16/16 | 格1x48B | 1x8B |
| fn_nested | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| fn_two_calls | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| int_loop | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| len_loop | 182/4/144 | 92/16/40 | 格3x144B | 3x32B |
| nested_loop | 102/4/144 | 10/16/40 | 格3x144B | 4x32B |
| simple_count | 102/4/96 | 10/16/24 | 格2x96B | 2x16B |
| str_concat_chain_loop | 134/4/8388872 | 32/16/72 | 格5x240B,伴随1x16B,arena8MiB | 5x64B |
| str_concat_lit_loop | 118/4/144 | 32/16/72 | 格3x144B | 4x52B |
| str_concat_var | 134/4/8388872 | 32/16/72 | 格5x240B,伴随1x16B,arena8MiB | 5x64B |
| str_index_loop | 118/4/144 | 21/16/40 | 格3x144B | 3x32B |
| str_nested_repeat_loop | 118/4/8388824 | 10/16/48 | 格4x192B,伴随1x16B,arena8MiB | 4x40B |
| str_repeat_temp | 118/4/8388824 | 10/16/48 | 格4x192B,伴随1x16B,arena8MiB | 4x40B |
| str_selfrepeat_loop | 118/4/8388824 | 10/16/48 | 格4x192B,伴随1x16B,arena8MiB | 4x40B |
| strcmp_loop | 118/4/192 | 14/16/56 | 格4x192B | 4x48B |
| streq_change | 118/4/192 | 18/16/56 | 格4x192B | 4x48B |
| var_div_loop | 102/4/144 | 10/16/32 | 格3x144B | 3x24B |

顺序：两侧符号在非代码区的地址序均为各自源码的声明序（例：str_concat_var 两侧均为 s,t,u 后计数器；dyn_overwrite 为 n,a,s 对 GN,GS,GA）。字节偏移因格宽而异，见下。

## 不一致清单（如实标注：可收敛的已修，固有差异说明原因）

1. **格宽 48B（固有）**。RP 值格是 `%rp.Value{tag,lo,hi,double,ptr,len}`48 字节（动态类型 + 128 位载荷 + 指针/长度），C++ 静态型按类型：long long 8B、bool 1B、double 8B、StrT 16B。逐例即上表「格Nx48B vs 用户符号合计」。与 variant 型比最接近：variant 每格 24B（int 例 2 格 48B vs RP 96B，dyn 例 40B vs 144B），仍小于 48B 格。类型可覆写语义决定格必须容纳最大载荷，此项不可逐字节一致，除非改值表示（不在本轮范围）。
2. **伴随符号 16B/字符串格（固有设计）**。走自有字符存储的格另有 `$sb` 指针 + `$sc` 容量各 8B（bool_ops_loop 等例各 1 副，余例按触发点）。C++ StrT 的指针/长度就在变量本体 16B 内，无伴随。此为「格存值、伴随存缓冲」分离设计（值拷贝语义要求），计数见上表。
3. **静态 arena 8MiB 虚拟大小（5 例）**。有全局伴随扩容的用例（str_repeat_temp 等）`.bss` 节含 8388608B 静态 arena，为链接器合并的静态存储区：文件不占字节（NOBITS，rp 二进制仍约 15.5KB），页按 bump 触及才驻留；C++ 对照的静态缓冲仅几十字节。超限按溢出终止，与栈存储超限同效果。此项是「全局字符住静态区」的必然形态，与 C++ 固定大小静态数组的差别在上限由 arena 总界定而非单变量声明——如实标注。
4. **.rodata 常量池**。RP 每二进制含运行时常量（换行/空格/类型核心名等，基线约 102B 起，dyn_overwrite 214B、len_loop 182B 主要为类型名路径常量）加用户字面量；C++ 仅格式串与用户字面量（10–92B）。RP .rodata 节对齐 16（后端常量池按内容启发式对齐，填充 ≤15B）、C++ 为 4——节对齐一项仍不一致，不影响任何符号对齐（常量均按字节读）。
5. **.data 链接器残留**。RP 恒 4B（对齐 1）、C++ 恒 16B（对齐 8）：`__data_start` 等 crt 符号布局差，非用户存储。C++ 已初始化的静态数据在 .data（bytes_write_loop 的 GB[3] 先于 .bss 计数器）；RP 格恒零初始化在 .bss，初值由 rpInit 运行期写入——位置类别一致（静态区），介质 .data/.bss 因初始化方式不同。
6. **.init_array**。RP 每二进制一枚入口指向 rpInit（8B）；C++ 镜像无动态初始化入口。属启动模型差，非变量存储项。
7. **bytes 的堆缓冲**。bytes_write_loop 中 RP 的 `bytes("abc")` 值缓冲在堆（每次 bytes() 新建分配），C++ 镜像为 .data 静态数组 3B——该例的字节内容缓冲位置类别与 C++ 不一致（堆 vs 静态），格本身（48B 静态）口径一致。如实标注：bytes 值是堆对象，与字符串字面量/普通变量字符不同。

## 回归

对齐改动后四套件冷缓存全跑：basic 52/52、variable 209/209、module 174/174、function 56/57（仅既存 recursion）；perf 26 例输出全对。
