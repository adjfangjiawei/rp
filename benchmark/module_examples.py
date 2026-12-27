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

# 追加覆盖：段落/禁令/依赖/导出组合
case('seg11-三级嵌套段落往返', {'主.rp':'module a{module b{module c{import 几何\nunimport 几何}}}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg12-孙段落导入父段落名unimport', {'主.rp':'module a{module b{module c{unimport 几何}}}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
case('seg13-as别名段落往返', {'主.rp':'module 一{import 几何 as g\nunimport g}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg14-等号别名段落往返', {'主.rp':'module 一{g=import 几何\nunimport g}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg15-点分导入后同段落unimport根', {'主.rp':'module 一{import std.hello\nunimport std}\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)
case('seg16-点分导入后异段落unimport根', {'主.rp':'module 一{import std.hello}\nmodule 二{unimport std}\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 1, '没有导入的模块名')
case('seg17-同段落重复导入同一模块', {'主.rp':'module 一{import 几何\nimport 几何}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg18-同段落unimport两次', {'主.rp':'module 一{import 几何\nunimport 几何\nunimport 几何}\n',**G}, ['主.rp','几何.rp'], 1, '没有导入的模块名')
case('seg19-同段落unimport后重新导入', {'主.rp':'module 一{import 几何\nunimport 几何\nimport 几何}\n',**G}, ['主.rp','几何.rp'], 0)
case('seg20-顶层段与具名段同文件共存往返', {'主.rp':'import 几何\nmodule M{import 乙\nunimport 乙}\nunimport 几何\n','几何.rp':'','乙.rp':''}, ['主.rp','几何.rp','乙.rp'], 0)
case('seg21-百段落各导入各移除', {'主.rp':''.join(f'module s{i}{{import 几何\nunimport 几何}}\n' for i in range(100)),**G}, ['主.rp','几何.rp'], 0)
case('seg22-千次导入移除toggle', {'主.rp':'module 一{'+'import 几何\nunimport 几何\n'*500+'}\n',**G}, ['主.rp','几何.rp'], 0)
case('ban08-导入祖父模块允许', {'a.rp':'module std{↑ module a{↑ module b{import std}}}\n'}, ['a.rp'], 0)
case('ban09-顶层段导入自身文件名', {'主.rp':'import 主\n'}, ['主.rp'], 1, '不能导入自己')
case('ban10-具名文件顶层段导入自身文件名', {'a.rp':'import a\nmodule std{}\n'}, ['a.rp'], 1, '不能导入自己')
case('ban11-子模块别名导入自己禁令', {'a.rp':'module std{↑ module hello{h=import std.hello}}\n'}, ['a.rp'], 1, '不能导入自己')
case('ban12-子模块别名导入直系父禁令', {'a.rp':'module std{↑ module hello{h=import std}}\n'}, ['a.rp'], 1, '直系父模块')
case('ban13-父段落导入子模块全名', {'a.rp':'module std{↑ module hello{import std.hello}}\n'}, ['a.rp'], 1, '不能导入自己')
case('ban14-导入不存在成员', {'a.rp':'module std{↑ module hello{}}\n','主.rp':'import std.不存在\n'}, ['主.rp','a.rp'], 1, '')
case('dep05-依赖内段落隔离坏unimport', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{import 几何}\n↑ module other{unimport 几何}}\n',**G}, ['主.rp'], 1, '没有导入的模块名')
case('dep06-依赖内自导入禁令被求值', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{import std.hello}}\n'}, ['主.rp'], 1, '不能导入自己')
case('dep07-依赖链五级点分', {'主.rp':'import L1\n','f1.rp':'module L1{import L2}\n','f2.rp':'module L2{import L3}\n','f3.rp':'module L3{import L4}\n','f4.rp':'module L4{import L5}\n','f5.rp':'module L5{}\n'}, ['主.rp'], 0)
case('dep08-菱形依赖共享子依赖', {'主.rp':'import A\nimport B\n','a.rp':'module A{import C}\n','b.rp':'module B{import C}\n','c.rp':'module C{}\n'}, ['主.rp'], 0)
case('dep09-依赖内引号导入', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{g=import "sub/乙.rp"\nunimport g}}\n','sub/乙.rp':''}, ['主.rp'], 0)
case('dep10-依赖内找不到模块', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{import 不存在的模块}}\n'}, ['主.rp'], 1, '找不到模块')
case('cyc04-引号与点分混合环', {'主.rp':'import std.hello\n','a.rp':'module std{↑ module hello{g=import "主.rp"}}\n'}, ['主.rp'], 1, '循环路径')
case('cyc05-四模块间接环', {'主.rp':'import A\n','a.rp':'module A{import B}\n','b.rp':'module B{import C}\n','c.rp':'module C{import D}\n','d.rp':'module D{import A}\n'}, ['主.rp'], 1, '循环路径')
case('cyc06-菱形不是环', {'主.rp':'import A\nimport B\n','a.rp':'module A{import C}\n','b.rp':'module B{import C}\n','c.rp':'module C{import D}\n','d.rp':'module D{}\n'}, ['主.rp'], 0)
case('exp03-层层导出全名导入', {'主.rp':'import std.a.b\n','a.rp':'module std{↑ module a{↑ module b{}}}\n'}, ['主.rp','a.rp'], 0)
case('exp04-中间层未导出全名导入', {'主.rp':'import std.a.b\n','a.rp':'module std{module a{↑ module b{}}}\n'}, ['主.rp','a.rp'], 1, '没有公有的')
case('exp05-内层未导出全名导入', {'主.rp':'import std.a.b\n','a.rp':'module std{↑ module a{module b{}}}\n'}, ['主.rp','a.rp'], 1, '没有公有的')
case('exp06-section单独↑行导出子模块', {'主.rp':'import std.hello\n','a.rp':'module std{\n↑\nmodule hello{}\n↑\n}\n'}, ['主.rp','a.rp'], 0)
case('exp07-父段落导入未导出子模块', {'a.rp':'module std{module hello{}\nimport std.hello}\n','主.rp':'import std\n'}, ['主.rp','a.rp'], 0)
case('exp08-父段落穿透两级未导出子模块导入', {'a.rp':'module std{module a{module b{}}\nimport std.a.b}\n','主.rp':'import std\n'}, ['主.rp','a.rp'], 0)
case('misc01-同根多子模块逐个点分导入', {'主.rp':'import std.a\nimport std.b\nimport std.c\n','a.rp':'module std{↑ module a{}\n↑ module b{}\n↑ module c{}}\n'}, ['主.rp','a.rp'], 0)
case('misc02-同根多文件子模块合并导入', {'主.rp':'import std.a\nimport std.b\n','a.rp':'module std{↑ module a{}}\n','b.rp':'module std{↑ module b{}}\n'}, ['主.rp','a.rp','b.rp'], 0)
case('misc03-别名点分导入后unimport别名', {'主.rp':'h=import std.hello\nunimport h\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)
case('misc04-无别名点分导入unimport内层路径', {'主.rp':'import std.hello\nunimport std.hello\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)

print(f"TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}")
