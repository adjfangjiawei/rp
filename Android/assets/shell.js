// 编辑器的壳：显示、输入，以及在编辑器的各个进程和安卓之间传话。
// 编辑器本身是用 rp 写的程序 ide/编辑器.rp，每件事（点击、修改、程序结束…）以一行 JSON 告诉它，它回答要在界面上做的事
'use strict'

const $ = id => document.getElementById(id)

// 请求安卓做一件事，见 MainActivity.call
function call(name, ...values) {
    const result = JSON.parse(window.android.call(name, JSON.stringify(values)))
    if ('error' in result) throw new Error(result.error)
    return result.value
}

function toast(text) {
    $('toast').textContent = text
    $('toast').hidden = false
    clearTimeout(toast.timer)
    toast.timer = setTimeout(() => $('toast').hidden = true, 3500)
}

// ---- 编辑区：透明的 textarea 负责输入、选择和输入法，下面一层显示着色后的文字，只更新改动过的行 ----

// 位置在两边都写作 [行,列]，从 0 开始，列按字符计；textarea 中则按 UTF-16 编码计
const wide = /[\ud800-\udbff]/
const toUnits = (text, column) => wide.test(text) ? [...text].slice(0, column).join('').length : Math.min(column, text.length)
const toChars = (text, units) => wide.test(text) ? [...text.slice(0, units)].length : units

const area = $('typing')
const view = {lines: [], file: 0, version: 0, wrong: 0, needle: '', current: null, changes: []}  // lines 是各行的 {text, tokens, element}

const offset = (line, column) => {
    let result = 0
    for (let i = 0; i < line && i < view.lines.length; ++i) result += view.lines[i].text.length + 1
    return result + toUnits(view.lines[Math.min(line, view.lines.length - 1)].text, column)
}
function place(position) {
    let line = 0
    while (line < view.lines.length - 1 && position > view.lines[line].text.length) position -= view.lines[line++].text.length + 1
    return [line, toChars(view.lines[line].text, position)]
}
const selection = () => [...place(area.selectionStart), ...place(area.selectionEnd)]

// 着色还没有算出来时，沿用原来的颜色：两端相同的部分不变，中间的随左边
function adapt(tokens, old, text) {
    let head = 0
    while (head < old.length && head < text.length && old[head] === text[head]) ++head
    let tail = 0
    while (tail < old.length - head && tail < text.length - head && old[old.length - 1 - tail] === text[text.length - 1 - tail]) ++tail
    const result = []
    const add = (kind, part) => part && (result.length && result[result.length - 2] === kind ? result[result.length - 1] += part : result.push(kind, part))
    const copy = (from, to) => {
        for (let i = 0, at = 0; i < tokens.length; at += tokens[i + 1].length, i += 2) add(tokens[i], tokens[i + 1].slice(Math.max(from - at, 0), Math.max(to - at, 0)))
    }
    copy(0, head)
    add(result[result.length - 2] ?? '', text.slice(head, text.length - tail))
    copy(old.length - tail, old.length)
    return result
}

// tokens 是 [颜色,文字,颜色,文字…]
function paint(line) {
    line.element.textContent = ''
    const places = find(line.text)
    let at = 0
    for (let i = 0; i < line.tokens.length; at += line.tokens[i + 1].length, i += 2) {
        const text = line.tokens[i + 1]
        for (let from = 0; from < text.length;) {  // 要标出的文字可能跨越几种颜色，按边界切开
            const next = places.find(place => place + view.needle.length > at + from)
            const marked = next !== undefined && next <= at + from
            const end = next === undefined ? text.length : (marked ? next + view.needle.length : next) - at
            const span = document.createElement('span')
            span.className = line.tokens[i] + (marked ? ' m' : '')
            span.textContent = text.slice(from, end)
            line.element.append(span.className ? span : span.textContent)
            from = Math.min(end, text.length)
        }
    }
}
function find(text) {
    const result = []
    const [from, what] = [text.toLowerCase(), view.needle.toLowerCase()]
    for (let i = from.indexOf(what); what && i >= 0; i = from.indexOf(what, i + what.length)) result.push(i)
    return result
}

