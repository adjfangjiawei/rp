# rp
A rp language compiler

## 运行

```bash
cmake -S . -B Build && cmake --build Build
./Build/bin/rpc Example/Rp/arrow.rp   # 输出 1
./Build/bin/RpTests                   # 语言测试
```

需要支持 C++26 的编译器，以及 cereal、zlib、GoogleTest 和 Google Benchmark。

## 语法

变量无须声明，初始值为 0；所有变量共用一个作用域，循环内的变量在循环结束后仍可使用。值为 64 位整数，目前字面量只支持不超过 2147483647 的十进制整数。

| 写法 | 含义 |
|---|---|
| `print a`、`print(a)` | 打印 a 并换行 |
| `a=b*2+1` | 赋值 |
| `while b<1{ ... }` | 条件不为 0 时循环 |
| `a↑` | `a=a+1` |
| `b↑a`、`b↑5` | `b=b+a`、`b=b+5` |
| `b↑a↑` | b、a 各自增 1 |
| `b↑a↑c↑d` | b、a 各自增 1，然后 `c=c+d` |
| `b↑a↑c↑d↑` | 每一项都自增 1 |

`↑` 链不跨行：行尾的 `b↑` 就是自增，不会与下一行的变量结合。

运算符优先级由低到高：`== !=`、`< <= > >=`、`+ -`、`* / %`、取负。比较结果为 0 或 1。语句之间可用空格、换行或 `;` 分隔。
