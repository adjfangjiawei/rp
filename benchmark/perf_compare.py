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

RPC_DEFAULT = "/tmp/rpbuild-rel/bin/rpc"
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
    env["PATH"] = "/tmp/llvm19/root/usr/lib/llvm-19/bin:" + env.get("PATH", "")
    env["LD_LIBRARY_PATH"] = "/tmp/llvm19/root/usr/lib/llvm-19/lib:/tmp/llvm19/root/usr/lib/x86_64-linux-gnu"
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
