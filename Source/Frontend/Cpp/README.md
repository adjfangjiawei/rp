# 前端结构（C++ 前端 rpc）

## 工作边界（强制，先读这里）

本目录只实现声明层：`import`（点分模块名与引号路径两种形态，含查找、绑定、`unimport`）
与 `module` 声明（文件即模块、命名模块、多文件合并、嵌套、层层导出、按全名注册、互导报错）。
完整边界见 GitHub #17「工作边界」一节与 `docs/语言特性/12-模块.md`。

**声明层一律不实现**：结构体、枚举（含"只登记名字/种类/导出标志"的登记式做法）、
表达式与初值运算、类型语义、结构内部、枚举成员语义、模块名作值（`x=几何` 后 `import x`）、
使用点免导入求值、`meta{模块}`。无参函数（#18）与变量声明/赋值（#20 + 基本类型字面量子集：bool/none/整数/浮点/字符串/字节字面量与字面量转换、
无表达式运算，含真全局 `global shared`、块变量、导出变量面）已分别入界并完成；
词法/语法只服务于 `import`/`unimport`/`module` 与上述两项的识别，出现其余内容
Parser 一律拒绝；函数体内非定义/调用/变量内容只按括号配对扫描、不判定。规格各篇
（`docs/语言特性/04`–`07`、`09`–`11`、`14`–`16`）是未来阶段的需求记录，**不是本目录的待办清单**；
任何落入本目录的代码若实现了上述任一语义，视为越界，整项回滚。

## 分层与数据流

```
命令行 ── Main.cpp ── Pipeline ──┬─ --scan 输出 ──────────────────────► 映射文件
                                  ├─ 对象构建 ── ObjectBuild ── 后端 compile ──► 缓存 .o ──► 后端 link ──► 输出
                                  └─ --from-scan 只读映射（不重解析源码）── 重入 ObjectBuild
.rp 源码 ── Lexer（切分）── Parser（声明解析+登记表 intern）               ▲
                    └── 或接口命中（.rpmod 声明 + .bnd 动作成对读）────────┘
                              │
                         System（加载/发现/求值/建图/键）── Registry 登记表
                              │
                    Interface / DirectoryStore / FsUtil / Util（落盘与工具支撑）
```

后端（`Source/Backend/`）只有编译 IR 与链接两个功能，不编译任何源码、不认识模块；前端各层也不得绕过它直接拼链接命令。

## 文件地图

驱动层（rpc 入口与管线，命名空间 `rp::cli`）：

| 文件 | 职责 |
|---|---|
| `Main.cpp` | 用法文本、参数解析、分发（含 IR 文件直通后端路径） |
| `Cli.h` | `Options` 命令行选项结构 |
| `Pipeline.cpp/.h` | `.rp` 总入口（扫描图输出或建对象链接）、`--from-scan` 第二阶段映射消费与校验 |
| `ObjectBuild.cpp/.h` | 模块对象缓存构建：拓扑层并行、`compileCachedObject` 备忘/硬链接快路径/咨询锁、`resolveJobs` |
| `Codegen.cpp/.h` | 模块 IR 生成（`moduleIr`）：按 #18/#20 与基本字面量解析结果生成真实 IR（定义/调用/变量单元 `%rp.Value` 与槽位/嵌套/导出链接可见性），无函数文件为空模块文本 |

模块系统（命名空间 `rp::modules`）：

