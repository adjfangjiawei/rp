#!/usr/bin/env python3
"""rp 前端/代码生成缩放基准（慢速盘口径）。

负载生成在 /home/user/benchwork（慢速盘），每例冷缓存、子进程隔离、
默认超时 180s，跑完删负载目录；结果追加 benchmark/scale-results.jsonl
并打印对数-对数斜率（粗略复杂度指数）。/tmp 上的数字不算数。

用法: python3 benchmark/scale_bench.py [--rpc 路径] [--cases 名单] [--repeats N]
"""
import argparse, json, math, os, resource, shutil, statistics, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = Path("/home/user/benchwork")
RESULTS = ROOT / "benchmark" / "scale-results.jsonl"

RPC_DEFAULT = str(Path(__file__).resolve().parent.parent / "build" / "bin" / "rpc")


def gen_fn_many(n):
    lines = [f"f{i} a ↓{{print a}}" for i in range(n)]
    lines += [f"f{i}({i})" for i in range(n)]
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_fn_chain(n):
    lines = []
    for i in range(n - 1):
        lines.append(f"f{i} a ↓,r ↑{{r=f{i+1}(a)}}")
    lines.append(f"f{n-1} a ↓,r ↑{{r=a+1}}")
    lines.append("print f0(1)")
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_global_cross(g, f):
    lines = [f"global g{i}={i}" for i in range(g)]
    for j in range(f):
        lines.append(f"h{j}{{print g{j % g}+g{(j + 1) % g}}}")
    lines += [f"h{j}()" for j in range(f)]
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_vars_per_fn(n, k):
    lines = []
    for i in range(n):
        body = " ".join([f"x0=0"] + [f"x{t}=x{t-1}+1" for t in range(1, k)] + [f"print x{k-1}"])
        lines.append("v%d{%s}" % (i, body))
    lines += [f"v{i}()" for i in range(n)]
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_deep_expr(d):
    expr = "1"
    for _ in range(d):
        expr = f"({expr}+1)"
    return {"main.rp": f"print {expr}\n"}


def gen_wide_args(n):
    params = ",".join([f"a{i} ↓" for i in range(n)] + ["r ↑"])
    args = ",".join(str(i) for i in range(n))
    return {"main.rp": f"big {params}{{r=a0+a{n-1}}}\nprint big({args})\n"}


def gen_top_vars(n):
    lines = [f"v{i}={i}" for i in range(n)]
    lines += [f"print v{i}" for i in range(n)]
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_nested_if(d):
    src = "print 1"
    for _ in range(d):
        src = "if 1=1{\n" + src + "\n}"
    return {"main.rp": src + "\n"}


def gen_nested_while(d):
    src = "i=0"
    for _ in range(d):
        src = "while i<1{\n" + src + "\n}"
    return {"main.rp": src + "\nprint i\n"}


def gen_wide_stmts(n):
    body = " ".join([f"x{t}=x{t-1}+1" if t else "x0=0" for t in range(n)] + [f"print x{n-1}"])
    return {"main.rp": "f{%s}\nf\n" % body}


def gen_many_modules(n):
    files = {}
    for i in range(n):
        files[f"x{i}.rp"] = f"module M{i}{{\n \u2191 f{{print {i}}}\n}}\n"
    files["main.rp"] = "\n".join([f"import M{i}" for i in range(n)] +
                                   [f"M{i}.f()" for i in range(n)]) + "\n"
    return files


def gen_else_chain(n):
    parts = ["x=1", "if x=1{print 1}"]
    for i in range(2, n + 1):
        parts.append(f"else x={i}{{print {i}}}")
    parts.append("else{print 0}")
    return {"main.rp": "f{%s}\nf\n" % " ".join(parts)}


def gen_flat_expr(n):
    return {"main.rp": "print " + "+".join(["1"] * n) + "\n"}


def gen_switch_many(n):
    varlines = " ".join([f"v{t}={t}" for t in range(n)])
    cases = "".join(f"case {i}: print {i} " for i in range(n))
    return {"main.rp": f"f{{{varlines} switch v0{{{cases}}}}}\nf\n"}


def gen_nested_calls(d):
    expr = "1"
    for _ in range(d):
        expr = f"f({expr})"
    return {"main.rp": f"f a \u2193,r \u2191{{r=a+1}}\nprint {expr}\n"}


def gen_string_chain(n):
    return {"main.rp": "print " + "+".join(['"x"'] * n) + "\n"}


