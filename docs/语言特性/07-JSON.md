## 7. JSON

`json a{...}` 与 `a={...}` 等价。值可以是任意表达式；`json a[...]` 是数组，`json a{...}` 的 `{}` 内也可以是单个其他 JSON。

```rp
json a{"n":1.5,"l":[1,true,null]} print a // => {"n":1.5,"l":[1,true,null]}
json a[1,2] print a // => [1,2]
json a{[1,2]} print a // => [1,2]
a="hello";json a{"old":a} print a // => {"old":"hello"}
```

加引号的键重复时以最后一次为准。JSON 按值复制，`b=a` 之后修改 a 不影响 b。嵌套最多 1000 层。

### 7.1 键名

加引号的键是固定的名字。**不加引号的键取同名变量的值作为键名**，称为变量键。它是否与变量绑定，取决于变量是否早已存在：

| 写法 | 键名 | 与变量 |
|---|---|---|
| `{hello:5}`，hello 在此第一次出现 | `""`（匿名键） | 由这个键声明 hello，并绑定 |
| `{hello:5}`，hello 早已存在 | hello 当时的值 | 不绑定，之后互不影响 |
| `{bind hello:5}` | hello 当时的值 | 绑定 |

```rp
a={hello:5} hello="x" print a // => {"x":5}
b={hello:5} hello="y" print b // => {"x":5}
c={bind hello:5} hello="z" print c // => {"z":5}
```

可以有多个匿名键。变量的值是数字时，打印为文本键名。

注意变量只在第一次出现时声明：循环中第二次执行 `{hello:5}` 时，hello 已经存在，不再绑定。需要每次都绑定时写 `bind`。

### 7.2 `a.hello`

先匹配变量键，再匹配普通键。只有与变量绑定的键，`a.hello` 才指键名，其余都指值：

| a | `a.hello` 指 | 读取 | `a.hello="world"` 之后 |
|---|---|---|---|
| `{hello:5}`，hello 第一次出现 | **键名** | `""` | `{"world":5}` |
| `{bind hello:5}`，hello 为 `"k"` | **键名** | `k` | `{"world":5}` |
| `{hello:5}`，hello 早已是 `"k"` | **值** | `5` | `{"k":"world"}` |
| `{"hello":5}` | **值** | `5` | `{"hello":"world"}` |

```rp
a={hello:5},a.hello="world" print a // => {"world":5}
print a.hello // => world
print hello // => world
print a.world // => 5
b={hello:5},b.hello="dog" print b // => {"world":"dog"}
c={"hello":5},c.hello="world" print c // => {"hello":"world"}
```

### 7.3 结尾的 `:` 表示改值

`a.hello="world":` 总是修改值，键名不变，绑定也不变，之后可以再命名：

```rp
a={hello:5},a.hello="world": print a // => {"":"world"}
a.hello="kkkk" print a // => {"kkkk":"world"}
```

### 7.4 `a."hello"` 总是指键名

```rp
a={"hello":5} print a."hello" // => hello
a."hello"="dog" print a // => {"dog":5}
```

键不存在时取缺省值，不会报错：读到 `""`，改名则新建一个值为 `0` 的键。

```rp
a={} print a."x"=="" // => true
a."x"="dog" print a // => {"dog":0}
```

改成已存在的键名会报错，匿名键除外。

### 7.5 嵌套、数组与新增

```rp
a={"x":{"l":[3,4]}} print a.x.l.1 // => 4
i=0 print a.x.l.i // => 3
a.x.l.0↑ print a // => {"x":{"l":[4,4]}}
a.y.z=1 print a // => {"x":{"l":[4,4]},"y":{"z":1}}
print a.none // => 0
```

- 读取不存在的键或数组元素得到 `0`，不会报错。
- 给不存在的键赋值会新增，中间缺少的部分自动创建：下一段是数字时创建数组，否则创建对象。
- 只有路径的最后一段可能指键名，中间各段总是取值。

### 7.6 数组下标

下标写作 `a[表达式]`（`[` 紧挨着 a）、`a.0` 或 `a.i`（取变量 i 的值），可以连写，如 `a[i][0].x`。

直接写出的数组，第一个元素的下标是 0。下标可以是负数：第一个元素的下标总是最小的，最后一个总是最大的。给范围之外的下标赋值时，在前面或后面用 `0` 补齐，已有元素的下标不变：

```rp
a=[1,2] print a[0] // => 1
a[-3]=10 print a // => [10,0,0,1,2]
print a[-3] // => 10
print a[0] // => 1
a[3]=7 print a // => [10,0,0,1,2,0,7]
print a[-100] // => 0
i=1 print a[i]+a[i-1] // => 3
b[0]=5 print b // => [5]
```

下标是字符串时，取对象中的这个键，键名可以是变量的值，也可以含有任意字符。它总是指键的值，键不存在时加入：

```rp
k="A 1" a[k]=5 a["b"]=6 print a // => {"A 1":5,"b":6}
a[k]↑ print a[k]+a["没有"] // => 6
```

- 读取范围之外的下标得到 `0`，不改变数组。
- 一次最多补 100 万个元素，再远则报错。
- `b=a` 连同下标一起复制；`==` 只比较元素，不比较下标。

