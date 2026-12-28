## 8. `bind`

`bind` 让多个位置共用同一份内容，改任意一处，其他各处都会变。变量、对象的键名、对象的值、数组元素都可以绑定。

### 8.1 绑定到变量

左侧指什么，就绑定什么：

| 写法 | 绑定到 |
|---|---|
| `a."hello" bind b` | 键名 |
| `a["hello"] bind b` | 键的值 |
| `a[0] bind b`、`a["hello"][0] bind b` | 数组元素 |
| `a bind b` | 整个变量 |

```rp
json a{"hello":5}
a."hello" bind k print k // => hello
k="dog" print a // => {"dog":5}
a["dog"] bind v v↑ print a // => {"dog":6}
a["dog"]=9 print v // => 9
```

左侧已存在时，右侧取左侧的内容；左侧的值不存在时，新建并取右侧的内容：

```rp
b=5 json a{"hello":5} a["hello"] bind b print a // => {"hello":5}
b↑ print a // => {"hello":6}
```

右侧也可以是路径，如 `a["x"] bind b["y"]`，但不能指向键名。

### 8.2 绑定到数组或对象

`a["hello"] bind [b,1]` 把右侧放入 `a["hello"]`，其中的变量保持绑定。嵌套在里面的数组和对象同样如此；`b+1` 这样的表达式只取当时的结果。

```rp
b=5 a["hello"] bind [b,1]
b↑ print a // => {"hello":[6,1]}
a["hello"][0]=9 print b // => 9
a["hello"][5] bind c c=3 print a // => {"hello":[9,1,0,0,0,3]}
a["hello"] bind {"x":b,"y":[b,b+1]} b=7 print a // => {"hello":{"x":7,"y":[7,10]}}
```

### 8.3 在 JSON 内部绑定

数组元素、对象的值、键前（`bind` 键）都可以写 `bind`。JSON 从上到下、由外到内逐层求值：没有 `bind` 的取变量当时的值，之后不再变化；有 `bind` 的也取当时的值，但之后跟着变。

```rp
b="x" json a{bind b:{"x":bind b}} print a // => {"x":{"x":"x"}}
b="y" print a // => {"y":{"x":"y"}}
json c[b,bind b] b="z" print c // => ["y","z"]
```

键只有引号键（固定文本、与变量无关）与 `bind` 键两种；未加引号的键不再取同名变量的值。要绑定键就写 `{bind b:c}`，键文本取 b 当时的值并跟着 b 变。

### 8.4 递归

绑定可以包含自身，之后能无限逐层进入。打印时，回到外层的部分写作 `{...}` 或 `[...]`：

```rp
json a{"n":1} a["hello"] bind [a,a]
print a // => {"n":1,"hello":[{...},{...}]}
a["hello"][0]["hello"][1]["n"]=7 print a["n"] // => 7
```

### 8.5 解除与复制

`unbind x` 使 x 不再与别处共用内容：x 的值不变，但从此有自己的一份，其他几处之间仍然绑定。x 可以是变量，也可以是其中的一项，写法与 `bind` 左侧相同；`a."键"` 指键名：

```rp
json a{"x":1} a["x"] bind b a["x"] bind c
unbind b b=5 print a // => {"x":1}
c=2 print a print b // => {"x":2}
// => 5
k="甲" json p{bind k:1} unbind p."甲" k="乙" print p // => {"甲":1}
```

x 没有与别处共用时什么也不变，它里面各项的绑定仍然有效；x 与别处共用时，得到的副本与 `c=a` 相同。

- `c=a` 得到独立的副本，与 a 及绑定到 a 的变量完全断绝、互不影响；`bind` 的部分也不例外，副本内部不再有任何绑定关系，只有具体值（绑定只决定构造期间各项跟随变量的变化，见 8.3）。
- 绑定的键名仍须能作键名：改成 null、数组、对象或同一对象中已有的键名会报错。
- a 被整体赋值后，原来绑定到其内部的 b 保留最后的值。绑定到同一处的几个变量之间仍然同步。

```rp
json a{"x":1} a["x"] bind b c=a b=2 print c // => {"x":1}
a=0 b↑ print b // => 3
print a // => 0
```

### 8.6 堆指针

堆变量（`*` 声明）、`new`、`address(…)`、`getaddress(…)`、`unsafe`、`weak`、`unique`、`delete` 见第 18 篇，不再在这里重复。
