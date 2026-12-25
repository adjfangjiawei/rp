// 用 jsdom 操作界面，编辑器和程序都由真正的 rpc-rp 执行：npm install --no-save jsdom && node Android/Tests/ui.mjs <rpc-rp>
import assert from 'node:assert/strict'
import fs from 'node:fs'
import {createRequire} from 'node:module'
import os from 'node:os'
import path from 'node:path'
import {assets, createBridge} from './bridge.mjs'

const {JSDOM} = createRequire(path.join(process.env.JSDOM ?? process.cwd(), 'x.js'))('jsdom')
const rpc = path.resolve(process.argv[2] ?? 'Build/bin/rpc-rp')
const only = process.argv[3]
let root = ''
const file = name => fs.readFileSync(path.join(root, name), 'utf8')
const put = (name, text) => {
    fs.mkdirSync(path.dirname(path.join(root, name)), {recursive: true})
    fs.writeFileSync(path.join(root, name), text)
}
const sleep = time => new Promise(resolve => setTimeout(resolve, time))
async function until(condition, what) {
    // rpc-rp 编译编辑器本身要等十秒左右（缓存后就快了）
    for (let i = 0; i < 1200; ++i, await sleep(25)) if (condition()) return
    throw new Error('等不到：' + what)
}

let current = null

async function start() {
    current?.close()
    const errors = []
    const {window} = new JSDOM(fs.readFileSync(path.join(assets, 'index.html'), 'utf8').replace(/<script[^]*<\/script>\n/, '').replace(/<link.*>/, ''),
        {url: 'https://rp.test/', runScripts: 'outside-only', pretendToBeVisual: true})
    window.addEventListener('error', event => errors.push(event.error ?? event.message))
    window.console.error = text => errors.push(text)
    window.matchMedia = () => ({matches: false, addEventListener() {}})
    window.Element.prototype.scrollIntoView = () => {}
    const calls = []
    let closed = false
    const call = createBridge({root, rpc, emit: (event, ...values) => closed || window.shell?.[event](...values)})
    // busy 为编辑器还没有回答的事件数
    let busy = 0
    let handled = 0
    window.android = {call(name, values) {
        calls.push([name, ...JSON.parse(values)])
        if (name === 'send' && calls.at(-1)[1] === 'core') ++busy
        return call(name, values)
    }}
    window.eval(fs.readFileSync(path.join(assets, 'shell.js'), 'utf8').replace("'use strict'", '').replace('function perform(items) {', '$&\n    done()\n')
        .replace(/^/, 'const done = () => window.answered()\n') + '\nObject.assign(window, {view, area, selection, offset, tell, call, actions})')
    window.answered = () => { --busy; ++handled }
    const $ = id => window.document.getElementById(id)
    const {view, area} = window
    const page = {
        window, $, errors, calls, view, area,
        close() { closed = true; call.close(); window.close() },
        // 等编辑器处理完所有事件
        quiet: async () => { await sleep(0); for (let i = 0; i < 400 && busy > 0; ++i) await sleep(5); assert(busy <= 0, '编辑器没有回答') },
        text: () => area.value,
        shown: () => $('lines').textContent && view.lines.map(line => line.element.textContent).join('\n'),
        click: async id => { (typeof id === 'string' ? $(id) : id).click(); await page.quiet() },
        do: async (what, arg = '') => { window.tell('do', {do: what, arg, top: 0}); await page.quiet() },
        key: async key => {
            const parts = key.split('+')
            window.document.activeElement.dispatchEvent(new window.KeyboardEvent('keydown', {key: parts.at(-1), ctrlKey: parts.includes('ctrl'), altKey: parts.includes('alt'), shiftKey: parts.includes('shift'), bubbles: true, cancelable: true}))
            await page.quiet()
        },
        // 像键盘一样输入
        type: async text => {
            for (const c of text) {
                area.setRangeText(c, area.selectionStart, area.selectionEnd, 'end')
                area.dispatchEvent(new window.InputEvent('input', {data: c}))
                await page.quiet()
            }
        },
        fill: async text => {
            area.value = text
            area.setSelectionRange(text.length, text.length)
            area.dispatchEvent(new window.InputEvent('input', {}))
            await page.quiet()
        },
        select: async (from, to = from) => {
            area.focus()
            area.setSelectionRange(from, to)
            window.document.dispatchEvent(new window.Event('selectionchange'))
            await page.quiet()
        },
        choose: async label => {
            assert(!$('dialog').hidden, '没有对话框：' + label)
            const button = [...$('dialog').querySelectorAll('button')].find(button => button.textContent.startsWith(label))
            assert(button, '对话框中没有 ' + label + '：' + $('dialog').textContent)
            await page.click(button)
        },
        answer: async text => {
            $('dialog').querySelector('input').value = text
            $('dialog').querySelector('form').requestSubmit()
            await page.quiet()
        },
        open: name => page.do('open', name),
        back: async () => { window.shell.notify('back'); await page.quiet() },
        file: () => $('tabs').querySelector('.current')?.dataset.arg,
        finished: () => until(() => $('prompt').hidden && $('results').textContent.includes('用时'), '程序结束'),
        color: line => [...view.lines[line].element.childNodes].filter(node => node.className).map(node => node.className + ':' + node.textContent).join(' ')
    }
    current = page
    await until(() => page.file(), '编辑器打开文件')
    await page.quiet()
    return page
}

