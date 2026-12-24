'use strict'

const $ = id => document.getElementById(id)

// 请求应用做一件事，见 MainActivity.call
function call(name, ...values) {
    const result = JSON.parse(window.android.call(name, JSON.stringify(values)))
    if ('error' in result) throw new Error(result.error)
    return result.value
}

// 出错时提示，返回是否成功
function attempt(action) {
    try {
        action()
        return true
    } catch (error) {
        toast(error.message)
        return false
    }
}

function toast(text) {
    $('toast').textContent = text
    $('toast').hidden = false
    clearTimeout(toast.timer)
    toast.timer = setTimeout(() => $('toast').hidden = true, 3000)
}

// ---- 设置，保存在网页的存储中 ----

const settings = Object.assign({file: '', directory: '', positions: {}, size: 15, wrap: false, theme: 'auto', check: true},
    JSON.parse(localStorage.getItem('settings') || '{}'))
const remember = () => localStorage.setItem('settings', JSON.stringify(settings))
const darkness = matchMedia('(prefers-color-scheme: dark)')

function applySettings() {
    const dark = settings.theme === 'dark' || (settings.theme === 'auto' && darkness.matches)
    document.documentElement.classList.toggle('dark', dark)
    document.documentElement.style.setProperty('--size', settings.size + 'px')
    $('editor').classList.toggle('wrap', settings.wrap)
    editor.area.wrap = settings.wrap ? 'soft' : 'off'
    call('theme', dark, dark ? '#262a31' : '#f3f5f8')
    remember()
}
darkness.addEventListener('change', () => applySettings())

// ---- 对话框 ----

// 得到输入的文字或选中的一项，取消时为 null
function ask(title, {value, choices, accept = '确定', danger = false} = {}) {
    return new Promise(resolve => {
        const form = document.createElement('form')
        const text = document.createElement('p')
        text.textContent = title
        form.append(text)
        const finish = answer => {
            $('dialog').hidden = true
            ask.cancel = null
            resolve(answer)
        }
        ask.cancel = () => finish(null)
        let input = null
        if (value !== undefined) {
            input = document.createElement('input')
            input.value = value
            input.autocapitalize = input.autocomplete = 'off'
            form.append(input)
        }
        for (const [name, label] of choices || []) {
            const button = document.createElement('button')
            button.type = 'button'
            button.className = 'choice'
            button.textContent = label
            button.onclick = () => finish(name)
            form.append(button)
        }
        if (!choices) {
            const answers = document.createElement('div')
            answers.className = 'answers'
            const cancel = document.createElement('button')
            cancel.type = 'button'
            cancel.textContent = '取消'
            cancel.onclick = ask.cancel
            const agree = document.createElement('button')
            agree.textContent = accept
            if (danger) agree.className = 'danger'
            answers.append(cancel, agree)
            form.append(answers)
        }
        form.onsubmit = event => {
            event.preventDefault()
            finish(input ? input.value.trim() : true)
        }
        $('dialog').replaceChildren(form)
        $('dialog').hidden = false
        if (input) {
            input.focus()
            const dot = input.value.lastIndexOf('.')
            input.setSelectionRange(0, dot > 0 ? dot : input.value.length)
        }
    })
}
$('dialog').onclick = event => {
    if (event.target === $('dialog')) ask.cancel()
}

// ---- 当前文件 ----

const join = (directory, name) => directory ? directory + '/' + name : name
const parent = path => path.slice(0, Math.max(path.lastIndexOf('/'), 0))
const base = path => path.slice(path.lastIndexOf('/') + 1)
const isProgram = path => path.endsWith('.rp')

let dirty = false
let saving = 0

const editor = new Editor($('editor'), {
    changed() {
        dirty = true
        problem(null)
        clearTimeout(saving)
        saving = setTimeout(save, 600)
        refresh()
    },
    moved() {
        suggest()
        refresh()
    }
})

function refresh() {
    $('undo').disabled = !editor.past.length
    $('redo').disabled = !editor.future.length
}

// 自动保存，之后检查语法
function save() {
    clearTimeout(saving)
    if (!settings.file) return true
    settings.positions[settings.file] = editor.start
    remember()
    if (!dirty) return true
    if (!attempt(() => call('write', settings.file, editor.text))) return false
    dirty = false
    if (settings.check && isProgram(settings.file)) attempt(() => call('check', settings.file))
    return true
}

