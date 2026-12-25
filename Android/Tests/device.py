#!/usr/bin/env python3
"""在已连接的手机或模拟器上安装并操作应用：python3 Android/Tests/device.py [rp.apk]。会先卸载原有的应用，其中的程序也会删除。"""
import os
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree

PACKAGE = 'io.github.adjfangjiawei.rp'


def adb(*arguments, check=True):
    return subprocess.run(['adb', *arguments], check=check, capture_output=True, text=True, timeout=180).stdout


def nodes():
    adb('shell', 'uiautomator', 'dump', '/sdcard/ui.xml', check=False)
    text = adb('shell', 'cat', '/sdcard/ui.xml', check=False)
    return list(ElementTree.fromstring(text).iter('node')) if text.startswith('<') else []


def words(node):
    return [node.get(name) or '' for name in ('text', 'content-desc', 'hint')]


def wait(text, what, seconds=60):
    """等到出现含有 text 的控件，优先选文字恰好相同的"""
    seen = []
    history = []
    end = time.time() + seconds
    while time.time() < end:
        seen = nodes()
        found = [node for node in seen if any(text in word for word in words(node))]
        if found:
            print('通过', what, flush=True)
            return next((node for node in found if text in words(node)), found[0])
        history += [word for node in seen for word in words(node) if word and word not in history]
        time.sleep(1)
    shown = ' | '.join(history)[:900]
    log = adb('logcat', '-d', check=False)
    trouble = ' / '.join(line for line in log.splitlines()[-20000:] if re.search(r'E AndroidRuntime|chromium.*CONSOLE|F DEBUG|F libc|lowmemorykiller|WebView.*(rash|kill)|Watchdog|(ActivityManager|ActivityTaskManager|am_|WindowManager|InputDispatcher).*adjfang', line))[-3000:]
    message = f'失败 {what}：等不到“{text}”。日志：{trouble}。出现过：{shown}'
    sys.exit('::error::' + ' '.join(message.split()))


def bounds(node):
    return list(map(int, re.findall(r'\d+', node.get('bounds'))))


def find(text):
    """当前界面中含有 text 的控件，没有时为 None"""
    for node in nodes():
        if any(text in word for word in words(node)):
            return node
    return None


