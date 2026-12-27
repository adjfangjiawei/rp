# 前端结构（C++ 前端 rpc）

## 工作边界（强制，先读这里）

本目录只实现声明层：`import`（点分模块名与引号路径两种形态，含查找、绑定、`unimport`）
与 `module` 声明（文件即模块、命名模块、多文件合并、嵌套、层层导出、按全名注册、互导报错）。
完整边界见 GitHub #17「工作边界」一节与 `docs/语言特性/12-模块.md`。

**声明层一律不实现**：变量、结构体、枚举（含"只登记名字/种类/导出标志"的登记式做法）、
语句、表达式、初值、类型语义、结构内部、枚举成员语义、变量 IR、`global` 语句与解析顺序、
模块名作值（`x=几何` 后 `import x`）、使用点免导入求值、`meta{模块}`。词法/语法只服务于
`import`/`unimport`/`module` 与无参函数定义/调用的识别（#18），出现其余内容 Parser 一律拒绝；
函数体内非定义/调用内容只按括号配对扫描、不判定。变量声明另行立项（#20），落地方式见文末规划。规格各篇
（`docs/语言特性/01`–`11`、`13`–`15`）是未来阶段的需求记录，**不是本目录的待办清单**；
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
| `Codegen.cpp/.h` | 模块 IR 生成（`moduleIr`）：按 #18 解析结果生成真实 IR（定义/调用/嵌套/导出链接可见性），无函数文件为空模块文本 |

模块系统（命名空间 `rp::modules`）：

| 文件 | 职责 |
|---|---|
| `Diag.h` | `Location`、`Error`、`describeLocation` |
| `Lexer.cpp/.h` | 词法切分（视图 Token）与顶层声明名流式 peek |
| `Parser.cpp/.h` | `import`/`unimport`/`module` 声明语法显式栈解析（递归下降的声明层子集），并扫描无参函数定义/调用登记进 `ParsedFile`（#18） |
| `Registry.h` + `Registry.cpp` | `NamedRegistry` 驻留登记表（interning、子边平表、段名竞技场池）；子模块声明合并冲突检查 |
| `ModuleModel.h` | 已加载文件内存模型：`Action`、`ParsedFile`、绑定表、直接依赖边（文件号）、`ResolvedFile` |
| `FunctionModel.h` | 无参函数声明层记录：`FunctionDecl`、`CallSite`（定义/调用的解析产物，跨文件目标由校验回填） |
| `System.h` | `System` 驱动类声明（加载/发现/求值/图/键）、`FileLock`、配置摘要与缓存目录声明 |
| `ModuleInternal.h` | 仅本目录 TU 间共享的内部助手声明（非公共头，外部勿引用） |
| `ModuleSystem.cpp` | 事务化加载（接口命中或解析、登记回滚）、显式栈迭代求值驱动 `resolveFile`/`resolve` |
| `Discovery.cpp` | 目录候选发现：条目/指纹进程内缓存、点分段名定位与按需加载 `ensureNamedParts` |
| `Resolve.cpp` | import 三形态步进处理、收集增量游标、绑定落实、可见性链与祖先禁令、unimport |
| `Functions.cpp` | 无参函数跨文件面：函数导入增量索引（`indexNewFuncFiles`）、统一校验（`resolveFunctions`，含 `priority` 跨文件一致性、重复定义、调用目标解析）、函数/调用记录的内容哈希混合（`hashFunctionRecords`） |
| `ModuleGraph.cpp` | 模块图建边与 resolve 末尾检环（全名路径报告） |
| `CacheKey.cpp` | 本地内容哈希（函数/调用记录混合委托 `Functions.cpp` 的 `hashFunctionRecords`）、文件图 SCC 凝聚键、`linkOrder`、直接依赖路径出口、配置摘要/缓存目录定义 |
| `Interface.cpp/.h` | 接口 v10 文本序列化/三阶段读取（按需分读，含函数/调用记录与块 priority）、接口账本索引读写与闲置龄剪枝 |
| `DirectoryStore.cpp` | 目录指纹与持久发现映射（根名→声明文件）的落盘读写 |
| `FsUtil.cpp` | stat 纪元校准与跳验备忘、原子写、目录共享锁、接口配对写、`FileLock` 实现 |
| `Util.cpp` | 点分名拆合、FNV 哈希与配置摘要（M6 键维度）、缓存文件名、数字格式化 |
| `Module.h` | 伞头（聚合 Diag/Registry/ModuleModel/System，保持既有 includer 不变） |
| `ModuleIndex.h` / `ModuleIndex.cpp` | 跨运行全局模块名索引（#17 §3.5）：全名→声明文件持久索引，账本三元组校验后供发现直达；只存模块名映射，不存成员 |
| `NameOnlyScan.h` / `NameOnlyScan.cpp` | 只问名扫描（#17 §3.6）：peek 根名探测核心与按名回答接口，不加载动作、不建图、不查成员 |

