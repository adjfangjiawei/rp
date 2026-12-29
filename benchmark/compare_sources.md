# perf_compare 对照代码全量导出（与 benchmark/perf_compare.py 的 CASES 逐字一致）

生成方式：直接从 `CASES` 字典导出，未经人工转抄。每例三段：RP（实际被编译运行的 .rp）、
C++ 静态型（编译运行的 prog.cpp）、C++ variant 型（动态型对照，无则注明）。
编译口径：RP 用 `rpc -O2 --no-link-stdlib`；C++ 用 `clang++ -O2`（CXX 可覆盖）。

## 对照口径

- 静态型 C++ = 纯标量局部变量 + 全局量，编译器可证明的下界；不加任何易变沉淀/屏障，最终输出为唯一可观察点，两侧均可任意折叠。注意语言层差异：C++ 局部量在语义上只是值名、中间值不可观察；RP 顶层变量是格子（单元），语义上是长存的存储位置（地址可取、别的函数可读写、类型可覆写），每步写入可观察。静态列是下界参照，不是存储语义等价物；存储等价物是 variant 列。
- variant 型 = 外部链接全局 `std::variant<long long,StrT>`，`get<>` 类型检查即动态分派成本，与 RP 格子+标签分派同构。
- 字符串一律不用 std::string。RP 字符串是不可变 (ptr,len) 值：字面量指向只读存储、赋值零拷贝、拼接/重复新建分配、覆写旧串不释放。C++ 等价物用同布局胖指针 `struct StrT{const char*p; unsigned long long n;}` 手工 malloc/memcpy 逐项镜像（见 str_repeat_temp / str_concat_var / len_loop / streq_change / strcmp_loop）。
- RP 侧一律用语言惯用法书写：`n↓` 自减、`s↑` 自增、`s↑(n%7)` 带括号（箭头优先级高于 % 与 *，不带括号的 s↑n%7 是 (s↑n)%7）、字面量 `"ab"↑3` 重复、拼接覆写临时值（`u=s+t`）。
- 字符串构建用例（str_repeat_temp / str_concat_var）的输出是每轮内容字节校验和（`ord(s[n%8])` / `ord(u[n%20])`），使每轮分配不可被任一侧死分配消除空转；两侧均堆分配、旧缓冲不释放。
- 此前与 std::string 的对照（len_loop 0.09x、streq_change 0.09x 等）已作废。

## 已知不对称（如实标注）

1. `bool_loop`：存储语义不对称（见上）。C++ 局部量中间值不可观察，编译器把奇偶环向量化了约 32 倍；RP 格子每步写语义上可观察，不得批量抹除。差距量的是存储语义差，不是 bool 判定开销（两侧判定都是一次取标签比较）。
2. fn 系列、`simple_count`、`nested_loop`、`dyn_overwrite`：两侧在 -O2 下均被编译器大幅折叠（RP 1ms 级数 ≈ 启动开销），比值仅作参考，真实长循环以 int_loop、float_loop、str_repeat_temp、str_concat_var 为准。

## int_loop

### RP
```rp
n=5000000
s=0
while n>0{
n↓
s↑(n%7)
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 long long n=5000000,s=0;
 while(n>0){ n-=1; s+=(n%7); }
 std::printf("%lld\n",s); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GN, GS;
int main(){
 GN=5000000LL; GS=0LL;
 while(std::get<long long>(GN)>0){ GN=std::get<long long>(GN)-1; GS=std::get<long long>(GS)+(std::get<long long>(GN)%7); }
 std::printf("%lld\n",std::get<long long>(GS)); return 0;}
```

## dyn_overwrite

### RP
```rp
n=5000000
a=1
s=0
while n>0{
n↓
if n%2==0{
a="hello"
}else{
a=1
}
s↑
}
print s
print type(a)
```

### C++ 静态型
```cpp
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
int main(){
 long long n=5000000,s=0; StrT a={"1",1};
 while(n>0){ n-=1; if(n%2==0) a={"hello",5}; else a={"1",1}; s+=1; }
 std::printf("%lld\nstring\n",s); (void)a; return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GA;
int main(){
 long long n=5000000,s=0; GA=1LL;
 while(n>0){ n-=1; if(n%2==0) GA=StrT{"hello",5}; else GA=1LL; s+=1; }
 std::printf("%lld\n%s\n",s,std::holds_alternative<StrT>(GA)?"string":"int-64"); return 0;}
```

## str_repeat_temp

### RP
```rp
s="?"
c=0
n=1000000
while n>0{
s="ab"↑3
c↑ord(s[n%8])
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstring>
#include <cstdlib>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
int main(){
 StrT s={"?",1}; long long n=1000000,c=0;
 while(n>0){ char*buf=(char*)std::malloc(8); for(int k=0;k<4;k++) std::memcpy(buf+2*k,"ab",2); s={buf,8}; c+=(unsigned char)s.p[n%8]; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
（无）

## nested_loop

### RP
```rp
n=2500
i=0
s=0
while i<n{
j=0
while j<n{
s↑(i*j)
j↑
}
i↑
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 long long n=2500,s=0;
 for(long long i=0;i<n;i++) for(long long j=0;j<n;j++) s+=i*j;
 std::printf("%lld\n",s); return 0;}
