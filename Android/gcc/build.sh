#!/usr/bin/env bash
# 把 GCC 交叉编译成在安卓上运行的 g++：先构建本机上的交叉编译器和 libstdc++，再用它编译安卓上的 GCC 和 binutils
#
#   build.sh <架构> <输出目录>      架构为 arm64-v8a、armeabi-v7a 或 x86_64
#
# 得到 <输出目录>/<架构>/lib/lib*.so（可执行文件，随 APK 安装到只读的目录）和 <架构>/gcc.zip（头文件和库，由应用解压）。
# 需要 git、gcc、g++、make、m4、flex、bison、perl、zip，以及 NDK 的 sysroot（NDK_SYSROOT）。源码从 GitHub 上的镜像取得，存于 SOURCES。
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
abi=$1
mkdir -p "$2/$abi"
output=$(cd "$2/$abi" && pwd)
sources=${SOURCES:-$(dirname "$output")/sources}
sysroot=${NDK_SYSROOT:?请设置 NDK_SYSROOT}
jobs=${JOBS:-$(nproc)}
api=24
version=14.4.0
options=()
case $abi in
    arm64-v8a) target=aarch64-linux-android triple=$target ;;
    armeabi-v7a) target=arm-linux-androideabi triple=$target
        options=(--with-arch=armv7-a --with-fpu=vfpv3-d16 --with-float=softfp --with-mode=thumb) ;;
    x86_64) target=x86_64-linux-android triple=$target options=(--with-arch=x86-64) ;;
    *) echo "未知的架构 $abi" >&2; exit 1 ;;
esac

# 代替 makeinfo：说明文档只建立空文件
makeinfo=$output/makeinfo
cat > "$makeinfo" << 'SCRIPT'
#!/bin/sh
echo "texi2any (GNU texinfo) 6.8"
while [ $# -gt 0 ]; do
    case $1 in -o) shift; : > "$1" ;; -o*) : > "${1#-o}" ;; --output=*) : > "${1#--output=}" ;; esac
    shift
done
SCRIPT
chmod +x "$makeinfo"
export MAKEINFO=$makeinfo

# 执行一步，做完后不再重做；出错时显示日志的末尾
step() {
    local name=$1
    shift
    [ -f "$output/$name.done" ] && return
    echo "== $abi $name $(date +%T)"
    set +e  # 不能写作 (…) || …，否则括号中的 set -e 无效
    (set -e; "$@") > "$output/$name.log" 2>&1 < /dev/null
    local code=$?
    set -e
    [ $code = 0 ] || { grep -B3 -m8 -E "[Ee]rror: |\*\*\* \[" "$output/$name.log" || tail -40 "$output/$name.log"; exit 1; }
    touch "$output/$name.done"
}

