# perf_compare 对照代码全量导出（与 benchmark/perf_compare.py 的 CASES 逐字一致）

生成方式：直接从 `CASES` 字典导出，未经人工转抄。每例三段：RP（实际被编译运行的 .rp）、
C++ 静态型（编译运行的 prog.cpp）、C++ variant 型（动态型对照，无则注明）。
编译口径：RP 用 `rpc -O2 --no-link-stdlib`；C++ 用 `clang++ -O2`（CXX 可覆盖）。

## 对照口径

- 存储语义两侧对齐：RP 顶层变量是格子（单元），C++ 静态型一律写文件级全局（外部链接）承载同等存储；类型静态已知走纯标量。禁止用 main 局部量冒充格子——局部量中间值不可观察、允许编译器任意变换，与格子语义不等价。只有函数内局部变量才用局部量（如 fn_inner_loop 的 work 内 n）。
- variant 型 = 外部链接全局 `std::variant<long long,StrT>`，`get<>` 类型检查即动态分派成本，与 RP 格子+标签分派同构。
- 两侧均不设易变沉淀/内存屏障，最终输出为唯一可观察点，编译器可自由折叠。
- 字符串一律不用 std::string。RP 字符串是不可变 (ptr,len) 值：字面量指向只读存储、赋值零拷贝、拼接/重复新建分配；同一格覆写时，旧的自有缓冲随引用计数到零回收，字面量与共享缓冲不释放。C++ 等价物用同布局胖指针 `struct StrT{const char*p; unsigned long long n;}` 手工 malloc/memcpy 逐项镜像，覆写回收以 owned 旗标记自有缓冲并 free（见 str_repeat_temp / str_concat_var；len_loop / streq_change / strcmp_loop 只做字面量赋值与比较）。禁止拿 std::string 的 SSO 栈值冒充 RP 字符串值。
- RP 侧一律用语言惯用法书写：`n↓` 自减、`s↑` 自增、`s↑(n%7)` 带括号（箭头优先级高于 % 与 *，不带括号的 s↑n%7 是 (s↑n)%7）、拼接覆写临时值（`u=s+t`）。字面量重复（`"ab"↑3`）是编译期常量值，不作运行期分配的对照；运行期重复的计数用格子（str_repeat_temp 的 `s="ab"↑k`，k 为格子、每轮新分配；变量作箭头左操作数是写回该变量，属变长操作）。
- 字符串构建用例（str_repeat_temp / str_concat_var）的输出是每轮内容字节校验和（`ord(s[n%8])` / `ord(u[n%20])`），使每轮分配不可被任一侧死分配消除空转；两侧均堆分配，覆写旧自有缓冲两侧同步回收。
- 此前与 std::string 的对照、以及用 main 局部量冒充格子的对照均已作废。

## 已知事项（如实标注）

1. fn 系列、`simple_count`、`nested_loop`、`dyn_overwrite`：两侧在 -O2 下均被编译器大幅折叠（RP 1ms 级数 ≈ 启动开销），比值仅作参考，真实长循环以 int_loop、float_loop、str_repeat_temp、str_concat_var、bool_loop 为准。
2. `bool_loop` 残余差距（约 1.1x）为格子布局宽（tag+128 位载荷整格读写）对纯标量全局的逐项开销，非标签判定开销。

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
long long GN, GS;
int main(){
 GN=5000000; GS=0;
 while(GN>0){ GN-=1; GS+=(GN%7); }
 std::printf("%lld\n",GS); return 0;}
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
long long GN, GS; StrT GA;
int main(){
 GN=5000000; GS=0; GA={"1",1};
 while(GN>0){ GN-=1; if(GN%2==0) GA={"hello",5}; else GA={"1",1}; GS+=1; }
 std::printf("%lld\nstring\n",GS); return 0;}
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
k=3
s="?"
c=0
n=1000000
while n>0{
s="ab"↑k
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
StrT GS; long long GK, GN, GC; bool GOWN;
int main(){
 GS={"?",1}; GK=3; GN=1000000; GC=0; GOWN=false;
 while(GN>0){ long long cnt=GK+1; char*buf=(char*)std::malloc((size_t)(2*cnt)); for(long long i2=0;i2<cnt;i2++) std::memcpy(buf+2*i2,"ab",2); if(GOWN) std::free((void*)GS.p); GS={buf,(unsigned long long)(2*cnt)}; GOWN=true; GC+=(unsigned char)GS.p[GN%8]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
long long GN, GI, GJ, GS;
int main(){
 GN=2500; GS=0;
 for(GI=0;GI<GN;GI++) for(GJ=0;GJ<GN;GJ++) GS+=GI*GJ;
 std::printf("%lld\n",GS); return 0;}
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
long long GS2, GN;
void inc(){GS2+=1;}
int main(){
 GN=3000000;
 while(GN>0){ GN-=1; inc(); }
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
long long GS2, GN;
void inc(){GS2+=1;}
int main(){
 GN=1500000;
 while(GN>0){ GN-=1; inc(); inc(); }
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
long long GS2, GN;
void inc(){GS2+=1;}
void wrap(){inc();}
int main(){
 GN=3000000;
 while(GN>0){ GN-=1; wrap(); }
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
StrT GS; long long GN, GC;
int main(){
 GS={"abcdefghij",10}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GS={"abcdefghij",10}; else GS={"abcde",5}; GC+=(long long)GS.n; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
StrT GS, GT; long long GN, GC;
int main(){
 GS={"abc",3}; GT={"abc",3}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GT={"abc",3}; else GT={"abd",3}; if(eqS(GS,GT)) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
double GX; long long GN, GC;
int main(){
 GX=0; GN=2000000; GC=0;
 while(GN>0){ GX+=0.5; if(GX<1000000.0) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
bool GB; long long GN, GC;
int main(){
 GB=true; GN=2000000; GC=0;
 while(GN>0){ if(GB&&true){ GC+=1; GB=false; } else GB=true; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
double GX, GS; long long GN;
int main(){
 GX=0; GS=0; GN=1000000;
 while(GN>0){ GS+=1.5; GX+=0.25; GN-=1; }
 std::printf("%.1f\n%.1f\n",GS,GX); return 0;}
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
StrT GS, GT; long long GN, GC;
int main(){
 GS={"abc",3}; GT={"abc",3}; GN=3000000; GC=0;
 while(GN>0){ if(eqS(GS,GT)) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
long long GN, GS;
int main(){
 GN=5000000; GS=0;
 while(GN>0){ GN-=1; GS+=1; }
 std::printf("%lld\n",GS); return 0;}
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
StrT GS, GT, GU; long long GN, GC; bool GOWN=false;
int main(){
 GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=2000000; GC=0;
 while(GN>0){ StrT nv9=catS(GS,GT); if(GOWN) std::free((void*)GU.p); GU=nv9; GOWN=true; GC+=(unsigned char)GU.p[GN%20]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）
