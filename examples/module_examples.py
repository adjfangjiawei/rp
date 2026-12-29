"""模块系统例子（统一入口）：段落/禁令/依赖/环/导出例子、路径探针、参数探针、诊断与跨文件作用域用例。

用法：
  python3 examples/module_examples.py          # 全部正确性套件（每例独立子目录，冷/热两遍）
  python3 examples/module_examples.py --perf   # 额外跑规模性能探针（深嵌套/同根/完全图等，测耗时与 RSS）

构建产物默认取仓库根目录下 build/bin/rpc（相对本脚本位置解析），可用环境变量 RP_RPC 覆盖。
"""
import os, pathlib, shutil, subprocess, sys, tempfile, threading, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
RPC = os.environ.get('RP_RPC') or str(ROOT / 'build' / 'bin' / 'rpc')
BASE = ROOT / 'examples' / '_out' / 'rp-examples'


def make_case(suite, results, default_runs):
    base = BASE / suite

    def case(name, files, args, expect_rc, sub='', runs=None):
        if runs is None:
            runs = default_runs
        d = base / name
        d.mkdir(parents=True, exist_ok=True)
        for fn, txt in files.items():
            p = d / fn
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(txt)
        env = dict(os.environ, RP_MODULE_CACHE=str(d / 'cache'))
        outs = []
        first_err = ''
        rc = None
        for r in range(runs):
            p = subprocess.run([RPC, '--scan'] + [str(d / a) for a in args],
                               capture_output=True, text=True, env=env, timeout=60)
            outs.append(p.stdout)
            err = (p.stderr.strip().splitlines() or [''])[0]
            if r == 0:
                first_err = err
            rc = p.returncode
            if rc != 0:
                break
        ok = rc == expect_rc and sub in first_err and all(o == outs[0] for o in outs)
        results.append(ok)
        print(f"{'OK ' if ok else 'FAIL'} {suite}/{name:34s} rc={rc} {first_err[:120]}")
        return ok

    def run_case(name, files, expect_out, entry='main.rp'):
        # 编译成可执行程序并真跑，断言 stdout（运行期顺序/输出类例子用）
        d = base / name
        d.mkdir(parents=True, exist_ok=True)
        for fn, txt in files.items():
            p = d / fn
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(txt)
        env = dict(os.environ, RP_MODULE_CACHE=str(d / 'cache_run'))
        p = subprocess.run([RPC, str(d / entry), '-o', str(d / 'prog'), '--no-link-stdlib'],
                           capture_output=True, text=True, env=env, timeout=120)
        err = (p.stderr.strip().splitlines() or [''])[0]
        out = ''
        if p.returncode == 0:
            r = subprocess.run([str(d / 'prog')], capture_output=True, text=True, timeout=30)
            out = r.stdout
        ok = p.returncode == 0 and out == expect_out
        results.append(ok)
        print(f"{'OK ' if ok else 'FAIL'} {suite}/{name:34s} out={out!r:.80s} {err[:80]}")
        return ok

    case.run = run_case
    return case


