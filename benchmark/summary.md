# benchmark 汇总

- rpc: `/home/user/rp-refactor/build/bin/rpc`，jobs=2，CPU 核数=2
- 时间为子进程墙钟（含进程启动）；compile 模式含后端编空模块对象与链接，scan 模式只测前端解析/查找/图。
- outcome: success / error（预期内拒绝，如环）/ crash_signal（信号，如栈溢出）/ timeout。

## bipartite_oneway_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| bipartite_oneway_20x20 | 40 | 41 | 400 | 4830 | scan | 0.049 | success | 0 |
| bipartite_oneway_50x100 | 150 | 151 | 5000 | 59190 | scan | 0.269 | success | 0 |
| bipartite_oneway_100x100 | 200 | 201 | 10000 | 122290 | scan | 0.443 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.35

## chain

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| chain_10 | 10 | 11 | 9 | 100 | compile | 0.043 | success | 0 |
| chain_100 | 100 | 101 | 99 | 1090 | compile | 0.103 | success | 0 |
| chain_1000 | 1000 | 1001 | 999 | 11890 | compile | 0.817 | success | 0 |
| chain_5000 | 5000 | 5001 | 4999 | 63890 | scan | 0.649 | success | 0 |
| chain_20000 | 20000 | 20001 | 19999 | 268890 | scan | 2.803 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.54

## complete_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| complete_dag_10 | 10 | 11 | 45 | 550 | scan | 0.025 | success | 0 |
| complete_dag_50 | 50 | 51 | 1225 | 13970 | scan | 0.066 | success | 0 |
| complete_dag_100 | 100 | 101 | 4950 | 55495 | scan | 0.183 | success | 0 |
| complete_dag_200 | 200 | 201 | 19900 | 236095 | scan | 0.698 | success | 0 |
| complete_dag_300 | 300 | 301 | 44850 | 536695 | scan | 1.768 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.24

## complete_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| complete_mutual_10 | 10 | 11 | 90 | 1000 | scan | 0.024 | error | 1 |
| complete_mutual_50 | 50 | 51 | 2450 | 27000 | scan | 0.021 | error | 1 |
| complete_mutual_100 | 100 | 101 | 9900 | 109000 | scan | 0.027 | error | 1 |
| complete_mutual_200 | 200 | 201 | 39800 | 458000 | scan | 0.028 | error | 1 |
| complete_mutual_300 | 300 | 301 | 89700 | 1047000 | scan | 0.031 | error | 1 |

非 success 点: 10=error, 50=error, 100=error, 200=error, 300=error

## deep_nesting

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_nesting_10 | 10 | 1 | 10 | 111 | compile | 0.024 | success | 0 |
| deep_nesting_100 | 100 | 1 | 100 | 1101 | compile | 0.026 | success | 0 |
| deep_nesting_1000 | 1000 | 1 | 1000 | 11001 | compile | 0.043 | success | 0 |
| deep_nesting_5000 | 5000 | 1 | 5000 | 55001 | compile | 0.147 | success | 0 |
| deep_nesting_10000 | 10000 | 1 | 10000 | 110001 | compile | 0.340 | success | 0 |
| deep_nesting_20000 | 20000 | 1 | 20000 | 220001 | compile | 27.080 | success | 0 |
| deep_nesting_50000 | 50000 | 1 | 50000 | 550001 | compile | 1.419 | crash_signal | -9 |
| deep_nesting_100000 | 100000 | 1 | 100000 | 1100001 | compile | 6.239 | crash_signal | -9 |
| deep_huge_10000000 | 10000000 | 1 | 10000000 | 110000001 | compile | 5.725 | crash_signal | -9 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.69

非 success 点: 50000=crash_signal, 100000=crash_signal, 10000000=crash_signal

## deep_nesting_named

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_named_1000 | 1000 | 1 | 1000 | 13891 | compile | 0.266 | success | 0 |
| deep_named_10000 | 10000 | 1 | 10000 | 148891 | compile | 0.836 | success | 0 |

## discovery_cold

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| discovery_cold_1000 | 1000 | 1002 | 1 | 56 | compile | 0.111 | success | 0 |
| discovery_cold_5000 | 5000 | 5002 | 1 | 56 | compile | 0.155 | success | 0 |
| discovery_cold_20000 | 20000 | 20002 | 1 | 56 | compile | 0.572 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.54

## discovery_warm

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| discovery_warm_1000 | 1000 | 1002 | 1 | 56 | compile | 0.039 | success | 0 |
| discovery_warm_5000 | 5000 | 5002 | 1 | 56 | compile | 0.129 | success | 0 |
| discovery_warm_20000 | 20000 | 20002 | 1 | 56 | compile | 0.429 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.80

