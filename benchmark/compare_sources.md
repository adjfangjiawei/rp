# perf_compare 对照代码全量导出（与 benchmark/perf_compare.py 的 CASES 逐字一致）

生成方式：直接从 `CASES` 字典导出，未经人工转抄。每例三段：RP（实际被编译运行的 .rp）、
C++ 静态型（编译运行的 prog.cpp）、C++ variant 型（动态型对照，无则注明）。
编译口径：RP 用 `rpc -O2 --no-link-stdlib`；C++ 用 `clang++ -O2`（CXX 可覆盖）。

## 对照口径

- 存储语义两侧对齐：RP 顶层变量是格子（单元），C++ 静态型与 variant 型一律写文件级全局（外部链接）承载同等存储，计数器同样是全局不写 main 局部量；类型静态已知走纯标量。禁止用 main 局部量冒充格子——局部量中间值不可观察、允许编译器任意变换，与格子语义不等价。只有函数内局部变量才用局部量（如 fn_inner_loop 的 work 内 n，两侧同为函数局部）。
- variant 型 = 外部链接全局 `std::variant<long long,StrT>` 承载动态型变量，其余计数器同为文件级全局；`get<>` 的类型检查即动态分派成本，与 RP 格子+标签分派同构。
- 两侧均不设易变沉淀/内存屏障，最终输出为唯一可观察点，编译器可自由折叠。
- 字符串一律不用 std::string。RP 字符串是不可变 (ptr,len) 值：字面量指向只读存储、赋值零拷贝、拼接/重复的结果写入目标普通变量自己的存储（函数内局部在帧内栈存储、全局普通变量在静态存储区，容量不够时在各自存储内扩容、容量足够时原地覆写，超限溢出终止不转堆），堆变量（`*` 声明）才走堆单元与引用计数。C++ 等价物用同布局胖指针 `struct StrT{const char*p; unsigned long long n;}` 逐项镜像：栈变量字符串以栈数组承载缓冲并逐字节写入，字面量赋值只换指针+长度（见 str_repeat_temp / str_concat_var / len_loop / streq_change / strcmp_loop）。禁止拿堆分配冒充栈变量的字符串缓冲，也禁止拿 std::string 的 SSO 栈值冒充 RP 字符串值。
- RP 侧一律用语言惯用法书写：`n↓` 自减、`s↑` 自增、`s↑(n%7)` 带括号（箭头优先级高于 % 与 *，不带括号的 s↑n%7 是 (s↑n)%7）、拼接覆写临时值（`u=s+t`）。运行期重复的计数用格子（str_repeat_temp 的 `s="ab"↑k`，k 为格子、每轮写入目标变量自己的存储；变量作箭头左操作数是写回该变量，属变长操作）。
- 字符串构建用例（str_repeat_temp / str_concat_var）的输出是每轮内容字节校验和（`ord(s[n%8])` / `ord(u[n%20])`），使每轮写栈缓冲不可被任一侧死写消除空转；RP 侧每轮写入目标变量自己的存储并原地覆写，C++ 镜像以栈数组/全局数组逐项对应。
- 此前与 std::string 的对照、以及用 main 局部量冒充格子的对照均已作废。

## 已知事项（如实标注）

