#!/usr/bin/env bash
# 本地封板校验（取代 GitHub Actions 远端 CI——远端构建已关停，见 .github/workflows/test.yml 头注释）：
# 增量构建 rpc 后，逐行比对 literal_prints / random_prints 生成 IR 与金标准——
# 发射形状漂移即非零退出。只验 IR 一致性，不验链接结果（口径同两份 check.sh）。
# 每次推送前必须跑过：启用 .githooks/pre-push 后 `git push` 会自动执行本脚本，校验失败拒绝推送。
#
# 环境变量：
#   RPC=<路径>     直接用指定 rpc（跳过构建）
#   BUILD_DIR=<dir> 指定构建目录（默认自动探测 build/、Build/ 中已有 CMakeCache 者）
#   SKIP_BUILD=1   跳过增量构建，用构建目录里现成的 rpc
#   JOBS=<n>       构建并行度（默认 2；小内存沙箱勿加大）
# 无现成构建目录也没有 RPC 时以 exit 2 退出并提示先构建——不猜测 LLVM 等环境路径。
set -uo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
cd "$root"

if [ -z "${RPC:-}" ] && [ -z "${SKIP_BUILD:-}" ]; then
    build_dir="${BUILD_DIR:-}"
    if [ -z "$build_dir" ]; then
        for cand in build Build; do
            if [ -f "$cand/CMakeCache.txt" ]; then build_dir="$cand"; break; fi
        done
    fi
    if [ -n "$build_dir" ] && [ -f "$build_dir/CMakeCache.txt" ]; then
        echo "== 增量构建 rpc（$build_dir，-j ${JOBS:-2}）=="
        if ! cmake --build "$build_dir" -j "${JOBS:-2}"; then
            echo "::error::构建失败，本地校验中止"
            exit 2
        fi
    elif [ -x ./build/bin/rpc ] || [ -x ./Build/bin/rpc ]; then
        echo "== 未找到已配置的构建目录，跳过构建、使用已有 rpc =="
    else
        echo "::error::找不到已配置的构建目录（build/ 或 Build/）也没有现成 rpc：请先自行配置构建（cmake -S . -B build ...），或用 RPC=<路径> 指定 rpc"
        exit 2
    fi
fi

fail=0
bash Tests/golden/literal_prints/check.sh || fail=1
bash Tests/golden/random_prints/check.sh || fail=1

if [ "$fail" -ne 0 ]; then
    echo "::error::本地校验失败：生成的 IR 与封板金标准不一致（确属故意变更须按 Tests/golden/README.md 更新金标准后再推送）"
    exit 1
fi
echo "OK: 本地封板校验通过（literal_prints + random_prints IR 与金标准一致）"
