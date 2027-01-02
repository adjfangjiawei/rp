# rp
A rp language compiler

写法紧凑的小语言，由 `rp`（用 rp 写的编译器，构建时先由 C++ 写的 `rpc` 编译出来）经 LLVM 编译为机器码后执行，也可以生成独立的程序。

> 注：C++ 写的种子编译器 `rpc`（`Source/Frontend/Cpp`）不再维护，仅在构建开始时把 rp 写的编译器引导出来；语言实现此后以 `rp`（`Source/Frontend/Rp`）为准，两者结果须保持一致（由版本对比测试保证）。

```
while b<3{b↑} print b        // 3
a={hello:5},a.hello="world"  // {"world":5}
add a ↓,b ↓,r ↑{r=a+b} print add(1,2)  // 3
enum h{Dog,Cat} h j=h.Dog print len(str(j))  // 5
```

## 核心理念

rp 的设计取舍一句话：**未知即信任，编译期尽力而为地检查，运行期零任何检查，生成代码 zero overhead、激进优化。**

- **未知即信任**：类型、形状、长度等编译期无法确定的信息，默认信任程序员的表达，不为“万一”预埋运行时防御；不确定性不向运行期收费。
- **编译期尽力而为的错误检查**：能静态判定的问题尽量在编译期报告；检查的力度以不拖累运行期为界——静态查不准的交给信任，而不是降级成运行时检查。
- **运行期零任何检查**：生成代码不做边界、溢出、空值、类型等运行时校验；语义由编译期分析与代码生成保证，未被编译期拒绝的错误直接反映在执行结果上。
- **zero overhead**：抽象不付运行时代价——能编译期求值、内联、擦除的全部在编译期完成，运行期只剩裸指令与寄存器（例如整数打印走寄存器 SWAR 直写、已知文本按编译期偏移直存、输出整段一次系统调用写出）。
- **激进优化**：以生成代码的运行期性能为第一性目标，优化强度不设上限（寄存器直传、魔数运算、栈缓冲、内联系统调用等）；所有优化投入都花在生成代码上，编译器自身的编译速度不在当前优化范围内——实现取舍上宁可编译期多做分析，也不让运行期为不确定性买单。

完整语法见[语言特性](docs/语言特性/00-索引.md)；`.so` 容器、链接与发行设计见[链接与发行](docs/链接与发行/00-索引.md)。

标准库包括文件读写和 xlsx 工作簿的读取、编辑：

```
x=open("a.xlsx") x.表1.A1=5 save(x)  // 修改后保存
y=mmap("a.xlsx") y.表1.A1↑           // 修改立即写入文件
s=y.表1 c=cursor("A1") c↓ c→→2 s[c]=7  // 移动到 C2 再写入
```

还有网络、图像和界面：

```
print fetch("https://api.github.com/repos/adjfangjiawei/rp").data().name
p=image(200,100,"white") p.pen="red" p→→50 p↓20 save(p*2,"a.png")  // 箭头画线
struct 计数{↑ n;↑ add{n↑}
↑ view r ↑{r=heading(n)/button("加一","add")}}
show(计数())                         // 在浏览器中显示
```

标准库用 rp 写成，在 [Library](Library) 目录中。

## 构建

需要 CMake 3.16、支持 C++20 的 GCC 或 Clang，以及 LLVM 15 或更高版本的开发文件（Debian、Ubuntu 上是 `llvm-dev`）：

```bash
cmake -S . -B Build && cmake --build Build
ctest --test-dir Build
```

LLVM 不在默认的位置时，用 `-DLLVM_DIR=目录` 指定 `LLVMConfig.cmake` 所在的目录。没有 LLVM 时加上 `-DRP_LLVM=OFF`，此时编译 IR 改用外部的 `clang++`（可用 `-DRP_CLANG=路径` 指定编译器的程序，运行时用环境变量 `RP_CLANG` 指定），`rpc`（自举时的种子）还能用解释器执行；有 `clang++` 才会构建默认的 `rp`（构建目标 `rpc-rp`）。`cmake --install Build` 只装 `rp` 和执行编译后程序的 `rprun`。

## 运行

```bash
./Build/bin/rp Example/demo.rp        # 编译后执行，结果留在缓存中，下次不必再编译
./Build/bin/rp Example/demo.rp -o demo && ./demo   # 可以独立执行的程序，需要系统中有 C++ 编译器用来链接
./Build/bin/rp Example/词频统计.rp
./Build/bin/rp Example/模块.rp        # 用到 Example/几何.rp
./Build/bin/rp Example/工作簿.rp      # 在当前目录生成 成绩.xlsx
./Build/bin/rp Example/图像.rp        # 在当前目录生成 图像.png
./Build/bin/rp Example/界面.rp        # 在浏览器中显示
./Build/bin/rp Example/网页服务.rp    # http://127.0.0.1:8080/
./Build/bin/rp 主.rp 甲.rp 乙.rp      # 几个文件一起编译，主.rp 直接使用 甲.函数()，不必写 import
./Build/bin/rp Example/混编.rp        # 使用 C++ 函数的例子（编译时需要 C++ 编译器，编出的程序运行时不再需要）
```

