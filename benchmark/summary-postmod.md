# benchmark 汇总

- rpc: `/home/user/rp-refactor/build/bin/rpc`，jobs=2，CPU 核数=2
- 时间为子进程墙钟（含进程启动）；compile 模式含后端编空模块对象与链接，scan 模式只测前端解析/查找/图。
- outcome: success / error（预期内拒绝，如环）/ crash_signal（信号，如栈溢出）/ timeout。

## deep_nesting

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_nesting_10 | 10 | 1 | 10 | 111 | compile | 0.063 | success | 0 |
| deep_nesting_100 | 100 | 1 | 100 | 1101 | compile | 0.059 | success | 0 |
| deep_nesting_1000 | 1000 | 1 | 1000 | 11001 | compile | 0.082 | success | 0 |
| deep_nesting_5000 | 5000 | 1 | 5000 | 55001 | compile | 0.111 | success | 0 |
| deep_nesting_10000 | 10000 | 1 | 10000 | 110001 | compile | 0.160 | success | 0 |
| deep_nesting_20000 | 20000 | 1 | 20000 | 220001 | compile | 0.250 | success | 0 |
| deep_nesting_50000 | 50000 | 1 | 50000 | 550001 | compile | 0.559 | success | 0 |
| deep_nesting_100000 | 100000 | 1 | 100000 | 1100001 | compile | 1.089 | success | 0 |
| deep_nesting_500000 | 500000 | 1 | 500000 | 5500001 | compile | 5.219 | success | 0 |

对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: 0.38

## deep_nesting_named

| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |
|---|---|---|---|---|---|---|---|---|
| deep_named_1000 | 1000 | 1 | 1000 | 13891 | compile | 0.113 | success | 0 |
| deep_named_10000 | 10000 | 1 | 10000 | 148891 | compile | 0.178 | success | 0 |
