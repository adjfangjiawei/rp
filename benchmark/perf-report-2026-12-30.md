# 运行期性能、IR 与内存记账报告（2026-12-30）

口径：`benchmark/perf_compare.py --opt O0`（30 例，取 5 次最小墙钟，毫秒含进程启动），RP 与等价 C++ 均不开启后端优化（`-O0`）；两侧输出逐字节一致才计入（下表全 OK）。字符串用例输出依赖每轮内容字节的累加校验和，写入不可被删除；`-O0` 下后端不做闭式折叠与内联消除，循环与调用均实际执行。内存记账由 `benchmark/ir_compare.py` 从实际 IR 提取：RP 前端原始 IR 的全局格/字面量池/函数 `alloca`/`malloc` 调用点，C++ 以 `-O0` IR 的全局与 `alloca` 记布局与调用。RP 顶层程序逻辑在 `rpInit$prog$…` 函数中执行（全局构造），`main` 为空壳。

约定：内存表四列 = 栈 / 堆 / 静态字面量区 / 静态存储区（字节）。RP 输出语句在退出阶段另有打印临时缓冲（整型打印的 112B `malloc`，退出时一次，非用户变量），不计入用户变量行。

## 全量计时（rp/cpp，>1 为 RP 慢；两侧均 `-O0`，不开启后端优化）

| case | rp(ms) | cpp(ms) | rp/cpp | var/rp | 输出 |
|---|---|---|---|---|---|
| int_loop | 14.1 | 37.9 | 0.37 | 20.38 | 14999995 OK |
| dyn_overwrite | 26.4 | 42.6 | 0.62 | 5.84 | 5000000/string OK |
| str_repeat_temp | 5.4 | 14.0 | 0.39 | - | 97500000 OK |
| nested_loop | 11.9 | 13.0 | 0.92 | - | 9757814062500 OK |
| fn_call_loop | 5.9 | 5.9 | 1.00 | 10.17 | 3000000 OK |
| fn_two_calls | 4.4 | 5.2 | 0.85 | 13.20 | 3000000 OK |
| fn_nested | 7.0 | 8.5 | 0.82 | 9.08 | 3000000 OK |
| fn_inner_loop | 3.8 | 4.4 | 0.86 | 10.04 | 2000000 OK |
| len_loop | 44.5 | 18.0 | 2.48 | 1.16 | 15000000 OK |
| streq_change | 31.5 | 29.8 | 1.06 | 2.44 | 1000000 OK |
| float_cmp_loop | 7.0 | 6.0 | 1.17 | - | 1999999 OK |
| bool_loop | 6.2 | 4.4 | 1.41 | - | 1000000 OK |
| float_loop | 3.1 | 3.6 | 0.88 | - | 1500000.0/250000.0 OK |
| strcmp_loop | 57.0 | 15.9 | 3.57 | - | 3000000 OK |
| simple_count | 9.3 | 8.7 | 1.07 | 23.20 | 5000000 OK |
| str_concat_var | 109.5 | 26.1 | 4.19 | - | 213000000 OK |
| var_div_loop | 53.9 | 46.3 | 1.16 | - | 854342212929 OK |
| str_index_loop | 50.7 | 17.1 | 2.97 | 0.55 | 203000000 OK |
| fn_arg_loop | 5.9 | 18.2 | 0.33 | 9.92 | 5999995 OK |
| float_arith_loop | 7.7 | 10.6 | 0.72 | - | 500002.0 OK |
| bytes_write_loop | 4.6 | 16.0 | 0.29 | - | 127498826 OK |
| str_concat_lit_loop | 32.6 | 10.4 | 3.14 | - | 106500000 OK |
| str_nested_repeat_loop | 5.6 | 14.2 | 0.40 | - | 97666667 OK |
| str_selfrepeat_loop | 5.4 | 16.0 | 0.34 | - | 97500000 OK |
| str_concat_chain_loop | 79.5 | 15.3 | 5.19 | - | 104833310 OK |
| bool_ops_loop | 7.0 | 5.1 | 1.38 | - | 1000000 OK |
| cb_const_loop（新增） | 3.4 | 4.4 | 0.76 | - | 3000000 OK |
| cb_stored_loop（新增） | 515.3 | 10.7 | 48.19 | - | 4500000 OK |
| guard_recursion（新增） | 3.7 | 3.4 | 1.10 | - | 3000000 OK |
| bytes_grow_loop（新增） | 5912.9 | 3.3 | 1808.19 | - | 12742320/159 OK |

