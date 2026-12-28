#!/usr/bin/env python3
"""函数相关 benchmark 矩阵（--scan 冷/热、编 .so 冷），测墙钟与峰值 RSS。

用法: RP_RPC=/path/to/rpc python3 bench_fn.py <label> [scenario子串过滤]
结果写到同目录 results-<label>.jsonl。缓存目录在本目录下（RP_MODULE_CACHE），不用系统临时区。
"""
import json, os, pathlib, subprocess, sys, threading, time

RPC = os.environ.get('RP_RPC', '/home/user/rp-refactor/build/bin/rpc')
BASE = pathlib.Path(__file__).resolve().parent
WORK = BASE / '_bench'
SCEN = WORK / 'scenarios'
CACHE = WORK / 'cache'
LABEL = sys.argv[1] if len(sys.argv) > 1 else 'run'
FILTER = sys.argv[2] if len(sys.argv) > 2 else ''


def gen(name, files):
    d = SCEN / name
    d.mkdir(parents=True, exist_ok=True)
    for fn, txt in files.items():
        p = d / fn
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(txt)
    return d


def measure(name, mode, files, entry, expect_rc=0):
    d = gen(name, files)
    cache = CACHE / (f'{name}-scan' if mode.startswith('scan') else f'{name}-{mode}')  # scan 与 scan-warm 共用同一缓存（第二次即接口命中）
    env = dict(os.environ, RP_MODULE_CACHE=str(cache))
    args = [RPC]
    if mode.startswith('scan'):
        args.append('--scan')
    args += [str(d / e) for e in entry]
    if mode == 'so':
        args += ['-o', str(d / 'out.so'), '--no-link-stdlib']
    elif mode == 'so4':
        args += ['-o', str(d / 'out.so'), '--no-link-stdlib', '--jobs', '4']
    elif mode == 'exe':
        args += ['-o', str(d / 'prog'), '--no-link-stdlib']
    peak = [0]

    def poller(p):
        while p.poll() is None:
            try:
                for line in pathlib.Path(f'/proc/{p.pid}/status').read_text().splitlines():
                    if line.startswith('VmRSS:'):
                        peak[0] = max(peak[0], int(line.split()[1]))
            except Exception:
                pass
            time.sleep(0.005)

    t0 = time.perf_counter()
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, env=env, cwd=d)
    th = threading.Thread(target=poller, args=(p,), daemon=True)
    th.start()
    _, err = p.communicate()
    dt = time.perf_counter() - t0
    th.join(timeout=1)
    ok = p.returncode == expect_rc
    print(f'{name:28s} {mode:6s} {dt:8.3f}s rss={peak[0]/1024:8.1f}MB rc={p.returncode} {"OK" if ok else "FAIL " + (err.strip().splitlines() or [""])[0][:80]}', flush=True)
    return {'scenario': name, 'mode': mode, 'sec': round(dt, 3), 'rssMB': round(peak[0] / 1024, 1), 'rc': p.returncode, 'ok': ok}


def scenario(name, files, entry, modes=('scan', 'scan-warm', 'so'), expect_rc=0):
    if FILTER and FILTER not in name:
        return []
    out = []
    for m in modes:
        if m == 'scan-warm':
            # 同缓存第二次 --scan（接口命中）
            out.append(measure(name, m, files, entry, expect_rc))
        else:
            # 换一个新缓存目录实现冷启动：名字带 cold 后缀与 warm 共用同一基础缓存的第一次
            out.append(measure(name, m, files, entry, expect_rc))
    return out


results = []


def decl(n):
    return {'m.rp': ''.join(f'↑ f{i}{{}}' + chr(10) for i in range(n))}


def fanout(n):
    body = ''.join(f'f{i}()' + chr(10) for i in range(n))
    defs = ''.join(f'f{i}{{}}' + chr(10) for i in range(n))
    return {'m.rp': f'↑ run{{{body}}}' + chr(10) + defs + 'run()' + chr(10)}


def tournament(n):
    parts = []
    for i in range(n):
        calls = ''.join(f'f{j}()' + chr(10) for j in range(i))
        parts.append(f'↑ f{i}{{{calls}}}' + chr(10))
    return {'m.rp': ''.join(parts)}


def chain(n):
    parts = []
    for i in range(n):
        nxt = f'f{i+1}()' + chr(10) if i + 1 < n else ''
        parts.append(f'↑ f{i}{{{nxt}}}' + chr(10))
    return {'m.rp': ''.join(parts)}


def nestdef(depth):
    opens = ''.join(f'a{i}{{' + chr(10) for i in range(depth))
    return {'m.rp': opens + '}' * depth + chr(10)}


def nestseg(depth):
    txt = ''.join(f'module a{i}{{' for i in range(depth)) + '↑ f{}' + '}' * depth
    return {'m.rp': txt + chr(10)}


