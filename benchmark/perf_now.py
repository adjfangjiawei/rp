#!/usr/bin/env python3
"""当前编译面 benchmark（2026-12-29，慢路径崩溃桩全量加桩后）：

三部分：
  A. 能编译用例：RP 源码 + 等价 C++ 源码，编译后核对 stdout 一致，并计时对照（min-of-runs 墙钟）。
     当前可编译面极窄（无箭头、无索引、无调用、循环内重赋值即触发扫描桩），这些用例多为
     字面量/单赋值直线程序，运行时长以进程启动为主，比值仅供参考；chain500 另测编译耗时。
  B. 不能编译用例：仅编译（应崩溃），记录命中桩标——即后续优化待办清单。
  C. perf_compare.py 全部 29 例编译扫描（与 B 同法），确认旧 benchmark 在当前编译面下的状态。

桩标口径：rpc stderr 中 `deleted generic-value path reached: <label>`；非桩失败记 rc 与首行 stderr。

用法：python3 benchmark/perf_now.py [--runs 5] [--rpc PATH] [--work DIR]
环境：RP_LD/LIBRARY_PATH 按本机链接环境需要时由调用方导出（脚本继承 os.environ）。
"""
import argparse
import importlib.util
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
CXX = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++") or "g++"

def chain_src(n):
    return "".join("x0=0\n" if i == 0 else f"x{i}=x{i-1}+1\n" for i in range(n)) + f"print x{n-1}\n"

def chain_cpp(n):
    lines = ["#include <cstdio>", "int main(){"]
    lines.append("long long x0=0;")
    for i in range(1, n):
        lines.append(f"long long x{i}=x{i-1}+1;")
    lines.append(f'std::printf("%lld\\n", x{n-1});')
    lines.append("return 0;}")
    return "\n".join(lines) + "\n"

# (name, rp_src, cpp_src) —— 均已实测可编译可运行（2026-12-29 桩全量后）
CASES_OK = [
    ("literal_prints",
     'print 42\nprint 1+2*3\nprint 7%3\nprint 2.5\nprint 1<2\nprint "hello"\n',
     '#include <cstdio>\nint main(){std::printf("42\\n7\\n1\\n2.5\\ntrue\\nhello\\n");return 0;}\n'),
    ("len_cmp_literal",
     'print len("hello")\nprint "abc"<"abd"\nprint "abc"=="abc"\nprint len("hello")+len("hi")\n',
     '#include <cstdio>\n#include <cstring>\nint main(){std::printf("%d\\n%s\\n%s\\n%d\\n",(int)std::strlen("hello"),"true","true",(int)(std::strlen("hello")+std::strlen("hi")));return 0;}\n'),
    ("type_prints",
     'print type(42)\nprint type("s")\nprint type(2.5)\nprint type(true)\n',
     '#include <cstdio>\nint main(){std::printf("int-64\\nstring\\nfloat-64\\nbool\\n");return 0;}\n'),
    ("int_div_print",
     'print 7/2\nprint 7%2\nprint 7*3\n',
     '#include <cstdio>\nint main(){std::printf("%g\\n%d\\n%d\\n",7.0/2,7%2,7*3);return 0;}\n'),
    ("float_arith",
     'x=1.5\ny=x*2.0\nz=y+x\nprint z\nprint type(z)\n',
     '#include <cstdio>\nint main(){double x=1.5,y=x*2.0,z=y+x;std::printf("%g\\nfloat-64\\n",z);return 0;}\n'),
    ("float_mul",
     'x=2.5\ny=x*x\nprint y\n',
     '#include <cstdio>\nint main(){double x=2.5,y=x*x;std::printf("%g\\n",y);return 0;}\n'),
    ("bool_ops2",
     'a=3>2\nb=2>3\nprint a\nprint b\nprint a==b\n',
     '#include <cstdio>\nint main(){bool a=3>2,b=2>3;std::printf("%s\\n%s\\n%s\\n",a?"true":"false",b?"true":"false",a==b?"true":"false");return 0;}\n'),
    ("bool_var",
     'a=true\nprint a\nb=false\nprint b\n',
     '#include <cstdio>\nint main(){std::printf("true\\nfalse\\n");return 0;}\n'),
    ("str_concat_var",
     'a="ab"\nb="cd"\nprint a+b\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string a="ab",b="cd";std::printf("%s\\n",(a+b).c_str());return 0;}\n'),
    ("str_var_more",
     'a="hello"\nprint a+"!"\nprint len(a)\nprint a==a\nprint a!="x"\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string a="hello";std::printf("%s\\n%d\\n%s\\n%s\\n",(a+"!").c_str(),(int)a.size(),a==a?"true":"false",a!="x"?"true":"false");return 0;}\n'),
    ("len_concat_var",
     'a="he"\nb=a+"llo"\nprint len(b)\nprint b\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string a="he",b=a+"llo";std::printf("%d\\n%s\\n",(int)b.size(),b.c_str());return 0;}\n'),
    ("str_cmp_var",
     'a="hello"\nb="hallo"\nprint a==b\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string a="hello",b="hallo";std::printf("%s\\n",a==b?"true":"false");return 0;}\n'),
    ("str_cmplen17",
     's="0123456789abcdefg"\nprint s=="0123456789abcdefg"\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string s="0123456789abcdefg";std::printf("%s\\n",s=="0123456789abcdefg"?"true":"false");return 0;}\n'),
    ("len_var",
     's="hello"\nprint len(s)\n',
     '#include <cstdio>\n#include <string>\nint main(){std::string s="hello";std::printf("%d\\n",(int)s.size());return 0;}\n'),
    ("dyn_overwrite2",
     'a=1\na="hello"\nprint type(a)\n',
     '#include <cstdio>\nint main(){std::printf("string\\n");return 0;}\n'),
    ("literal_concat",
     'print "ab"+"cd"\n',
     '#include <cstdio>\nint main(){std::printf("abcd\\n");return 0;}\n'),
    ("bytes_ops",
     'b=bytes("ab")\nprint len(b)\nprint type(b)\n',
     '#include <cstdio>\nint main(){std::printf("2\\nbytes\\n");return 0;}\n'),
    ("bytes_more",
     'b=bytes("ab")\nc=bytes("cd")\nprint len(b)+len(c)\nprint type(b)\n',
     '#include <cstdio>\nint main(){std::printf("4\\nbytes\\n");return 0;}\n'),
    ("chain500", chain_src(500), chain_cpp(500)),
]