def gen_import_chain(n):
    files = {}
    for i in range(n):
        body = f"import M{i+1}\n \u2191 f{{print {i}}}" if i + 1 < n else f"\u2191 f{{print {i}}}"
        files[f"x{i}.rp"] = f"module M{i}{{{body}}}\n"
    files["main.rp"] = "import M0\nM0.f()\n"
    return files


def gen_deep_mod_nest(d):
    names = [f"M{i}" for i in range(d)]
    src = "module " + "{\u2191 module ".join(names) + "{\n \u2191 f{print 1}\n" + "}" * d
    path = ".".join(names)
    return {"main.rp": src + f"\nimport {path}\n{path}.f()\n"}


def gen_shadow_chain(n):
    lines = ["a:=0"] + ["a:=a+1"] * (n - 1) + ["print a"]
    return {"main.rp": "f{\n" + "\n".join(lines) + "\n}\nf\n"}


def gen_cond_chain(n):
    lines = [f"a{i}={i}" for i in range(n)]
    chain = "<".join(f"a{i}" for i in range(n))
    lines.append(f"if {chain}{{print 1}}")
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_tuple_wide(n):
    return {"main.rp": "t=@" + ",".join(str(i) for i in range(n)) + "@\nprint t[0]\n"}


def gen_branch_many(n):
    lines = [f"v{i}={i}" for i in range(n)]
    lines += [f"if v{i}={i}{{print v{i}}}" for i in range(n)]
    return {"main.rp": "f{\n" + "\n".join(lines) + "\n}\nf\n"}


def gen_while_many(n):
    lines = [f"v{i}={i}" for i in range(n)]
    lines += [f"while v{i}<{i+1}{{v{i}={i+1}}}" for i in range(n)]
    lines.append("print v0")
    return {"main.rp": "f{\n" + "\n".join(lines) + "\n}\nf\n"}


def gen_big_string(n):
    return {"main.rp": 'print "' + "x" * n + '"\n'}



def gen_str_up_many(n):
    # 字符串 ↑ 批量发射（临时值形；变量原地变长已由第 8 篇通则禁止，见 ExprCheck）
    lines = []
    for i in range(n):
        lines.append(f'f{i}{{ s="ab" print "ab"↑3 print s+"cd" }}')
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_wide_face(n):
    decls = "\n".join(f"↑ x{i}={i}" for i in range(n))
    reads = "\n".join(f"print M.x{i}" for i in range(n))
    return {"main.rp": f"module M{{\n{decls}\n}}\nimport M\n{reads}\n"}


def gen_wide_face_fn(n):
    decls = "\n".join(f"↑ f{i}{{print {i}}}" for i in range(n))
    calls = "\n".join(f"M.f{i}()" for i in range(n))
    return {"main.rp": f"module M{{\n{decls}\n}}\nimport M\n{calls}\n"}


def gen_reexport_fan(n):
    decls = "\n".join(f"↑ x{i}={i}" for i in range(n))
    layers = "\n".join(f"↑ module L{i} {{ ↑import R.L{i-1} }}" for i in range(1, n + 1))
    reads = "\n".join(f"print R.L{n}.x{i}" for i in range(n))
    return {"main.rp": f"module R {{\n↑ module L0 {{\n{decls}\n}}\n{layers}\n}}\nimport R.L{n}\n{reads}\n"}


def gen_reexport_grow(n):
    layers = ["↑ module L0 { ↑ x0=0 }"]
    for i in range(1, n + 1):
        layers.append(f"↑ module L{i} {{ ↑import R.L{i-1}\n↑ x{i}={i} }}")
    reads = "\n".join(f"print R.L{n}.x{i}" for i in range(n))
    return {"main.rp": "module R {\n" + "\n".join(layers) + f"\n}}\nimport R.L{n}\n{reads}\n"}


def gen_diamond_reexport(d):
    lines = ["module R {", "↑ module L0 { ↑ x=1 }",
             "↑ module A1 { ↑import R.L0 }", "↑ module B1 { ↑import R.L0 }"]
    for i in range(2, d + 1):
        lines.append(f"↑ module A{i} {{ ↑import R.A{i-1}\n↑import R.B{i-1} }}")
        lines.append(f"↑ module B{i} {{ ↑import R.A{i-1}\n↑import R.B{i-1} }}")
    lines.append("}")
    lines.append(f"import R.A{d}")
    lines.append(f"print R.A{d}.x")
    return {"main.rp": "\n".join(lines) + "\n"}