function open(path) {
    if (!save()) return false
    let text = ''
    if (!attempt(() => text = call('read', path))) return false
    dirty = false
    settings.file = path
    settings.directory = parent(path)
    editor.load(text.replace(/\r\n?/g, '\n'), settings.positions[path] || 0)
    $('name').textContent = base(path)
    $('run').disabled = !isProgram(path)
    problem(null)
    refresh()
    remember()
    editor.root.scrollTop = 0
    editor.reveal()
    if (settings.check && isProgram(path)) attempt(() => call('check', path))
    return true
}

// 没有打开的文件时，编辑区中的内容不属于任何文件，因此总要打开一个
function openAny() {
    const exists = path => {
        try {
            return call('list', parent(path)).some(item => !item.directory && item.name === base(path))
        } catch (error) {
            return false
        }
    }
    dirty = false
    const file = settings.file
    settings.file = ''  // 还没有打开，不要保存它的光标
    if (file && exists(file) && open(file)) return
    if (!exists('main.rp')) attempt(() => call('write', 'main.rp', '// 点右上角的 ▶ 运行，☰ 中的“示例”有更多程序\nname=input("你的名字：")\nprint "你好，"+name\nwhile i:0→3{print i}\n'))
    open('main.rp')
}

// 错误信息形如 文件:行:列: 错误: 原因，取最后一个
function parseError(text) {
    const matches = [...text.matchAll(/^(.+?):(\d+):(\d+): 错误: (.*)$/gm)]
    if (!matches.length) return null
    const [, file, line, column, reason] = matches[matches.length - 1]
    return {file, line: +line, column: +column, reason}
}

let shownProblem = null
function problem(error) {
    shownProblem = error
    $('problem').hidden = !error
    if (error) $('problem').textContent = `${error.path === settings.file ? '' : base(error.path) + ' '}第 ${error.line} 行：${error.reason}`
    if (error && error.path === settings.file) editor.mark(error.line)
    else if (editor.wrong) editor.mark(0)
}

// directory 是运行时的目录，模块的路径相对于它
function locate(error, directory) {
    const parts = []
    for (const part of join(directory, error.file).split('/')) {
        if (part === '..') parts.pop()
        else if (part && part !== '.') parts.push(part)
    }
    return {...error, path: parts.join('/')}
}

function jump(error) {
    if (error.path !== settings.file && !open(error.path)) return
    problem(error)
    editor.go(error.line, error.column)
}
$('problem').onclick = () => jump(shownProblem)

// ---- 工具栏和菜单 ----

$('undo').onclick = () => editor.undo()
$('redo').onclick = () => editor.redo()
$('run').onclick = () => run()
$('name').onclick = () => renameItem(settings.file)

$('more').onclick = async () => {
    const choice = await ask('', {choices: [['find', '查找和替换'], ['go', '跳到行'], ['comment', '注释或取消注释'], ['indent', '增加缩进'],
        ['outdent', '减少缩进'], ['console', '显示控制台'], ['guide', '语言特性'], ['arrows', '箭头写法对照'], ['settings', '设置'], ['about', '关于']]})
    const actions = {
        find: () => search(true),
        comment: () => editor.comment(),
        indent: () => editor.indent(),
        outdent: () => editor.indent(true),
        console: () => showConsole(true),
        guide: () => showDocument('语言特性.md'),
        arrows: () => showDocument('箭头组合.md'),
        settings: () => changeSettings(),
        about: () => ask(`rp ${call('version')}\nrp 语言的编辑器和解释器，程序保存在应用内，可以导出或分享。\nhttps://github.com/adjfangjiawei/rp`),
        async go() {
            const line = parseInt(await ask(`跳到行（1 到 ${editor.shown.length}）`, {value: ''}))
            if (line) editor.go(line)
        }
    }
    actions[choice]?.()
}