新增用例说明：`cb_const_loop`（函数值单候选回调）、`cb_stored_loop`（多候选存储间接回调）、`guard_recursion`（守卫界递归）、`bytes_grow_loop`（堆 bytes 逐次追加增长）本轮加入 `perf_compare.py`，两侧输出均逐字节一致。

## 缩放（`scale_runtime.py --opt O0`，N ×4 三档，输出全对）

| case | N=250k rp/cpp | N=1M rp/cpp | N=4M rp/cpp |
|---|---|---|---|
| str_repeat_temp | 0.45 | 0.39 | 0.37 |
| str_concat_var | 3.24 | 3.89 | 4.26 |
| str_concat_lit_loop | 2.40 | 3.10 | 3.40 |
| str_nested_repeat_loop | 0.45 | 0.40 | 0.39 |
| str_selfrepeat_loop | 0.40 | 0.34 | 0.32 |
| str_concat_chain_loop | 4.25 | 5.26 | 5.55 |
| bytes_write_loop | 0.33 | 0.31 | 0.27 |
| cb_const_loop（新增） | 0.69 | 0.79 | 0.83 |
| cb_stored_loop（新增） | 35.65 | 47.34 | 53.16 |

拼接族最高档局部斜率（N 由 1M 到 4M 的对数斜率）RP 为 0.99、C++ 为 0.92–0.95：两侧均随 N 近线性增长，比值随规模小幅上升。`cb_stored_loop` 三档比值 35.65→47.34→53.16，RP 斜率 0.99–1.00、C++ 0.79–0.92，差距主体是每轮恒定的存储间接调用开销。

`bytes_grow_loop` 单独缩放（`-O0`，min3，N×2 四档；两侧输出一致）：

| N | 12500 | 25000 | 50000 | 100000 |
|---|---|---|---|---|
| rp(ms) | 72.3 | 292.8 | 1194.3 | 5641.3 |
| cpp(ms) | 1.5 | 1.8 | 2.3 | 3.5 |
| rp/cpp | 47.06 | 166.71 | 524.58 | 1631.49 |
| 输出首行 | 1589086 | 3180108 | 6367960 | 12742320 |

N 每翻倍 RP 耗时约 ×4.05、×4.08、×4.72。以每次追加拷贝当前全部内容计，总拷贝字节 = 1+2+…+N ≈ N²/2，N=100000 时约 5×10⁹ 字节，与耗时量级一致（下文该例实际执行流逐项核对）。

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
| CPP | GN | 0（全局） | 0 | 0 | 8 | `@GN` |
| CPP | GS | 0（全局） | 0 | 0 | 8 | `@GS` |
| CPP | 字面量 `"%lld\n"` | 0 | 0 | 6 | 0 | `@.str` |

RP 字面量池（用户）：无。RP 运行时常量（原始 IR）：25 项共 122B。RP `rpInit` 栈：`alloca` 0。实测比值 0.37。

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
| CPP | GS | 0（全局） | 0 | 0 | 16（StrT=`{ptr,i64}`） | `@GS` |
| CPP | GT | 0（全局） | 0 | 0 | 16 | `@GT` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量 `"abc"`、`"%lld\n"` | 0 | 0 | 4 / 6 | 0 | `@.str` / `@.str.1`（均含 `\0`） |

C++ `-O0` 布局：`main` 栈 `alloca` 共 68B（返回槽 4B + 4 个 StrT 形参/临时槽 16B×4），`eqS` 栈 32B（2×16B 形参槽）。`-O0` 下两侧均实际执行循环：RP 每轮比较 s 与 t 的 3 字节内容后 c 加 1 并存回全局 c 格、计数存回全局 n 格；C++ 每轮经 `eqS` 比较两份内容（长度等且字节等）后累加。实测比值 3.57（57.0ms / 15.9ms）。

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
| CPP | GS / GT | 0（全局） | 0 | 0 | 16 / 16（StrT） | `@GS` / `@GT` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量三项 | 0 | 0 | 4×2＋6 | 0 | `@.str`、`@.str.1`、`@.str.2` |

