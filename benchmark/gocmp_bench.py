#!/usr/bin/env python3
"""同型编译性能对比：bench_fn.py 全部场景家族 vs Go（go build ./...）。

每场景同形状生成两份程序：rp 版（生成器直接复用 bench_fn.py）与 Go 版（同型映射，见各
go_* 构建器注释）。测量三方：rp --scan（冷，前端）、rp --scan 热、rp 编 .so（冷，含后端链接）；
Go: go build ./...（新 GOCACHE 冷）与同缓存热二跑。RSS 为整棵进程树峰值（/proc 轮询，
Go 侧为 go 驱动加各 compile/link 子进程之和）。结果追加到 results-gocmp.jsonl（逐行落盘）。

用法: python3 gocmp_bench.py [场景子串过滤]（缺省全部；segprio 无 Go 同型直接跳过并在 summary 注明）
工作目录在本目录 _bench/gocmp（已 gitignore），不用系统临时区。
"""
import json, os, pathlib, signal, subprocess, sys, threading, time

BASE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(BASE))
import bench_fn as bf  # 只用其生成器（纯函数），不用其 main/测量

RPC = os.environ.get('RP_RPC', str(bf.ROOT / 'build' / 'bin' / 'rpc') if hasattr(bf, 'ROOT') else '/home/user/rp-refactor/build/bin/rpc')
WORK = BASE / '_bench' / 'gocmp'
RPWORK = WORK / 'rp'
GOWORK = WORK / 'go'
GOCACHE = WORK / 'gocache'
FILTER = sys.argv[1] if len(sys.argv) > 1 else ''
FILTERS = [f for f in FILTER.split(',') if f]
OUT = pathlib.Path(os.environ.get('GOCMP_OUT', str(BASE / 'results-gocmp.jsonl')))
TIMEOUT = 240


def tree_peak(p, peak):
    def rss_of(pid):
        try:
            for line in pathlib.Path(f'/proc/{pid}/status').read_text().splitlines():
                if line.startswith('VmRSS:'):
                    return int(line.split()[1])
        except Exception:
            pass
        return 0

    def collect(root):
        # 本轮进程表快照：每 pid 只读一次 status（同时取 PPid 与 VmRSS），统计 root 的整棵子树
        ppid, rss = {}, {}
        try:
            names = os.listdir('/proc')
        except OSError:
            return 0
        for name in names:
            if not name.isdigit():
                continue
            pid = int(name)
            pp = 0
            r = 0
            try:
                for line in pathlib.Path(f'/proc/{pid}/status').read_text().splitlines():
                    if line.startswith('PPid:'):
                        pp = int(line.split()[1])
                    elif line.startswith('VmRSS:'):
                        r = int(line.split()[1])
            except Exception:
                continue
            if r:
                ppid[pid] = pp
                rss[pid] = r
        total = 0
        for pid, r in rss.items():
            q = pid
            while q:
                if q == root:
                    total += r
                    break
                q = ppid.get(q, 0)
        return total

    while p.poll() is None:
        peak[0] = max(peak[0], collect(p.pid))
        time.sleep(0.01)
    peak[0] = max(peak[0], collect(p.pid))


def timed(name, side, mode, args, cwd, env, expect_rc=0, timeout=TIMEOUT):
    peak = [0]
    print(f'>>> {name} {side} {mode} START (timeout={timeout}s)', flush=True)
    t0 = time.perf_counter()
    try:
        p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, env=env, cwd=str(cwd), start_new_session=True)
    except Exception as e:
        rec = {'scen': name, 'side': side, 'mode': mode, 'sec': round(time.perf_counter() - t0, 3), 'rssMB': 0, 'rc': -1, 'ok': False}
        print(f'{name:26s} {side} {mode:10s} SPAWN-FAIL {e}', flush=True)
        return rec
    th = threading.Thread(target=tree_peak, args=(p, peak), daemon=True)
    th.start()
    try:
        _, err = p.communicate(timeout=timeout)
        dt = time.perf_counter() - t0
        rc = p.returncode
    except subprocess.TimeoutExpired:
        dt = time.perf_counter() - t0
        try:
            os.killpg(p.pid, signal.SIGKILL)  # 整组强杀：go build 的 compile 孙进程不得成孤儿继续膨胀
        except Exception:
            p.kill()
        _, err = p.communicate()
        rc = -9
        err = (err or '') + f' TIMEOUT>{timeout}s'
    th.join(timeout=2)
    ok = rc == expect_rc
    first = (err.strip().splitlines() or [''])[0][:90] if err else ''
    print(f'{name:26s} {side} {mode:10s} {dt:8.3f}s rss={peak[0]/1024:8.1f}MB rc={rc} {"OK" if ok else "FAIL " + first}', flush=True)
    return {'scen': name, 'side': side, 'mode': mode, 'sec': round(dt, 3), 'rssMB': round(peak[0] / 1024, 1), 'rc': rc, 'ok': ok}