// 使显示的各行与 textarea 相同，返回改动：第 from 行起的 old 行换成了 lines
function render() {
    const texts = area.value.split('\n')
    const old = view.lines
    let head = 0
    while (head < texts.length && head < old.length && texts[head] === old[head].text) ++head
    let tail = 0
    while (tail < texts.length - head && tail < old.length - head && texts[texts.length - 1 - tail] === old[old.length - 1 - tail].text) ++tail
    const removed = old.slice(head, old.length - tail)
    const kept = old.slice(old.length - tail)
    const added = texts.slice(head, texts.length - tail).map((text, i) => {
        const same = removed.length === 1 && i === 0 ? removed[0] : null
        const line = {text, tokens: same ? adapt(same.tokens, same.text, text) : ['', text], element: document.createElement('div')}
        paint(line)
        return line
    })
    for (const line of removed) line.element.remove()
    $('lines').querySelector('.wrong')?.classList.remove('wrong')
    const before = kept[0]?.element ?? null
    for (const line of added) $('lines').insertBefore(line.element, before)
    view.lines = old.slice(0, head).concat(added, kept)
    if (removed.length || added.length) view.changes.push({version: view.version + 1, from: head, old: removed.length, added: added.length})
    $('editor').style.setProperty('--gutter', String(view.lines.length).length * .62 + 1.6 + 'em')
    return {from: head, old: removed.length, new: added.map(line => line.text)}
}

function follow() {
    const line = view.lines[place(area.selectionStart)[0]].element
    if (view.current !== line) {
        view.current?.classList.remove('current')
        line.classList.add('current')
        view.current = line
    }
}

// 使光标所在的行可见
function reveal() {
    const element = view.current
    const root = $('editor')
    if (!element) return
    const top = element.offsetTop
    if (top < root.scrollTop || top + element.offsetHeight > root.scrollTop + root.clientHeight) root.scrollTop = Math.max(0, top - root.clientHeight / 3)
}

let idle = 0
function changed(kind = '', composing = false) {
    const change = render()
    follow()
    if (!change.old && !change.new.length) return
    clearTimeout(idle)
    idle = setTimeout(() => tell('idle'), 600)
    tell('change', {file: view.file, version: ++view.version, ...change, at: selection(), kind, composing})
}
let last = ''
function moved() {
    const at = selection()
    if (String(at) === last) return
    last = String(at)
    follow()
    tell('move', {file: view.file, at})
}
area.addEventListener('input', event => changed('', !!event.isComposing))
area.addEventListener('compositionend', () => changed('typed'))
document.addEventListener('selectionchange', () => document.activeElement === area && moved())

// ---- 编辑器的回答：每一项是 [要做的事,参数…] ----

const setters = {
    text: (element, value) => element.textContent = value,
    html(element, value) {
        element.innerHTML = value
        for (const image of element.querySelectorAll('img[data-file]')) {
            try {
                image.src = call('data', image.dataset.file)
            } catch (error) {
                image.replaceWith(error.message)
            }
        }
    },
    class: (element, value) => Object.entries(value).forEach(([name, on]) => element.classList.toggle(name, !!on)),
    hidden: (element, value) => element.hidden = !!value,
    disabled: (element, value) => element.disabled = !!value,
    style: (element, value) => Object.entries(value).forEach(([name, text]) => element.style.setProperty(name, text))
}

