#!/usr/bin/env python3
"""rp vs C++ IR 与内存记账对照（只统计 IR 中实际出现的分配，不猜测）。

对每个 perf_compare 用例：
  - rp 前端原始 IR（rpc -O2 --emit-ir）：全局格（rpB$/rpG$/rpP$，按变量名）、
    字面量池（rpS$，按内容）、用户函数与 rpInit 的 alloca（栈）与 malloc/free 调用点（堆）；
  - clang++ -O2 优化后 IR（rp 原始 IR 再过 clang -O2 / cpp 直编 -O2）：
    全部调用目标计数、总行数（核心任务是否被折叠可直接由行数与循环块看出）；
  - clang++ -O0 IR：C++ 全局与局部 alloca 的布局（-O2 后寄存器提升看不见布局）。

类型大小按 LLVM 布局计算：i8/i16/i32/i64/i128、double/float、ptr=8、数组与
命名结构体（字段 8 字节对齐近似，与本项目类型一致）。
用法: python3 benchmark/ir_compare.py [--cases 名单] [--rpc 路径] [--json 输出文件]
"""
import argparse, importlib.util, json, os, pathlib, re, shutil, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
WORK = pathlib.Path(os.environ.get("IR_WORK", "/tmp/rp-ircompare"))
RPC_DEFAULT = str(ROOT / "build" / "bin" / "rpc")
CXX = os.environ.get("CXX") or shutil.which("clang++") or "g++"

def type_sizes(text):
    sizes = {"i1": 1, "i8": 1, "i16": 2, "i32": 4, "i64": 8, "i128": 16,
             "double": 8, "float": 4, "half": 2, "ptr": 8}
    for m in re.finditer(r"^(%\S+) = type \{([^}]*)\}", text, re.M):
        name, fields = m.group(1), m.group(2)
        total = 0
        for f in fields.split(","):
            f = f.strip()
            if f:
                total += size_of(f, sizes)
                if total % 8 and f in ("ptr", "i64", "double"):
                    total += 8 - total % 8
        sizes[name] = total
    return sizes

def size_of(ty, sizes):
    ty = ty.strip()
    m = re.match(r"\[(\d+) x (.+)\]$", ty)
    if m:
        return int(m.group(1)) * size_of(m.group(2), sizes)
    if ty in sizes:
        return sizes[ty]
    if ty.startswith("(") or ty.startswith("{"):
        inner = ty.strip("(){}")
        return sum(size_of(x, sizes) for x in inner.split(",") if x.strip())
    return 0

def globals_of(text, sizes):
    out = []
    for line in text.splitlines():
        m = re.match(r'^(@(?:"[^"]+"|[^\s=]+))\s*=', line)
        if not m:
            continue
        name = m.group(1).strip('"@')
        rhs = line.split("=", 1)[1]
        gm = re.search(r"\b(?:global|constant)\s+(.+)$", rhs)
        if not gm:
            continue
        rest = gm.group(1).strip()
        am = re.match(r"\[(\d+) x ([^\]]+)\]", rest)
        if am:
            ty = f"[{am.group(1)} x {am.group(2)}]"
        else:
            tm = re.match(r"(%[\w.$-]+|i\d+|double|float|half|ptr|\{[^}]*\})", rest)
            if not tm:
                continue
            ty = tm.group(1)
        out.append((name, ty, size_of(ty, sizes)))
    return out

def functions_of(text, sizes):
    parts = re.split(r"(?m)^(?=define )", text)
    out = []
    for part in parts:
        m = re.match(r"define[^\n@]*@((?:\"[^\"]+\")|[^\s(]+)", part)
        if not m:
            continue
        name = m.group(1).strip('"')
        allocas = []
        for am in re.finditer(r"(%[\w.$-]+)\s*=\s*alloca\s+([^,\n]+)", part):
            ty = am.group(2).strip()
            allocas.append({"name": am.group(1), "type": ty, "bytes": size_of(ty, sizes)})
        mallocs = re.findall(r"@malloc\(i64\s+([^)\s]+)", part)
        frees = len(re.findall(r"@free\(", part))
        calls = {}
        for cm in re.finditer(r"call [^@\n]*@([\w.$-]+)\(", part):
            calls[cm.group(1)] = calls.get(cm.group(1), 0) + 1
        out.append({"name": name, "allocas": allocas,
                    "stack_bytes": sum(a["bytes"] for a in allocas),
                    "malloc_args": mallocs, "free_calls": frees, "calls": calls})
    return out

def classify_rp_global(name):
    if name.startswith("rpB$") or name.startswith("rpG$") or name.startswith("rpP$"):
        return "var-cell"
    if name.startswith("rpS$"):
        return "user-literal"
    if name.startswith(".rp.s."):
        return "runtime-constant"
    if name.startswith("rpArena"):
        return "arena"
    if name.startswith("llvm."):
        return "llvm"
    return "other"

