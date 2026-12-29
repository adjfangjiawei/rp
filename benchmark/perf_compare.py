#!/usr/bin/env python3
"""rp 运行期性能对照：等价 RP 程序 vs 等价 C++ 程序（静态型 / variant 动态型）。

等价口径：RP 变量是可观察存储的格子（类型可覆写 int<->string、每次读写真格），
C++ 动态型用外部链接全局的 std::variant<long long,std::string> 承载同等语义——
存储不可被编译器证明消除，get<> 的类型检查即动态分派的等价成本。静态型为纯
int64/std::string 局部变量（编译器可证明的下界）。RP 侧靠 ExprCheck 静态类型集
在可证单成员 int-64 时走内联快路径，覆写语义不变。
取 5 次运行最小值；工作目录 /tmp/rp-perfcompare（不入仓）；编译：rp -O2，g++ -O2。

用法: python3 benchmark/perf_compare.py [--rpc 路径] [--runs N]
"""
import argparse, os, pathlib, shutil, subprocess, sys, time

RPC_DEFAULT = str(pathlib.Path(__file__).resolve().parent.parent / "build" / "bin" / "rpc")
WORK = pathlib.Path("/tmp/rp-perfcompare")
BAR = 'asm volatile("" ::: "memory");'

CASES = {
    # 静态整数循环：每轮 n-=1; s+=n%7
    "int_loop": (
        'n=5000000\ns=0\nwhile n>0{\nn=n-1\ns=s+n%7\n}\nprint s\n',
        '#include <cstdio>\nint main(){\n long long n=5000000,s=0;\n while(n>0){ n-=1; s+=(n%7); ' + BAR + ' }\n std::printf("%lld\\n",s); return 0;}\n',
        '#include <variant>\n#include <string>\n#include <cstdio>\n'
        'std::variant<long long,std::string> GN, GS;\n'
        'int main(){\n GN=5000000LL; GS=0LL;\n'
        ' while(std::get<long long>(GN)>0){ GN=std::get<long long>(GN)-1; GS=std::get<long long>(GS)+(std::get<long long>(GN)%7); }\n'
        ' std::printf("%lld\\n",std::get<long long>(GS)); return 0;}\n',
    ),
    # 类型覆写循环（rp 核心语义）：a 在 int/string 间覆写，s 计数，末尾打印 a 的类型
    "dyn_overwrite": (
        'n=5000000\na=1\ns=0\nwhile n>0{\nn=n-1\nif n%2==0{\na="hello"\n}else{\na=1\n}\ns=s+1\n}\nprint s\nprint type(a)\n',
        '#include <string>\n#include <cstdio>\nint main(){\n long long n=5000000,s=0; std::string a="1";\n while(n>0){ n-=1; if(n%2==0) a="hello"; else a="1"; s+=1; ' + BAR + ' }\n std::printf("%lld\\nstring\\n",s); return 0;}\n',
        '#include <variant>\n#include <string>\n#include <cstdio>\n'
        'std::variant<long long,std::string> GA;\n'
        'int main(){\n long long n=5000000,s=0; GA=1LL;\n'
        ' while(n>0){ n-=1; if(n%2==0) GA=std::string("hello"); else GA=1LL; s+=1; }\n'
        ' std::printf("%lld\\n%s\\n",s,std::holds_alternative<std::string>(GA)?"string":"int-64"); return 0;}\n',
    ),
    # 字符串覆写构建：s=s+"x"（与 C++ s=s+"x" 同为整串复制语义；规模受 rp 旧串暂存内存限制）
    "str_build": (
        's=""\nn=8000\nwhile n>0{\ns=s+"x"\nn=n-1\n}\nprint len(s)\n',
        '#include <string>\n#include <cstdio>\nint main(){\n std::string s; long long n=8000;\n while(n>0){ s=s+"x"; n-=1; }\n std::printf("%zu\\n",s.size()); return 0;}\n',
        None,
    ),
    # 字面量重复临时值覆写：s="ab"↑3（共 4 份）
    "str_repeat_temp": (
        's="?"\nn=1000000\nwhile n>0{\ns="ab"↑3\nn=n-1\n}\nprint len(s)\n',
        '#include <string>\n#include <cstdio>\nint main(){\n std::string s="?", t="ab"; long long n=1000000;\n while(n>0){ s=t+t+t+t; n-=1; }\n std::printf("%zu\\n",s.size()); return 0;}\n',
        None,
    ),
    # 嵌套整数循环：内层每轮 s+=i*j
    "nested_loop": (
        'n=2500\ni=0\ns=0\nwhile i<n{\nj=0\nwhile j<n{\ns=s+i*j\nj=j+1\n}\ni=i+1\n}\nprint s\n',
        '#include <cstdio>\nvolatile long long VSINK;\nint main(){\n long long n=2500,s=0;\n for(long long i=0;i<n;i++) for(long long j=0;j<n;j++){ s+=i*j; VSINK=s; ' + BAR + ' }\n std::printf("%lld\\n",s); return 0;}\n',
        None,
    ),
    # 无参函数调用循环：每轮 inc() 使全局计数 +1
    "fn_call_loop": (
        's=0\ninc{s=s+1}\nn=3000000\nwhile n>0{\nn=n-1\ninc()\n}\nprint s\n',
        '#include <cstdio>\nvolatile long long VSINK;\nlong long GS2;\nvoid inc(){GS2+=1;}\nint main(){\n long long n=3000000;\n while(n>0){ n-=1; inc(); VSINK=GS2; }\n std::printf("%lld\\n",GS2); return 0;}\n',
        '#include <variant>\n#include <string>\n#include <cstdio>\n'
        'volatile long long VSINK;\nstd::variant<long long,std::string> GI;\nvoid inc(){GI=std::get<long long>(GI)+1;}\n'
        'int main(){\n GI=0LL; long long n=3000000;\n while(n>0){ n-=1; inc(); VSINK=std::get<long long>(GI); }\n'
        ' std::printf("%lld\\n",std::get<long long>(GI)); return 0;}\n',
    ),
    # 浮点累加（1.5/0.25 为二进制精确分数，和恒精确，打印口径 %.1f 对齐）
    "float_loop": (
        'x=0.0\ns=0.0\nn=1000000\nwhile n>0{\ns=s+1.5\nx=x+0.25\nn=n-1\n}\nprint s\nprint x\n',
        '#include <cstdio>\nvolatile double VSINKD;\nint main(){\n double x=0,s=0; long long n=1000000;\n while(n>0){ s+=1.5; x+=0.25; n-=1; VSINKD=s; ' + BAR + ' }\n std::printf("%.1f\\n%.1f\\n",s,x); return 0;}\n',
        None,
    ),
    # 字符串相等比较循环
    "strcmp_loop": (
        's="abc"\nt="abc"\nn=3000000\nc=0\nwhile n>0{\nif s==t{\nc=c+1\n}\nn=n-1\n}\nprint c\n',
        '#include <string>\n#include <cstdio>\nint main(){\n std::string s="abc",t="abc"; long long n=3000000,c=0;\n while(n>0){ if(s==t) c+=1; n-=1; ' + BAR + ' }\n std::printf("%lld\\n",c); return 0;}\n',
        None,
    ),
    # 纯计数基线（无除法/无字符串）：隔离循环骨架本身开销
    "simple_count": (
        'n=5000000\ns=0\nwhile n>0{\nn=n-1\ns=s+1\n}\nprint s\n',
        '#include <cstdio>\nint main(){\n long long n=5000000,s=0;\n while(n>0){ n-=1; s+=1; ' + BAR + ' }\n std::printf("%lld\\n",s); return 0;}\n',
        '#include <variant>\n#include <string>\n#include <cstdio>\n'
        'std::variant<long long,std::string> GN2, GS3;\n'
        'int main(){\n GN2=5000000LL; GS3=0LL;\n'
        ' while(std::get<long long>(GN2)>0){ GN2=std::get<long long>(GN2)-1; GS3=std::get<long long>(GS3)+1; }\n'
        ' std::printf("%lld\\n",std::get<long long>(GS3)); return 0;}\n',
    ),
    # 变量字符串拼接（固定长度）：u=s+t 每轮新分配
    "str_concat_var": (
        's="abcdefghij"\nt="klmnopqrst"\nu=""\nn=2000000\nwhile n>0{\nu=s+t\nn=n-1\n}\nprint len(u)\n',
        '#include <string>\n#include <cstdio>\nint main(){\n std::string s="abcdefghij",t="klmnopqrst",u; long long n=2000000;\n while(n>0){ u=s+t; n-=1; }\n std::printf("%zu\\n",u.size()); return 0;}\n',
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
    args = ap.parse_args()
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    env = dict(os.environ, RP_MODULE_CACHE=str(WORK / "rpcache"))
    env["PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/bin:" + env.get("PATH", "")
    env["LD_LIBRARY_PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/lib:" + env.get("LD_LIBRARY_PATH", "")
    print(f"{'case':18s} {'rp(ms)':>9s} {'cpp(ms)':>9s} {'variant(ms)':>12s}  rp/cpp var/rp  out")
    for name, (rp_src, cpp_src, var_src) in CASES.items():
        d = WORK / name
        d.mkdir()
        (d / "prog.rp").write_text(rp_src)
        p = subprocess.run([args.rpc, "prog.rp", "-O2", "-o", "rp", "--no-link-stdlib"],
                           cwd=d, env=env, capture_output=True, text=True, timeout=300)
        if p.returncode != 0:
            print(f"{name}: RP 编译失败: {p.stderr.strip()[:200]}"); continue
        (d / "prog.cpp").write_text(cpp_src)
        c = subprocess.run(["g++", "-O2", "-o", "cpp", "prog.cpp"], cwd=d, capture_output=True, text=True, timeout=300)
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
            subprocess.run(["g++", "-O2", "-o", "cppvar", "prog_var.cpp"], cwd=d, capture_output=True, text=True, timeout=300)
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
