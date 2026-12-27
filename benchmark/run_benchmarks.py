#!/usr/bin/env python3
"""rp 模块系统 benchmark（仅 import/module/unimport 机制）。

覆盖：深嵌套 module、导入链深度、完全无互引、树/DAG、分层全交叉边、
完全互引（循环）、不同环长、枢纽互引、自环、同根多文件合并（含万文件级）、
目录发现冷/温缓存、宽兄弟声明、重复点分导入、import/unimport 反复切换、
多文件命令行按模块名引用（与顺序无关、无隐含绑定）。
每例在子进程里以资源/超时隔离运行，崩溃（栈溢出等）如实记录为信号退出，
不中断整套测量。结果写 JSON + Markdown 汇总；生成的 .rp 用例放在 --work 下，
可用 --clean-work 删除（仓库不保存生成用例，只保存脚本与结果）。
"""
import argparse
import json
import math
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def write_files(directory, files):
    directory.mkdir(parents=True, exist_ok=True)
    total = 0
    for name, text in files.items():
        path = directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        data = text.encode("utf-8")
        path.write_bytes(data)
        total += len(data)
    return total


def graph_files(node_count, edges, main_imports):
    files = {}
    names = [f"m{i}" for i in range(node_count)]
    for i in range(node_count):
        files[f"{names[i]}.rp"] = "".join(f"import {names[j]}\n" for j in edges.get(i, []))
    files["main.rp"] = "".join(f"import {names[i]}\n" for i in main_imports)
    return files


def case(name, group, scale, builder, mode="compile", repeats=1, warmup=False, timeout=None, memory_mb=None):
    return {
        "name": name,
        "group": group,
        "scale": scale,
        "builder": builder,
        "mode": mode,
        "repeats": repeats,
        "warmup": warmup,
        "timeout": timeout,
        "memory_mb": memory_mb,
    }


