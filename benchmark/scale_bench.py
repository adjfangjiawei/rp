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

RPC_DEFAULT = "/tmp/rpbuild-rel/bin/rpc"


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


CASES = {
    "fn_many": (lambda s: gen_fn_many(s), [250, 500, 1000, 2000, 4000]),
    "fn_chain": (lambda s: gen_fn_chain(s), [250, 500, 1000, 2000, 4000]),
    "global_cross": (lambda s: gen_global_cross(s, s), [250, 500, 1000, 2000]),
    "vars_per_fn": (lambda s: gen_vars_per_fn(s, 8), [250, 500, 1000, 2000, 4000]),
    "deep_expr": (lambda s: gen_deep_expr(s), [25, 50, 100, 200, 400]),  # 表达式深度守卫（下降512/子树1000）已落地，深嵌套干净报错不再段错误
    "wide_args": (lambda s: gen_wide_args(s), [100, 200, 400, 800]),
    "top_vars": (lambda s: gen_top_vars(s), [1000, 2000, 4000, 8000]),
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