def gen_reexport_fan_fn(n):
    decls = "\n".join(f"↑ f{i}{{print {i}}}" for i in range(n))
    layers = "\n".join(f"↑ module L{i} {{ ↑import R.L{i-1} }}" for i in range(1, n + 1))
    calls = "\n".join(f"R.L{n}.f{i}()" for i in range(n))
    return {"main.rp": f"module R {{\n↑ module L0 {{\n{decls}\n}}\n{layers}\n}}\nimport R.L{n}\n{calls}\n"}


def gen_typeof_churn(n):
    creates = "\n".join(f"t{i}=type(s)" for i in range(n))
    assigns = "\n".join(f"t{i}=0" for i in range(n))
    return {"main.rp": f"f{{\ns=1\n{creates}\n{assigns}\nprint s\n}}\nf()\n"}


def gen_flat_early_read(n):
    body = ["x0=0"] + [f"x{i}=x0+1" for i in range(1, n)] + [f"print x{n-1}"]
    return {"main.rp": "f{\n" + "\n".join(body) + "\n}\nf()\n"}


def gen_deep_dotted_many(n):
    src = "module a{↑ module b{↑ module c{↑ module d{↑ module e{↑ module f{↑ x=7}}}}}}\nimport a\n"
    src += "print a.b.c.d.e.f.x\n" * n
    return {"main.rp": src}


CASES = {
    "fn_many": (lambda s: gen_fn_many(s), [250, 500, 1000, 2000, 4000]),
    "fn_chain": (lambda s: gen_fn_chain(s), [250, 500, 1000, 2000, 4000]),
    "global_cross": (lambda s: gen_global_cross(s, s), [250, 500, 1000, 2000]),
    "vars_per_fn": (lambda s: gen_vars_per_fn(s, 8), [250, 500, 1000, 2000, 4000]),
    "deep_expr": (lambda s: gen_deep_expr(s), [25, 50, 100, 200, 400]),  # 表达式深度守卫（下降512/子树1000）已落地，深嵌套干净报错不再段错误
    "wide_args": (lambda s: gen_wide_args(s), [100, 200, 400, 800]),
    "top_vars": (lambda s: gen_top_vars(s), [1000, 2000, 4000, 8000]),
    "nested_if": (lambda s: gen_nested_if(s), [50, 100, 200, 400, 800]),
    "nested_while": (lambda s: gen_nested_while(s), [50, 100, 200, 400, 800]),
    "wide_stmts": (lambda s: gen_wide_stmts(s), [250, 500, 1000, 2000, 4000]),
    "many_modules": (lambda s: gen_many_modules(s), [25, 50, 100, 200]),
    "else_chain": (lambda s: gen_else_chain(s), [50, 100, 200, 400, 800]),
    "flat_expr": (lambda s: gen_flat_expr(s), [100, 200, 400, 800]),
    "switch_many": (lambda s: gen_switch_many(s), [100, 200, 400, 800]),
    "nested_calls": (lambda s: gen_nested_calls(s), [50, 100, 200, 400]),
    "string_chain": (lambda s: gen_string_chain(s), [250, 500, 750, 1000]),  # 平坦左深表达式深度守卫 1000 封顶
    "import_chain": (lambda s: gen_import_chain(s), [25, 50, 100, 200]),
    "deep_mod_nest": (lambda s: gen_deep_mod_nest(s), [25, 50, 100, 200]),
    "shadow_chain": (lambda s: gen_shadow_chain(s), [250, 500, 1000, 2000, 4000]),
    "cond_chain": (lambda s: gen_cond_chain(s), [100, 200, 400, 800]),
    "tuple_wide": (lambda s: gen_tuple_wide(s), [100, 200, 400, 800]),
    "branch_many": (lambda s: gen_branch_many(s), [100, 200, 400, 800]),
    "while_many": (lambda s: gen_while_many(s), [100, 200, 400, 800]),
    "big_string": (lambda s: gen_big_string(s), [10000, 20000, 40000, 80000]),
    "wide_face": (lambda s: gen_wide_face(s), [250, 500, 1000, 2000, 4000]),
    "wide_face_fn": (lambda s: gen_wide_face_fn(s), [250, 500, 1000, 2000, 4000]),
    "reexport_fan": (lambda s: gen_reexport_fan(s), [125, 250, 500, 1000]),  # 2000 超沙箱内存（登记表为 (作用域,名) 全量摊入，Ω(链深×面宽) 条目，设计口径）
    "reexport_grow": (lambda s: gen_reexport_grow(s), [125, 250, 500, 1000]),
    "diamond_reexport": (lambda s: gen_diamond_reexport(s), [10, 20, 40, 80, 160]),
    "reexport_fan_fn": (lambda s: gen_reexport_fan_fn(s), [125, 250, 500, 1000]),
    "typeof_churn": (lambda s: gen_typeof_churn(s), [500, 1000, 2000, 4000]),  # 8000 为 LLVM 对万语句级单函数的内存上限（--scan 已验前端线性，clang 单独复现 OOM）
    "flat_early_read": (lambda s: gen_flat_early_read(s), [250, 500, 1000, 2000, 4000]),
    "deep_dotted_many": (lambda s: gen_deep_dotted_many(s), [250, 500, 1000, 2000, 4000]),
    "str_up_many": (lambda s: gen_str_up_many(s), [250, 500, 1000, 2000, 4000]),  # 字符串 ↑ 临时值批量发射（dorepadd 路径）
}


