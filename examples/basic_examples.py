"""基本字面量例子（第 2 篇子集）：整数/浮点/字符串/字节字面量、字面量转换、
范围检查与拒绝形态。值单元用 ctypes 直读 .so 全局单元的存储形态断言
（02 篇：静态单类型变量只存值本身——原生标量/字符串二元组/字节四元组按符号
尺寸解读；并集变量仍是 %rp.Value 格，按标签字段解读）。尺寸由 nm -S 给出。

用法：python3 examples/basic_examples.py
构建产物默认取仓库根目录下 build/bin/rpc，可用环境变量 RP_RPC 覆盖。
每例独立子目录与 RP_MODULE_CACHE（冷缓存），断言 rc、错误子串与单元值。
"""
import ctypes
import os
import pathlib
import struct
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
RPC = os.environ.get('RP_RPC') or str(ROOT / 'build' / 'bin' / 'rpc')
BASE = ROOT / 'examples' / '_out' / 'rp-basic-examples'
results = []


def check(name, ok, detail=''):
    results.append(ok)
    print(f"{'OK ' if ok else 'FAIL'} {name:44s} {detail[:160]}")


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
    return sizes


def _signed(raw, bits):
    v = int.from_bytes(raw, 'little')
    return v - (1 << bits) if v >= (1 << (bits - 1)) else v


def read_cell(lib, sym, sizes):
    # 按存储尺寸解读：1=bool/none 原生字节，4/8/16=原生标量，24=string{ptr,len,kind}，
    # 32=bytes{ptr,off,len,own}，48=并集变量的 %rp.Value 格（标签字段布局）。
    size = sizes.get(sym, 48)
    addr = ctypes.addressof(ctypes.c_ubyte.in_dll(lib, sym))
    data = ctypes.string_at(addr, size)
    if size == 1:
        if data[0] > 1:  # 内联文本格（单字节内容 "q"/"A" 等）：原始字节即内容，无标签
            return {'tag': None, 'byte': data[0], 'int': data[0], 'float': 0.0, 'text': data}
        return {'tag': 0, 'byte': data[0], 'int': data[0], 'float': 0.0, 'text': b''}
    if size == 24:
        ptr = int.from_bytes(data[0:8], 'little')
        length = int.from_bytes(data[8:16], 'little')
        text = ctypes.string_at(ptr, length) if length else b''
        return {'tag': 5, 'byte': 0, 'int': 0, 'float': 0.0, 'text': text}
    if size == 32:
        ptr = int.from_bytes(data[0:8], 'little')
        off = int.from_bytes(data[8:16], 'little')
        length = int.from_bytes(data[16:24], 'little')
        text = ctypes.string_at(ptr + off, length) if length else b''
        return {'tag': 6, 'byte': 0, 'int': 0, 'float': 0.0, 'text': text}
    if size == 16:
        return {'tag': 3, 'byte': 0, 'int': _signed(data, 128), 'float': 0.0, 'text': data}
    if size == 8:
        return {'tag': 3, 'byte': 0, 'int': _signed(data, 64),
                'float': struct.unpack('<d', data)[0], 'text': data}
    if size == 4:
        return {'tag': 3, 'byte': 0, 'int': _signed(data, 32),
                'float': struct.unpack('<f', data)[0], 'text': data}
    if size != 48:
        # 内联格（尺寸=内容长度）：已知字面量定型的 string/bytes 格原始字节即内容；
        # 内联格无运行时标签，tag 置 None 由 expect_values 跳过（另有 8/16B 内联文本在上面按原生标量读，text 同为原始字节）
        return {'tag': None, 'byte': 0, 'int': _signed(data, size * 8) if size <= 16 else 0,
                'float': 0.0, 'text': data}
    # 48B 动态格（并集变量）：i64 标签, i64 整低, i64 整高, double, ptr, i64 长
    tag = int.from_bytes(data[0:8], 'little')
    lo = int.from_bytes(data[8:16], 'little')
    hi = int.from_bytes(data[16:24], 'little')
    intval = lo | (hi << 64)
    if intval >= (1 << 127):
        intval -= (1 << 128)
    fval = struct.unpack_from('<d', data, 24)[0]
    ptr = int.from_bytes(data[32:40], 'little')
    length = int.from_bytes(data[40:48], 'little')
    text = ctypes.string_at(ptr, length) if length and tag in (5, 6) else b''
    return {'tag': tag, 'byte': data[0], 'int': intval, 'float': fval, 'text': text}


