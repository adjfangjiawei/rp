# 安卓版 IDE

在手机上编写并运行 rp 程序。需要 Android 7.0 或更高版本，系统的 WebView（随 Chrome 或应用商店更新）为 87 或更高版本。

## 功能

- 编辑：着色、行号、补全、撤销、自动缩进、查找和替换、批量缩进和注释；键盘上方有 `↑ ↓ ← →` 等符号。自动保存。
- 检查：停止输入后检查语法，标出有错的行，点错误信息跳到出错处。
- 运行：点 ▶ 在控制台中运行，可以输入，随时停止。运行时出错也能跳到相应的文件和行，包括模块中的。
- 图像和界面：程序写出的图像直接显示在控制台中；`show(界面)` 打开一个页面，关闭页面后程序继续。
- 文件：新建目录、改名、删除、从手机中导入、导出、分享；自带 `Example` 中的示例。`import` 从程序所在的目录中寻找模块。
- 文档：⋮ 中有完整的语言特性，其中的例子可以点“试一试”运行。

## 限制

- 程序解释执行，不能在手机上编译为独立的应用。
- 程序保存在应用内，卸载应用时一起删除，请先导出或分享。
- 应用在后台时，系统可能结束正在运行的程序。
- `text` 画中文需要 TrueType 字体，许多手机自带的中文字体不是。可以导入一个 `.ttf`，再设置 `p.font="字体.ttf"`。
- 控制台只保留最后约 20 万字。

## 构建

需要 JDK 17、CMake、zip、Android SDK（`platforms;android-34` 和 `build-tools`）以及 NDK r29 或更高版本：

```bash
ANDROID_HOME=~/Android/Sdk Android/build.sh   # 得到 Build/Android/rp.apk
adb install -r Build/Android/rp.apk
```

默认用 `~/.android/debug.keystore` 签名，发布时用 `KEYSTORE`、`KEY_ALIAS`、`KEY_PASSWORD` 指定自己的密钥。签名不同的 APK 不能互相覆盖安装。

推送后 GitHub Actions 也会构建，APK 在该次运行的 Artifacts 中；它每次用新的密钥签名。

## 结构

| 位置 | 内容 |
| --- | --- |
| `assets/` | 编辑器的界面，是一个网页：`highlight.js` 着色，`editor.js` 编辑区，`ide.js` 其余部分 |
| `java/rp/ide/MainActivity.java` | 显示界面，替它读写文件、运行程序 |
| `java/rp/ide/Runner.java` | 用单独的进程执行解释器 `librpc.so`（就是 `rpc`） |
| `java/rp/ide/Host.java` | 替程序建立 TLS 连接、打开网页，因为安卓应用不能使用系统的 OpenSSL |

## 测试

```bash
npm install --no-save jsdom && node Android/Tests/ui.mjs Build/bin/rpc   # 界面
node Android/Tests/preview.mjs Build/bin/rpc                             # 在浏览器中试用，http://127.0.0.1:8000/
python3 Android/Tests/device.py                                          # 在手机或模拟器中操作，会先卸载原有的应用
```

`HostTest.java` 测试文件、运行和 TLS，用法见其开头。