def write_rp(name, files):
    d = RPWORK / name
    d.mkdir(parents=True, exist_ok=True)
    for fn, txt in files.items():
        (d / fn).write_text(txt)
    return d


def go_env(cache):
    # GOCACHE 全场景共享（标准库只随首场景编译一次）；冷缓存靠模块名按场景唯一保证应用包不命中旧缓存
    env = dict(os.environ)
    env.update(GOCACHE=str(WORK / 'gocache'), GOPATH=str(WORK / 'gopath'),
               GOFLAGS='-mod=mod -buildvcs=false', CGO_ENABLED='0', GO111MODULE='on')
    env.pop('RP_MODULE_CACHE', None)
    return env


def write_go(name, files):
    d = GOWORK / name
    d.mkdir(parents=True, exist_ok=True)
    (d / 'go.mod').write_text(f'module gocmp-{name}\n\ngo 1.24\n')
    for fn, txt in files.items():
        p = d / fn
        p.parent.mkdir(parents=True, exist_ok=True)
        if fn.endswith('.go') and not txt.startswith('package '):
            txt = 'package main\n' + txt  # 单包次级文件构建器默认无包子句，统一在此补
        txt = txt.replace('"gocmp/', f'"gocmp-{name}/')  # 模块名唯一化（见 go_env 注释）
        p.write_text(txt)
    return d


GOE = lambda body: 'package main\n' + body  # 单包 main 便捷拼装


def go_decl(n):
    return {'main.go': 'package main\nfunc main(){}\n', 'f.go': ''.join(f'func f{i}(){{}}\n' for i in range(n))}


def go_fanout(n):
    return {'main.go': 'package main\nfunc main(){ run() }\n',
            'run.go': 'package main\nfunc run(){\n' + ''.join(f'\tf{i}()\n' for i in range(n)) + '}\n',
            'f.go': ''.join(f'func f{i}(){{}}\n' for i in range(n))}


def go_tourn(n):
    parts = []
    for i in range(n):
        calls = ''.join(f'\tf{j}()\n' for j in range(i))
        parts.append(f'func f{i}(){{\n{calls}}}\n')
    return {'main.go': 'package main\nfunc main(){}\n', 'f.go': ''.join(parts)}


def go_chain(n):
    parts = []
    for i in range(n):
        nxt = f'\tf{i+1}()\n' if i + 1 < n else ''
        parts.append(f'func f{i}(){{\n{nxt}}}\n')
    return {'main.go': 'package main\nfunc main(){ f0() }\n', 'f.go': ''.join(parts)}


def go_nestdef(depth):
    # 嵌套函数字面量 depth 层：内层 a[i] 在外层体内声明并调用（与 rp 嵌套定义同型）
    body = ''
    for i in reversed(range(depth)):
        inner = f'\ta{i+1}()\n' if i < depth - 1 else ''
        body = f'\ta{i} := func(){{\n{body}{inner}}}\n\ta{i}()\n'
    return {'main.go': 'package main\nfunc main(){\n' + body + '}\n'}


def go_nestwide(n):
    defs = ''.join(f'\tinner{i} := func(){{}}\n' for i in range(n))
    calls = ''.join(f'\tinner{i}()\n' for i in range(n))
    return {'main.go': 'package main\nfunc outer(){\n' + defs + calls + '}\nfunc main(){ outer() }\n'}


def go_recself(n):
    return {'main.go': 'package main\nfunc main(){}\n', 'f.go': ''.join(f'func f{i}(){{ f{i}() }}\n' for i in range(n))}


def go_mutual(n):
    parts = []
    for i in range(0, n - 1, 2):
        parts.append(f'func f{i}(){{ f{i+1}() }}\nfunc f{i+1}(){{ f{i}() }}\n')
    return {'main.go': 'package main\nfunc main(){}\n', 'f.go': ''.join(parts)}


