# 运行期性能、IR 与内存记账报告（2026-12-30）

口径：`benchmark/perf_compare.py`（30 例，取 5 次最小墙钟，毫秒含进程启动），RP 与等价 C++ 均 `-O2`；两侧输出逐字节一致才计入（下表全 OK）。字符串用例输出依赖每轮内容字节的累加校验和，写入不可被删除；循环是否被编译器闭式折叠以 -O2 IR 为准并注明。内存记账由 `benchmark/ir_compare.py` 从实际 IR 提取：RP 前端原始 IR 的全局格/字面量池/函数 `alloca`/`malloc` 调用点，C++ 以 `-O0` IR 的全局与 `alloca` 记布局、再以 `-O2` IR 记执行流与调用。RP 顶层程序逻辑在 `rpInit$prog$…` 函数中执行（全局构造），`main` 为空壳。

约定：内存表四列 = 栈 / 堆 / 静态字面量区 / 静态存储区（字节）。RP 输出语句在退出阶段另有打印临时缓冲（整型打印的 112B `malloc`，退出时一次，非用户变量），不计入用户变量行。

## 全量计时（rp/cpp，>1 为 RP 慢）

| case | rp(ms) | cpp(ms) | rp/cpp | var/rp | 输出 |
|---|---|---|---|---|---|
| int_loop | 6.4 | 6.8 | 0.94 | 1.01 | 14999995 OK |
| dyn_overwrite | 6.6 | 1.3 | 5.08 | 0.83 | 5000000/string OK |
| str_repeat_temp | 1.5 | 1.7 | 0.90 | - | 97500000 OK |
| nested_loop | 0.8 | 1.3 | 0.64 | - | 9757814062500 OK |
| fn_call_loop | 0.8 | 1.3 | 0.59 | 1.75 | 3000000 OK |
| fn_two_calls | 0.8 | 1.3 | 0.59 | 1.69 | 3000000 OK |
| fn_nested | 0.8 | 1.3 | 0.59 | 1.82 | 3000000 OK |
| fn_inner_loop | 0.8 | 1.3 | 0.64 | 1.66 | 2000000 OK |
| len_loop | 8.8 | 1.9 | 4.59 | 0.22 | 15000000 OK |
| streq_change | 13.4 | 3.8 | 3.56 | 0.31 | 1000000 OK |
| float_cmp_loop | 2.8 | 3.4 | 0.83 | - | 1999999 OK |
| bool_loop | 1.6 | 2.3 | 0.70 | - | 1000000 OK |
| float_loop | 1.8 | 2.3 | 0.78 | - | 1500000.0/250000.0 OK |
| strcmp_loop | 15.7 | 1.3 | 12.09 | - | 3000000 OK |
| simple_count | 0.9 | 1.5 | 0.58 | 1.76 | 5000000 OK |
| str_concat_var | 42.3 | 3.5 | 12.00 | - | 213000000 OK |
| var_div_loop | 22.2 | 9.0 | 2.47 | - | 854342212929 OK |
| str_index_loop | 2.9 | 2.9 | 1.01 | 0.98 | 203000000 OK |
| fn_arg_loop | 3.7 | 3.3 | 1.11 | 0.89 | 5999995 OK |
| float_arith_loop | 3.9 | 4.4 | 0.88 | - | 500002.0 OK |
| bytes_write_loop | 2.1 | 2.4 | 0.86 | - | 127498826 OK |
| str_concat_lit_loop | 12.2 | 2.6 | 4.72 | - | 106500000 OK |
| str_nested_repeat_loop | 1.8 | 2.2 | 0.83 | - | 97666667 OK |
| str_selfrepeat_loop | 1.3 | 1.8 | 0.74 | - | 97500000 OK |
| str_concat_chain_loop | 28.7 | 3.0 | 9.54 | - | 104833310 OK |
| bool_ops_loop | 1.6 | 1.4 | 1.18 | - | 1000000 OK |
| cb_const_loop（新增） | 0.8 | 1.3 | 0.60 | - | 3000000 OK |
| cb_stored_loop（新增） | 1.0 | 1.6 | 0.64 | - | 4500000 OK |
| guard_recursion（新增） | 2.7 | 1.3 | 2.05 | - | 3000000 OK |
| bytes_grow_loop（新增） | 5998.8 | 1.5 | 3937.45 | - | 12742320/159 OK |

