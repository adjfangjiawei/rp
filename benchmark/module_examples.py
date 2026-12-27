import subprocess, os, shutil, pathlib
RPC=str(pathlib.Path(__file__).resolve().parent.parent/'build'/'bin'/'rpc')  # 相对仓库根目录的构建产物
base=pathlib.Path('/tmp/modexamples'); shutil.rmtree(base, ignore_errors=True)
results=[]
def case(name, files, args, expect_rc, sub=''):
    d=base/name; d.mkdir(parents=True)
    for fn,txt in files.items():
        p=d/fn; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(txt)
    env=dict(os.environ, RP_MODULE_CACHE=str(d/'cache'))
    outs=[]
    rc=None; err=''
    for _ in range(2):
        p=subprocess.run([RPC,'--scan']+[str(d/a) for a in args], capture_output=True, text=True, env=env, timeout=60)
        rc=p.returncode; outs.append(p.stdout)
        err=(p.stderr.strip().splitlines() or [''])[0]
        if rc!=0: break
    ok = rc==expect_rc and sub in err and outs[0]==outs[-1]
    results.append(ok)
    print(f"{'OK ' if ok else 'FAIL'} {name:36s} rc={rc} {err[:120]}")
    return ok

G={'几何.rp':''}
# 段落隔离
case('seg01-同文件两段落跨段unimport', {'主.rp':'module 一{import 几何}\nmodule 二{unimport 几何}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
case('seg02-同段落往返', {'主.rp':'module 一{import 几何\nunimport 几何}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg03-嵌套子段落unimport父段落名', {'主.rp':'module 一{import 几何\nmodule 子{unimport 几何}}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
case('seg04-跨文件同模块段落unimport', {'a.rp':'module M{import 几何}\n','b.rp':'module M{unimport 几何}\n',**G}, ['a.rp','b.rp','几何.rp'], 1, '没有导入的模块名')
case('seg05-顶层段导入模块段unimport', {'主.rp':'import 几何\nmodule M{unimport 几何}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
case('seg06-同名绑定两段落各一份', {'主.rp':'module 一{import 几何}\nmodule 二{import 几何}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg07-同别名两段落指不同模块', {'主.rp':'module 一{g=import 几何}\nmodule 二{g=import 乙}\n','几何.rp':'','乙.rp':''}, ['主.rp','几何.rp','乙.rp'], 0)
case('seg08-同段落别名冲突', {'主.rp':'module 一{g=import 几何\ng=import 乙}\n','几何.rp':'','乙.rp':''}, ['主.rp','几何.rp','乙.rp'], 1, '已定义')
case('seg09-引号段落往返冷热两遍', {'主.rp':'module 一{g=import "几何.rp"\nunimport g}\n',**G}, ['主.rp'], 0)
case('seg10-引号跨段unimport冷热两遍', {'主.rp':'module 一{g=import "几何.rp"}\nmodule 二{unimport g}\n',**G}, ['主.rp'], 1, '没有导入的模块名')
# 禁令
case('ban01-导入自己具名', {'a.rp':'module std{import std}\n'}, ['a.rp'], 1, '不能导入自己')
case('ban02-导入自己子模块', {'a.rp':'module std{↑ module hello{import std.hello}}\n'}, ['a.rp'], 1, '不能导入自己')
case('ban03-directparent', {'a.rp':'module std{↑ module hello{import std}}\n'}, ['a.rp'], 1, '直系父模块')
case('ban04-兄弟子模块全名导入', {'a.rp':'module std{↑ module 甲{}\n↑ module 乙{import std.甲}}\n'}, ['a.rp'], 0)
case('ban05-兄弟子模块短名导入', {'a.rp':'module std{↑ module 甲{}\n↑ module 乙{import 甲}}\n'}, ['a.rp'], 1, '找不到')
case('ban06-导入单个成员名无效', {'a.rp':'module M{}\n','主.rp':'import M.x\n'}, ['主.rp','a.rp'], 1, '')
case('ban07-父模块导入子模块全名', {'a.rp':'module std{↑ module 甲{import std.甲}}\n'}, ['a.rp'], 1, '不能导入自己')
# 依赖求值(M3)
case('dep01-点分依赖内坏unimport被求值', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{unimport 几何}}\n',**G}, ['主.rp'], 1, '没有导入的模块名')
case('dep02-点分依赖内导入链', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{import 几何}}\n','几何.rp':'import 乙\n','乙.rp':''}, ['主.rp'], 0)
case('dep03-点分依赖回指主文件成环', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{import 主}}\n'}, ['主.rp'], 1, '循环路径')
case('dep04-具名依赖内坏unimport被求值', {'主.rp':'import std\n','a.rp':'module std{unimport 几何}\n',**G}, ['主.rp'], 1, '没有导入的模块名')
# 环
case('cyc01-三文件间接环', {'甲.rp':'import 乙\n','乙.rp':'import 丙\n','丙.rp':'import 甲\n'}, ['甲.rp','乙.rp','丙.rp'], 1, '循环路径')
case('cyc02-点分间接环', {'主.rp':'import A\n','a.rp':'module A{import B}\n','b.rp':'module B{import C}\n','c.rp':'module C{import A}\n'}, ['主.rp','a.rp','b.rp','c.rp'], 1, '循环路径')
case('cyc03-同模块两文件段落声明不误报', {'主.rp':'import M\n','a.rp':'module M{}\n','b.rp':'module M{}\n'}, ['主.rp','a.rp','b.rp'], 0)
# 导出
case('exp01-未导出子模块外部导入', {'主.rp':'import std.hello\n','a.rp':'module std{module hello{}}\n'}, ['主.rp','a.rp'], 1, '没有公有的')
case('exp02-已导出子模块外部导入', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)
# 深嵌套段落
deep=''.join(f'module m{i}{{ ' for i in range(50))
case('deep01-深段落内导入往返', {'主.rp':deep+'import 几何\nunimport 几何'+' }'*50+'\n',**G}, ['主.rp','几何.rp'], 0)
case('deep02-深段落跨层unimport', {'主.rp':'module 外{import 几何\n'+''.join(f'module m{i}{{ ' for i in range(50))+'unimport 几何'+' }'*50+'}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
print(f"TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}")