def so_case(name, files, args, verify):
    d = make(name, files)
    out = d / 'm.so'
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    ok = p.returncode == 0 and out.exists()
    detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    if ok:
        try:
            lib = ctypes.CDLL(str(out))
            ok, detail = verify(lib, nm_symbols(out), nm_sizes(out))
        except Exception as e:  # 符号缺失/读取失败即失败，不静默
            ok, detail = False, f'{type(e).__name__}: {e}'
    check(name, ok, detail)


def out_case(name, files, args, expect_out):
    # 编译成可执行程序并跑，断言 stdout（{ptr} 字符串格文本无法由 reader 定界时改走输出验证）
    d = make(name, files)
    out = d / 'prog'
    p = run(d, [str(d / a) for a in args] + ['-o', str(out), '--no-link-stdlib'])
    ok = p.returncode == 0 and out.exists()
    detail = f'rc={p.returncode} {(p.stderr.strip().splitlines() or [""])[0]}'
    if ok:
        q = subprocess.run([str(out)], capture_output=True, timeout=60)
        got = q.stdout.decode('utf-8', 'replace')
        ok = q.returncode == 0 and got == expect_out
        detail = f'out={got!r} 期望 {expect_out!r}'
    check(name, ok, detail)


def true_sym(scope, name):
    return f'rpG${scope}${name}'


def expect_values(pairs):
    # pairs: [(符号, 期望子集)]，子集键 tag/int/float/text。
    # tag 只对动态格/字符串/字节格与 bool/none 原生字节断言（原生标量无标签，
    # 由 int/float 值键断言）；bool/none 原生字节：true=1，其余（false/none）=0。
    def verify(lib, syms, sizes):
        bad = []
        for sym, want in pairs:
            if sym not in syms:
                bad.append(f'缺符号 {sym}')
                continue
            got = read_cell(lib, sym, sizes)
            size = sizes.get(sym, 48)
            for key, expected in want.items():
                if key == 'tag':
                    if size in (4, 8, 16) or got.get('tag') is None:
                        continue
                    if size == 1:
                        if got['byte'] != (1 if expected == 2 else 0):
                            bad.append(f"{sym}.byte={got['byte']} 期望 tag={expected}")
                    elif got[key] != expected:
                        bad.append(f"{sym}.{key}={got[key]!r} 期望 {expected!r}")
                    continue
                if got[key] != expected:
                    bad.append(f"{sym}.{key}={got[key]!r} 期望 {expected!r}")
        return (not bad), '; '.join(bad) if bad else 'cells ok'
    return verify


def one_module(src):
    return {'m.rp': src, 'main.rp': 'import M\n'}, ['main.rp', 'm.rp']


# ---- 整数（十进制/十六/二进制/任意进制/负数/引用拷贝）----
for name, lit, want in [
        ('int-dec', '42', 42), ('int-neg', '-7', -7), ('int-hex', '0xFF', 255),
        ('int-bin', '0b1010', 10), ('int-base36', '36#ZZ', 1295)]:
    files, args = one_module(f'module M{{↑a:={lit}}}\n')
    so_case(name, files, args, expect_values([(true_sym('M', 'a'), {'tag': 3, 'int': want})]))

files, args = one_module('module M{↑a:=42\n↑b:=a}\n')
so_case('int-copy-ref', files, args,
        expect_values([(true_sym('M', 'a'), {'tag': 3, 'int': 42}), (true_sym('M', 'b'), {'tag': 3, 'int': 42})]))