const actions = {
    set(id, values) {
        const element = id ? $(id) : document.documentElement
        for (const [name, value] of Object.entries(values)) name in setters ? setters[name](element, value) : element[name] = value
    },
    load(file, text, at, top) {
        Object.assign(view, {file, version: 0, wrong: 0, current: null})
        area.value = text
        render()
        view.changes = []
        actions.select(at)
        $('editor').scrollTop = top
        reveal()
    },
    // 各行的颜色，version 是算出它们时的内容。之后又有修改时，行号要相应移动；改过的行等下一次回答
    paint(file, version, from, lines) {
        if (file !== view.file) return
        view.changes = view.changes.filter(change => change.version > version)
        lines.forEach((tokens, i) => {
            let at = from + i
            for (const change of view.changes) {
                if (at >= change.from + change.old) at += change.added - change.old
                else if (at >= change.from) return
            }
            const line = view.lines[at]
            if (!line || tokens.filter((_, k) => k % 2).join('') !== line.text) return
            line.tokens = tokens
            paint(line)
        })
    },
    // 第 from 行起的 old 行换成 lines；算出它之后又有输入时不再执行
    edit(file, version, from, old, lines, at, kind) {
        if (file !== view.file || version !== view.version) return
        const texts = area.value.split('\n')
        texts.splice(from, old, ...lines)
        area.value = texts.join('\n')
        render()
        actions.select(at)
        reveal()
        clearTimeout(idle)
        idle = setTimeout(() => tell('idle'), 600)
        tell('applied', {file, version: ++view.version, kind})
    },
    // 回车之后加入缩进。之后又有输入也照样加入，只要这一行还以 rest 结尾
    indent(file, line, rest, text, after) {
        if (file !== view.file || !view.lines[line]?.text.endsWith(rest)) return
        const start = offset(line, 0)
        const caret = area.selectionStart
        area.setRangeText(text + after, start, start, 'preserve')
        const at = caret >= start ? caret + text.length : caret
        area.setSelectionRange(at, at)
        changed('indent')
        reveal()
    },
    select(at) {
        area.setSelectionRange(offset(at[0], at[1]), offset(at[2], at[3]))
        last = String(at)
        follow()
        reveal()
    },
    wrong(line) {
        $('lines').querySelector('.wrong')?.classList.remove('wrong')
        if (line) view.lines[line - 1]?.element.classList.add('wrong')
    },
    needle(text) {
        view.needle = text
        view.lines.forEach(paint)
    },
    insert: text => insert(text),
    focus(id) {
        if (!id) return document.activeElement?.blur()
        $(id).focus()
        if ($(id) !== area) $(id).select?.()
    },
    append: (id, html) => $(id).insertAdjacentHTML('beforeend', html),
    // 等界面空下来再继续，这样较长的工作不耽误输入
    later: () => setTimeout(() => tell('later')),
    scroll: (id, top) => $(id).scrollTop = top < 0 ? $(id).scrollHeight : top,
    goto: id => document.getElementById(id)?.scrollIntoView(),
    toast,
    program(name) {
        program = name
        $('output').textContent = ''
        printed = 0
    },
    print,
    copy: () => call('copy', $('output').textContent),
    // 交给安卓，出错时提示
    call(name, ...values) {
        try {
            const value = call(name, ...values)
            if (name === 'exec') tell('containerout', {text: value})  // 容器的输出送回编辑器，写进一个文件打开
        } catch (error) {
            if (name === 'start') tell('exited', {from: values[0], code: 1, time: 0, text: error.message + '\n'})
            toast(error.message)
        }
    }
}

function perform(items) {
    for (const [name, ...values] of items) {
        try {
            actions[name](...values)
        } catch (error) {
            toast(`${name}：${error.message}`)
            console.error(error)
        }
    }
}

// ---- 用户的操作：带 data-do 的按钮和表单、带 data-input 的输入框 ----

