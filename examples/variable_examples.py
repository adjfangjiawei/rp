"""变量声明例子（#20）：第 17 篇每条语义一小例——真全局/块变量/局部/专有绑定、导出唯一、
单独 import 禁令、坏形态拒绝。绑定结果用 ctypes 直读 .so 全局单元字节断言
（02 篇存储形态：bool/none 静态单类型为原生字节 false/none=0、true=1；并集变量仍是
%rp.Value 格，标签 0/1/2 在此归一为同编码 0/0/1。尺寸由 nm -S 给出）。

用法：python3 examples/variable_examples.py
构建产物默认取仓库根目录下 build/bin/rpc，可用环境变量 RP_RPC 覆盖。
每例独立子目录与 RP_MODULE_CACHE（冷缓存），断言 rc、错误子串、单元值与可执行行为。
"""
import ctypes
import os
import pathlib
import shutil
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
RPC = os.environ.get('RP_RPC') or str(ROOT / 'build' / 'bin' / 'rpc')
BASE = ROOT / 'examples' / '_out' / 'rp-var-examples'

NONE, FALSE, TRUE = 0, 0, 1  # 原生字节编码（true=1；false 与 none 同为 0）
results = []


def check(name, ok, detail=''):
    results.append(ok)
    print(f"{'OK ' if ok else 'FAIL'} {name:44s} {detail[:140]}")


def make(name, files):
    d = BASE / name
    d.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(d / 'cache', ignore_errors=True)   # 每例冷缓存：编译器更新后不得复用旧 .o
    for fn, txt in files.items():
        p = d / fn
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(txt)
    return d


def run(d, args):
    env = dict(os.environ, RP_MODULE_CACHE=str(d / 'cache'))
    return subprocess.run([RPC] + args, capture_output=True, text=True, env=env, timeout=120)


def scan_case(name, files, args, expect_rc, sub=''):
    d = make(name, files)
    p = run(d, ['--scan'] + [str(d / a) for a in args])
    err = (p.stderr.strip().splitlines() or [''])[0]
    check(name, p.returncode == expect_rc and sub in err, f'rc={p.returncode} {err}')


def nm_symbols(path):
    p = subprocess.run(['nm', '-D', str(path)], capture_output=True, text=True)
    return [line.split()[-1] for line in p.stdout.splitlines() if line.split()]


CELL_SIZES = {}


def nm_sizes(path):
    p = subprocess.run(['nm', '-D', '-S', str(path)], capture_output=True, text=True)
    sizes = {}
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) == 4:
            try:
                sizes[parts[3]] = int(parts[1], 16)
            except ValueError:
                pass
    CELL_SIZES.clear()
    CELL_SIZES.update(sizes)
    return sizes


def cell(lib, sym):
    # 语义字节读：按存储尺寸解读后归一到 NONE/FALSE/TRUE 编码（0/0/1）；
    # 原生标量按其整数值返回（bool/none 变量外一般不用于布尔断言）。
    size = CELL_SIZES.get(sym, 48)
    addr = ctypes.addressof(ctypes.c_ubyte.in_dll(lib, sym))
    if size == 1:
        return ctypes.c_ubyte.in_dll(lib, sym).value
    if size == 48:
        # 动态格首字段为标签：0=none,1=false,2=true；其余标签按首字节原样
        tag = int.from_bytes(ctypes.string_at(addr, 8), 'little')
        return {0: NONE, 1: FALSE, 2: TRUE}.get(tag, ctypes.c_ubyte.in_dll(lib, sym).value)
    if size == 4:
        return int.from_bytes(ctypes.string_at(addr, 4), 'little', signed=True)
    if size in (8, 16):
        return int.from_bytes(ctypes.string_at(addr, size), 'little', signed=True)
    return ctypes.c_ubyte.in_dll(lib, sym).value


def call_func(lib, syms, suffix):
    sym = [s for s in syms if s.endswith('$' + suffix)][0]
    fn = getattr(lib, sym)
    fn.restype = None
    fn.argtypes = []
    fn()


def so_case(name, files, args, verify):
    d = make(name, files)
    out = d / 'm.so'
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    ok = p.returncode == 0 and out.exists()
    detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    if ok:
        try:
            lib = ctypes.CDLL(str(out))
            nm_sizes(out)
            ok, detail = verify(lib, nm_symbols(out))
        except Exception as e:  # 符号缺失/调用失败即失败，不静默
            ok, detail = False, f'{type(e).__name__}: {e}'
    check(name, ok, detail)


def exe_case(name, files, args):
    d = make(name, files)
    out = d / 'prog'
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    ok = p.returncode == 0 and out.exists()
    if ok:
        q = subprocess.run([str(out)], capture_output=True, timeout=30)
        ok = q.returncode == 0
        detail = f'exe rc={q.returncode}'
    else:
        detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    check(name, ok, detail)


def exe_out_case(name, files, args, expect):
    d = make(name, files)
    out = d / 'prog'
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    ok = p.returncode == 0 and out.exists()
    detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    if ok:
        q = subprocess.run([str(out)], capture_output=True, text=True, timeout=30)
        ok = q.returncode == 0 and q.stdout == expect
        detail = f'rc={q.returncode} out={q.stdout!r}'
    check(name, ok, detail)


def true_sym(scope, name):
    return f'rpG${scope}${name}'


def block_syms(syms, name):
    return [s for s in syms if s.startswith('rpB$') and s.endswith('$' + name)]


def expect_cells(pairs):
    def verify(lib, syms):
        bad = []
        for sym, want in pairs:
            if sym not in syms:
                bad.append(f'缺符号 {sym}')
            elif cell(lib, sym) != want:
                bad.append(f'{sym}={cell(lib, sym)} 期望 {want}')
        return (not bad), '; '.join(bad) if bad else 'cells ok'
    return verify


def with_calls(suffixes, pairs):
    base = expect_cells(pairs)
    def verify(lib, syms):
        for sfx in suffixes:
            call_func(lib, syms, sfx)
        return base(lib, syms)
    return verify


