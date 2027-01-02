#!/usr/bin/env bash
# 本地封板校验（取代 GitHub Actions 远端 CI——远端构建已关停，见 .github/workflows/test.yml 头注释）：
# 直接用现成 rpc 编译七份封板例子：逐行比对生成 IR 与金标准，再完整链接运行并核对预期输出；
# 不构建 rpc 本身。
# 构建由开发者自行控制：先把 rpc 构建好再运行本脚本；每次推送前必须跑过——启用 .githooks/pre-push
# 后 `git push` 会自动执行本脚本，校验失败拒绝推送。
#
# 环境变量：RPC=<路径> 指定现成 rpc（默认探测 ./Build/bin/rpc、./build/bin/rpc）。
# 找不到现成 rpc 时以 exit 2 中止并提示先构建——本地校验不负责编译编译器
# （默认构建曾导致头文件变动/中断残留近乎整体重编，校验变慢为主问题，已去除）。
set -uo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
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
export RPC

fail=0
bash Tests/golden/literal_prints/check.sh || fail=1
bash Tests/golden/random_prints/check.sh || fail=1
bash Tests/golden/ex2_prints/check.sh || fail=1
bash Tests/golden/random_pair_prints/check.sh || fail=1
bash Tests/golden/signed_head_prints/check.sh || fail=1
bash Tests/golden/dual_prints/check.sh || fail=1
bash Tests/golden/float_scaled_prints/check.sh || fail=1

if [ "$fail" -ne 0 ]; then
    echo "::error::本地校验失败：golden IR 与金标准不一致或 golden 运行输出与预期不符（确属故意变更须按 Tests/golden/README.md 更新金标准后再推送）"
    exit 1
fi
echo "OK: 本地校验通过（七份 golden IR 与金标准一致、七份 golden 运行输出与预期一致，未构建 rpc）"
