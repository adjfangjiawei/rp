#!/usr/bin/env bash
# 运行程序测试（Tests/local_check.sh 调用，推送前自动执行）：
# 把本目录确定性用例（<名>.rp + <名>.expected）编译为可执行程序并运行，
# 逐字节比对运行输出与预期文件——IR 形态校验之外再验真实运行结果。
# 链接需要完整工具链；沙箱等缺省链接不可用时可用 RP_LD=<链接包装脚本>（rpc 透传）等环境变量按需设置。
set -uo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
cd "$root"

RPC="${RPC:-}"
if [ -z "$RPC" ]; then
    for cand in ./Build/bin/rpc ./build/bin/rpc; do
        if [ -x "$cand" ]; then RPC="$cand"; break; fi
    done
fi
if [ -z "$RPC" ] || [ ! -x "$RPC" ]; then
    echo "::error::找不到现成 rpc（先自行构建一次，或用 RPC=<路径> 指定）"
    exit 2
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

fail=0
for src in "$here"/*.rp; do
    [ -f "$src" ] || continue
    name="$(basename "$src" .rp)"
    exp="$here/$name.expected"
    [ -f "$exp" ] || continue
    if ! timeout 120 "$RPC" "$src" -o "$tmp/$name.bin" -O0 >"$tmp/$name.log" 2>&1; then
        echo "::error::运行测试 $name 编译失败："
        cat "$tmp/$name.log"
        fail=1
        continue
    fi
    if ! timeout 30 "$tmp/$name.bin" >"$tmp/$name.out" 2>/dev/null; then
        echo "::error::运行测试 $name 运行非零退出"
        fail=1
        continue
    fi
    if cmp -s "$exp" "$tmp/$name.out"; then
        echo "OK: $name 运行输出与预期一致"
    else
        echo "::error::运行测试 $name 输出与预期不一致（diff，cat -A 口径）："
        diff <(cat -A "$exp") <(cat -A "$tmp/$name.out") | head -20
        fail=1
    fi
done

if [ "$fail" -ne 0 ]; then
    echo "::error::运行测试未通过（输出与预期不一致，见上）"
    exit 1
fi