fetch() {
    local name=$1 url=$2 revision=$3
    shift 3
    [ -f "$sources/$name.done" ] && return
    rm -rf "${sources:?}/$name"
    git init -q "$sources/$name"
    cd "$sources/$name"
    git remote add origin "https://github.com/$url"
    git fetch -q --depth 1 --filter=blob:none origin "$revision"
    [ $# = 0 ] || git sparse-checkout set --no-cone '/*' "$@"
    git checkout -q FETCH_HEAD
    [ ! -f "$here/$name.patch" ] || patch -p1 < "$here/$name.patch"
    touch "$sources/$name.done"
}

download() {
    fetch gmp alisw/GMP 2bbd52703e5af82509773264bfbd20ff8464804f
    fetch mpfr alisw/MPFR d0edb09adbf3386749aa73af887364ba9d34510b
    fetch mpc BrianGladman/mpc d34d34127794cbbd7f24f58d175fa139172c1644
    fetch binutils gnutools/binutils-gdb refs/tags/binutils-2_46_1 '!/gdb*' '!/sim' '!/gprofng' '!/readline' '!/gas/testsuite' '!/ld/testsuite'
    fetch gcc gcc-mirror/gcc refs/tags/releases/gcc-$version '!/gcc/testsuite/*' '/gcc/testsuite/selftests' '!/libstdc++-v3/testsuite/*' '/libstdc++-v3/testsuite/Makefile.in' '!/gcc/ada' '!/libgo' '!/gcc/go' '!/libphobos' \
        '!/gcc/rust/*' '/gcc/rust/rust-target*' '!/gcc/d/*' '/gcc/d/d-target*' '!/gcc/m2' '!/libgfortran' '!/gcc/fortran' '!/libsanitizer'
}

# 把 NDK 的头文件和库放成 GCC 习惯的样子，并使头文件不依赖 clang
sysroot() {
    local to=$output/sysroot/usr
    rm -rf "$output/sysroot"
    mkdir -p "$to/lib"
    cp -r "$sysroot/usr/include" "$to/include"
    rm -rf "$to"/include/{c++,*-linux-android*}
    cp -r "$sysroot/usr/include/$triple/asm" "$to/include/asm"
    cp "$sysroot/usr/lib/$triple/$api"/{lib*.so,crt*.o} "$to/lib"
    rm -f "$to"/lib/lib{c++,stdc++,EGL,GLES*,OpenMAXAL,OpenSLES,camera2ndk,mediandk,vulkan}*  # 命令行程序用不到
    perl "$here/plain.pl" "$to"/lib/*
    cp "$here/clang.h" "$to/include/sys/clang.h"
    sed -i '0,/^#pragma once\|^#define[ \t]*_SYS_CDEFS_H_/s//&\n#include <sys\/clang.h>/' "$to/include/sys/cdefs.h"
    sed -i 's/^#if defined(__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__)/#if !defined(__clang__)\
#define __BIONIC_AVAILABILITY(...)\
#define __BIONIC_AVAILABILITY_GUARD(api_level) (__ANDROID_MIN_SDK_VERSION__ >= (api_level))\
#elif defined(__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__)/' "$to/include/android/versioning.h"
    # 安卓 8 才有 mblen、wctrans、towctrans 和 nl_langinfo，而 libstdc++ 总要有它们
    sed -i '/^int mblen(/{n;s/.*/#else\nstatic __inline int mblen(const char* s, size_t n) { extern int mbtowc(wchar_t*, const char*, size_t); return mbtowc(0, s, n); }\n#endif/}' \
        "$to/include/stdlib.h"
    sed -i '/^wctrans_t .*wctrans(/{n;s/.*/#else\nstatic __inline wctrans_t wctrans(const char* s) { return (wctrans_t)(!__builtin_strcmp(s, "tolower") ? 1L : !__builtin_strcmp(s, "toupper") ? 2L : 0L); }\nstatic __inline wint_t towctrans(wint_t c, wctrans_t t) { return (long)t == 1 ? towlower(c) : (long)t == 2 ? towupper(c) : c; }\n#endif/}' \
        "$to/include/bits/wctype.h"
    sed -i '/^char\* .*nl_langinfo_l(/{n;s/.*/#else\nstatic __inline char* nl_langinfo(nl_item i) { return (char*)(i == RADIXCHAR ? "." : i == CODESET ? "UTF-8" : ""); }\n#endif/}' \
        "$to/include/langinfo.h"
    # 这些重载只有 clang 才能编译，libstdc++ 中另有
    sed -i '/^\/\* Const-correct overloads/{n;s/$/ \&\& defined(__clang__)/}' "$to/include/string.h"
    sed -i 's/^#if defined(_FORTIFY_SOURCE) .*/& \&\& defined(__clang__)/' "$to/include/sys/cdefs.h"
    # GCC 要求函数的 __asm__ 写在各个属性之前
    find "$to/include" -name '*.h' -exec perl -0pi -e \
        's/\)((?:\s+__\w+(?:\((?:[^()]|\([^()]*\))*\))?)+?)\s+(__RENAME\w*\(\w+\))/) $2$1/g' {} +
}

# autotools 的产物都在仓库中，不要因为文件时间而重新生成
quiet=(AUTOCONF=: AUTOMAKE=: ACLOCAL=: AUTOHEADER=: MAKEINFO="$makeinfo")

# GMP、MPFR、MPC：library <目录> <configure 的选项>
library() {
    local to=$output/$1 old=(CFLAGS="-O2 -std=gnu17 -fpermissive -w")  # 其中有旧式的 C，新的 GCC 默认不接受
    shift
    mkdir -p "$to/gmp" "$to/mpfr" "$to/mpc"
    cd "$to/gmp"
    "$sources/gmp/configure" --prefix="$to" --disable-shared --disable-assembly "${old[@]}" "$@"
    make -j"$jobs" "${quiet[@]}" && make "${quiet[@]}" install
    cd "$to/mpfr"
    "$sources/mpfr/configure" --prefix="$to" --disable-shared --with-gmp="$to" "${old[@]}" "$@"
    make -j"$jobs" "${quiet[@]}" -C src && make "${quiet[@]}" -C src install
    cd "$to/mpc"
    sed 's/@MPC_HAVE_COMPLEX_H@/0/' "$sources/mpc/src/mpc.h.in" > mpc.h
    sed 's/@MPC_HAVE_COMPLEX_H@/0/' "$sources/mpc/src/mpc-impl.h.in" > mpc-impl.h
    printf '#define HAVE_%s 1\n' STDINT_H INTTYPES_H SYS_TIME_H LOCALECONV LOCALE_H > config.h
    cp mpc.h "$to/include"
    for file in "$sources"/mpc/src/*.c; do
        case $file in *logging.c) continue ;; esac
        echo "$file"
    done | xargs -P "$jobs" -n 8 ${CC:-gcc} -O1 -std=gnu17 -fpermissive -c -w -include stdlib.h -I. -I"$sources/mpc/src" -I"$to/include"
    ${CC:-gcc} -O1 -std=gnu17 -fpermissive -c -w -I"$to/include" "$here/mpfr4.c"
    ${AR:-ar} rcs "$to/lib/libmpc.a" ./*.o
}

common=(--disable-nls --disable-werror --disable-multilib --disable-shared)
binary=("${common[@]}" --disable-gdb --disable-gprof --disable-gprofng --disable-sim --disable-plugins --without-zstd --disable-gold)
compiler=("${common[@]}" --enable-languages=c,c++ --disable-bootstrap --disable-lto --disable-plugin --disable-tls --disable-libgomp
    --disable-libatomic --disable-libssp --disable-libquadmath --disable-libitm --disable-libvtv --disable-libsanitizer
    --disable-libstdcxx-pch --disable-libcc1 --disable-c++-tools --enable-default-pie --enable-threads=posix --enable-eh-frame-hdr-for-static
    --enable-initfini-array --without-isl --without-zstd --with-pkgversion=rp "${options[@]}")

cross_binutils() {
    mkdir -p "$output/cross-binutils"
    cd "$output/cross-binutils"
    "$sources/binutils/configure" --prefix="$output/cross" --target=$target --with-sysroot="$output/cross/sysroot" "${binary[@]}" \
        CFLAGS="-O1 -w" CXXFLAGS="-O1 -w"
    make -j"$jobs" "${quiet[@]}"
    make "${quiet[@]}" install
}

cross_gcc() {
    mkdir -p "$output/cross-gcc"
    rm -rf "$output/cross/sysroot"
    cp -r "$output/sysroot" "$output/cross"
    "$output/cross/bin/$target-strip" -g "$output"/cross/sysroot/usr/lib/*
    mkdir -p "$output/cross-gcc/gcc/d" "$output/cross-gcc/gcc/rust"  # 没有取得这两种语言的源码，但 gcc 会在这里生成文件
    cd "$output/cross-gcc"
    local library=$output/build-libraries
    "$sources/gcc/configure" --prefix="$output/cross" --target=$target --with-sysroot="$output/cross/sysroot" \
        --with-gmp="$library" --with-mpfr="$library" --with-mpc="$library" "${compiler[@]}" \
        CFLAGS="-O1 -w" CXXFLAGS="-O1 -w" CFLAGS_FOR_TARGET="-O2 -g0 -fPIC" CXXFLAGS_FOR_TARGET="-O2 -g0 -fPIC"
    make -j"$jobs" "${quiet[@]}" all-gcc all-target-libgcc all-target-libstdc++-v3
    make "${quiet[@]}" install-gcc install-target-libgcc install-target-libstdc++-v3
}

# 以下都由交叉编译器编译，得到在安卓上运行的程序
android=(--build="$("$here/guess.sh")" --host=$target)
hosted() { export PATH=$output/cross/bin:$PATH CC=$target-gcc CXX=$target-g++ AR=$target-ar RANLIB=$target-ranlib; "$@"; }
flags=(CFLAGS="-O2 -w" CXXFLAGS="-O2 -w" LDFLAGS="-s -static-libstdc++ -static-libgcc")

android_binutils() {
    mkdir -p "$output/android-binutils"
    cd "$output/android-binutils"
    "$sources/binutils/configure" --prefix=/gcc --target=$target --with-sysroot=/gcc/sysroot "${android[@]}" "${binary[@]}" "${flags[@]}"
    make -j"$jobs" "${quiet[@]}" all-gas all-ld all-binutils
    make "${quiet[@]}" DESTDIR="$output/install" install-gas install-ld install-binutils
}

android_gcc() {
    mkdir -p "$output/android-gcc/gcc/d" "$output/android-gcc/gcc/rust"
    cd "$output/android-gcc"
    local library=$output/android-libraries
    unset CC CXX AR RANLIB
    "$sources/gcc/configure" --prefix=/gcc --target=$target --with-sysroot=/gcc/sysroot "${android[@]}" "${compiler[@]}" --enable-host-pie \
        --with-build-sysroot="$output/cross/sysroot" --with-gmp="$library" --with-mpfr="$library" --with-mpc="$library" "${flags[@]}"
    make -j"$jobs" "${quiet[@]}" all-gcc
    make "${quiet[@]}" DESTDIR="$output/install" install-gcc
}

# 可执行文件改名为 lib*.so；其余的打包。应用在解压处为可执行文件建立符号链接，链接.txt 每行为“位置 文件名”
package() {
    local tree=$output/tree cross=$output/cross install=$output/install/gcc private=lib/gcc/$target/$version
    rm -rf "$tree" "$output/lib" "$output/gcc.zip"
    mkdir -p "$tree/$private" "$tree/include" "$tree/$target/lib" "$output/lib"
    cp -r "$cross/sysroot" "$tree"
    cp -r "$cross/$private"/{include,include-fixed,libgcc.a} "$tree/$private"
    cp -r "$cross/$target/include/c++" "$tree/include"  # 手机上的 g++ 不是交叉编译器，从这里寻找
    find "$cross/$target" -name 'libstdc++.a' -o -name 'libstdc++exp.a' -o -name 'libsupc++.a' | xargs cp -t "$tree/$target/lib"  # 在 lib 或 lib64 中
    "$cross/bin/$target-strip" -g "$tree/$private/libgcc.a" "$tree/$target"/lib/*.a
    [ ! -d "$install/$target/lib/ldscripts" ] || cp -r "$install/$target/lib/ldscripts" "$tree/$target/lib"
    while read -r place file name; do
        cp "$install/$file" "$output/lib/$name"
        "$cross/bin/$target-strip" "$output/lib/$name"
        echo "$place $name" >> "$tree/链接.txt"
    done << LIST
bin/g++ bin/g++ libgxx.so
libexec/gcc/$target/$version/cc1plus libexec/gcc/$target/$version/cc1plus libcc1plus.so
libexec/gcc/$target/$version/collect2 libexec/gcc/$target/$version/collect2 libcollect2.so
$target/bin/as $target/bin/as libgas.so
$target/bin/ld $target/bin/ld libgld.so
LIST
    (cd "$tree" && zip -qr9 "$output/gcc.zip" .)
}

mkdir -p "$sources"
[ -f "$sources/gcc.done" ] || { echo "== 取得源码"; (download); }
step sysroot sysroot
step build-libraries library build-libraries --build="$("$here/guess.sh")"
step cross-binutils cross_binutils
step cross-gcc cross_gcc
step android-libraries hosted library android-libraries "${android[@]}"
step android-binutils hosted android_binutils
step android-gcc hosted android_gcc
step package package
ls -l "$output/lib" "$output/gcc.zip"