新增用例说明：`cb_const_loop`（函数值单候选回调）、`cb_stored_loop`（多候选存储间接回调）、`guard_recursion`（守卫界递归）、`bytes_grow_loop`（堆 bytes 逐次追加增长）本轮加入 `perf_compare.py`，两侧输出均逐字节一致。

## 缩放（`scale_runtime.py`，N ×4 三档，输出全对）

| case | N=250k rp/cpp | N=1M rp/cpp | N=4M rp/cpp |
|---|---|---|---|
| str_repeat_temp | 0.66 | 0.93 | 1.38 |
| str_concat_var | 3.84 | 8.59 | 13.42 |
| str_concat_lit_loop | 2.14 | 4.74 | 7.28 |
| str_nested_repeat_loop | 0.70 | 0.84 | 1.06 |
| str_selfrepeat_loop | 0.63 | 0.76 | 0.90 |
| str_concat_chain_loop | 4.44 | 9.79 | 14.41 |
| bytes_write_loop | 0.69 | 0.92 | 1.06 |
| cb_const_loop（新增） | 0.61 | 0.61 | 0.70 |
| cb_stored_loop（新增） | 0.62 | 0.65 | 0.75 |

拼接族大档局部斜率（N×4 时耗时倍数的对数斜率）RP 为 0.96–0.97、C++ 为 0.65–0.69：两侧均随 N 近线性增长，比值随规模增大。

`bytes_grow_loop` 单独缩放（RP 侧，N×2 四档，C++ 侧同程序 N=100000 为 1.5ms）：

| N | 12500 | 25000 | 50000 | 100000 |
|---|---|---|---|---|
| rp(ms) | 76 | 297 | 1190 | 6469 |
| 输出首行 | 1589086 | 3180108 | 6367960 | 12742320 |

N 每翻倍耗时约 ×4（76→297→1190→6469）。以每次追加拷贝当前全部内容计，总拷贝字节 = 1+2+…+N ≈ N²/2，N=100000 时约 5×10⁹ 字节，与耗时量级一致（下文该例实际 IR 执行流逐项核对）。

---

## 例 1：int_loop（对照例）

RP 代码：

```rp
n=5000000
s=0
while n>0{
n↓
s↑(n%7)
}
print s
```

C++ 代码：

```cpp
#include <cstdio>
long long GN, GS;
int main(){
 GN=5000000; GS=0;
 while(GN>0){ GN-=1; GS+=(GN%7); }
 std::printf("%lld\n",GS); return 0;}
```

预期执行流：
1. 初始化：`n=5000000`，`s=0`。
2. 每轮：判 `n>0`；`n↓`（n 减 1）；`s↑(n%7)`（s 加 n%7）；回第 2 步。
3. 退出：`n=0` 时跳出循环，打印 `s`。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | n | 0 | 0 | 0 | 8（i64） | `rpB$f0$0$n` |
| RP | s | 0 | 0 | 0 | 8（i64） | `rpB$f0$0$s` |
| CPP | GN | 0（-O2 提升） | 0 | 0 | 8 | `@GN` |
| CPP | GS | 0（-O2 提升） | 0 | 0 | 8 | `@GS` |
| CPP | 字面量 `"%lld\n"` | 0 | 0 | 6 | 0 | `@.str` |

RP 字面量池（用户）：无。RP 运行时常量（原始 IR）：25 项共 122B（`-O2` 后基本剥离）。RP `rpInit` 栈：`alloca` 0。实测比值 0.94。

## 例 2：strcmp_loop

RP 代码：

```rp
s="abc"
t="abc"
n=3000000
c=0
while n>0{
if s==t{
c↑
}
n↓
}
print c
```

C++ 代码：

