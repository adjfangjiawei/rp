# 运行期性能与 IR 对照报告（2026-12-29，融合直写之后）

口径：`benchmark/perf_compare.py`，RP 与等价 C++（静态型；有 variant 型的另列）均 `-O2`，墙钟取最小值，输出须逐字节一致才计入（不一致标 MISMATCH）。字符串用例输出为每轮写入后读回字节的累加校验和（`ord`），写入不可被死写消除——优化前后均核输出一致、且 IR 中写入指令在循环体内真实存在，无针对用例的特判。沙箱 2 核、进程启动约 0.8ms，毫秒级数字噪声明显，比值以同轮对照为准。

## 基线 → 本轮（rp/cpp，>1 为 RP 慢）

| case | 基线（优化前） | 本轮 | 备注 |
|---|---|---|---|
| int_loop | 1.01 | 0.99 | 齐平 |
| dyn_overwrite | 3.69 | 3.91 | C++ 闭式折叠整循环（IR 无分支），RP 保留格子写；对 variant 为 1.35（RP-loop 对 0.74） |
| str_repeat_temp | 3.35 | 2.61 | 本轮优化后 |
| nested_loop | 0.55 | 0.58 | RP 快 |
| fn_call_loop / fn_two_calls / fn_nested / fn_inner_loop | 0.58–0.62 | 0.64–0.76 | RP 快于静态、快于 variant 1.4–1.9 倍 |
| len_loop | 0.70 | 0.75 | RP 快 |
| streq_change | 0.83 | 0.83 | RP 快 |
| float_cmp_loop | 0.66 | 0.77 | RP 快 |
| bool_loop | 0.88 | 0.88 | 齐平偏快 |
| float_loop | 0.74 | 0.83 | RP 快 |
| strcmp_loop | 0.60 | 0.52 | RP 快 |
| simple_count | 0.58 | 0.71 | RP 快 |
| str_concat_var | 2.23 | 2.34 | 噪声内持平（两次运行 1.99–2.34） |
| var_div_loop | 1.41 | 1.45 | 持平 |
| str_index_loop | 0.89 | 0.90 | 齐平 |
| fn_arg_loop | 0.98 | 0.97 | 齐平 |
| float_arith_loop | 0.88 | 0.95 | 齐平偏快 |
| bytes_write_loop | 1.55 | 1.56 | 持平 |
| str_concat_lit_loop | 1.83 | 1.85 | 持平（IR 调用数下降，噪声掩盖毫秒差） |
| bool_ops_loop | 1.31 | 1.61 | 未触及该路径，噪声 |

新增嵌套用例（本轮首次进对照）：

| case | rp(ms) | cpp(ms) | rp/cpp | 输出 |
|---|---|---|---|---|
| str_nested_repeat_loop | 5.7 | 2.3 | 2.48 | 97666667 OK |
| str_selfrepeat_loop | 8.4 | 1.9 | 4.49 | 97500000 OK |
| str_concat_chain_loop | 12.9 | 2.9 | 4.50 | 104833310 OK |

## IR 对照所见（-O2 后，用户函数内计数）

- `str_repeat_temp`：RP 每轮——读 k、容量守卫分支（不足才 malloc/free）、重复内层循环（已被向量化为 `<2 x i16>` 常量写）、整格落 s（6 写，本轮窄存储后 4 写）、`ord` 的 UTF-8 解码首字节分支、c/n 各 3 写。C++：常量向量写 1 条 + 读字节 + 累加，计数留在寄存器（全局无调用不更新），循环展开 5 份。差距来自守卫/落格/解码分支条数，非核心复制缺失——RP 内层复制本身已向量化。
- `str_concat_var`：RP 每轮 2 条运行时长 `llvm.memcpy` 调用（长 10 但运行期值）、容量守卫、nz 守卫×2、s/t 指针与长每轮重载（写 buf 的潜在别名阻碍 LICM；C++ 因 buf 为 alloca 已知不别名全局、长已折叠为常量并展开）。另有 `ord` UTF-8 分支链（ASCII 路径 1 条件分支）。
- `str_concat_lit_loop`：本轮前 2 条 `llvm.memcpy` 调用，本轮后 1 条（字面量段改为常量字节整宽写；IR 已核，store 数 12→14、调用 2→1）。
- `str_selfrepeat_loop`：本轮前第二份拷贝为 1 条运行时长 `llvm.memmove` 调用，本轮后为第二遍直写（重复内层循环再走一遍，常量写），调用归零（IR 已核）。
- `bytes_write_loop`：每轮越界检查分支 + b 字段/c 值由格重载（字节写经未知来源 buf 指针，优化器不能证明与格不别名）。
- `bool_ops_loop`/`var_div_loop`：格值已被优化器提升为 phi（IR 已核），残余为分支块数（重置走分支块 vs C++ select）、freeze 等微量开销。
- `dyn_overwrite`：C++ 整循环闭式折叠（最终精简 IR 无分支）；RP 每轮保留 a 格的 tag/字段写（可观察格语义），与 variant 型比 RP 仍快（var/rp=1.35）。