def deepreexport(shape, n):
    # 单文件 R.L0..Ln 逐级再导出链（whole=整模块 ↑import，member=逐级成员 ↑import M.x），
    # 末端成员导入；深度过万时成员解析/面求值的递归实现会栈溢出，迭代实现须线性栈外推。
    var = shape.startswith('var')
    head = '↑x = false' if var else '↑f {}'
    if shape.endswith('member'):
        m = 'x' if var else 'f'
        body = ''.join(f'↑ module L{i} {{ ↑import R.L{i-1}.{m} }}' + chr(10) for i in range(1, n + 1))
    else:
        body = ''.join(f'↑ module L{i} {{ ↑import R.L{i-1} }}' + chr(10) for i in range(1, n + 1))
    tail = f'import R.L{n}.x as v' + chr(10) if var else f'import R.L{n}.f' + chr(10)
    txt = 'module R {' + chr(10) + f'↑ module L0 {{ {head} }}' + chr(10) + body + '}' + chr(10) + tail
    return {'main.rp': txt}, ['main.rp']


def crossfanin(mods, per):
    files = {}
    for mi in range(mods):
        body = ''.join(f'↑ f{j}{{}}' + chr(10) for j in range(per))
        files[f'm{mi}.rp'] = f'module M{mi}{{' + body + '}'
    main = ''.join(f'import M{mi}' + chr(10) for mi in range(mods))
    main += ''.join(f'M{mi}.f{j}()' + chr(10) for mi in range(mods) for j in range(per))
    files['main.rp'] = main
    return files, ['main.rp'] + [f'm{mi}.rp' for mi in range(mods)]


def importfunc(k):
    defs = ''.join(f'↑ f{j}{{}}' + chr(10) for j in range(k))
    main = ''.join(f'import M.f{j}' + chr(10) for j in range(k))
    main += ''.join(f'f{j}()' + chr(10) for j in range(k))
    return {'main.rp': main, 'a.rp': 'module M{' + defs + '}'}, ['main.rp', 'a.rp']


def topcalls(n):
    txt = ''.join(f'f{i}{{}}' + chr(10) + f'f{i}' + chr(10) for i in range(n))
    return {'m.rp': txt}


def vardecl(n):
    # n 个段落块：每块真全局声明、块内函数先读后写绑外层、局部声明与专有变量（#20）
    parts = []
    for i in range(n):
        parts.append(f'module S{i}{{global a{i}=false' + chr(10) +
                     f'↑ f{i}{{b=a{i}' + chr(10) + f'a{i}=true' + chr(10) +
                     f'c{i};' + chr(10) + f'global own{i}=true' + chr(10) + 'own' + str(i) + '=b' + chr(10) + '}' + chr(10) + '}' + chr(10))
    return {'m.rp': ''.join(parts)}


def varbody(n):
    # 单函数体内 n 组变量语句洪流：局部声明、引用赋值、交叉读写
    lines = []
    for i in range(n):
        lines.append(f'v{i};')
        lines.append(f'v{i}=true')
        lines.append(f'w{i}=v{i}')
    return {'m.rp': '↑ run{' + chr(10) + chr(10).join(lines) + chr(10) + '}' + chr(10) + 'run()' + chr(10)}


def varglobal(n):
    # 单段落 n 个真全局 + n 个函数各先读一个真全局（快照可见性面积）
    parts = ['module M{' + chr(10)]
    for i in range(n):
        parts.append(f'global a{i}=false' + chr(10))
    for i in range(n):
        parts.append(f'↑ f{i}{{b=a{i}' + chr(10) + '}' + chr(10))
    parts.append('}' + chr(10))
    return {'m.rp': ''.join(parts)}


