// 逐行着色。state 是行首所处的状态：0 普通，1 在字符串中，2 在块注释中，
// 3 以上在 extern "cpp"{…} 中，(state-3)/2 是花括号的层数减一，有余数时在块注释中；与 Source/Lexer.cpp 的规则一致
'use strict'

const Highlight = (() => {
    const keywords = new Set('print json while if else bind global struct enum import meta extern true false null none'.split(' '))
    const isWord = c => c < '\x80' ? /\w/.test(c) : !/[\x80-\xa9×÷\u2000-\u2bff\u3000-\u3004\u3008-\u3020\ufeff\uff00-\uff0f\uff1a-\uff20\uff3b-\uff40\uff5b-\uff65]/.test(c)
    const cppWords = new Set(('exportrp template class struct typename return if else for while do switch case default break continue const constexpr static inline ' +
        'auto void bool char short int long float double signed unsigned namespace using public private protected virtual override new delete this ' +
        'nullptr true false throw try catch enum union operator sizeof concept requires extern explicit friend mutable noexcept').split(' '))
    const cppPattern = /\/\/.*|\/\*|"(?:[^"\\]|\\.)*"?|'(?:[^'\\]|\\.)*'?|[0-9][\w.']*|\w+|[{}]|./y
    const known = new Set()  // 标准库的函数

    // 得到 {tokens: [[类别, 文字]…], state}，类别为空表示普通文字
    function line(text, state) {
        const tokens = []
        const add = (kind, value) => {
            const last = tokens[tokens.length - 1]
            if (last && last[0] === kind) last[1] += value
            else tokens.push([kind, value])
        }
        let i = 0
        let operand = false  // 紧挨着的前一个是操作数，这时 // 可能是整除
        while (i < text.length) {
            const begin = i
            if (state === 1) {
                while (i < text.length && text[i] !== '"') i += text[i] === '\\' ? 2 : 1
                if (i < text.length) {
                    ++i
                    state = 0
                }
                i = Math.min(i, text.length)
                add('s', text.slice(begin, i))
                operand = false
                continue
            }
            if (state === 2) {
                const end = text.indexOf('*/', i)
                i = end < 0 ? text.length : end + 2
                if (end >= 0) state = 0
                add('c', text.slice(begin, i))
                operand = false
                continue
            }
            if (state >= 3) {
                if ((state - 3) % 2) {
                    const end = text.indexOf('*/', i)
                    i = end < 0 ? text.length : end + 2
                    if (end >= 0) --state
                    add('c', text.slice(begin, i))
                    continue
                }
                if (/^\s*#/.test(text) && !text.slice(0, i).trim()) {
                    add('k', text.slice(i))
                    i = text.length
                    continue
                }
                cppPattern.lastIndex = i
                const part = cppPattern.exec(text)[0]
                i += part.length
                if (part === '{') state += 2
                if (part === '}') state = state < 5 ? 0 : state - 2
                if (part === '/*') ++state
                add(part.startsWith('//') || part === '/*' ? 'c' : /^["']/.test(part) ? 's' : /^[0-9]/.test(part) ? 'n' : cppWords.has(part) ? 'k' : '', part)
                operand = false
                continue
            }
            const c = text[i]
            if (c === '"') {
                add('s', c)
                ++i
                state = 1
            } else if (c === '/' && text[i + 1] === '/') {
                const after = text[i + 2]
                const overload = text[i - 1] === '(' && after === ')'
                if (overload || (operand && after && (after === '(' || after === '-' || isWord(after)))) {
                    add('', '//')
                    i += 2
                    operand = false
                } else {
                    add('c', text.slice(i))
                    i = text.length
                }
            } else if (c === '/' && text[i + 1] === '*') {
                add('c', '/*')
                i += 2
                state = 2
            } else if (/[0-9]/.test(c)) {
                i += /^[0-9]+(\.[0-9]+)?([eE][+-]?[0-9]+)?/.exec(text.slice(i))[0].length
                while (i < text.length && isWord(text[i])) ++i
                add('n', text.slice(begin, i))
                operand = true
            } else if (isWord(c)) {
                while (i < text.length && isWord(text[i])) ++i
                const word = text.slice(begin, i)
                const member = text[begin - 1] === '.'
                add(!member && keywords.has(word) ? 'k' : text[i] === '(' || (!member && known.has(word)) ? 'f' : '', word)
                operand = true
            } else {
                ++i
                add('↑↓←→'.includes(c) ? 'a' : '', c)
                operand = c === ')' || c === ']'
                if (c === '{' && /(^|[^\w.])extern\s*"cpp"\s*\{$/.test(text.slice(0, i))) state = 3
            }
        }
        return {tokens, state}
    }

    return {line, keywords, known, isWord}
})()