def run_case(rpc, name, scale, files, repeats, timeout):
    d = WORK / f"{name}_{scale}"
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    for fn, text in files.items():
        (d / fn).write_text(text, encoding="utf-8")
    env = dict(os.environ)
    env["PATH"] = "/tmp/llvm19/root/usr/lib/llvm-19/bin:" + env.get("PATH", "")
    env["LD_LIBRARY_PATH"] = "/tmp/llvm19/root/usr/lib/llvm-19/lib:/tmp/llvm19/root/usr/lib/x86_64-linux-gnu"
    times, outcome = [], "success"
    for r in range(repeats):
        cache = d / f"cache{r}"
        exe = d / f"main{r}.exe"
        env_r = dict(env, RP_MODULE_CACHE=str(cache))
        t0 = time.perf_counter()
        try:
            p = subprocess.run([rpc, str(d / "main.rp"), "-o", str(exe), "--no-link-stdlib"],
                               capture_output=True, text=True, env=env_r, timeout=timeout)
            dt = time.perf_counter() - t0
            if p.returncode != 0:
                outcome = "error:" + (p.stderr.strip().splitlines() or [""])[0][:120]
                times.append(dt)
                break
            times.append(dt)
            for line in p.stderr.splitlines():
                if line.startswith("计时"):
                    print(f"    {name}@{scale} r{r}: {line}")
        except subprocess.TimeoutExpired:
            outcome = "timeout"
            times.append(time.perf_counter() - t0)
            break
        except Exception as e:  # noqa: BLE001
            outcome = f"crash:{e}"
            times.append(time.perf_counter() - t0)
            break
    rss_children = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    shutil.rmtree(d, ignore_errors=True)
    return {
        "case": name, "scale": scale, "seconds": round(statistics.median(times), 4) if times else None,
        "times": [round(t, 4) for t in times], "outcome": outcome,
        "rss_children_kb": rss_children,
    }


def slope(points):
    pts = [(math.log(s), math.log(t)) for s, t in points if t and t > 0]
    if len(pts) < 3:
        return None
    mx = statistics.mean(x for x, _ in pts)
    my = statistics.mean(y for _, y in pts)
    num = sum((x - mx) * (y - my) for x, y in pts)
    den = sum((x - mx) ** 2 for x, _ in pts)
    return round(num / den, 3) if den else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rpc", default=RPC_DEFAULT)
    ap.add_argument("--cases", default="", help="逗号分隔子集，空=全部")
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--timeout", type=int, default=180)
    args = ap.parse_args()
    names = [c for c in CASES if not args.cases or c in args.cases.split(",")]
    WORK.mkdir(parents=True, exist_ok=True)
    all_points = {}
    for name in names:
        gen, scales = CASES[name]
        pts = []
        for s in scales:
            rec = run_case(args.rpc, name, s, gen(s), args.repeats, args.timeout)
            with RESULTS.open("a", encoding="utf-8") as f:
                f.write(json.dumps({**rec, "rpc": args.rpc}, ensure_ascii=False) + "\n")
            print(f"{name} scale={s}: {rec['seconds']}s {rec['outcome']}", flush=True)
            if rec["outcome"] == "success" and rec["seconds"]:
                pts.append((s, rec["seconds"]))
        all_points[name] = pts
        print(f"  -> {name} slope={slope(pts)} points={pts}", flush=True)
    shutil.rmtree(WORK, ignore_errors=True)


if __name__ == "__main__":
    main()
