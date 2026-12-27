# benchmark 汇总

- rpc: `/home/user/rp-refactor/build/bin/rpc`，jobs=2，CPU 核数=2
- 时间为子进程墙钟（含进程启动）；compile 模式含后端编空模块对象与链接，scan 模式只测前端解析/查找/图。
- outcome: success / error（预期内拒绝，如环）/ crash_signal（信号，如栈溢出）/ timeout。

## bipartite_oneway_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| bipartite_oneway_20x20 | 40 | 41 | 400 | 4830 | scan | 0.036 | success | 0 |
| bipartite_oneway_50x100 | 150 | 151 | 5000 | 59190 | scan | 0.156 | success | 0 |
| bipartite_oneway_100x100 | 200 | 201 | 10000 | 122290 | scan | 0.294 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.24

## chain

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| chain_10 | 10 | 11 | 9 | 100 | compile | 0.034 | success | 0 |
| chain_100 | 100 | 101 | 99 | 1090 | compile | 0.045 | success | 0 |
| chain_1000 | 1000 | 1001 | 999 | 11890 | compile | 0.212 | success | 0 |
| chain_5000 | 5000 | 5001 | 4999 | 63890 | scan | 0.667 | success | 0 |
| chain_20000 | 20000 | 20001 | 19999 | 268890 | scan | 2.881 | success | 0 |
| chain_100000 | 100000 | 100001 | 99999 | 1388890 | scan | 15.864 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.68

## complete_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| complete_dag_10 | 10 | 11 | 45 | 550 | scan | 0.026 | success | 0 |
| complete_dag_50 | 50 | 51 | 1225 | 13970 | scan | 0.054 | success | 0 |
| complete_dag_100 | 100 | 101 | 4950 | 55495 | scan | 0.149 | success | 0 |
| complete_dag_200 | 200 | 201 | 19900 | 236095 | scan | 0.521 | success | 0 |
| complete_dag_300 | 300 | 301 | 44850 | 536695 | scan | 1.150 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.11

## complete_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| complete_mutual_10 | 10 | 11 | 90 | 1000 | scan | 0.027 | error | 1 |
| complete_mutual_50 | 50 | 51 | 2450 | 27000 | scan | 0.070 | error | 1 |
| complete_mutual_100 | 100 | 101 | 9900 | 109000 | scan | 0.206 | error | 1 |
| complete_mutual_200 | 200 | 201 | 39800 | 458000 | scan | 0.741 | error | 1 |
| complete_mutual_300 | 300 | 301 | 89700 | 1047000 | scan | 1.668 | error | 1 |

非 success 点: 10=error, 50=error, 100=error, 200=error, 300=error

## deep_dotted_repeat

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_dotted_repeat_200x5000 | 5000 | 2 | 5000 | 4488487 | scan | 1.384 | success | 0 |

## deep_nesting

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_nesting_10 | 10 | 1 | 10 | 111 | compile | 0.022 | success | 0 |
| deep_nesting_100 | 100 | 1 | 100 | 1101 | compile | 0.023 | success | 0 |
| deep_nesting_1000 | 1000 | 1 | 1000 | 11001 | compile | 0.030 | success | 0 |
| deep_nesting_5000 | 5000 | 1 | 5000 | 55001 | compile | 0.059 | success | 0 |
| deep_nesting_10000 | 10000 | 1 | 10000 | 110001 | compile | 0.094 | success | 0 |
| deep_nesting_20000 | 20000 | 1 | 20000 | 220001 | compile | 0.182 | success | 0 |
| deep_nesting_50000 | 50000 | 1 | 50000 | 550001 | compile | 0.397 | success | 0 |
| deep_nesting_100000 | 100000 | 1 | 100000 | 1100001 | compile | 0.785 | success | 0 |
| deep_nesting_500000 | 500000 | 1 | 500000 | 5500001 | compile | 3.902 | success | 0 |
| deep_huge_1000000 | 1000000 | 1 | 1000000 | 11000001 | compile | 7.761 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.53

## deep_nesting_named

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_named_1000 | 1000 | 1 | 1000 | 13891 | compile | 0.034 | success | 0 |
| deep_named_10000 | 10000 | 1 | 10000 | 148891 | compile | 0.098 | success | 0 |

