# 安卓版 IDE

在手机上编写并运行 rp 程序。需要 Android 7.0 或更高版本，系统的 WebView（随 Chrome 或应用商店更新）为 87 或更高版本。

## 功能

- 编辑：多个标签、着色、行号、代码折行（设置中，默认打开）、补全（包括其他文件中的定义）、跳到定义、撤销、自动缩进、查找和替换、批量缩进和注释；键盘上方有 `↑ ↓ ← →` 等符号。自动保存。⋮ 的清单只留常用的几项，折行、缩进等在设置里。
- 检查：停止输入后检查语法，标出有错的行，点错误信息跳到出错处。
- 运行：▶ 运行正在编辑的文件，原来的程序还在运行时先停止它。在控制台中运行，可以输入，随时停止。运行时出错也能跳到相应的文件和行，包括模块中的。程序和编辑器本身都在手机上编译成机器码后执行（编辑器第一次打开时要先编译几秒，之后用缓存）。
- 项目：点工具栏中间的文件名，把所在目录设为项目，其中的文件就与主文件一起检查、编译和运行，不必写 `import`；编辑其中任何一个文件时，▶ 都运行主文件。设置保存在该目录的 `项目.json` 中：`{"main":"主.rp","files":["甲.rp","乙.rp"]}`，不写 `files` 时包括目录中的全部程序。
- 编译：工具栏的“编译”按钮把程序编译为动态库（`.so`，在手机上可直接运行，导出到电脑上需要相同架构），或在设置里改为 LLVM IR（`.ll`，导出后在电脑上用 `clang++` 得到任意架构的独立程序）。优化程度（`-O0` 到 `-O3`）也在设置里，运行和编译共用。点文件名选择运行哪个文件、组成项目，菜单里不再放运行和编译。
- 插件：用 rp 写，可以增加命令、快捷键、片段、补全、检查、着色和主题，写法见[插件](../docs/插件.md)；自带三个例子。
- 图像和界面：程序写出的图像直接显示在控制台中；`show(界面)` 打开一个页面，关闭页面后程序继续。
- 文件：新建目录、改名、删除、从手机中导入、导出、分享；自带 `Example` 中的示例。`import` 从程序所在的目录中寻找模块。
- 文档：⋮ 中有完整的语言特性，其中的例子可以点“试一试”运行。

## 限制

- 程序在手机上编译执行（应用里带有 `libLLVM.so`）。编译出的 `.so` 需要链接器把目标文件连起来，它来自应用自带的 gcc；没有包含 gcc 的构建不能这样运行，编辑器也起不来。`extern "cpp"` 的模板和自动推导类型在把程序编译成 `.so` 时就一起编进去，执行时不需要编译器，
导出的独立应用里同样能用：`specialize` 的参数或调用实参在编译时已知的生成具体实例化，
运行期才知道的（如类型名来自输入）用预编译的通用实例化和常见类型的实例化在运行时按实际类型执行，不报错也不在运行时编译。
第一次打开应用时，它会在后台解压一个 Ubuntu 容器（Ubuntu base 的根文件系统加 proot，不需要 root），
在编辑器的“设置”或 ⋮ 菜单里选“在容器里运行命令…”，就能在里面运行 shell 命令，工作目录是应用内的程序目录
（在容器里是 `/work`），输出写到 `容器输出.txt` 里打开。没有包含容器的构建里这一项会提示还不可用。
注意应用的 `targetSdkVersion` 因此固定为 28（安卓 10 以上要求 29 以上才能在数据目录里执行文件，Termux 也是这样做的），
容器里只能运行随根文件系统一起的程序，在里面装的软件放在数据目录里、应用更新后还在。

- 应用中带有 g++ 14，`extern "cpp"` 可以直接使用，不需要网络。它在第一次打开时在后台解压，每段 C++ 第一次使用时编译，要等几秒，结果留在缓存中。
- 程序保存在应用内，卸载应用时一起删除，请先导出或分享。
- 应用在后台时，系统可能结束正在运行的程序。
- `text` 画中文需要 TrueType 字体，许多手机自带的中文字体不是。可以导入一个 `.ttf`，再设置 `p.font="字体.ttf"`。
- 控制台只保留最后约 20 万字。

## 构建

需要 JDK 17、CMake、zip、Android SDK（`platforms;android-34` 和 `build-tools`）以及 NDK r29 或更高版本：

应用里装的是 `librpc-rp.so`（用 rp 写的 `rpc-rp`，由自己编译，见 `build.sh` 中本机的自举步骤）和与它一起的 `libLLVM.so`。先为每个架构编译 LLVM：

```bash
ANDROID_HOME=~/Android/Sdk Android/llvm/build.sh arm64-v8a Build/Android/llvm
ANDROID_HOME=~/Android/Sdk Android/build.sh   # 得到 Build/Android/rp.apk
adb install -r Build/Android/rp.apk
```