def tap(node):
    left, top, right, bottom = bounds(node)
    adb('shell', 'input', 'tap', str((left + right) // 2), str((top + bottom) // 2))


def scroll_into_view(text, what, seconds=60):
    """示例多了以后目录比屏幕高：慢速小距离向上滑动列表，等含有 text 的一项中心出现在屏幕内再返回它"""
    width, height = map(int, re.findall(r'(\d+)x(\d+)', adb('shell', 'wm', 'size'))[-1])
    end = time.time() + seconds
    rounds, seen, history = 0, None, []
    first_seen = first_found = 0  # 历史里第一次出现、控件里第一次匹配到，分别是第几轮
    while time.time() < end:
        rounds += 1
        current = nodes()
        history += [word for node in current for word in words(node) if word and word not in history]
        node = next((n for n in current if any(text in word for word in words(n))), None)
        if not first_seen and any(text in word for word in history):
            first_seen = rounds
        if node and not first_found:
            first_found = rounds
        if first_seen and not first_found and rounds == first_seen + 1:
            raw = repr([word for word in history if '界' in word])
            print('::warning::' + what + f'：第 {rounds} 轮历史里有了但匹配不到，历史中的候选 {raw}，'
                  f'当前控件 {len(current)} 个', flush=True)
        if node:
            seen = bounds(node)
            left, top, right, bottom = seen
            if 0 <= (top + bottom) // 2 <= height and 0 <= (left + right) // 2 <= width:
                print('通过', what, flush=True)
                return node
        if node is None and rounds <= 5:
            time.sleep(1)  # 目录刚打开，先等它渲染出来
            continue
        if rounds % 4 == 0:  # 中途报告，注解在失败时也能看到过程
            print('::warning::' + what + f'：第 {rounds} 轮，屏幕 {width}x{height}，控件 {len(current)} 个，'
                  f'边界 {seen}，历史第 {first_seen} 轮有，匹配第 {first_found} 轮，'
                  f'出现过 ' + ' | '.join(history)[-400:], flush=True)
        # 慢速短距离滑动，避免一次滑过头
        adb('shell', 'input', 'swipe', str(width // 4), str(height // 2), str(width // 4), str(height // 2 - height // 5), '500')
        time.sleep(1)
    sys.exit('::error::' + ' '.join(
        (f'{what}：滑动 {rounds} 次仍点不到“{text}”：屏幕 {width}x{height}，控件 {len(current)} 个，'
         f'边界 {seen}，历史第 {first_seen} 轮有，匹配第 {first_found} 轮，'
         f'出现过 ' + ' | '.join(history)[-600:]).split()))


def picture(name):
    """设置了 SCREENSHOTS 时，把屏幕保存到该目录"""
    directory = os.environ.get('SCREENSHOTS')
    if not directory:
        return
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, name + '.png'), 'wb') as output:
        subprocess.run(['adb', 'exec-out', 'screencap', '-p'], check=True, stdout=output, timeout=60)


adb('logcat', '-G', '16M', check=False)  # 默认的日志缓冲区不到一分钟就会写满
adb('uninstall', PACKAGE, check=False)
adb('install', '-r', sys.argv[1] if len(sys.argv) > 1 else 'Build/Android/rp.apk')
adb('shell', 'am', 'start', '-W', '-n', PACKAGE + '/rp.ide.MainActivity')
wait('main.rp', '打开编辑器')
time.sleep(2)
picture('1')
tap(wait('▶', '运行按钮'))
wait('运行中', '控制台')
wait('main.rp', '程序名')
wait('发送', '等待输入')
tap([node for node in nodes() if node.get('class') == 'android.widget.EditText'][-1])
adb('shell', 'input', 'text', 'Tom')
adb('shell', 'wm', 'dismiss-keyboard', check=False)  # 软键盘可能挡住发送按钮
time.sleep(1)
tap(wait('发送', '发送按钮'))
time.sleep(3)
if not find('你好，Tom'):  # 偶发点不到，再点一次
    again = find('发送')
    if again:
        tap(again)
wait('你好，Tom', '输入送到程序')
wait('程序结束', '程序结束')
picture('2')
adb('shell', 'input', 'keyevent', 'BACK')
time.sleep(1)
if any('程序结束' in word for node in nodes() for word in words(node)):
    adb('shell', 'input', 'keyevent', 'BACK')  # 第一次只收起了键盘
    time.sleep(1)
if not find('☰'):  # 两次返回把应用关了的话，重新打开（文件会恢复）
    adb('shell', 'am', 'start', '-W', '-n', PACKAGE + '/rp.ide.MainActivity')
tap(wait('☰', '返回编辑器'))
tap(wait('📁 示例', '文件列表'))
entry = scroll_into_view('界面.rp', '示例目录')
picture('3')
tap(entry)
wait('struct', '打开示例')
picture('4')
tap(wait('▶', '运行按钮'))
wait('合计 96', '程序的界面')
time.sleep(1)
picture('5')
adb('shell', 'input', 'keyevent', 'BACK')
wait('一共 3 笔', '关闭界面后程序继续')
for i in range(8):
    adb('shell', 'am', 'force-stop', PACKAGE)
    print(adb('shell', 'am', 'start', '-W', '-n', PACKAGE + '/rp.ide.MainActivity').split(), flush=True)
    wait('struct', f'第 {i + 1} 次重新打开时恢复文件', 30)
adb('shell', 'am', 'force-stop', PACKAGE)
adb('shell', 'am', 'start', '-W', '-n', PACKAGE + '/rp.ide.MainActivity')
wait('struct', '重新打开')
# main.rp 还在等待输入时，切换到另一个文件再运行
tap(wait('main.rp', '标签'))
wait('你的名字', 'main.rp 的内容')
tap(wait('▶', '运行按钮'))
wait('运行中 main.rp', '运行 main.rp')
adb('shell', 'input', 'keyevent', 'BACK')
time.sleep(1)
tap(wait('☰', '返回编辑器'))
tap(wait('📁 示例', '文件列表'))
tap(scroll_into_view('词频统计.rp', '示例目录'))
wait('ranking', '打开词频统计')
tap(wait('▶', '运行按钮'))
wait('示例/词频统计.rp', '运行的是正在编辑的文件')
wait('程序结束', '词频统计结束')
picture('6')
adb('shell', 'input', 'keyevent', 'BACK')
time.sleep(1)
tap(wait('⋮', '菜单'))
wait('设置', '菜单的内容')  # 折行、增加缩进和减少缩进已移到设置里，清单中只剩常用的
picture('7')
adb('shell', 'input', 'keyevent', 'BACK')
time.sleep(1)
tap(wait('☰', '返回编辑器'))
tap(scroll_into_view('混编.rp', '示例目录'))
wait('exportrp', '打开混编')
tap(wait('▶', '运行按钮'))
start = time.time()
wait('示例/混编.rp', '运行混编')
wait('程序结束', '混编结束', 180)
print('用时', round(time.time() - start, 1), flush=True)
picture('8')
wait('合计 28.0', 'C++ 的结果', 5)
# 编译按钮：混编.rp 编译为同目录的 .so（手机上的 LLVM 和 ld 都在应用里）
tap(wait('编译', '编译按钮'))
wait('已编译为', '编译完成', 180)
tap(wait('完成', '编译对话框'))
time.sleep(1)
print('全部通过')
