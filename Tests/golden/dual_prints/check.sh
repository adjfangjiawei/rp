#!/usr/bin/env bash
# dual_prints 封板校验（Tests/local_check.sh 本地调用，推送前自动校验，见 Tests/golden/README.md）：
# 以可执行模式编译本目录 big.rp（精确区间 9 位双寄存器大数定版例子）并生成 IR
#（-O0，与封板测量同口径），归一化路径哈希后与金标准 big.golden.ll 逐行比对——
# 发射形状漂移即本地校验失败、拒绝推送。封板点：裸 @_start 入口 + [48 x i8] 栈缓冲
#（逻辑长 34B：round16(worstLen+4)=48，余量 14B 大于双寄存器第二字过冲上限 6B，故不补档）；
# 10^8 拆分全走前端定点魔数乘法（mul i128 ×12379400392853802749、lshr 90 取商、乘减得余数，
# 无 udiv/urem 100000000）；x 第二字拼入后缀 "\n, big2=\n" 前 7 字节，余 2 字节（"=\n"=2621）
# 以 store i16 精确宽度收尾，无 i64 整写重叠；y 尾换行常数并入第二字；全程无查表、无全局
# 缓冲/游标、无单独的换行/符号单字节存储，六次宽存储一次内联 syscall 写出。
# 注意必须可执行模式：.o/.so 模式 forExecutable=false 走旧缓冲直写路径，非封板形态。
# 归一化：rpInit 符号的 $h<hex> 是源码绝对路径哈希（checkout 路径必变），统一替换为占位符；
# 池符号是内容哈希、本就稳定，不在归一化之列（文本变动应触发漂移、拒绝放行）。
# 故意变更发射形状时：人工审 diff 确认无误后重生成金标准并在提交说明中注明，
#   sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > big.golden.ll
set -uo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
cd "$root"

RPC="${RPC:-}"
if [ -z "$RPC" ]; then
    for cand in ./Build/bin/rpc ./build/bin/rpc; do
        if [ -x "$cand" ]; then RPC="$cand"; break; fi
    done
fi
if [ -z "$RPC" ] || [ ! -x "$RPC" ]; then
    echo "::error::找不到 rpc（先构建，或用 RPC=<路径> 指定）"
    exit 2
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# --no-link-stdlib：封板 IR 比对不验链接结果，去掉默认 -lstdc++ 避免 runner 缺其开发
# 符号链时链接步失败（IR 本身在链接前已生成）；rpc 非零退出但 IR 已产出时照常比对，
# IR 未产出才判环境/编译失败（exit 2）。
"$RPC" Tests/golden/dual_prints/big.rp -o "$tmp/big_bin" --emit-ir "$tmp/got.ll" -O0 --no-link-stdlib >"$tmp/build.log" 2>&1 || true
if [ ! -s "$tmp/got.ll" ]; then
    echo "::error::rpc 未生成 IR，封板校验无法进行："
    cat "$tmp/build.log"
    exit 2
fi

norm() { sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' "$1"; }

if diff -u <(norm "$here/big.golden.ll") <(norm "$tmp/got.ll") > "$tmp/diff.txt"; then
    echo "OK: dual_prints IR 与封板金标准一致（Tests/golden/dual_prints/big.golden.ll）"
else
    echo "::error::dual_prints IR 已漂移：与封板金标准不一致（diff 如下）。确属故意变更须先人工审 diff，再重生成金标准（见本脚本头注释）"
    cat "$tmp/diff.txt"
    exit 1
fi

# 运行测试：完整链接（不带 --no-link-stdlib）后运行一遍。两行数是随机量，
# 按 big.expected 的预期形态校验：首行 big1=，第二行 x∈[100000000,100049999]（9 位），
# 第三行 ", big2="，第四行 y∈[300000007,300149997]（9 位）且 y=3x+7。
if ! timeout 120 "$RPC" Tests/golden/dual_prints/big.rp -o "$tmp/big_run_bin" -O0 >"$tmp/run_build.log" 2>&1; then
    echo "::error::dual_prints 运行测试编译失败："
    cat "$tmp/run_build.log"
    exit 1
fi
if ! timeout 30 "$tmp/big_run_bin" >"$tmp/big.out" 2>"$tmp/big.err"; then
    echo "::error::dual_prints 运行测试非零退出："
    cat "$tmp/big.err"
    exit 1
fi
if awk '
    NR == 1 { if ($0 != "big1=") bad = 1; next }
    NR == 2 { if ($0 !~ /^[0-9]+$/ || length($0) != 9) bad = 1; x = $0 + 0; if (x < 100000000 || x > 100049999 || x != $0) bad = 1; next }
    NR == 3 { if ($0 != ", big2=") bad = 1; next }
    NR == 4 { if ($0 !~ /^[0-9]+$/ || length($0) != 9) bad = 1; y = $0 + 0; if (y < 300000007 || y > 300149997 || y != $0 || y != 3 * x + 7) bad = 1; next }
    { bad = 1 }
    END { if (NR != 4 || bad) exit 1 }
' "$tmp/big.out"; then
    echo "OK: dual_prints 运行输出与预期一致（big1= 行、x∈[100000000,100049999]、, big2= 行、y=3x+7）"
else
    echo "::error::dual_prints 运行输出与预期不一致（实际输出，cat -A 口径）："
    cat -A "$tmp/big.out"
    exit 1
fi