| 文件 | 职责 |
|---|---|
| `Diag.h` | `Location`、`Error`、`describeLocation` |
| `Lexer.cpp/.h` | 词法切分（视图 Token）与顶层声明名流式 peek |
| `Parser.cpp/.h` | `import`/`unimport`/`module` 声明语法显式栈解析（递归下降的声明层子集），并扫描无参函数定义/调用（#18）与变量声明/赋值（#20，含基本字面量与字面量转换）登记进 `ParsedFile` |
| `Registry.h` + `Registry.cpp` | `NamedRegistry` 驻留登记表（interning、子边平表、段名竞技场池）；子模块声明合并冲突检查 |
| `ModuleModel.h` | 已加载文件内存模型：`Action`、`ParsedFile`、绑定表、直接依赖边（文件号）、`ResolvedFile` |
| `FunctionModel.h` | 无参函数声明层记录：`FunctionDecl`、`CallSite`（定义/调用的解析产物，跨文件目标由校验回填） |
| `VariableModel.h` | 变量声明/赋值记录：`VarStmt`（源形态 + 绑定回填字段） |
| `Variables.cpp` | 变量绑定判定（#20）：按处理序逐块回填块变量/真全局/局部/专有归属、重复真全局与导出同名检查、依赖禁单独 import、`ImportBind` 源分类（含再导出成员迭代探查）、再导出变量面展开（面备忘 + 显式栈迭代求值，冲突/同源判定）、变量记录内容哈希混合 |
| `System.h` | `System` 驱动类声明（加载/发现/求值/图/键）、`FileLock`、配置摘要与缓存目录声明 |
| `ModuleInternal.h` | 仅本目录 TU 间共享的内部助手声明（非公共头，外部勿引用） |
| `ModuleSystem.cpp` | 事务化加载（接口命中或解析、登记回滚）、显式栈迭代求值驱动 `resolveFile`/`resolve`、收尾 `persistInterfaceIndex`（接口账本索引与目录映射各整份落盘一次） |
| `Discovery.cpp` | 目录候选发现：条目与指纹单遍 stat 收集（`directoryFacts`）及进程内缓存、候选路径与父目录缺失的 stat 负备忘、点分段名定位与按需加载 `ensureNamedParts` |
| `DirectoryStore.cpp` | 目录指纹与持久发现映射（根名→声明文件）的落盘读写；重扫只置脏（`directoryMapsDirty_`），由收尾 `persistInterfaceIndex` 统一写一次 |
| `Resolve.cpp` | import 三形态步进处理、收集增量游标、绑定落实、延迟成员导入定性（`viaReexports` 显式栈迭代，正结果备忘与相反类别剪枝）、可见性链与祖先禁令、unimport |
| `Functions.cpp` | 无参函数跨文件面：函数导入增量索引（`indexNewFuncFiles`）、统一校验（`resolveFunctions`，含 `priority` 跨文件一致性、重复定义、调用目标解析）、再导出函数面展开（与变量面同构的显式栈迭代求值 + 冲突判定）、函数/调用记录的内容哈希混合（`hashFunctionRecords`） |
| `ModuleGraph.cpp` | 模块图建边与 resolve 末尾检环（全名路径报告） |
| `CacheKey.cpp` | 本地内容哈希（函数/调用混合委托 `Functions.cpp`、变量混合委托 `Variables.cpp`）、文件图 SCC 凝聚键、`linkOrder`、直接依赖路径出口、配置摘要/缓存目录定义 |
| `Interface.cpp/.h` | 接口 v17 二进制分段序列化 + 尾随全文件 FNV-1a 校验和（`.rpmod` 声明 / `.bnd` 动作由魔数行定种类，`modulesOnly`/`actionsOnly` 仅保留签名）；reader 对版本不符/截断/校验失败一律返回 false 走重解析；接口账本索引读写与闲置龄剪枝 |
| `FsUtil.cpp` | 统一 stat 备忘（`queryStat`/`statFileInfo` 一次 stat 取 size/mtime/是否常规文件）、stat 纪元校准与跳验备忘、原子写、目录共享锁、接口配对写、`FileLock` 实现 |
| `Util.cpp` | 点分名拆合、FNV 哈希与配置摘要（M6 键维度）、缓存文件名、数字格式化 |
| `Module.h` | 伞头（聚合 Diag/Registry/ModuleModel/System，保持既有 includer 不变） |
| `ModuleIndex.h` / `ModuleIndex.cpp` | 跨运行全局模块名索引（#17 §3.5）：全名→声明文件持久索引，账本三元组校验后供发现直达；只存模块名映射，不存成员 |
| `NameOnlyScan.h` / `NameOnlyScan.cpp` | 只问名扫描（#17 §3.6）：peek 根名探测核心与按名回答接口，不加载动作、不建图、不查成员 |