def go_topcalls(n):
    defs = ''.join(f'func f{i}(){{}}\n' for i in range(n))
    calls = ''.join(f'\tf{i}()\n' for i in range(n))
    return {'main.go': 'package main\nfunc main(){\n' + calls + '}\n', 'f.go': defs}


def go_bodyflood(n):
    # rp 体内另有未登记裸名行（函数体不判定），Go 无对应形态：只保留 n 条被登记调用行
    calls = ''.join(f'\tg{i % 100}()\n' for i in range(n))
    defs = ''.join(f'func g{i}(){{}}\n' for i in range(100))
    return {'main.go': 'package main\nfunc main(){ run() }\nfunc run(){\n' + calls + '}\n', 'f.go': defs}


def go_longname(n):
    parts = []
    for i in range(n):
        nm = f'f{i}_' + 'x' * 110
        parts.append(f'func {nm}(){{ {nm}() }}\n')
    return {'main.go': 'package main\nfunc main(){}\n', 'f.go': ''.join(parts)}


def go_badatend(n):
    calls = ''.join(f'\tf{i}()\n' for i in range(n)) + '\tZZ.F()\n'
    defs = ''.join(f'func f{i}(){{}}\n' for i in range(n))
    return {'main.go': 'package main\nfunc main(){ run() }\nfunc run(){\n' + calls + '}\n', 'f.go': defs}


def go_duperr(n):
    return {'main.go': 'package main\nfunc main(){}\n',
            'f.go': ''.join(f'func f{i}(){{}}\n' for i in range(n)) + 'func f0(){}\n'}


def go_crossfanin(mods, per):
    files = {}
    for mi in range(mods):
        files[f'm{mi}/m.go'] = f'package m{mi}\n' + ''.join(f'func F{j}(){{}}\n' for j in range(per))
    imp = ''.join(f'\tm{mi} "gocmp/m{mi}"\n' for mi in range(mods))
    calls = ''.join(f'\tm{mi}.F{j}()\n' for mi in range(mods) for j in range(per))
    files['main.go'] = 'package main\nimport (\n' + imp + ')\nfunc main(){\n' + calls + '}\n'
    return files


def go_importfunc(k):
    files = {'m/m.go': 'package m\n' + ''.join(f'func F{i}(){{}}\n' for i in range(k))}
    calls = ''.join(f'\tm.F{i}()\n' for i in range(k))
    files['main.go'] = 'package main\nimport m "gocmp/m"\nfunc main(){\n' + calls + '}\n'
    return files


def go_qualflood(n):
    calls = '\tm.F()\n' * n
    return {'m/m.go': 'package m\nfunc F(){}\n',
            'main.go': 'package main\nimport m "gocmp/m"\nfunc main(){\n' + calls + '}\n'}


def go_deepqual(depth):
    files = {}
    for i in range(depth):
        path = '/'.join(f'a{j}' for j in range(i + 1))
        if i + 1 == depth:
            body = 'func F(){}\n'
        else:
            body = f'var _ = 0 // 深度占位，下一级在子目录\n'
        files[f'{path}/a.go'] = f'package a{i}\n' + body
    files['main.go'] = ('package main\nimport a "gocmp/' + '/'.join(f'a{i}' for i in range(depth)) +
                        '"\nfunc main(){ a.F() }\n')
    return files


def go_pipechain(n):
    files = {'m0/m.go': 'package m0\nfunc F(){}\n'}
    for i in range(1, n):
        files[f'm{i}/m.go'] = (f'package m{i}\nimport m{i-1} "gocmp/m{i-1}"\n'
                               f'func F(){{ m{i-1}.F() }}\n')
    files['main.go'] = f'package main\nimport m{n-1} "gocmp/m{n-1}"\nfunc main(){{ m{n-1}.F() }}\n'
    return files


def go_segimport(n):
    files = {'base/base.go': 'package base\nfunc F(){}\n'}
    for i in range(n):
        files[f's{i}/s.go'] = f'package s{i}\nimport base "gocmp/base"\nfunc Use(){{ base.F() }}\n'
    calls = ''.join(f'\ts{i}.Use()\n' for i in range(n))
    imp = ''.join(f'\ts{i} "gocmp/s{i}"\n' for i in range(n))
    files['main.go'] = 'package main\nimport (\n\tbase "gocmp/base"\n' + imp + ')\nvar _ = base.F\nfunc main(){\n' + calls + '}\n'
    return files