## 未来工作落点（按类型分开，勿混入声明层职责）

界内待办（仍属声明层，可在本目录立项）：按需装载模式的消费端接线（如代码生成只读 `.bnd`——`readInterface`
的 `actionsOnly` 已备）、深嵌套/每边常数的进一步表示瘦身（落点：Registry/ModuleModel/System）。

界外待办（当前禁止实现，须先修订边界另行立项）：语句与表达式（规格 01/03/05/06 篇）、
变量语句与全局规则（02 篇及 12 篇内 global 条目）、结构体与枚举定义本身及结构体内的函数定义（10/11 篇，处理结构体即越界）、
使用点求值与 `meta{}`（12 篇对应条目）、JSON/bind/标准库/C++ 互通（07/08/13/14 篇）。
无参函数已由 #18 入界并完成（定义登记、无参调用校验、递归、函数名导入、真实 IR 与完整
编译链接；带参形态与类型系统后置）。语句、赋值、`global` 等非函数内容仍不判定、不处理。

变量声明（#20，bool/none、无表达式运算）落地时按下列落点新增/扩展，不得再往既有大文件里堆：

| 关注面 | 落点 |
|---|---|
| 记录类型 | 新头 `VariableModel.h`（声明/赋值记录，与 `FunctionModel.h` 同级，不塞进 `ModuleModel.h`） |
| 解析扫描 | `Parser.cpp` 内新增独立小节（与无参函数扫描小节并列；类结构不变，只加小节） |
| 跨文件校验（块绑定、真全局唯一、导出同名、依赖禁单独 import） | 新 TU `Variables.cpp`（与 `Functions.cpp` 同级，`resolve` 末尾在 `resolveFunctions` 后调用） |
| 接口记录与内容哈希 | `Interface.cpp` 记录段 + `Variables.cpp` 的哈希混合（仿 `hashFunctionRecords`），接口升版走配置串隔离 |
| IR 生成 | `Codegen.cpp` 扩展（全局量与局部量槽位按解析结果生成） |

新增职责必须同时登记进本文件地图与 `CMakeLists.txt` 的 `rpc` target。

## 组织纪律

- 接口格式（`.rpmod`/`.bnd`/配置串）有任何字节变化必须升版本（如 v8→v9）并整体走配置串隔离，旧缓存靠新配置目录自然失效；不得就地改格式。
- 结构性改动（拆文件/改表示）默认验收口径：产物字节与扫描结构不变、例子全过、ASan/UBSan 干净；键值变化须有独立论证（旧公式等价）并更新基线。
- 新增实现文件必须登记进 `CMakeLists.txt` 的 `rpc` target；跨 TU 助手声明放 `ModuleInternal.h`，公共类型放对应职责头，禁止把新职责继续堆进单文件。
- 并发纪律不可拆：接口配对写（目录共享锁+双直写）、对象 rename 原子发布、咨询锁串行化同输出写入，见 `docs` 与 #17 第 1 节既有结论。