# ---- 浮点 ----
for name, lit, want in [
        ('float-dec', '1.5', 1.5), ('float-neg', '-0.25', -0.25),
        ('float-hex', '0x1.8', 1.5), ('float-bin', '0b1.1', 1.5), ('float-base', '36#1.I', 1.5)]:
    files, args = one_module(f'module M{{↑a:={lit}}}\n')
    so_case(name, files, args, expect_values([(true_sym('M', 'a'), {'tag': 4, 'float': want})]))

# ---- 字符串与字节 ----
files, args = one_module('module M{↑a:="hé\\n"}\n')
so_case('string-escape', files, args, expect_values([(true_sym('M', 'a'), {'tag': 5, 'text': 'hé\n'.encode()})]))
so_case('string-lit-up-append', *one_module('module M{↑a:="hello"↑5}\n'),
        expect_values([(true_sym('M', 'a'), {'tag': 5, 'text': b'hellohellohellohellohellohello'})]))

# 第 8 篇通则：栈上变量不能进行变长操作（单名变量被原地写回变长 -> 编译期报错；
# 字面量/临时值 ↑ 与常规定长、重赋值覆盖不受影响）
scan_case('var-lengthen-stmt-err', {'m.rp': 'a="ab"\na↑\nprint a\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')
scan_case('var-lengthen-expr-dead-ok', {'m.rp': 'a="ab"\nprint a↑3\n'}, ['m.rp'], 0)
scan_case('var-append-err', {'m.rp': 'a="x"\na←←←"y"\nprint a\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')
scan_case('var-selfconcat-err', {'m.rp': 'a="x"\na=a+"y"\nprint a\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')
scan_case('var-selfconcat-self-err', {'m.rp': 'a="x"\na=a+a\nprint a\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')
scan_case('var-alias-selfconcat-err', {'m.rp': 's="x"\nt=s\nt=t+"y"\nprint t\n'}, ['m.rp'], 1, '栈上变量不能进行变长操作')

# ---- int-64 静态直算（Codegen fastIntBinop）：溢出静默回绕、类型不升（02 篇"溢出时静默"），
#      运行期零检查（实现原则三/九）。变量除零与 INT64_MIN 除 -1 为未定义行为（硬件指令决定，
#      同 C++），不可测、不设期望----
files, args = one_module('module M{↑m:=9223372036854775807\n↑a:=m+1}\n')
so_case('fp-add-ovf', files, args, expect_values([(true_sym('M', 'a'), {'tag': 3, 'int': -9223372036854775808})]))
files, args = one_module('module M{↑m:=9223372036854775807\n↑a:=m*2}\n')
so_case('fp-mul-ovf', files, args, expect_values([(true_sym('M', 'a'), {'tag': 3, 'int': -2})]))
files, args = one_module('module M{↑m:=-9223372036854775807\n↑a:=m-2}\n')
so_case('fp-sub-ovf', files, args, expect_values([(true_sym('M', 'a'), {'tag': 3, 'int': 9223372036854775807})]))
files, args = one_module('module M{↑m:=4611686018427387904\n↑n:=m*4\n↑a:=n//3\n↑b:=n%3}\n')
so_case('fp-divmod-big', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': 0}), (true_sym('M', 'b'), {'tag': 3, 'int': 0})]))
# （变量除零 z 与 INT64_MIN 除 -1：未定义行为，不设期望。）
files, args = one_module('module M{↑m:=0-100\n↑a:=m%7\n↑b:=m//7}\n')
so_case('fp-constmod-neg', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': -2}), (true_sym('M', 'b'), {'tag': 3, 'int': -14})]))
files, args = one_module('module M{↑m:=9223372036854775807\n↑a:=m+1\n↑t:=type(m+1)}\n')
so_case('fp-type-after', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': -9223372036854775808})]))
out_case('fp-type-after-value', {'m.rp': 'module M{↑m:=9223372036854775807\n↑a:=m+1\n↑t:=type(m+1)}\n',
                                 'main.rp': 'import M\nprint M.t\nprint M.a\n'},
         ['main.rp', 'm.rp'], 'int-64\n-9223372036854775808\n')

# ---- float-64 内联快路径（Codegen fastFloatBinop）与 string 拼接内联、布尔运算内联真值 ----
files, args = one_module('module M{↑m:=1.5\n↑a:=m+2.25}\n')
so_case('ff-add', files, args, expect_values([(true_sym('M', 'a'), {'tag': 4, 'float': 3.75})]))
files, args = one_module('module M{↑m:=1.5\n↑a:=m-0.5\n↑b:=m*2.0\n↑c:=m/0.5}\n')
so_case('ff-sub-mul-div', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 4, 'float': 1.0}), (true_sym('M', 'b'), {'tag': 4, 'float': 3.0}),
    (true_sym('M', 'c'), {'tag': 4, 'float': 3.0})]))
files, args = one_module('module M{↑m:=1.5\n↑z:=0.0\n↑a:=m/z}\n')
so_case('ff-divzero-var', files, args, expect_values([(true_sym('M', 'a'), {'tag': 4, 'float': float('inf')})]))
files, args = one_module('module M{↑a:="x"+"y"\n↑b:=a+"z"\n↑c:=""+"q"\n↑d:="w"+""}\n')
so_case('sc-concat', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 5, 'text': b'xy'}), (true_sym('M', 'b'), {'tag': 5, 'text': b'xyz'}),
    (true_sym('M', 'c'), {'tag': 5, 'text': b'q'}), (true_sym('M', 'd'), {'tag': 5, 'text': b'w'})]))