def go_diamond(depth):
    files = {'l0a/l.go': 'package l0a\nfunc F(){}\n', 'l0b/l.go': 'package l0b\nfunc F(){}\n'}
    for i in range(1, depth):
        for side in 'ab':
            files[f'l{i}{side}/l.go'] = (f'package l{i}{side}\nimport (\n\tl{i-1}a "gocmp/l{i-1}a"\n\tl{i-1}b "gocmp/l{i-1}b"\n)\n'
                                         f'func F(){{ l{i-1}a.F(); l{i-1}b.F() }}\n')
    files['main.go'] = (f'package main\nimport (\n\tl{depth-1}a "gocmp/l{depth-1}a"\n\tl{depth-1}b "gocmp/l{depth-1}b"\n)\n'
                        f'func main(){{ l{depth-1}a.F(); l{depth-1}b.F() }}\n')
    return files


def go_nofuncchain(n):
    files = {'m0/m.go': 'package m0\n'}
    for i in range(1, n):
        files[f'm{i}/m.go'] = f'package m{i}\nimport _ "gocmp/m{i-1}"\n'
    files['main.go'] = f'package main\nimport _ "gocmp/m{n-1}"\nfunc main(){{}}\n'
    return files


def go_segmany(n):
    files = {}
    for i in range(n):
        files[f's{i}/s.go'] = f'package s{i}\nfunc F(){{}}\n'
    imp = ''.join(f'\ts{i} "gocmp/s{i}"\n' for i in range(n))
    calls = ''.join(f'\ts{i}.F()\n' for i in range(n))
    files['main.go'] = 'package main\nimport (\n' + imp + ')\nfunc main(){\n' + calls + '}\n'
    return files


def go_nestseg(depth):
    # 段落深度同型：包链 s0 -> s1 -> ... 每层 F 调下一层（扁平目录避免路径超长）
    files = {}
    for i in range(depth):
        if i + 1 == depth:
            files[f's{i}/s.go'] = f'package s{i}\nfunc F(){{}}\n'
        else:
            files[f's{i}/s.go'] = f'package s{i}\nimport s{i+1} "gocmp/s{i+1}"\nfunc F(){{ s{i+1}.F() }}\n'
    files['main.go'] = 'package main\nimport s0 "gocmp/s0"\nfunc main(){ s0.F() }\n'
    return files


def go_vardecl(n):
    # 同型：每函数一组包级 bool 变量 + 函数内先读后写 + 局部声明（#20 vardecl 同构）
    parts = ['package main\nfunc main(){}\n']
    for i in range(n):
        parts.append(f'var a{i} bool\nvar own{i} bool\n')
        parts.append(f'func f{i}(){{ b:=a{i}; a{i}=true; c:=false; _=c; own{i}=true; a{i}=b }}\n')
    return {'main.go': parts[0], 'v.go': ''.join(parts[1:])}


def go_varbody(n):
    lines = []
    for i in range(n):
        lines.append(f'\tvar v{i} bool; v{i}=true; w{i}:=v{i}; _=w{i}\n')
    return {'main.go': 'package main\nfunc main(){ run() }\n',
            'run.go': 'package main\nfunc run(){\n' + ''.join(lines) + '}\n'}


def go_varglobal(n):
    parts = ['package main\nfunc main(){}\n']
    for i in range(n):
        parts.append(f'var a{i} bool\n')
    for i in range(n):
        parts.append(f'func f{i}(){{ b:=a{i}; _=b }}\n')
    return {'main.go': parts[0], 'v.go': ''.join(parts[1:])}


def go_vardotted(n):
    files = {}
    for i in range(n):
        files[f'm{i}/m.go'] = f'package m{i}\nvar A bool = true\n'
    imp = ''.join(f'\tm{i} "gocmp/m{i}"\n' for i in range(n))
    reads = ''.join(f'\tx{i} := m{i}.A; _ = x{i}\n' for i in range(n))
    files['main.go'] = 'package main\nimport (\n' + imp + ')\nfunc main(){\n' + reads + '}\n'
    return files