1. fn 系列、`simple_count`、`nested_loop`、`dyn_overwrite`：两侧在 -O2 下均被编译器大幅折叠（RP 1ms 级数 ≈ 启动开销），比值仅作参考，真实长循环以 int_loop、float_loop、str_repeat_temp、str_concat_var、bool_loop 为准。
2. `bool_loop` 残余差距（约 1.1x）为格子布局宽（tag+128 位载荷整格读写）对纯标量全局的逐项开销，非标签判定开销。
3. `str_repeat_temp`、`str_concat_var`、`str_concat_lit_loop` 已按语言特性（普通变量字符串存自己存储）实现：稳态循环不再每轮 `malloc`+`free`（IR 已核：循环内只剩写入与长度守卫，分配只在容量不足的扩容块）；嵌套拼接/重复/自重复落普通变量时操作数亦直接写入目标存储、不生成中间堆缓冲（`("a"↑n)↑` 巨量落局部变量时函数内无 `malloc`、栈溢出而非转堆，已由分配追踪核）。字面量源段（<=32B）已改为编译期常量字节整宽直写（`str_concat_lit_loop` 循环内 `llvm.memcpy` 调用 2→1，IR 已核；自重复第二份在操作数全为常量直写时同样直写、免 `memmove` 调用），buf 值落格已窄存储（只写 tag/字段2/ptr/len，整格存储 29→27 条 IR）；残余比值（约 2 倍量级）为运行期长度的 `memcpy` 调用、`ord` 的 UTF-8 解码与容量/递减守卫分支，对 C++ 镜像的编译期已知长度内联存储。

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
long long GN, GS;
int main(){
 GN=5000000; GS=0; GA=1LL;
 while(GN>0){ GN-=1; if(GN%2==0) GA=StrT{"hello",5}; else GA=1LL; GS+=1; }
 std::printf("%lld\n%s\n",GS,std::holds_alternative<StrT>(GA)?"string":"int-64"); return 0;}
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
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS; long long GK, GN, GC;
int main(){
 char sbuf[8];
 GS={"?",1}; GK=3; GN=1000000; GC=0;
 while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); GS={sbuf,(unsigned long long)(2*cnt)}; GC+=(unsigned char)GS.p[GN%8]; GN-=1; }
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
long long GN;
void inc(){GI=std::get<long long>(GI)+1;}
int main(){
 GI=0LL; GN=3000000;
 while(GN>0){ GN-=1; inc(); }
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
long long GN;
void inc(){GI=std::get<long long>(GI)+1;}
int main(){
 GI=0LL; GN=1500000;
 while(GN>0){ GN-=1; inc(); inc(); }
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
long long GN;
void inc(){GI=std::get<long long>(GI)+1;}
void wrap(){inc();}
int main(){
 GI=0LL; GN=3000000;
 while(GN>0){ GN-=1; wrap(); }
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
long long GN, GC;
int main(){
 GS4=StrT{"abcdefghij",10}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GS4=StrT{"abcdefghij",10}; else GS4=StrT{"abcde",5}; GC+=(long long)std::get<StrT>(GS4).n; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
long long GN, GC;
int main(){
 GS5=StrT{"abc",3}; GT5=StrT{"abc",3}; GN=2000000; GC=0;
 while(GN>0){ if(GN%2==0) GT5=StrT{"abc",3}; else GT5=StrT{"abd",3}; if(eqS(std::get<StrT>(GS5),std::get<StrT>(GT5))) GC+=1; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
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
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS, GT, GU; long long GN, GC;
int main(){
 char ubuf[20];
 GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=2000000; GC=0;
 while(GN>0){ std::memcpy(ubuf,GS.p,GS.n); std::memcpy(ubuf+GS.n,GT.p,GT.n); GU={ubuf,GS.n+GT.n}; GC+=(unsigned char)GU.p[GN%20]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

## var_div_loop

### RP
```rp
d=7
n=3000000
s=0
while n>0{
n↓
s↑(n//d)
s↑(n%d)
d↑
if d>9{
d=3
}}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GD, GN, GS;
int main(){
 GD=7; GN=3000000; GS=0;
 while(GN>0){ GN-=1; GS+=(GN/GD); GS+=(GN%GD); GD+=1; if(GD>9) GD=3; }
 std::printf("%lld\n",GS); return 0;}
```

### C++ variant 型
（无）

## str_index_loop

### RP
```rp
s="abcdefghij"
n=2000000
c=0
while n>0{
c↑ord(s[n%10])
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
 while(GN>0){ GC+=(unsigned char)GS.p[GN%10]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GS; long long GN, GC;
int main(){
 GS=StrT{"abcdefghij",10}; GN=2000000; GC=0;
 while(GN>0){ GC+=(unsigned char)std::get<StrT>(GS).p[GN%10]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

## fn_arg_loop

### RP
```rp
s=0
add v ↓{global extern s
s↑v}
n=2000000
while n>0{
n↓
add(n%7)}
print s
```

### C++ 静态型
```cpp
#include <cstdio>
long long GS2, GN;
void add(long long v){GS2+=v;}
int main(){
 GN=2000000;
 while(GN>0){ GN-=1; add(GN%7); }
 std::printf("%lld\n",GS2); return 0;}
```

### C++ variant 型
```cpp
#include <variant>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
std::variant<long long,StrT> GI; long long GN;
void add(long long v){GI=std::get<long long>(GI)+v;}
int main(){
 GI=0LL; GN=2000000;
 while(GN>0){ GN-=1; add(GN%7); }
 std::printf("%lld\n",std::get<long long>(GI)); return 0;}
```

## float_arith_loop

### RP
```rp
x=2.0
n=1000000
while n>0{
x↑↑2.0
x↓↓2.0
x↑0.5
n↓
}
print x
```

### C++ 静态型
```cpp
#include <cstdio>
double GX; long long GN;
int main(){
 GX=2.0; GN=1000000;
 while(GN>0){ GX*=2.0; GX/=2.0; GX+=0.5; GN-=1; }
 std::printf("%.1f\n",GX); return 0;}
```

### C++ variant 型
（无）

## bytes_write_loop

### RP
```rp
b=bytes("abc")
n=1000000
c=0
while n>0{
n↓
b[n%3]↑
c↑(b[n%3])
}
print c
```

### C++ 静态型
```cpp
#include <cstdio>
unsigned char GB[3]={97,98,99}; long long GN, GC;
int main(){
 GN=1000000; GC=0;
 while(GN>0){ GN-=1; GB[GN%3]++; GC+=GB[GN%3]; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

## str_concat_lit_loop

### RP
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

### C++ 静态型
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

### C++ variant 型
（无）

## str_nested_repeat_loop

### RP
```rp
k=3
s="?"
c=0
n=1000000
while n>0{
s=("ab"↑k)+"c"
c↑ord(s[n%9])
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS; long long GK, GN, GC;
int main(){
 char sbuf[16];
 GS={"?",1}; GK=3; GN=1000000; GC=0;
 while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); sbuf[2*cnt]='c'; GS={sbuf,(unsigned long long)(2*cnt+1)}; GC+=(unsigned char)sbuf[GN%9]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

## str_selfrepeat_loop

### RP
```rp
k=3
s="?"
c=0
n=1000000
while n>0{
s=(("ab"↑k)↑)
c↑ord(s[n%16])
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS; long long GK, GN, GC;
int main(){
 char sbuf[16];
 GS={"?",1}; GK=3; GN=1000000; GC=0;
 while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); std::memmove(sbuf+2*cnt,sbuf,2*cnt); GS={sbuf,(unsigned long long)(4*cnt)}; GC+=(unsigned char)sbuf[GN%16]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

## str_concat_chain_loop

### RP
```rp
s="abcdefghij"
t="klmnopqrst"
u=""
c=0
n=1000000
while n>0{
u=(s+t)+s
c↑ord(u[n%30])
n↓
}
print c
```

### C++ 静态型
```cpp
#include <cstring>
#include <cstdio>
struct StrT{const char*p; unsigned long long n;};
StrT GS, GT, GU; long long GN, GC;
int main(){
 char ubuf[30];
 GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=1000000; GC=0;
 while(GN>0){ std::memcpy(ubuf,GS.p,GS.n); std::memcpy(ubuf+GS.n,GT.p,GT.n); std::memcpy(ubuf+GS.n+GT.n,GS.p,GS.n); GU={ubuf,GS.n+GT.n+GS.n}; GC+=(unsigned char)ubuf[GN%30]; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

## bool_ops_loop

### RP
```rp
b=true
n=2000000
c=0
while n>0{
if b||false{
c↑}
b=!b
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
 while(GN>0){ if(GB||false) GC+=1; GB=!GB; GN-=1; }
 std::printf("%lld\n",GC); return 0;}
```

### C++ variant 型
（无）

