// 显示 docs 中的文档，只支持其中用到的写法
'use strict'

const Markdown = (() => {
    const escape = text => text.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;')

    const inline = text => text.split(/(`` .*? ``|`[^`]*`)/).map(part => {
        if (/^`` .* ``$/.test(part)) return '<code>' + escape(part.slice(3, -3)) + '</code>'
        if (/^`[^`]*`$/.test(part)) return '<code>' + escape(part.slice(1, -1)) + '</code>'
        return escape(part).replace(/\*\*(.+?)\*\*/g, '<b>$1</b>').replace(/\[([^\]]*)\]\(([^)]*)\)/g, '<a href="$2">$1</a>')
    }).join('')

    // 代码中的 | 不是表格的分隔
    const cells = line => line.replace(/^\s*\||\|\s*$/g, '').match(/(`[^`]*`|\\\||[^|])+/g)?.map(cell => cell.trim().replace(/\\\|/g, '|')) ?? []

    const anchor = title => title.toLowerCase().replace(/[^\p{L}\p{N} _-]/gu, '').replace(/ /g, '-')

    const code = text => {
        let state = 0
        return text.split('\n').map(line => {
            const result = Highlight.line(line, state)
            state = result.state
            return result.tokens.map(([kind, value]) => kind ? `<span class="${kind}">${escape(value)}</span>` : escape(value)).join('')
        }).join('\n')
    }

    function render(text) {
        const lines = text.split('\n')
        const headings = []
        let html = ''
        let i = 0
        while (i < lines.length) {
            const line = lines[i]
            const heading = /^(#+) (.*)/.exec(line)
            const fence = /^```(.*)/.exec(line)
            if (fence) {
                const body = []
                for (++i; i < lines.length && !lines[i].startsWith('```'); ++i) body.push(lines[i])
                ++i
                const source = body.join('\n')
                const isProgram = fence[1].trim() === 'rp'
                html += `<pre>${/^rp/.test(fence[1]) ? code(source) : escape(source)}</pre>`
                if (isProgram) html += `<button class="try" data-code="${escape(source)}">▶ 试一试</button>`
            } else if (heading) {
                const id = anchor(heading[2])
                headings.push({id, level: heading[1].length, title: heading[2].replace(/`/g, '')})
                html += `<h${heading[1].length} id="${escape(id)}">${inline(heading[2])}</h${heading[1].length}>`
                ++i
            } else if (/^\s*\|/.test(line)) {
                const rows = []
                for (; i < lines.length && /^\s*\|/.test(lines[i]); ++i) rows.push(lines[i])
                const row = (line, tag) => '<tr>' + cells(line).map(cell => `<${tag}>${inline(cell)}</${tag}>`).join('') + '</tr>'
                html += '<table>' + row(rows[0], 'th') + rows.slice(2).map(line => row(line, 'td')).join('') + '</table>'
            } else if (/^\s*([-*]|\d+\.) /.test(line)) {
                html += '<ul>'
                while (i < lines.length && /^\s*([-*]|\d+\.) /.test(lines[i])) {
                    let item = lines[i++].replace(/^\s*([-*]|\d+\.) /, '')
                    while (i < lines.length && /^\s+\S/.test(lines[i]) && !/^\s*([-*]|\d+\.) /.test(lines[i])) item += ' ' + lines[i++].trim()
                    html += `<li>${inline(item)}</li>`
                }
                html += '</ul>'
            } else if (!line.trim()) {
                ++i
            } else {
                let paragraph = line
                for (++i; i < lines.length && lines[i].trim() && !/^(#|```|\s*\||\s*[-*] )/.test(lines[i]); ++i) paragraph += '\n' + lines[i]
                html += `<p>${inline(paragraph)}</p>`
            }
        }
        return {html, headings}
    }

    return {render}
})()