def analyze_case(name, rp_src, cpp_src, rpc, env):
    d = WORK / name
    d.mkdir(parents=True, exist_ok=True)
    (d / "prog.rp").write_text(rp_src)
    (d / "prog.cpp").write_text(cpp_src)
    r = subprocess.run([rpc, "prog.rp", "-O2", "--emit-ir", "rp.raw.ll", "-o", "rp", "--no-link-stdlib"],
                       cwd=d, env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        return {"case": name, "error": "rp compile: " + (r.stderr or r.stdout).strip()[:300]}
    subprocess.run([CXX, "-O2", "-S", "-emit-llvm", "rp.raw.ll", "-o", "rp.opt.ll"],
                   cwd=d, capture_output=True, text=True, timeout=300)
    subprocess.run([CXX, "-O2", "-S", "-emit-llvm", "prog.cpp", "-o", "cpp.opt.ll"],
                   cwd=d, capture_output=True, text=True, timeout=300)
    subprocess.run([CXX, "-O0", "-S", "-emit-llvm", "prog.cpp", "-o", "cpp.o0.ll"],
                   cwd=d, capture_output=True, text=True, timeout=300)
    raw = (d / "rp.raw.ll").read_text(encoding="utf-8", errors="replace")
    ropt = (d / "rp.opt.ll").read_text(encoding="utf-8", errors="replace") if (d / "rp.opt.ll").exists() else ""
    copt = (d / "cpp.opt.ll").read_text(encoding="utf-8", errors="replace") if (d / "cpp.opt.ll").exists() else ""
    co0 = (d / "cpp.o0.ll").read_text(encoding="utf-8", errors="replace") if (d / "cpp.o0.ll").exists() else ""
    rsizes, csizes = type_sizes(raw), type_sizes(co0)
    rglobs = {}
    for gname, ty, sz in globals_of(raw, rsizes):
        cls = classify_rp_global(gname)
        rglobs.setdefault(cls, []).append({"name": gname, "type": ty, "bytes": sz})
    rfuncs = [f for f in functions_of(raw, rsizes)
              if not f["name"].startswith("rp.rt.") and f["name"] != "main"]
    cglobs = globals_of(co0, csizes)
    cfuncs = functions_of(co0, csizes)
    def call_tally(text):
        t = {}
        for cm in re.finditer(r"call [^@\n]*@([\w.$-]+)\(", text):
            t[cm.group(1)] = t.get(cm.group(1), 0) + 1
        return t
    return {
        "case": name,
        "rp_raw_lines": raw.count("\n"),
        "rp_opt_lines": ropt.count("\n"),
        "cpp_opt_lines": copt.count("\n"),
        "rp_globals": rglobs,
        "rp_functions": rfuncs,
        "cpp_globals_o0": [{"name": n, "type": t, "bytes": s} for n, t, s in cglobs],
        "cpp_functions_o0": cfuncs,
        "rp_opt_calls": call_tally(ropt),
        "cpp_opt_calls": call_tally(copt),
    }

def show(res):
    print(f"===== {res['case']}  (raw {res.get('rp_raw_lines')} lines, rp -O2 {res.get('rp_opt_lines')}, cpp -O2 {res.get('cpp_opt_lines')})")
    if "error" in res:
        print("  ERROR", res["error"]); return
    for cls in ("var-cell", "user-literal", "runtime-constant", "arena", "other"):
        items = res["rp_globals"].get(cls, [])
        if not items:
            continue
        tot = sum(i["bytes"] for i in items)
        print(f"  RP {cls}: {len(items)} 个, 共 {tot} B")
        for i in items:
            if cls == "runtime-constant":
                continue
            print(f"    {i['name']:<42s} {i['type']:<28s} {i['bytes']} B")
    for f in res["rp_functions"]:
        print(f"  RP func {f['name']}: stack(alloca) {f['stack_bytes']} B x{len(f['allocas'])}, malloc{f['malloc_args']} free={f['free_calls']}")
        for a in f["allocas"]:
            print(f"    {a['name']:<16s} {a['type']:<24s} {a['bytes']} B")
    print("  CPP globals(O0): " + ", ".join(f"{g['name']}={g['bytes']}B" for g in res["cpp_globals_o0"] if not g["name"].startswith("llvm")))
    for f in res["cpp_functions_o0"]:
        if f["name"].startswith("_ZL") or f["name"] == "main":
            print(f"  CPP func {f['name']}: stack(alloca) {f['stack_bytes']} B x{len(f['allocas'])}, malloc{f['malloc_args']} free={f['free_calls']}")
            for a in f["allocas"]:
                print(f"    {a['name']:<16s} {a['type']:<24s} {a['bytes']} B")
    print(f"  RP -O2 calls: {res['rp_opt_calls']}")
    print(f"  CPP -O2 calls: {res['cpp_opt_calls']}")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", default="")
    ap.add_argument("--rpc", default=RPC_DEFAULT)
    ap.add_argument("--json", default="")
    args = ap.parse_args()
    spec = importlib.util.spec_from_file_location("perf_compare", ROOT / "benchmark" / "perf_compare.py")
    pc = importlib.util.module_from_spec(spec); spec.loader.exec_module(pc)
    names = [c for c in args.cases.split(",") if c.strip()] or list(pc.CASES)
    shutil.rmtree(WORK, ignore_errors=True); WORK.mkdir(parents=True)
    env = dict(os.environ, RP_MODULE_CACHE=str(WORK / "rpcache"))
    env["HOME"] = env.get("HOME", "/tmp")
    results = []
    for name in names:
        rp_src, cpp_src, _ = pc.CASES[name]
        res = analyze_case(name, rp_src, cpp_src, args.rpc, env)
        results.append(res); show(res); print(flush=True)
    if args.json:
        pathlib.Path(args.json).write_text(json.dumps(results, ensure_ascii=False, indent=1), encoding="utf-8")
        print(f"json -> {args.json}")

if __name__ == "__main__":
    main()
