# 模块用法示例（import 与 module）

本目录演示第 12 篇的模块机制本身：`import` 与 `module` 声明。
示例刻意只写模块机制，不写函数、变量与语句（收窄的是演示范围，不是语言现状；函数见第 9 篇）。

- `几何.rp`：不写 `module` 声明时，整个文件即模块，模块名取文件名（`几何`）。
- `标准.rp`：`module std{↑ module hello{} ↑ module 工具{}}`——命名模块可嵌套，子模块须用 `↑ module` 导出，外面才能按全名 `std.hello` 导入。
- `主程序.rp`：`import 几何`、`import std.hello` 按模块名导入；`unimport std` 使刚导入的 `std` 绑定整体失效。

## 编译

在仓库根目录、已构建出 `build/bin/rpc` 后执行：

```sh
build/bin/rpc examples/demo/主程序.rp examples/demo/几何.rp examples/demo/标准.rp -o examples/demo/demo.so --no-link-stdlib
echo $?   # 预期 0
```

也可以只写主程序。`几何` 与 `std.hello` 会经路径候选与同目录 `module std` 声明扫描找到：

```sh
build/bin/rpc examples/demo/主程序.rp -o examples/demo/demo.so --no-link-stdlib
```

说明：

- 第一个 `.rp` 是主程序，其余是模块文件。模块按全名登记，与文件先后、同目录与否无关。
- `import` 既可接模块名，也可接加引号的相对路径（`名字=import "./几何.rp"`）。
- 编译过程：切分、按名解析导入（导出链与互导检查）、逐文件生成 IR、链接为 `.so`。