# (name, rp_src) —— 应编译崩溃，记录桩标（全部实测于 2026-12-29 桩全量后）
CASES_FAIL = [
    ("arrow_loop_incdec", 'n=100\ns=0\nwhile n>0{\nn↓\ns↑\n}\nprint s\n'),
    ("arrow_add_loop", 'n=1000\ns=0\nwhile n>0{\nn=n-1\ns↑(n%7)\n}\nprint s\n'),
    ("int_plain_loop", 'n=5000000\ns=0\nwhile n>0{\nn=n-1\ns=s+n%7\n}\nprint type(s)\nprint s\n'),
    ("gcd_plain", 'a=1071\nb=462\nwhile b!=0{\nt=b\nb=a%b\na=t\n}\nprint a\n'),
    ("nested_plain", 'n=2500\ni=0\ns=0\nwhile i<n{\nj=0\nwhile j<n{\ns=s+i*j\nj=j+1\n}\ni=i+1\n}\nprint s\n'),
    ("float_plain", 'i=0\nx=0.0\nwhile i<1000000{\nx=x+0.25\ni=i+1\n}\nprint x\n'),
    ("simple_count_loop", 'n=100\ni=0\nwhile i<n{\ni=i+1\n}\nprint i\n'),
    ("range_loop", 's=0\nwhile i:0→4{\ns=s+i\n}\nprint s\n'),
    ("index_const_read", 'a="hello"\nprint a[0]\n'),
    ("index_write_str", 'a="hello"\na[0]="H"\nprint a\n'),
    ("tuple_runtime_index", 't=@1,2,3@\ni=1\nprint t[i]\n'),
    ("bytes_index_read", 'b=bytes("ab")\nprint b[0]\n'),
    ("func_simple", 'f k ↓{\nprint k\n}\nf(42)\n'),
    ("func_in_loop", 'f k ↓{\nprint k\n}\ni=0\nwhile i<3{\nf(i)\ni=i+1\n}\n'),
    ("recursion_global", 'global s=0\nf n ↓{\nif n>0{\ns=s+n\nf(n-1)\n}\n}\nf(5)\nprint s\n'),
    ("callback_const", 'global s=0\ninc v ↓{s↑v}\napply cb ↓{cb(3)}\napply(inc)\nprint s\n'),
    ("str_repeat_assign", 's="ab"\ns=s↑2\nprint s\n'),
    ("print_repeat_var", 's="ab"\nprint s↑3\n'),
    ("str_long_cmp26", 'a="hello world this is long"\nb="hello world this is long"\nprint a==b\nprint a!=b\nprint len(a)\n'),
    ("switch_unique", 'x=2\nswitch x{\ncase 1:\nprint 10\ncase 2:\nprint 20\ncase 3:\nprint 30\n}\n'),
    ("ifelse_assign", 'if 1<2{\na=5\n}else{\na=6\n}\nprint a\n'),
    ("dyn_overwrite_lines", 'a=1\nprint type(a)\na="hello"\nprint type(a)\nprint a\n'),
    ("float_arrow_loop", 'i=0\nx=0.0\nwhile i<100{\nx↑0.5\ni↑\n}\nprint x\n'),
]