document.addEventListener('click', event => {
    const target = event.target.closest('[data-do]')
    if (!target || target.disabled || target.tagName === 'FORM') return
    event.preventDefault()
    // 对话框和抽屉外面的部分也是按钮，点其中的内容不算
    if (target.dataset.outside && event.target !== target) return
    tell('do', {do: target.dataset.do, arg: target.dataset.arg ?? '', top: $('editor').scrollTop})
})
document.addEventListener('submit', event => {
    event.preventDefault()
    const input = event.target.querySelector('input')
    tell('do', {do: event.target.dataset.do, arg: input?.value ?? '', top: 0})
    if (event.target.dataset.empty) input.value = ''
})
document.addEventListener('input', event => event.target.dataset.input && tell('do', {do: event.target.dataset.input, arg: event.target.value, top: 0}))
// 点按钮时编辑区不失去焦点，键盘不收起
document.addEventListener('mousedown', event => event.target.closest('.keep') && event.preventDefault())
// 符号栏直接插入，不必等待
function insert(text) {
    const pair = {'(': ')', '[': ']', '{': '}', '"': '"'}[text]
    const [start, end] = [area.selectionStart, area.selectionEnd]
    area.setRangeText(pair && start !== end ? text + area.value.slice(start, end) + pair : text, start, end, 'end')
    changed('typed')
    reveal()
}
$('symbols').addEventListener('click', event => event.target.dataset.text && insert(event.target.dataset.text))

let keys = new Set()  // 编辑器要处理的快捷键
document.addEventListener('keydown', event => {
    if (event.isComposing) return
    if (event.key === 'Enter' && event.target.dataset.enter) return tell('do', {do: event.shiftKey ? 'previous' : event.target.dataset.enter, arg: '', top: 0})
    const key = (event.ctrlKey || event.metaKey ? 'ctrl+' : '') + (event.altKey ? 'alt+' : '') + (event.shiftKey ? 'shift+' : '') + event.key.toLowerCase()
    if (!keys.has(key) || (key.endsWith('tab') && document.activeElement !== area)) return
    event.preventDefault()
    tell('key', {key, top: $('editor').scrollTop})
})
actions.keys = names => keys = new Set(names)

// ---- 控制台 ----

const LIMIT = 200000  // 最多保留的字数，更早的输出不再显示
let program = ''  // 正在显示哪个进程的输出
let printed = 0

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
    printed += text.length
    while (printed > LIMIT && $('output').childNodes.length > 1) {
        printed -= $('output').firstChild.textContent.length
        $('output').firstChild.remove()
    }
    if (atEnd) box.scrollTop = box.scrollHeight
}

// ---- 进程 ----

const CORE = 'core'
const received = new Map()  // 各个进程还没有处理的输出
let restarts = 0

function tell(event, values = {}) {
    try {
        call('send', CORE, JSON.stringify({event, ...values}) + '\n')
    } catch (error) {
        toast(error.message)
    }
}

function start() {
    received.clear()
    call('start', CORE, '', [], ['@ide/编辑器.rp'])
    tell('start', {home: call('home'), version: call('version'), dark: matchMedia('(prefers-color-scheme: dark)').matches})
}

// 安卓的通知
window.shell = {
    output(name, text) {
        if (name === program) return print(text)
        const all = (received.get(name) ?? '') + text
        if (name !== CORE && !name.startsWith('plugin:')) return received.set(name, all)  // 结束时一起交给编辑器
        const lines = all.split('\n')
        received.set(name, lines.pop())
        for (const line of lines) {
            if (name !== CORE) tell('line', {from: name, text: line})
            else if (line.startsWith('[')) perform(JSON.parse(line))
            else console.error(line)
        }
    },
    exited(name, code, time) {
        const text = received.get(name) ?? ''
        received.delete(name)
        if (name !== CORE) return tell('exited', {from: name, code, time, text: name === program ? $('output').textContent.slice(-3000) : text})
        // 编辑器自己不应结束。先保存正在编辑的内容，再重新开始
        if (++restarts > 3) return toast('编辑器无法运行：' + text)
        if (view.file) call('write', '.rp/未保存.txt', area.value)
        start()
        toast('编辑器出错，已重新开始：' + text)
    },
    // 选择了要导入的文件、返回键、切到后台等
    notify: tell,
    message: toast
}

matchMedia('(prefers-color-scheme: dark)').addEventListener('change', event => tell('dark', {dark: event.matches}))
start()
