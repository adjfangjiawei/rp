#!/usr/bin/env bash
# 把 Ubuntu base 根文件系统和 proot（uDocker 用的无守护进程容器机制：不需要 root，只是用 ptrace
# 把进程看到的文件系统换成根文件系统目录）打包成在安卓上运行的东西：
#
#   build.sh <架构> <输出目录>      架构为 arm64-v8a、armeabi-v7a 或 x86_64
#
# 得到 <输出目录>/<架构>/container.zip（rootfs 的文件、modes.txt 权限表、links.txt 符号链接表，由应用解压）
# 和 <输出目录>/<架构>/libproot.so（proot 的可执行文件，随 APK 安装到 lib/<架构>/，安卓只允许执行那里解出的程序）。
#
# Ubuntu base 从官方镜像下载，按架构缓存在 <输出目录>/cache，校验和对上了就不再下载、不再解压；
# proot 和它依赖的 talloc 用 NDK 的 clang 交叉编译（静态链接 talloc），每步做完后以 .done 标记，不再重做。
# 需要 git、curl（或 wget）、tar、zip，以及 NDK（ANDROID_NDK_HOME 或 ANDROID_HOME/ndk 里最新的版本）。
set -euo pipefail

abi=$1
mkdir -p "$2/$abi"
output=$(cd "$2/$abi" && pwd)
cache=$(dirname "$output")/cache
sources=${SOURCES:-$(dirname "$output")/sources}
jobs=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}
api=${API:-24}
version=${UBUNTU_VERSION:-24.04.3}
here=$(cd "$(dirname "$0")" && pwd)
proot_version=${PROOT_VERSION:-5.4.0}
talloc_version=${TALLOC_VERSION:-2.4.2}

