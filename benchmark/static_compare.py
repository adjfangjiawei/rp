#!/usr/bin/env python3
import re, subprocess, pathlib, sys

DATA_SECS = {".rodata", ".data.rel.ro", ".data", ".bss", ".tdata", ".tbss", ".sdata", ".sbss"}

def sections(path):
    out = subprocess.run(["readelf", "-W", "-S", str(path)], capture_output=True, text=True).stdout
    secs = {}
    order = []
    for line in out.splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+\S*\s+\S*\s+\S*\s+(\d+)", line)
        if m:
            name, _typ, addr, _off, size, _es, al = m.groups()
            secs[name] = {"size": int(size, 16), "align": int(al), "addr": int(addr, 16)}
            order.append(name)
    return secs

def symbols(path):
    out = subprocess.run(["readelf", "-W", "-s", str(path)], capture_output=True, text=True).stdout
    secs = sections(path)
    by_idx = {}
    # section index -> name via readelf -S order
    outS = subprocess.run(["readelf", "-W", "-S", str(path)], capture_output=True, text=True).stdout
    idx = 0
    for line in outS.splitlines():
        m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)", line)
        if m:
            by_idx[int(m.group(1))] = m.group(2)
    syms = []
    for line in out.splitlines():
        m = re.match(r"\s*\d+:\s+([0-9a-f]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S.*)$", line)
        if not m:
            continue
        val, size, _typ, bind, vis, ndx, name = m.groups()
        if ndx == "UND" or ndx == "ABS" or ndx == "COM":
            continue
        sec = by_idx.get(int(ndx), "?") if ndx.isdigit() else ndx
        if sec not in DATA_SECS:
            continue
        name = name.split("@")[0].strip()
        syms.append({"name": name, "size": int(size), "addr": int(val, 16), "sec": sec})
    syms.sort(key=lambda s: s["addr"])
    return secs, syms

def classify_rp(name):
    if name.startswith("rpArena$off"): return "arena-off"
    if name.startswith("rpArena$mem"): return "arena-mem"
    if name.endswith("$sb"): return "companion-ptr"
    if name.endswith("$sc"): return "companion-cap"
    if name.startswith("rpS$"): return "user-literal"
    if name.startswith("rpB$"): return "block-cell"
    if name.startswith("rpG$"): return "true-global-cell"
    if name.startswith("rpP$"): return "private-cell"
    if name.startswith(".rp."): return "runtime-const"
    if name.startswith("__odr"): return "odr"
    return "other"

def classify_cpp(name):
    if re.match(r"^G[A-Z0-9_]*$", name): return "user-global"
    if name.startswith(".L") or name.startswith(".str"): return "user-literal"
    if "_Z" in name or name.startswith("_ZTV") or name.startswith("_ZTI") or name.startswith("_ZTS"): return "variant-meta"
    return "other"

def analyze(path, kind):
    secs, syms = symbols(path)
    tot = sum(secs[s]["size"] for s in DATA_SECS if s in secs)
    cls = classify_rp if kind == "rp" else classify_cpp
    agg = {}
    for s in syms:
        c = cls(s["name"])
        a = agg.setdefault(c, {"n": 0, "bytes": 0})
        a["n"] += 1; a["bytes"] += s["size"]
    return {"secs": secs, "syms": syms, "total": tot, "agg": agg}

def show(case):
    d = pathlib.Path("/tmp/rp-perfcompare") / case
    print(f"===== {case}")
    for exe, kind in [("rp", "rp"), ("cpp", "cpp"), ("cppvar", "var")]:
        p = d / exe
        if not p.exists():
            continue
        a = analyze(p, "rp" if kind == "rp" else "cpp")
        secstr = " ".join(f"{s}={a['secs'][s]['size']}(al{a['secs'][s]['align']})" for s in sorted(DATA_SECS) if s in a["secs"] and a["secs"][s]["size"])
        print(f"-- {exe}: static_total={a['total']}  {secstr}")
        for c, v in sorted(a["agg"].items()):
            print(f"     {c:18s} n={v['n']:3d} bytes={v['bytes']}")
    # symbol detail for rp and cpp
    for exe, kind in [("rp", "rp"), ("cpp", "cpp")]:
        p = d / exe
        if not p.exists(): continue
        a = analyze(p, kind)
        cls = classify_rp if kind=="rp" else classify_cpp
        print(f"  [{exe} syms by addr]")
        for s in a["syms"]:
            c = cls(s["name"])
            if c in ("other",) and kind=="cpp" and not re.match(r"^G[A-Z0-9_]*$", s["name"]):
                continue
            print(f"    {s['sec']:12s} {s['name']:28s} size={s['size']:5d} addr%16={s['addr']%16} ({c})")


def summary_all():
    base = pathlib.Path("/tmp/rp-perfcompare")
    cases = sorted(p.name for p in base.iterdir() if p.is_dir() and (p / "rp").exists())
    print(f"{'case':24s} {'RPtot':>9s} {'CPPtot':>7s} {'VARtot':>7s} | RP classes | CPP user-globals")
    for case in cases:
        d = base / case
        def tot(exe, kind):
            p = d / exe
            if not p.exists(): return None, None
            a = analyze(p, kind)
            return a["total"], a["agg"]
        tr, ar = tot("rp", "rp"); tc, ac = tot("cpp", "cpp"); tv, av = tot("cppvar", "cpp")
        def fmt(agg):
            if not agg: return "-"
            return ",".join(f"{k}:{v['n']}x{v['bytes']}" for k, v in sorted(agg.items()) if k != "other")
        print(f"{case:24s} {tr:9d} {tc:7d} {(('%7d' % tv) if tv is not None else '      -')} | {fmt(ar)} | {fmt(ac)}" + (f" || var:{fmt(av)}" if av else ""))

if __name__ == "__main__":
    if len(sys.argv) > 1:
        for c in sys.argv[1:]:
            show(c)
    else:
        summary_all()
