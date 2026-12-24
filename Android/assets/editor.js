// 编辑区：透明的 textarea 负责输入、选择和输入法，下面一层显示着色后的文字，只更新改动过的行
'use strict'

class Editor {
    constructor(root, {changed, moved}) {
        this.root = root
        this.changed = changed
        this.moved = moved
        root.innerHTML = '<div class="sheet"><div class="lines"></div><textarea class="typing" wrap="off" spellcheck="false" ' +
            'autocapitalize="off" autocomplete="off" autocorrect="off"></textarea></div>'
        this.lines = root.querySelector('.lines')
        this.area = root.querySelector('textarea')
        this.shown = []  // 每行的 {text, state, end, element}
        this.past = []
        this.future = []
        this.wrong = 0
        this.needle = ''
        this.current = null
        this.area.addEventListener('input', event => this.edited(event))
        this.area.addEventListener('compositionend', () => this.edited({}))
        this.area.addEventListener('keydown', event => this.pressed(event))
        document.addEventListener('selectionchange', () => {
            if (document.activeElement === this.area) this.follow()
        })
    }

    get text() { return this.area.value }
    get start() { return this.area.selectionStart }
    get end() { return this.area.selectionEnd }

    // 换成另一个文件，不能撤销回原来的文件
    load(text, position = 0) {
        this.area.value = text
        this.wrong = 0
        this.past = []
        this.future = []
        this.last = this.snapshot()
        this.render()
        this.select(Math.min(position, this.text.length))
    }

    snapshot() { return {text: this.area.value, start: this.area.selectionStart, end: this.area.selectionEnd, time: Date.now()} }

    select(start, end = start) {
        this.area.setSelectionRange(start, end)
        this.follow()
    }

    // ---- 修改 ----