def vardotted(n):
    # n 个文件各导出一个真全局，主文件逐个点分读入并写本块变量
    files = {}
    for i in range(n):
        files[f'm{i}.rp'] = f'module M{i}{{↑a=true}}' + chr(10)
    main = []
    for i in range(n):
        main.append(f'import M{i}' + chr(10))
    for i in range(n):
        main.append(f'x{i}=M{i}.a' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def varchain(n):
    # 单函数内 n 局部变量链式引用赋值
    lines = ['v0=true']
    for i in range(1, n):
        lines.append(f'v{i}=v{i-1}')
    return {'m.rp': '↑ run{' + chr(10) + chr(10).join(lines) + chr(10) + '}' + chr(10) + 'run()' + chr(10)}


def varimportdep(n):
    # n 个独立函数的单导入（绑定扫描 + 依赖闭包面积）
    defs = ['module M{global a=false' + chr(10)]
    for i in range(n):
        defs.append(f'↑ f{i}{{}}' + chr(10))
    defs.append('}' + chr(10))
    main = []
    for i in range(n):
        main.append(f'import M.f{i}' + chr(10))
    for i in range(n):
        main.append(f'f{i}()' + chr(10))
    return {'m.rp': ''.join(defs), 'main.rp': ''.join(main)}, ['main.rp', 'm.rp']


def varall(n):
    # n 组混合形态段落：真全局/块变量/专有/extern/点分/嵌套段（#20 全表单文件名）
    parts = []
    for i in range(n):
        parts.append(f'module S{i}{{global a{i}=false' + chr(10) +
                     f'b{i}=true' + chr(10) +
                     f'↑ f{i}{{extern a{i}' + chr(10) + f'a{i}=true' + chr(10) +
                     f'global own{i}=true' + chr(10) + f'own{i}=b{i}' + chr(10) +
                     f'x{i}=a{i}' + chr(10) + '}' + chr(10) +
                     f'↑ module sub{i}{{↑ y{i}=true}}' + chr(10) +
                     f'↑ g{i}{{z{i}=S{i}.sub{i}.y{i}}}' + chr(10) + '}' + chr(10))
    return {'m.rp': ''.join(parts)}


def bodyflood(n):
    lines = []
    for i in range(n):
        lines.append(f'x{i}')            # 未登记裸名洪流（函数体内不判定）
        lines.append(f'g{i % 100}()')    # 登记的带括号调用
    defs = ''.join(f'g{i}{{}}' + chr(10) for i in range(100))
    return {'m.rp': '↑ run{' + chr(10) + chr(10).join(lines) + chr(10) + '}' + chr(10) + defs}


def duperr(n):
    txt = ''.join(f'f{i}{{}}' + chr(10) for i in range(n)) + 'f0{}' + chr(10)
    return {'m.rp': txt}


def longname(n):
    parts = []
    for i in range(n):
        nm = f'f{i}_' + 'x' * 110
        parts.append(f'↑ {nm}{{' + nm + '()}' + chr(10))  # 自递归长名调用
    return {'m.rp': ''.join(parts)}


def diamond(depth):
    files = {'l0a.rp': 'module L0a{↑ f{}}', 'l0b.rp': 'module L0b{↑ f{}}'}
    for i in range(1, depth):
        for side in 'ab':
            files[f'l{i}{side}.rp'] = (
                f'module L{i}{side}' + '{'
                f'import L{i-1}a' + chr(10) + f'import L{i-1}b' + chr(10) +
                f'↑ f{{L{i-1}a.f() L{i-1}b.f()}}' + '}')
    return files, {'l0a.rp', 'l0b.rp'}


def segmany(n):
    inner = ''.join(f'module s{i}' + '{↑ f{}}' + chr(10) for i in range(n))
    return {'m.rp': 'module M{' + inner + '}'}


def segprio(n):
    return {'m.rp': ''.join(f'module S{i}:priority {i % 7}' + '{↑ f{}}' + chr(10) for i in range(n))}


def nestwide(n):
    defs = ''.join(f'inner{i}{{}}' + chr(10) for i in range(n))
    calls = ''.join(f'inner{i}()' + chr(10) for i in range(n))
    return {'m.rp': '↑ outer{' + defs + calls + '}' + chr(10)}


def recself(n):
    return {'m.rp': ''.join(f'↑ f{i}{{f{i}()}}' + chr(10) for i in range(n))}


def mutual(n):
    parts = []
    for i in range(0, n - 1, 2):
        parts.append(f'↑ f{i}{{f{i+1}()}}' + chr(10))
        parts.append(f'↑ f{i+1}{{f{i}()}}' + chr(10))
    return {'m.rp': ''.join(parts)}


def badatend(n):
    body = ''.join(f'f{i}()' + chr(10) for i in range(n)) + 'ZZ.f()' + chr(10)
    defs = ''.join(f'f{i}{{}}' + chr(10) for i in range(n))
    return {'m.rp': '↑ run{' + body + '}' + chr(10) + defs}


def dupcross(files_n, per):
    files = {}
    for fi in range(files_n):
        body = ''.join(f'↑ f{j}{{}}' + chr(10) for j in range(per))
        if fi == files_n - 1:
            body += '↑ f0{}' + chr(10)  # 跨文件同段重复定义，校验阶段末端报错
        files[f'm{fi}.rp'] = 'module M{' + body + '}'
    return files, [f'm{fi}.rp' for fi in range(files_n)]


def qualflood(n):
    main = 'import M' + chr(10) + ('M.f()' + chr(10)) * n
    return {'main.rp': main, 'a.rp': 'module M{↑ f{}}'}, ['main.rp', 'a.rp']


def deepqual(depth):
    opens = ''.join(f'↑ module a{i}' + '{' for i in range(depth))
    deep = 'module A{' + opens + '↑ f{}' + '}' * depth + '}'
    full = 'A.' + '.'.join(f'a{i}' for i in range(depth))
    return {'deep.rp': deep, 'main.rp': f'import {full}' + chr(10) + f'{full}.f()' + chr(10)}, ['main.rp', 'deep.rp']


def pipechain(n):
    files = {'m0.rp': 'module M0{↑ f{}}'}
    for i in range(1, n):
        files[f'm{i}.rp'] = f'module M{i}' + '{' + f'import M{i-1}' + chr(10) + f'↑ f{{M{i-1}.f()}}' + '}'
    return files, [f'm{i}.rp' for i in range(n)]


def segimport(n):
    files = {'base.rp': 'module Base{↑ f{}}'}
    for i in range(n):
        files[f's{i}.rp'] = f'module S{i}' + '{import Base' + chr(10) + '↑ use{Base.f()}}'
    return files, ['base.rp'] + [f's{i}.rp' for i in range(n)]


def nofuncchain(n):
    files = {'m0.rp': ''}
    for i in range(1, n):
        files[f'm{i}.rp'] = f'import m{i-1}' + chr(10)
    return files



def idxdir(n):
    # 同目录 n 个文件各声明一个模块，入口只 import Target（声明在最后的文件、文件名与模块名不符）：
    # 字面路径探针必然落空，冷跑走整目录只问名 peek，之后可隔离测全局索引直达收益。
    files = {f'f{i}.rp': f'module M{i}{{}}' + chr(10) for i in range(n - 1)}
    files[f'f{n - 1}.rp'] = 'module Target{}' + chr(10)
    files['主.rp'] = 'import Target' + chr(10)
    return files


def run_timed_scan(name, mode, d, cache, entry):
    env = dict(os.environ, RP_MODULE_CACHE=str(cache))
    args = [RPC, '--scan'] + [str(d / e) for e in entry]
    peak = [0]

    def poller(p):
        while p.poll() is None:
            try:
                for line in pathlib.Path(f'/proc/{p.pid}/status').read_text().splitlines():
                    if line.startswith('VmRSS:'):
                        peak[0] = max(peak[0], int(line.split()[1]))
            except Exception:
                pass
            time.sleep(0.005)

    t0 = time.perf_counter()
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, env=env, cwd=d)
    th = threading.Thread(target=poller, args=(p,), daemon=True)
    th.start()
    _, err = p.communicate()
    dt = time.perf_counter() - t0
    th.join(timeout=1)
    ok = p.returncode == 0
    print(f'{name:28s} {mode:6s} {dt:8.3f}s rss={peak[0]/1024:8.1f}MB rc={p.returncode} {"OK" if ok else "FAIL " + (err.strip().splitlines() or [""])[0][:80]}', flush=True)
    return {'scenario': name, 'mode': mode, 'sec': round(dt, 3), 'rssMB': round(peak[0] / 1024, 1), 'rc': p.returncode, 'ok': ok}


