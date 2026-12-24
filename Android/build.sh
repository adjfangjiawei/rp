#!/usr/bin/env bash
# 生成安卓版的 IDE：Build/Android/rp.apk
#
# 需要 Android SDK（platforms;android-34、build-tools;34 或更高）、NDK r29 或更高（libc++ 要有浮点数的 std::from_chars）、
# JDK 17 或更高、CMake 和 zip。通常只要设置 ANDROID_HOME，其余自动寻找；也可以用下面各个变量指定。
#
#   ABIS       要包含的架构，默认为 "arm64-v8a armeabi-v7a x86_64"
#   GCC        gcc/build.sh 的输出目录，默认为 Build/Android/gcc。其中有的架构会包含 g++，可以使用 extern "cpp"
#   KEYSTORE   签名用的密钥库，默认为 ~/.android/debug.keystore，不存在时新建；KEY_ALIAS、KEY_PASSWORD 为别名和密码
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
output=${OUTPUT:-$root/Build/Android}
gcc=${GCC:-$output/gcc}
abis=${ABIS:-arm64-v8a armeabi-v7a x86_64}
minimum=24

newest() { ls -d "$1"/* 2>/dev/null | sort -V | tail -1 || true; }
need() { [ -e "$2" ] || { echo "找不到 $1，请设置 ANDROID_HOME 或相应的变量（见 build.sh 开头）" >&2; exit 1; }; }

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

rm -rf "$output/package"
mkdir -p "$output/package/classes" "$output/package/assets"
package=$output/package

# 解释器。命名为 .so 才会被安装程序解出；页大小为 16 KB 的手机要求相应的对齐
for abi in $abis; do
    echo "== 解释器 $abi"
    cmake -S "$root" -B "$output/$abi" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$NDK_TOOLCHAIN" -DANDROID_ABI="$abi" \
        -DANDROID_PLATFORM=android-$minimum -DANDROID_STL=c++_static -DRP_LLVM=OFF \
        -DCMAKE_EXE_LINKER_FLAGS="-s -Wl,-z,max-page-size=16384" > "$output/$abi.log" || { cat "$output/$abi.log"; exit 1; }
    cmake --build "$output/$abi" --target rpc --parallel "${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}"
    mkdir -p "$package/lib/$abi"
    cp "$output/$abi/bin/rpc" "$package/lib/$abi/librpc.so"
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
        echo "没有 $gcc/$abi/gcc.zip，$abi 不能使用 extern \"cpp\"（见 gcc/build.sh）"
    fi
done
[ -d "$package/assets/gcc" ] || rm "$package/assets/示例/混编.rp"
cp "$root"/docs/*.md "$package/assets/docs"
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
