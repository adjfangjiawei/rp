"""无参函数例子（#18）：定义登记/调用校验矩阵、函数导入、IR 编译链接与动态调用。

用法：python3 examples/function_examples.py
构建产物默认取仓库根目录下 build/bin/rpc，可用环境变量 RP_RPC 覆盖。
每例独立子目录与 RP_MODULE_CACHE（冷缓存），断言 rc、错误子串、nm 符号与可执行行为。
"""
import ctypes
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
RPC = os.environ.get('RP_RPC') or str(ROOT / 'build' / 'bin' / 'rpc')
BASE = ROOT / 'examples' / '_out' / 'rp-fn-examples'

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


def nm_dynsym(path):
    p = subprocess.run(['nm', '-D', str(path)], capture_output=True, text=True)
    return p.stdout


def compile_case(name, files, args, out_name, dynsym_must=(), dynsym_must_not=(), call_suffix=None, expect_rc=0):
    d = make(name, files)
    out = d / out_name
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    if expect_rc != 0:
        check(name, p.returncode == expect_rc and not out.exists(), f'rc={p.returncode}')
        return d, out
    ok = p.returncode == 0 and out.exists()
    detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    if ok and out_name.endswith('.so'):
        dyn = nm_dynsym(out)
        for sfx in dynsym_must:
            if not any(line.strip().endswith('$' + sfx) for line in dyn.splitlines()):
                ok = False
                detail += f' 缺动态符号 ${sfx}'
        for sfx in dynsym_must_not:
            if any(line.strip().endswith('$' + sfx) for line in dyn.splitlines()):
                ok = False
                detail += f' 不应有动态符号 ${sfx}'
        if ok and call_suffix:
            sym = [line.split()[-1] for line in dyn.splitlines() if line.strip().endswith('$' + call_suffix)]
            try:
                lib = ctypes.CDLL(str(out))
                fn = getattr(lib, sym[0])
                fn.restype = None
                fn.argtypes = []
                fn()
            except Exception as e:  # 加载/调用失败即本例失败
                ok = False
                detail += f' 调用失败: {e}'
    if ok and not out_name.endswith(('.so', '.o')):
        r = subprocess.run([str(out)], capture_output=True, timeout=30)
        ok = r.returncode == 0
        detail += f' run_rc={r.returncode}'
    check(name, ok, detail)
    return d, out


