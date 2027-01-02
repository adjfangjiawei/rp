#!/usr/bin/env bash
# literal_prints 封板 IR 校验（GitHub Actions 调用，见 .github/workflows/test.yml）：
# 以可执行模式编译本目录 lit.rp 并生成 IR（-O0，与封板测量同口径），归一化路径哈希后
# 与金标准 lit.golden.ll 逐行比对——发射形状漂移即非零退出、CI 红。
# 注意必须可执行模式：.o/.so 模式 forExecutable=false 走旧缓冲直写路径（179 行），非封板形态。
# 归一化：rpInit 符号的 $h<hex> 是源码绝对路径哈希（CI checkout 路径必变），统一替换为占位符；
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

if ! "$RPC" Tests/golden/literal_prints/lit.rp -o "$tmp/lit_bin" --emit-ir "$tmp/got.ll" -O0 >"$tmp/build.log" 2>&1; then
    echo "::error::rpc 编译 lit.rp 失败，封板校验无法进行："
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