def suite_module(results):
    case = make_case('modex', results, 2)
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
    # priority 块优先级（09.6/16 篇：识别、记录、冲突判定）
    case('prio01-接受', {'主.rp':'module 一:priority 1{}\n'}, ['主.rp'], 0)
    case('prio02-导出子段多位数字', {'主.rp':'module std{↑ module hello:priority 12{}}\n'}, ['主.rp'], 0)
    case('prio03-缺数字', {'主.rp':'module 一:priority {}\n'}, ['主.rp'], 1, 'priority 后应为数字')
    case('prio04-坏关键字', {'主.rp':'module 一:foo 1{}\n'}, ['主.rp'], 1, '只能写 :priority')
    case('prio05-普通变量', {'主.rp':'module 一:priority x{}\n'}, ['主.rp'], 1, 'priority 只能是 const 或字面量')
    case('prio06-同段两块不同值', {'主.rp':'module 一:priority 1{}\nmodule 一:priority 2{}\n'}, ['主.rp'], 0)
    case('prio07-同段同值两次', {'主.rp':'module 一:priority 1{}\nmodule 一:priority 1{}\n'}, ['主.rp'], 0)
    case('prio08-数字后空格续数', {'主.rp':'module 一:priority 1 2{}\n'}, ['主.rp'], 1, "应为 '{'")
    case('prio09-零与多位', {'主.rp':'module 一:priority 0{}\nmodule 二:priority 123{}\n'}, ['主.rp'], 0)
    case('prio10-父子各带priority', {'主.rp':'module std:priority 1{↑ module hello:priority 2{}}\n'}, ['主.rp'], 0)
    case('prio11-跨文件同段同值', {'主.rp':'import M\n','a.rp':'module M:priority 1{}\n','b.rp':'module M:priority 1{}\n'}, ['主.rp','a.rp','b.rp'], 0)
    case('prio12-跨文件同段不同值', {'主.rp':'import M\n','a.rp':'module M:priority 1{}\n','b.rp':'module M:priority 2{}\n'}, ['主.rp','a.rp','b.rp'], 0)
    case('prio13-同段一带一不带', {'主.rp':'module 一:priority 3{}\nmodule 一{}\n'}, ['主.rp'], 0)
    case('prio14-负号拒绝', {'主.rp':'module 一:priority -1{}\n'}, ['主.rp'], 1, 'priority 后应为数字')
    # 设计者例子（2026-12-29 批）
    case.run('user01-模块块顶层书写顺序', {'main.rp':'''module p{ 
    ↑ 面积 {
        a = 100
        print 123
        print a
    }

    ↑ a=10
}
import p

p.面积()
print p.a
'''}, '123\n100\n10\n')
    # print a↑ 按箭头段语义：读外层 a 并自增（04 篇 inc{a↑} 例），输出 11 且外层 a 变 11；
    # 旧预期 10/10 是返回尾规则误吃紧挨的 ↑ 的行为（2026-12-29 修正，见 Parser arrowReturnTail）
    case.run('user02-函数内普通读回退外层', {'main.rp':'''module p{ 
    ↑ a=10
    ↑ 面积 {
        print 123
        print a↑
    }
}
import p

p.面积()
print p.a
'''}, '123\n11\n11\n')
    case.run('user05-冒号强制声明遮蔽extern', {'main.rp':'''module p{ 
    ↑ global a=10
    ↑ 面积 {
        global extern a
        a:=100
        print a
        if random(2)=1{
            a = "你好"
        }else{
            a=true
        }
    }
}
import p

p.面积()
print p.a
p.面积()
print p.a
p.面积()
print p.a
p.面积()
print p.a
'''}, '100\n10\n100\n10\n100\n10\n100\n10\n')
    case.run('user06-from成员导入', {'main.rp':'''module p{ 
    ↑ module q{
        ↑ global a=10
        ↑ 面积 {
            global extern a
            a:=100  a = "你好"
            print a
            if random(2)=1{
                a = "你好"
            }else{
                a=true
            }
        }
    }
}
import p.q as q

import 面积 from q
面积()
'''}, '你好\n')
    case('user03-顶层语句整段报错', {'main.rp':'''module p{ 
    global  ↑ global a=10
    ↑ 面积 {
        print 123
        print a↑
    }
}
import p

p.面积()
print p.a
'''}, ['main.rp'], 1, "无法解析的语句：'global ↑ global a=10'")
    case('user07-from直导依赖守卫', {'main.rp':'''module p{ 
    ↑ module q{
        ↑ global a=10
        ↑ 面积 {
            global extern a
            print a
        }
    }
}
import 面积 from p.q
面积()
'''}, ['main.rp'], 1, '不能单独 import')
    # 全局作用域语句内 := 重声明（03 篇）：写已有外层格，与 = 同效，不建真全局/影子本地
    case.run('user08-模块语句内冒号写外层格', {'main.rp':'''module p{ 
    ↑ a=10
    if 1==1{
        a:=true
    }else{
        a=错误
    }
    print a
}
import p
print p.a
'''}, 'true\ntrue\n')
    case.run('user09-模块语句内冒号else分支', {'main.rp':'''module p{ 
    ↑ a=10
    if 1==2{
        a:=true
    }else{
        a=错误
    }
    print a
}
import p
print p.a
'''}, 'none\nnone\n')
    case.run('user10-用户原例确定分支形', {'main.rp':'''module p{ 
    ↑ 面积 {
        a = 100
    }

    ↑ a=10

    if 1=1{
        a:=true
    }else{
        a=错误
    }
    print a
}
import p

p.面积()
print p.a
'''}, 'true\ntrue\n')
    # forever / 空条件 while（06 篇 6.7）
    case.run('loop01-while空条件循环一次', {'main.rp':'''s=0
while{
 s=1
}
print s
'''}, '1\n')
    case.run('loop02-while空条件体内局部', {'main.rp':'''while{
 x=5
}
print x
'''}, 'none\n')
    case.run('loop03-forever函数内返回退出', {'main.rp':'''f{
 n=0
 forever{
  n=n+1
  if n=3{
   print n
   ↑
  }
 }
 print 9
}
f
'''}, '3\n')
    case.run('loop04-forever作函数名', {'main.rp':'''forever a ↓{
 print a
}
forever(1)
'''}, '1\n')
    case.run('loop05-while空条件嵌套', {'main.rp':'''i=0
while i<2{
 while{
  i=i+1
 }
}
print i
'''}, '2\n')
    # 禁令
    case('ban01-导入自己具名', {'a.rp':'module std{import std}\n'}, ['a.rp'], 1, '不能导入自己')
    case('ban02-导入自己子模块', {'a.rp':'module std{↑ module hello{import std.hello}}\n'}, ['a.rp'], 1, '不能导入自己')
    case('ban03-directparent', {'a.rp':'module std{↑ module hello{import std}}\n'}, ['a.rp'], 1, '祖先模块')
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
    # 深再导出链：成员解析（Resolve）与面求值（Variables/Functions）须迭代实现，
    # 递归版在深度 >12000 时默认栈即段错误（成员导入链幅度最大）。
    def deepchain(shape, n):
        var = shape.startswith('var')
        head = '↑x = false' if var else '↑f {}'
        if shape.endswith('member'):
            m = 'x' if var else 'f'
            body = ''.join(f'↑ module L{i} {{ ↑import R.L{i-1}.{m} }}\n' for i in range(1, n + 1))
        else:
            body = ''.join(f'↑ module L{i} {{ ↑import R.L{i-1} }}\n' for i in range(1, n + 1))
        tail = f'import R.L{n}.x as v\n' if var else f'import R.L{n}.f\n'
        return 'module R {\n↑ module L0 { ' + head + ' }\n' + body + '}\n' + tail
    case('deep03-深变量整模块再导出链16000', {'主.rp': deepchain('varwhole', 16000)}, ['主.rp'], 0, runs=1)
    case('deep04-深函数成员再导出链16000', {'主.rp': deepchain('funcmember', 16000)}, ['主.rp'], 0, runs=1)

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
    case('ban08-子模块导入祖父模块禁止', {'a.rp':'module std{↑ module a{↑ module b{import std}}}\n'}, ['a.rp'], 1, '祖先模块')
    case('ban09-顶层段导入自身文件名', {'主.rp':'import 主\n'}, ['主.rp'], 1, '不能导入自己')
    case('ban10-具名文件顶层段导入自身文件名', {'a.rp':'import a\nmodule std{}\n'}, ['a.rp'], 1, '不能导入自己')
    case('ban11-子模块别名导入自己禁令', {'a.rp':'module std{↑ module hello{h=import std.hello}}\n'}, ['a.rp'], 1, '不能导入自己')
    case('ban12-子模块别名导入直系父禁令', {'a.rp':'module std{↑ module hello{h=import std}}\n'}, ['a.rp'], 1, '祖先模块')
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
    case('cyc07-同文件两段落经第三方互指不误报', {'主.rp':'import std.a\n','a.rp':'module std{↑ module a{import X}\n↑ module b{}}\n','x.rp':'module X{import std.b}\n'}, ['主.rp','a.rp','x.rp'], 0)
    case('cyc08-同文件段落经第三方成环报模块名', {'主.rp':'import std.a\n','a.rp':'module std{↑ module a{import X}\n↑ module b{import X}}\n','x.rp':'module X{import std.b}\n'}, ['主.rp','a.rp','x.rp'], 1, 'std.b')
    case('cyc09-同文件两段落直接互导入成环', {'a.rp':'module std{↑ module a{import std.b}\n↑ module b{import std.a}}\n'}, ['a.rp'], 1, '循环路径')
    case('cyc10-引号自导入成环', {'主.rp':'g=import "主.rp"\n'}, ['主.rp'], 1, '循环路径')
    case('ban15-子模块导入曾祖父模块禁止', {'a.rp':'module std{↑ module a{↑ module b{↑ module c{import std}}}}\n'}, ['a.rp'], 1, '祖先模块')
    case('ban16-子模块导入叔父模块允许', {'a.rp':'module std{↑ module a{↑ module b{import std.c}}\n↑ module c{}}\n'}, ['a.rp'], 0)
    case('ban17-子模块导入堂兄弟模块允许', {'a.rp':'module std{↑ module a{↑ module b{import std.a.c}\n↑ module c{}}}\n'}, ['a.rp'], 0)
    case('ban18-子模块导入堂兄弟的子模块允许', {'a.rp':'module std{↑ module a{↑ module b{import std.a.c.d}\n↑ module c{↑ module d{}}}}\n'}, ['a.rp'], 0)
    case('ban19-子模块别名导入祖父模块禁止', {'a.rp':'module std{↑ module a{↑ module b{h=import std}}}\n'}, ['a.rp'], 1, '祖先模块')
    case('ban20-深层子模块导入直系父模块禁止', {'a.rp':'module std{↑ module a{↑ module b{↑ module c{↑ module d{import std.a.b.c}}}}}\n'}, ['a.rp'], 1, '祖先模块')
    case('ban21-深层子模块导入自己禁止', {'a.rp':'module std{↑ module a{↑ module b{↑ module c{import std.a.b.c}}}}\n'}, ['a.rp'], 1, '不能导入自己')
    case('ban22-顶层段导入本文件声明的模块允许', {'a.rp':'import std\nmodule std{↑ module hello{}}\n'}, ['a.rp'], 0)
    case('ban23-导入未导出的祖先模块仍属禁止', {'a.rp':'module std{module a{↑ module b{import std.a}}}\n'}, ['a.rp'], 1, '祖先模块')
    case('imp01-unimport内层路径后外层根仍可用', {'主.rp':'import std.hello\nunimport std.hello\nunimport std\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)
    case('imp02-unimport内层路径后可重新导入', {'主.rp':'import std.hello\nunimport std.hello\nimport std.hello\n','a.rp':'module std{↑ module hello{}}\n'}, ['主.rp','a.rp'], 0)
    case('imp03-单独↑行之前的声明仍私有', {'主.rp':'import std.a\n','a.rp':'module std{module a{}\n↑\nmodule b{}}\n'}, ['主.rp','a.rp'], 1, '没有公有的')
    case('imp04-单独↑行之后的声明导出', {'主.rp':'import std.b\n','a.rp':'module std{module a{}\n↑\nmodule b{}}\n'}, ['主.rp','a.rp'], 0)
    case('imp05-别名全名导入兄弟子模块允许', {'a.rp':'module std{↑ module 甲{}\n↑ module 乙{h=import std.甲}}\n'}, ['a.rp'], 0)
    case.run('imp06-成员导入带初始化写源格', {'main.rp':'module hello{↑ dog:=false}\nmodule big{\n    ↑ global shared dog=false\n    ↑ f{\n        dog=true\n        import hello.dog as dog=true\n        print dog\n        extern dog=false\n        print dog\n    }\n    ↑ show{print dog}\n}\nimport big\nimport hello\nbig.f()\nbig.show()\nprint hello.dog\nprint big.dog\n'}, 'true\nfalse\nfalse\ntrue\nfalse\n')
    case.run('imp07-整模块导入在前成员导入绑源格', {'main.rp':'module hello{↑ dog:=false}\nimport hello\nflag:=true\nimport hello.dog as dog=flag\nprint dog\nprint hello.dog\n'}, 'true\ntrue\n')
    case.run('imp08-成员导入初始化引用与表达式', {'main.rp':'module hello{↑ dog:=false\n↑ n:=7}\nimport hello\nf{\n    flag:=true\n    import hello.dog as dog=flag\n    print dog\n    import hello.n as n=1+2\n    print n\n    print hello.n\n}\nf()\nprint hello.dog\nprint hello.n\n'}, 'true\n3\n3\ntrue\n3\n')

def suite_pathprobe(results):
    case = make_case('pathprobe', results, 1)
    case('a-共同编译sub乙-bare', {'主.rp':'','甲.rp':'import 乙\n','sub/乙.rp':''}, ['主.rp','甲.rp','sub/乙.rp'], 0)
    case('b-未加载他目录bare(须引号)', {'主.rp':'import 乙\n','sub/乙.rp':''}, ['主.rp'], 1, '找不到模块')
    case('c-g=import引号全路径', {'主.rp':'g=import "sub/乙.rp"\nunimport g\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('d-g=import引号省rp', {'主.rp':'g=import "sub/乙"\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('e-bare引号bindstem', {'主.rp':'import "sub/乙.rp"\nunimport 乙\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('f-g=import乙无引号', {'主.rp':'','甲.rp':'g=import 乙\nunimport g\n','sub/乙.rp':''}, ['主.rp','甲.rp','sub/乙.rp'], 0)
    case('g2-引号跨层相对路径', {'主.rp':'甲=import "x/甲.rp"\n','x/甲.rp':'e=import "../sub/乙.rp"\nunimport e\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('h-已加载别名bare跨文件', {'主.rp':'e=import "sub/乙.rp"\nimport 甲\n','y/甲.rp':'import 乙\nunimport 乙\n','sub/乙.rp':''}, ['主.rp','y/甲.rp'], 0)
    case('i1-引号路径含空格', {'主.rp':'g=import "sub dir/乙.rp"\n','sub dir/乙.rp':''}, ['主.rp'], 0, runs=2)
    case('i2-冷热两遍一致', {'主.rp':'g=import "sub/乙.rp"\n','sub/乙.rp':'module s { ↑ module h {} }\n'}, ['主.rp'], 0, runs=2)
    case('j-字符串未结束', {'主.rp':'g=import "sub/乙.rp\n','sub/乙.rp':''}, ['主.rp'], 1, '字符串没有结束')
    case('k-引号互导入环', {'主.rp':'a=import "x/a1.rp"\n','x/a1.rp':'b=import "a2.rp"\n','x/a2.rp':'a=import "a1.rp"\n'}, ['主.rp'], 1, '循环路径')
    case('l-引号与bare同文件双名', {'主.rp':'g=import "sub/乙.rp"\nimport 乙\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('m-引号路径不存在', {'主.rp':'g=import "sub/不存在.rp"\n'}, ['主.rp'], 1, '找不到模块')
    case('n-bare引号+as', {'主.rp':'import "sub/乙.rp" as e\nunimport e\n','sub/乙.rp':''}, ['主.rp'], 0)
    case('o-=引号+as冲突', {'主.rp':'g=import "sub/乙.rp" as e\n','sub/乙.rp':''}, ['主.rp'], 1, '不能再写 as')
    case('p-具名=import点分形', {'主.rp':'h=import std.hello\nunimport h\n','a.rp':'module std { ↑ module hello {} }\n'}, ['主.rp'], 0)

def suite_arg(results):
    case = make_case('argtest', results, 1)
    case('主无import-unimport乙', {'主.rp':'unimport 乙\n','甲.rp':'','乙.rp':''}, ['主.rp','甲.rp','乙.rp'], 1, '没有导入的模块名')
    case('甲无import-unimport主', {'主.rp':'','甲.rp':'unimport 主\n','乙.rp':''}, ['主.rp','甲.rp','乙.rp'], 1, '没有导入的模块名')
    case('乙无import-unimport甲', {'主.rp':'','甲.rp':'','乙.rp':'unimport 甲\n'}, ['主.rp','甲.rp','乙.rp'], 1, '没有导入的模块名')
    case('主import乙同目录', {'主.rp':'import 乙\n','甲.rp':'','乙.rp':''}, ['主.rp','甲.rp','乙.rp'], 0)
    case('甲import乙跨目录', {'主.rp':'','甲.rp':'import 乙\n','sub/乙.rp':''}, ['主.rp','甲.rp','sub/乙.rp'], 0)
    case('主import乙跨目录', {'主.rp':'import 乙\n','甲.rp':'','sub/乙.rp':''}, ['主.rp','甲.rp','sub/乙.rp'], 0)
    case('乙import甲跨目录反向', {'主.rp':'','sub2/甲.rp':'','乙.rp':'import 甲\n'}, ['主.rp','sub2/甲.rp','乙.rp'], 0)
    case('甲import乙再unimport', {'主.rp':'','甲.rp':'import 乙\nunimport 乙\n','乙.rp':''}, ['主.rp','甲.rp','乙.rp'], 0)
    case('互导入环', {'主.rp':'','甲.rp':'import 乙\n','乙.rp':'import 甲\n'}, ['主.rp','甲.rp','乙.rp'], 1, '循环路径')
    case('甲importstd乙声明', {'主.rp':'','甲.rp':'import std.hello\n','乙.rp':'module std { ↑ module hello {} }\n'}, ['主.rp','甲.rp','乙.rp'], 0)
    case('丙无import-unimport乙', {'主.rp':'','甲.rp':'import 丙\n','乙.rp':'','丙.rp':'unimport 乙\n'}, ['主.rp','甲.rp','乙.rp'], 1, '没有导入的模块名')
    case('丙import乙跨目录', {'主.rp':'','甲.rp':'import 丙\n','sub/乙.rp':'','丙.rp':'import 乙\nunimport 乙\n'}, ['主.rp','甲.rp','sub/乙.rp'], 0)
    case('甲import乙as别名跨目录', {'主.rp':'','甲.rp':'import 乙 as e\nunimport e\n','sub/乙.rp':''}, ['主.rp','甲.rp','sub/乙.rp'], 0)

def suite_diag(results):
    case = make_case('diag', results, 1)
    case('diag-priv-私有成员不能导入', {'a.rp':'module std { module privmod {} }\n', 'main.rp':'import std.privmod\n'}, ['main.rp'], 1, '没有公有的')
    case('diag-pub-导出成员可导入', {'a.rp':'module std { ↑ module pubmod {} }\n', 'main.rp':'import std.pubmod\n'}, ['main.rp'], 0)
    case('diag-privmid-私有中间层', {'a.rp':'module std { module mid { ↑ module leaf {} } }\n', 'main.rp':'import std.mid.leaf\n'}, ['main.rp'], 1, '没有公有的')
    case('diag-aliasun-别名unimport', {'a.rp':'module std { ↑ module pubmod {} }\n', 'main.rp':'import std.pubmod as pm\nunimport pm\n'}, ['main.rp'], 0)
    case('diag-unroot-unimport根名', {'a.rp':'module std { ↑ module pubmod {} }\n', 'main.rp':'import std.pubmod\nunimport std\nimport std.pubmod\n'}, ['main.rp'], 0)
    case('diag-notfound-不存在模块', {'main.rp':'import notfoundmod\n'}, ['main.rp'], 1, '找不到模块')
    case('diag-varreject-变量语句拒绝', {'a.rp':'var x\n','main.rp':'import a\n'}, ['main.rp'], 1, '文件里只能有')
    case('diag-selfimp-自导入', {'a.rp':'import a\n','main.rp':'import a\n'}, ['main.rp'], 1, '不能导入自己')
    case('diag-ring2-文件互导入环', {'a.rp':'import b\n','b.rp':'import a\n','main.rp':'import a\n'}, ['main.rp'], 1, '循环路径')
    case('diag-conf-ab-导出冲突正序', {'a.rp':'module std { ↑ module hello {} }\n','b.rp':'module std { module hello {} }\n','main.rp':''}, ['main.rp','a.rp','b.rp'], 1, '导出标志冲突')
    case('diag-conf-ba-导出冲突反序', {'a.rp':'module std { ↑ module hello {} }\n','b.rp':'module std { module hello {} }\n','main.rp':''}, ['main.rp','b.rp','a.rp'], 1, '导出标志冲突')
    case('diag-toggle-import-unimport往返', {'a.rp':'module std { ↑ module pubmod {} }\n', 'main.rp':'import std.pubmod\nunimport std\nimport std.pubmod\n'}, ['main.rp'], 0)

def suite_scope(results):
    case = make_case('scope', results, 1)
    case('scope-顶层import跨文件unimport', {'主.rp':'import std.h\nimport std.j\n','几何.rp':'','a.rp':'import 几何\nmodule std { ↑ module h {} }\n','b.rp':'unimport 几何\nmodule std { ↑ module j {} }\n'}, ['主.rp'], 1, '没有导入的模块名')
    case('scope-模块内import跨文件unimport', {'主.rp':'import std.h\nimport std.j\n','几何.rp':'','a.rp':'module std { import 几何\n↑ module h {} }\n','b.rp':'unimport 几何\nmodule std { ↑ module j {} }\n'}, ['主.rp'], 1, '没有导入的模块名')
    case('scope-同文件往返基线', {'主.rp':'import std.h\n','几何.rp':'','a.rp':'import 几何\nunimport 几何\nmodule std { ↑ module h {} }\n'}, ['主.rp'], 0)

def run_perf_probes():
    """规模性能探针（整合自原 probe1/probe2）：只测耗时与 RSS，不做正确性断言。"""
    perf_base = BASE / 'perf'
    shutil.rmtree(perf_base, ignore_errors=True)
    perf_base.mkdir(parents=True, exist_ok=True)
    base = perf_base
    def run(name, d, main, mode='scan', timeout=180):
        env=dict(os.environ, RP_MODULE_CACHE=str(d/'cache'))
        cmd=[RPC,'--scan',str(d/main)] if mode=='scan' else [RPC,str(d/main),'-o',str(d/'out.so'),'--no-link-stdlib','--jobs','2']
        t=time.perf_counter(); peak=[0]
        import threading
        p=subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, env=env)
        def watch():
            while p.poll() is None:
                try:
                    for line in open(f'/proc/{p.pid}/status'):
                        if line.startswith('VmRSS:'):
                            peak[0]=max(peak[0], int(line.split()[1])); break
                except Exception: pass
                time.sleep(0.05)
        th=threading.Thread(target=watch); th.start()
        try: _,err=p.communicate(timeout=timeout)
        except subprocess.TimeoutExpired: p.kill(); _,err=p.communicate(); print(f"{name} TIMEOUT>{timeout}s rssMB={peak[0]//1024}"); return
        th.join()
        print(f"{name} rc={p.returncode} {time.perf_counter()-t:.3f}s rssMB={peak[0]//1024} err={(err.strip().splitlines() or [''])[0][:110]}")
    def w(d, files):
        d.mkdir(parents=True, exist_ok=True)
        for n,txt in files.items():
            p=d/n; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(txt if isinstance(txt,bytes) else txt.encode())

    # 1 deep 1M compile (same name)
    d=base/'deep1m'; d.mkdir()
    with open(d/'deep.rp','wb') as f:
        f.write(b'module m {'*1000000); f.write(b'}'*1000000+b'\n')
    run('deep1M_compile', d, 'deep.rp', 'compile', 300)
    shutil.rmtree(d)
    # 2 deep_named 100k
    d=base/'dn100k'; w(d, {'deep.rp': ''.join(f'module n{i} {{' for i in range(100000)) + '}'*100000 + '\n'})
    run('deepnamed100k_compile', d, 'deep.rp', 'compile', 300); shutil.rmtree(d)
    # 3 wide siblings single file 100k children of root
    d=base/'wide100k'; w(d, {'a.rp': 'module root {\n' + ''.join(f'↑ module c{i} {{}}\n' for i in range(100000)) + '}\n'})
    run('widesib100k_compile', d, 'a.rp', 'compile', 300); shutil.rmtree(d)
    # 3b many top-level siblings in one file
    d=base/'top100k'; w(d, {'a.rp': ''.join(f'module top{i} {{}}\n' for i in range(100000))})
    run('topsib100k_compile', d, 'a.rp', 'compile', 300); shutil.rmtree(d)
    # 4 same-root 20k files distinct child, main imports all dotted
    d=base/'sr20k'
    files={f'f{i:05d}.rp': f'module std {{ ↑ module c{i} {{}} }}\n' for i in range(20000)}
    files['main.rp']=''.join(f'import std.c{i}\n' for i in range(20000))
    w(d, files); run('sameroot20k_scan', d, 'main.rp', 'scan', 300); shutil.rmtree(d)
    # 7 toggle 50k
    d=base/'toggle50k'; w(d, {'m0.rp':'', 'main.rp':'import m0\nunimport m0\n'*25000})
    run('toggle50k_scan', d, 'main.rp', 'scan', 120); shutil.rmtree(d)
    # 8 deep dotted repeated import: chain depth200, 5000 imports
    d=base/'deepdotted'
    name='.'.join(f'n{i}' for i in range(200))
    decl=''.join(f'module n{i} {{' for i in range(200)) + '}'*200
    w(d, {'a.rp': decl+'\n', 'main.rp': f'import {name}\n'*5000})
    run('deepdotted200x5000_scan', d, 'main.rp', 'scan', 180); shutil.rmtree(d)
    # 11 long segment names deep 20k (64 chars each)
    d=base/'longname'
    seg='x'*64
    w(d, {'deep.rp': (('module '+seg+' {')*20000) + '}'*20000 + '\n'})
    run('deeplongname20k_compile', d, 'deep.rp', 'compile', 300); shutil.rmtree(d)
    def run2(name, d, main, mode='scan', timeout=600, out=None):
        env=dict(os.environ, RP_MODULE_CACHE=str(d/'cache'))
        cmd=[RPC,'--scan',str(d/main)] if mode=='scan' else [RPC,str(d/main),'-o',str(d/'out.so'),'--no-link-stdlib','--jobs','2']
        outf=open(out,'wb') if out else subprocess.DEVNULL
        t=time.perf_counter(); peak=[0]
        p=subprocess.Popen(cmd, stdout=outf, stderr=subprocess.PIPE, text=True, env=env)
        def watch():
            while p.poll() is None:
                try:
                    for line in open(f'/proc/{p.pid}/status'):
                        if line.startswith('VmRSS:'): peak[0]=max(peak[0], int(line.split()[1])); break
                except Exception: pass
                time.sleep(0.05)
        th=threading.Thread(target=watch); th.start()
        try: _,err=p.communicate(timeout=timeout)
        except subprocess.TimeoutExpired: p.kill(); _,err=p.communicate(); print(f"{name} TIMEOUT>{timeout}s rssMB={peak[0]//1024}"); return
        th.join(); print(f"{name} rc={p.returncode} {time.perf_counter()-t:.2f}s rssMB={peak[0]//1024} err={(err.strip().splitlines() or [''])[0][:100]}")
    base = perf_base
    # tourn1000 (maximal dag: m_i imports m_0..m_{i-1})
    d=base/'tourn1000'; shutil.rmtree(d, ignore_errors=True); d.mkdir(parents=True)
    for i in range(1000): (d/f'm{i}.rp').write_text(''.join(f'import m{j}\n' for j in range(i)))
    (d/'main.rp').write_text(''.join(f'import m{i}\n' for i in range(1000)))
    run2('TOURN1000_SCAN', d, 'main.rp', 'scan', 600, out=str(perf_base/'tourn1000.scan'))
    print('scan bytes', pathlib.Path('/home/user/tourn1000.scan').stat().st_size)
    shutil.rmtree(d)
    # chain100k scan
    d=base/'chain100k'; shutil.rmtree(d, ignore_errors=True); d.mkdir(parents=True)
    for i in range(100000): (d/f'm{i}.rp').write_text(f'import m{i+1}\n' if i+1<100000 else '')
    (d/'main.rp').write_text('import m0\n')
    run2('CHAIN100K_SCAN', d, 'main.rp', 'scan', 600, out=str(perf_base/'chain100k.scan'))
    print('scan bytes', pathlib.Path('/home/user/chain100k.scan').stat().st_size)
    shutil.rmtree(d)

def suite_keydims(results):
    # M6 键维度：-O 级别与 --target 进配置/对象键（键随参数变化），空 IR 对象字节不变；同参数重跑键一致。
    import hashlib
    base = BASE / 'keydims' / 'proj'
    base.mkdir(parents=True, exist_ok=True)
    (base / 'main.rp').write_text('import std.hello\n')
    (base / 'a.rp').write_text('module std { ↑ module hello {} }\n')

    def trial(tag, flags):
        cache = BASE / 'keydims' / f'cache-{tag}'
        env = dict(os.environ, RP_MODULE_CACHE=str(cache))
        s = subprocess.run([RPC, '--scan', str(base / 'main.rp')] + flags,
                           capture_output=True, text=True, env=env, timeout=60)
        keys = sorted(l.split()[-1] for l in s.stdout.splitlines() if l.startswith('cache-key'))
        c = subprocess.run([RPC, str(base / 'main.rp'), '-o', str(BASE / 'keydims' / f'{tag}.so'),
                            '--no-link-stdlib'] + flags, capture_output=True, text=True, env=env, timeout=60)
        objs = {q.name: hashlib.md5(q.read_bytes()).hexdigest() for q in sorted(cache.glob('*.o'))}
        ok = s.returncode == 0 and c.returncode == 0 and len(keys) == 2 and len(objs) == 2
        return keys, objs, ok

    k_def, o_def, ok1 = trial('default', [])
    k_o0, o_o0, ok2 = trial('O0', ['-O0'])
    k_o1, o_o1, ok_o1 = trial('O1', ['-O1'])
    k_o2, o_o2, ok3 = trial('O2', ['-O2'])
    k_tg, o_tg, ok4 = trial('target', ['--target=aarch64-linux-gnu'])
    k_o2b, o_o2b, ok5 = trial('O2again', ['-O2'])
    checks = [
        ('默认即O0且各级键互异', ok1 and ok2 and ok_o1 and ok3 and ok4 and k_def == k_o0 and len({tuple(k_def), tuple(k_o1), tuple(k_o2), tuple(k_tg)}) == 4),
        ('同参数重跑键一致', ok5 and k_o2b == k_o2 and set(o_o2b) == set(o_o2)),
        ('对象字节不随参数变', ok1 and ok2 and ok_o1 and ok3 and ok4 and len({*o_def.values(), *o_o0.values(), *o_o1.values(), *o_o2.values(), *o_tg.values()}) == 1),
    ]
    for name, ok in checks:
        results.append(ok)
        print(f"{'OK ' if ok else 'FAIL'} {'keydims/' + name:34s}")


def suite_globindex(results):
    # 跨运行全局模块名索引（ModuleIndex）+ 只问名扫描回退（NameOnlyScan）：落盘全名与 stem、
    # 热跑不重写索引、坏条目/坏版本整表回退、源码不可读走接口提示、删源文件索引不幻影。
    base = BASE / 'globindex'
    proj = base / 'proj'
    proj.mkdir(parents=True, exist_ok=True)
    (proj / '主程序.rp').write_text('import std.hello\nimport 几何\n')
    (proj / '几何.rp').write_text('')
    (proj / '标准.rp').write_text('module std { ↑ module hello {} }\n')
    cache = base / 'cache'
    env = dict(os.environ, RP_MODULE_CACHE=str(cache))

    def scan(projdir, envmap):
        p = subprocess.run([RPC, '--scan', str(projdir / '主程序.rp')],
                           capture_output=True, text=True, env=envmap, timeout=60)
        return p.returncode, p.stdout, p.stderr

    rc1, out1, _ = scan(proj, env)
    idxfiles = list(cache.rglob('global-module-index.txt'))
    idx = idxfiles[0] if idxfiles else None
    idxtext = idx.read_text() if idx else ''
    stdpath = str((proj / '标准.rp').resolve())
    c1 = rc1 == 0 and idx is not None and ('std.hello\t' + stdpath + '\t') in idxtext and ('标准\t' + stdpath + '\t') in idxtext
    ino1 = idx.stat().st_ino if idx else -1
    rc2, out2, _ = scan(proj, env)
    c2 = rc2 == 0 and out2 == out1 and idx is not None and idx.stat().st_ino == ino1
    # 坏哈希条目：回退旧发现路径，结果不变（且登记自愈）
    if idx:
        lines = idx.read_text().splitlines()
        for i, ln in enumerate(lines):
            f = ln.split('\t')
            if len(f) == 5 and f[0] == 'std.hello':
                f[2] = 'deadbeefdeadbeef'
                lines[i] = '\t'.join(f)
        idx.write_text('\n'.join(lines) + '\n')
    rc3, out3, _ = scan(proj, env)
    c3 = rc3 == 0 and out3 == out1
    # 版本头不符：整表作废回退
    if idx:
        lines = idx.read_text().splitlines()
        lines[0] = 'rp-global-module-index 99'
        idx.write_text('\n'.join(lines) + '\n')
    rc4, out4, _ = scan(proj, env)
    c4 = rc4 == 0 and out4 == out1
    # 源码不可读：目录只问名走接口模块段提示 + 账本命中加载
    target = proj / '标准.rp'
    target.chmod(0o000)
    try:
        rc5, out5, _ = scan(proj, env)
    finally:
        target.chmod(0o644)
    c5 = rc5 == 0 and out5 == out1
    # 删源文件：索引不得幻影命中（独立 proj/cache）
    proj2 = base / 'proj2'
    proj2.mkdir(parents=True, exist_ok=True)
    (proj2 / '主程序.rp').write_text('import std.hello\n')
    (proj2 / '标准.rp').write_text('module std { ↑ module hello {} }\n')
    env2 = dict(os.environ, RP_MODULE_CACHE=str(base / 'cache2'))
    rc6a, _, _ = scan(proj2, env2)
    (proj2 / '标准.rp').unlink()
    rc6, out6, err6 = scan(proj2, env2)
    c6 = rc6a == 0 and rc6 == 1 and '找不到模块 std.hello' in err6
    checks = [
        ('首跑索引落盘含全名与stem', c1),
        ('热跑输出不变且索引零重写', c2),
        ('坏哈希条目回退旧发现', c3),
        ('坏版本整表作废回退', c4),
        ('源码不可读走接口提示', c5),
        ('删源文件索引不幻影', c6),
    ]
    for name, ok in checks:
        results.append(ok)
        print(f"{'OK ' if ok else 'FAIL'} {'globindex/' + name:34s}")


def suite_dirmaps(results):
    # 目录发现映射延迟落盘：多目录冷跑后 directory.tsv 已在 resolve 收尾落盘（两目录键齐）；
    # 热跑改一目录增删文件（指纹变）仍可重扫发现新模块。回归锁 directoryMapsDirty_ 收尾统一写。
    base = BASE / 'dirmaps'
    cache = base / 'cache'
    env = dict(os.environ, RP_MODULE_CACHE=str(cache))
    dirs = []
    for di in range(2):
        dd = base / f'd{di}'
        dd.mkdir(parents=True, exist_ok=True)
        (dd / 'f0.rp').write_text(f'module F{di}{{↑x:=true}}\n')
        (dd / 'f9.rp').write_text(f'module Mod{di}{{↑x:=true\n↑ f{{}}}}\n')
        (dd / 'main.rp').write_text(f'import Mod{di}\nMod{di}.f()\n')
        dirs.append(dd)

    def scan(entries):
        p = subprocess.run([RPC, '--scan'] + [str(e) for e in entries],
                           capture_output=True, text=True, env=env, timeout=60)
        return p.returncode, p.stdout, p.stderr

    entries = [d / 'main.rp' for d in dirs]
    rc1, out1, _ = scan(entries)
    dtsv = list(cache.rglob('directory.tsv'))
    text = dtsv[0].read_text() if dtsv else ''
    c1 = rc1 == 0 and bool(dtsv) and all(str(d.resolve()) in text for d in dirs)
    # 名为 *.rp 的目录不是常规文件：条目收集与指纹都须剔除，热跑输出与冷跑一致
    (dirs[0] / 'ghost.rp').mkdir(parents=True, exist_ok=True)
    rc1b, out1b, _ = scan(entries)
    c1b = rc1b == 0 and out1b == out1
    # 热跑：d1 新增文件声明 NewMod 并改入口引用（指纹变化触发该目录重扫建图）
    (dirs[1] / 'new.rp').write_text('module NewMod{↑y:=true\n}\n')
    (dirs[1] / 'main.rp').write_text('import Mod1\nimport NewMod\nMod1.f()\nNewMod.y=false\n')
    rc2, out2, _ = scan(entries)
    c2 = rc2 == 0 and 'NewMod' in out2
    checks = [
        ('冷跑收尾落盘含两目录键', c1),
        ('名为.rp的目录不扰发现', c1b),
        ('指纹变化热跑发现新模块', c2),
    ]
    for name, ok in checks:
        results.append(ok)
        print(f"{'OK ' if ok else 'FAIL'} {'dirmaps/' + name:34s}")


SUITES = [
    ('模块例子', suite_module),
    ('路径探针', suite_pathprobe),
    ('参数探针', suite_arg),
    ('诊断', suite_diag),
    ('作用域补充', suite_scope),
    ('键维度', suite_keydims),
    ('全局索引', suite_globindex),
    ('目录映射', suite_dirmaps),
]


def main():
    perf = '--perf' in sys.argv[1:]
    shutil.rmtree(BASE, ignore_errors=True)
    BASE.mkdir(parents=True, exist_ok=True)
    results = []
    for label, fn in SUITES:
        before = len(results)
        fn(results)
        print(f'[{label}] {sum(results[before:])}/{len(results) - before}')
    print(f"TOTAL {sum(results)}/{len(results)} ALL_OK={all(results)}")
    if perf:
        run_perf_probes()
    sys.exit(0 if all(results) else 1)


if __name__ == '__main__':
    main()