C++ `-O0` 布局：`main` 栈 100B（返回槽 4B + 6×16B），`eqS` 栈 32B。RP 每轮按 `n%2` 选取 t 的当轮内容后与 s 比较（3 字节），为真时 c 加 1 并存回全局 c 格。实测比值 1.06。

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
| CPP | GS | 0（全局） | 0 | 0 | 16（StrT） | `@GS` |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量三项 | 0 | 0 | 11 / 6 / 6 | 0 | `@.str`、`@.str.1`、`@.str.2` |

C++ `-O0` 布局：`main` 栈 52B（返回槽 4B + 3×16B）。RP 每轮向 s 格写入当轮内容（10 字节或 5 字节），随后按 s 的当前内容求长度并累加进 c；C++ 每轮以 StrT 指针/长度覆写 GS 后直接读长度字段累加。实测比值 2.48。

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
| CPP | GS / GT / GU | 0（全局） | 0 | 0 | 16 / 16 / 16（StrT 胖指针） | `@GS` `@GT` `@GU` |
| CPP | ubuf（u 的字符缓冲） | 20（`[20 x i8]`，`main` 内） | 0 | 0 | 0 | `%2` alloca（-O0） |
| CPP | GN / GC | 0 | 0 | 0 | 8 / 8 | `@GN` / `@GC` |
| CPP | 字面量 | 0 | 0 | 11＋11＋1（两串各含 `\0`，空串 1B）＋6（格式串） | 0 | `@.str` 等 |

C++ `-O0` 布局：`main` 栈 88B（返回槽 4B、ubuf 20B、StrT 形参/临时槽 16B×4）。RP 每轮先求 s、t 两段的长度（扫描各自字符格至 0 字节或格宽上限），再以运行期长度写入 u 格的前段与后段并清尾，最后取 `u[n%20]` 累加；C++ 每轮以常量长度 10 调用两次 `memcpy` 写栈上 ubuf，再取 `ubuf[n%20]` 累加。实测比值 4.19，缩放见上表（最高档 RP 斜率 0.99、C++ 0.92）。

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
| CPP | GS / GU | 0（全局） | 0 | 0 | 16 / 16 | `@GS` / `@GU` |
| CPP | ubuf | 20（`main` 内 `[20 x i8]`） | 0 | 0 | 0 | `%2` alloca |

RP 每轮求两段长度后以运行期长度写入 u 的临时格并取 `u[n%20]` 累加；C++ 每轮以常量长度写栈上 ubuf 后取字节累加。实测比值 3.14。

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
| CPP | GS2 / GN | 0（全局） | 0 | 0 | 8 / 8 | `@GS2` / `@GN` |
| CPP | `inc` 帧 / `main` 帧 | 0 / 4（返回槽，-O0） | 0 | 格式串 6 | 0 | `_Z3incv` / `main` |

实测比值 1.00（两侧均实际执行 3000000 次函数调用；`-O0` 下不内联）。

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
| CPP | GS / GN | 0（全局） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GN` |
| CPP | `inc` 帧 | 8（形参槽 `%2` i64，-O0） | 0 | 0 | 0 | `_ZL3incx` |

实测比值 0.76（缩放三档 0.69/0.79/0.83；两侧均实际执行调用链）。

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
| CPP | GS / GN | 0（全局） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GN` |
| CPP | `apply` 帧形参槽 | 8（函数指针，-O0） | 0 | 0 | 0 | `_ZL5applyPFvxE` 的 `%2` |
| CPP | `a` / `b` 帧形参槽 | 各 8（-O0） | 0 | 0 | 0 | `_ZL1ax` / `_ZL1bx` 的 `%2` |