async function changeSettings() {
    const themes = {auto: '跟随系统', light: '浅色', dark: '深色'}
    const state = on => on ? '开' : '关'
    while (true) {
        const choice = await ask('设置', {choices: [['larger', `放大文字（现在 ${settings.size}）`], ['smaller', '缩小文字'], ['wrap', `自动换行：${state(settings.wrap)}`],
            ['theme', `颜色：${themes[settings.theme]}`], ['check', `编辑时检查语法：${state(settings.check)}`], ['examples', '恢复示例'], ['done', '完成']]})
        if (choice === 'larger') settings.size = Math.min(settings.size + 1, 32)
        else if (choice === 'smaller') settings.size = Math.max(settings.size - 1, 9)
        else if (choice === 'wrap') settings.wrap = !settings.wrap
        else if (choice === 'theme') settings.theme = {auto: 'light', light: 'dark', dark: 'auto'}[settings.theme]
        else if (choice === 'check') {
            settings.check = !settings.check
            if (!settings.check) problem(null)
        } else if (choice === 'examples') {
            if (await ask('把“示例”中的文件恢复为原来的内容？自己新建的文件不受影响。', {accept: '恢复'}) && save() && attempt(() => call('examples'))) {
                openAny()
                toast('已恢复')
            }
            return
        } else return applySettings()
        applySettings()
    }
}

// ---- 查找 ----

function search(shown) {
    $('find').hidden = !shown
    if (shown) {
        const selected = editor.text.slice(editor.start, editor.end)
        if (selected && !selected.includes('\n')) $('needle').value = selected
        $('needle').focus()
        $('needle').select()
    }
    count(0, editor.find(shown ? $('needle').value : ''))
}
const count = (index, places = editor.places()) => $('found').textContent = $('needle').value ? `${index || '-'}/${places.length}` : ''
$('needle').oninput = () => {
    editor.find($('needle').value)
    count(editor.step())
}
$('needle').onkeydown = event => {
    if (event.key === 'Enter') count(editor.step(!event.shiftKey))
}
$('next').onclick = () => count(editor.step())
$('previous').onclick = () => count(editor.step(false))
$('unfind').onclick = () => search(false)
$('replace').onclick = () => count(editor.replaceOne($('replacement').value))
$('replaceall').onclick = () => {
    toast(`替换了 ${editor.replaceAll($('replacement').value)} 处`)
    count(0)
}

// ---- 符号栏和补全 ----

for (const symbol of ['缩进', '↑', '↓', '←', '→', '{', '}', '(', ')', '[', ']', '"', '=', ':', ';', ',', '.', '@', '+', '-', '*', '/', '%', '<', '>', '!=', '_', '|']) {
    const button = document.createElement('button')
    button.textContent = symbol === '缩进' ? 'Tab' : symbol
    button.title = symbol
    button.onclick = () => symbol === '缩进' ? editor.indent() : editor.insert(symbol)
    $('symbols').append(button)
}
// 点按钮时编辑区不失去焦点，键盘不收起
for (const id of ['symbols', 'suggestions', 'undo', 'redo']) $(id).addEventListener('mousedown', event => event.preventDefault())

// 标准库的函数：用 C++ 写的列在这里，用 rp 写的从源码中找
const library = new Map(`sqrt(x) exp(x) ln(x) sin(x) cos(x) tan(x) asin(x) acos(x) atan(x) random() seed(n) int(x) float(x) number(s) str(x) bytes(x) type(x) array(x)
    set(x) chr(n) ord(s) len(x) keys(x) values(x) input(s) read(path) write(path,s) append(path,s) readbytes(path) stat(path) files(path) delete(path) move(a,b)
    mkdir(path) deflate(x) inflate(x) time() error(s)`.split(/\s+/).map(form => [form.slice(0, form.indexOf('(')), form]))

