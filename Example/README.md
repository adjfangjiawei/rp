# 模块用法示例（只有 import 与 module）

本目录只演示文档第 12 节的模块机制本身：`import`（只能接模块名）与 `module` 声明。
不含变量、函数、结构体、枚举、语句或表达式——这些不在本任务内，示例刻意避开。

- `几何.rp`：不写 `module` 声明时，整个文件即模块，模块名取文件名（`几何`）。
- `标准.rp`：`module std{↑ module hello{} ↑ module 工具{}}`——命名模块可嵌套，
  子模块须用 `↑ module` 导出，外面才能按全名 `std.hello` 导入。
- `主程序.rp`：`import 几何`、`import std.hello` 按模块名导入；`unimport std`
  使刚导入的 `std` 绑定整体失效。

## 编译

在仓库根目录、已构建出 `build/bin/rpc` 后执行：

```sh
build/bin/rpc Example/主程序.rp Example/几何.rp Example/标准.rp -o /tmp/demo.so --no-link-stdlib
echo $?   # 预期 0
```

说明：

- 第一个 `.rp` 是主程序，其余是模块；模块按全名登记，`import` 只能写模块名
  （本示例没有字符串路径导入）。
- 也可以只写主程序：`build/bin/rpc Example/主程序.rp -o /tmp/demo.so --no-link-stdlib`，
  `几何` 与 `std.hello` 会经路径候选与同目录 `module std` 声明扫描找到。
- 编译过程：词法切分、语法分析（只认 import/unimport/module）、按模块名解析导入并做
  层层导出与互导检查、逐文件生成空模块 IR 交后端编译成对象后链接为 `.so`；
  每个模块对象旁的 `.rpmod` 接口只记录模块全名与子模块导出标志。
- 边界校验：模块里出现变量、函数、结构体、枚举或语句会直接报错
  （“文件里只能有 import、unimport 和 module 声明”）；`import` 后接字符串会直接报错
  （“import 后只能接模块名”）。
- 词法层只切分标识符与符号，不提供注释（`//`、`/* */`）或字面量（字符串、数字）切分；
  示例文件因此不含注释，出现这些内容会由语法层按非 import/module 内容拒绝。