newest() { ls -d "$1"/* 2>/dev/null | sort -V | tail -1 || true; }
sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
ndk=${ANDROID_NDK_HOME:-$(newest "$sdk/ndk")}
[ -d "$ndk" ] || { echo "找不到 NDK，请设置 ANDROID_NDK_HOME 或 ANDROID_HOME（见 build.sh 开头）" >&2; exit 1; }

case $abi in
    arm64-v8a)   arch=arm64; triple=aarch64-linux-android; emu=qemu-aarch64; loader_addr=0x2000000000; cross_ld=/usr/bin/aarch64-linux-gnu-ld ;;
    armeabi-v7a) arch=armhf; triple=arm-linux-androideabi; emu=qemu-arm; loader_addr=0x10000000; cross_ld=/usr/bin/arm-linux-gnueabihf-ld ;;
    x86_64)      arch=amd64; triple=x86_64-linux-android; emu=qemu-x86_64; loader_addr=0x600000000000; cross_ld=/usr/bin/x86_64-linux-gnu-ld ;;
    *) echo "未知的架构 $abi" >&2; exit 1 ;;
esac
clang=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang
[ -x "$clang" ] || clang=$(echo "$ndk"/toolchains/llvm/prebuilt/*/bin/clang | awk '{print $1}')
sysroot=$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot
[ -d "$sysroot" ] || sysroot=$(echo "$ndk"/toolchains/llvm/prebuilt/*/sysroot | awk '{print $1}')
llvmbin=$(dirname "$clang")
cc="$clang --target=$triple$api --sysroot=$sysroot"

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
    local name=$1 url=$2 revision=$3
    [ -f "$sources/$name.done" ] && return
    rm -rf "${sources:?}/$name"
    git clone -q --depth 1 --branch "$revision" "$url" "$sources/$name"
    touch "$sources/$name.done"
}

# talloc 在 GitLab 上的仓库对匿名 git 拉取返回 401（机房 IP 还会触发人机验证页），改用 Samba 官方发布服务器的 tarball
fetch_talloc() {
    [ -f "$sources/talloc.done" ] && return
    rm -rf "${sources:?}/talloc"
    mkdir -p "$sources/talloc"
    local url=https://download.samba.org/pub/talloc/talloc-$talloc_version.tar.gz
    if command -v curl >/dev/null; then
        curl -fsL "$url" | tar -xz -C "$sources/talloc" --strip-components=1
    else
        wget -qO- "$url" | tar -xz -C "$sources/talloc" --strip-components=1
    fi
    touch "$sources/talloc.done"
}

download() {
    local file=ubuntu-base-$version-base-$arch.tar.gz
    [ -f "$cache/$file" ] || {
        mkdir -p "$cache"
        echo "== 下载 $file"
        if command -v curl >/dev/null; then
            curl -fL -o "$cache/$file.tmp" "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/$file"
        else
            wget -O "$cache/$file.tmp" "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/$file"
        fi
        mv "$cache/$file.tmp" "$cache/$file"
    }
    # 校验和写在同目录的 SHA256SUMS 里，对上了才用；下载不到校验和时只警告
    if [ ! -f "$cache/sha256-$version-$arch.done" ]; then
        sums=https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/SHA256SUMS
        if command -v curl >/dev/null; then curl -fsL "$sums" -o "$cache/SHA256SUMS-$version" || true;
        else wget -q -O "$cache/SHA256SUMS-$version" "$sums" || true; fi
        if [ -f "$cache/SHA256SUMS-$version" ]; then
            grep "[* ]$file\$" "$cache/SHA256SUMS-$version" | (cd "$cache" && sha256sum -c -) || { echo "$file 的校验和不对，请删除 $cache/$file 重新来" >&2; exit 1; }
        fi
        touch "$cache/sha256-$version-$arch.done"
    fi
}

talloc() {
    # configure 里的 waf 路径是相对源码目录的（它自己的 cd . 等于不动），在外部 build 目录里会报 waf not found，必须在源码目录内构建
    cd "$sources/talloc"
    command -v "$emu" >/dev/null || { echo "找不到 $emu，请安装 qemu-user（configure 的交叉执行检查要用它跑测试程序）" >&2; exit 1; }
    # waf 不认 LDFLAGS 只认 LINKFLAGS：传 -static 让配置测试程序静态链接，好在 qemu 里直接跑；跑不起来的 mandatory 检查用预答文件兜底（见 cross-answers.txt）
    cp "$here/cross-answers.txt" "$output/cross-answers.txt"
    CC="$cc" CFLAGS="-O2 -w" LDFLAGS="-static" LINKFLAGS="-static" \
        ./configure --prefix="$output/talloc-install" --cross-compile --cross-execute=$emu --cross-answers="$output/cross-answers.txt" --disable-python --disable-rpath < /dev/null
    make -j"$jobs" >/dev/null
    make install >/dev/null
    # standalone talloc 的 waf 只构建共享库不产 .a，但 proot 的静态链接需要它；把刚编出的目标文件（去掉测试那几个）自己打成 libtalloc.a
    find "$sources/talloc/bin/default" -name '*.o' ! -path '*/tests/*' ! -name 'testsuite*.o' ! -name 'test_*.o' | sort | xargs "$llvmbin/llvm-ar" rcs "$output/talloc-install/lib/libtalloc.a"
}

proot() {
    # proot 5.4.0 没有顶层 Makefile，入口是 src/GNUmakefile；它硬赋值 CC=$(CROSS_COMPILE)gcc，
    # 环境里的 CC 压不过，必须用 make 命令行变量传；CFLAGS/LDFLAGS 用命令行变量传时 makefile 的 += 追加全部失效，
    # 所以头文件的 -I、库的 -L 和 -ltalloc 都要自己在传参里写全（否则最后链接缺 talloc 符号）。
    # HAS_SWIG/HAS_PYTHON_CONFIG 置空是关掉 python 扩展（要链接 host 的 libpython，交叉编不了）；
    # HAS_LOADER_32BIT 置空关掉 32 位 loader（-m32 与安卓 clang 的 --target 冲突），amd64 根文件系统里基本是 64 位程序。
    # strip/objcopy/objdump 也换成 NDK 的 llvm 工具：runner 上 host 的 binutils 只认 x86 目标，不认 ARM 的 loader。
    # LOADER_LDFLAGS 整体覆盖：安卓 clang 的 -static 默认是 static PIE，lld 会按映像基址算文件大小，
    # x86_64 的 loader 地址 0x600000000000 会让输出文件超限报 File too large（-no-pie 会被驱动忽略）；
    # 改让这一条链接用交叉 GNU ld（host 的 ld 只认 x86 目标）链成普通 EXEC 小文件。loader 地址取自 proot 的 arch.h。
    make -C "$sources/proot/src" -j"$jobs" \
        CC="$cc" CFLAGS="-O2 -w -I$output/talloc-install/include" \
        LDFLAGS="-L$output/talloc-install/lib -static -ltalloc" \
        HAS_SWIG= HAS_PYTHON_CONFIG= HAS_LOADER_32BIT= \
        LOADER_LDFLAGS="-static -nostdlib -fuse-ld=$cross_ld -Wl,--build-id=none,-Ttext=$loader_addr,-z,noexecstack" \
        STRIP="$llvmbin/llvm-strip" OBJCOPY="$llvmbin/llvm-objcopy" OBJDUMP="$llvmbin/llvm-objdump" >/dev/null
    cp "$sources/proot/src/proot" "$output/libproot.so"
}

package() {
    local staging=$output/staging
    rm -rf "$staging"
    mkdir -p "$staging/rootfs"
    tar -xzf "$cache/ubuntu-base-$version-base-$arch.tar.gz" -C "$staging/rootfs"
    rm -rf "$staging"/rootfs/var/cache/apt/archives/*.deb "$staging"/rootfs/var/log/* "$staging"/rootfs/tmp/*
    # 符号链接和权限单独记成两张表：zip 解压后由应用按表建链接、设权限（java.util.zip 不保留这些）
    (cd "$staging/rootfs" && find . -type l -printf '%P\t%l\n' | sed 's|^\./||' > "$staging/links.txt")
    (cd "$staging/rootfs" && find . -type f -printf '%P\t%m\n' | sed 's|^\./||' > "$staging/modes.txt")
    find "$staging/rootfs" -type l -delete
    (cd "$staging" && zip -q -r "$output/container.zip" rootfs links.txt modes.txt)
}

step download download
step fetch-proot fetch proot https://github.com/proot-me/proot "v$proot_version"
step fetch-talloc fetch_talloc
step talloc talloc
step proot proot
step package package
echo "$output/container.zip"
echo "$output/libproot.so"