function readLibrary() {
    for (const file of ['数学', '字符串', '容器', 'JSON', '时间', '文件', '工作簿', '网络', '图像', '界面']) {
        // 如 round x ↓,n ↓,r ↑{；至少有一个参数，以免把字符串中的样式表当成函数
        for (const [, name, parameters] of call('asset', `Library/${file}.rp`).matchAll(/^([^\s_{}()"\/=.;][^\s{}()"\/=.;]*)((?:[ ,]+[^\s{},↑↓]+ ?[↑↓])+)\{/gm)) {
            if (Highlight.keywords.has(name) || library.has(name)) continue
            const inputs = [...parameters.matchAll(/([^\s,]+) ?↓/g)].map(match => match[1])
            library.set(name, `${name}(${inputs.join(',')})`)
        }
    }
    for (const name of library.keys()) Highlight.known.add(name)
}

function suggest() {
    const {start, end, text} = editor
    let begin = start
    while (begin && Highlight.isWord(text[begin - 1])) --begin
    const prefix = text.slice(begin, start)
    const usable = start === end && prefix && !/^[0-9]/.test(prefix) && !(text[start] && Highlight.isWord(text[start])) && (prefix.length > 1 || prefix > '\x7f')
    const found = new Map()
    if (usable) {
        const consider = (word, label) => {
            if (word.startsWith(prefix) && word !== prefix && !found.has(word) && found.size < 30) found.set(word, label)
        }
        const member = text[begin - 1] === '.'
        for (const [, word] of text.matchAll(/([^\s\x00-\x2f:-@[-^`{-\x7f\u2000-\u2bff]+)/g)) if (!/^[0-9]/.test(word)) consider(word, word)
        if (!member) for (const word of Highlight.keywords) consider(word, word)
        if (!member) for (const [word, form] of library) consider(word, form)
    }
    $('suggestions').hidden = !found.size
    $('suggestions').replaceChildren(...[...found].map(([word, label]) => {
        const button = document.createElement('button')
        button.textContent = label
        button.onclick = () => editor.replaceRange(begin, start, word + (label.endsWith(')') && text[start] !== '(' ? '(' : ''))
        return button
    }))
    $('suggestions').scrollLeft = 0
}

// ---- 控制台 ----

const LIMIT = 200000  // 最多保留的字数，更早的输出不再显示
let running = false
let program = ''
let began = 0

function showConsole(shown) {
    $('console').hidden = !shown
    if (shown) $('scroll').scrollTop = $('scroll').scrollHeight
}

function setRunning(on) {
    running = on
    $('again').textContent = on ? '■' : '▶'
    $('again').disabled = !on && !program
    $('prompt').hidden = !on
    $('status').textContent = program ? (on ? '运行中 ' : '') + base(program) : '控制台'
}

function run(path = settings.file) {
    if (running) return showConsole(true)
    if (!save()) return
    clearConsole()
    program = path
    began = Math.floor(Date.now() / 1000) * 1000
    if (!attempt(() => call('run', path))) return
    document.activeElement?.blur()
    setRunning(true)
    showConsole(true)
}

function print(text, kind = '') {
    const box = $('scroll')
    const atEnd = box.scrollTop + box.clientHeight >= box.scrollHeight - 40
    const last = $('output').lastChild
    if (!kind && last?.nodeType === Node.TEXT_NODE && last.length < 8000) {
        last.appendData(text)
    } else if (kind) {
        const span = document.createElement('span')
        span.className = kind
        span.textContent = text
        $('output').append(span)
    } else {
        $('output').append(text)
    }
    print.size = (print.size || 0) + text.length
    while (print.size > LIMIT && $('output').childNodes.length > 1) {
        print.size -= $('output').firstChild.textContent.length
        $('output').firstChild.remove()
    }
    if (atEnd) box.scrollTop = box.scrollHeight
}

function clearConsole() {
    $('output').textContent = ''
    $('results').textContent = ''
    print.size = 0
}

function result(text, action) {
    const element = document.createElement(action ? 'button' : 'div')
    element.textContent = text
    if (action) element.onclick = action
    $('results').append(element)
    return element
}

const kindOf = path => ({png: 'png', jpg: 'jpeg', jpeg: 'jpeg', gif: 'gif', webp: 'webp', bmp: 'bmp', svg: 'svg+xml'})[path.split('.').pop().toLowerCase()]
const picture = path => {
    const image = document.createElement('img')
    image.src = `data:image/${kindOf(path)};base64,${call('data', path)}`
    image.alt = path
    return image
}

// 列出程序写的文件，图像直接显示
function showWritten() {
    const directory = parent(program)
    for (const item of call('list', directory)) {
        if (item.directory || item.time < began || join(directory, item.name) === program) continue
        const path = join(directory, item.name)
        if (kindOf(path)) attempt(() => $('results').append(picture(path)))
        result(`写入了 ${item.name}，点此${kindOf(path) ? '分享' : '打开或分享'}`, () => kindOf(path) ? attempt(() => call('share', path)) : itemMenu(path, false))
    }
}

$('hide').onclick = () => showConsole(false)
$('again').onclick = () => running ? call('stop') : run(program)
$('clear').onclick = clearConsole
$('copy').onclick = () => {
    call('copy', $('output').textContent)
    toast('已复制')
}
$('prompt').onsubmit = event => {
    event.preventDefault()
    const text = $('input').value + '\n'
    if (!attempt(() => call('send', text))) return
    print(text, 'typed')
    $('input').value = ''
    $('scroll').scrollTop = $('scroll').scrollHeight
}
$('end').onclick = () => attempt(() => call('end'))

// ---- 文件 ----

function showDrawer(shown) {
    $('drawer').hidden = $('shade').hidden = !shown
    if (shown) {
        document.activeElement?.blur()
        listFiles()
    }
}

function listFiles() {
    let items = []
    if (!attempt(() => items = call('list', settings.directory))) {
        if (!settings.directory) return
        settings.directory = ''
        return listFiles()
    }
    items.sort((a, b) => b.directory - a.directory || a.name.localeCompare(b.name, 'zh', {numeric: true}))
    $('up').disabled = !settings.directory
    $('directory').textContent = settings.directory || '程序'
    $('list').replaceChildren(...items.map(item => {
        const path = join(settings.directory, item.name)
        const row = document.createElement('div')
        const open = document.createElement('button')
        open.className = 'open' + (path === settings.file ? ' current' : '')
        open.textContent = (item.directory ? '📁 ' : '') + item.name
        open.onclick = () => openItem(path, item.directory)
        const menu = document.createElement('button')
        menu.textContent = '⋮'
        menu.title = '更多'
        menu.onclick = () => itemMenu(path, item.directory)
        row.append(open, menu)
        return row
    }))
    if (!items.length) $('list').innerHTML = '<p>空目录</p>'
}

function openItem(path, directory = false) {
    if (directory) {
        settings.directory = path
        remember()
        return listFiles()
    }
    if (kindOf(path)) {
        return attempt(() => {
            const image = picture(path)
            showViewer(base(path))
            $('page').replaceChildren(image)
            showDrawer(false)
        })
    }
    if (open(path)) {
        showDrawer(false)
        showConsole(false)
    }
}

const inside = (path, directory) => path === directory || path.startsWith(directory + '/')

async function itemMenu(path, directory) {
    const file = [['open', '打开'], ['share', '分享'], ['export', '导出']]
    const choice = await ask(base(path), {choices: [...(directory ? [] : file), ['rename', '改名'], ['delete', '删除']]})
    if (path === settings.file && !save()) return
    if (choice === 'open') openItem(path)
    else if (choice === 'share' || choice === 'export') attempt(() => call(choice, path))
    else if (choice === 'rename') renameItem(path)
    else if (choice === 'delete' && await ask(`删除“${base(path)}”${directory ? '和其中的所有文件' : ''}？删除后不能恢复。`, {accept: '删除', danger: true})) {
        if (!attempt(() => call('delete', path))) return
        if (inside(settings.file, path)) openAny()
        if (!$('drawer').hidden) listFiles()
    }
}

const validName = name => {
    if (name && !name.startsWith('.') && !name.startsWith('-') && !/[\/\\]/.test(name)) return true
    if (name !== null) toast('名字不能为空，不能以 . 或 - 开头，不能含有斜线')
    return false
}

async function renameItem(path) {
    const name = await ask('改名', {value: base(path)})
    if (!validName(name) || name === base(path) || !save()) return
    const target = join(parent(path), name)
    if (!attempt(() => call('rename', path, target))) return
    if (inside(settings.file, path)) {
        const position = editor.start
        const file = target + settings.file.slice(path.length)
        settings.file = ''  // 原来的文件已不存在，不再保存到那里
        settings.positions[file] = position
        open(file)
    }
    if (!$('drawer').hidden) listFiles()
}

$('files').onclick = () => {
    save()
    showDrawer(true)
}
$('shade').onclick = () => showDrawer(false)
$('up').onclick = () => openItem(parent(settings.directory), true)
$('import').onclick = () => attempt(() => call('import', settings.directory))
$('newfile').onclick = async () => {
    let name = await ask('新建文件', {value: '新程序.rp'})
    if (!validName(name)) return
    if (!name.includes('.')) name += '.rp'
    const path = join(settings.directory, name)
    if (attempt(() => call('create', path))) openItem(path)
}
$('newdirectory').onclick = async () => {
    const name = await ask('新建目录', {value: '新目录'})
    if (validName(name) && attempt(() => call('mkdir', join(settings.directory, name)))) listFiles()
}

// ---- 文档和图像 ----

function showViewer(title) {
    $('title').textContent = title
    $('contents').hidden = true
    $('viewer').hidden = false
}

function showDocument(name, place = '') {
    attempt(() => {
        const {html, headings} = Markdown.render(call('asset', 'docs/' + name))
        showViewer(name.replace('.md', ''))
        $('page').innerHTML = html
        $('contents').hidden = false
        $('contents').replaceChildren(new Option('目录', ''), ...headings.filter(item => item.level > 1).map(item => new Option('\u3000'.repeat(item.level - 2) + item.title, item.id)))
        $('page').scrollTop = 0
        if (place) goHeading(place)
    })
}
const goHeading = id => document.getElementById(id)?.scrollIntoView()

$('contents').onchange = () => {
    goHeading($('contents').value)
    $('contents').value = ''
}
$('unview').onclick = () => {
    $('viewer').hidden = true
    $('page').textContent = ''
}
$('page').onclick = event => {
    const button = event.target.closest('.try')
    const link = event.target.closest('a')
    if (button) {
        if (running) return toast('请先停止正在运行的程序')
        if (!attempt(() => call('write', '试一试.rp', button.dataset.code + '\n'))) return
        if (settings.file === '试一试.rp') dirty = false  // 内容刚被替换
        if (!open('试一试.rp')) return
        $('viewer').hidden = true
        run()
    } else if (link) {
        event.preventDefault()
        const [file, place] = decodeURIComponent(link.getAttribute('href')).split('#')
        if (/^https?:/.test(file)) call('browse', link.getAttribute('href'))
        else if (!file) goHeading(place)
        else if (file.endsWith('.md')) showDocument(file, place)
        else call('browse', 'https://github.com/adjfangjiawei/rp/tree/main/' + file.replace(/^\.\.\//, ''))
    }
}

// ---- 应用的通知 ----

window.ide = {
    save,
    message: toast,
    output(text) { print(text) },
    exited(code, milliseconds) {
        setRunning(false)
        const stopped = code === 137 || code === 143
        const ending = stopped ? '已停止' : code > 128 ? `程序崩溃（信号 ${code - 128}）` : '程序结束'
        const time = milliseconds < 1000 ? `${milliseconds} 毫秒` : `${(milliseconds / 1000).toFixed(1)} 秒`
        result(`\n${ending}，用时 ${time}${code && code < 128 ? `，返回 ${code}` : ''}`)
        const failure = code && !stopped ? parseError($('output').textContent.slice(-5000)) : null
        if (failure) {
            const error = locate(failure, parent(program))
            result(`跳到 ${base(error.path)} 第 ${error.line} 行`, () => {
                showConsole(false)
                jump(error)
            })
            if (error.path === settings.file) problem(error)
        }
        attempt(showWritten)
        $('scroll').scrollTop = $('scroll').scrollHeight
    },
    checked(path, text) {
        if (path !== settings.file || dirty) return  // 又改过了
        const error = parseError(text)
        problem(error && locate(error, parent(path)))
    },
    imported(paths) {
        toast(`导入了 ${paths.length} 个文件`)
        if (paths.length === 1 && isProgram(paths[0])) openItem(paths[0])
        else listFiles()
    },
    // 返回键：关闭最上面的一层，没有可关闭的则返回 false
    back() {
        if (!$('dialog').hidden) ask.cancel()
        else if (!$('drawer').hidden) showDrawer(false)
        else if (!$('viewer').hidden) $('unview').click()
        else if (!$('console').hidden) showConsole(false)
        else if (!$('find').hidden) search(false)
        else return false
        return true
    }
}

attempt(readLibrary)
applySettings()
setRunning(false)
openAny()
