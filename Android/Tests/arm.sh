#!/usr/bin/env bash
# 没有 arm 的模拟器时，用 qemu-user 执行 APK 中 arm 的 rpc-rp、LLVM 和 g++：arm.sh <架构> <安卓 7 的 system.img>
# 先运行 Android/build.sh。需要 qemu-user 和 debugfs
set -euo pipefail
abi=$1
root=$(cd "$(dirname "$0")/../.." && pwd)
case $abi in
    arm64-v8a) qemu=qemu-aarch64 library=lib64 linker=linker64 target=aarch64-linux-android ;;
    *) qemu=qemu-arm library=lib linker=linker target=arm-linux-androideabi ;;
esac
command -v $qemu > /dev/null || qemu=$qemu-static
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system/bin" "$work/system/$library" "$work/lib" "$work/gcc" "$work/tmp"
for file in bin/$linker $library/{libc,libm,libdl,liblog,libz,libc++}.so; do
    for prefix in "" system/; do  # 分区的根目录可能是 / 或 /system
        [ -s "$work/system/$file" ] || debugfs -R "dump /$prefix$file $work/system/$file" "$2" 2> /dev/null || true
    done
done
chmod +x "$work/system/bin/$linker"
ls -l "$work/system/bin" "$work/system/$library"
unzip -q "$root/Build/Android/rp.apk" "lib/$abi/*" "assets/gcc/$abi.zip" -d "$work/apk"
unzip -q "$work/apk/assets/gcc/$abi.zip" -d "$work/gcc"
# 可执行文件都经由 qemu；它们互相启动时也是这样
while read -r place name; do
    mkdir -p "$(dirname "$work/gcc/$place")"
    printf '#!/bin/sh\nexec %s -L %s -0 %s %s "$@"\n' "$qemu" "$work" "$work/gcc/$place" "$work/apk/lib/$abi/$name" > "$work/gcc/$place"
    chmod +x "$work/gcc/$place" "$work/apk/lib/$abi/$name"
done < "$work/gcc/链接.txt"
chmod +x "$work/apk/lib/$abi/librpc-rp.so"
# rpc-rp 要找到同目录的 libLLVM.so，并用 gcc 中的 ld 把编译出的程序链接成 .so
export LD_LIBRARY_PATH="$work/apk/lib/$abi"
export HOME=$work/tmp TMPDIR=$work/tmp XDG_CACHE_HOME=$work/tmp RP_CXX=$work/gcc/bin/g++ RP_CXXFLAGS=-no-canonical-prefixes RP_LD=$work/gcc/$target/bin/ld
"$RP_CXX" -no-canonical-prefixes --version
printf '#include <iostream>\nint main() { try { throw 5; } catch (int n) { std::cout << "异常 " << n << std::endl; } }\n' > "$work/a.cpp"
"$RP_CXX" -no-canonical-prefixes -O2 "$work/a.cpp" -o "$work/a"
$qemu -L "$work" "$work/a"
$qemu -L "$work" "$work/apk/lib/$abi/librpc-rp.so" --version | tee "$work/version"
grep -q 'LLVM' "$work/version"
$qemu -L "$work" "$work/apk/lib/$abi/librpc-rp.so" "$root/Example/混编.rp" | tee "$work/result"
grep -q '^合计 28.0$' "$work/result"