def build_cases(huge_deep=0):
    cases = []
    # ---- 深嵌套：单文件 module 套娃（全名长度随深度线性增长、总存储二次） ----
    for depth in (10, 100, 1000, 5000, 10000, 20000, 50000, 100000, 500000):
        def make_deep(directory, depth=depth):
            directory.mkdir(parents=True, exist_ok=True)
            path = directory / "deep.rp"
            size = 0
            with path.open("wb") as fh:
                chunk = b"module m {"
                block = chunk * 1000
                remaining = depth
                while remaining >= 1000:
                    fh.write(block)
                    size += len(block)
                    remaining -= 1000
                if remaining:
                    fh.write(chunk * remaining)
                    size += len(chunk) * remaining
                fh.write(b"}" * depth + b"\n")
                size += depth + 1
            return {"nodes": 1, "edges": depth, "source_bytes": size, "main": "deep.rp", "depth": depth}
        # 用 compile 模式而非 scan：scan 输出逐层全名的行本身是 O(深度^2) 字节，不代表前端耗时
        cases.append(case(f"deep_nesting_{depth}", "deep_nesting", depth, make_deep,
                          repeats=3 if depth <= 1000 else 1, timeout=90))
    if huge_deep:
        def make_huge(directory, depth=huge_deep):
            directory.mkdir(parents=True, exist_ok=True)
            path = directory / "deep.rp"
            size = 0
            with path.open("wb") as fh:
                block = b"module m {" * 100000
                full, rem = divmod(depth, 100000)
                for _ in range(full):
                    fh.write(block)
                    size += len(block)
                if rem:
                    fh.write(b"module m {" * rem)
                    size += 10 * rem
                fh.write(b"}" * depth + b"\n")
                size += depth + 1
            return {"nodes": 1, "edges": depth, "source_bytes": size, "main": "deep.rp", "depth": depth}
        cases.append(case(f"deep_huge_{huge_deep}", "deep_nesting", huge_deep, make_huge,
                          timeout=45, memory_mb=2500))
    # 深嵌套变体：每层不同名（全名拼接总长更大）
    for depth in (1000, 10000):
        def make_deep_named(directory, depth=depth):
            text = "".join(f"module n{i} {{" for i in range(depth)) + "}" * depth + "\n"
            size = write_files(directory, {"deep.rp": text})
            return {"nodes": 1, "edges": depth, "source_bytes": size, "main": "deep.rp", "depth": depth}
        cases.append(case(f"deep_named_{depth}", "deep_nesting_named", depth, make_deep_named, timeout=60))
    # ---- 图类生成器 ----
    def graph_builder(node_count, edges_fn, main_all=True):
        def build(directory):
            edges = edges_fn(node_count)
            imports = list(range(node_count)) if main_all else [0]
            size = write_files(directory, graph_files(node_count, edges, imports))
            edge_count = sum(len(v) for v in edges.values())
            return {"nodes": node_count + 1, "edges": edge_count, "source_bytes": size, "main": "main.rp"}
        return build

    # 完全无互引（独立模块）
    for n in (10, 100, 1000, 5000, 20000):
        cases.append(case(f"independent_{n}", "independent", n, graph_builder(n, lambda c: {}),
                          mode="compile" if n <= 1000 else "scan", repeats=3 if n <= 100 else 1))
    cases.append(case("independent_5000_warmcache", "independent_warm", 5000,
                      graph_builder(5000, lambda c: {}), mode="scan", warmup=True))
    # 独立模块 compile 模式(冷对象): 空模块 IR 去重后冷编应贴近热编, 此例防回归
    cases.append(case("independent_compile_5000", "independent_compile", 5000,
                      graph_builder(5000, lambda c: {}), mode="compile"))
    # 导入链（深度 = N）
    for n in (10, 100, 1000, 5000, 20000, 100000):
        cases.append(case(f"chain_{n}", "chain", n,
                          graph_builder(n, lambda c: {i: [i + 1] for i in range(c - 1)}, main_all=False),
                          mode="compile" if n <= 1000 else "scan"))
    # 二叉树形 DAG
    for n in (100, 1000, 10000):
        def tree_edges(c):
            edges = {}
            for i in range(c):
                kids = [k for k in (2 * i + 1, 2 * i + 2) if k < c]
                if kids:
                    edges[i] = kids
            return edges
        cases.append(case(f"tree_{n}", "tree_dag", n, graph_builder(n, tree_edges, main_all=False),
                          mode="compile" if n <= 1000 else "scan"))
    # 分层全交叉 DAG：每层每节点 import 下一层全部节点
    for layers, width in ((2, 10), (5, 20), (10, 30), (20, 50), (10, 100)):
        def layered_edges(c, layers=layers, width=width):
            edges = {}
            for layer in range(layers - 1):
                for w in range(width):
                    i = layer * width + w
                    edges[i] = [(layer + 1) * width + k for k in range(width)]
            return edges
        n = layers * width
        cases.append(case(f"layered_{layers}x{width}", "layered_complete_dag", n,
                          graph_builder(n, layered_edges, main_all=False), mode="scan"))
    # 完全 DAG（i import 所有 j>i）
    for n in (10, 50, 100, 200, 300):
        cases.append(case(f"complete_dag_{n}", "complete_dag", n,
                          graph_builder(n, lambda c: {i: list(range(i + 1, c)) for i in range(c - 1)}),
                          mode="scan"))
    # 最大 DAG（传递竞赛图）：节点 i 同时 import 前面全部 i-1 个节点（边 j->i, j<i），
    # 边数 = n(n-1)/2；每边至少驻留一份依赖记录，scan 输出亦含全部边行。1000 档本机实测
    # 13.4s/RSS 735MB（约 1.5KB/边），矩阵上限取 800（约 470MB）以兼顾其他机器内存。
    for n in (100, 300, 600, 800):
        cases.append(case(f"maximal_dag_{n}", "maximal_dag", n,
                          graph_builder(n, lambda c: {i: list(range(i)) for i in range(c)}),
                          mode="scan", timeout=180 if n >= 600 else 60))
    # 完全互引（有向完全图，无自环）：必为循环
    for n in (10, 50, 100, 200, 300):
        cases.append(case(f"complete_mutual_{n}", "complete_mutual", n,
                          graph_builder(n, lambda c: {i: [j for j in range(c) if j != i] for i in range(c)}),
                          mode="scan"))
    # 环长 = N 的单环
    for n in (10, 100, 1000, 5000, 20000):
        cases.append(case(f"ring_{n}", "ring_cycle", n,
                          graph_builder(n, lambda c: {i: [i + 1] for i in range(c - 1)} | {c - 1: [0]}),
                          mode="scan"))
    # 头部短环 + 后续长链：环长 k 变化、总量固定 5000 左右
    for k in (2, 10, 100, 1000, 4000):
        def head_edges(c, k=k):
            edges = {i: [i + 1] for i in range(c - 1)}
            edges[k - 1] = [0, k] if k < c else [0]
            return edges
        cases.append(case(f"headcycle_k{k}_n5000", "head_cycle", k,
                          graph_builder(5000, head_edges, main_all=False), mode="scan"))
    # 双簇完全互引（先命中第一簇的环）
    for a, b in ((10, 10), (50, 50), (100, 200)):
        def two_cluster(c, a=a):
            edges = {}
            for i in range(a):
                edges[i] = [j for j in range(a) if j != i]
            for i in range(a, c):
                edges[i] = [j for j in range(a, c) if j != i]
            return edges
        cases.append(case(f"two_clusters_{a}_{b}", "two_cluster_mutual", a + b,
                          graph_builder(a + b, two_cluster), mode="scan"))
    # 枢纽互引：hub import 全部叶、叶 import hub（环长 2）
    for n in (100, 1000, 10000, 20000):
        def hub_edges(c):
            edges = {0: list(range(1, c))}
            for i in range(1, c):
                edges[i] = [0]
            return edges
        cases.append(case(f"hub_mutual_{n}", "hub_mutual", n,
                          graph_builder(n, hub_edges, main_all=False), mode="scan"))
    # 自环 + 大量独立节点
    for n in (100, 5000):
        cases.append(case(f"self_import_n{n}", "self_import", n,
                          graph_builder(n, lambda c: {0: [0]}), mode="scan"))
    # 一向完全二部（上簇全 import 下簇，无环）
    for a, b in ((20, 20), (50, 100), (100, 100)):
        def bip_edges(c, a=a):
            return {i: list(range(a, c)) for i in range(a)}
        cases.append(case(f"bipartite_oneway_{a}x{b}", "bipartite_oneway_dag", a + b,
                          graph_builder(a + b, bip_edges), mode="scan"))
    # 同一模块被重复 import 很多次
    def repeated_builder(directory):
        size = write_files(directory, {"m0.rp": "", "main.rp": "import m0\n" * 10000})
        return {"nodes": 2, "edges": 10000, "source_bytes": size, "main": "main.rp"}
    cases.append(case("repeated_import_10000", "repeated_import", 10000, repeated_builder, mode="scan"))
    # 同根命名模块多文件合并：F 个文件各声明 module std 的一个子模块
    for files_count, per_file in ((100, 1), (500, 2), (2000, 1), (5000, 1), (20000, 1)):
        def same_root_builder(directory, files_count=files_count, per_file=per_file):
            files = {}
            imports = []
            for f in range(files_count):
                parts = []
                for j in range(per_file):
                    child = f"c{f}_{j}"
                    parts.append(f"↑ module {child} {{}}")
                    imports.append(f"import std.{child}\n")
                files[f"f{f}.rp"] = "module std { " + " ".join(parts) + " }\n"
            files["main.rp"] = "".join(imports)
            size = write_files(directory, files)
            return {"nodes": files_count + 1, "edges": files_count * per_file,
                    "source_bytes": size, "main": "main.rp"}
        cases.append(case(f"same_root_files{files_count}x{per_file}", "same_root_merge",
                          files_count * per_file, same_root_builder, mode="scan", timeout=60))
    # 目录发现：目标声明在字典序最后的文件；冷缓存每次重扫 peek，温缓存指纹命中
    for count in (1000, 5000, 20000):
        def discovery_builder(directory, count=count):
            files = {f"f{i:05d}.rp": "" for i in range(count)}
            files["zz_target.rp"] = "module target { ↑ module leaf {} }\n"
            files["main.rp"] = "import target.leaf\n"
            size = write_files(directory, files)
            return {"nodes": count + 2, "edges": 1, "source_bytes": size, "main": "main.rp"}
        cases.append(case(f"discovery_cold_{count}", "discovery_cold", count, discovery_builder,
                          mode="compile", timeout=120))
        cases.append(case(f"discovery_warm_{count}", "discovery_warm", count, discovery_builder,
                          mode="compile", warmup=True, timeout=120))
    # 宽兄弟声明: 单文件一个父模块下万级子模块(父 children 表的查找/插入/序列化)
    for count in (10000, 100000):
        def wide_builder(directory, count=count):
            text = "module root {\n" + "".join(f"↑ module c{i} {{}}\n" for i in range(count)) + "}\n"
            size = write_files(directory, {"a.rp": text})
            return {"nodes": 1, "edges": count, "source_bytes": size, "main": "a.rp"}
        cases.append(case(f"wide_siblings_{count}", "wide_siblings", count, wide_builder,
                          mode="compile", timeout=120))
    # 单文件万级顶层兄弟声明(根 children 表)
    for count in (100000,):
        def topsib_builder(directory, count=count):
            text = "".join(f"module top{i} {{}}\n" for i in range(count))
            size = write_files(directory, {"a.rp": text})
            return {"nodes": 1, "edges": count, "source_bytes": size, "main": "a.rp"}
        cases.append(case(f"top_siblings_{count}", "wide_siblings", count, topsib_builder,
                          mode="compile", timeout=120))
    # import/unimport 反复切换(绑定增删循环)
    def toggle_builder(directory):
        size = write_files(directory, {"m0.rp": "", "main.rp": "import m0\nunimport m0\n" * 25000})
        return {"nodes": 2, "edges": 50000, "source_bytes": size, "main": "main.rp"}
    cases.append(case("toggle_import_50000", "toggle", 50000, toggle_builder, mode="scan"))
    # 同一深点分全名被重复 import 万次(前缀链行走 + 依赖去重的重复成本)
    def deepdotted_builder(directory):
        depth = 200
        decl = "module n0 {" + "".join(f"↑ module n{i} {{" for i in range(1, depth)) + "}" * depth + "\n"
        dotted = ".".join(f"n{i}" for i in range(depth))
        size = write_files(directory, {"a.rp": decl, "main.rp": f"import {dotted}\n" * 5000})
        return {"nodes": 2, "edges": 5000, "source_bytes": size, "main": "main.rp"}
    cases.append(case("deep_dotted_repeat_200x5000", "deep_dotted_repeat", 5000, deepdotted_builder, mode="scan"))
    # 多文件命令行按模块名引用: 与顺序无关、无隐含绑定(此前顺序绑定的回归守卫)
    def multi_builder(files, args):
        def build(directory):
            size = write_files(directory, files)
            return {"nodes": len(files), "edges": 0, "source_bytes": size, "main": "主.rp", "args": args}
        return build
    cases.append(case("multi_arg_crossdir_import", "multi_arg", 3,
                      multi_builder({"主.rp": "", "甲.rp": "import 乙\n", "sub/乙.rp": ""}, ["甲.rp", "sub/乙.rp"]),
                      mode="scan"))
    cases.append(case("multi_arg_reverse_import", "multi_arg", 3,
                      multi_builder({"主.rp": "import 乙\n", "甲.rp": "", "sub/乙.rp": ""}, ["甲.rp", "sub/乙.rp"]),
                      mode="scan"))
    cases.append(case("multi_arg_mutual_cycle", "multi_arg", 3,
                      multi_builder({"主.rp": "", "甲.rp": "import 乙\n", "sub/乙.rp": "import 甲\n"}, ["甲.rp", "sub/乙.rp"]),
                      mode="scan"))
    cases.append(case("multi_arg_no_implicit_binding", "multi_arg", 3,
                      multi_builder({"主.rp": "", "甲.rp": "unimport 乙\n", "sub/乙.rp": ""}, ["甲.rp", "sub/乙.rp"]),
                      mode="scan"))
    # 引号路径导入(其他目录文件): 相对导入者文件解析, .rp 可省略; 已加载文件按名跨目录引用
    def path_builder(files, args):
        def build(directory):
            size = write_files(directory, files)
            return {"nodes": len(files), "edges": 0, "source_bytes": size, "main": "主.rp", "args": args}
        return build
    cases.append(case("quoted_path_subdir_import", "quoted_path", 2,
                      path_builder({"主.rp": "g=import \"sub/乙.rp\"\n", "sub/乙.rp": ""}, []),
                      mode="scan"))
    cases.append(case("quoted_path_noext_parent", "quoted_path", 3,
                      path_builder({"主.rp": "甲=import \"x/甲.rp\"\n", "x/甲.rp": "e=import \"../sub/乙\"\n", "sub/乙.rp": ""}, []),
                      mode="scan"))
    cases.append(case("quoted_path_cycle", "quoted_path", 3,
                      path_builder({"主.rp": "a=import \"x/a1.rp\"\n", "x/a1.rp": "b=import \"a2.rp\"\n", "x/a2.rp": "a=import \"a1.rp\"\n"}, []),
                      mode="scan"))
    cases.append(case("loaded_by_name_crossdir", "quoted_path", 3,
                      path_builder({"主.rp": "e=import \"sub/乙.rp\"\nimport 甲\n", "y/甲.rp": "import 乙\n", "sub/乙.rp": ""}, ["y/甲.rp"]),
                      mode="scan"))
    # 模块段落隔离/禁令/依赖求值(M1-M3): 段落绑定、不能导入自己、子模块禁导入直系父模块、兄弟全名导入、点分依赖内动作求值、点分间接环
    cases.append(case("segment_roundtrip_ok", "module_segment", 1,
                      path_builder({"主.rp": "module 一{import \"几何.rp\"\nunimport 几何}\n", "几何.rp": ""}, []),
                      mode="scan"))
    cases.append(case("segment_cross_unimport_error", "module_segment", 1,
                      path_builder({"主.rp": "module 一{import 几何}\nmodule 二{unimport 几何}\n", "几何.rp": ""}, []),
                      mode="scan"))
    cases.append(case("segment_nested_penetration_error", "module_segment", 1,
                      path_builder({"主.rp": "module 一{import 几何\nmodule 子{unimport 几何}}\n", "几何.rp": ""}, []),
                      mode="scan"))
    cases.append(case("module_self_import_error", "module_segment", 1,
                      path_builder({"主.rp": "module std{import std}\n"}, []),
                      mode="scan"))
    cases.append(case("module_direct_parent_import_error", "module_segment", 1,
                      path_builder({"主.rp": "module std{↑ module hello{import std}}\n"}, []),
                      mode="scan"))
    cases.append(case("module_sibling_import_ok", "module_segment", 1,
                      path_builder({"主.rp": "module std{↑ module 甲{}\n↑ module 乙{import std.甲}}\n"}, []),
                      mode="scan"))
    cases.append(case("dotted_dep_internal_error", "module_segment", 1,
                      path_builder({"主.rp": "import std.hello\n", "a.rp": "module std{↑ module hello{unimport 几何}}\n", "几何.rp": ""}, []),
                      mode="scan"))
    cases.append(case("dotted_indirect_cycle", "module_segment", 1,
                      path_builder({"主.rp": "import A\n", "a.rp": "module A{import B}\n", "b.rp": "module B{import C}\n", "c.rp": "module C{import A}\n"}, []),
                      mode="scan"))

    return cases