def stub_label(stderr):
    m = re.search(r"reached: (\S+)", stderr or "")
    return m.group(1) if m else None

def compile_rp(rpc, work, name, src, opt, env):
    p = work / (name + ".rp")
    p.write_text(src, encoding="utf-8")
    exe = work / (name + "_rp_bin")
    t0 = time.perf_counter()
    r = subprocess.run([rpc, str(p), "-" + opt, "-o", str(exe), "--no-link-stdlib"],
                       capture_output=True, text=True, timeout=900, env=env, cwd=work)
    dt = time.perf_counter() - t0
    return r, exe, dt

def time_run(exe, runs):
    best = None
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        rr = subprocess.run([str(exe)], capture_output=True, timeout=300)
        dt = time.perf_counter() - t0
        out = rr.stdout.decode("utf-8", "replace")
        if rr.returncode != 0:
            return None, out, rr.returncode
        best = dt if best is None else min(best, dt)
    return best, out, 0

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--rpc", default=str(ROOT / "build" / "bin" / "rpc"))
    ap.add_argument("--work", default="/tmp/rp-perfnow")
    ap.add_argument("--skip-existing", action="store_true")
    args = ap.parse_args()
    work = pathlib.Path(args.work)
    work.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env.setdefault("RP_MODULE_CACHE", str(work / "cache"))

    print("=== A. 能编译用例（编译+运行核对+C++ 计时对照）===")
    ok_pass = ok_fail = 0
    for name, rp_src, cpp_src in CASES_OK:
        r, exe, cdt = compile_rp(args.rpc, work, name, rp_src, "O2", env)
        lab = stub_label(r.stderr)
        if r.returncode != 0:
            ok_fail += 1
            print(f"[FAIL-COMPILE] {name}: rc={r.returncode} stub={lab} err={(r.stderr.strip().splitlines() or ['-'])[0][:70]}")
            continue
        cp = work / (name + ".cpp")
        cp.write_text(cpp_src, encoding="utf-8")
        cexe = work / (name + "_cpp_bin")
        cr = subprocess.run([CXX, "-O2", "-o", str(cexe), str(cp)], capture_output=True, text=True, timeout=600)
        if cr.returncode != 0:
            ok_fail += 1
            print(f"[FAIL-CPP] {name}: {cr.stderr.strip().splitlines()[-1][:80] if cr.stderr else ''}")
            continue
        tr, outr, rcr = time_run(exe, args.runs)
        tc, outc, rcc = time_run(cexe, args.runs)
        same = (rcr == 0 and rcc == 0 and outr == outc)
        ratio = (tr / tc) if (tr and tc) else float("nan")
        if same:
            ok_pass += 1
        else:
            ok_fail += 1
        print(f"[{'OK' if same else 'OUT-DIFF'}] {name}: rp={tr*1000:.2f}ms cpp={tc*1000:.2f}ms ratio={ratio:.2f} compile={cdt*1000:.0f}ms out={outr!r}")
    print(f"A 小结: pass={ok_pass} fail={ok_fail} / {len(CASES_OK)}")

    print("\n=== B. 不能编译用例（编译崩溃桩标清单）===")
    for name, rp_src in CASES_FAIL:
        r, exe, cdt = compile_rp(args.rpc, work, name, rp_src, "O2", env)
        lab = stub_label(r.stderr)
        tag = "CRASH" if r.returncode < 0 else ("ERR" if r.returncode != 0 else "COMPILED?!")
        print(f"[{tag}] {name}: rc={r.returncode} stub={lab}")
    print(f"B 小结: {len(CASES_FAIL)} 例")

    if not args.skip_existing:
        print("\n=== C. perf_compare.py 全部用例编译扫描 ===")
        spec = importlib.util.spec_from_file_location("perf_compare", ROOT / "benchmark" / "perf_compare.py")
        pc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(pc)
        nok = 0
        for name, case in pc.CASES.items():
            r, exe, cdt = compile_rp(args.rpc, work, "exist_" + name, case[0], "O2", env)
            lab = stub_label(r.stderr)
            if r.returncode == 0:
                nok += 1
            print(f"[{'OK' if r.returncode == 0 else 'FAIL'}] {name}: rc={r.returncode} stub={lab}")
        print(f"C 小结: 编译通过 {nok} / {len(pc.CASES)}")

if __name__ == "__main__":
    main()