const tests = {
    async '第一次打开'() {
        const page = await start()
        assert.equal(page.file(), 'main.rp')
        assert.match(page.text(), /^\/\/ 点右上角/)
        assert.equal(page.shown(), page.text())
        assert.equal(page.color(3), 'k:while n:0 a:→ n:3 k:print')
        assert.equal(page.$('target').textContent, '▶ main.rp')
        assert(!page.$('compile').disabled && !page.$('run').disabled)
        assert(fs.existsSync(path.join(root, '示例/demo.rp')) && fs.existsSync(path.join(root, '插件/常用工具.rp')))
    },
    async '着色'() {
        const page = await start()
        const kinds = {
            'while b<1{b↑} // 注释': 'k:while n:1 a:↑ c:// 注释', 'c=a//b': '', 'c=a //b': 'c://b', '(//) r ↑{': 'a:↑', '"a\\"b"+c': 's:"a\\"b"', 'a.if len(x)': 'f:len', '1.5e3 金额2': 'n:1.5e3'
        }
        await page.fill(Object.keys(kinds).join('\n'))
        Object.values(kinds).forEach((kind, i) => assert.equal(page.color(i), kind))
        await page.fill('a=1\nb=2\n*/ c=3')
        await page.select(0)
        await page.type('/*')
        assert.equal(page.color(1), 'c:b=2')
        assert.equal(page.color(2), 'c:*/ n:3')
        await page.fill('x=extern "cpp"{\n#include <a>\nint f(){ return "}"; }\n} print 1')
        assert.equal(page.color(1), 'k:#include <a>')
        assert.equal(page.color(2), 'k:int k:return s:"}"')
        assert.equal(page.color(3), 'k:print n:1')
    },
    async '显示与输入的文字始终相同'() {
        const page = await start()
        // 可重复的随机修改，包括跨行的字符串和注释；不等编辑器回答就继续输入
        await page.fill('')
        const pieces = ['a', '\n', '"', '/*', '*/', '//', '↑', '{', '}\n', ' ', '中文😀', '12', 'while ', '\n\n']
        let seed = 7
        const random = n => (seed = seed * 48271 % 2147483647) % n
        const same = async () => {
            await page.quiet()
            assert.equal(page.shown(), page.text())
            await page.do('comment')  // 编辑器中的内容也相同，否则这里会改变别的行
            await page.key('ctrl+z')
            const now = page.view.lines.map(line => String(line.tokens))
            const before = page.text()
            await page.fill('')
            await page.fill(before)
            assert.equal(page.text(), before)
            assert.deepEqual([...page.view.lines.map(line => String(line.tokens))], [...now])
        }
        for (let i = 0; i < 600; ++i) {
            let from = random(page.text().length + 1)
            while (/[\udc00-\udfff]/.test(page.text()[from] ?? '')) ++from
            let to = Math.min(page.text().length, from + (random(3) ? 0 : random(12)))
            while (/[\udc00-\udfff]/.test(page.text()[to] ?? '')) ++to
            page.area.setRangeText(pieces[random(pieces.length)], from, to, 'end')
            page.area.dispatchEvent(new page.window.InputEvent('input', {}))
            if (i % 60 === 59) await same()
        }
        const final = page.text()
        for (let i = 0; i < 30; ++i) await page.click('undo')
        assert.notEqual(page.text(), final)
        for (let i = 0; i < 30; ++i) await page.click('redo')
        assert.equal(page.text(), final)
        await page.do('hide')
        await sleep(700)
        await page.quiet()
        assert.equal(file('main.rp'), page.text())
        assert.deepEqual(page.errors, [])
    },
    async '缩进、撤销、包围和注释'() {
        const page = await start()
        await page.fill('')
        await page.type('while a<3{')
        await page.type('}')
        await page.select(10)
        await page.type('\n')
        assert.equal(page.text(), 'while a<3{\n    \n}')
        assert.equal(page.area.selectionStart, 15)
        await page.type('a↑\n')
        assert.equal(page.text(), 'while a<3{\n    a↑\n    \n}')
        await page.key('ctrl+z')
        assert.equal(page.text(), 'while a<3{\n    a↑\n}')
        await page.fill('ab')
        await sleep(1100)
        await page.type('cd')
        await page.click('undo')
        assert.equal(page.text(), 'ab')
        await page.click('redo')
        assert.equal(page.text(), 'abcd')
        await page.select(1, 3)
        await page.click([...page.$('symbols').children].find(button => button.textContent === '('))
        assert.equal(page.text(), 'a(bc)d')
        await page.fill('a\n  b\n\nc')
        await page.select(0, 5)
        await page.key('ctrl+/')
        assert.equal(page.text(), '// a\n  // b\n\nc')
        await page.do('comment')
        assert.equal(page.text(), 'a\n  b\n\nc')
        await page.key('tab')
        assert.equal(page.text(), '    a\n      b\n\nc')
        await page.key('shift+tab')
        assert.equal(page.text(), 'a\n  b\n\nc')
    },
    async '输入法组字和表情符号'() {
        const page = await start()
        await page.fill('  a')
        page.area.setRangeText('\n', 3, 3, 'end')
        page.area.dispatchEvent(new page.window.InputEvent('input', {isComposing: true}))
        await page.quiet()
        assert.equal(page.text(), '  a\n')
        await page.fill('"😀😀" b')
        await page.select(page.text().length)
        await page.key('tab')
        assert.equal(page.text(), '"😀😀" b    ')
        assert.equal(page.area.selectionStart, page.text().length)
    },
    async '查找和替换'() {
        const page = await start()
        const {$} = page
        await page.fill('aXa\nxa')
        await page.select(0)
        await page.do('find')
        $('needle').value = 'x'
        $('needle').dispatchEvent(new page.window.Event('input', {bubbles: true}))
        await page.quiet()
        assert.equal($('found').textContent, '1/2')
        assert.equal($('lines').querySelectorAll('.m').length, 2)
        await page.key('enter')
        assert.equal($('found').textContent, '1/2')  // 键名区分大小写，enter 不是 Enter
        $('needle').dispatchEvent(new page.window.KeyboardEvent('keydown', {key: 'Enter', bubbles: true}))
        await page.quiet()
        assert.deepEqual([page.area.selectionStart, page.area.selectionEnd, $('found').textContent], [4, 5, '2/2'])
        await page.do('next')
        assert.equal(page.area.selectionStart, 1)
        await page.do('previous')
        assert.equal(page.area.selectionStart, 4)
        await page.do('replacement', 'xx')
        await page.do('replace')
        assert.equal(page.text(), 'aXa\nxxa')
        await page.do('replaceall')
        assert.equal(page.text(), 'axxa\nxxxxa')
        await page.do('unfind')
        assert.equal($('lines').querySelectorAll('.m').length, 0)
    },
    async '补全'() {
        const page = await start()
        const {$} = page
        const offered = () => [...$('suggestions').children].map(button => button.textContent)
        await until(() => page.calls.some(call => call[1] === 'core' && String(call[2]).includes('"functions"')), '标准库的函数')
        await page.quiet()
        await page.fill('')
        await page.type('x=rou')
        assert(offered().includes('round(x)'))
        await page.click($('suggestions').children[offered().indexOf('round(x)')])
        assert.equal(page.text(), 'x=round(')
        assert($('suggestions').hidden)
        await page.fill('金额合计=1\n')
        await page.type('金')
        await page.click($('suggestions').firstChild)
        assert.equal(page.text(), '金额合计=1\n金额合计')
        await page.fill('"')
        await page.type('rou')
        assert.deepEqual(offered(), [])
        // 其他文件中的函数
        put('补/甲.rp', '↑ 加一 x ↓,r ↑{r=x+1}')
        put('补/乙.rp', 'import 甲\n')
        await page.open('补/乙.rp')
        await page.select(page.text().length)
        await page.type('甲.加')
        assert.deepEqual(offered(), ['加一(x)'])
        await page.click($('suggestions').firstChild)
        await page.type('1)')
        await page.select(page.text().length - 4)
        await page.key('f12')
        assert.equal(page.file(), '补/甲.rp')
    },
    async '自动保存、检查和跳到错误'() {
        const page = await start()
        const {$} = page
        await page.fill('')
        await page.type('a=1\nprint )')
        await until(() => !$('problem').hidden, '语法错误')
        assert.equal(file('main.rp'), 'a=1\nprint )')
        assert.match($('problem').textContent, /^第 2 行：/)
        assert(page.view.lines[1].element.classList.contains('wrong'))
        await page.select(0)
        await page.click('problem')
        assert.equal(page.area.selectionStart, 10)
        page.area.setRangeText('a', 10, 11, 'end')
        page.area.dispatchEvent(new page.window.InputEvent('input', {}))
        await page.quiet()
        assert($('problem').hidden)
        await sleep(900)
        assert($('problem').hidden)
        assert.deepEqual(page.errors, [])
    },
    async '运行、输入、停止'() {
        const page = await start()
        const {$} = page
        await page.fill('x=input("名字：") print "你好 "+x y=input() print y')
        await page.click('run')
        assert.equal(file('main.rp'), page.text())
        await until(() => $('output').textContent === '名字：', '提示')
        assert(!$('prompt').hidden)
        $('input').value = '世界'
        $('prompt').requestSubmit()
        await until(() => $('output').textContent.includes('你好 世界'), '输出')
        assert.equal($('input').value, '')
        await page.do('end')
        await page.finished()
        assert.equal($('output').textContent, '名字：世界\n你好 世界\nnone\n')
        assert.match($('results').textContent, /^程序结束，用时/)
        await page.fill('while 1{print 1}')
        await page.do('hide')
        await page.click('run')
        await until(() => $('output').textContent.length > 1000, '大量输出')
        await page.click('again')
        await until(() => $('results').textContent.includes('已停止'), '停止')
        assert($('output').textContent.length < 300000)
        assert.equal($('again').textContent, '▶')
    },
    async '切换文件后运行的是正在编辑的文件'() {
        const page = await start()
        const {$} = page
        await page.click('run')
        await until(() => $('output').textContent === '你的名字：', '主程序等待输入')
        // main.rp 还在等输入，这时切换到词频统计
        await page.do('hide')
        await page.open('示例/词频统计.rp')
        assert.equal($('target').textContent, '▶ 词频统计.rp')
        await page.click('run')
        await page.finished()
        assert.match($('output').textContent, /the/)
        assert(!$('output').textContent.includes('名字'))
        assert.equal($('state').textContent, '示例/词频统计.rp')
        assert.match($('results').textContent, /程序结束/)
        // 重新运行的也是它
        await page.click('again')
        await page.finished()
        assert.match($('output').textContent, /the/)
    },
    async '标签'() {
        const page = await start()
        await page.open('示例/demo.rp')
        await page.open('示例/几何.rp')
        const tabs = () => [...page.$('tabs').querySelectorAll('[data-do=tab]')].map(tab => tab.textContent)
        assert.deepEqual(tabs(), ['main.rp', 'demo.rp', '几何.rp'])
        await page.type('// 改\n')
        await page.do('tab', '示例/demo.rp')
        assert.equal(page.file(), '示例/demo.rp')
        await page.do('tab', '示例/几何.rp')
        while (!page.$('undo').disabled) await page.click('undo')  // 各个文件有自己的历史
        assert.equal(page.text(), fs.readFileSync(path.join(assets, '../../Example/几何.rp'), 'utf8'))
        await page.do('close', '示例/几何.rp')
        assert.deepEqual(tabs(), ['main.rp', 'demo.rp'])
        await page.do('close', '示例/demo.rp')
        await page.do('close', 'main.rp')
        assert.deepEqual(tabs(), ['main.rp'])
    },
    async '多个文件一起编译和运行'() {
        const page = await start()
        const {$} = page
        put('算/主.rp', 'print 加倍.做(4)+常数.值\n')
        put('算/加倍.rp', '↑ 做 x ↓,r ↑{r=x*2}\n')
        put('算/常数.rp', '↑ 值=1\n')
        put('算/另一个.rp', 'print "另一个"\n')
        await page.open('算/主.rp')
        await page.click('target')
        await page.choose('把所在目录设为项目')
        assert.deepEqual(JSON.parse(file('算/项目.json')), {main: '主.rp', files: ['加倍.rp', '常数.rp']})
        assert.equal($('target').textContent, '▶ 主.rp（项目，3 个文件）')
        await page.click('run')
        await page.finished()
        assert.equal($('output').textContent, '9\n')
        // 正在编辑别的文件时也运行主文件，出错时跳到那个文件
        await page.do('hide')
        await page.open('算/加倍.rp')
        assert.equal($('target').textContent, '▶ 主.rp（项目，3 个文件）')
        await page.fill('\n↑ 做 x ↓,r ↑{r=error("坏了")}\n')
        await page.do('tab', '算/主.rp')
        await page.click('run')
        await page.finished()
        await page.click($('results').querySelector('button'))
        assert.equal(page.file(), '算/加倍.rp')
        assert.equal(page.window.selection()[0], 1)
        assert($('console').hidden && !$('problem').hidden)
        // 语法错误在别的文件中也能看到
        await page.fill('↑ 做 x ↓,r ↑{r=)}\n')
        await page.do('tab', '算/主.rp')
        await until(() => /^加倍.rp 第 1 行/.test($('problem').textContent) && !$('problem').hidden, '另一个文件的错误')
        await page.click('problem')
        assert.equal(page.file(), '算/加倍.rp')
        await page.fill('↑ 做 x ↓,r ↑{r=x*3}\n')
        // 不属于项目的文件单独运行
        await page.open('算/另一个.rp')
        assert.equal($('target').textContent, '▶ 另一个.rp')
        await page.click('run')
        await page.finished()
        assert.equal($('output').textContent, '另一个\n')
        // 选择文件、换主文件
        await page.open('算/主.rp')
        await page.click('target')
        await page.choose('选择一起编译的文件')
        await page.choose('☑ 常数.rp')
        assert.deepEqual(JSON.parse(file('算/项目.json')).files, ['加倍.rp'])
        await page.choose('☐ 常数.rp')
        await page.choose('完成')
        // 编译按钮：得到能在本机运行的动态库
        await page.click('compile')
        await until(() => !$('dialog').hidden && $('dialog').textContent.includes('已编译为'), '编译')
        assert.deepEqual([...fs.readFileSync(path.join(root, '算/主.so')).subarray(0, 4)], [0x7f, 0x45, 0x4c, 0x46])
        await page.choose('完成')
        // 新建的文件加入项目
        await page.do('files')
        await page.do('newfile')
        await page.answer('新')
        assert.deepEqual(JSON.parse(file('算/项目.json')).files, ['加倍.rp', '常数.rp', '新.rp'])
        await page.click('target')
        await page.choose('取消项目')
        assert(!fs.existsSync(path.join(root, '算/项目.json')))
        assert.equal($('target').textContent, '▶ 新.rp')
        assert.deepEqual(page.errors, [])
    },
    async '模块中的错误跳到模块'() {
        const page = await start()
        const {$} = page
        put('目录/甲.rp', '\n↑ f r ↑{r=error("坏了")}')
        put('目录/乙.rp', 'import 甲 print 甲.f()')
        await page.open('目录/乙.rp')
        await page.click('run')
        await page.finished()
        const button = $('results').querySelector('button')
        assert.match(button.textContent, /跳到 甲\.rp 第 2 行/)
        await page.click(button)
        assert.equal(page.file(), '目录/甲.rp')
        assert.equal(page.window.selection()[0], 1)
    },
    async '显示程序画出的图像'() {
        const page = await start()
        await page.open('示例/图像.rp')
        await page.click('run')
        await page.finished()
        const image = page.$('results').querySelector('img')
        assert.match(image.src, /^data:image\/png;base64,iVBOR/)
        assert(!page.$('results').textContent.includes('demo.rp'))  // 只列出这次写的
    },
    async '打开工作簿和其他不是文本的文件'() {
        const page = await start()
        const {$} = page
        await page.open('示例/工作簿.rp')
        await page.click('run')
        await page.finished()
        await page.click([...$('results').querySelectorAll('button')].find(button => button.textContent.includes('成绩.xlsx')))
        await page.choose('打开')
        assert(!$('viewer').hidden)
        const cells = row => [...row.children].map(cell => cell.textContent)
        const rows = [...$('page').querySelector('table').querySelectorAll('tr')].map(cells)
        assert.deepEqual(rows[0], ['', 'A', 'B', 'C', 'D', 'E'])
        assert.deepEqual(rows[2].slice(0, 4), ['2', '小明', '91', '85'])
        assert.equal($('page').querySelectorAll('h3')[1].textContent, '平均')
        assert.equal(page.file(), '示例/工作簿.rp')
        fs.writeFileSync(path.join(root, '数据.bin'), Buffer.from([0, 65, 255, 60]))
        await page.open('数据.bin')
        assert.match($('page').textContent, /共 4 字节/)
        assert.match($('page').querySelector('pre').textContent, /^0000 {2}00 41 ff 3c .*\.A\.<$/)
        // 名为 xlsx 而不是工作簿
        fs.writeFileSync(path.join(root, '坏.xlsx'), Buffer.from([255, 65]))
        await page.open('坏.xlsx')
        assert.match($('page').textContent, /不能显示为表格/)
        assert.deepEqual(page.errors, [])
    },
    async '文件'() {
        const page = await start()
        const {$} = page
        await page.do('files')
        assert(!$('drawer').hidden)
        await page.do('newfile')
        await page.answer('../x')
        assert.equal(page.file(), 'main.rp')
        await page.do('newfile')
        await page.answer('新的')
        assert.equal(page.file(), '新的.rp')
        await page.type('a=1')
        await page.do('files')
        const row = [...$('list').children].find(row => row.textContent.startsWith('新的.rp'))
        await page.click(row.lastChild)
        await page.choose('改名')
        await page.answer('main.rp')
        assert.match($('toast').textContent, /已经存在/)
        await page.do('item', '新的.rp')
        await page.choose('改名')
        await page.answer('改过.rp')
        assert.equal(page.file(), '改过.rp')
        assert.equal(file('改过.rp'), 'a=1')
        await page.do('files')
        await page.do('item', '改过.rp')
        await page.choose('删除')
        await page.choose('删除')
        assert(!fs.existsSync(path.join(root, '改过.rp')))
        assert.equal(page.file(), 'main.rp')
        await page.do('newdirectory')
        await page.answer('子 目录')
        assert(fs.statSync(path.join(root, '子 目录')).isDirectory())
        await sleep(700)
        assert(!fs.existsSync(path.join(root, '改过.rp')))
        await page.back()
        assert($('drawer').hidden)
        await page.back()
        assert.equal(page.calls.at(-1)[0], 'background')
        // 对话框和抽屉外面点一下就关闭，点里面不会
        await page.do('files')
        await page.click($('drawer').firstElementChild)
        assert(!$('drawer').hidden)
        await page.click('drawer')
        assert($('drawer').hidden)
        assert.deepEqual(page.errors, [])
    },
    async '重新打开时恢复文件和光标'() {
        const page = await start()
        await page.open('示例/demo.rp')
        await page.select(20)
        page.window.shell.notify('save')
        await page.quiet()
        const again = await start()
        assert.equal(again.file(), '示例/demo.rp')
        assert.equal(again.area.selectionStart, 20)
        fs.rmSync(path.join(root, '示例/demo.rp'))
        put('.rp/设置.json', JSON.stringify({file: '没有.rp', tabs: ['没有.rp']}))
        assert.equal((await start()).file(), 'main.rp')
        put('.rp/设置.json', '坏的')
        assert.equal((await start()).file(), 'main.rp')
    },
    async '编辑器意外结束时不丢失内容'() {
        const page = await start()
        await page.fill('没有保存')
        page.window.call('stop', 'core')
        await until(() => file('main.rp') === '没有保存', '恢复')
        await until(() => page.text() === '没有保存' && page.view.version === 0, '重新显示')
        assert(!fs.existsSync(path.join(root, '.rp/未保存.txt')))
    },
    async '文档'() {
        const page = await start()
        const {$} = page
        await page.do('commands')
        await page.choose('语言特性')
        await until(() => $('page').querySelectorAll('h2').length >= 15, '整篇文档')
        await sleep(300)
        await page.quiet()
        assert($('page').querySelectorAll('table').length > 5)
        assert(!/```/.test($('page').textContent))
        await page.click([...$('page').querySelectorAll('a')].find(link => link.dataset.arg === '箭头组合.md'))
        assert.equal($('title').textContent, '箭头组合')
        await page.quiet()
        const back = $('page').querySelector('a[data-arg*="#"]')
        await page.click(back)
        assert.equal($('title').textContent, '语言特性')
        await until(() => page.window.document.getElementById(back.dataset.arg.split('#')[1]), '所指的一节')
        await page.click($('page').querySelector('.try'))
        await page.finished()
        assert.equal(page.file(), '试一试.rp')
        assert.match($('results').textContent, /程序结束/)
        assert.deepEqual(page.errors, [])
    },
    async '设置和代码折行'() {
        const page = await start()
        const {$} = page
        assert($('editor').classList.contains('wrap') && page.area.wrap === 'soft')
        // 折行和缩进归到设置里，⋮ 的清单中不再有
        await page.do('commands')
        assert(!/代码折行|增加缩进|减少缩进/.test($('dialog').textContent))
        await page.choose('设置')
        assert(/代码折行.*增加缩进.*减少缩进/.test($('dialog').textContent))
        await page.choose('代码折行：开')
        assert(!$('editor').classList.contains('wrap') && page.area.wrap === 'off')
        await page.choose('代码折行：关')
        assert($('editor').classList.contains('wrap'))
        await page.choose('颜色')
        await page.choose('颜色：浅色')
        assert(page.window.document.documentElement.classList.contains('dark'))
        // 编译的优化程度和输出种类也在设置里
        assert(/优化程度：-O1/.test($('dialog').textContent) && /编译为：动态库/.test($('dialog').textContent))
        await page.choose('优化程度')
        assert(/优化程度：-O2/.test($('dialog').textContent))
        await page.choose('编译为')
        assert(/编译为：LLVM IR/.test($('dialog').textContent))
        await page.choose('编译为')
        assert(/编译为：动态库/.test($('dialog').textContent))
        await page.choose('完成')
        assert($('dialog').hidden)
        const again = await start()
        assert(again.window.document.documentElement.classList.contains('dark'))
    },
    async '插件'() {
        const page = await start()
        const {$} = page
        const enable = async name => {
            await page.do('plugins')
            await page.choose('☐ ' + name)
            await page.choose('完成')
        }
        const ready = name => until(() => page.calls.some(call => call[1] === 'core' && String(call[2]).includes('plugin:' + name) && String(call[2]).includes('title')), name)
        await enable('常用工具')
        await ready('常用工具')
        await page.quiet()
        await page.fill('b\nabc')
        await page.select(2, 4)
        await page.do('commands')
        await page.choose('◆ 大写所选文字')
        await until(() => page.text() === 'b\nABc', '命令')
        await page.click('undo')
        assert.equal(page.text(), 'b\nabc')
        await page.select(0)
        await page.do('commands')
        await page.choose('◆ 排序各行')
        await until(() => page.text() === 'abc\nb', '排序')
        await page.fill('')
        await page.key('alt+d')
        await until(() => /^\d{4}-\d\d-\d\d$/.test(page.text()), '快捷键')
        await page.fill('')
        await page.type('fo')
        await page.click([...$('suggestions').children].find(button => button.textContent === '✂ for'))
        assert.equal(page.text(), 'while i:0→{\n    \n}')
        assert.equal(page.area.selectionStart, 10)
        // 给其他文件着色
        await enable('其他文件着色')
        await ready('其他文件着色')
        put('a.md', '# 标题\n一 12 "x"\n```\n代码\n```\n')
        await page.open('a.md')
        await until(() => page.color(0) === 'k:# 标题', '着色')
        assert.equal(page.color(1), 'n:12 s:"x"')
        assert.equal(page.color(3), 'n:代码')
        // 主题
        await enable('护眼主题')
        await until(() => page.window.document.documentElement.style.getPropertyValue('--back') === '#f5efdc', '主题')
        await page.do('plugins')
        await page.choose('☑ 护眼主题')
        assert.equal(page.window.document.documentElement.style.getPropertyValue('--back'), '')
        await page.choose('完成')
        // 自己写一个，保存后生效；出错时说明原因
        await page.do('newplugin')
        await page.answer('我的')
        assert.equal(page.file(), '插件/我的.rp')
        await ready('我的')
        await page.fill(page.text().replace('"你好 "+selection', '"再见"').replace('commands=', 'check lines ↓,r ↑{r=[] if len(lines)>2{r=[{"line":2,"text":"太长"}]}} commands='))
        await page.do('files')
        await page.do('undrawer')
        await sleep(300)
        await page.quiet()
        await page.do('open', 'main.rp')
        await page.fill('')
        // 重新编译后的插件要过一会儿才能重新注册命令；菜单是打开时生成的，等到了就重新打开一次
        for (let i = 0; i < 40 && !$('dialog').textContent.includes('◆ 在光标处写一句话'); ++i) {
            await page.do('commands')
            await sleep(500)
        }
        assert($('dialog').textContent.includes('◆ 在光标处写一句话'), '新插件的命令一直没有出现')
        await page.choose('◆ 在光标处写一句话')
        await until(() => page.text() === '再见', '新的内容')
        await page.fill('a=1\nb=1\nc=1')
        await until(() => $('problem').textContent === '第 2 行：太长' && !$('problem').hidden, '插件的检查')
        await page.open('插件/我的.rp')
        await page.fill('struct 坏{\n')
        await until(() => /插件 我的.rp 第 \d 行/.test($('toast').textContent), '插件的错误')
        assert.deepEqual(page.errors, [])
    }
}

let failed = 0
for (const [name, test] of Object.entries(tests)) {
    if (only && !name.includes(only)) continue
    root = fs.mkdtempSync(path.join(os.tmpdir(), 'rp-ui-'))
    try {
        await test()
        console.log('通过 ' + name)
    } catch (error) {
        ++failed
        console.log(`失败 ${name}\n${error.stack}\n${current?.errors.join('\n') ?? ''}\n提示：${current?.$('toast').textContent}`)
    }
    current?.close()
    current = null
    await sleep(50)
    fs.rmSync(root, {recursive: true, force: true})
}
process.exit(failed ? 1 : 0)
