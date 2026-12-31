#!/usr/bin/env python3
"""rp 运行期缩放对照：同一等价程序对在不同迭代数下测 RP / C++ 墙钟（两侧同后端优化级，默认 -O2，--opt 可改；2026-12-30 复测用 -O0），
看每个量增长 4 倍时耗时比值（局部对数斜率，理想线性为 1）。启动开销在小档位占比高，
斜率以相邻两档之比计并在报告中注明。源文本取自 perf_compare.CASES，仅把循环计数初值
（RP 的 n=<数> 首行、C++ 的 GN=<数> 首处）替换为档位值，语义不变。
结果追加 benchmark/scale-runtime-results.jsonl。
用法: python3 benchmark/scale_runtime.py [--cases 名单] [--runs N] [--sizes 逗号分隔]
"""
import argparse, importlib.util, json, math, os, pathlib, re, shutil, subprocess, sys, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
WORK = pathlib.Path("/tmp/rp-scale-runtime")
RESULTS = ROOT / "benchmark" / "scale-runtime-results.jsonl"
RPC_DEFAULT = str(ROOT / "build" / "bin" / "rpc")
CXX = os.environ.get("CXX") or shutil.which("clang++") or "g++"

DEFAULT_CASES = ["str_repeat_temp", "str_concat_var", "str_concat_lit_loop",
                 "str_nested_repeat_loop", "str_selfrepeat_loop", "str_concat_chain_loop",
                 "bytes_write_loop"]
DEFAULT_SIZES = [250000, 1000000, 4000000]


def rescale(src, size, cpp=False):
    pat = r"GN=(\d+)" if cpp else r"\bn=(\d+)"
    out, cnt = re.subn(pat, (lambda m: (m.group(0).split("=")[0] + "=" + str(size))), src, count=1)
    assert cnt == 1, src[:120]
    return out


def time_min(path, runs):
    best = None
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        p = subprocess.run([str(path)], capture_output=True, text=True, timeout=300)
        dt = time.perf_counter() - t0
        if p.returncode != 0:
            return None, f"rc={p.returncode}"
        if best is None or dt < best:
            best, out = dt, p.stdout
    return best, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rpc", default=RPC_DEFAULT)
    ap.add_argument("--cases", default=",".join(DEFAULT_CASES))
    ap.add_argument("--sizes", default=",".join(str(s) for s in DEFAULT_SIZES))
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--opt", default="O2", choices=["O0","O1","O2","Os","Oz"], help="后端优化级，两侧同级（默认 O2）")
    args = ap.parse_args()

    spec = importlib.util.spec_from_file_location("perf_compare", ROOT / "benchmark" / "perf_compare.py")
    pc = importlib.util.module_from_spec(spec); spec.loader.exec_module(pc)

    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    env = dict(os.environ, RP_MODULE_CACHE=str(WORK / "rpcache"))
    env["PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/bin:" + env.get("PATH", "")
    env["LD_LIBRARY_PATH"] = "/tmp/llvmroot/usr/lib/llvm-19/lib:" + env.get("LD_LIBRARY_PATH", "")
    sizes = [int(x) for x in args.sizes.split(",") if x.strip()]

    rows = []
    for name in [c for c in args.cases.split(",") if c.strip()]:
        rp_src, cpp_src, _ = pc.CASES[name]
        prev_size, prev_rp, prev_cpp = 0, 0.0, 0.0
        print(f"== {name} opt=-{args.opt}")
        print(f"{'N':>10s} {'rp(ms)':>10s} {'cpp(ms)':>10s} {'rp/cpp':>7s} {'rp_x4':>6s} {'cpp_x4':>6s} out")
        for size in sizes:
            d = WORK / f"{name}_{size}"
            d.mkdir()
            (d / "prog.rp").write_text(rescale(rp_src, size))
            (d / "prog.cpp").write_text(rescale(cpp_src, size, cpp=True))
            p = subprocess.run([args.rpc, "prog.rp", f"-{args.opt}", "-o", "rp", "--no-link-stdlib"],
                               cwd=d, env=env, capture_output=True, text=True, timeout=300)
            if p.returncode != 0:
                print(f"{name}@{size}: RP 编译失败 {p.stderr.strip()[:160]}"); continue
            c = subprocess.run([CXX, f"-{args.opt}", "-o", "cpp", "prog.cpp"], cwd=d, capture_output=True, text=True, timeout=300)
            if c.returncode != 0:
                print(f"{name}@{size}: C++ 编译失败 {c.stderr.strip()[:160]}"); continue
            tr, out_r = time_min(d / "rp", args.runs)
            tc, out_c = time_min(d / "cpp", args.runs)
            if tr is None or tc is None:
                print(f"{name}@{size}: 运行失败 rp={out_r} cpp={out_c}"); continue
            ok = out_r == out_c
            fac = size / prev_size if prev_size else 0
            def slope(cur, prv):
                return math.log(cur / prv) / math.log(fac) if prev_size and fac > 1 and prv > 0 else float("nan")
            print(f"{size:10d} {tr*1000:10.1f} {tc*1000:10.1f} {tr/tc:7.2f} {slope(tr, prev_rp):6.2f} {slope(tc, prev_cpp):6.2f} {out_r.strip()!r}{' OK' if ok else ' MISMATCH cpp=' + repr(out_c.strip())}")
            prev_size, prev_rp, prev_cpp = size, tr, tc
            rows.append({"opt": args.opt, "case": name, "N": size, "rp_ms": round(tr * 1000, 3), "cpp_ms": round(tc * 1000, 3),
                         "ratio": round(tr / tc, 4), "out_ok": ok})
    with open(RESULTS, "a", encoding="utf-8") as f:
        for row in rows:
            f.write(json.dumps(row, ensure_ascii=False) + "\n")
    print(f"results appended to {RESULTS} ({len(rows)} rows)")


if __name__ == "__main__":
    main()