def run_one(rpc, case_dir, meta, spec, cache_dir, jobs, timeout):
    main = str(case_dir / meta["main"])
    env = dict(os.environ)
    env["RP_MODULE_CACHE"] = str(cache_dir)
    extra = [str(case_dir / a) for a in meta.get("args", [])]
    if spec["mode"] == "scan":
        cmd = [str(rpc), "--scan", main, *extra]
    else:
        cmd = [str(rpc), main, *extra, "-o", str(case_dir / "out.so"), "--no-link-stdlib", "--jobs", str(jobs)]
    preexec = None
    if spec.get("memory_mb"):
        limit = int(spec["memory_mb"]) * 1024 * 1024
        def preexec():
            import resource
            resource.setrlimit(resource.RLIMIT_AS, (limit, limit))
    start = time.perf_counter()
    out_path = case_dir / f"out-{os.getpid()}.txt"
    try:
        with out_path.open("wb") as out_fh:
            proc = subprocess.run(cmd, stdout=out_fh, stderr=subprocess.PIPE, text=True, timeout=timeout,
                                  env=env, preexec_fn=preexec)
        seconds = time.perf_counter() - start
        rc = proc.returncode
        first_line = (proc.stderr.strip().splitlines() or [""])[0]
        outcome = "success" if rc == 0 else ("crash_signal" if rc < 0 else "error")
        return {"seconds": round(seconds, 6), "exit_code": rc, "outcome": outcome, "message": first_line[:200]}
    except subprocess.TimeoutExpired:
        return {"seconds": round(time.perf_counter() - start, 6), "exit_code": None,
                "outcome": "timeout", "message": f"超过 {timeout}s 已终止"}
    finally:
        out_path.unlink(missing_ok=True)