```

### C++ variant 型
（无）

## fn_call_loop

### RP
```rp
s=0
inc{s↑}
n=3000000
while n>0{
n↓
inc()
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GS2;
void inc(){GS2+=1;}
int main(){
 long long n=3000000;
 while(n>0){ n-=1; inc(); }
 std::printf("%lld\n",GS2); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GI;
void inc(){GI=std::get<long long>(GI)+1;}
int main(){
 GI=0LL; long long n=3000000;
 while(n>0){ n-=1; inc(); }
 std::printf("%lld\n",std::get<long long>(GI)); return 0;}
```

## fn_two_calls

### RP
```rp
s=0
inc{s↑}
n=1500000
while n>0{
n↓
inc()
inc()
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GS2;
void inc(){GS2+=1;}
int main(){
 long long n=1500000;
 while(n>0){ n-=1; inc(); inc(); }
 std::printf("%lld\n",GS2); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GI;
void inc(){GI=std::get<long long>(GI)+1;}
int main(){
 GI=0LL; long long n=1500000;
 while(n>0){ n-=1; inc(); inc(); }
 std::printf("%lld\n",std::get<long long>(GI)); return 0;}
```

## fn_nested

### RP
```rp
s=0
inc{s↑}
wrap{inc()}
n=3000000
while n>0{
n↓
wrap()
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GS2;
void inc(){GS2+=1;}
void wrap(){inc();}
int main(){
 long long n=3000000;
 while(n>0){ n-=1; wrap(); }
 std::printf("%lld\n",GS2); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GI;
void inc(){GI=std::get<long long>(GI)+1;}
void wrap(){inc();}
int main(){
 GI=0LL; long long n=3000000;
 while(n>0){ n-=1; wrap(); }
 std::printf("%lld\n",std::get<long long>(GI)); return 0;}
```

## fn_inner_loop

### RP
```rp
s=0
work{global extern s
n=2000000
s=0
while n>0{
n↓
s↑
}}
work()
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GS2;
void work(){ long long n=2000000; GS2=0; while(n>0){ n-=1; GS2+=1; } }
int main(){
 work();
 std::printf("%lld\n",GS2); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GI;
void work(){ long long n=2000000; GI=0LL; while(n>0){ n-=1; GI=std::get<long long>(GI)+1; } }
int main(){
 work();
 std::printf("%lld\n",std::get<long long>(GI)); return 0;}
```

## len_loop

### RP
```rp
s="abcdefghij"
n=2000000
c=0
while n>0{
if n%2==0{
s="abcdefghij"
}else{
s="abcde"
}
c↑len(s)
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
int main(){
 StrT s={"abcdefghij",10}; long long n=2000000,c=0;
 while(n>0){ if(n%2==0) s={"abcdefghij",10}; else s={"abcde",5}; c+=(long long)s.n; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GS4;
int main(){
 GS4=StrT{"abcdefghij",10}; long long n=2000000,c=0;
 while(n>0){ if(n%2==0) GS4=StrT{"abcdefghij",10}; else GS4=StrT{"abcde",5}; c+=(long long)std::get<StrT>(GS4).n; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

## streq_change

### RP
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

### C++ 静态型
```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}
int main(){
 StrT s={"abc",3},t={"abc",3}; long long n=2000000,c=0;
 while(n>0){ if(n%2==0) t={"abc",3}; else t={"abd",3}; if(eqS(s,t)) c+=1; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}
std::variant<long long,StrT> GS5, GT5;
int main(){
 GS5=StrT{"abc",3}; GT5=StrT{"abc",3}; long long n=2000000,c=0;
 while(n>0){ if(n%2==0) GT5=StrT{"abc",3}; else GT5=StrT{"abd",3}; if(eqS(std::get<StrT>(GS5),std::get<StrT>(GT5))) c+=1; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

## float_cmp_loop

### RP
```rp
x=0.0
n=2000000
c=0
while n>0{
x↑0.5
if x<1000000.0{
c↑
}
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 double x=0; long long n=2000000,c=0;
 while(n>0){ x+=0.5; if(x<1000000.0) c+=1; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
（无）

## bool_loop

### RP
```rp
b=true
n=2000000
c=0
while n>0{
if b&&true{
c↑;b=false
}else{
b=true
}
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 bool b=true; long long n=2000000,c=0;
 while(n>0){ if(b&&true){ c+=1; b=false; } else b=true; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
（无）

## float_loop

### RP
```rp
x=0.0
s=0.0
n=1000000
while n>0{
s↑1.5
x↑0.25
n↓
}
print s
print x
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 double x=0,s=0; long long n=1000000;
 while(n>0){ s+=1.5; x+=0.25; n-=1; }
 std::printf("%.1f\n%.1f\n",s,x); return 0;}
```

### C++ variant 型
（无）

## strcmp_loop

### RP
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

### C++ 静态型
```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}
int main(){
 StrT s={"abc",3},t={"abc",3}; long long n=3000000,c=0;
 while(n>0){ if(eqS(s,t)) c+=1; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
（无）

## simple_count

### RP
```rp
n=5000000
s=0
while n>0{
n↓
s↑
}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
int main(){
 long long n=5000000,s=0;
 while(n>0){ n-=1; s+=1; }
 std::printf("%lld\n",s); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GN2, GS3;
int main(){
 GN2=5000000LL; GS3=0LL;
 while(std::get<long long>(GN2)>0){ GN2=std::get<long long>(GN2)-1; GS3=std::get<long long>(GS3)+1; }
 std::printf("%lld\n",std::get<long long>(GS3)); return 0;}
```

## str_concat_var

### RP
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

### C++ 静态型
```cpp
#include <cstring>
#include <cstdlib>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
static StrT catS(StrT a,StrT b){ unsigned long long n=a.n+b.n; char*buf=(char*)std::malloc(n?n:1); std::memcpy(buf,a.p,a.n); std::memcpy(buf+a.n,b.p,b.n); return {buf,n}; }
int main(){
 StrT s={"abcdefghij",10},t={"klmnopqrst",10},u={"",0}; long long n=2000000,c=0;
 while(n>0){ u=catS(s,t); c+=(unsigned char)u.p[n%20]; n-=1; }
 std::printf("%lld\n",c); return 0;}
```

### C++ variant 型
（无）
