#!/usr/bin/env python3
"""rp 运行期性能对照：等价 RP 程序 vs 等价 C++ 程序（静态型 / variant 动态型）。

等价口径：RP 变量是可观察存储的格子（类型可覆写 int<->string、每次读写真格），
C++ 动态型用外部链接全局的 std::variant<long long,StrT> 承载同等语义——
存储不可被编译器证明消除，get<> 的类型检查即动态分派的等价成本。静态型与 RP
同存储语义：顶层变量一律写文件级全局（外部链接），类型静态已知走纯标量；
只有函数内局部变量才用局部量。禁止拿 main 局部量冒充顶层格子——局部量中间
值不可观察、允许编译器任意变换，与格子语义不等价（2026-12-29 纠正）。两侧均
不设易变沉淀/内存屏障，最终输出即唯一可观察点，编译器可自由折叠。字符串一律不用 std::string：RP 字符串是不
可变 (ptr,len) 值（字面量指向只读存储、赋值零拷贝、拼接/重复新建分配；普通（栈）变量的字符串缓冲在帧内栈存储分配、覆写回收栈空间，堆变量才走堆单元与引用计数），C++ 等价物用同布局胖指针 StrT 逐项镜像（栈变量字符串以栈数组承载缓冲并逐字节写入，禁止拿堆分配冒充栈存储）；
std::string 的 SSO 赋值与 operator+ 库路径与此不等价，不得用作对照（2026-12-29 纠正）。
RP 侧一律用语言惯用法书写（↑/↓ 自增减、变量计数 ↑ 重复、拼接覆写临时值），箭头优先级高于
% 与 *，故 s↑(n%7)、s↑(i*j) 须带括号（实测 s↑n%7 为 (s↑n)%7）。字符串构建用例的输出必须
依赖每轮内容字节（ord 校验和），防止任一侧靠死分配消除空转。
取 5 次运行最小值；工作目录 /tmp/rp-perfcompare（不入仓）；编译：rp 与 C++ 同级（默认 -O2，--opt 可改；2026-12-30 复测用 -O0 即不开启后端优化）
（环境变量 CXX 可覆盖，找不到 clang++ 回退 g++），与 RP 同走 LLVM 工具链便于 IR 直接对照。

用法: python3 benchmark/perf_compare.py [--rpc 路径] [--runs N]
"""
import argparse, os, pathlib, shutil, subprocess, sys, time

RPC_DEFAULT = str(pathlib.Path(__file__).resolve().parent.parent / "build" / "bin" / "rpc")
CXX = os.environ.get("CXX") or shutil.which("clang++") or "g++"
WORK = pathlib.Path("/tmp/rp-perfcompare")

