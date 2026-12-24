// 在电脑上代替 MainActivity，使 assets 中的界面不用手机也能运行。只实现界面用到的请求
import {spawn} from 'node:child_process'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'

export const project = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..')
export const assets = path.join(project, 'Android/assets')

// root 为程序目录，rpc 为解释器，emit(事件, 参数…) 通知界面
export function createBridge({root, rpc, emit}) {
    let child = null
    const at = name => {
        const file = path.resolve(root, name)
        if (file !== root && !file.startsWith(root + path.sep)) throw new Error('路径不在程序目录中：' + name)
        return file
    }
    const fresh = name => {
        if (fs.existsSync(at(name))) throw new Error(`“${path.basename(name)}”已经存在`)
        return at(name)
    }
    const launch = (name, option) => spawn(rpc, [option, path.basename(name)], {cwd: path.dirname(at(name)), env: {PATH: process.env.PATH, HOME: root}})
    const requests = {
        list: name => fs.readdirSync(at(name)).filter(item => !item.startsWith('.')).map(item => {
            const info = fs.statSync(path.join(at(name), item))
            return {name: item, directory: info.isDirectory(), size: info.size, time: Math.floor(info.mtimeMs)}
        }),
        read: name => fs.readFileSync(at(name), 'utf8'),
        write: (name, text) => fs.writeFileSync(at(name), text),
        create: name => fs.writeFileSync(fresh(name), ''),
        mkdir: name => fs.mkdirSync(fresh(name)),
        rename: (from, to) => fs.renameSync(at(from), fresh(to)),
        delete: name => fs.rmSync(at(name), {recursive: true}),
        data: name => fs.readFileSync(at(name)).toString('base64'),
        asset(name) {
            const [first] = name.split('/')
            return fs.readFileSync(path.join(first === 'docs' || first === 'Library' ? project : assets, name), 'utf8')
        },
        examples() {
            fs.mkdirSync(at('示例'), {recursive: true})
            for (const name of fs.readdirSync(path.join(project, 'Example'))) fs.copyFileSync(path.join(project, 'Example', name), at('示例/' + name))
        },
        run(name) {
            if (child) throw new Error('已有程序在运行')
            const begin = Date.now()
            child = launch(name, '--live')
            for (const stream of [child.stdout, child.stderr]) stream.setEncoding('utf8').on('data', text => emit('output', text))
            child.stdin.on('error', () => {})
            child.on('close', (code, signal) => {
                child = null
                emit('exited', code ?? {SIGTERM: 143, SIGKILL: 137}[signal] ?? 139, Date.now() - begin)
            })
        },
        send(text) {
            if (!child) throw new Error('程序已经结束')
            child.stdin.write(text)
        },
        end: () => child?.stdin.end(),
        stop: () => child?.kill(),
        check(name) {
            let text = ''
            const checking = launch(name, '--check')
            for (const stream of [checking.stdout, checking.stderr]) stream.setEncoding('utf8').on('data', part => text += part)
            checking.on('close', () => emit('checked', name, text))
        },
        theme() {},
        version: () => /versionName="(.*?)"/.exec(fs.readFileSync(path.join(project, 'Android/AndroidManifest.xml'), 'utf8'))[1]
    }
    for (const name of ['import', 'export', 'share', 'browse', 'copy']) {
        requests[name] = () => { throw new Error('只能在手机上使用') }
    }
    if (!fs.existsSync(at('示例'))) requests.examples()
    return (name, values) => {
        try {
            return JSON.stringify({value: requests[name](...JSON.parse(values)) ?? null})
        } catch (error) {
            return JSON.stringify({error: error.message})
        }
    }
}
