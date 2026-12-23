# rp
A rp language compiler

写法紧凑的小语言，目前由 `rpc` 直接解释执行。

```
while b<1{b↑a↑} print a      // 1
a={hello:5},a.hello="world"  // {"world":5}
```

完整语法见[语言特性](docs/语言特性.md)，各种箭头写法的对照表见[箭头组合](docs/箭头组合.md)。

## 运行

只需要 CMake 3.16 和支持 C++20 的 GCC 或 Clang，没有第三方依赖。

```bash
cmake -S . -B Build && cmake --build Build
./Build/bin/rpc Example/demo.rp
ctest --test-dir Build
```