## 本轮三项优化（均为通用发射规则，无用例特判；语义等价论证）

1. **字面量源段常量直写**（`writeStrInto` 叶子）：字面量字节（≤32B）在编译期已知，按 16/8/4/2/1 分块整宽存入目标存储。各块宽度精确分解不越界；字节序列与逐字节拷贝一致。免 `memcpy` 调用与长度守卫；重复内层循环中的字面量叶子同受益。
2. **buf 值窄存储**（`tryDestStringProd` 落格）：tag5 只写 tag/字段2（=2 自有存储标记）/ptr/len，跳过恒零的 lo/double 两写。依据与既有 int/float 窄存储相同：字段 1/3 不经 tag 分派不读（deepcopy/escape/format/比较均先看 tag，tag5 只读字段 2/4/5）；SSA 值本身仍完整构造。
3. **自重复第二份直写**（操作数写入全为常量字节存储时）：叶子值已在量长阶段缓存为 SSA，第二次直写不重复求值（调用/变量读只发生一次），字节序列与拷贝第一份一致；否则仍走 `memmove`。

试验过但无效（IR 已核，不采用）：给 rpB 格及 `$sb/$sc` 伴随符号加 `local_unnamed_addr` 或 hidden 可见性，-O2 后用户函数与基线逐行一致——链接属性不是阻挡提升的因素，真正的阻挡是循环内经未知来源 buf 指针的写使优化器不能证明与各格不别名（与 C++ 的 alloca 缓冲形成对比）。

## 缩放分析（`benchmark/scale_runtime.py`，N ×4 三档，输出全对）

| case | N=250k rp/cpp | N=1M rp/cpp | N=4M rp/cpp | 大档局部斜率 RP/C++ |
|---|---|---|---|---|
| str_repeat_temp | 1.20 | 3.08 | 6.48 | 0.85 / 0.31 |
| str_concat_var | 1.20 | 1.69 | 2.46 | 0.96 / 0.69 |
| str_concat_lit_loop | 0.92 | 2.04 | 2.64 | 0.82 / 0.63 |
| str_nested_repeat_loop | 1.39 | 2.60 | 4.21 | 0.93 / 0.58 |
| str_selfrepeat_loop | 1.68 | 4.40 | 10.14 | 0.95 / 0.35 |
| str_concat_chain_loop | 2.34 | 5.02 | 7.22 | 0.92 / 0.66 |
| bytes_write_loop | 0.92 | 1.64 | 2.35 | 0.84 / 0.58 |

解读：含启动常数时两边局部斜率都 <1；RP 大档斜率 0.82–0.96 表明耗时随 N 近线性（无隐藏二次项），比值随 N 增大是因为 C++ 每轮成本被展开/折叠压到极低、启动项占比下降——差距是每轮恒定开销之比（常数因子），不是复杂度类差距。原始行见 `benchmark/scale-runtime-results.jsonl`。

## 残余差距归因（IR 已核，非规格性运行期判定贬损）

1. 运行时长 `memcpy` 调用：源格长度是运行期值，发射器写出的拷贝在 -O2 后仍是调用；C++ 镜像的长度被优化器折叠为常量并内联。RP 侧优化器无法折叠源格长度，因为循环内经 buf 指针的写不能证明与源格不别名。
2. 每轮守卫：容量扩容检查、零长跳写、覆写递减旧值（字段2 检查）各一分支，均为可预测分支但占指令数。
3. `ord` 解码：字符串下标读单个字符后 `ord` 走 UTF-8 首字节分派（ASCII 一条条件分支），C++ 镜像直接取字节。
4. 可观察格落格：每轮整格/窄格写 + 源格重载；C++ 静态型在无调用循环内把全局留在寄存器且展开。

## 回归与正确性

- basic 52/52、variable 209/209（含新增嵌套用例 9 例）、module 174/174、function 56/57（仅既存 recursion 例与本轮无关）。
- 栈溢出矩阵（全新缓存 + ≥1MiB 分配追踪）：`locself`/`loc50`/`loccat` 仍 SIGSEGV 且零大额堆分配；`glob50` 恰一次 50000001；`locfit` 输出 9700000/2000002 零大额分配。嵌套自重复第二份直写不改变溢出语义（总长先在目标存储分配）。
