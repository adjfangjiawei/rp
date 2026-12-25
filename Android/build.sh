#!/usr/bin/env bash
# 生成安卓版的 IDE：Build/Android/rp.apk
#
# 需要 Android SDK（platforms;android-34、build-tools;34 或更高）、NDK r29 或更高（libc++ 要有浮点数的 std::from_chars）、
# JDK 17 或更高、CMake 和 zip。通常只要设置 ANDROID_HOME，其余自动寻找；也可以用下面各个变量指定。
#
#   ABIS       要包含的架构，默认为 "arm64-v8a armeabi-v7a x86_64"
#   LLVM       llvm/build.sh 的输出目录，默认为 Build/Android/llvm。其中有的架构会把 libLLVM.so 放进应用，手机上才能编译程序
#   GCC        gcc/build.sh 的输出目录，默认为 Build/Android/gcc。其中有的架构会包含 g++，可以使用 extern "cpp"；
#              其中的 ld 用来在手机上把编译出的程序链接成 .so
#   CONTAINER  container/build.sh 的输出目录，默认为 Build/Android/container。其中有的架构会包含 Ubuntu 根文件系统
#              和 proot，编辑器设置里的“在容器里运行命令”和 ☰ 菜单里的同名项就能在里面运行命令（工作目录是程序目录）；
#              没有时只提示，不影响其余功能
#   RP_BOOT    本机上已经由自己编译过的 rpc-rp，缺省时先在本机自举得到（见下面）
#   KEYSTORE   签名用的密钥库，默认为 ~/.android/debug.keystore，不存在时新建；KEY_ALIAS、KEY_PASSWORD 为别名和密码
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
output=${OUTPUT:-$root/Build/Android}
gcc=${GCC:-$output/gcc}
llvm=${LLVM:-$output/llvm}
container=${CONTAINER:-$output/container}
abis=${ABIS:-arm64-v8a armeabi-v7a x86_64}
minimum=24
jobs=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}

