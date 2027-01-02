#!/usr/bin/env bash
# random_pair_prints 封板校验（Tests/local_check.sh 本地调用，推送前自动校验，见 Tests/golden/README.md）：
# 以可执行模式编译本目录 pair.rp（大界随机数、单空格文本与较小界随机数相继打印的例子）并生成 IR
#（-O0，与封板测量同口径），归一化路径哈希后与金标准 pair.golden.ll 逐行比对——发射形状漂移即
# 本地校验失败、拒绝推送。IR 比对通过后，再完整链接 pair.rp 为可执行程序、运行一遍；两行随机数
# 按 pair.expected 的预期形态校验（a 为 0..49999999、b 为 0..123455），中间行须为单个空格。
# 注意必须可执行模式：.o/.so 模式 forExecutable=false 走旧缓冲直写路径，非封板形态。
# 归一化：rpInit 符号的 $h<hex> 是源码绝对路径哈希（checkout 路径必变），统一替换为占位符；
# 池符号是内容哈希、本就稳定，不在归一化之列（文本变动应触发漂移、拒绝放行）。
# 故意变更发射形状时：人工审 diff 确认无误后重生成金标准并在提交说明中注明，
#   sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > pair.golden.ll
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
"$RPC" Tests/golden/random_pair_prints/pair.rp -o "$tmp/pair_bin" --emit-ir "$tmp/got.ll" -O0 --no-link-stdlib >"$tmp/build.log" 2>&1 || true
if [ ! -s "$tmp/got.ll" ]; then
    echo "::error::rpc 未生成 IR，封板校验无法进行："
    cat "$tmp/build.log"
    exit 2
fi

norm() { sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' "$1"; }

if diff -u <(norm "$here/pair.golden.ll") <(norm "$tmp/got.ll") > "$tmp/diff.txt"; then
    echo "OK: random_pair_prints IR 与封板金标准一致（Tests/golden/random_pair_prints/pair.golden.ll）"
else
    echo "::error::random_pair_prints IR 已漂移：与封板金标准不一致（diff 如下）。确属故意变更须先人工审 diff，再重生成金标准（见本脚本头注释）"
    cat "$tmp/diff.txt"
    exit 1
fi

# 运行测试：完整链接（不带 --no-link-stdlib）后运行一遍。a、b 为随机数，
# 按 pair.expected 的预期形态校验；第二行须为单个空格。
if ! timeout 120 "$RPC" Tests/golden/random_pair_prints/pair.rp -o "$tmp/pair_run_bin" -O0 >"$tmp/run_build.log" 2>&1; then
    echo "::error::random_pair_prints 运行测试编译失败："
    cat "$tmp/run_build.log"
    exit 1
fi
if ! timeout 30 "$tmp/pair_run_bin" >"$tmp/pair.out" 2>"$tmp/pair.err"; then
    echo "::error::random_pair_prints 运行测试非零退出："
    cat "$tmp/pair.err"
    exit 1
fi
if awk '
    NR == 1 { if ($0 !~ /^[0-9]+$/ || length($0) > 8 || (length($0) > 1 && substr($0, 1, 1) == "0") || $0 + 0 >= 50000000) bad = 1; next }
    NR == 2 { if ($0 != " ") bad = 1; next }
    NR == 3 { if ($0 !~ /^[0-9]+$/ || length($0) > 6 || (length($0) > 1 && substr($0, 1, 1) == "0") || $0 + 0 >= 123456) bad = 1; next }
    { bad = 1 }
    END { if (NR != 3 || bad) exit 1 }
' "$tmp/pair.out"; then
    echo "OK: random_pair_prints 运行输出与预期一致（a<50000000、空格行、b<123456）"
else
    echo "::error::random_pair_prints 运行输出与预期不一致（实际输出，cat -A 口径）："
    cat -A "$tmp/pair.out"
    exit 1
fi