def scenario_idx(name, files, entry):
    # 同缓存四段隔离：冷首跑建账本+目录映射+全局索引 → 删 directory.tsv 热跑（索引直达）
    # → 再删 global-module-index.txt 热跑（整目录指纹+只问名 peek 回退）。hit 与 miss 之差即索引净收益。
    if FILTER and FILTER not in name:
        return []
    d = gen(name, files)
    cache = CACHE / (name + '-idx')
    out = [run_timed_scan(name, 'scan-idx-cold', d, cache, entry)]
    cfg = next(cache.glob('*/global-module-index.txt')).parent
    (cfg / 'directory.tsv').unlink(missing_ok=True)
    out.append(run_timed_scan(name, 'scan-idx-hit', d, cache, entry))
    (cfg / 'global-module-index.txt').unlink(missing_ok=True)
    out.append(run_timed_scan(name, 'scan-idx-miss', d, cache, entry))
    return out



def memberimport(n):
    # 单模块 n 个导出真全局，入口逐个成员 import 绑名并改写（分类 + 第二遍回填面积，新口径）
    defs = ['module M{' + chr(10)]
    for i in range(n):
        defs.append(f'↑x{i}:=true' + chr(10))
    defs.append('}' + chr(10))
    main = []
    for i in range(n):
        main.append(f'import M.x{i} as v{i}' + chr(10))
        main.append(f'v{i}=false' + chr(10))
    return {'m.rp': ''.join(defs), 'main.rp': ''.join(main)}, ['main.rp', 'm.rp']


def funcmemberimport(n):
    # n 个函数各在体内导入一个成员变量并先读后写（函数内 importBinds 与 NameState 面积）
    defs = ['module M{' + chr(10)]
    for i in range(n):
        defs.append(f'↑x{i}:=true' + chr(10))
    defs.append('}' + chr(10))
    main = ['module main{' + chr(10)]
    for i in range(n):
        main.append(f'↑ f{i}{{import M.x{i} as v' + chr(10) + 'b=v' + chr(10) + 'v=false' + chr(10) + '}' + chr(10))
    main.append('}' + chr(10))
    return {'m.rp': ''.join(defs), 'main.rp': ''.join(main)}, ['main.rp', 'm.rp']


