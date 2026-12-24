// 用 jsdom 操作界面，执行真正的 rpc：npm install --no-save jsdom && node Android/Tests/ui.mjs <rpc>
import assert from 'node:assert/strict'
import fs from 'node:fs'
import {createRequire} from 'node:module'
import os from 'node:os'
import path from 'node:path'
import {assets, createBridge} from './bridge.mjs'

const {JSDOM} = createRequire(path.join(process.env.JSDOM ?? process.cwd(), 'x.js'))('jsdom')
const rpc = path.resolve(process.argv[2] ?? 'Build/bin/rpc')
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'rp-ui-'))
const file = name => fs.readFileSync(path.join(root, name), 'utf8')
const sleep = time => new Promise(resolve => setTimeout(resolve, time))
async function until(condition, what) {
    for (let i = 0; i < 200; ++i, await sleep(50)) if (condition()) return
    throw new Error('等不到：' + what)
}

let previous = null

// 打开界面；storage 为上次保存的设置
function start(storage = {}) {
    previous?.close()  // 不让前一个页面的自动保存影响这一个
    const errors = []
    const {window} = new JSDOM(fs.readFileSync(path.join(assets, 'index.html'), 'utf8').replace(/<script[^]*<\/script>\n/, '').replace(/<link.*>/, ''),
        {url: 'https://rp.test/', runScripts: 'outside-only', pretendToBeVisual: true})
    previous = window
    window.addEventListener('error', event => errors.push(event.error ?? event.message))
    window.matchMedia = () => ({matches: false, addEventListener() {}})
    window.Element.prototype.scrollIntoView = () => {}
    for (const [key, value] of Object.entries(storage)) window.localStorage.setItem(key, value)
    const call = createBridge({root, rpc, emit: (event, ...values) => window.ide?.[event](...values)})
    window.android = {call(name, values) { calls.push(name); return call(name, values) }}
    const calls = []
    const sources = ['highlight.js', 'editor.js', 'markdown.js', 'ide.js'].map(name => fs.readFileSync(path.join(assets, name), 'utf8').replace("'use strict'", ''))
    window.eval(sources.join('\n') + '\nObject.assign(window, {editor, Highlight, Editor, Markdown, settings, open, library})')
    const $ = id => window.document.getElementById(id)
    const {editor, settings, open, library} = window
    return {window, $, errors, calls, editor, settings, open, library, click: id => $(id).click(),
        choose: async label => {
            const button = [...$('dialog').querySelectorAll('button')].find(button => button.textContent.startsWith(label))
            assert(button, '对话框中没有 ' + label)
            button.click()
            await sleep(0)
        },
        answer: async text => {
            $('dialog').querySelector('input').value = text
            $('dialog').querySelector('form').requestSubmit()
            await sleep(0)
        }}
}

// 像键盘一样输入
function type(page, text) {
    const {area} = page.editor
    for (const c of text) {
        area.setRangeText(c, area.selectionStart, area.selectionEnd, 'end')
        area.dispatchEvent(new page.window.InputEvent('input', {data: c}))
    }
}