newest() { ls -d "$1"/* 2>/dev/null | sort -V | tail -1 || true; }
need() { [ -e "$2" ] || { echo "找不到 $1，请设置 ANDROID_HOME 或相应的变量（见 build.sh 开头）" >&2; exit 1; }; }
absolute() { (cd "$1" 2>/dev/null && pwd) || echo "$1"; }

sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
tools=$(newest "$sdk/build-tools")
ndk=${ANDROID_NDK_HOME:-$(newest "$sdk/ndk")}
AAPT2=${AAPT2:-$tools/aapt2}
ANDROID_JAR=${ANDROID_JAR:-$sdk/platforms/android-34/android.jar}
R8_JAR=${R8_JAR:-$tools/lib/d8.jar}
APKSIGNER_JAR=${APKSIGNER_JAR:-$tools/lib/apksigner.jar}
NDK_TOOLCHAIN=${NDK_TOOLCHAIN:-$ndk/build/cmake/android.toolchain.cmake}
java=${JAVA_HOME:+$JAVA_HOME/bin/}
need aapt2 "$AAPT2"
need android.jar "$ANDROID_JAR"
need d8.jar "$R8_JAR"
need apksigner.jar "$APKSIGNER_JAR"
need NDK "$NDK_TOOLCHAIN"
[ -d "$llvm" ] && llvm=$(absolute "$llvm")
[ -d "$container" ] && container=$(absolute "$container")

rm -rf "$output/package"
mkdir -p "$output/package/classes" "$output/package/assets"
package=$output/package

# 本机先自举：rpc（C++ 写的）编译出 rpc-rp0，rpc-rp0 再编译出 rpc-rp。
# 安卓的 rpc-rp 在构建时不能在本机执行，因此用这个 rpc-rp 生成 IR，再用 NDK 的 clang++ 编译成目标文件，
# 所以手机上的 rpc-rp 也是由自己编译的，而不是由 C++ 写的 rpc 解释或编译的。
boot=${RP_BOOT:-$output/host/bin/rpc-rp}
if [ -z "${RP_BOOT:-}" ]; then
    echo "== 本机上的 rpc-rp（自举）"
    host_args=()
    [ -n "${RP_CLANG:-}" ] && host_args+=("-DRP_CLANG=$RP_CLANG")
    if ! cmake -S "$root" -B "$output/host" -DCMAKE_BUILD_TYPE=Release -DRP_LLVM=${HOST_RP_LLVM:-ON} "${host_args[@]}" > "$output/host.log" 2>&1; then
        if [ "${HOST_RP_LLVM:-ON}" = ON ]; then
            echo "本机没有把 LLVM 链接进来，改用 clang++ 编译 IR 生成 rpc-rp"
            rm -rf "$output/host"
            cmake -S "$root" -B "$output/host" -DCMAKE_BUILD_TYPE=Release -DRP_LLVM=OFF "${host_args[@]}" >> "$output/host.log" 2>&1 || { cat "$output/host.log"; exit 1; }
        else
            cat "$output/host.log"
            exit 1
        fi
    fi
    cmake --build "$output/host" --target rpc-rp --parallel "$jobs" >> "$output/host.log" 2>&1 || { tail -40 "$output/host.log"; exit 1; }
fi
[ -x "$boot" ] || { echo "找不到本机执行的 rpc-rp：$boot（见 build.sh 开头的 RP_BOOT）" >&2; exit 1; }
boot=$(absolute "$(dirname "$boot")")/$(basename "$boot")
case $(basename "$boot") in
    rpc-rp) ;;
    *) echo "警告：$boot 不是 rpc-rp，安卓的 rpc-rp 将不是由自己编译的" >&2 ;;
esac

# rpc-rp（带 LLVM）。命名为 .so 才会被安装程序解出；页大小为 16 KB 的手机要求相应的对齐。
# libLLVM.so 与它放在同一目录，安装时一起解出，运行时由动态链接器找到。
for abi in $abis; do
    config=$llvm/$abi/install/lib/cmake/llvm/LLVMConfig.cmake
    [ -f "$config" ] || { echo "没有 $abi 的 LLVM（$config），请先运行 Android/llvm/build.sh $abi ${LLVM:-$output/llvm}，或设置 LLVM=目录" >&2; exit 1; }
    [ -f "$llvm/$abi/lib/libLLVM.so" ] || { echo "没有 $llvm/$abi/lib/libLLVM.so，请重新运行 Android/llvm/build.sh $abi ${LLVM:-$output/llvm}" >&2; exit 1; }
    echo "== rpc-rp $abi"
    cmake -S "$root" -B "$output/$abi" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$NDK_TOOLCHAIN" -DANDROID_ABI="$abi" \
        -DANDROID_PLATFORM=android-$minimum -DANDROID_STL=c++_static -DRP_LLVM=ON -DLLVM_DIR="$llvm/$abi/install/lib/cmake/llvm" \
        -DRP_BOOT="$boot" \
        -DCMAKE_EXE_LINKER_FLAGS="-s -Wl,-z,max-page-size=16384" > "$output/$abi.log" || { cat "$output/$abi.log"; exit 1; }
    cmake --build "$output/$abi" --target rpc-rp rprun --parallel "$jobs" >> "$output/$abi.log" 2>&1 || { tail -40 "$output/$abi.log"; exit 1; }
    mkdir -p "$package/lib/$abi"
    cp "$output/$abi/bin/rpc-rp" "$package/lib/$abi/librpc-rp.so"
    cp "$llvm/$abi/lib/libLLVM.so" "$package/lib/$abi/libLLVM.so"
    cp "$output/$abi/bin/rprun" "$package/lib/$abi/librprun.so"  # 导出的独立应用执行程序用的执行器，不含前端和 LLVM
done

echo "== 界面、编辑器和文档"
cp "$here"/assets/* "$package/assets"
mkdir -p "$package/assets/示例" "$package/assets/docs"
cp -rL "$here/ide" "$here/插件" "$package/assets"
cp "$root"/Example/*.rp "$package/assets/示例"
for abi in $abis; do
    if [ -f "$gcc/$abi/gcc.zip" ]; then
        mkdir -p "$package/assets/gcc"
        cp "$gcc/$abi/gcc.zip" "$package/assets/gcc/$abi.zip"
        cp "$gcc/$abi"/lib/lib*.so "$package/lib/$abi"
    else
        echo "没有 $gcc/$abi/gcc.zip，$abi 不能使用 extern \"cpp\"，也不能在手机上运行编译出的程序（缺少链接器 ld，见 gcc/build.sh）"
    fi
done
[ -d "$package/assets/gcc" ] || rm "$package/assets/示例/混编.rp"
for abi in $abis; do
    if [ -f "$container/$abi/container.zip" ] && [ -f "$container/$abi/libproot.so" ]; then
        cp "$container/$abi/container.zip" "$package/assets/container.zip"
        cp "$container/$abi/libproot.so" "$package/lib/$abi/libproot.so"
        echo "容器（Ubuntu + proot）$abi 已包含，约 $(du -h "$container/$abi/container.zip" | cut -f1)"
        break
    fi
done
[ -f "$package/assets/container.zip" ] || echo "没有容器的根文件系统（$container/<架构>/container.zip），IDE 里没有可用的 Ubuntu 容器，请运行 Android/container/build.sh（它只下载一次，以后复用）"
cp "$root"/docs/*.md "$package/assets/docs"

echo "== 导出的应用的外壳和模板"
mkdir -p "$package/app/classes"
"${java}javac" -encoding UTF-8 -Xlint:all,-options,-deprecation,-serial --release 8 -cp "$ANDROID_JAR" -d "$package/app/classes" \
    "$here"/app/java/rp/ide/*.java "$here"/java/rp/ide/Files.java "$here"/java/rp/ide/Host.java "$here"/java/rp/ide/PageActivity.java
"${java}java" -cp "$R8_JAR" com.android.tools.r8.D8 --release --min-api $minimum --lib "$ANDROID_JAR" --output "$package/app" \
    "$package"/app/classes/rp/ide/*.class
"$AAPT2" compile --dir "$here/res" -o "$package/app/res.zip"
"$AAPT2" link -o "$package/app/app.zip" -I "$ANDROID_JAR" -0 zip --manifest "$here/app/AndroidManifest.xml" "$package/app/res.zip"
(cd "$package/app" && zip -q app.zip classes.dex)
cp "$package/app/app.zip" "$package/assets/app.zip"

"$AAPT2" compile --dir "$here/res" -o "$package/res.zip"
"$AAPT2" link -o "$package/rp.apk" -I "$ANDROID_JAR" -0 zip --manifest "$here/AndroidManifest.xml" -A "$package/assets" "$package/res.zip"

echo "== Java"
"${java}javac" -encoding UTF-8 -Xlint:all,-options,-deprecation,-serial --release 8 -cp "$ANDROID_JAR" -d "$package/classes" "$here"/java/rp/ide/*.java
"${java}java" -cp "$R8_JAR" com.android.tools.r8.D8 --release --min-api $minimum --lib "$ANDROID_JAR" --output "$package" \
    "$package"/classes/rp/ide/*.class
(cd "$package" && zip -qr rp.apk classes.dex lib)

echo "== 签名"
if [ -z "${KEYSTORE:-}" ]; then
    KEYSTORE=$HOME/.android/debug.keystore KEY_ALIAS=androiddebugkey KEY_PASSWORD=android
    if [ ! -f "$KEYSTORE" ]; then
        mkdir -p "$(dirname "$KEYSTORE")"
        "${java}keytool" -genkeypair -keystore "$KEYSTORE" -storepass android -keypass android -alias androiddebugkey \
            -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
    fi
fi
KEY_PASSWORD=$KEY_PASSWORD "${java}java" -jar "$APKSIGNER_JAR" sign --ks "$KEYSTORE" --ks-key-alias "$KEY_ALIAS" --ks-pass env:KEY_PASSWORD \
    --out "$output/rp.apk" "$package/rp.apk"
"${java}java" -jar "$APKSIGNER_JAR" verify "$output/rp.apk"
echo "$output/rp.apk"