def reexportdiamond(width, members):
    # 基座成员经 width 个中间模块 ↑ 再导出摊平（变量面/函数面菱形同源展开面积）
    base = ['module base{' + chr(10)]
    for i in range(members):
        base.append(f'↑x{i}:=true' + chr(10))
    for i in range(members):
        base.append(f'↑ f{i}{{b=x{i}' + chr(10) + f'x{i}=false' + chr(10) + '}' + chr(10))
    base.append('}' + chr(10))
    files = {'impl.rp': ''.join(base)}  # 文件名须异于段落名 base
    main = []
    for w in range(width):
        files[f'w{w}.rp'] = 'module mid' + str(w) + '{↑import base}' + chr(10)  # 文件名须异于段落名（同名时 import 优先绑文件模块）
        main.append(f'import mid{w}' + chr(10))
    for w in range(width):
        for i in range(0, members, 10):
            main.append(f'mid{w}.x{i}=false' + chr(10))
            main.append(f'mid{w}.f{i}()' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def reexportchain(n):
    # n 级 ↑ 再导出链（展开递归深度与逐级面合并面积）；顶层逐级点分调用
    files = {'c0.rp': 'module m0{↑x:=true' + chr(10) + '↑ f{b=x' + chr(10) + 'x=false}}' + chr(10)}  # 文件名须异于段落名
    for i in range(1, n):
        files[f'c{i}.rp'] = f'module m{i}{{↑import m{i-1}}}' + chr(10)
    main = ''.join(f'import m{i}' + chr(10) for i in range(n))
    main += ''.join(f'm{i}.f()' + chr(10) for i in range(n))
    files['main.rp'] = main
    return files, ['main.rp']


def sharedimport(n):
    # n 段各一个 ↑global shared import 真全局绑定 + 段内函数点分读写（真全局唯一登记面积）
    files = {'a.rp': 'module std{↑ module hello{↑dog:=true' + chr(10) + '↑x:=false}}' + chr(10)}
    parts = []
    for i in range(n):
        parts.append(f'module S{i}{{↑global shared import std.hello as dog{i}' + chr(10) +
                     f'↑ f{i}{{b=dog{i}.dog' + chr(10) + f'dog{i}.dog=false' + chr(10) + '}' + chr(10) + '}' + chr(10))
    files['m.rp'] = ''.join(parts)
    return files, ['m.rp']


def aliasvirtual(n):
    # 别名再导出虚作用域：agg 以 ↑import std.hello as h 摊入，主文件逐个 big.h.sub{i}.x{i} 点分读写
    std = ['module std{↑ module hello{' + chr(10)]
    for i in range(n):
        std.append(f'↑ module sub{i}{{↑x{i}:=true}}' + chr(10))
    std.append('}}' + chr(10))
    files = {'a.rp': ''.join(std), 'agg.rp': 'module big{↑import std.hello as h}' + chr(10)}
    main = ['import big' + chr(10)]
    for i in range(n):
        main.append(f'big.h.sub{i}.x{i}=false' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def memberchain(n):
    # n 级成员再导出链（每层 ↑import 上层.x）+ 入口逐级成员 import 并改写：
    # 目录映射作废重扫 / viaReexports 整链回溯 / faceFiltered 整链递归三处平方项回归锁（2026-12 热点分析）
    files = {'c0.rp': 'module m0{↑x:=true' + chr(10) + '}' + chr(10)}  # 文件名须异于段落名
    for i in range(1, n):
        files[f'c{i}.rp'] = f'module m{i}{{↑import m{i-1}.x}}' + chr(10)
    main = []
    for i in range(1, n):
        main.append(f'import m{i}.x as v{i}' + chr(10))
        main.append(f'v{i}=false' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def funcmemberchain(n):
    # n 级函数成员再导出链（每层 ↑import 上层.f）+ 入口逐级成员 import 并调用：
    # 传递层函数成员在变量面校验放行（定性记账备忘命中）+ 相反类别探针剪枝回归锁
    files = {'c0.rp': 'module m0{↑ f{}}' + chr(10)}  # 文件名须异于段落名
    for i in range(1, n):
        files[f'c{i}.rp'] = f'module m{i}{{↑import m{i-1}.f}}' + chr(10)
    main = []
    for i in range(1, n):
        main.append(f'import m{i}.f as g{i}' + chr(10))
        main.append(f'g{i}()' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def memberdiamond(depth):
    # 深菱形成员链：每层 a/b 模块各 ↑import 上层 a.x 与 b.x（路径数 2^depth）；
    # 面条目同源重复若不建面期去重，面大小随路径数翻倍（24 层曾 OOM）
    files = {'c0.rp': 'module m0{↑x:=true' + chr(10) + '}' + chr(10)}
    for i in range(1, depth + 1):
        for sfx in ('a', 'b'):
            if i == 1:
                files[f'c{i}{sfx}.rp'] = f'module m{i}{sfx}{{↑import m0.x}}' + chr(10)
            else:
                files[f'c{i}{sfx}.rp'] = f'module m{i}{sfx}{{↑import m{i-1}a.x' + chr(10) + f'↑import m{i-1}b.x}}' + chr(10)
    files['main.rp'] = f'import m{depth}a.x as v' + chr(10) + 'v=false' + chr(10)
    return files, ['main.rp']


def segmemberimport(files_n, per):
    # 同一模块摊在 files_n 个文件、每文件 per 个导出变量，入口逐个成员 import 并改写：
    # 作用域成员探针逐文件轮询面积（作用域级成员索引回归锁，import 数×文件数平方项）
    files = {}
    for fi in range(files_n):
        body = ['module M{' + chr(10)]
        for j in range(fi * per, (fi + 1) * per):
            body.append(f'↑x{j}:=true' + chr(10))
        body.append('}' + chr(10))
        files[f's{fi}.rp'] = ''.join(body)  # 文件名须异于段落名 M
    main = []
    for j in range(files_n * per):
        main.append(f'import M.x{j} as v{j}' + chr(10))
        main.append(f'v{j}=false' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def repeatimport(n):
    # 同一模块重复 import n 次后用一次：点分/单段导入短路与动作逐条处理面积
    main = 'import M' + chr(10)
    main = main * n + 'M.f()' + chr(10) + 'M.x=false' + chr(10)
    return {'a.rp': 'module M{↑x:=true' + chr(10) + '↑ f{}}' + chr(10), 'main.rp': main}, ['main.rp']


def toggleimport(n):
    # import/unimport 同一模块往返 n 次后重新导入并使用：绑定增删与动作处理面积
    main = ('import M' + chr(10) + 'unimport M' + chr(10)) * n
    main += 'import M' + chr(10) + 'M.f()' + chr(10) + 'M.x=false' + chr(10)
    return {'a.rp': 'module M{↑x:=true' + chr(10) + '↑ f{}}' + chr(10), 'main.rp': main}, ['main.rp']


def samealiasmember(n):
    # 同一成员以 n 个不同别名 import 并逐个改写（前 1/4）：每条成员导入都要对源模块做
    # 非模块探路（ensureNamedParts 负探）+ 分类定性，重复探路未备忘时为常数大项（回归锁 namedMissMemo）
    main = ''.join(f'import M.x as v{i}' + chr(10) for i in range(n))
    main += ''.join(f'v{i}=false' + chr(10) for i in range(n // 4))
    return {'a.rp': 'module M{↑x:=true' + chr(10) + '}' + chr(10), 'main.rp': main}, ['main.rp']


def modulealias(n):
    # 同一模块以 n 个不同别名 import 并用前 1/4 调用：别名绑定与虚拟作用域面积
    main = ''.join(f'import M as A{i}' + chr(10) for i in range(n))
    main += ''.join(f'A{i}.f()' + chr(10) for i in range(n // 4))
    return {'a.rp': 'module M{↑x:=true' + chr(10) + '↑ f{}}' + chr(10), 'main.rp': main}, ['main.rp']


def funcactiontoggle(n):
    # n 个函数各自体内 import/unimport/import 同一模块后调用：函数内动作与快照面积
    main = ['module main{' + chr(10)]
    for i in range(n):
        main.append(f'↑ f{i}{{import M' + chr(10) + 'unimport M' + chr(10) + 'import M' + chr(10) + 'M.f()}' + chr(10))
    main.append('}' + chr(10))
    return {'a.rp': 'module M{↑ f{}}' + chr(10), 'main.rp': ''.join(main)}, ['main.rp']


def widereexport(width, members):
    # 基座 members 个变量+函数，width 个中间模块各 ↑再导出基座摊平，入口逐个导入并用成员 x0/f0：
    # 每中间模块的面构建与成员探针面积（宽再导出，区别于 reexportdiamond 的入口多点使用）
    base = ['module base{' + chr(10)]
    for i in range(members):
        base.append(f'↑x{i}:=true' + chr(10))
    for i in range(members):
        base.append(f'↑ f{i}{{b=x{i}' + chr(10) + f'x{i}=false' + chr(10) + '}' + chr(10))
    base.append('}' + chr(10))
    files = {'impl.rp': ''.join(base)}  # 文件名须异于段落名 base
    main = []
    for w in range(width):
        files[f'w{w}.rp'] = f'module mid{w}' + '{↑import base}' + chr(10)
        main.append(f'import mid{w}' + chr(10))
    for w in range(width):
        main.append(f'mid{w}.x0=false' + chr(10) + f'mid{w}.f0()' + chr(10))
    files['main.rp'] = ''.join(main)
    return files, ['main.rp']


def manydirs(ndirs, per=10):
    # ndirs 个目录、每目录 per 个文件：每目录入口只 import 本目录末文件声明的模块。
    # 冷跑逐目录指纹+整目录 peek 建图；目录映射落盘此前每目录一份整表重写
    # （读+合并+写 directory.tsv），慢盘下为平方级写放大——延迟到 resolve 收尾的回归锁。
    files = {}
    for di in range(ndirs):
        for j in range(per - 1):
            files[f'd{di}/f{j}.rp'] = f'module F{di}_{j}{{↑x{j}:=true}}' + chr(10)
        files[f'd{di}/f{per-1}.rp'] = f'module Mod{di}{{↑x:=true' + chr(10) + '↑ f{}}' + chr(10)
        files[f'd{di}/main.rp'] = f'import Mod{di}' + chr(10) + f'Mod{di}.f()' + chr(10) + f'Mod{di}.x=false' + chr(10)
    return files, [f'd{di}/main.rp' for di in range(ndirs)]


def main():
    import shutil as _sh; _sh.rmtree(CACHE, ignore_errors=True); CACHE.mkdir(parents=True, exist_ok=True)
    for n in (100, 1000, 10000, 30000):
        results.extend(scenario(f'decl{n}', decl(n), ['m.rp']))
    for n in (100, 1000, 10000, 30000):
        results.extend(scenario(f'fanout{n}', fanout(n), ['m.rp']))
    for n in (100, 200, 300):
        results.extend(scenario(f'tourn{n}', tournament(n), ['m.rp'], modes=('scan', 'so')))
    for n in (1000, 10000):
        results.extend(scenario(f'chain{n}', chain(n), ['m.rp']))
    results.extend(scenario('chain50000', chain(50000), ['m.rp'], modes=('scan',)))
    for dep in (100, 500, 2000):
        results.extend(scenario(f'nestdef{dep}', nestdef(dep), ['m.rp'], modes=('scan',)))
    results.extend(scenario('nestdef500-so', nestdef(500), ['m.rp'], modes=('so',)))
    for dep in (100, 1000):
        results.extend(scenario(f'nestseg{dep}', nestseg(dep), ['m.rp'], modes=('scan',)))
    files, entry = crossfanin(100, 20)
    results.extend(scenario('crossfanin100x20', files, entry, modes=('scan', 'so')))
    files, entry = crossfanin(500, 10)
    results.extend(scenario('crossfanin500x10', files, entry, modes=('scan', 'so')))
    files, entry = importfunc(100)
    results.extend(scenario('importfunc100', files, entry, modes=('scan', 'so')))
    files, entry = importfunc(1000)
    results.extend(scenario('importfunc1000', files, entry, modes=('scan', 'so')))
    files, entry = importfunc(5000)
    results.extend(scenario('importfunc5000', files, entry, modes=('scan',)))
    for n in (1000, 10000):
        results.extend(scenario(f'topcalls{n}', topcalls(n), ['m.rp'], modes=('scan', 'so')))
    for n in (10000, 50000):
        results.extend(scenario(f'bodyflood{n}', bodyflood(n), ['m.rp'], modes=('scan',)))
    results.extend(scenario('bodyflood10000-so', bodyflood(10000), ['m.rp'], modes=('so',)))
    for n in (5000, 20000):
        results.extend(scenario(f'duperr{n}', duperr(n), ['m.rp'], modes=('scan',), expect_rc=1))
    for n in (1000, 5000):
        results.extend(scenario(f'longname{n}', longname(n), ['m.rp'], modes=('scan', 'so')))
    files, _ = diamond(30)
    results.extend(scenario('diamond30', files, [f'l29a.rp', 'l29b.rp'] + [f'l{i}{s}.rp' for i in range(29) for s in 'ab'], modes=('scan', 'so')))
    results.extend(scenario('nofuncchain2000', nofuncchain(2000), ['m1999.rp'], modes=('scan', 'so')))
    # ---- 第二轮扩充（opt2）----
    for n in (1000, 10000):
        results.extend(scenario(f'segmany{n}', segmany(n), ['m.rp'], modes=('scan', 'so')))
    for n in (2000, 10000):
        results.extend(scenario(f'segprio{n}', segprio(n), ['m.rp'], modes=('scan', 'so')))
    for n in (1000, 5000):
        results.extend(scenario(f'nestwide{n}', nestwide(n), ['m.rp'], modes=('scan', 'so')))
    results.extend(scenario('recself5000', recself(5000), ['m.rp'], modes=('scan', 'so')))
    results.extend(scenario('mutual5000', mutual(5000), ['m.rp'], modes=('scan', 'so')))
    results.extend(scenario('badatend10000', badatend(10000), ['m.rp'], modes=('scan',), expect_rc=1))
    files, entry = dupcross(100, 50)
    results.extend(scenario('dupcross100x50', files, entry, modes=('scan',), expect_rc=1))
    files, entry = qualflood(20000)
    results.extend(scenario('qualflood20000', files, entry, modes=('scan', 'so')))
    files, entry = deepqual(50)
    results.extend(scenario('deepqual50', files, entry, modes=('scan', 'so')))
    files, entry = deepqual(200)
    results.extend(scenario('deepqual200', files, entry, modes=('scan',)))
    files, entry = pipechain(200)
    results.extend(scenario('pipechain200', files, entry, modes=('scan', 'so')))
    files, entry = segimport(500)
    results.extend(scenario('segimport500', files, entry, modes=('scan', 'so')))
    files, entry = crossfanin(2000, 1)
    results.extend(scenario('manyfiles2000x1', files, entry, modes=('scan',)))
    files, entry = crossfanin(100, 20)
    results.extend(scenario('crossfanin100x20-jobs4', files, entry, modes=('so4',)))
    results.extend(scenario('fanout1000-exe', fanout(1000), ['m.rp'], modes=('exe',)))
    results.extend(scenario('tourn100-exe', tournament(100), ['m.rp'], modes=('exe',)))
    # ---- 第三轮（全局索引/只问名扫描）----
    for n in (500, 2000, 5000):
        results.extend(scenario_idx(f'idxdir{n}', idxdir(n), ['主.rp']))
    files, entry = crossfanin(2000, 1)
    results.extend(scenario('idxmany2000x1', files, entry, modes=('scan', 'scan-warm')))
    # ---- #20 变量（bool/none 声明与赋值）----
    for n in (100, 1000, 5000):
        results.extend(scenario(f'vardecl{n}', vardecl(n), ['m.rp'], modes=('scan', 'so')))
    for n in (10000, 30000):
        results.extend(scenario(f'varbody{n}', varbody(n), ['m.rp'], modes=('scan', 'so')))
    for n in (20000,):
        results.extend(scenario(f'vardecl{n}', vardecl(n), ['m.rp'], modes=('scan', 'so')))
    for n in (1000, 3000):
        results.extend(scenario(f'varglobal{n}', varglobal(n), ['m.rp'], modes=('scan', 'so')))
    files, entry = vardotted(200)
    results.extend(scenario('vardotted200', files, entry, modes=('scan', 'so')))
    files, entry = vardotted(1000)
    results.extend(scenario('vardotted1000', files, entry, modes=('scan',)))
    files, entry = vardotted(2000)
    results.extend(scenario('vardotted2000', files, entry, modes=('scan',)))
    for n in (10000, 30000):
        results.extend(scenario(f'varchain{n}', varchain(n), ['m.rp'], modes=('scan', 'so')))
    files, entry = varimportdep(2000)
    results.extend(scenario('varimportdep2000', files, entry, modes=('scan', 'so')))
    results.extend(scenario('vardecl40000', vardecl(40000), ['m.rp']))
    results.extend(scenario('varbody40000', varbody(40000), ['m.rp']))
    results.extend(scenario('varglobal10000', varglobal(10000), ['m.rp'], modes=('scan', 'so')))
    results.extend(scenario('varall12000', varall(12000), ['m.rp']))
    # ---- 新口径（v12 后）：成员导入/函数内导入/再导出/shared import/虚作用域 ----
    files, entry = memberimport(2000)
    results.extend(scenario('memberimport2000', files, entry))
    files, entry = funcmemberimport(1000)
    results.extend(scenario('funcmemberimport1000', files, entry, modes=('scan', 'so')))
    files, entry = reexportdiamond(100, 50)
    results.extend(scenario('reexportdiamond100x50', files, entry, modes=('scan', 'so')))
    files, entry = reexportchain(300)
    results.extend(scenario('reexportchain300', files, entry, modes=('scan',)))
    files, entry = sharedimport(500)
    results.extend(scenario('sharedimport500', files, entry, modes=('scan', 'so')))
    files, entry = aliasvirtual(500)
    results.extend(scenario('aliasvirtual500', files, entry, modes=('scan', 'so')))
    files, entry = memberchain(800)
    results.extend(scenario('memberchain800', files, entry, modes=('scan', 'scan-warm')))
    files, entry = funcmemberchain(800)
    results.extend(scenario('funcmemberchain800', files, entry, modes=('scan', 'scan-warm')))
    files, entry = memberdiamond(24)
    results.extend(scenario('memberdiamond24', files, entry, modes=('scan', 'scan-warm')))
    files, entry = segmemberimport(400, 10)
    results.extend(scenario('segmemberimport400x10', files, entry, modes=('scan', 'scan-warm')))
    # ---- 动作/别名洪流轮（重复导入、往返、同成员多别名、宽再导出）----
    files, entry = repeatimport(16000)
    results.extend(scenario('repeatimport16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = toggleimport(16000)
    results.extend(scenario('toggleimport16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = samealiasmember(16000)
    results.extend(scenario('samealiasmember16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = samealiasmember(64000)
    results.extend(scenario('samealiasmember64000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = modulealias(16000)
    results.extend(scenario('modulealias16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = funcactiontoggle(4000)
    results.extend(scenario('funcactiontoggle4000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = funcactiontoggle(16000)
    results.extend(scenario('funcactiontoggle16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = widereexport(400, 50)
    results.extend(scenario('widereexport400x50', files, entry, modes=('scan', 'scan-warm')))
    files, entry = manydirs(200)
    results.extend(scenario('manydirs200x10', files, entry, modes=('scan', 'scan-warm')))
    files, entry = deepreexport('varwhole', 16000)
    results.extend(scenario('deepchainvarwhole16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = deepreexport('varmember', 8000)
    results.extend(scenario('deepchainvarmember8000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = deepreexport('funcwhole', 16000)
    results.extend(scenario('deepchainfuncwhole16000', files, entry, modes=('scan', 'scan-warm')))
    files, entry = deepreexport('funcmember', 8000)
    results.extend(scenario('deepchainfuncmember8000', files, entry, modes=('scan', 'scan-warm')))
    out = BASE / f'results-{LABEL}.jsonl'
    with out.open('w') as fh:
        for r in results:
            fh.write(json.dumps(r) + chr(10))
    bad = [r for r in results if not r['ok']]
    print(f'DONE {len(results)} runs, failures={len(bad)} -> {out}')


if __name__ == '__main__':
    main()