def go_idxdir(n):
    # 同目录 n 文件单包：编译时读入整目录（与 rp 冷发现需 peek 全目录同型）
    files = {f'f{i}.go': f'package main\nfunc F{i}(){{}}\n' for i in range(n - 1)}
    files[f'f{n-1}.go'] = 'package main\nfunc FTarget(){}\n'
    files['main.go'] = 'package main\nfunc main(){ FTarget() }\n'
    return files


def go_dupcross(files_n, per):
    files = {}
    for fi in range(files_n):
        body = ''.join(f'func f{j}(){{}}\n' for j in range(per))
        if fi == files_n - 1:
            body += 'func f0(){}\n'
        files[f'm{fi}.go'] = 'package main\n' + body
    files['main.go'] = 'package main\nfunc main(){}\n'
    return files


def go_maxdag(n):
    files = {}
    for i in range(n):
        imp = ''.join(f'\t_ "gocmp/p{j}"\n' for j in range(i))
        files[f'p{i}/p.go'] = f'package p{i}\nimport (\n{imp})\n' if i else f'package p{i}\n'
    files['all/all.go'] = 'package all\nimport (\n' + ''.join(f'\t_ "gocmp/p{i}"\n' for i in range(n)) + ')\n'
    return files


def rp_maxdag(n):
    files = {}
    for i in range(n):
        files[f'm{i}.rp'] = ''.join(f'import m{j}\n' for j in range(i))
    files['main.rp'] = ''.join(f'import m{i}\n' for i in range(n))
    return files, ['main.rp']


# (名称, rp生成, Go生成, rp期望rc, go期望rc, 超时s)
def build_table():
    t = []
    def add(name, rp, go, rrc=0, grc=0, timeout=TIMEOUT, go_timeout=None):
        t.append((name, rp, go, rrc, grc, timeout, timeout if go_timeout is None else go_timeout))
    for n in (1000, 10000, 30000):
        add(f'decl{n}', lambda n=n: (bf.decl(n), ['m.rp']), lambda n=n: go_decl(n))
        add(f'fanout{n}', lambda n=n: (bf.fanout(n), ['m.rp']), lambda n=n: go_fanout(n))
    for n in (100, 300):
        add(f'tourn{n}', lambda n=n: (bf.tournament(n), ['m.rp']), lambda n=n: go_tourn(n))
    for n in (1000, 10000):
        add(f'chain{n}', lambda n=n: (bf.chain(n), ['m.rp']), lambda n=n: go_chain(n))
    for n in (100, 500, 2000):
        add(f'nestdef{n}', lambda n=n: (bf.nestdef(n), ['m.rp']), lambda n=n: go_nestdef(n),
            go_timeout=120 if n >= 500 else TIMEOUT)
    for n in (1000, 5000):
        add(f'nestwide{n}', lambda n=n: (bf.nestwide(n), ['m.rp']), lambda n=n: go_nestwide(n))
        add(f'recself{n}', lambda n=n: (bf.recself(n), ['m.rp']), lambda n=n: go_recself(n))
        add(f'mutual{n}', lambda n=n: (bf.mutual(n), ['m.rp']), lambda n=n: go_mutual(n))
        add(f'longname{n}', lambda n=n: (bf.longname(n), ['m.rp']), lambda n=n: go_longname(n))
    for n in (1000, 10000):
        add(f'topcalls{n}', lambda n=n: (bf.topcalls(n), ['m.rp']), lambda n=n: go_topcalls(n))
        add(f'bodyflood{n}', lambda n=n: (bf.bodyflood(n), ['m.rp']), lambda n=n: go_bodyflood(n))
    for n in (1000, 10000):
        add(f'badatend{n}', lambda n=n: (bf.badatend(n), ['m.rp']), lambda n=n: go_badatend(n), rrc=1, grc=1)
    add('duperr5000', lambda: (bf.duperr(5000), ['m.rp']), lambda: go_duperr(5000), rrc=1, grc=1)
    for mods, per in ((100, 20), (500, 10), (2000, 1)):
        add(f'crossfanin{mods}x{per}', lambda m=mods, p=per: bf.crossfanin(m, p),
            lambda m=mods, p=per: go_crossfanin(m, p), timeout=300)
    for k in (100, 1000, 5000):
        add(f'importfunc{k}', lambda k=k: bf.importfunc(k), lambda k=k: go_importfunc(k))
    add('qualflood20000', lambda: bf.qualflood(20000), lambda: go_qualflood(20000))
    for d in (50, 200):
        add(f'deepqual{d}', lambda d=d: bf.deepqual(d), lambda d=d: go_deepqual(d), timeout=300)
    add('pipechain200', lambda: bf.pipechain(200), lambda: go_pipechain(200), timeout=300)
    add('segimport500', lambda: bf.segimport(500), lambda: go_segimport(500), timeout=300)
    add('diamond30', lambda: (bf.diamond(30)[0], sorted(bf.diamond(30)[0].keys())), lambda: go_diamond(30), timeout=300)
    add('nofuncchain2000', lambda: (bf.nofuncchain(2000), ['m1999.rp']), lambda: go_nofuncchain(2000), timeout=600)
    for n in (1000, 10000):
        add(f'segmany{n}', lambda n=n: (bf.segmany(n), ['m.rp']), lambda n=n: go_segmany(n), timeout=600)
    for d in (100, 1000):
        add(f'nestseg{d}', lambda d=d: (bf.nestseg(d), ['m.rp']), lambda d=d: go_nestseg(d), timeout=300)
    for n in (500, 2000, 5000):
        add(f'idxdir{n}', lambda n=n: (bf.idxdir(n), ['主.rp']), lambda n=n: go_idxdir(n))
    add('dupcross100x50', lambda: bf.dupcross(100, 50), lambda: go_dupcross(100, 50), rrc=1, grc=1)
    for n in (100, 1000, 5000):
        add(f'vardecl{n}', lambda n=n: (bf.vardecl(n), ['m.rp']), lambda n=n: go_vardecl(n))
    for n in (10000, 30000):
        add(f'varbody{n}', lambda n=n: (bf.varbody(n), ['m.rp']), lambda n=n: go_varbody(n))
    add('vardecl20000', lambda: (bf.vardecl(20000), ['m.rp']), lambda: go_vardecl(20000))
    add('varglobal3000', lambda: (bf.varglobal(3000), ['m.rp']), lambda: go_varglobal(3000))
    add('vardotted200', lambda: (bf.vardotted(200)[0], bf.vardotted(200)[1]), lambda: go_vardotted(200), timeout=300)
    for n in (100, 300, 600):
        add(f'maxdag{n}', lambda n=n: rp_maxdag(n), lambda n=n: go_maxdag(n), timeout=600)
    return t


