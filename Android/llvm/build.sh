#!/usr/bin/env bash
# 把 LLVM 交叉编译成在安卓上运行的动态库 libLLVM.so：rpc-rp 在手机上编译 rp 程序（IR → 目标文件）靠它。
#
#   build.sh <架构> <输出目录>      架构为 arm64-v8a、armeabi-v7a 或 x86_64
#
# 得到 <输出目录>/<架构>/lib/libLLVM.so（随 APK 安装到 lib/<架构>/，与 librpc-rp.so 放在一起）
# 和 <输出目录>/<架构>/install（头文件与 CMake 配置，构建 rpc-rp 时用 -DLLVM_DIR=<这里>/lib/cmake/llvm）。
# 每个架构只编译它自己的目标，只用 Core、IRReader 和代码生成需要的部分。
#
# 需要 git、CMake、zip，以及 NDK（ANDROID_NDK_HOME 或 ANDROID_HOME/ndk 里最新的版本）。
# 源码从 GitHub 上的 llvm-project 取得，存于 <输出目录>/sources。整个过程约半小时，后面的步骤做完后不再重做。
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
abi=$1
mkdir -p "$2/$abi"
output=$(cd "$2/$abi" && pwd)
sources=${SOURCES:-$(dirname "$output")/sources}
jobs=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}
api=${API:-24}
version=19.1.7
revision=llvmorg-$version

newest() { ls -d "$1"/* 2>/dev/null | sort -V | tail -1 || true; }
sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
ndk=${ANDROID_NDK_HOME:-$(newest "$sdk/ndk")}
toolchain=$ndk/build/cmake/android.toolchain.cmake
[ -e "$toolchain" ] || { echo "找不到 NDK，请设置 ANDROID_NDK_HOME 或 ANDROID_HOME（见 build.sh 开头）" >&2; exit 1; }

case $abi in
    arm64-v8a) arch=AArch64 ;;
    armeabi-v7a) arch=ARM ;;
    x86_64) arch=X86 ;;
    *) echo "未知的架构 $abi" >&2; exit 1 ;;
esac

# 执行一步，做完后不再重做；出错时显示日志的末尾（与 gcc/build.sh 相同）
step() {
    local name=$1
    shift
    [ -f "$output/$name.done" ] && return
    echo "== $abi $name $(date +%T)"
    set +e
    (set -e; "$@") > "$output/$name.log" 2>&1 < /dev/null
    local code=$?
    set -e
    [ $code = 0 ] || { tail -40 "$output/$name.log"; exit 1; }
    touch "$output/$name.done"
}

fetch() {
    [ -f "$sources/llvm.done" ] && return
    rm -rf "${sources:?}/llvm"
    git init -q "$sources/llvm"
    cd "$sources/llvm"
    git remote add origin "https://github.com/llvm/llvm-project"
    git fetch -q --depth 1 --filter=blob:none origin "$revision"
    git sparse-checkout set --no-cone '/llvm/*' '/cmake/*' '/CMakeLists.txt'
    git checkout -q FETCH_HEAD
    touch "$sources/llvm.done"
}

# 本机的 llvm-tblgen：交叉编译时生成目标文件描述的工具必须在本机执行
host_tools() {
    local build=$output/host-tools
    mkdir -p "$build"
    cmake -S "$sources/llvm" -B "$build" -DCMAKE_BUILD_TYPE=Release \
        -DLLVM_TARGETS_TO_BUILD=$arch -DLLVM_ENABLE_BINDINGS=OFF \
        -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF \
        -DLLVM_BUILD_TOOLS=OFF -DLLVM_BUILD_UTILS=OFF -DLLVM_ENABLE_LIBXML2=OFF > /dev/null
    cmake --build "$build" --target llvm-tblgen --parallel "$jobs"
}

android_llvm() {
    local build=$output/android-llvm install=$output/install
    mkdir -p "$build"
    cmake -S "$sources/llvm/llvm" -B "$build" -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM="android-$api" -DANDROID_STL=c++_static \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$install" \
        -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
        -DCMAKE_EXE_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
        -DLLVM_TABLEGEN="$output/host-tools/bin/llvm-tblgen" \
        -DLLVM_TARGETS_TO_BUILD=$arch -DLLVM_BUILD_LLVM_DYLIB=ON -DLLVM_LINK_LLVM_DYLIB=ON \
        -DLLVM_BUILD_TOOLS=OFF -DLLVM_BUILD_UTILS=OFF -DLLVM_BUILD_TESTS=OFF \
        -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF \
        -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF \
        -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_OCAMLDOC=OFF \
        -DLLVM_ENABLE_SPHINX=OFF -DLLVM_ENABLE_DOXYGEN=OFF \
        -DLLVM_OPTIMIZED_TABLEGEN=OFF
    cmake --build "$build" --parallel "$jobs"
    cmake --install "$build"
}

package() {
    rm -rf "$output/lib"
    mkdir -p "$output/lib"
    cp "$output/install/lib/libLLVM.so" "$output/lib/libLLVM.so"
    strip=$(ls "$ndk"/toolchains/llvm/prebuilt/*/bin/llvm-strip 2>/dev/null | head -1 || true)
    [ -n "$strip" ] && "$strip" "$output/lib/libLLVM.so" || true
    # 构建 rpc-rp 只须头文件、CMake 配置和动态库，安装目录里的工具和静态库不必带上
    rm -rf "$output/install/bin" "$output/install/lib/libLLVM-"*.a "$output/install/share"
    ls -lh "$output/lib/libLLVM.so"
}

mkdir -p "$sources"
[ -f "$sources/llvm.done" ] || { echo "== 取得源码"; (fetch); }
step host-tools host_tools
step android-llvm android_llvm
step package package
echo "$output/lib/libLLVM.so"