## 测试与 benchmark

- 例子套件在 `examples/`：`variable_examples.py`（182 例）、`function_examples.py`（54 例）、
  `module_examples.py`（157 例，含 deep03/deep04 深再导出链回归：深度 16000，成员解析与面求值
  必须迭代实现、不得按链深递归）。每例独立子目录与冷 `RP_MODULE_CACHE`，以 `--scan` 或编译执行断言。
- 周期性缩放/热点场景在 `benchmark/bench_fn.py`：`python3 bench_fn.py <label> [子串过滤]`，
  结果写同目录 `results-<label>.jsonl`；场景与缓存均在本仓库内（`benchmark/_bench/`、`examples/_out/`），用后删除、勿堆积。
- IR 调试：环境变量 `RP_DUMP_IR=<路径>` 让 rpc 把每个模块发射的最终 IR 写到该路径
  （Codegen.cpp `moduleIr` 的调试钩子）；未设置时只多一次 getenv 检查。

## 未来工作落点（按类型分开，勿混入声明层职责）

界内待办（仍属声明层，可在本目录立项）：按需装载模式的消费端接线（如代码生成只读 `.bnd`——v14 起
`readInterface` 的 `modulesOnly`/`actionsOnly` 仅保留签名，文件种类由魔数行决定）；
深链/每边常数的进一步表示瘦身（落点：Registry/ModuleModel/System；再导出链行走已全改迭代，
残余成本为点分全名字符串键的总量）。

界外待办（当前禁止实现，须先修订边界另行立项）：语句与表达式（规格 01/03/05/06 篇，
#20 变量赋值语句除外）、结构体与枚举定义本身及结构体内的函数定义（10/11 篇，处理结构体即越界）、
使用点求值与 `meta{}`（12 篇对应条目）、JSON/bind/标准库/C++ 互通（07/08/13/14 篇）。
无参函数已由 #18 入界并完成（定义登记、无参调用校验、递归、函数名导入、真实 IR 与完整
编译链接；带参形态与类型系统后置）。表达式运算等其余内容仍不判定、不处理。

变量声明已由 #20 入界并完成；基本类型字面量子集随后入界（bool/none/整数/浮点/字符串/字节字面量
与字面量转换，整数至多存 128 位，引用赋值只拷 `%rp.Value` 整格，不做类型集合判定）：
记录在 `VariableModel.h`，扫描与转换在 `Parser.cpp` 变量小节，绑定判定在
`Variables.cpp`，接口 v17 走配置串隔离，IR 在 `Codegen.cpp`。后续新语义（参数/表达式/结构体等）
须另行立项，并按同一分面方式新增头/TU，不得再往既有大文件里堆；新增职责必须同时登记进本文件
地图与 `CMakeLists.txt` 的 `rpc` target。

## 组织纪律

- 接口格式（`.rpmod`/`.bnd`/配置串）有任何字节变化必须升版本（如 v8→v9）并整体走配置串隔离，旧缓存靠新配置目录自然失效；不得就地改格式。reader 对版本不符、截断、校验失败一律返回 false 走重解析，禁止部分信任。
- 沿再导出链的行走（成员探查、面展开）一律显式栈迭代，禁止按链深递归：万级深度默认栈即溢出段错误，由模块套件 deep03/deep04 与 benchmark `deepchain*` 情形守住。
- 结构性改动（拆文件/改表示）默认验收口径：产物字节与扫描结构不变、例子全过、ASan/UBSan 干净；键值变化须有独立论证（旧公式等价）并更新基线。
- 新增实现文件必须登记进 `CMakeLists.txt` 的 `rpc` target；跨 TU 助手声明放 `ModuleInternal.h`，公共类型放对应职责头，禁止把新职责继续堆进单文件。
- 并发纪律不可拆：接口配对写（目录共享锁+双直写）、对象 rename 原子发布、咨询锁串行化同输出写入，见 `docs` 与 #17 第 1 节既有结论。