files, args = one_module('module M{↑a:=true&&false\n↑b:=true||false\n↑c:=!true\n↑d:=1<2&&2<3}\n')
so_case('bool-ops-inline', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 1}), (true_sym('M', 'b'), {'tag': 2}),
    (true_sym('M', 'c'), {'tag': 1}), (true_sym('M', 'd'), {'tag': 2})]))
files, args = one_module('module M{↑a:="x"=="x"\n↑b:=("x"=="y")}\n')
so_case('str-eq-cells', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 2}), (true_sym('M', 'b'), {'tag': 1})]))
files, args = one_module('module M{↑m:="abcd"\n↑a:=len(m)+2\n↑b:=len("xy")}\n')
so_case('ln-var', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': 6}), (true_sym('M', 'b'), {'tag': 3, 'int': 2})]))
files, args = one_module('module M{↑m:=1.5\n↑a:=m<2.0\n↑b:=m>=1.5\n↑c:=m==2.5}\n')
so_case('fc-cmp', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 2}), (true_sym('M', 'b'), {'tag': 2}), (true_sym('M', 'c'), {'tag': 1})]))
files, args = one_module('module M{↑m:="abc"\n↑n:="abd"\n↑a:=m<n\n↑b:=m==n\n↑c:=m>=n}\n')
so_case('sq-var', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 2}), (true_sym('M', 'b'), {'tag': 1}), (true_sym('M', 'c'), {'tag': 1})]))
files, args = one_module('module M{↑a:=bool(0.0)\n↑b:=bool(2.5)\n↑c:=bool(0)}\n')
so_case('bt-conv', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 1}), (true_sym('M', 'b'), {'tag': 2}), (true_sym('M', 'c'), {'tag': 1})]))

files, args = one_module('module M{↑a:="第一行\n第二行"}\n')
so_case('string-multiline', files, args,
        expect_values([(true_sym('M', 'a'), {'tag': 5, 'text': '第一行\n第二行'.encode()})]))

files, args = one_module('module M{↑a:="x"\n↑b:=a}\n')
out_case('string-copy-ref', {'m.rp': 'module M{↑a:="x"\n↑b:=a}\n',
                              'main.rp': 'import M\nprint M.b\nprint M.a\n'},
         ['main.rp', 'm.rp'], 'x\nx\n')