def main():
    shutil.rmtree(BASE, ignore_errors=True)
    BASE.mkdir(parents=True, exist_ok=True)

    # ---- 扫描正例：形态矩阵 ----
    scan_case('top-def', {'m.rp': 'f{}\n'}, ['m.rp'], 0)
    scan_case('exported-top', {'m.rp': '↑ f{}\n'}, ['m.rp'], 0)
    scan_case('seg-def', {'m.rp': 'module M{↑ f{}}\n'}, ['m.rp'], 0)
    # 函数成员再导出传递链：↑import 上层.f 逐级透传，入口 import m2.f 并调用
    scan_case('member-func-reexport-chain', {
        'c0.rp': 'module m0{↑ f{}}\n',
        'c1.rp': 'module m1{↑import m0.f}\n',
        'c2.rp': 'module m2{↑import m1.f}\n',
        'main.rp': 'import m2.f as g\ng()\n'}, ['main.rp', 'c2.rp', 'c1.rp', 'c0.rp'], 0)
    # 传递链上缺成员仍报错（放行不得吞掉真缺失）
    scan_case('member-func-reexport-missing', {
        'c0.rp': 'module m0{↑ q{}}\n',
        'c1.rp': 'module m1{↑import m0.f}\n',
        'c2.rp': 'module m2{↑import m1.f}\n',
        'main.rp': 'import m2.f as g\ng()\n'}, ['main.rp', 'c2.rp', 'c1.rp', 'c0.rp'], 1)
    scan_case('nested', {'m.rp': 'f{inner{} inner()}\n'}, ['m.rp'], 0)
    scan_case('nested-two-level', {'m.rp': 'f{a{b{} b()} a()}\n'}, ['m.rp'], 0)
    scan_case('paren-forward-top', {'m.rp': 'f()\nf{}\n'}, ['m.rp'], 0)
    scan_case('bare-after-def', {'m.rp': 'f{}\nf\n'}, ['m.rp'], 0)
    scan_case('recursion', {'m.rp': 'f{f()}\n'}, ['m.rp'], 1, '无穷递归')
    scan_case('body-forward-paren', {'m.rp': 'f{g() g{}}\n'}, ['m.rp'], 0)
    scan_case('cross-file-segment', {
        'main.rp': 'import M\nM.f()\n',
        'a.rp': 'module M{↑ f{g()}}\n',
        'b.rp': 'module M{g{}}\n'}, ['main.rp', 'a.rp', 'b.rp'], 0)
    scan_case('qualified-file-module', {
        'main.rp': 'import 几何\n几何.面积()\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 0)
    scan_case('qualified-nested-module', {
        'main.rp': 'import std.hello\nstd.hello.hello()\n',
        'a.rp': 'module std{↑ module hello{↑ hello{}}}\n'}, ['main.rp', 'a.rp'], 0)
    scan_case('import-func-name', {
        'main.rp': 'import 几何.面积\n面积()\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 0)
    scan_case('import-func-eq-alias', {
        'main.rp': 's=import 几何.面积\ns()\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 0)
    scan_case('import-func-as-alias', {
        'main.rp': 'import 几何.面积 as s\ns()\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 0)
    scan_case('unimport-func', {
        'main.rp': 'import 几何.面积\nunimport 面积\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 0)
    scan_case('segment-import-func', {
        'main.rp': 'module M{↑ f{}}\nmodule N{import M.f\nh{f()}}\n'}, ['main.rp'], 0)
    scan_case('same-module-unexported-qualified', {
        'm.rp': 'module M{g{} f{M.g()}}\n'}, ['m.rp'], 0)
    scan_case('body-unresolved-nojudge', {
        'm.rp': 'f{unknown\nprint x}\n'}, ['m.rp'], 0)
    scan_case('body-paren-unresolved-error', {
        'm.rp': 'f{zzz(9) print 1}\n'}, ['m.rp'], 1, '不存在（未定义或未导入）')
    scan_case('body-unknown-paren-func-error', {
        'm.rp': 'module p{\n ↑ global a=10\n ↑ 面积{\n global extern a\n print a\n 未知函数()\n }\n}\nimport p\np.面积()\nprint p.a\np.a="你好"\np.面积()\n'}, ['m.rp'], 1, "函数 '未知函数' 不存在")
    scan_case('body-var-basic-value', {
        'm.rp': 'f{a=1}\n'}, ['m.rp'], 0)
    scan_case('body-cross-segment-unregistered-error', {
        'm.rp': 'module A{f{}}\nmodule B{g{f()}}\n'}, ['m.rp'], 1, '不存在（未定义或未导入）')

    # ---- 扫描反例 ----
    scan_case('dup-same-file', {'m.rp': 'f{}\nf{}\n'}, ['m.rp'], 1, '已定义')
    scan_case('dup-cross-file-segment', {
        'main.rp': 'import M\n',
        'a.rp': 'module M{f{}}\n',
        'b.rp': 'module M{f{}}\n'}, ['main.rp', 'a.rp', 'b.rp'], 1, '已定义')
    scan_case('dup-nested-same-parent', {'m.rp': 'f{a{} a{}}\n'}, ['m.rp'], 1, '已定义')
    scan_case('bare-before-def-top', {'m.rp': 'f\nf{}\n'}, ['m.rp'], 1, '还没有定义')
    scan_case('bare-before-def-body', {'m.rp': 'g{f f{}}\n'}, ['m.rp'], 1, '还没有定义')
    scan_case('qualified-unexported', {
        'main.rp': 'import M\nM.g()\n',
        'a.rp': 'module M{g{}}\n'}, ['main.rp', 'a.rp'], 1, '没有公有的')
    scan_case('qualified-nonexistent-func', {
        'main.rp': 'import M\nM.x()\n',
        'a.rp': 'module M{↑ f{}}\n'}, ['main.rp', 'a.rp'], 1, '没有函数')
    scan_case('qualified-no-import', {
        'main.rp': 'M.f()\n',
        'a.rp': 'module M{↑ f{}}\n'}, ['main.rp', 'a.rp'], 1, '还没有导入')
    scan_case('import-unexported-func', {
        'main.rp': 'import M.g\n',
        'a.rp': 'module M{g{}}\n'}, ['main.rp', 'a.rp'], 1, '没有公有的函数')
    scan_case('import-nonexistent-func', {
        'main.rp': 'import M.x\n',
        'a.rp': 'module M{}\n'}, ['main.rp', 'a.rp'], 1, '找不到')
    scan_case('nested-invisible-top', {'m.rp': 'f{inner{}}\ninner()\n'}, ['m.rp'], 1, '文件里只能有')
    scan_case('bare-unresolved-top', {'m.rp': 'zzz\n'}, ['m.rp'], 1, '文件里只能有')
    scan_case('unimport-then-use-top', {
        'main.rp': 'import 几何.面积 as s\nunimport s\ns()\n',
        '几何.rp': '↑ 面积{}\n'}, ['main.rp', '几何.rp'], 1, '文件里只能有')

    # ---- 编译/链接/运行 ----
    compile_case('so-exported-callable', {
        'lib.rp': '↑ run{helper()}\nhelper{}\n'}, ['lib.rp'], 'out.so',
        dynsym_must=('run',), call_suffix='run')
    compile_case('so-cross-module', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M{↑ f{g()}}\n',
        'b.rp': 'module M{g{}}\n'}, ['main.rp', 'a.rp', 'b.rp'], 'out.so',
        dynsym_must=('top', 'f'), call_suffix='top')
    compile_case('so-nested-outer', {
        'lib.rp': '↑ outer{inner{} inner()}\n'}, ['lib.rp'], 'out.so',
        dynsym_must=('outer',), call_suffix='outer')
    compile_case('so-hidden-cross-file-segment', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M{↑ f{g()}}\n',
        'b.rp': 'module M{g{}}\n'}, ['main.rp', 'a.rp', 'b.rp'], 'out.so',
        dynsym_must=('top',), dynsym_must_not=('g',), call_suffix='top')
    # 入口写在入口文件全局：函数任意命名，顶层调用即启动执行（不需要定义 main 函数）
    compile_case('exe-entry-any-name', {
        'main.rp': 'run{f()}\nf{}\nrun()\n'}, ['main.rp'], 'prog')
    # 函数名恰好叫 main 也只是普通函数，顶层调用到才执行；全部内容可写在入口文件全局
    compile_case('exe-entry-all-global', {
        'main.rp': 'main{}\n甲{}\nmain()\n甲()\n'}, ['main.rp'], 'prog')
    compile_case('exe-cross-module', {
        'main.rp': 'import M\nM.f()\n',
        'a.rp': 'module M{↑ f{}}\n'}, ['main.rp', 'a.rp'], 'prog')
    # priority 段序：数字小者先、无 priority 最后（init 内 call 顺序由下面的 objdump 例核对）
    compile_case('exe-priority-segments', {
        'main.rp': 'module a:priority 2{fb()}\nmodule b:priority 1{fa()}\n↑ fa{}\n↑ fb{}\n'}, ['main.rp'], 'prog')
    # 顶层调用执行序核对：objdump 看 init 内 call 目标顺序 fa(1) -> fb(2) -> fc(无)
    d = make('priority-init-order', {
        'main.rp': 'module a:priority 2{fb()}\nmodule b:priority 1{fa()}\nmodule c{fc()}\n↑ fa{}\n↑ fb{}\n↑ fc{}\n'})
    p = run(d, [str(d / 'main.rp'), '-o', str(d / 'ord.o'), '--no-link-stdlib'])
    od = subprocess.run(['objdump', '-dr', str(d / 'ord.o')], capture_output=True, text=True).stdout if p.returncode == 0 else ''
    i1, i2, i3 = od.find('$fa-'), od.find('$fb-'), od.find('$fc-')
    check('priority-init-order', p.returncode == 0 and 0 < i1 < i2 < i3, f'pos={i1},{i2},{i3}')
    # 嵌套段 priority：内层段的顶层调用按内层段数字排（编译运行冒烟）
    compile_case('exe-priority-nested', {
        'main.rp': 'module a:priority 1{module b:priority 2{fb()}}\n↑ fb{}\n'}, ['main.rp'], 'prog')
    # 跨文件 priority：模块段带数字，限定路径调用照常解析链接
    compile_case('so-priority-cross-file', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M:priority 1{↑ f{}}\n'}, ['main.rp', 'a.rp'], 'out.so',
        dynsym_must=('top',), call_suffix='top')
    compile_case('object-only', {
        'lib.rp': '↑ f{}\n'}, ['lib.rp'], 'out.o')

    # ---- 两阶段：from-scan 冷（缺对象时按源生成）与暖（删源命中缓存） ----
    d = make('fromscan-cold', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M{↑ f{}}\n'})
    ps = run(d, ['--scan', str(d / 'main.rp')])
    (d / 'map.txt').write_text(ps.stdout)
    p = run(d, ['--from-scan', str(d / 'map.txt'), '-o', str(d / 'out.so'), '--no-link-stdlib'])
    check('fromscan-cold', p.returncode == 0 and (d / 'out.so').exists() and '$top' in nm_dynsym(d / 'out.so'),
          f'rc={p.returncode}')

    # priority 记录进接口（v10）：from-scan 冷解析恢复后顺序键不变、编译成功
    d = make('fromscan-priority', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M:priority 3{↑ f{}}\n'})
    ps = run(d, ['--scan', str(d / 'main.rp')])
    (d / 'map.txt').write_text(ps.stdout)
    p = run(d, ['--from-scan', str(d / 'map.txt'), '-o', str(d / 'out.so'), '--no-link-stdlib'])
    check('fromscan-priority', p.returncode == 0 and (d / 'out.so').exists() and '$top' in nm_dynsym(d / 'out.so'),
          f'rc={p.returncode}')
    # priority 接口恢复后删源暖读：记录里带数字，删源仍须能编
    d = make('fromscan-priority-warm', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M:priority 3{↑ f{}}\n'})
    ps = run(d, ['--scan', str(d / 'main.rp')])
    (d / 'map.txt').write_text(ps.stdout)
    p0 = run(d, [str(d / 'main.rp'), '-o', str(d / 'first.so'), '--no-link-stdlib'])
    for f in ('main.rp', 'a.rp'):
        (d / f).unlink()
    p = run(d, ['--from-scan', str(d / 'map.txt'), '-o', str(d / 'out.so'), '--no-link-stdlib'])
    check('fromscan-priority-warm', p0.returncode == 0 and p.returncode == 0 and (d / 'out.so').exists(),
          f'rc0={p0.returncode} rc={p.returncode}')

    d = make('fromscan-warm-deleted-src', {
        'main.rp': 'import M\n↑ top{M.f()}\n',
        'a.rp': 'module M{↑ f{}}\n'})
    ps = run(d, ['--scan', str(d / 'main.rp')])
    (d / 'map.txt').write_text(ps.stdout)
    p0 = run(d, [str(d / 'main.rp'), '-o', str(d / 'first.so'), '--no-link-stdlib'])
    for f in ('main.rp', 'a.rp'):
        (d / f).unlink()
    p = run(d, ['--from-scan', str(d / 'map.txt'), '-o', str(d / 'out.so'), '--no-link-stdlib'])
    check('fromscan-warm-deleted-src', p0.returncode == 0 and p.returncode == 0 and (d / 'out.so').exists(),
          f'rc0={p0.returncode} rc={p.returncode}')

    # 二进制接口损坏（翻字节）回落重解析：warm 输出与冷跑逐字节一致（v14 尾校验和拒绝损坏文件）
    # v17 起含表达式层的文件不写接口，本例须用纯声明文件（仅 import + 变量声明）才有 .rpmod 可 corrupt
    d = make('iface-corrupt-fallback', {
        'main.rp': 'import M\n',
        'a.rp': 'module M{↑x:=true}\n'})
    p0 = run(d, ['--scan', str(d / 'main.rp')])
    rpmods = list((d / 'cache').rglob('*.rpmod'))
    ok = p0.returncode == 0 and bool(rpmods)
    if rpmods:
        data = bytearray(rpmods[0].read_bytes())
        data[len(data) // 2] ^= 0xFF
        rpmods[0].write_bytes(bytes(data))
    p1 = run(d, ['--scan', str(d / 'main.rp')])
    check('iface-corrupt-fallback', ok and p1.returncode == 0 and p1.stdout == p0.stdout,
          f'rc0={p0.returncode} rc={p1.returncode} same={p1.stdout == p0.stdout}')

    # 表达式层文件不进接口缓存：同一源码热缓存连跑结果须逐次一致（v17 前含表达式层文件也写
    # 接口，第二次命中恢复丢掉 print 语句，未导入检查被绕过、再链接缺 main）
    d = make('warm-expr-layer-rerun', {
        'main.rp': 'module big{↑ dog:=false}\nprint big.dog\n'})
    p1 = run(d, [str(d / 'main.rp'), '-o', str(d / 'prog'), '--no-link-stdlib'])
    p2 = run(d, [str(d / 'main.rp'), '-o', str(d / 'prog'), '--no-link-stdlib'])
    ok = (p1.returncode == 1 and p2.returncode == 1 and p1.stderr == p2.stderr
          and "还没有导入 'big'" in p2.stderr)
    (d / 'main.rp').write_text('module big{↑ dog:=false}\nimport big\nprint big.dog\n')
    p3 = run(d, [str(d / 'main.rp'), '-o', str(d / 'prog'), '--no-link-stdlib'])
    r3 = subprocess.run([str(d / 'prog')], capture_output=True, text=True, timeout=30) if p3.returncode == 0 else None
    ok = ok and p3.returncode == 0 and r3 is not None and r3.stdout == 'false\n'
    check('warm-expr-layer-rerun', ok, f'rc1={p1.returncode} rc2={p2.returncode} rc3={p3.returncode}')

    # 对象缓存键含表达式层源内容：只改 print 的常量再编译须产出新对象（旧键不含表达式层会命中陈旧对象）
    d = make('warm-objcache-expr-change', {'main.rp': 'print 1\n'})
    p1 = run(d, [str(d / 'main.rp'), '-o', str(d / 'prog'), '--no-link-stdlib'])
    r1 = subprocess.run([str(d / 'prog')], capture_output=True, text=True, timeout=30) if p1.returncode == 0 else None
    (d / 'main.rp').write_text('print 2\n')
    p2 = run(d, [str(d / 'main.rp'), '-o', str(d / 'prog'), '--no-link-stdlib'])
    r2 = subprocess.run([str(d / 'prog')], capture_output=True, text=True, timeout=30) if p2.returncode == 0 else None
    ok = (r1 is not None and r1.stdout == '1\n' and r2 is not None and r2.stdout == '2\n')
    check('warm-objcache-expr-change', ok,
          f'out1={r1.stdout.strip() if r1 else None} out2={r2.stdout.strip() if r2 else None}')

    print(f'TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}')
    sys.exit(0 if all(results) else 1)


if __name__ == '__main__':
    main()