`llvm/build.sh` 只编译该架构自己的目标（动态库），每个架构约需半小时、数 GB 磁盘，产物存在 `Build/Android/llvm` 中，可直接复用完整的一份。每台手机只装与自己架构匹配的那一份 `libLLVM.so`，但三种架构都会打进同一个 APK。

要在手机上使用 `extern "cpp"`，先为每个架构编译 g++，`build.sh` 会把 `Build/Android/gcc` 中有的都放进应用。每个架构约需半小时、3 GB 磁盘，另需 flex、bison、m4、perl：

```bash
NDK_SYSROOT=$ANDROID_HOME/ndk/版本/toolchains/llvm/prebuilt/linux-x86_64/sysroot Android/gcc/build.sh arm64-v8a Build/Android/gcc
```

容器的根文件系统和 proot 这样编译（根文件系统从 Ubuntu 官方镜像下载、按架构缓存，校验和对不上就停下；
proot 和它依赖的 talloc 用 NDK 交叉编译，每步以 `.done` 标记、复用不重做）：

```bash
ANDROID_HOME=~/Android/Sdk Android/container/build.sh arm64-v8a Build/Android/container
```

`ABIS=arm64-v8a Android/build.sh` 只包含一个架构，APK 约为三分之一大小（`libLLVM.so` 是其中最大的一份）。g++、as、ld 是未修改功能的 GCC 14.4.0 和 binutils 2.46.1（GPL 3，源码的位置和所作的改动都在 `gcc/` 中），与应用分别是独立的程序。

默认用 `~/.android/debug.keystore` 签名，发布时用 `KEYSTORE`、`KEY_ALIAS`、`KEY_PASSWORD` 指定自己的密钥。签名不同的 APK 不能互相覆盖安装。

GitHub Actions 远端构建已关停（额度有限，仅手动 `workflow_dispatch` 触发时运行、仍消耗额度），手动触发的运行里 APK 在 Artifacts 中；它每次用新的密钥签名。

## 结构

| 位置 | 内容 |
| --- | --- |
| `ide/` | 编辑器，用 rp 写：`编辑器.rp` 处理全部事件，`文档.rp` 是打开的文件，`着色.rp`、`页面.rp`、`磁盘.rp`，`预览.rp` 显示工作簿和其他不是文本的文件 |
| `插件/` | 自带的插件 |
| `assets/` | 界面，是一个网页。`shell.js` 只负责输入和显示，以及转达编辑器与各个进程之间的消息 |
| `java/rp/ide/MainActivity.java` | 显示网页，启动编辑器和程序，使用手机的功能（导入、分享等） |
| `java/rp/ide/Runner.java` | 执行 `librpc-rp.so`（用 rp 写的 `rpc-rp`，带有 LLVM），它把编辑器、插件、检查和用户程序都编译后执行，各是一个进程。`libLLVM.so` 在同一 lib 目录中一起安装 |
| `java/rp/ide/Compiler.java` | 解压 g++ 的头文件和库，并为可执行文件（含链接用的 `ld`）建立符号链接，把 `RP_LD` 告诉后端 |
| `gcc/` | 把 GCC 编译成在手机上运行的 g++ |
| `container/` | 打包 Ubuntu base 根文件系统并交叉编译 proot（无守护进程容器）；`java/rp/ide/Container.java` 解压它并在里面运行命令 |
| `llvm/` | 把 LLVM 编译成在手机上运行的 `libLLVM.so`，`build.sh` 用 NDK 工具链交叉编译出单架构动态库 |
| `java/rp/ide/Host.java` | 替程序建立 TLS 连接、打开网页，因为安卓应用不能使用系统的 OpenSSL |

编辑器从标准输入得到事件，每行一个 JSON，如 `{"event":"change",…}`，每个事件之后输出一行，是要让界面做的各项事情，如 `[["paint",…],["toast","已保存"]]`，见 `shell.js` 中的 `actions`。改动 `ide/` 后不必重新构建 APK，用下面的 `preview.mjs` 就能试用。

## 测试

```bash
npm install --no-save jsdom && node Android/Tests/ui.mjs Build/bin/rp   # 界面（用本机自举得到的 rpc-rp）
node Android/Tests/preview.mjs Build/bin/rp                             # 在浏览器中试用，http://127.0.0.1:8000/
python3 Android/Tests/device.py                                          # 在手机或模拟器中操作，会先卸载原有的应用
Android/Tests/arm.sh arm64-v8a system.img                                # 用 qemu 执行 arm 的 rpc-rp、libLLVM 和 g++
```

`HostTest.java` 测试文件、运行和 TLS，用法见其开头。