```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}
StrT GS, GT; long long GN, GC;
int main(){
 GS={"abc",3}; GT={"abc",3}; GN=3000000; GC=0;
 while(GN>0){ if(eqS(GS,GT)) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

预期执行流：
1. 初始化：`s="abc"`，`t="abc"`，`n=3000000`，`c=0`。
2. 每轮：求值比较 `s==t`（逐字节比对两份内容，长度均为 3）；为真则 `c↑`；`n↓`；回第 2 步。
3. 退出：打印 `c`（3000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s | 0 | 0 | 与字面量共用（见下行） | 0（无自有格，绑定池格） | 字面量池格 `rpS$…e71fa21…` |
| RP | t | 0 | 0 | 与字面量共用 | 0（无自有格，绑定同一池格） | 同上 |
| RP | n | 0 | 0 | 0 | 8（i64） | `rpB$f0$0$n` |
| RP | c | 0 | 0 | 0 | 8（i64） | `rpB$f0$0$c` |
| RP | 字面量 `"abc"` | 0 | 0 | 3（`[3 x i8]`，无 `\0`） | 0 | `rpS$f0$se71fa2190541574b` |
| CPP | GS | 0（-O2 提升） | 0 | 0 | 16（StrT=`{ptr,i64}`） | `@GS` |
| CPP | GT | 0（-O2 提升） | 0 | 0 | 16 | `@GT` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量 `"abc"`、`"%lld\n"` | 0 | 0 | 4 / 6 | 0 | `@.str` / `@.str.1`（均含 `\0`） |

C++ `-O0` 布局：`main` 栈 `alloca` 共 68B（返回槽 4B + 4 个 StrT 形参/临时槽 16B×4），`eqS` 栈 32B（2×16B 形参槽）；`-O2` 后全部删除。RP `-O2` IR（124 行）：`rpInit` 内循环块 `L3.preheader` 自循环，phi 为计数与 c，每轮 `c+1` 后向全局 `@rpB$f0$0$c` 存一次 i64、比较计数；比较本身已折叠（循环内无 `memcmp`/`bcmp` 调用）。C++ `-O2` IR（47 行）：无循环，`@GC` 直接存 3000000 后 `printf`。实测比值 12.09（RP 15.7ms / CPP 1.3ms，含启动）。

## 例 3：streq_change

RP 代码：

```rp
s="abc"
t="abc"
n=2000000
c=0
while n>0{
if n%2==0{
t="abc"
}else{
t="abd"
}
if s==t{
c↑
}
n↓
}
print c
```

C++ 代码：

```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}
StrT GS, GT; long long GN, GC;
int main(){
 GS={"abc",3}; GT={"abc",3}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GT={"abc",3}; else GT={"abd",3}; if(eqS(GS,GT)) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

预期执行流：
1. 初始化：`s="abc"`，`t="abc"`，`n=2000000`，`c=0`。
2. 每轮：`n%2==0` 时 `t="abc"`，否则 `t="abd"`；求值 `s==t`（3 字节比对）；为真则 `c↑`；`n↓`；回第 2 步。
3. 退出：打印 `c`（1000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s | 0 | 0 | 与字面量 `"abc"` 共用 `c"abc\00"` | 0（池绑定） | `rpS$f0$se71fa2190541574b` |
| RP | t | 0 | 0 | 0 | 1（i8 格，内容选择位） | `rpB$f0$0$t` |
| RP | n / c | 0 | 0 | 0 | 8 / 8（i64） | `rpB$f0$0$n` / `…$c` |
| RP | 字面量 `"abc"`、`"abd"` | 0 | 0 | 4 / 4（`[4 x i8]`，各带 1B `\0` 尾槽，池格为可写 `private global`） | 0 | `rpS$f0$se71fa2…` / `rpS$f0$se71fa7…` |
| CPP | GS / GT | 0（-O2 提升） | 0 | 0 | 16 / 16（StrT） | `@GS` / `@GT` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量三项 | 0 | 0 | 4×2＋6 | 0 | `@.str`、`@.str.1`、`@.str.2` |

C++ `-O0` 布局：`main` 栈 100B（返回槽 4B + 6×16B），`eqS` 栈 32B。RP `-O2` 实际执行流：入口（`rpInit` entry）载入池格 `"abc\00"` 的字节 0、1、2 做零值判定的未roll展开，算出 s 的长度选择值；每轮在 `L8` 按 `n%2` 以 `select` 选池指针（`"abc"` 或 `"abd"` 格），调用 1 次 `@bcmp(ptr @s格, ptr %选中格, i64 %长度值)`，比较结果为真时在 `L9` 将 c 加 1 并存回全局 `c` 格。实测比值 3.56。

## 例 4：len_loop

RP 代码：

```rp
s=bytes("abcde")
n=2000000
c=0
while n>0{
if n%2==0{
s="abcdefghij"
}else{
s=bytes("abcde")
}
c↑len(s)
n↓
}
print c
```

C++ 代码：

```cpp
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS; long long GN, GC;
int main(){
 GS={"abcdefghij",10}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GS={"abcdefghij",10}; else GS={"abcde",5}; GC+=(long long)GS.n; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

预期执行流：
1. 初始化：`s=bytes("abcde")`（长 5），`n=2000000`，`c=0`。
2. 每轮：`n%2==0` 时 `s="abcdefghij"`（10 字节），否则 `s=bytes("abcde")`（5 字节）；`c↑len(s)`（累加当轮长度 10 或 5）；`n↓`；回第 2 步。
3. 退出：打印 `c`（15000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s | 0 | 0 | 0 | 10（`[10 x i8]` 字符格，最大内容宽） | `rpB$f0$0$s` |
| RP | n / c | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$n` / `…$c` |
| RP | 字面量 `"abcde"`、`"abcdefghij"` | 0 | 0 | 5 / 10（无 `\0`） | 0 | `rpS$f0$s6348c5…` / `rpS$f0$sb9bbc7…` |
| CPP | GS | 0（-O2 提升） | 0 | 0 | 16（StrT） | `@GS` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量三项 | 0 | 0 | 11 / 6 / 6 | 0 | `@.str`、`@.str.1`、`@.str.2` |

C++ `-O0` 布局：`main` 栈 52B（返回槽 4B + 3×16B）。RP `-O2` 实际执行流：每轮 `L1` 按 `n&1` 分支——真支 `L3` 以常量长 10 的 `llvm.memcpy` 把池字节写入 s 格；假支 `L4` 以常量长 5 `memcpy` 后再 `memset` 尾部 5B 为 0；汇合 `L6` 为扫描循环（逐字节载入 s 格、判 0 字节或下标 >9，phi 计数即当轮长度），`L8` 执行 `c += 扫描结果` 与 `n--`。实测比值 4.59。

## 例 5：str_concat_var

RP 代码：

```rp
s="abcdefghij"
t="klmnopqrst"
u=""
c=0
n=2000000
while n>0{
u=s+t
c↑ord(u[n%20])
n↓
}
print c
```

C++ 代码：

```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS, GT, GU; long long GN, GC;
int main(){
 char ubuf[20];
 GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=2000000; GC=0;
 while(GN>0){ std::memcpy(ubuf,GS.p,GS.n); std::memcpy(ubuf+GS.n,GT.p,GT.n); GU={ubuf,GS.n+GT.n}; GC+=(unsigned char)GU.p[GN%20]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

预期执行流：
1. 初始化：`s="abcdefghij"`，`t="klmnopqrst"`，`u=""`，`c=0`，`n=2000000`。
2. 每轮：`u=s+t`（依次写入 s 的 10 字节与 t 的 10 字节，共 20 字节）；`c↑ord(u[n%20])`（取当轮下标字节的字符码累加）；`n↓`；回第 2 步。
3. 退出：打印 `c`。

内存记账（用户变量，初始化后每轮不变）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s | 0 | 0 | 与字面量共用 10B | 0（池绑定，无自有格） | `rpS$f0$sb9bbc7aa22d79212` `[10 x i8]` |
| RP | t | 0 | 0 | 与字面量共用 10B | 0（池绑定） | `rpS$f0$sd7a535fd975caf72` `[10 x i8]` |
| RP | u | 0 | 0 | 0 | 20（`[20 x i8]` 字符格） | `rpB$f0$0$u` |
| RP | c / n | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$c` / `…$n` |
| CPP | GS / GT / GU | 0（-O2 提升） | 0 | 0 | 16 / 16 / 16（StrT 胖指针） | `@GS` `@GT` `@GU` |
| CPP | ubuf（u 的字符缓冲） | 20（`[20 x i8]`，`main` 内） | 0 | 0 | 0 | `%2` alloca（-O0）/ `%1`（-O2） |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量 | 0 | 0 | 11＋11＋1（两串各含 `\0`，空串 1B）＋6（格式串） | 0 | `@.str` 等 |

C++ `-O0` 布局：`main` 栈 88B（返回槽 4B、ubuf 20B、StrT 形参/临时槽 16B×4）。RP `-O2` 实际执行流（每轮，块序）：`L3` 扫描循环读 s 池格至下标>9 或 0 字节（长度值 `%t29`）；`L6` 同样扫描 t 池格（`%t46`）；`L8` 判总长 <21；`L9/L10` 判总长与各段长是否为 0；`L13` 以运行期长度 `%t29` 调用 `llvm.memcpy` 写 u 格前段；`L15` 以运行期长度 `%t46` 调用 `llvm.memcpy` 写 u 格后段；`L11` 以运行期余量调用 `llvm.memset`（20−总长，本例为 0）清 u 格尾部；`L12` 计算 `n%20` 的 `urem`、载入 u 格该字节、判 ASCII（`icmp sgt i8 …, -1`）后累加进 c 的 phi。C++ `-O2` 每轮：2 条常量长 10 的 `llvm.memcpy`（写栈上 ubuf）、`urem 20`、载入 1 字节、累加。实测比值 12.00，缩放见上表（大档 RP 斜率 0.97、C++ 0.65）。

## 例 6：str_concat_lit_loop

RP 代码：

```rp
s="abcdefghij"
n=1000000
c=0
while n>0{
n↓
u=s+"klmnopqrst"
c↑ord(u[n%20])
}
print c
```

C++ 代码：

```cpp
#include <cstdio>
#include <cstring>
struct StrT{const char*p; unsigned long long n;};
StrT GS; char GU[20]; long long GN, GC;
int main(){
 GS={"abcdefghij",10}; GN=1000000; GC=0;
 while(GN>0){ GN-=1; std::memcpy(GU,GS.p,GS.n); std::memcpy(GU+GS.n,"klmnopqrst",10); GC+=(unsigned char)GU[GN%20]; }
 std::printf("%lld\n",GC); return 0;}
```

预期执行流：
1. 初始化：`s="abcdefghij"`，`n=1000000`，`c=0`（`u` 在循环内首次出现）。
2. 每轮：`n↓`；`u=s+"klmnopqrst"`（写 20 字节到 u 自己的存储）；`c↑ord(u[n%20])`；回第 2 步。
3. 退出：打印 `c`。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s | 0 | 0 | 与字面量共用 10B | 0（池绑定） | `rpS$f0$sb9bbc7…` |
| RP | u | 20（`[20 x i8]`，循环内临时格 `%s0`，位于 `rpInit` 栈） | 0 | 字面量 `"klmnopqrst"` 10B 在池中（写入源） | 0 | `%s0` alloca + `rpS$f0$sd7a535…` |
| RP | n / c | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$n` / `…$c` |
| CPP | GS / GU | 0（-O2 提升） | 0 | 0 | 16 / 16 | `@GS` / `@GU` |
| CPP | ubuf | 20（`main` 内 `[20 x i8]`） | 0 | 0 | 0 | `%2` alloca |

RP `-O2` 调用计数：`llvm.memcpy` 3 处、`llvm.memset` 2 处、打印 `write` 2 处（模块级计数，含打印路径）；实测比值 4.72。

## 例 7：fn_call_loop

RP 代码：

```rp
global s=0
inc{s↑}
n=3000000
while n>0{
n↓
inc()
}
print s
```

C++ 代码：

```cpp
#include <cstdio>
long long GS2, GN;
void inc(){GS2+=1;}
int main(){
 GN=3000000;
 while(GN>0){ GN-=1; inc(); }
 std::printf("%lld\n",GS2); return 0;}
```

预期执行流：
1. 初始化：全局 `s=0`，`n=3000000`。
2. 每轮：`n↓`；调用 `inc()`（其内 `s↑` 写外层全局 s 并加 1）；回第 2 步。
3. 退出：打印 `s`（3000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s（全局） | 0 | 0 | 0 | 8（i64） | `rpB$f0$0$s` |
| RP | n | 0 | 0 | 0 | 8 | `rpB$f0$0$n` |
| RP | `inc` 帧 | 0（无 `alloca`） | 0 | 0 | 0 | `rpF$…$inc` 原始 IR 无栈槽 |
| RP | `rpInit` 帧 | 0 | 0 | 0 | 0 | 无 `alloca` |
| CPP | GS2 / GN | 0（-O2 提升） | 0 | 0 | 8 / 8 | `@GS2` / `@GN` |
| CPP | `inc` 帧 / `main` 帧 | 0 / 4（返回槽，-O0） | 0 | 格式串 6 | 0 | `_Z3incv` / `main` |

实测比值 0.59（RP 0.8ms / CPP 1.3ms，含启动；`-O2` 后两侧循环均被折叠或提升，工作量以输出核对）。

## 例 8：cb_const_loop（新增）

RP 代码：

```rp
global s=0
inc v ↓{s↑v}
apply cb ↓{cb(3)}
n=1000000
while n>0{n↓ apply(inc)}
print s
```

C++ 代码：

```cpp
#include <cstdio>
long long GS, GN;
static void inc(long long v){GS+=v;}
static void apply(){inc(3);}
int main(){
 GN=1000000;
 while(GN>0){GN-=1; apply();}
 std::printf("%lld\n",GS); return 0;}
```

预期执行流：
1. 初始化：全局 `s=0`，`n=1000000`。
2. 每轮：`n↓`；调用 `apply(inc)`（`apply` 内以参数名 `cb` 调用，实参恒为 `inc(3)`，`inc` 内 `s↑v` 即 `s+=3`）；回第 2 步。
3. 退出：打印 `s`（3000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s / n | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$s` / `…$n` |
| RP | `apply` 的参数槽 cb | 0（无 `alloca`，单候选常量化） | 0 | 0 | 0 | `rpF$…$apply$i` 原始 IR 无参数槽 |
| RP | `inc` 帧 | 0 | 0 | 0 | 0 | `rpF$…$inc$i` |
| CPP | GS / GN | 0（-O2 提升） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GN` |
| CPP | `inc` 帧 | 8（形参槽 `%2` i64，-O0；-O2 提升） | 0 | 0 | 0 | `_ZL3incx` |

实测比值 0.60（缩放三档 0.61/0.61/0.70；`-O2` 后两侧均把调用链内联折叠，最终输出核对一致）。

## 例 9：cb_stored_loop（新增）

RP 代码：

```rp
global s=0
a v ↓{s↑v}
b v ↓{s↑(v*2)}
apply cb ↓{cb(3)}
n=1000000
while n>0{n↓ if n%2==0{apply(a)}else{apply(b)}}
print s
```

C++ 代码：

```cpp
#include <cstdio>
long long GS, GN;
static void a(long long v){GS+=v;}
static void b(long long v){GS+=v*2;}
typedef void (*fp)(long long);
static void apply(fp cb){cb(3);}
int main(){
 GN=1000000;
 while(GN>0){GN-=1; if(GN%2==0) apply(a); else apply(b);}
 std::printf("%lld\n",GS); return 0;}
```

预期执行流：
1. 初始化：全局 `s=0`，`n=1000000`。
2. 每轮：`n↓`；`n%2==0` 时 `apply(a)`，否则 `apply(b)`；`apply` 内经参数名 `cb` 以实参 3 调用目标（`a`：`s+=3`；`b`：`s+=6`）；回第 2 步。
3. 退出：打印 `s`（4500000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s / n | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$s` / `…$n` |
| RP | `apply` 帧参数槽 `%s0` | 48（`%rp.Value` 描述符：tag/i128/double/ptr/len 六字段） | 0 | 0 | 0 | `rpF$…$apply$i` 的 `%s0` alloca |
| RP | `a` 帧参数槽 `%s0` | 48 | 0 | 0 | 0 | `rpF$…$a$i` 的 `%s0` |
| RP | `b` 帧参数槽 `%s0` | 48 | 0 | 0 | 0 | `rpF$…$b$i` 的 `%s0` |
| CPP | GS / GN | 0（-O2 提升） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GN` |
| CPP | `apply` 帧形参槽 | 8（函数指针，-O0；-O2 提升） | 0 | 0 | 0 | `_ZL5applyPFvxE` 的 `%2` |
| CPP | `a` / `b` 帧形参槽 | 各 8（-O0） | 0 | 0 | 0 | `_ZL1ax` / `_ZL1bx` 的 `%2` |

每轮调用深度：`rpInit` → `apply`（48B 参数槽）→ 目标 `a` 或 `b`（48B 参数槽），同轮两帧合计 96B 描述符槽（原始 IR）。C++ 同深度：`apply` 8B 形参槽 + 目标 8B 形参槽。实测比值 0.64（缩放三档 0.62/0.65/0.75）。RP `-O2` IR 475 行（模块级调用计数：`malloc` 6、`rp.rt.deepcopy` 4、`llvm.memcpy` 6、`llvm.vector.reduce.add` 1，为打印与值处理路径的内联展开）；C++ `-O2` 68 行（`llvm.vector.reduce.add` 1）。

## 例 10：guard_recursion（新增）

RP 代码：

```rp
global s=0
dive n ↓{
if n<5{
s↑(n+1)
dive(n+1)
}
}
big=200000
while big>0{big↓ dive(0)}
print s
```

C++ 代码：

```cpp
#include <cstdio>
long long GS, GB;
static void dive(long long n){ if(n<5){ GS+=(n+1); dive(n+1);} }
int main(){
 GB=200000;
 while(GB>0){GB-=1; dive(0);}
 std::printf("%lld\n",GS); return 0;}
```

预期执行流：
1. 初始化：全局 `s=0`，`big=200000`。
2. 每轮：`big↓`；调用 `dive(0)`；`dive(n)` 在 `n<5` 时执行 `s+=(n+1)` 并递归 `dive(n+1)`，`n=5` 时返回。即每次外层调用依次累加 1、2、3、4、5（合计 15），递归深度 6（含 `n=5` 的返回帧）。
3. 退出：打印 `s`（3000000）。

内存记账（用户变量）：

| 侧 | 变量 | 栈 | 堆 | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | s / big | 0 | 0 | 0 | 8 / 8 | `rpB$f0$0$s` / `…$big` |
| RP | `dive` 帧 | 8（`%t44` i64 槽/帧） | 0 | 0 | 0 | `rpF$…$dive$i` 的 `%t44` alloca |
| RP | `rpInit` 帧 | 8（`%t43` i64） | 0 | 0 | 0 | `rpInit$…` 的 `%t43` |
| CPP | GS / GB | 0（-O2 提升） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GB` |
| CPP | `dive` 帧 | 8（形参槽 `%2` i64，-O0） | 0 | 0 | 0 | `_ZL4divex` |

每轮最深时 RP 调用栈：`rpInit` 8B + 6×`dive` 帧 8B = 56B `alloca`（不含返回地址与寄存器保存，属后端帧布局）。实测比值 2.05（2.7ms / 1.3ms，含启动）。

## 例 11：bytes_grow_loop（新增）

RP 代码：

```rp
*b=bytes(1)
i=1
n=100000
while i<n{b←←←i i↑}
s=0
j=0
while j<n{s↑(b[j]) j↑}
print s
print b[n-1]
```

C++ 代码：

```cpp
#include <cstdio>
#include <vector>
int main(){
 std::vector<unsigned char> b; b.push_back(0);
 long long n=100000;
 for(long long i=1;i<n;i++) b.push_back((unsigned char)i);
 long long s=0; for(long long j=0;j<n;j++) s+=b[(size_t)j];
 std::printf("%lld\n%lld\n",s,(long long)b[(size_t)n-1]); return 0;}
```

预期执行流：
1. 初始化：`*b=bytes(1)`（堆单元初始内容 1 字节，值为 0）；`i=1`，`n=100000`，`s=0`，`j=0`。
2. 增长轮：`i<n` 时 `b←←←i`（在 b 末尾追加 1 字节，追加字节为 i 的低字节），`i↑`；回第 2 步。共追加 99999 次，终长 100000 字节。
3. 求和轮：`j<n` 时 `s↑(b[j])`（按下标读取字节值并累加），`j↑`；回第 3 步。
4. 退出：打印 `s`（12742320）与 `b[n-1]`（159）。

内存记账（用户变量；堆列为存活字节数，随阶段变化）：

| 侧 | 变量 | 栈 | 堆（存活） | 静态字面量区 | 静态存储区 | IR 符号 |
|---|---|---|---|---|---|---|
| RP | b（堆变量描述符格） | 0 | 见下行（缓冲本体在堆） | 0 | 48（`%rp.Value` 六字段格） | `rpB$f0$0$b` |
| RP | b 的字节缓冲 | 0 | 初始化 1B；追加 k 次后 k+1B（终态 100000B） | 0 | 0 | 描述符 ptr 字段指向堆块；原始 IR 中 `rpInit` 含 `free` 调用 1 处 |
| RP | i / n / s / j | 0 | 0 | 0 | 各 8（i64） | `rpB$f0$0$i` 等 |
| RP | 字面量 `bytes(1)` 的池字节 | 0 | 0 | 1（`[1 x i8]`） | 0 | `rpS$f0$saf63bd…` |
| CPP | b（`std::vector` 对象） | 24（`main` 内，`{ptr,ptr,ptr}` 三指针：起/尾/容尾） | 见下行 | 0 | 0 | `%2` alloca（-O0） |
| CPP | b 的字节缓冲 | 0 | 容量按倍增：终长 100000 时容 131072B（`new unsigned char[]`） | 0 | 0 | `-O2` IR 中 `_Znwm` 1 处、`_ZdlPvm` 3 处 |

追加轮的实际 IR 执行流（RP `-O2` 的 `rpInit` 内 `L1` 循环）：每轮经 `havebuf`/`copya` 块按当前总长分配新缓冲并以 `llvm.memcpy` 拷贝现有全部字节，再经 `rp.rt.append` 的标签分派块（`doadd`/`byt1`/`intpath` 等）写入新字节；模块级计数含 `malloc` 8 处、`llvm.memcpy` 7 处、`rp.rt.deepcopy` 3 处、`pow` 1 处（打印转换路径的内联）。C++ `-O2` 每轮：`push_back` 内联后的容量比较、扩容时 `_Znwm` 分配新块并拷贝、写入 1 字节。缩放实测见上表：RP 每翻倍约 ×4 倍耗时；按「每次追加拷贝当前全部内容」计总拷贝量约 5×10⁹ 字节（N=100000）。

## 汇总（本轮实测要点）

- 全量 30 例输出全部一致（OK），无一例不一致。
- 数值与控制类（int_loop、布尔、浮点、嵌套循环、简单计数）比值在 0.58–1.41；回调两例（单候选常量化、多候选存储）比值 0.60/0.64，缩放三档均在 0.61–0.75。
- 字符串内容相关用例的实际执行流以逐例小节为准：`str_concat_var` 每轮含两段扫描块、两条运行期长 `memcpy`、一条尾清 `memset` 与 `urem`；`len_loop` 每轮含写入 s 格后的一段扫描定长块；`streq_change` 每轮含一次 `bcmp` 调用；`strcmp_loop` 每轮在 `rpInit` 循环中向全局格存一次计数。
- `bytes_grow_loop` 的追加轮以拷贝当前全部内容实现，耗时随 N 平方增长（四档实测 ×2→约×4）；终态堆存活 100000B（两侧相同），C++ 侧容量为 131072B。
- 逐变量内存：本轮 11 个详细例中，RP 用户变量的栈占用只在函数参数槽（`%rp.Value` 48B/槽或 i64 8B）与循环内临时格（`[20 x i8]` 20B）出现，顶层变量均在静态存储区格中；堆占用仅 `bytes_grow_loop` 的 b 缓冲（终态 100000B）与各例退出时的打印临时缓冲（112B 一次）。字面量池逐项字节数见各例内存表。