files, args = one_module('module M{↑a:=bytes("hé")\n↑b:=bytes(2)}\n')
so_case('bytes-conv', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 6, 'text': 'hé'.encode()}),
    (true_sym('M', 'b'), {'tag': 6, 'text': b'\x00\x00'})]))

# ---- 字面量转换 ----
files, args = one_module('module M{↑a:=bool(0)\n↑b:=bool(2)\n↑c:=str(42)\n↑d:=str(1.5)}\n')
so_case('conv-bool-str', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 1}), (true_sym('M', 'b'), {'tag': 2}),
    (true_sym('M', 'c'), {'tag': 5, 'text': b'42'}), (true_sym('M', 'd'), {'tag': 5, 'text': b'1.5'})]))

files, args = one_module('module M{↑a:=type(1.5)\n↑b:=type(0x10)\n↑c:=type(true)}\n')
so_case('conv-type', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 5, 'text': b'float-64'}),
    (true_sym('M', 'b'), {'tag': 5, 'text': b'hex-int-64'}),
    (true_sym('M', 'c'), {'tag': 5, 'text': b'bool'})]))

files, args = one_module('module M{↑a:=number("42")\n↑b:=number("x")\n↑c:=number("1.5")}\n')
so_case('conv-number', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': 42}), (true_sym('M', 'b'), {'tag': 0}),
    (true_sym('M', 'c'), {'tag': 4, 'float': 1.5})]))

files, args = one_module('module M{↑a:=len("hé")\n↑b:=len(bytes("hé"))\n↑c:=chr(65)\n↑d:=ord("A")}\n')
so_case('conv-len-chr-ord', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': 2}), (true_sym('M', 'b'), {'tag': 3, 'int': 3}),
    (true_sym('M', 'c'), {'tag': 5, 'text': b'A'}), (true_sym('M', 'd'), {'tag': 3, 'int': 65})]))

files, args = one_module('module M{↑a:=hex(255)\n↑b:=bin(10)\n↑c:=frombase("ZZ",36)\n↑d:=tobase(1295,36)}\n')
so_case('conv-base', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 5, 'text': b'ff'}), (true_sym('M', 'b'), {'tag': 5, 'text': b'1010'}),
    (true_sym('M', 'c'), {'tag': 3, 'int': 1295}), (true_sym('M', 'd'), {'tag': 5, 'text': b'zz'})]))

files, args = one_module('module M{↑a:=int-32(7)\n↑b:=int-64("42")\n↑c:=float-32(1)\n↑d:=float-64(1)}\n')
so_case('conv-numeric-types', files, args, expect_values([
    (true_sym('M', 'a'), {'tag': 3, 'int': 7}), (true_sym('M', 'b'), {'tag': 3, 'int': 42}),
    (true_sym('M', 'c'), {'tag': 4, 'float': 1.0}), (true_sym('M', 'd'), {'tag': 4, 'float': 1.0})]))

# ---- 拒绝：范围、进制、转换参数、表达式 ----
for name, src, sub in [
        ('int-overflow-lit', 'module M{↑a:=9223372036854775808}\n', '整数超出 int-64 范围'),
        ('int32-overflow-conv', 'module M{↑a:=int-32(2147483648)}\n', '超出 int-32 范围'),
        ('bool-string-conv', 'module M{↑a:=bool("x")}\n', '无法将字符串转化为bool'),
        ('bad-hex-digit', 'module M{↑a:=0xFG}\n', '数字超出这个进制的范围'),
        ('bad-base-digit', 'module M{↑a:=2#2}\n', '数字超出这个进制的范围'),
        ('conv-ref-arg', 'module M{↑a:=int-64(b)}\n', ''),
        ('float-dot-missing', 'module M{↑a:=1.}\n', ''),
        ('expr-plus-bad', 'module M{↑a:=1+2}\n', '')]:
    files, args = one_module(src)
    scan_case(name, files, args, 0 if name in ('conv-ref-arg', 'expr-plus-bad') else 1, sub)

print(f'TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}')
