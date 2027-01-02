#!/usr/bin/env bash
# literal_prints 封板 IR 校验（Tests/local_check.sh 本地调用，推送前自动校验，见 Tests/golden/README.md）：
# 以可执行模式编译本目录 lit.rp 并生成 IR（-O0，与封板测量同口径），归一化路径哈希后
# 与金标准 lit.golden.ll 逐行比对——发射形状漂移即本地校验失败、拒绝推送。
# IR 比对通过后，再完整链接 lit.rp 为可执行程序、运行一遍，并逐字节比对 lit.expected。
# 注意必须可执行模式：.o/.so 模式 forExecutable=false 走旧缓冲直写路径（179 行），非封板形态。
# 归一化：rpInit 符号的 $h<hex> 是源码绝对路径哈希（checkout 路径必变），统一替换为占位符；
# 池符号是内容哈希、本就稳定，不在归一化之列（文本变动应触发漂移、拒绝放行）。
# 故意变更发射形状时：人工审 diff 确认无误后重生成金标准并在提交说明中注明，
#   sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > lit.golden.ll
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

# --no-link-stdlib：封板只验 IR 形态不验链接结果，去掉默认 -lstdc++ 避免 runner 缺其开发
# 符号链时链接步失败（实测曾因此翻车，IR 本身在链接前已生成）；rpc 非零退出但 IR 已
# 产出时照常比对，IR 未产出才判环境/编译失败（exit 2）。
"$RPC" Tests/golden/literal_prints/lit.rp -o "$tmp/lit_bin" --emit-ir "$tmp/got.ll" -O0 --no-link-stdlib >"$tmp/build.log" 2>&1 || true
if [ ! -s "$tmp/got.ll" ]; then
    echo "::error::rpc 未生成 IR，封板校验无法进行："
    cat "$tmp/build.log"
    exit 2
fi

norm() { sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' "$1"; }

if diff -u <(norm "$here/lit.golden.ll") <(norm "$tmp/got.ll") > "$tmp/diff.txt"; then
    echo "OK: literal_prints IR 与封板金标准一致（Tests/golden/literal_prints/lit.golden.ll）"
else
    echo "::error::literal_prints IR 已漂移：与封板金标准不一致（diff 如下）。确属故意变更须先人工审 diff，再重生成金标准（见本脚本头注释）"
    cat "$tmp/diff.txt"
    exit 1
fi

# 运行测试：完整链接（不带 --no-link-stdlib）后运行，与 lit.expected 逐字节比对。
if ! timeout 120 "$RPC" Tests/golden/literal_prints/lit.rp -o "$tmp/lit_run_bin" -O0 >"$tmp/run_build.log" 2>&1; then
    echo "::error::literal_prints 运行测试编译失败："
    cat "$tmp/run_build.log"
    exit 1
fi
if ! timeout 30 "$tmp/lit_run_bin" >"$tmp/lit.out" 2>"$tmp/lit.err"; then
    echo "::error::literal_prints 运行测试非零退出："
    cat "$tmp/lit.err"
    exit 1
fi
if cmp -s "$here/lit.expected" "$tmp/lit.out"; then
    echo "OK: literal_prints 运行输出与预期一致（Tests/golden/literal_prints/lit.expected）"
else
    echo "::error::literal_prints 运行输出与预期不一致（diff，cat -A 口径）："
    diff <(cat -A "$here/lit.expected") <(cat -A "$tmp/lit.out") | head -20
    exit 1
fi