## head_cycle

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| headcycle_k2_n5000 | 2 | 5001 | 5000 | 63900 | scan | 0.120 | error | 1 |
| headcycle_k10_n5000 | 10 | 5001 | 5000 | 63900 | scan | 0.023 | error | 1 |
| headcycle_k100_n5000 | 100 | 5001 | 5000 | 63900 | scan | 0.034 | error | 1 |
| headcycle_k1000_n5000 | 1000 | 5001 | 5000 | 63900 | scan | 0.121 | error | 1 |
| headcycle_k4000_n5000 | 4000 | 5001 | 5000 | 63900 | scan | 0.419 | error | 1 |

非 success 点: 2=error, 10=error, 100=error, 1000=error, 4000=error

## hub_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| hub_mutual_100 | 100 | 101 | 198 | 2080 | scan | 0.029 | error | 1 |
| hub_mutual_1000 | 1000 | 1001 | 1998 | 21880 | scan | 0.043 | error | 1 |
| hub_mutual_10000 | 10000 | 10001 | 19998 | 228880 | scan | 0.151 | error | 1 |
| hub_mutual_20000 | 20000 | 20001 | 39998 | 468880 | scan | 0.323 | error | 1 |

非 success 点: 100=error, 1000=error, 10000=error, 20000=error

## independent

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| independent_10 | 10 | 11 | 0 | 100 | compile | 0.057 | success | 0 |
| independent_100 | 100 | 101 | 0 | 1090 | compile | 0.080 | success | 0 |
| independent_1000 | 1000 | 1001 | 0 | 11890 | compile | 0.522 | success | 0 |
| independent_5000 | 5000 | 5001 | 0 | 63890 | scan | 0.750 | success | 0 |
| independent_20000 | 20000 | 20001 | 0 | 268890 | scan | 3.275 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.53

## independent_warm

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| independent_5000_warmcache | 5000 | 5001 | 0 | 63890 | scan | 0.760 | success | 0 |

## layered_complete_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| layered_2x10 | 20 | 21 | 100 | 1110 | scan | 0.027 | success | 0 |
| layered_5x20 | 100 | 101 | 1600 | 17610 | scan | 0.068 | success | 0 |
| layered_10x30 | 300 | 301 | 8100 | 95110 | scan | 0.286 | success | 0 |
| layered_10x100 | 1000 | 1001 | 90000 | 1080010 | scan | 3.077 | success | 0 |
| layered_20x50 | 1000 | 1001 | 47500 | 567510 | scan | 1.668 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.18

## repeated_import

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| repeated_import_10000 | 10000 | 2 | 10000 | 100000 | scan | 0.269 | success | 0 |

## ring_cycle

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| ring_10 | 10 | 11 | 10 | 200 | scan | 0.022 | error | 1 |
| ring_100 | 100 | 101 | 100 | 2180 | scan | 0.031 | error | 1 |
| ring_1000 | 1000 | 1001 | 1000 | 23780 | scan | 0.136 | error | 1 |
| ring_5000 | 5000 | 5001 | 5000 | 127780 | scan | 0.576 | error | 1 |
| ring_20000 | 20000 | 20001 | 20000 | 537780 | scan | 2.661 | error | 1 |

非 success 点: 10=error, 100=error, 1000=error, 5000=error, 20000=error

## same_root_merge

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| same_root_files100x1 | 100 | 101 | 100 | 5180 | scan | 0.047 | success | 0 |
| same_root_files500x2 | 1000 | 501 | 1000 | 46060 | scan | 0.546 | success | 0 |
| same_root_files2000x1 | 2000 | 2001 | 2000 | 109780 | scan | 3.217 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.32

## self_import

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| self_import_n100 | 100 | 101 | 1 | 1100 | scan | 0.027 | error | 1 |
| self_import_n5000 | 5000 | 5001 | 1 | 63900 | scan | 0.094 | error | 1 |

非 success 点: 100=error, 5000=error

## tree_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| tree_100 | 100 | 101 | 99 | 1090 | compile | 0.207 | success | 0 |
| tree_1000 | 1000 | 1001 | 999 | 11890 | compile | 0.556 | success | 0 |
| tree_10000 | 10000 | 10001 | 9999 | 128890 | scan | 1.365 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.41

## two_cluster_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| two_clusters_10_10 | 20 | 21 | 180 | 2100 | scan | 0.032 | error | 1 |
| two_clusters_50_50 | 100 | 101 | 4900 | 54500 | scan | 0.026 | error | 1 |
| two_clusters_100_200 | 300 | 301 | 49700 | 589000 | scan | 0.040 | error | 1 |

非 success 点: 20=error, 100=error, 300=error