CASES = {
    # 静态整数循环：每轮 n-=1; s+=n%7（循环内零输出：数值累加、末尾打 int-64 行+数值和，与 C++ 静态型同语义；s=0 字面量初值+紧随 print s 同形即 P12 数字串流式语义（循环内出数），故以 print type(s) 隔断其门，输出只在循环外）
    "int_loop": (
        'n=5000000\ns=0\nwhile n>0{\nn↓\ns↑(n%7)\n}\nprint type(s)\nprint s\n',
        '#include <cstdio>\nlong long GN, GS;\nint main(){\n GN=5000000; GS=0;\n while(GN>0){ GN-=1; GS+=(GN%7); }\n std::printf("int-64\\n%lld\\n",GS); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\n'
        'std::variant<long long,StrT> GN, GS;\n'
        'int main(){\n GN=5000000LL; GS=0LL;\n'
        ' while(std::get<long long>(GN)>0){ GN=std::get<long long>(GN)-1; GS=std::get<long long>(GS)+(std::get<long long>(GN)%7); }\n'
        ' std::printf("int-64\\n%lld\\n",std::get<long long>(GS)); return 0;}\n',
    ),
    # 类型覆写循环（rp 核心语义）：a 在 int/string 间覆写，s 计数，末尾打印 a 的类型
    "dyn_overwrite": (
        'n=5000000\na=1\ns=0\nwhile n>0{\nn↓\nif n%2==0{\na="hello"\n}else{\na=1\n}\ns↑\n}\nprint s\nprint type(a)\n',
        '#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nlong long GN, GS; StrT GA;\nint main(){\n GN=5000000; GS=0; GA={"1",1};\n while(GN>0){ GN-=1; if(GN%2==0) GA={"hello",5}; else GA={"1",1}; GS+=1; }\n std::printf("%lld\\nstring\\n",GS); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GA;\nlong long GN, GS;\nint main(){\n GN=5000000; GS=0; GA=1LL;\n while(GN>0){ GN-=1; if(GN%2==0) GA=StrT{"hello",5}; else GA=1LL; GS+=1; }\n std::printf("%lld\\n%s\\n",GS,std::holds_alternative<StrT>(GA)?"string":"int-64"); return 0;}\n',
    ),
    # （原 str_build 形态 s=s+"x" 违反第 8 篇变长写回通则，编译期报错，删除；合法字符串构建已由
    # str_repeat_temp 与 sc-concat 覆盖。）
    # 运行期重复临时值覆写：s 是普通（栈）变量，s="ab"↑k（k 为格子、运行期计数）每轮写入
    # s 自己的字符存储（共 4 份，容量足够时原地写）；左操作数取字面量（变量作左操作数是
    # 写回该变量、属变长操作，见第 8 篇，故不用 t↑k）；c↑ord(s[n%8]) 使内容可观察。
    # C++ 侧逐项镜像：栈数组缓冲每轮 memcpy 4 次写入后读 sbuf[n%8]（栈对栈、覆写重写同一栈缓冲）。
    "str_repeat_temp": (
        'k=3\ns="?"\nc=0\nn=1000000\nwhile n>0{\ns="ab"↑k\nc↑ord(s[n%8])\nn↓\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; long long GK, GN, GC;\nint main(){\n char sbuf[8];\n GS={"?",1}; GK=3; GN=1000000; GC=0;\n while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); GS={sbuf,(unsigned long long)(2*cnt)}; GC+=(unsigned char)GS.p[GN%8]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 嵌套整数循环：内层每轮 s+=i*j
    "nested_loop": (
        'n=2500\ni=0\ns=0\nwhile i<n{\nj=0\nwhile j<n{\ns↑(i*j)\nj↑\n}\ni↑\n}\nprint s\n',
        '#include <cstdio>\nlong long GN, GI, GJ, GS;\nint main(){\n GN=2500; GS=0;\n for(GI=0;GI<GN;GI++) for(GJ=0;GJ<GN;GJ++) GS+=GI*GJ;\n std::printf("%lld\\n",GS); return 0;}\n',
        None,
    ),
    # 无参函数调用循环：每轮 inc() 使全局计数 +1（外层 s 带 global，inc 内 s↑ 直绑外层格；
    # 不带 global 时 inc 的 s↑ 是 inc 的函数局部、计数不回外层，见 04 篇 4.1）
    "fn_call_loop": (
        'global s=0\ninc{s↑}\nn=3000000\nwhile n>0{\nn↓\ninc()\n}\nprint s\n',
        '#include <cstdio>\nlong long GS2, GN;\nvoid inc(){GS2+=1;}\nint main(){\n GN=3000000;\n while(GN>0){ GN-=1; inc(); }\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GI;\nlong long GN;\nvoid inc(){GI=std::get<long long>(GI)+1;}\nint main(){\n GI=0LL; GN=3000000;\n while(GN>0){ GN-=1; inc(); }\n std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # 每轮两次无参调用：inc(); inc()（总量与 fn_call_loop 同为 3000000 次自增）
    "fn_two_calls": (
        'global s=0\ninc{s↑}\nn=1500000\nwhile n>0{\nn↓\ninc()\ninc()\n}\nprint s\n',
        '#include <cstdio>\nlong long GS2, GN;\nvoid inc(){GS2+=1;}\nint main(){\n GN=1500000;\n while(GN>0){ GN-=1; inc(); inc(); }\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GI;\nlong long GN;\nvoid inc(){GI=std::get<long long>(GI)+1;}\nint main(){\n GI=0LL; GN=1500000;\n while(GN>0){ GN-=1; inc(); inc(); }\n std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # 嵌套调用：wrap() 内调 inc()，循环只调 wrap（与 fn_call_loop 同总量对照内联深度）
    "fn_nested": (
        'global s=0\ninc{s↑}\nwrap{inc()}\nn=3000000\nwhile n>0{\nn↓\nwrap()\n}\nprint s\n',
        '#include <cstdio>\nlong long GS2, GN;\nvoid inc(){GS2+=1;}\nvoid wrap(){inc();}\nint main(){\n GN=3000000;\n while(GN>0){ GN-=1; wrap(); }\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GI;\nlong long GN;\nvoid inc(){GI=std::get<long long>(GI)+1;}\nvoid wrap(){inc();}\nint main(){\n GI=0LL; GN=3000000;\n while(GN>0){ GN-=1; wrap(); }\n std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # 函数内本地循环：work 内部用局部 n 数满 2000000 后把计数写回全局 s
    "fn_inner_loop": (
        'global s=0\nwork{global extern s\nn=2000000\ns=0\nwhile n>0{\nn↓\ns↑\n}}\nwork()\nprint s\n',
        '#include <cstdio>\nlong long GS2;\nvoid work(){ long long n=2000000; GS2=0; while(n>0){ n-=1; GS2+=1; } }\nint main(){\n work();\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\n'
        'std::variant<long long,StrT> GI;\n'
        'void work(){ long long n=2000000; GI=0LL; while(n>0){ n-=1; GI=std::get<long long>(GI)+1; } }\n'
        'int main(){\n work();\n std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # len() 循环：s 按奇偶在两种长度间覆写，每轮 c+=len(s)。长度运行期决定后原生格无长度
    # 来源（第 8 篇编译期长度纪律），s 取 string/bytes 并集走动态格，len 仍为运行期读取，
    # 与 C++ 侧 StrT 胖指针长度字段逐项镜像
    "len_loop": (
        's=bytes("abcde")\nn=2000000\nc=0\nwhile n>0{\nif n%2==0{\ns="abcdefghij"\n}else{\ns=bytes("abcde")\n}\nc↑len(s)\nn↓\n}\nprint c\n',
        '#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; long long GN, GC;\nint main(){\n GS={"abcdefghij",10}; GN=2000000; GC=0;\n while(GN>0){ if(GN%2==0) GS={"abcdefghij",10}; else GS={"abcde",5}; GC+=(long long)GS.n; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GS4;\nlong long GN, GC;\nint main(){\n GS4=StrT{"abcdefghij",10}; GN=2000000; GC=0;\n while(GN>0){ if(GN%2==0) GS4=StrT{"abcdefghij",10}; else GS4=StrT{"abcde",5}; GC+=(long long)std::get<StrT>(GS4).n; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
    ),
    # 字符串相等变化：t 按奇偶在 "abc"/"abd" 间覆写，s==t 计数（静态 string 直算 memcmp；
    # C++ 侧 eqS 为同口径手写：长度等 + memcmp）
    "streq_change": (
        's="abc"\nt="abc"\nn=2000000\nc=0\nwhile n>0{\nif n%2==0{\nt="abc"\n}else{\nt="abd"\n}\nif s==t{\nc↑\n}\nn↓\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstatic bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}\nStrT GS, GT; long long GN, GC;\nint main(){\n GS={"abc",3}; GT={"abc",3}; GN=2000000; GC=0;\n while(GN>0){ if(GN%2==0) GT={"abc",3}; else GT={"abd",3}; if(eqS(GS,GT)) GC+=1; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        '#include <variant>\n#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstatic bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}\nstd::variant<long long,StrT> GS5, GT5;\nlong long GN, GC;\nint main(){\n GS5=StrT{"abc",3}; GT5=StrT{"abc",3}; GN=2000000; GC=0;\n while(GN>0){ if(GN%2==0) GT5=StrT{"abc",3}; else GT5=StrT{"abd",3}; if(eqS(std::get<StrT>(GS5),std::get<StrT>(GT5))) GC+=1; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
    ),
    # 浮点比较循环：x 累加后与常量比较计数（静态 float-64 fcmp 直算）
    "float_cmp_loop": (
        'x=0.0\nn=2000000\nc=0\nwhile n>0{\nx↑0.5\nif x<1000000.0{\nc↑\n}\nn↓\n}\nprint c\n',
        '#include <cstdio>\ndouble GX; long long GN, GC;\nint main(){\n GX=0; GN=2000000; GC=0;\n while(GN>0){ GX+=0.5; if(GX<1000000.0) GC+=1; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # bool 条件循环：b 在真假间翻转，if b&&true 计数（静态 bool 真值直取标签）
    "bool_loop": (
        'b=true\nn=2000000\nc=0\nwhile n>0{\nif b&&true{\nc↑;b=false\n}else{\nb=true\n}\nn↓\n}\nprint c\n',
        '#include <cstdio>\nbool GB; long long GN, GC;\nint main(){\n GB=true; GN=2000000; GC=0;\n while(GN>0){ if(GB&&true){ GC+=1; GB=false; } else GB=true; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 浮点累加（1.5/0.25 为二进制精确分数，和恒精确，打印口径 %.1f 对齐）
    "float_loop": (
        'x=0.0\ns=0.0\nn=1000000\nwhile n>0{\ns↑1.5\nx↑0.25\nn↓\n}\nprint s\nprint x\n',
        '#include <cstdio>\ndouble GX, GS; long long GN;\nint main(){\n GX=0; GS=0; GN=1000000;\n while(GN>0){ GS+=1.5; GX+=0.25; GN-=1; }\n std::printf("%.1f\\n%.1f\\n",GS,GX); return 0;}\n',
        None,
    ),
    # 字符串相等比较循环（C++ 侧 eqS 同 streq_change 口径）
    "strcmp_loop": (
        's="abc"\nt="abc"\nn=3000000\nc=0\nwhile n>0{\nif s==t{\nc↑\n}\nn↓\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstatic bool eqS(StrT a,StrT b){return a.n==b.n && std::memcmp(a.p,b.p,a.n)==0;}\nStrT GS, GT; long long GN, GC;\nint main(){\n GS={"abc",3}; GT={"abc",3}; GN=3000000; GC=0;\n while(GN>0){ if(eqS(GS,GT)) GC+=1; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 纯计数基线（无除法/无字符串）：隔离循环骨架本身开销
    "simple_count": (
        'n=5000000\ns=0\nwhile n>0{\nn↓\ns↑\n}\nprint s\n',
        '#include <cstdio>\nlong long GN, GS;\nint main(){\n GN=5000000; GS=0;\n while(GN>0){ GN-=1; GS+=1; }\n std::printf("%lld\\n",GS); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\n'
        'std::variant<long long,StrT> GN2, GS3;\n'
        'int main(){\n GN2=5000000LL; GS3=0LL;\n'
        ' while(std::get<long long>(GN2)>0){ GN2=std::get<long long>(GN2)-1; GS3=std::get<long long>(GS3)+1; }\n'
        ' std::printf("%lld\\n",std::get<long long>(GS3)); return 0;}\n',
    ),
    # 变量字符串拼接（固定长度）：u 是普通（栈）变量，u=s+t 每轮写入 u 自己的字符存储后
    # c↑ord(u[n%20]) 使内容可观察；C++ 侧逐项镜像：栈数组每轮两次 memcpy 写入后读 ubuf[n%20]（栈对栈）。
    "str_concat_var": (
        's="abcdefghij"\nt="klmnopqrst"\nu=""\nc=0\nn=2000000\nwhile n>0{\nu=s+t\nc↑ord(u[n%20])\nn↓\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS, GT, GU; long long GN, GC;\nint main(){\n char ubuf[20];\n GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=2000000; GC=0;\n while(GN>0){ std::memcpy(ubuf,GS.p,GS.n); std::memcpy(ubuf+GS.n,GT.p,GT.n); GU={ubuf,GS.n+GT.n}; GC+=(unsigned char)GU.p[GN%20]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 后端 -O2 下仍保留真实调用（函数符号进入成品，-O0→-O2 改善 2.3 倍但未内联消除；
    # 调用约定为全结构体 %rp.Value 传值，差距含传值布局余量，非 memcpy）
    # 变量除数整除/取模循环：d 在 3..9 间循环（运行期值），s 累加 n//d 与 n%d（静态 int-64 直算）。
    "var_div_loop": (
        'd=7\nn=3000000\ns=0\nwhile n>0{\nn↓\ns↑(n//d)\ns↑(n%d)\nd↑\nif d>9{\nd=3\n}}\nprint s\n',
        '#include <cstdio>\nlong long GD, GN, GS;\nint main(){\n GD=7; GN=3000000; GS=0;\n while(GN>0){ GN-=1; GS+=(GN/GD); GS+=(GN%GD); GD+=1; if(GD>9) GD=3; }\n std::printf("%lld\\n",GS); return 0;}\n',
        None,
    ),
    # 字符串下标 ord 循环：s 为字面量（只读存储），每轮 c↑ord(s[n%10]) 读字节（静态 string 下标直读）。
    "str_index_loop": (
        's="abcdefghij"\nn=2000000\nc=0\nwhile n>0{\nc↑ord(s[n%10])\nn↓\n}\nprint c\n',
        '#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; long long GN, GC;\nint main(){\n GS={"abcdefghij",10}; GN=2000000; GC=0;\n while(GN>0){ GC+=(unsigned char)GS.p[GN%10]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GS; long long GN, GC;\nint main(){\n GS=StrT{"abcdefghij",10}; GN=2000000; GC=0;\n while(GN>0){ GC+=(unsigned char)std::get<StrT>(GS).p[GN%10]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
    ),
    # 带参函数调用循环：add(v) 把运行期参数 n%7 加进全局 s（顶层格子），C++ 侧同签名值传参、全局量承载。
    "fn_arg_loop": (
        'global s=0\nadd v ↓{global extern s\ns↑v}\nn=2000000\nwhile n>0{\nn↓\nadd(n%7)}\nprint s\n',
        '#include <cstdio>\nlong long GS2, GN;\nvoid add(long long v){GS2+=v;}\nint main(){\n GN=2000000;\n while(GN>0){ GN-=1; add(GN%7); }\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nstd::variant<long long,StrT> GI; long long GN;\nvoid add(long long v){GI=std::get<long long>(GI)+v;}\nint main(){\n GI=0LL; GN=2000000;\n while(GN>0){ GN-=1; add(GN%7); }\n std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # 浮点乘除加循环：x 依次 ×2 / ÷2 / +0.5（精确二进制分数，输出 %.1f 对齐）。
    "float_arith_loop": (
        'x=2.0\nn=1000000\nwhile n>0{\nx↑↑2.0\nx↓↓2.0\nx↑0.5\nn↓\n}\nprint x\n',
        '#include <cstdio>\ndouble GX; long long GN;\nint main(){\n GX=2.0; GN=1000000;\n while(GN>0){ GX*=2.0; GX/=2.0; GX+=0.5; GN-=1; }\n std::printf("%.1f\\n",GX); return 0;}\n',
        None,
    ),
    # 静态 bytes 下标写循环：b[n%3]↑ 原地自增 + 读回累加（写后内容决定输出，核心工作不可消除）
    "bytes_write_loop": (
        'b=bytes("abc")\nn=1000000\nc=0\nwhile n>0{\nn↓\nb[n%3]↑\nc↑(b[n%3])\n}\nprint c\n',
        '#include <cstdio>\nunsigned char GB[3]={97,98,99}; long long GN, GC;\nint main(){\n GN=1000000; GC=0;\n while(GN>0){ GN-=1; GB[GN%3]++; GC+=GB[GN%3]; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 变量串与字面量拼接：每轮写入 u 自己的字符存储并读回字节累加（口径同 str_concat_var）
    "str_concat_lit_loop": (
        's="abcdefghij"\nn=1000000\nc=0\nwhile n>0{\nn↓\nu=s+"klmnopqrst"\nc↑ord(u[n%20])\n}\nprint c\n',
        '#include <cstdio>\n#include <cstring>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; char GU[20]; long long GN, GC;\nint main(){\n GS={"abcdefghij",10}; GN=1000000; GC=0;\n while(GN>0){ GN-=1; std::memcpy(GU,GS.p,GS.n); std::memcpy(GU+GS.n,"klmnopqrst",10); GC+=(unsigned char)GU[GN%20]; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 嵌套重复再拼接落普通变量：s=("ab"\u2191k)+"c"（k 为格子，内层 4 份共 8 字节，外层加 1 字节）每轮写入
    # s 自己的字符存储，操作数不生成中间堆缓冲而直接写目标存储（融合直写）；C++ 栈数组镜像逐项对应。
    "str_nested_repeat_loop": (
        'k=3\ns="?"\nc=0\nn=1000000\nwhile n>0{\ns=("ab"\u2191k)+"c"\nc\u2191ord(s[n%9])\nn\u2193\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; long long GK, GN, GC;\n'
        'int main(){\n char sbuf[16];\n GS={"?",1}; GK=3; GN=1000000; GC=0;\n'
        ' while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); sbuf[2*cnt]=\'c\'; GS={sbuf,(unsigned long long)(2*cnt+1)}; GC+=(unsigned char)sbuf[GN%9]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 嵌套自重复落普通变量：s=(("ab"\u2191k)\u2191)（内层 8 字节，自重复成 16 字节；外层括号不可省，循环体内行尾 ↑ 与次行连读）每轮写入 s 自己的字符存储，
    # 内层临时值不落堆、第二份由 memmove 原地补写；C++ 栈数组镜像：先填前 8 字节再整段补后 8 字节。
    "str_selfrepeat_loop": (
        'k=3\ns="?"\nc=0\nn=1000000\nwhile n>0{\ns=(("ab"\u2191k)\u2191)\nc\u2191ord(s[n%16])\nn\u2193\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS; long long GK, GN, GC;\n'
        'int main(){\n char sbuf[16];\n GS={"?",1}; GK=3; GN=1000000; GC=0;\n'
        ' while(GN>0){ long long cnt=GK+1; for(long long i2=0;i2<cnt;i2++) std::memcpy(sbuf+2*i2,"ab",2); std::memmove(sbuf+2*cnt,sbuf,2*cnt); GS={sbuf,(unsigned long long)(4*cnt)}; GC+=(unsigned char)sbuf[GN%16]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 嵌套拼接链落普通变量：u=(s+t)+s（s、t 各 10 字节，结果 30 字节）每轮写入 u 自己的字符存储；
    # C++ 栈数组镜像三次 memcpy 后读回校验。
    "str_concat_chain_loop": (
        's="abcdefghij"\nt="klmnopqrst"\nu=""\nc=0\nn=1000000\nwhile n>0{\nu=(s+t)+s\nc\u2191ord(u[n%30])\nn\u2193\n}\nprint c\n',
        '#include <cstring>\n#include <cstdio>\nstruct StrT{const char*p; unsigned long long n;};\nStrT GS, GT, GU; long long GN, GC;\n'
        'int main(){\n char ubuf[30];\n GS={"abcdefghij",10}; GT={"klmnopqrst",10}; GU={"",0}; GN=1000000; GC=0;\n'
        ' while(GN>0){ std::memcpy(ubuf,GS.p,GS.n); std::memcpy(ubuf+GS.n,GT.p,GT.n); std::memcpy(ubuf+GS.n+GT.n,GS.p,GS.n); GU={ubuf,GS.n+GT.n+GS.n}; GC+=(unsigned char)ubuf[GN%30]; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # bool 逻辑循环：b 每轮取反，if b||false 计数（静态 bool 直取标签）。
    "bool_ops_loop": (
        'b=true\nn=2000000\nc=0\nwhile n>0{\nif b||false{\nc↑}\nb=!b\nn↓\n}\nprint c\n',
        '#include <cstdio>\nbool GB; long long GN, GC;\nint main(){\n GB=true; GN=2000000; GC=0;\n while(GN>0){ if(GB||false) GC+=1; GB=!GB; GN-=1; }\n std::printf("%lld\\n",GC); return 0;}\n',
        None,
    ),
    # 函数值回调（单候选）：apply 的 cb 参数全部调用点只传 inc，
    # 前端常量化后为直达调用；C++ 镜像为直接调用 inc 的 apply（无函数指针）。
    "cb_const_loop": (
        'global s=0\ninc v ↓{s↑v}\napply cb ↓{cb(3)}\nn=1000000\nwhile n>0{n↓ apply(inc)}\nprint s\n',
        '#include <cstdio>\nlong long GS, GN;\nstatic void inc(long long v){GS+=v;}\nstatic void apply(){inc(3);}\nint main(){\n GN=1000000;\n while(GN>0){GN-=1; apply();}\n std::printf("%lld\\n",GS); return 0;}\n',
        None,
    ),
    # 函数值回调（多候选）：apply 的 cb 收到 a/b 两目标，地址存储后间接调用；
    # C++ 镜像为函数指针参数的 apply，逐轮按相同条件选目标。
    "cb_stored_loop": (
        'global s=0\na v ↓{s↑v}\nb v ↓{s↑(v*2)}\napply cb ↓{cb(3)}\nn=1000000\nwhile n>0{n↓ if n%2==0{apply(a)}else{apply(b)}}\nprint s\n',
        '#include <cstdio>\nlong long GS, GN;\nstatic void a(long long v){GS+=v;}\nstatic void b(long long v){GS+=v*2;}\ntypedef void (*fp)(long long);\nstatic void apply(fp cb){cb(3);}\nint main(){\n GN=1000000;\n while(GN>0){GN-=1; if(GN%2==0) apply(a); else apply(b);}\n std::printf("%lld\\n",GS); return 0;}\n',
        None,
    ),
    # 守卫递归：dive(n) 在 n<5 内自传 n+1 并累加，全局 s 计数；
    # C++ 镜像为同形递归函数。
    "guard_recursion": (
        'global s=0\ndive n ↓{\nif n<5{\ns↑(n+1)\ndive(n+1)\n}\n}\nbig=200000\nwhile big>0{big↓ dive(0)}\nprint s\n',
        '#include <cstdio>\nlong long GS, GB;\nstatic void dive(long long n){ if(n<5){ GS+=(n+1); dive(n+1);} }\nint main(){\n GB=200000;\n while(GB>0){GB-=1; dive(0);}\n std::printf("%lld\\n",GS); return 0;}\n',
        None,
    ),
    # 堆 bytes 追加增长：*b 逐次 ←←←i 追加一字节（低字节），末尾全量求和读回；
    # C++ 镜像为 vector<unsigned char> push_back 逐字节追加。
    "bytes_grow_loop": (
        '*b=bytes(1)\ni=1\nn=100000\nwhile i<n{b←←←i i↑}\ns=0\nj=0\nwhile j<n{s↑(b[j]) j↑}\nprint s\nprint b[n-1]\n',
        '#include <cstdio>\n#include <vector>\nint main(){\n std::vector<unsigned char> b; b.push_back(0);\n long long n=100000;\n for(long long i=1;i<n;i++) b.push_back((unsigned char)i);\n long long s=0; for(long long j=0;j<n;j++) s+=b[(size_t)j];\n std::printf("%lld\\n%lld\\n",s,(long long)b[(size_t)n-1]); return 0;}\n',
        None,
    ),
}


def time_run(path, runs):
    best = None
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        p = subprocess.run([str(path)], capture_output=True, text=True, timeout=300)
        dt = time.perf_counter() - t0
        if p.returncode != 0:
            return None, f"rc={p.returncode} {p.stderr.strip()[:160]}"
        if best is None or dt < best:
            best, out = dt, p.stdout
    return best, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rpc", default=RPC_DEFAULT)
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--opt", default="O2", choices=["O0","O1","O2","Os","Oz"], help="后端优化级，两侧同级（默认 O2）")
    args = ap.parse_args()
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    env = dict(os.environ, RP_MODULE_CACHE=str(WORK / "rpcache"))
    env["PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/bin:" + env.get("PATH", "")
    env["LD_LIBRARY_PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/lib:" + env.get("LD_LIBRARY_PATH", "")
    print(f"opt=-{args.opt}")
    print(f"{'case':18s} {'rp(ms)':>9s} {'cpp(ms)':>9s} {'variant(ms)':>12s}  rp/cpp var/rp  out")
    for name, (rp_src, cpp_src, var_src) in CASES.items():
        d = WORK / name
        d.mkdir()
        (d / "prog.rp").write_text(rp_src)
        p = subprocess.run([args.rpc, "prog.rp", f"-{args.opt}", "-o", "rp", "--no-link-stdlib"],
                           cwd=d, env=env, capture_output=True, text=True, timeout=300)
        if p.returncode != 0:
            print(f"{name}: RP 编译失败: {p.stderr.strip()[:200]}"); continue
        (d / "prog.cpp").write_text(cpp_src)
        c = subprocess.run([CXX, f"-{args.opt}", "-o", "cpp", "prog.cpp"], cwd=d, capture_output=True, text=True, timeout=300)
        if c.returncode != 0:
            print(f"{name}: C++ 编译失败: {c.stderr.strip()[:200]}"); continue
        tr, out_r = time_run(d / "rp", args.runs)
        tc, out_c = time_run(d / "cpp", args.runs)
        if tr is None or tc is None:
            print(f"{name}: 运行失败 rp={out_r} cpp={out_c}"); continue
        line = f"{name:18s} {tr*1000:9.1f} {tc*1000:9.1f}"
        same = (out_r == out_c)
        if var_src:
            (d / "prog_var.cpp").write_text(var_src)
            subprocess.run([CXX, f"-{args.opt}", "-o", "cppvar", "prog_var.cpp"], cwd=d, capture_output=True, text=True, timeout=300)
            tv, out_v = time_run(d / "cppvar", args.runs)
            if tv is None:
                print(f"{name}: variant 运行失败 {out_v}"); continue
            line += f" {tv*1000:12.1f}  {tr/tc:6.2f} {tv/tr:6.2f}"
            same = same and (out_r == out_v)
        else:
            line += f" {'-':>12s}  {tr/tc:6.2f} {'-':>6s}"
        line += f"  {out_r.strip()!r}{' OK' if same else ' MISMATCH cpp=' + repr(out_c.strip())}"
        print(line, flush=True)


if __name__ == "__main__":
    main()