    edited(event) {
        const before = this.last.text
        const text = this.text
        if (text === before) return
        // 回车后沿用上一行的缩进；在 { 之后多缩进一级，} 另起一行
        const at = this.start
        if (!event.isComposing && text.length === before.length + 1 && text[at - 1] === '\n' && before === text.slice(0, at - 1) + text.slice(at)) {
            const line = text.slice(text.lastIndexOf('\n', at - 2) + 1, at - 1)
            const indent = /^[ \t]*/.exec(line)[0]
            const opened = /\{\s*$/.test(line)
            const closing = opened && text[at] === '}'
            const inserted = indent + (opened ? '    ' : '')
            if (inserted || closing) {
                this.area.setRangeText(inserted + (closing ? '\n' + indent : ''), at, at, 'start')
                this.area.setSelectionRange(at + inserted.length, at + inserted.length)
            }
        }
        this.commit()
    }

    // 记入历史并重新显示。连续输入的合并成一步
    commit(separate = false) {
        const now = this.snapshot()
        const previous = this.past[this.past.length - 1]
        const small = Math.abs(now.text.length - this.last.text.length) <= 2 && now.text[now.start - 1] !== '\n'
        if (separate || !small || !previous || !this.merging || now.time - this.last.time > 1000) this.past.push(this.last)
        this.merging = small && !separate
        if (this.past.length > 300) this.past.shift()
        this.future = []
        this.last = now
        this.wrong = 0
        this.render()
        this.follow()
        this.changed()
    }

    replaceRange(start, end, text, caret = start + text.length) {
        this.area.setRangeText(text, start, end, 'end')
        this.area.setSelectionRange(caret, caret)
        this.commit(true)
        this.reveal()
    }

    // 从符号栏插入；选中文字时，成对的符号把它包起来
    insert(text) {
        const {start, end} = this
        const pair = {'(': ')', '[': ']', '{': '}', '"': '"'}[text]
        if (pair && start !== end) this.replaceRange(start, end, text + this.text.slice(start, end) + pair)
        else this.replaceRange(start, end, text)
    }

    // 选中多行时一起缩进或减少缩进
    indent(less = false) {
        const {start, end, text} = this
        if (start === end && !less) return this.insert('    ')
        const begin = text.lastIndexOf('\n', start - 1) + 1
        const block = text.slice(begin, end)
        const result = less ? block.replace(/^( {1,4}|\t)/gm, '') : block.replace(/^(?=.)/gm, '    ')
        if (result === block) return
        this.area.setRangeText(result, begin, end, 'end')
        this.area.setSelectionRange(start === end ? Math.max(begin, start + result.length - block.length) : begin, begin + result.length)
        this.commit(true)
    }

    // 给选中的各行加上或去掉行注释
    comment() {
        const {start, end, text} = this
        const begin = text.lastIndexOf('\n', start - 1) + 1
        const next = text.indexOf('\n', end)
        const stop = next < 0 ? text.length : next
        const lines = text.slice(begin, stop).split('\n')
        const all = lines.every(line => !line.trim() || /^\s*\/\//.test(line))
        const result = lines.map(line => all ? line.replace(/^(\s*)\/\/ ?/, '$1') : line.trim() ? line.replace(/^(\s*)/, '$1// ') : line).join('\n')
        this.replaceRange(begin, stop, result)
    }

    travel(from, to) {
        const target = from.pop()
        if (!target) return
        to.push(this.last)
        this.area.value = target.text
        this.area.setSelectionRange(target.start, target.end)
        this.last = target
        this.merging = false
        this.wrong = 0
        this.render()
        this.follow()
        this.reveal()
        this.changed()
    }

    undo() { this.travel(this.past, this.future) }
    redo() { this.travel(this.future, this.past) }

    // 外接键盘
    pressed(event) {
        const control = event.ctrlKey || event.metaKey
        const key = event.key.toLowerCase()
        let action = null
        if (key === 'tab') action = () => this.indent(event.shiftKey)
        else if (control && key === 'z') action = () => event.shiftKey ? this.redo() : this.undo()
        else if (control && key === 'y') action = () => this.redo()
        else if (control && key === '/') action = () => this.comment()
        if (!action) return
        event.preventDefault()
        action()
    }

    // ---- 显示 ----

    render() {
        const texts = this.text.split('\n')
        const old = this.shown
        let head = 0
        while (head < texts.length && head < old.length && texts[head] === old[head].text) ++head
        let tail = 0
        while (tail < texts.length - head && tail < old.length - head && texts[texts.length - 1 - tail] === old[old.length - 1 - tail].text) ++tail
        const kept = old.slice(old.length - tail)
        for (const line of old.slice(head, old.length - tail)) line.element.remove()
        const added = []
        const before = tail ? kept[0].element : null
        let state = head ? old[head - 1].end : 0
        for (const text of texts.slice(head, texts.length - tail)) {
            const line = {text, element: document.createElement('div')}
            state = this.paint(line, state)
            added.push(line)
            this.lines.insertBefore(line.element, before)
        }
        // 后面的行只在行首的状态改变时重新着色，如刚输入了 /*
        for (const line of kept) {
            if (line.state === state) break
            state = this.paint(line, state)
        }
        this.shown = old.slice(0, head).concat(added, kept)
        this.root.style.setProperty('--gutter', String(this.shown.length).length * .62 + 1.6 + 'em')
        this.root.querySelectorAll('.wrong').forEach(element => element.classList.remove('wrong'))
        if (this.wrong) this.shown[this.wrong - 1]?.element.classList.add('wrong')
    }

    paint(line, state) {
        const result = Highlight.line(line.text, state)
        line.state = state
        line.end = result.state
        line.element.textContent = ''
        let position = 0
        const places = this.needle ? Editor.search(line.text, this.needle) : []
        for (const [kind, text] of result.tokens) {
            // 查找的文字可能跨越几种颜色，按边界切开
            let from = 0
            while (from < text.length) {
                const at = position + from
                const place = places.find(place => place + this.needle.length > at)
                const marked = place !== undefined && place <= at
                const until = place === undefined ? text.length : (marked ? place + this.needle.length : place) - position
                const piece = text.slice(from, Math.min(until, text.length))
                if (kind || marked) {
                    const span = document.createElement('span')
                    span.className = kind + (marked ? ' m' : '')
                    span.textContent = piece
                    line.element.append(span)
                } else {
                    line.element.append(piece)
                }
                from += piece.length
            }
            position += text.length
        }
        return result.state
    }

    // 光标移动后标出所在的行
    follow() {
        const line = this.shown[this.lineAt(this.start) - 1]?.element
        if (this.current !== line) {
            this.current?.classList.remove('current')
            line?.classList.add('current')
            this.current = line
        }
        this.moved()
    }

    lineAt(position) {
        let line = 1
        for (let i = this.text.indexOf('\n'); i >= 0 && i < position; i = this.text.indexOf('\n', i + 1)) ++line
        return line
    }

    // 使光标所在的行可见
    reveal() {
        const element = this.shown[this.lineAt(this.start) - 1]?.element
        if (!element) return
        const top = element.offsetTop
        const {scrollTop, clientHeight} = this.root
        if (top < scrollTop || top + element.offsetHeight > scrollTop + clientHeight) this.root.scrollTop = Math.max(0, top - clientHeight / 3)
    }

    // 行、列从 1 开始，列按字符计
    go(line, column = 1) {
        const texts = this.text.split('\n')
        line = Math.min(Math.max(line, 1), texts.length)
        const before = texts.slice(0, line - 1).reduce((sum, text) => sum + text.length + 1, 0)
        const characters = Array.from(texts[line - 1])
        this.area.focus()
        this.select(before + characters.slice(0, Math.max(column - 1, 0)).join('').length)
        this.reveal()
    }

    mark(line) {
        this.wrong = line
        this.render()
    }

    // ---- 查找 ----

    static search(text, needle) {
        const result = []
        const [from, what] = [text.toLowerCase(), needle.toLowerCase()]
        if (from.length !== text.length) return result  // 极少数字符改为小写后长度不同
        for (let i = from.indexOf(what); what && i >= 0; i = from.indexOf(what, i + what.length)) result.push(i)
        return result
    }

    find(needle) {
        this.needle = needle
        for (const line of this.shown) this.paint(line, line.state)
        return this.places()
    }

    places() { return Editor.search(this.text, this.needle) }

    // 选中下一个或上一个，返回它是第几个
    step(forward = true) {
        const places = this.places()
        if (!places.length) return 0
        let index = forward ? places.findIndex(place => place >= this.end) : places.filter(place => place < this.start).length - 1
        if (index < 0) index = forward ? 0 : places.length - 1
        this.select(places[index], places[index] + this.needle.length)
        this.reveal()
        return index + 1
    }

    replaceOne(text) {
        const {start, end} = this
        if (this.needle && end - start === this.needle.length && this.places().includes(start)) this.replaceRange(start, end, text)
        return this.step()
    }

    replaceAll(text) {
        const places = this.places()
        if (!places.length) return 0
        let result = ''
        let from = 0
        for (const place of places) {
            result += this.text.slice(from, place) + text
            from = place + this.needle.length
        }
        this.replaceRange(0, this.text.length, result + this.text.slice(from), Math.min(this.start, result.length))
        return places.length
    }
}