## discovery_cold

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| discovery_cold_1000 | 1000 | 1002 | 1 | 56 | compile | 0.062 | success | 0 |
| discovery_cold_5000 | 5000 | 5002 | 1 | 56 | compile | 0.105 | success | 0 |
| discovery_cold_20000 | 20000 | 20002 | 1 | 56 | compile | 0.344 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.56

## discovery_warm

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| discovery_warm_1000 | 1000 | 1002 | 1 | 56 | compile | 0.036 | success | 0 |
| discovery_warm_5000 | 5000 | 5002 | 1 | 56 | compile | 0.052 | success | 0 |
| discovery_warm_20000 | 20000 | 20002 | 1 | 56 | compile | 0.151 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.47

## head_cycle

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| headcycle_k2_n5000 | 2 | 5001 | 5000 | 63900 | scan | 0.626 | error | 1 |
| headcycle_k10_n5000 | 10 | 5001 | 5000 | 63900 | scan | 0.638 | error | 1 |
| headcycle_k100_n5000 | 100 | 5001 | 5000 | 63900 | scan | 0.621 | error | 1 |
| headcycle_k1000_n5000 | 1000 | 5001 | 5000 | 63900 | scan | 0.663 | error | 1 |
| headcycle_k4000_n5000 | 4000 | 5001 | 5000 | 63900 | scan | 0.642 | error | 1 |

非 success 点: 2=error, 10=error, 100=error, 1000=error, 4000=error

## hub_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| hub_mutual_100 | 100 | 101 | 198 | 2080 | scan | 0.036 | error | 1 |
| hub_mutual_1000 | 1000 | 1001 | 1998 | 21880 | scan | 0.155 | error | 1 |
| hub_mutual_10000 | 10000 | 10001 | 19998 | 228880 | scan | 1.560 | error | 1 |
| hub_mutual_20000 | 20000 | 20001 | 39998 | 468880 | scan | 3.137 | error | 1 |

非 success 点: 100=error, 1000=error, 10000=error, 20000=error

## independent

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| independent_10 | 10 | 11 | 0 | 100 | compile | 0.028 | success | 0 |
| independent_100 | 100 | 101 | 0 | 1090 | compile | 0.043 | success | 0 |
| independent_1000 | 1000 | 1001 | 0 | 11890 | compile | 0.239 | success | 0 |
| independent_5000 | 5000 | 5001 | 0 | 63890 | scan | 0.721 | success | 0 |
| independent_20000 | 20000 | 20001 | 0 | 268890 | scan | 3.109 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.63

## independent_compile

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| independent_compile_5000 | 5000 | 5001 | 0 | 63890 | compile | 1.098 | success | 0 |

## independent_warm

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| independent_5000_warmcache | 5000 | 5001 | 0 | 63890 | scan | 0.476 | success | 0 |

## layered_complete_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| layered_2x10 | 20 | 21 | 100 | 1110 | scan | 0.028 | success | 0 |
| layered_5x20 | 100 | 101 | 1600 | 17610 | scan | 0.055 | success | 0 |
| layered_10x30 | 300 | 301 | 8100 | 95110 | scan | 0.214 | success | 0 |
| layered_10x100 | 1000 | 1001 | 90000 | 1080010 | scan | 1.959 | success | 0 |
| layered_20x50 | 1000 | 1001 | 47500 | 567510 | scan | 1.129 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.06

## maximal_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| maximal_dag_100 | 100 | 101 | 4950 | 54595 | scan | 0.152 | success | 0 |
| maximal_dag_300 | 300 | 301 | 44850 | 513795 | scan | 1.140 | success | 0 |
| maximal_dag_600 | 600 | 601 | 179700 | 2102595 | scan | 4.487 | success | 0 |
| maximal_dag_800 | 800 | 801 | 319600 | 3761795 | scan | 8.266 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 1.91

## module_segment

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| dotted_dep_internal_error | 1 | 3 | 0 | 63 | scan | 0.026 | error | 1 |
| dotted_indirect_cycle | 1 | 4 | 0 | 66 | scan | 0.025 | error | 1 |
| module_direct_parent_import_error | 1 | 1 | 0 | 41 | scan | 0.024 | error | 1 |
| module_self_import_error | 1 | 1 | 0 | 23 | scan | 0.022 | error | 1 |
| module_sibling_import_ok | 1 | 1 | 0 | 60 | scan | 0.022 | success | 0 |
| segment_cross_unimport_error | 1 | 2 | 0 | 54 | scan | 0.025 | error | 1 |
| segment_nested_penetration_error | 1 | 2 | 0 | 54 | scan | 0.023 | error | 1 |
| segment_roundtrip_ok | 1 | 2 | 0 | 47 | scan | 0.021 | success | 0 |

