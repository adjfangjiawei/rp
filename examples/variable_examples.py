"""变量声明例子（#20）：第 17 篇每条语义一小例——真全局/块变量/局部/专有绑定、导出唯一、
单独 import 禁令、坏形态拒绝。绑定结果用 ctypes 直读 .so 全局单元字节断言
（编码：0=none、1=false、2=true）。

用法：python3 examples/variable_examples.py
构建产物默认取仓库根目录下 build/bin/rpc，可用环境变量 RP_RPC 覆盖。
每例独立子目录与 RP_MODULE_CACHE（冷缓存），断言 rc、错误子串、单元值与可执行行为。
"""
import ctypes
import os
import pathlib
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
RPC = os.environ.get('RP_RPC') or str(ROOT / 'build' / 'bin' / 'rpc')
BASE = ROOT / 'examples' / '_out' / 'rp-var-examples'

NONE, FALSE, TRUE = 0, 1, 2
results = []


def check(name, ok, detail=''):
    results.append(ok)
    print(f"{'OK ' if ok else 'FAIL'} {name:44s} {detail[:140]}")


def make(name, files):
    d = BASE / name
    d.mkdir(parents=True, exist_ok=True)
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


def cell(lib, sym):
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
so_case('true-global-eq', {'m.rp': 'module M{↑global a=true}\n', 'main.rp': 'import M\nx=M.a\n'},
        ['main.rp', 'm.rp'], expect_cells([(true_sym('M', 'a'), TRUE)]))
so_case('true-global-semi-none', {'m.rp': 'module M{global a\n↑f{b=a}}\n', 'main.rp': 'import M\n'},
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
    blocks = [s for s in syms if s.startswith('rpB$')]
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
    blocks = [cell(lib, s) for s in syms if s.startswith('rpB$')]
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
        {'m.rp': 'module M{global a=false\n↑f{b=a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('func-write-first-local',
        {'m.rp': 'module M{global a=false\n↑g{a=true}}\n', 'main.rp': 'import M\nM.g()\n'},
        ['main.rp', 'm.rp'], with_calls(['g'], [(true_sym('M', 'a'), FALSE)]))
so_case('func-semi-local',
        {'m.rp': 'module M{global a=false\n↑f{a;\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), FALSE)]))
so_case('func-coloneq-local',
        {'m.rp': 'module M{global a=false\n↑f{a:=true}}\n', 'main.rp': 'import M\nM.f()\n'},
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
        {'m.rp': 'module M{global a=false\n↑f{extern a\na=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('extern-assign-first',
        {'m.rp': 'module M{global a=false\n↑f{extern a=true}}\n', 'main.rp': 'import M\nM.f()\n'},
        ['main.rp', 'm.rp'], with_calls(['f'], [(true_sym('M', 'a'), TRUE)]))
so_case('assign-from-var',
        {'m.rp': 'module M{global a=false\nglobal b=true\n↑f{c=a\na=b}}\n', 'main.rp': 'import M\nM.f()\n'},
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
scan_case('dup-true-global', {'m.rp': 'module M{global x=true}\nmodule M{global x=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')
scan_case('dup-true-mixed', {'m.rp': 'module M{global x=true}\nmodule M{x:=false}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '重复声明')
scan_case('two-exported-blocks', {'t.rp': 'module t{↑a}\nmodule t{↑a}\n', 'main.rp': 'import t\n'},
          ['main.rp', 't.rp'], 1, '有两个')
scan_case('extern-missing-outer', {'m.rp': 'module M{↑f{extern a\na=true}}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '找不到外层变量')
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
# 变量成员 import：导入求值阶段即拒绝（M.a 不是模块、也不是函数），口径为拒绝单独 import 变量
scan_case('var-member-import',
          {'m.rp': 'module M{↑a:=true}\n', 'main.rp': 'import M.a\n'},
          ['main.rp', 'm.rp'], 1, '找不到模块')
scan_case('bad-value-digit', {'m.rp': 'module M{a=1}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '赋的值只能写')
scan_case('bad-value-string', {'m.rp': 'module M{a="x"}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '赋的值只能写')
scan_case('dotted-decl-semi', {'m.rp': 'module M{x.y;}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '变量声明只能写简单变量名')
scan_case('dotted-coloneq', {'m.rp': 'module M{x.y:=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '真全局声明只能写简单变量名')
scan_case('reserved-name', {'main.rp': 'true:=false\n'}, ['main.rp'], 1, '文件里只能有')
scan_case('global-missing-name', {'m.rp': 'module M{global :=true}\n', 'main.rp': 'import M\n'},
          ['main.rp', 'm.rp'], 1, '文件里只能有')

print(f'TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}')
