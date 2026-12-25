// 在电脑上代替 MainActivity，使编辑器不用手机也能运行。只实现界面用到的请求
import {spawn} from 'node:child_process'
import fs from 'node:fs'
import os from 'node:os'
import path from 'node:path'
import {fileURLToPath} from 'node:url'

export const project = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..')
export const assets = path.join(project, 'Android/assets')

// 安卓安装后从 APK 中解出的内容
const resources = fs.mkdtempSync(path.join(os.tmpdir(), 'rp-resources-'))
for (const [name, target] of [['ide', 'Android/ide'], ['插件', 'Android/插件'], ['示例', 'Example'], ['docs', 'docs']]) {
    fs.symlinkSync(path.join(project, target), path.join(resources, name))
}
process.on('exit', () => fs.rmSync(resources, {recursive: true, force: true}))

// rpc-rp 把编译好的程序放在 ~/.cache/rp（按内容寻址）。用一个固定的家目录复用它，
// 每个用例都用临时 root 的话，编辑器程序每次测试都要重新编译（几十秒）；用例之间互不影响，因为缓存只按内容取用
const cacheHome = path.join(os.tmpdir(), 'rp-ui-cache')
fs.mkdirSync(path.join(cacheHome, '.cache'), {recursive: true})

const types = {png: 'png', jpg: 'jpeg', jpeg: 'jpeg', gif: 'gif', webp: 'webp', bmp: 'bmp', svg: 'svg+xml'}

// root 为程序目录，rpc 为 rpc-rp，emit(事件, 参数…) 通知界面
export function createBridge({root, rpc, emit}) {
    const running = new Map()
    const at = name => {
        const file = path.resolve(root, name)
        if (file !== root && !file.startsWith(root + path.sep)) throw new Error('路径不在程序目录中：' + name)
        return file
    }
    const find = name => {
        if (!running.has(name)) throw new Error('程序已经结束')
        return running.get(name)
    }
    const requests = {
        // name 用来区分各个进程；以 @ 开头的文件在应用自带的内容中
        start(name, directory, options, files) {
            if (running.has(name)) throw new Error(name + ' 已经在运行')
            const begin = Date.now()
            // 与 Runner.java 相同：直接执行 rpc-rp，它把程序编译后运行（检查和 --functions 也一样）
            const extra = {}
            for (const name of ['RP_CLANG', 'RP_LD', 'RP_CXX', 'RP_CXXFLAGS']) if (process.env[name]) extra[name] = process.env[name]
            const child = spawn(rpc, [...options, ...files.map(file => file.startsWith('@') ? path.join(resources, file.slice(1)) : file)],
                {cwd: at(directory), env: {PATH: process.env.PATH, HOME: cacheHome, ...extra}})
            running.set(name, child)
            for (const stream of [child.stdout, child.stderr]) stream.setEncoding('utf8').on('data', text => emit('output', name, text))
            child.stdin.on('error', () => {})
            child.on('close', (code, signal) => {
                running.delete(name)
                emit('exited', name, code ?? {SIGTERM: 143, SIGKILL: 137}[signal] ?? 139, Date.now() - begin)
            })
        },
        send: (name, text) => { find(name).stdin.write(text) },
        end: name => { running.get(name)?.stdin.end() },
        stop: name => { running.get(name)?.kill() },
        write: (name, text) => fs.writeFileSync(at(name), text),
        data: name => `data:image/${types[name.split('.').pop().toLowerCase()]};base64,${fs.readFileSync(at(name)).toString('base64')}`,
        home: () => resources,
        theme() {},
        background() {},
        version: () => /versionName="(.*?)"/.exec(fs.readFileSync(path.join(project, 'Android/AndroidManifest.xml'), 'utf8'))[1]
    }
    for (const name of ['import', 'export', 'share', 'view', 'browse', 'copy']) {
        requests[name] = () => { throw new Error('只能在手机上使用') }
    }
    const call = (name, values) => {
        try {
            return JSON.stringify({value: requests[name](...JSON.parse(values)) ?? null})
        } catch (error) {
            return JSON.stringify({error: error.message})
        }
    }
    call.close = () => { for (const child of running.values()) child.kill() }
    return call
}