def measure_case(rpc, spec, work_root, jobs, default_timeout):
    case_dir = work_root / spec["name"]
    if case_dir.exists():
        import shutil
        shutil.rmtree(case_dir)
    meta = spec["builder"](case_dir)
    timeout = spec["timeout"] or default_timeout
    runs = []
    if spec["warmup"]:
        warm_cache = case_dir / "cache"
        run_one(rpc, case_dir, meta, spec, warm_cache, jobs, timeout)  # 预热（不计时入结果的首次）
        runs.append(run_one(rpc, case_dir, meta, spec, warm_cache, jobs, timeout))
    else:
        for repeat in range(spec["repeats"]):
            cache_dir = case_dir / f"cache{repeat}"
            runs.append(run_one(rpc, case_dir, meta, spec, cache_dir, jobs, timeout))
    times = [r["seconds"] for r in runs]
    result = {
        "case": spec["name"],
        "group": spec["group"],
        "scale": spec["scale"],
        "mode": spec["mode"],
        "nodes": meta["nodes"],
        "edges": meta["edges"],
        "source_bytes": meta["source_bytes"],
        "depth": meta.get("depth"),
        "seconds": round(statistics.median(times), 6),
        "runs": runs,
        "outcome": runs[-1]["outcome"],
        "exit_code": runs[-1]["exit_code"],
        "message": runs[-1]["message"],
    }
    return result


