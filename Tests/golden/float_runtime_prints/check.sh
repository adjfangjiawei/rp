#!/usr/bin/env bash
# float_runtime_prints 封板 IR 校验（Tests/local_check.sh 本地调用，推送前自动校验，见 Tests/golden/README.md）：
# 以可执行模式编译本目录 frt.rp（×0.123 与 ÷7.0 均非 2 的幂、无缩放事实，走运行时浮点打印口径）
# 并生成 IR（-O0，与封板测量同口径），归一化路径哈希后与金标准 frt.golden.ll 逐行比对——
# 发射形状漂移即本地校验失败、拒绝推送。
# IR 比对通过后，再完整链接 frt.rp 为可执行程序、运行一遍；输出形态见 frt.expected
# （f1= 行、x 为 k*0.123 的显示文本（k=0..999）、, f2= 行、y 为 x/7 的显示文本）。
# 注意必须可执行模式：.o/.so 模式 forExecutable=false 走旧缓冲直写路径，非封板形态。
# 归一化：rpInit 符号的 $h<hex> 是源码绝对路径哈希（checkout 路径必变），统一替换为占位符；
# 本例 @main 直入形态下归一化为恒等，保留以防将来形态回引。
# 故意变更发射形状时：人工审 diff 确认无误后重生成金标准并在提交说明中注明，
#   sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' <新IR> > frt.golden.ll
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

# --no-link-stdlib：封板只验 IR 形态不验链接结果（同 random_prints 口径）；rpc 非零退出但 IR 已
# 产出时照常比对，IR 未产出才判环境/编译失败（exit 2）。
"$RPC" Tests/golden/float_runtime_prints/frt.rp -o "$tmp/frt_bin" --emit-ir "$tmp/got.ll" -O0 --no-link-stdlib >"$tmp/build.log" 2>&1 || true
if [ ! -s "$tmp/got.ll" ]; then
    echo "::error::rpc 未生成 IR，封板校验无法进行："
    cat "$tmp/build.log"
    exit 2
fi

norm() { sed -E 's/\$h[0-9a-f]+/$h<PATHHASH>/g' "$1"; }

if diff -u <(norm "$here/frt.golden.ll") <(norm "$tmp/got.ll") > "$tmp/diff.txt"; then
    echo "OK: float_runtime_prints IR 与封板金标准一致（Tests/golden/float_runtime_prints/frt.golden.ll）"
else
    echo "::error::float_runtime_prints IR 已漂移：与封板金标准不一致（diff 如下）。确属故意变更须先人工审 diff，再重生成金标准（见本脚本头注释）"
    cat "$tmp/diff.txt"
    exit 1
fi

# 运行测试：完整链接（不带 --no-link-stdlib）后运行一遍。x 为随机量，按 frt.expected 的预期形态
# 校验：首行 f1=；次行十进制显示且 /0.123 为 0..999 整数；第三行 ", f2="；末行十进制显示且
# 与次行数值满足 y*7≈x（容差覆盖 %.15g/%.17g 显示往返）。
if ! timeout 120 "$RPC" Tests/golden/float_runtime_prints/frt.rp -o "$tmp/frt_run_bin" -O0 >"$tmp/run_build.log" 2>&1; then
    echo "::error::float_runtime_prints 运行测试编译失败："
    cat "$tmp/run_build.log"
    exit 1
fi
if ! timeout 30 "$tmp/frt_run_bin" >"$tmp/frt.out" 2>"$tmp/frt.err"; then
    echo "::error::float_runtime_prints 运行测试非零退出："
    cat "$tmp/frt.err"
    exit 1
fi
if awk '
    NR == 1 { if ($0 != "f1=") bad = 1; next }
    NR == 2 {
        if ($0 !~ /^[0-9]+\.[0-9]+$/) { bad = 1; next }
        xv = $0 + 0
        k = xv / 0.123
        kr = int(k + 0.5)
        d = k - kr; if (d < 0) d = -d
        if (d > 0.000001 || kr < 0 || kr > 999) bad = 1
        next
    }
    NR == 3 { if ($0 != ", f2=") bad = 1; next }
    NR == 4 {
        if ($0 !~ /^[0-9]+\.[0-9]+$/) { bad = 1; next }
        d = ($0 + 0) * 7 - xv; if (d < 0) d = -d
        if (d > 0.000000001) bad = 1
        next
    }
    { bad = 1 }
    END { if (NR != 4 || bad) exit 1 }
' "$tmp/frt.out"; then
    echo "OK: float_runtime_prints 运行输出与预期一致（f1= 行、x=k*0.123、, f2= 行、y=x/7）"
else
    echo "::error::float_runtime_prints 运行输出与预期不一致（实际输出，cat -A 口径）："
    cat -A "$tmp/frt.out"
    exit 1
fi
