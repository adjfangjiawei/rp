// 在浏览器中预览手机上的界面：node Android/Tests/preview.mjs <rpc-rp> [程序目录]
// 环境变量 PORT、HOST 默认为 8000 和 127.0.0.1。打开网页的人都能执行程序，不要让不信任的人访问
import fs from 'node:fs'
import http from 'node:http'
import os from 'node:os'
import path from 'node:path'
import {assets, createBridge} from './bridge.mjs'

const rpc = path.resolve(process.argv[2] ?? 'Build/bin/rpc-rp')
const root = path.resolve(process.argv[3] ?? fs.mkdtempSync(path.join(os.tmpdir(), 'rp-')))
let page = null    // 显示着的网页，只有最后打开的有效
let early = []     // 网页连接之前的通知
let call = null

// 每次打开网页都重新启动编辑器
function open() {
    call?.close()
    page?.end()
    page = null
    early = []
    const bridge = call = createBridge({root, rpc, emit(event, ...values) {
        if (bridge !== call) return
        const line = `data: ${JSON.stringify([event, ...values])}\n\n`
        if (page) page.write(line)
        else early.push(line)
    }})
}
const types = {'.html': 'text/html', '.css': 'text/css', '.js': 'text/javascript'}
const shim = `<script>
window.android = {call(name, values) {
    const request = new XMLHttpRequest()
    request.open('POST', '/call/' + name, false)
    request.setRequestHeader('x-rp', '1')
    request.send(values)
    return request.responseText
}}
new EventSource('/events').onmessage = event => { const [name, ...values] = JSON.parse(event.data); shell[name](...values) }
</script>`

http.createServer((request, response) => {
    const url = decodeURIComponent(request.url.split('?')[0])
    if (url === '/events') {
        response.writeHead(200, {'content-type': 'text/event-stream', 'cache-control': 'no-store'}).write(':\n\n')
        for (const line of early.splice(0)) response.write(line)
        page = response
    } else if (call && url.startsWith('/call/') && request.method === 'POST' && request.headers['x-rp']) {
        const parts = []
        request.on('data', part => parts.push(part)).on('end', () => {
            response.writeHead(200, {'content-type': 'application/json'}).end(call(url.slice(6), Buffer.concat(parts).toString()))
        })
    } else {
        const file = path.join(assets, url === '/' ? 'index.html' : path.basename(url))
        if (!fs.existsSync(file)) return response.writeHead(404).end()
        const text = fs.readFileSync(file, 'utf8')
        if (url === '/') open()
        response.writeHead(200, {'content-type': types[path.extname(file)] + '; charset=utf-8', 'cache-control': 'no-store'})
        response.end(url === '/' ? text.replace('<script src="shell.js">', shim + '\n$&') : text)
    }
}).listen(process.env.PORT ?? 8000, process.env.HOST ?? '127.0.0.1', () => console.log('程序目录 ' + root))