const tests = {
    '着色的规则与词法分析一致'() {
        const {Highlight} = start().window
        const kinds = (text, state = 0) => Highlight.line(text, state).tokens.filter(token => token[0]).map(token => token.join(':')).join(' ')
        assert.equal(kinds('while b<1{b↑} // 注释'), 'k:while n:1 a:↑ c:// 注释')
        assert.equal(kinds('c=a//b'), '')
        assert.equal(kinds('c=a //b'), 'c://b')
        assert.equal(kinds('c=a// b'), 'c:// b')
        assert.equal(kinds('(//) r ↑{'), 'a:↑')
        assert.equal(kinds('"a\\"b"+c'), 's:"a\\"b"')
        assert.equal(kinds('a.if len(x)'), 'f:len')
        assert.equal(kinds('1.5e3 金额2'), 'n:1.5e3')
        assert.equal(Highlight.line('x="一行', 0).state, 1)
        assert.equal(Highlight.line('a /* b', 0).state, 2)
        assert.equal(Highlight.line('x=extern "cpp"{ if (a) {', 0).state, 5)
        assert.equal(Highlight.line("// }", 5).state, 5)
        assert.equal(Highlight.line("'{' /* }", 5).state, 6)
        assert.equal(kinds('} */ int b="}"; } } print 1', 6), 'c:} */ k:int s:"}" k:print n:1')
        assert.equal(kinds('b */ 1', 2), 'c:b */ n:1')
    },
    '显示与输入的文字始终相同'() {
        const page = start()
        const {editor} = page
        const same = () => {
            assert.equal(editor.shown.map(line => line.element.textContent).join('\n'), editor.text)
            assert(editor.lines.children.length === editor.shown.length && editor.shown.every((line, i) => line.element === editor.lines.children[i]))
            const colors = editor.lines.innerHTML.replace(/ class="(current)?"/g, '')
            editor.shown.forEach(line => line.element.remove())
            editor.shown = []
            editor.render()
            assert.equal(editor.lines.innerHTML.replace(/ class="(current)?"/g, ''), colors)
        }
        editor.load('')
        // 可重复的随机修改，包括跨行的字符串和注释
        const pieces = ['a', '\n', '"', '/*', '*/', '//', '↑', '{', '}\n', ' ', '中文', '12', 'while ', '\n\n']
        let seed = 7
        const random = n => (seed = seed * 48271 % 2147483647) % n
        for (let i = 0; i < 1500; ++i) {
            const begin = random(editor.text.length + 1)
            const end = Math.min(editor.text.length, begin + (random(3) ? 0 : random(12)))
            editor.replaceRange(begin, end, pieces[random(pieces.length)])
            if (i % 10 === 0) same()
        }
        same()
        const final = editor.text
        for (let i = 0; i < 40; ++i) editor.undo()
        assert.notEqual(editor.text, final)
        for (let i = 0; i < 40; ++i) editor.redo()
        assert.equal(editor.text, final)
        same()
    },
    '缩进、撤销、包围和注释'() {
        const page = start()
        const {editor} = page
        editor.load('')
        type(page, 'while a<3{')
        type(page, '}')
        editor.select(10)
        type(page, '\n')
        assert.equal(editor.text, 'while a<3{\n    \n}')
        assert.equal(editor.start, 15)
        type(page, 'a↑\n')
        assert.equal(editor.text, 'while a<3{\n    a↑\n    \n}')
        editor.load('ab')
        editor.select(2)
        type(page, 'cd')
        editor.undo()
        assert.equal(editor.text, 'ab')
        editor.redo()
        assert.equal(editor.text, 'abcd')
        editor.select(1, 3)
        editor.insert('(')
        assert.equal(editor.text, 'a(bc)d')
        editor.load('a\n  b\n\nc')
        editor.select(0, 5)
        editor.comment()
        assert.equal(editor.text, '// a\n  // b\n\nc')
        editor.select(0, 9)
        editor.comment()
        assert.equal(editor.text, 'a\n  b\n\nc')
        editor.select(0, 4)
        editor.indent()
        assert.equal(editor.text, '    a\n      b\n\nc')
        editor.indent(true)
        assert.equal(editor.text, 'a\n  b\n\nc')
    },
    '输入法组字时不加入缩进'() {
        const page = start()
        const {area} = page.editor
        page.editor.load('  a')
        area.setSelectionRange(3, 3)
        area.setRangeText('\n', 3, 3, 'end')
        area.dispatchEvent(new page.window.InputEvent('input', {isComposing: true}))
        assert.equal(page.editor.text, '  a\n')
    },
    '查找和替换'() {
        const page = start()
        const {editor, $} = page
        editor.load('aXa\nxa')
        $('needle').value = 'x'
        $('needle').oninput()
        assert.equal($('found').textContent, '1/2')
        assert.equal(editor.lines.querySelectorAll('.m').length, 2)
        page.click('next')
        assert.deepEqual([editor.start, editor.end, $('found').textContent], [4, 5, '2/2'])
        page.click('next')
        assert.equal(editor.start, 1)
        page.click('previous')
        assert.equal(editor.start, 4)
        $('replacement').value = 'xx'
        page.click('replace')
        assert.equal(editor.text, 'aXa\nxxa')
        page.click('replaceall')
        assert.equal(editor.text, 'axxa\nxxxxa')
        page.click('unfind')
        assert.equal(editor.lines.querySelectorAll('.m').length, 0)
    },
    '补全'() {
        const page = start()
        const {editor, $} = page
        assert.equal(page.library.get('round'), 'round(x)')
        assert.equal(page.library.get('fetch'), 'fetch(url)')
        assert(!page.library.has('_in'))
        editor.load('')
        type(page, 'x=rou')
        const button = [...$('suggestions').children].find(button => button.textContent === 'round(x)')
        button.click()
        assert.equal(editor.text, 'x=round(')
        assert($('suggestions').hidden)
        editor.load('金额合计=1\n')
        editor.select(editor.text.length)
        type(page, '金')
        $('suggestions').firstChild.click()
        assert.equal(editor.text, '金额合计=1\n金额合计')
    },
    async '自动保存、检查和跳到错误'() {
        const page = start()
        const {editor, $} = page
        page.open('main.rp')
        editor.load('')
        type(page, 'a=1\nprint )')
        await until(() => !$('problem').hidden, '语法错误')
        assert.equal(file('main.rp'), 'a=1\nprint )')
        assert.match($('problem').textContent, /^第 2 行：/)
        assert(editor.shown[1].element.classList.contains('wrong'))
        $('problem').click()
        assert.equal(editor.start, 10)
        editor.replaceRange(10, 11, 'a')
        assert($('problem').hidden)
        await sleep(900)
        assert($('problem').hidden)
        assert.deepEqual(page.errors, [])
    },
    async '运行、输入、停止'() {
        const page = start()
        const {editor, $} = page
        page.open('main.rp')
        editor.replaceRange(0, editor.text.length, 'x=input("名字：") print "你好 "+x y=input() print y')
        page.click('run')
        assert.equal(file('main.rp'), editor.text)
        await until(() => $('output').textContent === '名字：', '提示')
        assert(!$('prompt').hidden)
        $('input').value = '世界'
        $('prompt').requestSubmit()
        await until(() => $('output').textContent.includes('你好 世界'), '输出')
        page.click('end')
        await until(() => $('prompt').hidden, '结束')
        assert.equal($('output').textContent, '名字：世界\n你好 世界\nnone\n')
        assert.match($('results').textContent, /程序结束，用时/)
        editor.replaceRange(0, editor.text.length, 'while 1{print 1}')
        page.click('hide')
        page.click('run')
        await until(() => $('output').textContent.length > 1000, '大量输出')
        page.click('again')
        await until(() => $('results').textContent.includes('已停止'), '停止')
        assert($('output').textContent.length < 300000)
        assert.equal($('again').textContent, '▶')
    },
    async '模块中的错误跳到模块'() {
        const page = start()
        const {editor, $} = page
        fs.mkdirSync(path.join(root, '目录'))
        fs.writeFileSync(path.join(root, '目录/甲.rp'), '\n↑ f r ↑{r=error("坏了")}')
        fs.writeFileSync(path.join(root, '目录/乙.rp'), 'import 甲 print 甲.f()')
        page.open('目录/乙.rp')
        page.click('run')
        await until(() => $('prompt').hidden, '结束')
        const button = $('results').querySelector('button')
        assert.match(button.textContent, /跳到 甲\.rp 第 2 行/)
        button.click()
        assert.equal(page.settings.file, '目录/甲.rp')
        assert.equal(editor.lineAt(editor.start), 2)
        assert($('console').hidden)
        assert(!$('problem').hidden)
    },
    async '显示程序画出的图像'() {
        const page = start()
        page.open('示例/图像.rp')
        page.click('run')
        await until(() => page.$('prompt').hidden, '结束')
        assert.match(page.$('results').querySelector('img').src, /^data:image\/png;base64,iVBOR/)
        assert.match(page.$('results').textContent, /写入了 图像\.png/)
    },
    async '管理文件'() {
        const page = start()
        const {$} = page
        page.open('main.rp')
        page.click('files')
        const names = () => [...$('list').querySelectorAll('.open')].map(button => button.textContent)
        assert(names().includes('main.rp') && names()[0].startsWith('📁'))
        page.click('newfile')
        await page.answer('测试')
        assert.equal(page.settings.file, '测试.rp')
        type(page, 'print 5')
        page.click('name')
        await page.answer('改过.rp')
        assert.equal(page.settings.file, '改过.rp')
        assert.equal(file('改过.rp'), 'print 5')
        assert(!fs.existsSync(path.join(root, '测试.rp')))
        assert.equal(page.editor.start, 7)
        page.click('name')
        await page.answer('main.rp')
        assert.match($('toast').textContent, /已经存在/)
        page.click('name')
        await page.answer('../x')
        assert.equal(page.settings.file, '改过.rp')
        page.click('files')
        const row = [...$('list').children].find(row => row.textContent.startsWith('改过.rp'))
        row.lastChild.click()
        await page.choose('删除')
        await sleep(0)
        await page.choose('删除')
        await sleep(0)
        assert(!fs.existsSync(path.join(root, '改过.rp')))
        assert.equal(page.settings.file, 'main.rp')
        await sleep(800)
        assert(!fs.existsSync(path.join(root, '改过.rp')))
        page.window.ide.back()
        assert($('drawer').hidden)
        assert.equal(page.window.ide.back(), false)
    },
    '重新打开时恢复文件和光标'() {
        const page = start()
        page.open('示例/demo.rp')
        page.editor.select(20)
        page.window.ide.save()
        const again = start({settings: page.window.localStorage.getItem('settings')})
        assert.equal(again.settings.file, '示例/demo.rp')
        assert.equal(again.editor.start, 20)
        const lost = start({settings: JSON.stringify({file: '没有.rp', directory: '没有'})})
        assert.equal(lost.settings.file, 'main.rp')
    },
    async '文档'() {
        const page = start()
        const {$} = page
        page.click('more')
        await page.choose('语言特性')
        assert($('page').querySelectorAll('h2').length >= 15)
        assert($('page').querySelectorAll('table').length > 5)
        assert(!/```/.test($('page').textContent))
        const link = [...$('page').querySelectorAll('a')].find(link => link.getAttribute('href') === '箭头组合.md')
        link.click()
        assert.equal($('title').textContent, '箭头组合')
        const back = $('page').querySelector('a[href*="#"]')
        back.click()
        assert.equal($('title').textContent, '语言特性')
        assert(page.window.document.getElementById(decodeURIComponent(back.getAttribute('href')).split('#')[1]))
        $('page').querySelector('.try').click()
        await until(() => $('prompt').hidden, '结束')
        assert.equal(page.settings.file, '试一试.rp')
        assert.match($('results').textContent, /程序结束/)
        assert.deepEqual(page.errors, [])
    },
    async '设置'() {
        const page = start()
        page.click('more')
        await page.choose('设置')
        await sleep(0)
        await page.choose('自动换行')
        assert(page.$('editor').classList.contains('wrap'))
        assert.equal(page.editor.area.wrap, 'soft')
        await page.choose('颜色')
        await page.choose('颜色：浅色')
        assert(page.window.document.documentElement.classList.contains('dark'))
        await page.choose('完成')
        assert(page.$('dialog').hidden)
    }
}

let failed = 0
for (const [name, test] of Object.entries(tests)) {
    try {
        await test()
        console.log('通过 ' + name)
    } catch (error) {
        ++failed
        console.log(`失败 ${name}\n${error.stack}`)
    }
}
fs.rmSync(root, {recursive: true})
process.exit(failed ? 1 : 0)