非 success 点: 1=error, 1=error, 1=error, 1=error, 1=error, 1=error

## multi_arg

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| multi_arg_crossdir_import | 3 | 3 | 0 | 11 | scan | 0.024 | success | 0 |
| multi_arg_mutual_cycle | 3 | 3 | 0 | 22 | scan | 0.021 | error | 1 |
| multi_arg_no_implicit_binding | 3 | 3 | 0 | 13 | scan | 0.021 | error | 1 |
| multi_arg_reverse_import | 3 | 3 | 0 | 11 | scan | 0.020 | success | 0 |

非 success 点: 3=error, 3=error

## quoted_path

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| quoted_path_subdir_import | 2 | 2 | 0 | 22 | scan | 0.020 | success | 0 |
| loaded_by_name_crossdir | 3 | 3 | 0 | 44 | scan | 0.021 | success | 0 |
| quoted_path_cycle | 3 | 3 | 0 | 53 | scan | 0.022 | error | 1 |
| quoted_path_noext_parent | 3 | 3 | 0 | 44 | scan | 0.020 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.03

非 success 点: 3=error

## repeated_import

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| repeated_import_10000 | 10000 | 2 | 10000 | 100000 | scan | 0.167 | success | 0 |

## ring_cycle

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| ring_10 | 10 | 11 | 10 | 200 | scan | 0.027 | error | 1 |
| ring_100 | 100 | 101 | 100 | 2180 | scan | 0.032 | error | 1 |
| ring_1000 | 1000 | 1001 | 1000 | 23780 | scan | 0.148 | error | 1 |
| ring_5000 | 5000 | 5001 | 5000 | 127780 | scan | 0.736 | error | 1 |
| ring_20000 | 20000 | 20001 | 20000 | 537780 | scan | 2.935 | error | 1 |

非 success 点: 10=error, 100=error, 1000=error, 5000=error, 20000=error

## same_root_merge

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| same_root_files100x1 | 100 | 101 | 100 | 5180 | scan | 0.037 | success | 0 |
| same_root_files500x2 | 1000 | 501 | 1000 | 46060 | scan | 0.123 | success | 0 |
| same_root_files2000x1 | 2000 | 2001 | 2000 | 109780 | scan | 0.381 | success | 0 |
| same_root_files5000x1 | 5000 | 5001 | 5000 | 277780 | scan | 1.037 | success | 0 |
| same_root_files20000x1 | 20000 | 20001 | 20000 | 1137780 | scan | 4.454 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.92

## self_import

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| self_import_n100 | 100 | 101 | 1 | 1100 | scan | 0.027 | error | 1 |
| self_import_n5000 | 5000 | 5001 | 1 | 63900 | scan | 0.063 | error | 1 |

非 success 点: 100=error, 5000=error

## toggle

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| toggle_import_50000 | 50000 | 2 | 50000 | 550000 | scan | 0.561 | success | 0 |

## tree_dag

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| tree_100 | 100 | 101 | 99 | 1090 | compile | 0.053 | success | 0 |
| tree_1000 | 1000 | 1001 | 999 | 11890 | compile | 0.237 | success | 0 |
| tree_10000 | 10000 | 10001 | 9999 | 128890 | scan | 1.452 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.72

## two_cluster_mutual

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| two_clusters_10_10 | 20 | 21 | 180 | 2100 | scan | 0.032 | error | 1 |
| two_clusters_50_50 | 100 | 101 | 4900 | 54500 | scan | 0.138 | error | 1 |
| two_clusters_100_200 | 300 | 301 | 49700 | 589000 | scan | 0.959 | error | 1 |

非 success 点: 20=error, 100=error, 300=error

## wide_siblings

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| wide_siblings_10000 | 10000 | 1 | 10000 | 198906 | compile | 0.148 | success | 0 |
| top_siblings_100000 | 100000 | 1 | 100000 | 1888890 | compile | 1.042 | success | 0 |
| wide_siblings_100000 | 100000 | 1 | 100000 | 2088906 | compile | 1.336 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.90