`-o` 后的文件名决定得到什么：`.ll` 是 LLVM IR，`.o` 是目标文件，`.so` 可以用 `rp` 或小得多的 `rprun` 执行，其余是独立的程序。`-O0` 到 `-O3` 是优化的程度。给 `rp` 一个源文件就直接编译后执行（结果缓存在 `~/.cache/rp`，下次不必重编）；`--interpret` 不编译、由解释器执行，只有自举种子 `rpc` 有，输出、错误信息和退出码都相同。

其他程序（如编辑器）可以用 `--check` 只检查语法，用 `--live` 执行并及时读到输出，用 `--functions` 得到标准库的函数和参数。

## 两个版本

像 Python 有 CPython 和 PyPy，rp 的可执行程序也有两个版本，用法相同，对同一个程序生成的 LLVM IR 逐字节相同：

- `rpc`：用 C++ 写，在 `Source/Frontend/Cpp`。另外还有解释器（`--interpret`，只有这个版本有）。
- `rpc-rp`（程序名 `rp`）：用 rp 写，在 `Source/Frontend/Rp`，不含上一个版本的代码。先由 `rpc` 编译（不是解释）出 `rpc-rp0`，再由 `rpc-rp0` 编译出 `rpc-rp`，之后自己编译自己结果不变（测试 `RpBootstrap` 会比较两级生成的 IR），所以它是由自己编译的。编译得比 `rpc` 慢，小程序约 1 秒，编译自己要十几秒。它没有解释器，给它源文件时编译后执行。

各平台日常使用默认的都是 `rp`（即 `rpc-rp`）：电脑上安装得到的就是它，安卓版的 IDE 里也是它（`librpc-rp.so`，与 `libLLVM.so` 一起装进 APK，见[安卓说明](Android/README.md)）；`rpc` 只用在自举的第一级、两个版本的对照测试，以及没有 LLVM 时的解释执行。两个版本共用后端，对同一个程序生成的 LLVM IR 逐字节相同，因此不必区分。

两者都是前端，只负责把源码变成 LLVM IR；IR 之后的步骤是后端，直接使用 LLVM，两个版本共用：

| 目录 | 内容 |
| --- | --- |
| `Source/Frontend/Cpp` | 用 C++ 写的版本：词法、语法、代码生成、解释器和命令行 |
| `Source/Frontend/Rp` | 用 rp 写的版本：`词法.rp`、`语法.rp`、`生成.rp`、`编译器.rp`（命令行），`接口.rp` 是它用到的 C++ 函数 |
| `Source/Frontend/Cpp` 中的 Runtime/Value 等 | C++ 前端解释执行用的支持代码；编译用户程序时前端把它生成 IR 一起交给后端，后端只编译 IR |
| `Source/Backend` | 用 LLVM 把 IR 编译为机器码并链接 |
| `Library` | 标准库 |

修改语法或代码生成时，两个版本要一起改。测试会用全部用例和随机改动过的程序逐个核对两者的 IR 和错误信息（`RpTests`），确认 `rpc-rp` 编译自己后结果不变（`RpBootstrap`），并比较编译执行与解释执行的结果（`RpCompiledTests`）。

## 安卓版 IDE

[Android](Android) 是手机上的 rp 编辑器，写好后直接在手机上运行，不需要联网或电脑。可以把几个文件作为一个项目，也可以用 rp 写[插件](docs/插件.md)；编辑器本身也是 rp 程序，手机上编译后运行。用法和构建方法见[说明](Android/README.md)。

## LLVM IR

两个版本都自己生成文本形式的 IR。循环、分支和 64 位整数运算直接用 IR 表示，其余的值（实数、字符串、JSON、元组、集合等）和变量存取调用前端生成的支持代码；整数运算溢出或变量不是整数时也转到支持代码。后端只把前端生成的 IR 编译成 `.so`，不链接任何核心库：

```bash
./Build/bin/rp --emit-llvm Example/demo.rp -o demo.ll   # 不写 -o 时输出到标准输出
./Build/bin/rp Example/demo.rp -o demo   # 后端只编译 IR，不链接核心库
```

语法错误在编译时报告；运行期不做检查（见上“核心理念”），错误直接反映在执行结果上。
