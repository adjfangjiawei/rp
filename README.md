# rp
A rp language compiler

写法紧凑的小语言，可由 `rpc` 直接执行，也可编译为 LLVM IR。

```
while b<3{b↑} print b        // 3
a={hello:5},a.hello="world"  // {"world":5}
add a ↓,b ↓,r ↑{r=a+b} print add(1,2)  // 3
enum h{Dog,Cat} h j=h.Dog print len(str(j))  // 5
```

完整语法见[语言特性](docs/语言特性.md)，各种箭头写法的对照表见[箭头组合](docs/箭头组合.md)。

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

## 运行

只需要 CMake 3.16 和支持 C++20 的 GCC 或 Clang，没有第三方依赖。

```bash
cmake -S . -B Build && cmake --build Build
./Build/bin/rpc Example/demo.rp
./Build/bin/rpc Example/词频统计.rp
./Build/bin/rpc Example/模块.rp        # 用到 Example/几何.rp
./Build/bin/rpc Example/工作簿.rp      # 在当前目录生成 成绩.xlsx
./Build/bin/rpc Example/图像.rp        # 在当前目录生成 图像.png
./Build/bin/rpc Example/界面.rp        # 在浏览器中显示
./Build/bin/rpc Example/网页服务.rp    # http://127.0.0.1:8080/
./Build/bin/rpc 主.rp 甲.rp 乙.rp      # 几个文件一起编译，主.rp 直接使用 甲.函数()，不必写 import
./Build/bin/rpc Example/混编.rp        # 使用 C++ 的函数，需要系统中有 C++ 编译器
ctest --test-dir Build
```

其他程序（如编辑器）可以用 `rpc --check 文件` 只检查语法，用 `rpc --live 文件` 执行并及时读到输出，用 `rpc --functions` 得到标准库的函数和参数。

像 Python 有 CPython 和 PyPy，rp 的前端也有两套，结果和错误信息完全相同，测试用全部用例逐个核对生成的 LLVM IR：

- `Source/Frontend/Cpp`：用 C++ 写，默认使用。
- `Source/Frontend/Rp`：用 rp 写，嵌在程序中，用 `rpc --rp-frontend 文件` 启用。它能解析自己。由于是解释执行，比前者慢几十倍。

两者得到同一种语法树（`Source/Frontend/AST.h`），以后的步骤相同。目录 `Source` 的其余部分：`Runtime` 是运行时库，编译后的程序也与它链接；`Backend` 是解释器和 LLVM IR 的生成；`Tool` 是命令行程序和构建时嵌入标准库的程序。标准库在 `Library`。

## 安卓版 IDE

[Android](Android) 是手机上的 rp 编辑器和解释器，写好后直接在手机上运行，不需要联网或电脑。可以把几个文件作为一个项目，也可以用 rp 写[插件](docs/插件.md)；编辑器本身也是 rp 程序。用法和构建方法见[说明](Android/README.md)。

## 编译为 LLVM IR

`rpc` 自己生成文本形式的 IR，不依赖 LLVM。编译 IR 需要 LLVM 15 或更高版本的 `clang++`，并链接运行时库 `librpruntime.a`：

```bash
./Build/bin/rpc --emit-llvm Example/demo.rp -o demo.ll   # 不写 -o 时输出到标准输出
clang++ -O2 demo.ll Build/librpruntime.a -o demo
./demo
```

编译后的输出、错误信息和退出码与直接执行相同；语法错误在生成 IR 时报告，运行时错误在执行时报告。

循环、分支和 64 位整数运算直接用 IR 表示，其余的值（实数、字符串、JSON、元组、集合等）和变量存取调用运行时库。整数运算溢出或变量不是整数时也转到运行时库。

CMake 找到 `clang++` 时，`ctest` 还会把所有用例编译执行，与解释执行的结果逐个比较；可用 `-DRP_CLANG=路径` 指定。