# ---- 真全局：:=、global、声明后同名写同一变量 ----
so_case('true-coloneq-false', {'m.rp': 'module M{↑a:=false}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), FALSE)]))
so_case('true-global-eq', {'m.rp': 'module M{↑global shared a=true}\n', 'main.rp': 'import M\nx=M.a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))
so_case('true-global-semi-none', {'m.rp': 'module M{global shared a\n↑f{b=a}}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), NONE)]))
so_case('true-coloneq-none', {'m.rp': 'module M{↑a:=none}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), NONE)]))
so_case('after-decl-write-same', {'m.rp': 'module M{↑a:=false}\nmodule M{a=true}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))
so_case('cross-file-segment-write', {'a.rp': 'module M{↑a:=false}\n', 'b.rp': 'module M{a=true}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'a.rp', 'b.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))

# ---- 块排在声明前：先写建本块变量（第 17 篇 priority 例） ----
def verify_priority(lib, syms):
    call_func(lib, syms, 'show')
    blocks = [s for s in syms if s.startswith('rpB$') and not s.endswith(('$sb', '$sc'))]
    ok = cell(lib, true_sym('M', 'a')) == FALSE and len(blocks) == 1 and cell(lib, blocks[0]) == TRUE
    return ok, f'true={cell(lib, true_sym("M", "a"))} blocks={[cell(lib, b) for b in blocks]}'
so_case('priority-block-var',
        {'m.rp': 'module M:priority 1{\na=true\n↑show{}}\nmodule M{↑a:=false}\n',
         'main.rp': 'import M\nM.show()\n'},
        ['main.rp', 'm.rp'], verify_priority)
exe_case('priority-block-var-exe',
         {'m.rp': 'module M:priority 1{\na=true\n↑show{}}\nmodule M{↑a:=false}\n',
          'main.rp': 'import M\nM.show()\n'},
         ['main.rp', 'm.rp'])

def verify_top_read(lib, syms):
    blocks = [cell(lib, s) for s in syms if s.startswith('rpB$') and not s.endswith(('$sb', '$sc'))]
    ok = cell(lib, true_sym('M', 'a')) == TRUE and sorted(blocks) == [NONE, NONE]
    return ok, f'true={cell(lib, true_sym("M", "a"))} blocks={sorted(blocks)}'
so_case('top-read-creates-block',
        {'m.rp': 'module M:priority 1{x=a}\nmodule M{↑a:=true}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_top_read)

def verify_block_semi(lib, syms):
    blocks = block_syms(syms, 'a')
    ok = true_sym('M', 'a') not in syms and len(blocks) == 1 and cell(lib, blocks[0]) == TRUE
    return ok, f'blocks={[cell(lib, b) for b in blocks]}'
so_case('block-semi-then-write',
        {'m.rp': 'module M{a;\na=true}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_block_semi)

# ---- 函数体内：先读/先写判据、a; 局部、global 专有、extern ----
so_case('func-def-before-decl-local',
        {'m.rp': 'module M{↑show{a=true}\n↑a:=false}\n', 'main.rp': 'import M\nM.show()\n'},
        ['main.rp', 'm.rp'], with_calls(['show'], [(true_sym('M', 'a'), FALSE)]))
so_case('func-read-first-outer',
        {'m.rp': 'module M{global shared a=false\n↑f{b=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('func-write-first-local',
        {'m.rp': 'module M{global shared a=false\n↑g{a=true}}\n', 'main.rp': 'import M\nM.g()\n'},
        ['main.rp', 'm.rp'], with_calls(['g'], [(true_sym('M', 'a'), FALSE)]))
so_case('func-semi-local',
        {'m.rp': 'module M{global shared a=false\n↑f{a;\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('func-coloneq-local',
        {'m.rp': 'module M{global shared a=false\n↑f{a:=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))

def verify_private(lib, syms):
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    call_func(lib, syms, 'g')
    mid = cell(lib, priv[0]) if priv else -1
    call_func(lib, syms, 'g')
    ok = len(priv) == 1 and true_sym('M', 'own') not in syms and mid == TRUE and cell(lib, priv[0]) == TRUE
    return ok, f'priv={[cell(lib, p) for p in priv]}'
so_case('func-global-private',
        {'m.rp': 'module M{↑g{global own=false\nown=true}}\n', 'main.rp': 'import M\nM.g()\n'},
        ['main.rp', 'm.rp'], verify_private)

def verify_private_semi(lib, syms):
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    call_func(lib, syms, 'g')
    return len(priv) == 1 and cell(lib, priv[0]) == NONE, f'priv={[cell(lib, p) for p in priv]}'
so_case('func-global-semi-private',
        {'m.rp': 'module M{↑g{global own}}\n', 'main.rp': 'import M\nM.g()\n'},
        ['main.rp', 'm.rp'], verify_private_semi)

so_case('extern-write-outer',
        {'m.rp': 'module M{global shared a=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('extern-assign-first',
        {'m.rp': 'module M{global shared a=false\n↑f{extern a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('assign-from-var',
        {'m.rp': 'module M{global shared a=false\nglobal shared b=true\n↑f{c=a\na=b}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE), (true_sym('M', 'b'), TRUE)]))

# ---- 点分：导入模块变量的读/写落到导出单元 ----
so_case('dotted-write-outer',
        {'m.rp': 'module M{↑a:=false}\n', 'main.rp': 'import M\nM.a=true\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))

def verify_dotted_read(lib, syms):
    xs = block_syms(syms, 'x')
    ok = cell(lib, true_sym('M', 'a')) == TRUE and len(xs) == 1 and cell(lib, xs[0]) == TRUE
    return ok, f'x={[cell(lib, x) for x in xs]}'
so_case('dotted-read-value',
        {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M\nx=M.a\n'},
        ['main.rp', 'm.rp'], verify_dotted_read)

def verify_export_prefers_true(lib, syms):
    blocks = block_syms(syms, 'a')
    ok = cell(lib, true_sym('t', 'a')) == TRUE and len(blocks) == 1 and cell(lib, blocks[0]) == NONE
    return ok, f'blocks={[cell(lib, b) for b in blocks]}'
so_case('export-prefers-true',
        {'m.rp': 'module t:priority 1{↑a}\nmodule t{↑a:=true}\n', 'main.rp': 'import t\nx=t.a\n'},
        ['main.rp', 'm.rp'], verify_export_prefers_true)

# ---- 扫描接受（值语义由上面单元例覆盖，这里只看判定通过） ----
scan_case('exported-block-single', {'t.rp': 'module t{↑a}\nmodule t{a;}\n', 'main.rp': 'import t\n'},
          ['main.rp', 't.rp'], 0)
scan_case('assign-none-lit', {'m.rp': 'module M{a=none}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('nested-func-var', {'m.rp': 'module M{global a=false\n↑f{g{b=a\na=true}}}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)
so_case('func-import-independent',
        {'m.rp': 'module M{↑f{}}\n', 'main.rp': 'import M.f\nf()\n'},
        ['main.rp', 'm.rp'], expect_cells([]))

# ---- 拒绝：重复、导出冲突、extern、点分、单独 import、坏形态 ----
scan_case('dup-true-coloneq', {'m.rp': 'module M{a:=true}\nmodule M{a:=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')
scan_case('dup-true-global', {'m.rp': 'module M{global shared x=true}\nmodule M{global shared x=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')
scan_case('dup-true-mixed', {'m.rp': 'module M{global shared x=true}\nmodule M{x:=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')
scan_case('two-exported-blocks', {'t.rp': 'module t{↑a}\nmodule t{↑a}\n', 'main.rp': 'import t\n'},
          ['main.rp', 't.rp'], 1, '有两个')
# 深菱形成员链：路径数随深度指数增长，面条目建面期同源去重后线性（性能回归锁在 bench memberdiamond）
_dia = {'c0.rp': 'module m0{↑x:=true\n}\n'}
for _i in range(1, 13):
    for _s in ('a', 'b'):
        _dia[f'c{_i}{_s}.rp'] = (f'module m{_i}{_s}{{↑import m0.x}}\n' if _i == 1
                                 else f'module m{_i}{_s}{{↑import m{_i-1}a.x\n↑import m{_i-1}b.x}}\n')
_dia['main.rp'] = 'import m12a.x as v\nv=false\n'
scan_case('member-diamond-chain', _dia,
          ['main.rp'] + [f'c{_i}{_s}.rp' for _i in range(1, 13) for _s in ('a', 'b')] + ['c0.rp'], 0)
# 异源同名成员汇入同一模块仍冲突报错（建面去重只删同源重复，不吞异源冲突）
scan_case('member-diamond-conflict', {
    'a.rp': 'module A{↑x:=true\n}\n',
    'b.rp': 'module B{↑x:=false\n}\n',
    'm.rp': 'module M{↑import A.x\n↑import B.x}\n',
    'main.rp': 'import M\n'}, ['main.rp', 'm.rp', 'a.rp', 'b.rp'], 1, '冲突')
scan_case('extern-missing-outer', {'m.rp': 'module M{↑f{extern a\na=true}}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, 'extern 的对象不存在')
scan_case('extern-nonglobal-outer-err', {'m.rp': 'module M{a=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, '没有写 global')
scan_case('extern-at-top', {'m.rp': 'module M{extern a}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, 'extern 只能在函数体内')
scan_case('dotted-unexported', {'m.rp': 'module M{a:=true}\n', 'main.rp': 'import M\nx=M.a\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')
scan_case('dotted-missing-var', {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M\nx=M.b\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')
scan_case('dotted-no-import', {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'x=M.a\n'},
          ['main.rp', 'm.rp'], 1, '还没有导入')
scan_case('func-import-dep-direct',
          {'m.rp': 'module M{global a=false\n↑f{b=a}}\n', 'main.rp': 'import M.f\nf()\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
scan_case('func-import-dep-transitive',
          {'m.rp': 'module M{global a=false\n↑f{g()}\n↑g{b=a}}\n', 'main.rp': 'import M.f\nf()\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
# 变量成员 import（新口径）：先整模块导入再绑定单个变量并掩盖其余，裸名读写落源单元
so_case('var-member-import-bind',
        {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M.a\na=false\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), FALSE)]))
scan_case('var-member-import-missing',
          {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M.b\n'},
          ['main.rp', 'm.rp'], 1, '找不到模块')
scan_case('basic-value-digit', {'m.rp': 'module M{a=1}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('basic-value-string', {'m.rp': 'module M{a="x"}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('dotted-decl-semi', {'m.rp': 'module M{x.y;}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '变量声明只能写简单变量名')
scan_case('dotted-coloneq', {'m.rp': 'module M{x.y:=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '真全局声明只能写简单变量名')
scan_case('reserved-name', {'main.rp': 'true:=false\n'}, ['main.rp'], 1, '文件里只能有')
scan_case('global-missing-name', {'m.rp': 'module M{global :=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '文件里只能有')


# ================= 边界扩充（形态/绑定/导出/点分/单独 import/缓存/规模） =================

def warm_case(name, files, args, pairs):
    d = make(name, files)
    outs = []
    ok = True
    detail = ''
    for k in (1, 2):
        out = d / f'warm{k}.so'
        p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
        if p.returncode != 0 or not out.exists():
            ok, detail = False, f'run{k} rc={p.returncode}'
            break
        outs.append(out.read_bytes())
    if ok and outs[0] != outs[1]:
        ok, detail = False, '两次编译 .so 字节不一致（暖缓存接口恢复漂移）'
    if ok:
        try:
            nm_sizes(d / 'warm2.so')
            ok, detail = expect_cells(pairs)(ctypes.CDLL(str(d / 'warm2.so')), nm_symbols(d / 'warm2.so'))
        except Exception as e:
            ok, detail = False, f'{type(e).__name__}: {e}'
    check(name, ok, detail)


def fromscan_case(name, files, args, pairs):
    d = make(name, files)
    p = run(d, ['--scan'] + [str(d / a) for a in args])
    ok = p.returncode == 0
    detail = f'scan rc={p.returncode}'
    if ok:
        (d / 'map.txt').write_text(p.stdout)
        out = d / 'fs.so'
        q = run(d, ['--from-scan', str(d / 'map.txt'), '-o', str(out), '--no-link-stdlib'])
        ok = q.returncode == 0 and out.exists()
        detail = f'from-scan rc={q.returncode} {(q.stderr.strip().splitlines() or [""])[0]}'
    if ok:
        try:
            nm_sizes(out)
            ok, detail = expect_cells(pairs)(ctypes.CDLL(str(out)), nm_symbols(out))
        except Exception as e:
            ok, detail = False, f'{type(e).__name__}: {e}'
    check(name, ok, detail)


# ---- 形态边界 ----
scan_case('form-spaced-coloneq', {'m.rp': 'module M{a : = true}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-semis-one-line', {'m.rp': 'module M{a=true; b=false; c=true;}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-no-semi-one-line', {'m.rp': 'module M{a=true b=false}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-missing-value-assign', {'m.rp': 'module M{a=}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-missing-value-coloneq', {'m.rp': 'module M{a:=}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-double-eq', {'m.rp': 'module M{a==true}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, '此处应为表达式')
scan_case('form-expr-plus-top', {'m.rp': 'module M{a=b+c}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-trailing-dot-top', {'m.rp': 'module M{a=b.}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, '文件里只能有')
scan_case('form-call-as-value', {'m.rp': 'module M{a=f()}\n↑f{}}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, '多余的')
scan_case('form-extern-dotted', {'m.rp': 'module M{↑f{extern a.b}}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, 'extern 只能写简单变量名')
scan_case('form-reserved-none-lhs', {'m.rp': 'module M{none=true}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 1, '文件里只能有')
scan_case('form-ref-keyword-name', {'m.rp': 'module M{a=global}\n', 'main.rp': 'import M\n'}, ['main.rp', 'm.rp'], 0)
scan_case('form-long-name', {'m.rp': 'module M{' + 'a' * 200 + '=true\nx=' + 'a' * 200 + '}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)

def verify_unicode(lib, syms):
    xs = block_syms(syms, 'x')
    return len(xs) == 1 and cell(lib, xs[0]) == TRUE, f'x={[cell(lib, x) for x in xs]}'
so_case('form-unicode-name',
        {'m.rp': 'module M{变量甲1=true\nx=变量甲1}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_unicode)

# ---- ↑ 导出开关与逐句形态 ----
so_case('arrow-toggle-exports-following',
        {'m.rp': 'module M{\n↑\na:=true\nb:=true}\n', 'main.rp': 'import M\nx=M.a\ny=M.b\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE), (true_sym('M', 'b'), TRUE)]))
scan_case('arrow-stmt-only-self', {'m.rp': 'module M{↑a:=true\nb:=true}\n', 'main.rp': 'import M\nx=M.a\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('arrow-stmt-not-following', {'m.rp': 'module M{↑a:=true\nb:=true}\n', 'main.rp': 'import M\ny=M.b\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')
scan_case('arrow-both-kinds-exported-ok', {'t.rp': 'module t{↑a;}\nmodule t{↑a:=true}\n', 'main.rp': 'import t\n'},
          ['main.rp', 't.rp'], 0)

# ---- 块顶层绑定边界 ----
def verify_read_first(lib, syms):
    a = block_syms(syms, 'a')
    x = block_syms(syms, 'x')
    ok = len(a) == 1 and len(x) == 1 and cell(lib, a[0]) == TRUE and cell(lib, x[0]) == NONE
    return ok, f'a={[cell(lib, s) for s in a]} x={[cell(lib, s) for s in x]}'
so_case('bind-read-first-then-write',
        {'m.rp': 'module M{x=a\na=true}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_read_first)

def verify_decl_then_true(lib, syms):
    a = block_syms(syms, 'a')
    ok = len(a) == 1 and cell(lib, a[0]) == TRUE and cell(lib, true_sym('M', 'a')) == FALSE
    return ok, f'block={[cell(lib, s) for s in a]} true={cell(lib, true_sym("M", "a"))}'
so_case('bind-block-decl-then-priority-true',
        {'m.rp': 'module M:priority 1{a;\na=true}\nmodule M{a:=false}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_decl_then_true)

so_case('bind-semi-after-true-writes-none',
        {'m.rp': 'module M{↑a:=true}\nmodule M{a;}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), NONE)]))
scan_case('bind-dup-true-same-block', {'m.rp': 'module M{a:=true\na:=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')

def verify_nested_plain(lib, syms):
    a = block_syms(syms, 'a')
    ok = cell(lib, true_sym('M', 'a')) == FALSE and len(a) == 1 and cell(lib, a[0]) == TRUE
    return ok, f'block={[cell(lib, s) for s in a]} true={cell(lib, true_sym("M", "a"))}'
so_case('bind-nested-segment-plain',
        {'m.rp': 'module M{global shared a=false\nmodule sub{a=true}}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_nested_plain)
scan_case('bind-nested-dotted-unexported-sub',
          {'m.rp': 'module M{module sub{↑a:=true}}\n', 'main.rp': 'import M\nx=M.sub.a\n'},
          ['main.rp', 'm.rp'], 1, '没有公有的')
so_case('bind-nested-dotted-exported-sub',
        {'m.rp': 'module M{↑ module sub{↑a:=true}}\n', 'main.rp': 'import M\nx=M.sub.a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M$dsub', 'a'), TRUE)]))  # 符号中 '.' 转义为 $d

scan_case('bind-filetop-two-files',
          {'a.rp': 'x:=true\n', 'b.rp': 'x:=false\n', 'main.rp': 'import a\nimport b\n'},
          ['main.rp', 'a.rp', 'b.rp'], 0)
so_case('bind-filetop-vs-segment',
        {'m.rp': 'x:=true\nmodule M{x:=false}\n'},
        ['m.rp'], expect_cells([(true_sym('M', 'x'), FALSE)]))

def verify_no_filetop_leak(lib, syms):
    call_func(lib, syms, 'f')
    f0a = 'rpG$$x40f1$a'  # m.rp 为第二个加载文件（文件号 1）
    ok = f0a in syms and cell(lib, f0a) == FALSE and true_sym('M', 'a') not in syms
    return ok, f'filetop={cell(lib, f0a) if f0a in syms else "missing"}'
so_case('bind-segment-func-no-filetop',
        {'m.rp': 'a:=false\nmodule M{↑f{b=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_no_filetop_leak)

def verify_read_block_outer(lib, syms):
    a = block_syms(syms, 'a')
    call_func(lib, syms, 'f')
    return len(a) == 1 and cell(lib, a[0]) == TRUE, f'block={[cell(lib, s) for s in a]}'
so_case('bind-func-read-blockvar-outer',
        {'m.rp': 'module M{a=false\n↑f{b=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_read_block_outer)

def verify_read_after_def(lib, syms):
    a = block_syms(syms, 'a')
    call_func(lib, syms, 'f')
    return len(a) == 1 and cell(lib, a[0]) == FALSE, f'block={[cell(lib, s) for s in a]}'
so_case('bind-func-read-before-blockvar-created',
        {'m.rp': 'module M{↑f{b=a\na=true}\na=false}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_read_after_def)

def verify_true_rhs_own(lib, syms):
    blocks = sorted(cell(lib, s) for s in block_syms(syms, 'a'))
    ok = cell(lib, true_sym('M', 'a')) == NONE and blocks == [NONE, TRUE]
    return ok, f'true={cell(lib, true_sym("M", "a"))} blocks={blocks}'
so_case('bind-true-decl-rhs-own-name',
        {'m.rp': 'module M:priority 1{a=true}\nmodule M{↑a:=a}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_true_rhs_own)

# ---- 函数体内绑定边界 ----
so_case('fbind-self-assign-reads-first',
        {'m.rp': 'module M{global shared a=false\n↑f{a=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('fbind-semi-reinits-local',
        {'m.rp': 'module M{global shared a=false\n↑f{a=true\na;\nb=a}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('fbind-extern-then-semi-rebinds-local',
        {'m.rp': 'module M{global shared a=false\n↑f{extern a\na=true\na;\na=false}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))

def verify_global_after_reads(lib, syms):
    call_func(lib, syms, 'f')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$a') and not s.endswith('$init')]
    ok = len(priv) == 1 and cell(lib, priv[0]) == TRUE and cell(lib, true_sym('M', 'a')) == FALSE
    return ok, f'priv={[cell(lib, p) for p in priv]} true={cell(lib, true_sym("M", "a"))}'
so_case('fbind-global-after-reads',
        {'m.rp': 'module M{global shared a=false\n↑f{b=a\nglobal a=true\nb=a}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_global_after_reads)

def verify_private_rhs_own(lib, syms):
    call_func(lib, syms, 'f')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    return len(priv) == 1 and cell(lib, priv[0]) == NONE, f'priv={[cell(lib, p) for p in priv]}'
so_case('fbind-private-rhs-own-name',
        {'m.rp': 'module M{↑f{global own=own}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_private_rhs_own)

# 捕获语义（04 篇 4.3）：内层读 enclosing 函数（f）定义点前声明的同名局部，直达该槽——
# f 里 a=true 建的是 f 的本地槽，g 的 b=a 应捕获读到 true（旧口径绑段格读 false 已废）
exe_out_case('fbind-nested-capture-read-enclosing',
        {'m.rp': 'module M{global shared a=false\n↑f{a=true\ng()\ng{b=a\nprint b\na=false}}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp'], 'true\n')
scan_case('fbind-nested-deep',
          {'m.rp': 'module M{↑f{g{h{x=true\ny=x}}}}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)

def verify_nested_private(lib, syms):
    call_func(lib, syms, 'f')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    return len(priv) == 1 and cell(lib, priv[0]) == TRUE, f'priv={[cell(lib, p) for p in priv]}'
so_case('fbind-nested-private',
        {'m.rp': 'module M{↑f{g()\ng{global own=false\nown=true}}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_nested_private)

# ---- 导出边界 ----
def verify_export_created_then_marked(lib, syms):
    a = block_syms(syms, 'a')
    y = block_syms(syms, 'y')
    ok = len(a) == 1 and cell(lib, a[0]) == NONE and len(y) == 1 and cell(lib, y[0]) == NONE
    return ok, f'a={[cell(lib, s) for s in a]} y={[cell(lib, s) for s in y]}'
so_case('export-read-created-then-marked',
        {'m.rp': 'module t{x=a\n↑a;}\n', 'main.rp': 'import t\ny=t.a\n'},
        ['main.rp', 'm.rp'], verify_export_created_then_marked)

def verify_export_block_over_unexported_true(lib, syms):
    y = block_syms(syms, 'y')
    ok = cell(lib, true_sym('t', 'a')) == FALSE and len(y) == 1 and cell(lib, y[0]) == TRUE
    return ok, f'y={[cell(lib, s) for s in y]} true={cell(lib, true_sym("t", "a"))}'
so_case('export-block-when-true-unexported',
        {'m.rp': 'module t:priority 1{↑a\na=true}\nmodule t{a:=false}\n', 'main.rp': 'import t\ny=t.a\n'},
        ['main.rp', 'm.rp'], verify_export_block_over_unexported_true)
scan_case('export-two-segments-same-name-ok',
          {'m.rp': 'module t{↑a}\nmodule u{↑a}\n', 'main.rp': 'import t\nimport u\n'},
          ['main.rp', 'm.rp'], 0)

# ---- 点分边界 ----
so_case('dotted-alias-eq',
        {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'm=import M\ny=m.a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))
scan_case('dotted-alias-as',
          {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M as m\ny=m.a\n'},
          ['main.rp', 'm.rp'], 0)
so_case('dotted-write-in-func',
        {'m.rp': 'module M{import N\n↑f{b=N.a\nN.a=false}}\n',
         'n.rp': 'module N{↑a:=true}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp', 'n.rp'], with_calls(['f'], [(true_sym('N', 'a'), FALSE)]))
scan_case('dotted-after-unimport',
          {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M\nunimport M\nx=M.a\n'},
          ['main.rp', 'm.rp'], 1, '还没有导入')
so_case('dotted-own-segment-no-import',
        {'m.rp': 'module M{↑a:=true\n↑f{b=M.a\nM.a=false}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
scan_case('dotted-to-function', {'m.rp': 'module M{↑a:=true\n↑f{}}\n', 'main.rp': 'import M\nx=M.f\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')
scan_case('dotted-to-submodule', {'m.rp': 'module M{↑ module sub{↑a:=true}}\n', 'main.rp': 'import M\nx=M.sub\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')
scan_case('dotted-write-unexported',
          {'m.rp': 'module M{a:=true}\n', 'main.rp': 'import M\nM.a=false\n'},
          ['main.rp', 'm.rp'], 1, '没有导出的变量')

def verify_dotted_write_block(lib, syms):
    a = block_syms(syms, 'a')
    return len(a) == 1 and cell(lib, a[0]) == FALSE and true_sym('t', 'a') not in syms, f'block={[cell(lib, s) for s in a]}'
so_case('dotted-write-block-exported',
        {'m.rp': 'module t:priority 1{↑a\na=true}\n', 'main.rp': 'import t\nt.a=false\n'},
        ['main.rp', 'm.rp'], verify_dotted_write_block)

def deep_dotted(depth):
    inner = '↑x:=true'
    for i in range(depth, 0, -1):
        inner = f'↑ module s{i}{{{inner}}}'
    seg = '.'.join(f's{i}' for i in range(1, depth + 1))
    return {'m.rp': f'module M{{{inner}}}\n', 'main.rp': 'import M\ny=M.' + seg + '.x\n'}, seg

_files, _seg = deep_dotted(6)
so_case('dotted-deep-6', _files, ['main.rp', 'm.rp'], expect_cells([(true_sym('M$d' + _seg.replace('.', '$d'), 'x'), TRUE)]))  # 符号中 '.' 转义为 $d
_files120, _seg120 = deep_dotted(120)
scan_case('dotted-deep-120', _files120, ['main.rp', 'm.rp'], 0)

# ---- 单独 import 边界 ----
scan_case('imp-dep-via-dotted-read',
          {'m.rp': 'module M{import N\n↑f{b=N.a}}\n', 'n.rp': 'module N{↑a:=true}\n',
           'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp', 'n.rp'], 1, '不能单独 import')
scan_case('imp-dep-via-extern',
          {'m.rp': 'module M{global shared a=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
scan_case('imp-private-only-ok',
          {'m.rp': 'module M{↑f{global own=false\nown=true}}\n', 'main.rp': 'import M.f\nf()\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('imp-local-only-ok',
          {'m.rp': 'module M{↑f{a=true}}\n', 'main.rp': 'import M.f\nf()\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('imp-dep-cycle',
          {'m.rp': 'module M{global a=false\n↑f{g()}\n↑g{f()\nb=a}}\n', 'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
scan_case('imp-dep-cross-file-transitive',
          {'m.rp': 'module M{import N\n↑f{N.g()}}\n',
           'n.rp': 'module N{global a=false\n↑g{b=a}}\n', 'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp', 'n.rp'], 1, '不能单独 import')
scan_case('imp-whole-module-dep-ok',
          {'m.rp': 'module M{global a=false\n↑f{b=a}}\n', 'main.rp': 'import M\nM.f()\n'},
          ['main.rp', 'm.rp'], 0)

# ---- 接口/缓存边界 ----
warm_case('cache-warm-roundtrip',
          {'m.rp': 'module M:priority 1{a=true\n↑show{}}\nmodule M{↑a:=false}\n', 'main.rp': 'import M\nM.show()\n'},
          ['main.rp', 'm.rp'], [(true_sym('M', 'a'), FALSE)])
fromscan_case('cache-fromscan-var',
              {'m.rp': 'module M{global shared a=false\n↑f{b=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
              ['main.rp', 'm.rp'], [(true_sym('M', 'a'), TRUE)])  # main 顶层调用 M.f() 先读后写外层

def verify_changed_value():
    d = make('cache-changed-value-invalidates', {'m.rp': 'module M{↑a:=false}\n', 'main.rp': 'import M\n'})
    out1, out2 = d / 'v1.so', d / 'v2.so'
    p1 = run(d, [str(d / 'main.rp'), str(d / 'm.rp'), '-o', str(out1), '--no-link-stdlib'])
    (d / 'm.rp').write_text('module M{↑a:=true}\n')
    p2 = run(d, [str(d / 'main.rp'), str(d / 'm.rp'), '-o', str(out2), '--no-link-stdlib'])
    ok = p1.returncode == 0 and p2.returncode == 0
    detail = f'rc={p1.returncode}/{p2.returncode}'
    if ok:
        nm_sizes(out1)
        v1 = cell(ctypes.CDLL(str(out1)), true_sym('M', 'a'))
        nm_sizes(out2)
        v2 = cell(ctypes.CDLL(str(out2)), true_sym('M', 'a'))
        ok = v1 == FALSE and v2 == TRUE
        detail = f'before={v1} after={v2}'
    check('cache-changed-value-invalidates', ok, detail)
verify_changed_value()

# ---- 规模边界（正确性） ----
many_locals = ''.join(f'v{i};\nv{i}=true\n' for i in range(500))
exe_case('scale-many-locals-500',
         {'m.rp': '↑ run{' + many_locals + '}\n', 'main.rp': 'import m\nm.run()\n'},
         ['main.rp', 'm.rp'])
many_globals = ''.join(f'global a{i}=false\n' for i in range(300))
scan_case('scale-many-globals-300',
          {'m.rp': 'module M{' + many_globals + '}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)


# ================= 第二批边界（priority 深水/嵌套/交错/豁免/缓存/规模） =================

# ---- priority ----
def verify_prio_same(lib, syms):
    a = block_syms(syms, 'a')
    ok = len(a) == 1 and cell(lib, a[0]) == TRUE and cell(lib, true_sym('M', 'a')) == FALSE
    return ok, f'block={[cell(lib, x) for x in a]} true={cell(lib, true_sym("M", "a"))}'
so_case('prio-same-value-source-order',
        {'m.rp': 'module M:priority 1{a=true}\nmodule M:priority 1{a:=false}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_prio_same)
scan_case('prio-negative-reject', {'m.rp': 'module M:priority -1{a:=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, 'priority 后应为数字')
scan_case('prio-max-value', {'m.rp': 'module M:priority 1000000000{a:=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)

def verify_prio_three(lib, syms):
    a = block_syms(syms, 'a')
    ok = cell(lib, true_sym('M', 'a')) == FALSE and len(a) == 1 and cell(lib, a[0]) == TRUE
    return ok, f'block={[cell(lib, x) for x in a]} true={cell(lib, true_sym("M", "a"))}'
so_case('prio-three-blocks-mixed',
        {'m.rp': 'module M:priority 1{a=true}\nmodule M{a:=false}\nmodule M{a=true}\nmodule M{a=false}\n',
         'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_prio_three)

# ---- 嵌套段落 ----
so_case('nest-both-scopes-true',
        {'m.rp': 'module M{global shared a=false\nmodule sub{global shared a=true}}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), FALSE), (true_sym('M$dsub', 'a'), TRUE)]))
so_case('nest-var-named-like-segment',
        {'m.rp': 'module a{a:=true}\n', 'main.rp': 'import a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('a', 'a'), TRUE)]))

def verify_parent_dotted_child(lib, syms):
    call_func(lib, syms, 'f')
    return cell(lib, true_sym('M$dsub', 'a')) == FALSE, f'child={cell(lib, true_sym("M$dsub", "a"))}'
so_case('nest-parent-func-dotted-child',
        {'m.rp': 'module M{↑ module sub{↑a:=true}\n↑f{M.sub.a=false}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_parent_dotted_child)

# ---- 函数体语句边界交错 ----
so_case('body-var-after-nested-def',
        {'m.rp': 'module M{global shared a=false\n↑f{g{} a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('body-var-after-bare-call',
        {'m.rp': 'module M{global shared a=false\n↑g{b=true}\n↑f{g a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('body-var-after-paren-call',
        {'m.rp': 'module M{global shared a=false\n↑g{b=true}\n↑f{g() a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('body-var-in-bare-block',
        {'m.rp': 'module M{global shared a=false\n↑f{{a=true}}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('body-if-word-junk-not-parsed',
        {'m.rp': 'module M{global shared a=false\n↑f{if a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
scan_case('body-string-value-accepted', {'m.rp': 'module M{↑f{a="s"}}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('form-crlf-lines', {'m.rp': 'module M{global a=false\r\n↑f{b=a\r\na=true}}\r\n', 'main.rp': 'import M\r\nM.f()\r\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('form-eof-no-newline', {'m.rp': 'module M{a:=true}', 'main.rp': 'import M'},
          ['main.rp', 'm.rp'], 0)
scan_case('form-decl-rhs-dotted-self', {'m.rp': 'module M{↑a:=M.a}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)

# ---- extern / 专有深水 ----
so_case('fbind-extern-binds-blockvar',
        {'m.rp': 'module M{global a=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], lambda lib, syms: (call_func(lib, syms, 'f'),
            (len(block_syms(syms, 'a')) == 1 and cell(lib, block_syms(syms, 'a')[0]) == TRUE,
             'block ok'))[1])

def verify_extern_true_latest(lib, syms):
    call_func(lib, syms, 'f')
    a = block_syms(syms, 'a')
    ok = cell(lib, true_sym('M', 'a')) == TRUE and len(a) == 1 and cell(lib, a[0]) == FALSE
    return ok, f'true={cell(lib, true_sym("M", "a"))} block={[cell(lib, x) for x in a]}'
so_case('fbind-extern-picks-true-when-both',
        {'m.rp': 'module M:priority 1{a=false}\nmodule M{a:=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_extern_true_latest)
so_case('fbind-extern-in-nested',
        {'m.rp': 'module M{global shared a=false\n↑f{g{extern a\na=true} g()}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))

def verify_semi_after_global(lib, syms):
    call_func(lib, syms, 'g')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    return len(priv) == 1 and cell(lib, priv[0]) == NONE, f'priv={[cell(lib, x) for x in priv]}'
so_case('fbind-semi-after-global-private',
        {'m.rp': 'module M{↑g{global own=false\nown;}}\n', 'main.rp': 'import M\nM.g()\n'},
        ['main.rp', 'm.rp'], verify_semi_after_global)

def verify_assign_before_global(lib, syms):
    call_func(lib, syms, 'f')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$a') and not s.endswith('$init')]
    ok = len(priv) == 1 and cell(lib, priv[0]) == TRUE and cell(lib, true_sym('M', 'a')) == TRUE
    return ok, f'priv={[cell(lib, x) for x in priv]}'
so_case('fbind-assign-before-global',
        {'m.rp': 'module M{global shared a=true\n↑f{a=false\nglobal a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_assign_before_global)

def verify_nested_cant_read_private(lib, syms):  # 捕获语义（04 篇 4.3）：内层可直读 enclosing 函数的专有格（旧"读不到"口径已废）
    call_func(lib, syms, 'f')
    priv = [s for s in syms if s.startswith('rpP$') and s.endswith('$own') and not s.endswith('$init')]
    return len(priv) == 1 and cell(lib, priv[0]) == TRUE, f'priv={[cell(lib, x) for x in priv]}'
so_case('fbind-nested-reads-not-private',
        {'m.rp': 'module M{↑f{global own=true\ng{x=own}\ng()}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], verify_nested_cant_read_private)

# ---- 顶层语句与调用交错 ----
def verify_top_interleave(lib, syms):
    ok = cell(lib, true_sym('M', 'a')) == FALSE and cell(lib, true_sym('M', 'b')) == TRUE
    return ok, f'a={cell(lib, true_sym("M", "a"))} b={cell(lib, true_sym("M", "b"))}'
so_case('top-interleave-call-between-writes',
        {'m.rp': 'module M{global shared b=false\nglobal shared a=false\n↑f{extern b\nb=a}\na=true\nf()\na=false}\n',
         'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_top_interleave)

# ---- 导出/重复跨文件 ----
scan_case('export-dup-cross-file',
          {'a.rp': 'module t{↑a}\n', 'b.rp': 'module t{↑a}\n', 'main.rp': 'import t\n'},
          ['main.rp', 'a.rp', 'b.rp'], 1, '有两个')
so_case('export-assign-marks-true',
        {'m.rp': 'module M{a:=true}\nmodule M{↑a=false}\n', 'main.rp': 'import M\nx=M.a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), FALSE)]))

# ---- 单独 import 深水 ----
scan_case('imp-dep-via-dotted-write',
          {'m.rp': 'module M{import N\n↑f{N.a=false}}\n', 'n.rp': 'module N{↑a:=true}\n', 'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp', 'n.rp'], 1, '不能单独 import')
scan_case('imp-dep-via-nested-call',
          {'m.rp': 'module M{global a=false\n↑f{g()\ng{b=a}}}\n', 'main.rp': 'import M.f\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
scan_case('imp-filetop-func-dep',
          {'m.rp': 'global a=false\n↑f{b=a}\n', 'main.rp': 'import m.f\nf()\n'},
          ['main.rp', 'm.rp'], 1, '不能单独 import')
scan_case('imp-filetop-func-independent',
          {'m.rp': '↑f{}\n', 'main.rp': 'import m.f\nf()\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('imp-whole-plus-single-ok',
          {'m.rp': 'module M{global a=false\n↑f{b=a}}\n', 'main.rp': 'import M\nimport M.f\nf()\n'},
          ['main.rp', 'm.rp'], 0)
scan_case('imp-single-plus-whole-ok',
          {'m.rp': 'module M{global a=false\n↑f{b=a}}\n', 'main.rp': 'import M.f\nimport M\nM.f()\n'},
          ['main.rp', 'm.rp'], 0)

# ---- 缓存深水 ----
warm_case('cache-warm-allforms',
          {'m.rp': 'module M{global shared a=false\n↑f{extern a\na=true\nglobal own\nown=false}}\n',
           'main.rp': 'import M\nM.f()\n'},
          ['main.rp', 'm.rp'], [(true_sym('M', 'a'), TRUE)])

def verify_scan_warm_identical():
    d = make('cache-scan-warm-identical', {'m.rp': 'module M{global a=false\n↑f{b=a}}\n', 'main.rp': 'import M\n'})
    p1 = run(d, ['--scan', str(d / 'main.rp'), str(d / 'm.rp')])
    p2 = run(d, ['--scan', str(d / 'main.rp'), str(d / 'm.rp')])
    check('cache-scan-warm-identical', p1.returncode == 0 and p1.stdout == p2.stdout and p1.stdout != b'',
          f'rc={p1.returncode}/{p2.returncode} equal={p1.stdout == p2.stdout}')
verify_scan_warm_identical()

# ---- 规模正确性 ----
def deep_seg(depth):
    inner = '↑x:=true'
    for i in range(depth, 0, -1):
        inner = f'↑ module s{i}{{{inner}}}'
    seg = '.'.join(f's{i}' for i in range(1, depth + 1))
    return {'m.rp': f'module M{{{inner}}}\n', 'main.rp': 'import M\ny=M.' + seg + '.x\n'}
scan_case('scale-deepseg-500', deep_seg(500), ['main.rp', 'm.rp'], 0)
many_globals2 = ''.join(f'global a{i}=false\n' for i in range(2000))
scan_case('scale-many-globals-2000',
          {'m.rp': 'module M{' + many_globals2 + '}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 0)
many_body = ''.join(f'v{i};\nv{i}=true\nw{i}=v{i}\n' for i in range(2000))
exe_case('scale-many-body-2000',
         {'m.rp': '↑ run{' + many_body + '}\n', 'main.rp': 'import m\nm.run()\n'},
         ['main.rp', 'm.rp'])


# ---- 新口径实现补例：shared/:=、成员导入绑入、↑ 再导出、函数内 import ----
def verify_two_blocks(lib, syms):
    a = block_syms(syms, 'a')
    return len(a) == 2 and sorted(cell(lib, x) for x in a) == [FALSE, TRUE], f'blocks={[cell(lib, x) for x in a]}'
so_case('new-global-plain-two-blocks',
        {'m.rp': 'module M{global a=true}\nmodule M{a=false}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], verify_two_blocks)
so_case('new-global-coloneq-true',
        {'m.rp': 'module M{global a:=true}\nmodule M{a=false}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), FALSE)]))
so_case('new-global-shared-semi',
        {'m.rp': 'module M{global shared a\n↑f{b=a}}\n', 'main.rp': 'import M\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), NONE)]))

so_case('new-member-import-mask',
        {'hello.rp': 'module hello{↑dog:=true\n↑cat:=true}\n',
         'main.rp': 'import hello.dog as puppy\npuppy=false\ncat=false\n'},
        ['main.rp', 'hello.rp'], expect_cells([(true_sym('hello', 'dog'), FALSE), (true_sym('hello', 'cat'), TRUE)]))
so_case('new-member-import-seq-rebind',
        {'a.rp': 'module A{↑x:=true}\n', 'b.rp': 'module B{↑y:=false}\n',
         'main.rp': 'import A.x as v\nv=false\nimport B.y as v\nv=true\n'},
        ['main.rp', 'a.rp', 'b.rp'], expect_cells([(true_sym('A', 'x'), FALSE), (true_sym('B', 'y'), TRUE)]))
so_case('new-same-member-multi-alias',
        {'a.rp': 'module M{↑x:=true}\n',
         'main.rp': 'import M.x as v0\nimport M.x as v1\nimport M.x as v2\nv0=false\nv1=true\n'},
        ['main.rp', 'a.rp'], expect_cells([(true_sym('M', 'x'), TRUE)]))
so_case('new-toggle-import-many',
        {'a.rp': 'module M{↑x:=true\n↑f{b=x\nx=false}}\n',
         'main.rp': 'import M\nunimport M\nimport M\nunimport M\nimport M\nM.f()\nM.x=true\n'},
        ['main.rp', 'a.rp'], expect_cells([(true_sym('M', 'x'), TRUE)]))
so_case('new-module-multi-alias',
        {'a.rp': 'module M{↑x:=false\n↑f{b=x\nx=true}}\n',
         'main.rp': 'import M as A\nimport M as B\nA.f()\nB.x=false\n'},
        ['main.rp', 'a.rp'], expect_cells([(true_sym('M', 'x'), FALSE)]))
so_case('new-member-import-func-after',
        {'hello.rp': 'module hello{↑dog:=true}\n',
         'seg.rp': 'module segmod{import hello.dog as puppy\n↑f{b=puppy\npuppy=false}}\n',
         'entry.rp': 'import segmod\nsegmod.f()\n'},
        ['entry.rp', 'seg.rp', 'hello.rp'], with_calls(['f'], [(true_sym('hello', 'dog'), FALSE)]))
scan_case('new-member-import-unexported',
          {'hello.rp': 'module hello{dog:=true}\n', 'main.rp': 'import hello.dog\n'},
          ['main.rp', 'hello.rp'], 1, '找不到模块')

so_case('new-func-import-member-seq',
        {'hello.rp': 'module hello{↑dog:=true\n↑cat:=false}\n',
         'main.rp': 'module main{↑f{import hello.dog as x\nx=false\nimport hello.cat as x\nx=true}}\n'},
        ['main.rp', 'hello.rp'], with_calls(['f'], [(true_sym('hello', 'dog'), FALSE), (true_sym('hello', 'cat'), TRUE)]))
so_case('new-func-import-module-dotted',
        {'a.rp': 'module std{↑ module hello{↑dog:=true}}\n',
         'main.rp': 'module main{↑f{import std.hello as h\nh.dog=false}}\n'},
        ['main.rp', 'a.rp'], with_calls(['f'], [(true_sym('std$dhello', 'dog'), FALSE)]))
so_case('new-func-import-func-call',
        {'hello.rp': 'module hello{global shared hit:=false\n↑bark{b=hit\nhit=true}}\n',
         'main.rp': 'module main{↑f{import hello.bark\nbark()}}\n'},
        ['main.rp', 'hello.rp'], with_calls(['f'], [(true_sym('hello', 'hit'), TRUE)]))
so_case('new-func-import-then-extern',
        {'hello.rp': 'module hello{↑dog:=true}\n',
         'main.rp': 'module main{dog:=true\n↑f{import hello.dog as dog\ndog=false\nextern dog\ndog=true}}\n'},
        ['main.rp', 'hello.rp'], with_calls(['f'], [(true_sym('hello', 'dog'), FALSE), (true_sym('main', 'dog'), TRUE)]))
scan_case('new-func-shared-rejected',
          {'main.rp': 'module main{↑f{global shared a=true}}\n'},
          ['main.rp'], 1, 'shared 只能在段落顶层写')
scan_case('new-func-reexport-rejected',
          {'hello.rp': 'module hello{}\n', 'main.rp': 'module main{↑f{↑import hello}}\n'},
          ['main.rp', 'hello.rp'], 1, '再导出只能在段落顶层写')

so_case('new-reexport-flat',
        {'a.rp': 'module std{↑ module hello{↑dog:=true\n↑x:=false\n↑bark{dog=false}}}\n',
         'agg.rp': 'module big{↑import std.hello\n↑import std.hello as h\n↑mine:=true}\n',
         'main.rp': 'import big\nbig.dog=false\nbig.h.x=true\nbig.bark()\n'},
        ['main.rp', 'a.rp', 'agg.rp'],
        expect_cells([(true_sym('std$dhello', 'dog'), FALSE), (true_sym('std$dhello', 'x'), TRUE), (true_sym('big', 'mine'), TRUE)]))
so_case('new-reexport-bare-call-inside',
        {'a.rp': 'module std{↑ module hello{global shared hit:=false\n↑bark{b=hit\nhit=true}}}\n',
         'agg.rp': 'module big{↑import std.hello\n↑go{bark()}}\n',
         'main.rp': 'import big\nbig.go()\n'},
        ['main.rp', 'a.rp', 'agg.rp'], with_calls(['go'], [(true_sym('std$dhello', 'hit'), TRUE)]))
so_case('new-reexport-member-single',
        {'a.rp': 'module std{↑ module hello{↑dog:=true\n↑cat:=false}}\n',
         'agg.rp': 'module big{↑import std.hello.dog}\n',
         'main.rp': 'import big\nbig.dog=false\n'},
        ['main.rp', 'a.rp', 'agg.rp'], expect_cells([(true_sym('std$dhello', 'dog'), FALSE)]))
scan_case('new-reexport-member-missing',
          {'a.rp': 'module std{↑ module hello{↑dog:=true}}\n',
           'agg.rp': 'module big{↑import std.hello.nope}\n', 'main.rp': 'import big\n'},
          ['main.rp', 'a.rp', 'agg.rp'], 1, '找不到模块')
scan_case('new-reexport-func-conflict',
          {'a.rp': 'module std{↑ module hello{↑f{}}}\n',
           'agg.rp': 'module big{↑import std.hello\n↑f{}}\n', 'main.rp': 'import big\n'},
          ['main.rp', 'a.rp', 'agg.rp'], 1, '冲突')
scan_case('new-reexport-var-conflict',
          {'a.rp': 'module std{↑ module hello{↑x:=true}}\n',
           'agg.rp': 'module big{↑import std.hello\n↑x=false}\n', 'main.rp': 'import big\n'},
          ['main.rp', 'a.rp', 'agg.rp'], 1, '冲突')
# 经再导出层成员导入：沿 ↑ 登记递归找源成员（变量绑源单元、函数绑源函数；别名虚作用域同理）
so_case('new-reexport-member-import-var',
        {'impl.rp': 'module base{↑x:=true\n}\n',
         'w0.rp': 'module mid{↑import base}\n',
         'main.rp': 'import mid.x as v\nv=false\n'},
        ['main.rp', 'impl.rp', 'w0.rp'],
        expect_cells([(true_sym('base', 'x'), FALSE)]))
so_case('new-reexport-member-import-func',
        {'impl.rp': 'module base{↑x:=true\n↑f{b=x\nx=false}}\n',
         'w0.rp': 'module mid{↑import base}\n',
         'main.rp': 'import base\nimport mid.f as g\ng()\n'},
        ['main.rp', 'impl.rp', 'w0.rp'],
        expect_cells([(true_sym('base', 'x'), FALSE)]))
so_case('new-reexport-member-import-alias',
        {'a.rp': 'module std{↑ module hello{↑x:=true\n}}\n',
         'agg.rp': 'module big{↑import std.hello as h}\n',
         'main.rp': 'import big.h.x as v\nv=false\n'},
        ['main.rp', 'a.rp', 'agg.rp'],
        expect_cells([(true_sym('std$dhello', 'x'), FALSE)]))
scan_case('new-reexport-member-import-alias-func',
          {'a.rp': 'module std{↑ module hello{↑bark{b=true}}}\n',
           'agg.rp': 'module big{↑import std.hello as h}\n',
           'main.rp': 'import big.h.bark as g\ng()\n'},
          ['main.rp', 'a.rp', 'agg.rp'], 0)
so_case('new-reexport-member-import-chain',
        {'impl.rp': 'module base{↑x:=true\n}\n',
         'w1.rp': 'module m1{↑import base}\n',
         'w2.rp': 'module m2{↑import m1}\n',
         'main.rp': 'import m2.x as v\nv=false\n'},
        ['main.rp', 'impl.rp', 'w1.rp', 'w2.rp'],
        expect_cells([(true_sym('base', 'x'), FALSE)]))
so_case('new-reexport-member-import-single',
        {'impl.rp': 'module base{↑x:=true\n↑y:=true\n}\n',
         'w0.rp': 'module mid{↑import base.x}\n',
         'main.rp': 'import mid.x as v\nv=false\n'},
        ['main.rp', 'impl.rp', 'w0.rp'],
        expect_cells([(true_sym('base', 'x'), FALSE), (true_sym('base', 'y'), TRUE)]))
so_case('new-reexport-member-import-infunc',
        {'impl.rp': 'module base{↑x:=true\n}\n',
         'w0.rp': 'module mid{↑import base}\n',
         'main.rp': 'module main{↑f{import mid.x as v\nv=false}}\n'},
        ['main.rp', 'impl.rp', 'w0.rp'],
        with_calls(['f'], [(true_sym('base', 'x'), FALSE)]))
scan_case('new-reexport-member-import-missing',
          {'impl.rp': 'module base{↑x:=true\n}\n',
           'w0.rp': 'module mid{↑import base}\n',
           'main.rp': 'import mid.nope as v\n'},
          ['main.rp', 'impl.rp', 'w0.rp'], 1, '找不到模块')

so_case('new-shared-import-module',
        {'a.rp': 'module std{↑ module hello{↑dog:=true}}\n',
         'agg.rp': 'module big{↑global shared import std.hello as dog}\nmodule other{import std.hello as dog\ndog.dog=false}\n'},
        ['agg.rp', 'a.rp'], expect_cells([(true_sym('big', 'dog'), NONE), (true_sym('std$dhello', 'dog'), FALSE)]))
scan_case('new-shared-import-dup',
          {'a.rp': 'module std{↑ module hello{↑dog:=true}\n↑ module other{↑cat:=true}}\n',
           'agg.rp': 'module big{↑global shared import std.hello as dog}\nmodule big{↑global shared import std.other as dog}\n'},
          ['agg.rp', 'a.rp'], 1, '已定义')
so_case('new-global-import-func-access',
        {'a.rp': 'module std{↑ module hello{↑dog:=true}}\n',
         'agg.rp': 'module big{global import std.hello as dog\n↑show{dog.dog=false}}\n',
         'main.rp': 'import big\nbig.show()\n'},
        ['main.rp', 'a.rp', 'agg.rp'], with_calls(['show'], [(true_sym('std$dhello', 'dog'), FALSE)]))

# 全局作用域语句内 := 重声明：写已有外层格（03 篇），while 体内写条件变量须能让循环结束
exe_case('stmt-colon-if-writes-outer',
         {'m.rp': 'a=10\nif 1==1{\n a:=true\n}\nprint a\n'},
         ['m.rp'])
exe_case('stmt-colon-while-writes-outer',
         {'m.rp': 'a=false\nwhile a=false{\n a:=true\n}\nprint a\n'},
         ['m.rp'])

# 静态 string 下标 ord、bytes 下标直读、负数整除/取模（向零截断）与变量除数循环
exe_out_case('ord-index-bytes-negdiv-values',
             {'m.rp': 's="hello"\nprint ord(s[0])\nprint ord(s[4])\nprint ord("")\nb=bytes("abc")\nprint b[0]+b[2]\nprint (0-7)//2\nprint (0-7)%2\n'},
             ['m.rp'], '104\n111\n0\n196\n-3\n-1\n')
exe_out_case('var-divisor-loop-value',
             {'m.rp': 'd=7\nn=1000\ns=0\nwhile n>0{\nn↓\ns↑(n//d)\ns↑(n%d)\nd↑\nif d>9{\nd=3\n}}\nprint s\n'},
             ['m.rp'], '97114\n')
# 带参函数：运行期参数累加进外层格子
exe_out_case('fn-arg-loop-value',
             {'m.rp': 'global s=0\nadd v ↓{global extern s\ns↑v}\nn=100\nwhile n>0{\nn↓\nadd(n%7)}\nprint s\n'},
             ['m.rp'], '295\n')
# bytes 实参仍是副本：参数内改写不影响调用处（免深拷贝只对非 bytes/tuple 静态类型生效）
exe_out_case('fn-arg-bytes-copy-semantics',
             {'m.rp': 'b=bytes("abc")\nf v ↓{v[0]=9\nprint v[0]}\nf(b)\nprint b[0]\n'},
             ['m.rp'], '9\n97\n')

# 自有字符串所有权：覆写源格、元组持有与 delete 后别名值完好（引用计数增减不误释放）
exe_out_case('str-owner-alias-overwrite',
             {'m.rp': 's="ab"↑3\nu=s\ns="cd"↑2\nprint u\nprint s\nn=7\nt=@s,n@\ns="zz"↑2\nprint t[0]\nprint t[1]\ndelete s\nprint u\n'},
             ['m.rp'], 'abababab\ncdcdcd\ncdcdcd\n7\nabababab\n')
exe_out_case('str-owner-loop-checksum',
             {'m.rp': 'c=0\nn=20000\nk=4\nwhile n>0{\nn↓\ns="ab"↑k\nu=s\nc↑ord(s[n%8])\nc↑ord(u[n%8])\n}\nprint c\n'},
             ['m.rp'], '3900000\n')
exe_out_case('str-delete-alias-literal',
             {'m.rp': 's="ab"↑2\nu=s\ndelete s\nprint u\nw="lit"\nv=w\ndelete w\nprint v\nprint "ok"\n'},
             ['m.rp'], 'ababab\nlit\nok\n')
exe_out_case('fn-arg-string-value',
             {'m.rp': 's="ab"↑2\nf v ↓{print v}\nf(s)\ns="zz"↑2\nprint s\n'},
             ['m.rp'], 'ababab\nzzzzzz\n')
# 第 8 篇 289 行允许形态：只读参加拼接、结果落到别的变量，源变量不变
exe_out_case('str-readonly-concat-print',
             {'m.rp': 's="x"\nprint s+"y"\nprint s\n'},
             ['m.rp'], 'xy\nx\n')
exe_out_case('str-concat-result-other-var',
             {'m.rp': 's="x"\nt=s+"y"\nprint t\nprint s\n'},
             ['m.rp'], 'xy\nx\n')
# 普通变量字符串自有存储：增长跨越初始容量后别名快照仍是上一轮的值、元组持有转堆副本、
# 函数内局部同走自有存储、delete 后变量置 none 再赋值重新写满
# 长度编译期可知纪律（第 8 篇）后循环内增长长度不可存入栈格：展开为逐条已知长度的增长序列，
# 仍跨越自有存储容量档（16→32→64），u 快照在 s 覆写后保持上一长度
_grow_src = 's="?"\nu="?"\nbad=0\n'
for _gk in range(1, 31):
    _grow_src += f's="ab"↑{_gk}\nu=s\nif len(u)!={2*(_gk+1)}{{bad↑}}\n'
_grow_src += 's="zz"\nprint bad\nprint len(s)\nprint len(u)\n'
exe_out_case('str-grow-alias-snapshot', {'m.rp': _grow_src},
             ['m.rp'], '0\n2\n62\n')
exe_out_case('str-tuple-escape-overwrite',
             {'m.rp': 's="abcdefghij"↑30\nt=@s,9@\ns="q"↑5\nprint len(t[0])\nprint t[0][0]\nprint t[1]\nprint len(s)\n'},
             ['m.rp'], '310\na\n9\n6\n')
exe_out_case('str-local-grow-loop',
             {'m.rp': 'f{\ns="x"\nc=0\nn=1000\nk=1\nwhile n>0{\nn↓\nk↑\ns="ab"↑3\nc=c+2*k+2\n}\ns="ab"↑3\nprint c\nprint s[7]\n}\nf()\n'},
             ['m.rp'], '1005000\nb\n')
# len 只认编译期长度，栈上（局部/参数）与静态区同规：可算合法并折叠为常量，不可算报错
exe_out_case('len-local-known', {'m.rp': 'f{\ns="abc"\nprint len(s)\n}\nf()\n'},
             ['m.rp'], '3\n')
scan_case('len-local-illegal', {'m.rp': 'f{\ns="abc"\nif random(2)==0{\ns="abcde"\n}\nprint len(s)\n}\nf()\n'},
          ['m.rp'], 1, '需要编译期已知长度')
exe_out_case('len-param-known', {'m.rp': 'f v ↓{print len(v)}\nf("abc")\n'},
             ['m.rp'], '3\n')
scan_case('len-param-illegal', {'m.rp': 'f v ↓{print len(v)}\nf("abc")\nf("a")\n'},
          ['m.rp'], 1, '需要编译期已知长度')
scan_case('len-static-illegal', {'m.rp': 's="ab"\nif random(2)==0{\ns="abcd"\n}\nprint len(s)\n'},
          ['m.rp'], 1, '需要编译期已知长度')
exe_out_case('str-delete-then-reassign',
             {'m.rp': 's="ab"↑3\nprint s\ndelete s\nprint s\ns="z"↑2\nprint s\n'},
             ['m.rp'], 'abababab\nnone\nzzz\n')
# 全局普通变量字符住静态存储区：200 万字节在静态区内正常；超限（如 5000 万）按溢出终止、不转堆（探针已核）
exe_out_case('str-huge-repeat-global',
             {'m.rp': 'a=2000000\ns="a"↑a\nprint len(s)\n'},
             ['m.rp'], '2000001\n')
# 嵌套拼接/重复/自重复落普通变量：操作数直接写入目标存储，不生成中间堆缓冲（语义逐字对照）
exe_out_case('str-nested-concat-repeat',
             {'m.rp': 's=("ab"+"cd")↑3\nprint s\nprint len(s)\n'},
             ['m.rp'], 'abcdabcdabcdabcd\n16\n')
exe_out_case('str-nested-repeat-concat',
             {'m.rp': 'k=3\ns=("ab"↑k)+"c"\nprint s\nprint len(s)\n'},
             ['m.rp'], 'ababababc\n9\n')
exe_out_case('str-nested-selfrepeat',
             {'m.rp': 's=("ab"+"cd")↑\nprint s\n'},
             ['m.rp'], 'abcdabcd\n')
exe_out_case('str-nested-fn-selfrepeat',
             {'m.rp': 'f n ↓{\ns=("ab"↑n)↑\nprint 4*n+4\nprint s[2*n]\nprint s[2*n+1]\n}\nf(1000)\n'},
             ['m.rp'], '4004\na\nb\n')
exe_out_case('str-nested-fn-concat-repeat',
             {'m.rp': 'f n ↓{\ns=("ab"+"cd")↑2\nprint s\n}\nf(0)\n'},
             ['m.rp'], 'abcdabcdabcd\n')
exe_out_case('str-nested-neg-and-empty-self',
             {'m.rp': 'k=0-2\nt=("x"↑k)+"y"\nprint t\nprint len(t)\ns=""↑\nprint len(s)\nprint ord(s)\n'},
             ['m.rp'], 'y\n1\n1\n32\n')
exe_out_case('str-nested-loop-grow',
             {'m.rp': 'c=0\nn=100000\nk=2\nwhile n>0{\nn↓\nk↑\ns=("ab"↑3)+"c"\nc↑ord(s[5])\n}\nprint c\n'},
             ['m.rp'], '9800000\n')
exe_out_case('str-nested-snapshot-after-overwrite',
             {'m.rp': 's=("ab"+"cd")↑3\nt=s\ns="z"\nprint t\nprint s\nprint len(t)\n'},
             ['m.rp'], 'abcdabcdabcdabcd\nz\n16\n')
exe_out_case('str-nested-mixed-snapshot',
             {'m.rp': 'k=2\ns=("ab"↑k)+"c"\nt=s+s\nprint t\nprint len(t)\n'},
             ['m.rp'], 'abababcabababc\n14\n')
# 静态 bytes 下标写（含循环内动态下标）：原地写；写越界按 02 篇，可判定报错、判定不了是未定义行为，绝不补 0 增长
exe_out_case('bytes-index-write-loop',
             {'m.rp': 'b=bytes("abc")\nb[0]↑\nprint b[0]\nprint b[1]\nn=3\nwhile n>0{\nn↓\nb[n%3]↑\nprint b[0]+b[1]+b[2]\n}\n'},
             ['m.rp'], '98\n98\n296\n297\n298\n')


# bytes 写值域与写下标（02 篇）：编译期可判定越界报错；判定不了不报错
scan_case('bytes-write-value-literal-err', {'m.rp': 'b=bytes(1)\nb[0]=256\n'}, ['m.rp'], 1, '写入超出 0 到 255')
scan_case('bytes-write-value-expr-err', {'m.rp': 'b=bytes(1)\nb[0]=200+100\n'}, ['m.rp'], 1, '写入超出 0 到 255')
scan_case('bytes-write-value-random1000-err', {'m.rp': 'b=bytes(1)\nb[0]=random(1000)\n'}, ['m.rp'], 1, '写入超出 0 到 255')
exe_out_case('bytes-write-value-random100-ok', {'m.rp': 'b=bytes(1)\nb[0]=random(100)\nprint b[0]<100\n'}, ['m.rp'], 'true\n')
scan_case('bytes-write-index-oob-err', {'m.rp': 'b=bytes("hé")\nb[5]=10\n'}, ['m.rp'], 1, '下标超出范围')
scan_case('bytes-write-index-random-ok', {'m.rp': 'b=bytes("hé")\nb[random(1000)]=10\n'}, ['m.rp'], 0, '')
scan_case('bytes-append-stack-err', {'m.rp': 'b=bytes(1)\nb←←←100\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')
exe_out_case('bytes-append-heap-ok', {'m.rp': 'unsafe *b=bytes(1)\nb←←←100\nprint b\ndelete b\n'}, ['m.rp'], 'bytes([0,100])\n')


# 变量拼接定长直写（02/08 篇）：操作数确切长度传播，u 按 20B/30B 定长格一次定型、结果直写格内，不走临时缓冲
exe_out_case('str-concat-var-inline20', {'m.rp': 's="abcdefghij"\nt="klmnopqrst"\nu=""\nc=0\nn=20\nwhile n>0{\nu=s+t\nc↑ord(u[n%20])\nn↓\n}\nprint c\n'}, ['m.rp'], '2130\n')
exe_out_case('str-concat-chain-inline30', {'m.rp': 's="abcdefghij"\nt="klmnopqrst"\nu=""\nc=0\nn=30\nwhile n>0{\nu=(s+t)+s\nc↑ord(u[n%30])\nn↓\n}\nprint c\n'}, ['m.rp'], '3145\n')


# 只读输入参数别名（04 篇签名）：add 的 v 体内只读，签名变 ptr 直指调用方格（名字实参零拷贝），参数矛盾形态不别名
exe_out_case('fn-arg-readonly-alias-name', {'m.rp': 'global s=0\nadd v ↓{global extern s\ns↑v}\nn=7\nadd(n)\nprint s\nprint n\n'}, ['m.rp'], '7\n7\n')
exe_out_case('fn-arg-readonly-alias-expr', {'m.rp': 'global s=0\nadd v ↓{global extern s\ns↑v}\nn=10\nadd(n%7)\nprint s\n'}, ['m.rp'], '3\n')
exe_out_case('fn-arg-writeback-noalias', {'m.rp': 'add v ↓{v↑1\nprint v}\nn=5\nadd(n)\nprint n\n'}, ['m.rp'], '6\n5\n')

# 堆变量只看左侧 *（08 篇）：shared 是真全局标记、不表示堆；unsafe/unique/weak 必须带 *；weak 只能引用已有堆变量
exe_out_case('heap-bare-star', {'m.rp': '*p=1\np=5\nprint p\n'}, ['m.rp'], '5\n')
exe_out_case('heap-bare-star-bytes', {'m.rp': '*b=bytes(1)\nb←←←100\nprint b\n'}, ['m.rp'], 'bytes([0,100])\n')
exe_out_case('heap-unique-star', {'m.rp': 'unique *i=1\nprint i\n'}, ['m.rp'], '1\n')
scan_case('heap-unsafe-no-star-err', {'m.rp': 'unsafe p=1\n'}, ['m.rp'], 1, 'unsafe 必须修饰堆变量')
scan_case('heap-unique-no-star-err', {'m.rp': 'unique p=1\n'}, ['m.rp'], 1, 'unique 必须修饰堆变量')
scan_case('heap-weak-no-star-err', {'m.rp': '*q=10\nweak p=q\n'}, ['m.rp'], 1, 'weak 必须修饰堆变量')
scan_case('heap-weak-literal-err', {'m.rp': 'weak *p=1\n'}, ['m.rp'], 1, 'weak 是弱引用，只能引用已有的堆变量，不能用普通值初始化')
scan_case('heap-weak-ordinary-err', {'m.rp': 'q=10\nweak *p=q\n'}, ['m.rp'], 1, 'weak 是弱引用，只能引用已有的堆变量')
exe_out_case('heap-weak-ref-mutate', {'m.rp': '*q=10\nweak *p=q\nq=20\nprint p\n'}, ['m.rp'], '20\n')
exe_out_case('heap-weak-delete-none', {'m.rp': '*q=10\nweak *p=q\ndelete q\nprint p\n'}, ['m.rp'], 'none\n')
exe_out_case('heap-new-star', {'m.rp': '*p=new 10\np=11\nprint p\n'}, ['m.rp'], '11\n')
exe_out_case('addr-getaddress-eq', {'m.rp': 'q=5\nprint getaddress(q)==getaddress(q)\n'}, ['m.rp'], 'true\n')
exe_out_case('addr-plain-store', {'m.rp': 'q=5\na=getaddress(q)\na=0\nprint q\n'}, ['m.rp'], '5\n')
exe_out_case('addr-bind-write', {'m.rp': 'q=5\na=address(getaddress(q))\na=7\nprint q\n'}, ['m.rp'], '7\n')
exe_out_case('addr-var-operand', {'m.rp': 'q=5\np=getaddress(q)\nr=address(p)\nr=7\nprint q\n'}, ['m.rp'], '7\n')
exe_out_case('addr-literal-pool', {'m.rp': 'b=address(getaddress("hello"))\nprint b\n'}, ['m.rp'], 'hello\n')
exe_out_case('addr-bytes-wrap', {'m.rp': 'b=address(getaddress(bytes("hello")))\nb[0]=72\nprint b\n'}, ['m.rp'], 'bytes([72,101,108,108,111])\n')
exe_out_case('addr-bytes-var-wrap', {'m.rp': 's="hello"\nb=address(getaddress(bytes(s)))\nprint b\n'}, ['m.rp'], 'bytes([104,101,108,108,111])\n')
exe_out_case('addr-bytes-short-overwrite', {'m.rp': 'b=address(getaddress(bytes("hello")))\nb=bytes("xy")\nprint b\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('bytes-short-reassign', {'m.rp': 'b=bytes("hello")\nb=bytes("xy")\nprint b\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('fn-bytes-short-reassign', {'m.rp': 'f{b=bytes("hello")\nb=bytes("xy")\nprint b}\nf\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('addr-bytes-dead-init', {'m.rp': 'b=address(getaddress(bytes("hello")))\nb=bytes("xy")\nprint b\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('fn-addr-bytes-dead-init', {'m.rp': 'f{b=address(getaddress(bytes("hello")))\nb=bytes("xy")\nprint b}\nf\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('addr-bytes-dead-varsrc', {'m.rp': 's="hello"\nb=address(getaddress(bytes(s)))\nb=bytes("xy")\nprint b\n'}, ['m.rp'], 'bytes([120,121])\n')
exe_out_case('addr-bytes-live-read-first', {'m.rp': 'b=address(getaddress(bytes("hello")))\nprint b\nb=bytes("xy")\nprint b\n'}, ['m.rp'], 'bytes([104,101,108,108,111])\nbytes([120,121])\n')
exe_out_case('addr-bytes-read-poolbind', {'m.rp': 'b=address(getaddress(bytes("hello")))\nprint b\nb=bytes("xy")\nprint b\nprint bytes("hello")\n'}, ['m.rp'], 'bytes([104,101,108,108,111])\nbytes([120,121])\nbytes([120,121,0,0,0])\n')
exe_out_case('addr-pool-dual-view', {'m.rp': 's=address(getaddress("hello"))\nb=address(getaddress(bytes("hello")))\nprint s\nprint b\n'}, ['m.rp'], 'hello\nbytes([104,101,108,108,111])\n')
exe_out_case('fn-addr-bytes-read-poolbind', {'m.rp': 'f{b=address(getaddress(bytes("hello")))\nprint b\nb=bytes("xy")\nprint b}\nf\n'}, ['m.rp'], 'bytes([104,101,108,108,111])\nbytes([120,121])\n')
exe_out_case('addr-direct-fn-assign', {'m.rp': 'f{b=address(getaddress("hello"))\nb="xy"\nprint b}\nf\n'}, ['m.rp'], 'xy\n')
exe_out_case('addr-bytes-read-modify-pristine', {'m.rp': 'b=address(getaddress(bytes("hello")))\nprint b\nb[0]=72\nprint b\nprint bytes("hello")\n'}, ['m.rp'], 'bytes([104,101,108,108,111])\nbytes([72,101,108,108,111])\nbytes([104,101,108,108,111])\n')

print(f'TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}')