每轮调用深度：`rpInit` → `apply`（48B 参数槽）→ 目标 `a` 或 `b`（48B 参数槽），同轮两帧合计 96B 描述符槽（原始 IR）。C++ 同深度：`apply` 8B 函数指针形参槽 + 目标 8B i64 形参槽。原始 IR 函数级计数：`apply`、`a`、`b` 各有一处 `rp.rt.deepcopy` 调用点与一处 `free` 调用点，`rpInit` 静态含两处 `apply` 调用（两分支）；`-O0` 下该存储间接调用路径每轮实际执行，不做去虚拟化与内联消除。实测比值 48.19（缩放三档 35.65/47.34/53.16）。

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
| CPP | GS / GB | 0（全局） | 0 | 格式串 6 | 8 / 8 | `@GS` / `@GB` |
| CPP | `dive` 帧 | 8（形参槽 `%2` i64，-O0） | 0 | 0 | 0 | `_ZL4divex` |

每轮最深时 RP 调用栈：`rpInit` 8B + 6×`dive` 帧 8B = 56B `alloca`（不含返回地址与寄存器保存，属后端帧布局）。实测比值 1.10（3.7ms / 3.4ms）。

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
| CPP | b 的字节缓冲 | 0 | 容量按倍增：终长 100000 时容 131072B（`new unsigned char[]`） | 0 | 0 | 扩容分配与释放随倍增发生（-O0 非内联路径） |

追加轮的执行（`-O0`）：每轮经运行时追加路径按当前总长分配新缓冲并拷贝现有全部字节后写入新字节，求和轮再逐字节读取累加；C++ 每轮经 `vector::push_back` 的非内联路径检查容量、必要时分配新块并拷贝、写入 1 字节。缩放实测见上表：RP 每翻倍约 ×4 倍耗时（四档 ×4.05/×4.08/×4.72）；按「每次追加拷贝当前全部内容」计总拷贝量约 5×10⁹ 字节（N=100000）。

## 汇总（本轮实测要点）

- 全量 30 例输出全部一致（OK），无一例不一致。
- 数值与控制类比值多在 0.29–1.41：`int_loop` 0.37、`fn_arg_loop` 0.33、`bytes_write_loop` 0.29、`float_arith_loop` 0.72 等低于 1，布尔两例 1.38/1.41 与 `float_cmp_loop` 1.17 略高；函数直调类 0.82–1.00。`guard_recursion` 1.10。
- 回调分化：单候选常量化 `cb_const_loop` 比值 0.76（缩放三档 0.69/0.79/0.83，原始 IR 中 `inc`/`apply` 无参数槽、函数内无调用点）；存储多候选 `cb_stored_loop` 比值 48.19（缩放三档 35.65/47.34/53.16，原始 IR 中 `apply`/`a`/`b` 各有 48B 参数槽与深拷贝/释放调用点，`-O0` 下每轮实际执行存储间接调用路径）。
- 字符串内容相关用例（`-O0`）：`streq_change` 1.06、`len_loop` 2.48、`str_index_loop` 2.97、`str_concat_lit_loop` 3.14、`strcmp_loop` 3.57、`str_concat_var` 4.19、`str_concat_chain_loop` 5.19；拼接族缩放最高档 RP 斜率约 0.99、C++ 约 0.92–0.95，两侧均近线性，比值随规模小幅上升，差距主体为每轮恒定开销之比。
- `bytes_grow_loop` 的追加轮以拷贝当前全部内容实现，耗时随 N 平方增长（`-O0` 四档缩放每翻倍约 ×4.0–4.7）；全量表 N=100000 比值 1808.19。终态堆存活 100000B（两侧相同），C++ 侧容量为 131072B。
- 逐变量内存：本轮 11 个详细例中，RP 用户变量的栈占用只在函数参数槽（`%rp.Value` 48B/槽或 i64 8B）与循环内临时格（`[20 x i8]` 20B）出现，顶层变量均在静态存储区格中；堆占用仅 `bytes_grow_loop` 的 b 缓冲（终态 100000B）与各例退出时的打印临时缓冲（112B 一次）。字面量池逐项字节数见各例内存表。