def slope(points):
    pts = [(math.log(s), math.log(t)) for s, t in points if s > 0 and t > 0]
    if len(pts) < 3:
        return None
    n = len(pts)
    mx = sum(p[0] for p in pts) / n
    my = sum(p[1] for p in pts) / n
    den = sum((p[0] - mx) ** 2 for p in pts)
    if den == 0:
        return None
    return sum((p[0] - mx) * (p[1] - my) for p in pts) / den


def write_summary(results, path, env_info):
    lines = [
        "# benchmark 汇总",
        "",
        f"- rpc: `{env_info['rpc']}`，jobs={env_info['jobs']}，CPU 核数={env_info['cpus']}",
        "- 时间为子进程墙钟（含进程启动）；compile 模式含后端编空模块对象与链接，scan 模式只测前端解析/查找/图。",
        "- outcome: success / error（预期内拒绝，如环）/ crash_signal（信号，如栈溢出）/ timeout。",
        "",
    ]
    groups = {}
    for r in results:
        groups.setdefault(r["group"], []).append(r)
    for group in sorted(groups):
        rows = sorted(groups[group], key=lambda r: (r["scale"], r["case"]))
        lines.append(f"## {group}")
        lines.append("")
        lines.append("| case | scale | nodes | edges | bytes | mode | 秒 | outcome | exit |")
        lines.append("|---|---|---|---|---|---|---|---|---|")
        for r in rows:
            lines.append(
                f"| {r['case']} | {r['scale']} | {r['nodes']} | {r['edges']} | {r['source_bytes']} "
                f"| {r['mode']} | {r['seconds']:.3f} | {r['outcome']} | {r['exit_code']} |"
            )
        ok = [(r["scale"], r["seconds"]) for r in rows if r["outcome"] == "success"]
        s = slope(ok)
        if s is not None:
            lines.append("")
            lines.append(f"对数-对数拟合斜率（仅 success 点，粗略复杂度指数）: {s:.2f}")
        bad = [(r["scale"], r["outcome"]) for r in rows if r["outcome"] != "success"]
        if bad:
            lines.append("")
            lines.append("非 success 点: " + ", ".join(f"{v}={o}" for v, o in bad))
        lines.append("")
    path.write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description="rp 模块系统 benchmark")
    parser.add_argument("--rpc", default=str(ROOT / "build" / "bin" / "rpc"))
    parser.add_argument("--work", default=str(Path(__file__).resolve().parent / "work"))
    parser.add_argument("--results", default=str(Path(__file__).resolve().parent / "results.json"))
    parser.add_argument("--summary", default=str(Path(__file__).resolve().parent / "summary.md"))
    parser.add_argument("--group", action="append", default=[])
    parser.add_argument("--only-case", default="")
    parser.add_argument("--timeout", type=float, default=30.0)
    parser.add_argument("--jobs", type=int, default=min(2, os.cpu_count() or 1))
    parser.add_argument("--huge-deep", type=int, default=0)
    parser.add_argument("--append-results", action="store_true")
    parser.add_argument("--clean-work", action="store_true")
    args = parser.parse_args()

    rpc = Path(args.rpc)
    if not rpc.exists():
        print(f"找不到 rpc: {rpc}", file=sys.stderr)
        return 2
    work_root = Path(args.work)
    work_root.mkdir(parents=True, exist_ok=True)
    cases = build_cases(args.huge_deep)
    if args.group:
        wanted = {g for item in args.group for g in item.split(",")}
        cases = [c for c in cases if c["group"] in wanted]
    if args.only_case:
        cases = [c for c in cases if args.only_case in c["name"]]
    results = []
    if args.append_results and Path(args.results).exists():
        results = json.loads(Path(args.results).read_text(encoding="utf-8"))
    for spec in cases:
        print(f"[bench] {spec['name']} ...", flush=True)
        result = measure_case(rpc, spec, work_root, args.jobs, args.timeout)
        results.append(result)
        print(f"        {result['seconds']:.3f}s outcome={result['outcome']} exit={result['exit_code']}", flush=True)
        if args.clean_work:
            import shutil
            shutil.rmtree(work_root / spec["name"], ignore_errors=True)
    results_path = Path(args.results)
    results_path.write_text(json.dumps(results, ensure_ascii=False, indent=1), encoding="utf-8")
    env_info = {"rpc": str(rpc), "jobs": args.jobs, "cpus": os.cpu_count()}
    write_summary(results, Path(args.summary), env_info)
    print(f"结果: {results_path}，汇总: {args.summary}，共 {len(results)} 例")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
