# 形式化验证（Lean 抽象模型）

`LeanModel.lean` 用 Lean 4 核心库（无 Mathlib 依赖）对 `rpc` 前端核心算法
做抽象建模并证明复杂度界。验证方式：

```sh
lean formal/LeanModel.lean   # 无 error 即通过（本机另需把工具链 lib/lean 放进 LEAN_PATH 时见环境说明）
```

全部定理只依赖 Lean 标准三公理（`propext`、`Classical.choice`、`Quot.sound`），
无 `sorry`。

## 模型与 C++ 的对应

| Lean 模型 | C++ 实现 | 结论 |
|---|---|---|
| `fullLen` / `totalMaterialized` | `named` 表以全名为键（`Parser.cpp` 登记、`Module.cpp` 命中重建） | 单位段长时累计键字节恰为 (n+1)²（`totalMaterialized_one`、`materialized_eq_segBytes_sq`）：深度 50000/100000 实测 OOM 的机理，属该表示固有问题，与机器快慢无关 |
| `segBytes` / `ifaceBytes` / `appendWork` | 声明记录只存段名+父下标、接口 v5 文本、`currentFull` 增量 append、`cacheKey` 滚动哈希 | 段名存储与接口字节线性（`ifaceBytes_one`）；增量 append 总工作 = 最终全名长（`appendWork_eq_fullLen`） |
| `dfsFuel` / `potential` | 加载/环检测的工作表遍历（标记数组+显式栈） | 每步势函数恰降 1 ⇒ 步数 ≤ 初始势函数 ≤ 种子数+E（`potential_step_*`、`mem_dfsFuel_of_reach`）；节点至多入 visited 一次（`nodup_dfsFuel`）；结果恰为可达闭包（`dfsFuel_correct`），长度 ≤ V（`dfsFuel_length_le`） |
| `inCycle` / `inCycle_iff` | `findCycle` 环路径搜索 | 单节点环判定由一次 DFS 给出，燃料 ≤ 2E（`cycle_node_fuel_le`）；逐节点总界 2VE。C++ 实际单趟三色 DFS 为 O(V+E)，强于本模型，多项式形状一致 |

## 诚实边界

- 定理只关于抽象模型，不直接证明真实 C++ 在任意输入下以任意墙钟时间完成；
  每层固定开销、哈希/比较常数、接口文本数字位数（<10^7 时 ≤7 位，模型取每层
  固定 16 字节）等按标准结构抽象，见 `LeanModel.lean` 文件头。
- 深嵌套全名键的平方级存储是表示固有下界：任何深度 > 约 45000（键总长
  超过本机内存）都会失败，出路是父下标 trie/驻留（interning）而非调机器。
  这与 `benchmark/summary.md` 中 50000/100000 的 `crash_signal` 实测互相印证。
- 图遍历的线性步数界与 benchmark 的链/环/完全图等用例的实测曲线互相印证，
  但实测运行时间仍受进程启动、扫描输出体积（逐层全名行本身平方级）、
  后端对象编译等因素影响，不能由定理直接推出。