def main():
    fh = OUT.open('a')
    total = 0
    for name, rpgen, gogen, rrc, grc, timeout, go_timeout in build_table():
        if FILTERS and not any(f in name for f in FILTERS):
            continue
        rpfiles, rpentry = rpgen()
        rd = write_rp(name, rpfiles)
        rpcache = WORK / 'rpcache' / name
        env_rp = dict(os.environ, RP_MODULE_CACHE=str(rpcache))
        recs = []
        recs.append(timed(name, 'rp', 'scan', [RPC, '--scan'] + [str(rd / e) for e in rpentry], rd, env_rp, rrc, timeout))
        recs.append(timed(name, 'rp', 'scan-warm', [RPC, '--scan'] + [str(rd / e) for e in rpentry], rd, env_rp, rrc, timeout))
        env_rp_so = dict(os.environ, RP_MODULE_CACHE=str(WORK / 'rpcache-so' / name))  # 编 .so 用全新缓存（与 bench_fn 同口径）
        recs.append(timed(name, 'rp', 'so', [RPC] + [str(rd / e) for e in rpentry] + ['-o', str(rd / 'out.so'), '--no-link-stdlib'], rd, env_rp_so, rrc, timeout))
        gd = write_go(name, gogen())
        cold = timed(name, 'go', 'build', ['go', 'build', './...'], gd, go_env(None), grc, go_timeout)
        recs.append(cold)
        if cold['rc'] == -9:
            print(f'>>> {name} go build-warm SKIP（冷跑已超时，热跑必同病）', flush=True)
            recs.append({'scen': name, 'side': 'go', 'mode': 'build-warm', 'sec': 0, 'rssMB': 0, 'rc': -9, 'ok': False})
        else:
            recs.append(timed(name, 'go', 'build-warm', ['go', 'build', './...'], gd, go_env(None), grc, go_timeout))
        for r in recs:
            fh.write(json.dumps(r) + chr(10))
            fh.flush()
            total += 1
    fh.close()
    print(f'DONE {total} runs appended -> {OUT}')


if __name__ == '__main__':
    main()
