# 运行期类型信息与 overhead

逐这一步定：需要按实际类型行事的一步，允许带运行期类型信息；静态已定、或实际类型在被需要之前已被覆盖／出不了作用域的，不允许。本文只收核心语言的步；库特性内部的计数、缓存等不在本文；怎么擦除、怎么表示，是实现问题，不在本文。

## 允许带运行期类型信息的步

### 需要按实际类型行事的操作

**外层变量汇合并集后 print。**

```rp
a=1
if random(2)=1{a="1"} else{a=true}
print a // 输出随 random(2)：1 或 true
```

`print a` 这一步允许：`a` 在 `if` 外已存在，分支赋值流到外面，静态只知是 string 或 bool。

**对并集变量取 type()。**

```rp
a=;
if random(2)==1{a=1} else{a="x"}
print type(a)
```

`type(a)` 这一步允许：返回实际类型名，输出随走哪支。

**并集变量作模板实参。**

```rp
f v ↓{print v}
a=;
if random(2)==1{a=1} else{a="x"}
f(a)
```

`f(a)` 调用这一步允许：按 `a` 这次的实际类型选一份。进了哪一份之后，份内各步静态已知，不允许带。

**类型守卫的求值。**

```rp
a=;
if random(2)==1{a=1} else{a="x"}
if type(a)=="int-64"{print a+1}
```

`type(a)=="int-64"` 求值这一步允许；进到分支里，`a` 已收窄为 int-64，`print a+1` 这一步不允许带。

**并集变量取 str()。**

```rp
a=1
if random(2)=1{a="1"} else{a=true}
print str(a)
```

`str(a)` 这一步允许：取的是打印出的文字，随实际类型变。结果是 string，`print` 那一步静态已知，不允许带。

**并集变量转换。**

```rp
a=1
if random(2)==1{a="42"} else{a=7}
print int-64(a) // => 42 或 7
```

`int-64(a)` 这一步允许：string 时按文字转，int 时原样。结果静态是 int-64，`print` 那一步不允许带。

**成员都合法、`↑` 的行为随实际类型变。**

```rp
a=1
if random(2)==1{a=2} else{a="x"}
a↑
print a // => 3 或 xx
```

`a↑` 这一步允许：int 时加 1，string 时重复自己。之后 `a` 仍是并集，`print a` 那一步也允许带。

**并集值进容器，按下标读出再 print。**

```rp
a=1
if random(2)=1{a="1"} else{a=true}
b=[a,9]
print b[0]
```

`print b[0]` 这一步允许：`b[0]` 的静态类型仍是 string 或 bool 的并集。

**并集值进元组再 print。**

```rp
a=1
if random(2)=1{a="1"} else{a=true}
print @a,2@
```

`print @a,2@` 这一步允许：第一个元素是 string 还是 bool，要按实际类型打印。

### 流经中间步：实际类型活到后面的步才需要

中间步只是搬值，值必须带着实际类型活到需要的那一步，在那一步才按实际类型行事。

**bind 别名后 print 别名。**

```rp
a=1
if random(2)=1{a="1"} else{a=true}
a bind b
print b
```

`print b` 这一步允许：`b` 与 `a` 同一份内容，实际类型随那次赋值。

**函数输出写回后 print。**

```rp
f r ↑{
 if random(2)==1{r="1"} else{r=true}
}
a=1
a=f()
print a
```

`print a` 这一步允许：输出的实际类型活过了调用这一步。

**模块全局被并集赋值后 print。**

```rp
module M{↑ x:=1}
import M
if random(2)=1{M.x="s"} else{M.x=true}
print M.x
```

`print M.x` 这一步允许：跨模块看，`M.x` 的静态类型是并集。

**循环里汇合后 print。**

```rp
a=1
while i:0→3{
 if random(2)=1{a="1"} else{a=true}
 print a
}
```

每轮的 `print a` 这一步允许：汇合点在循环体内，静态只知是 string 或 bool。

**生成器挂起后交出并集值。**

```rp
g{
 a=1
 if random(2)=1{a="1"} else{a=true}
 co_yield a
}
it=g()
print it.next()
```

`print it.next()` 这一步允许：`co_yield` 挂起期间，实际类型必须随任务活到 `next()` 交出时。

## 不允许带运行期类型信息的步

**赋完就被覆盖的死窗口。**

```rp
a=3
if random(2)=1{a="1"} else{a=true}
a=5
print a // => 5
```

`if` 窗口和 `print a` 都不允许带：窗口里的值随后被覆盖；`print` 时静态已知是 int-64。

**分支里才有的变量。**

```rp
if random(2)=1{a="1"} else{a=true}
print a // => none
```

哪一步都不允许带：分支里的 `a` 出不了 `if`，外面读到的是从没出现过的 `a`，即 `none`。

**单类型变量全程。**

```rp
a=3
print a+1 // => 4
```

全程不允许带：静态已知是 int-64。字面量同理，如 `print type(42)` 的 `type()` 那一步静态已知，靠 `1+2` 的那一步也静态已知。

**已知类型的模板调用与份内各步。**

```rp
f v ↓{print v+1}
f(1) // => 2
```

调用、参数、份内的 `print v+1` 都不允许带：这一份在编译期已知是 int-64 那份。

**确定赋值后坍缩。**

```rp
a=;
if random(2)==1{a=1} else{a="x"}
a=100
print a+1 // => 101
```

`a=100` 之后坍缩为 int-64，`print a+1` 不允许带；覆盖前的窗口也不允许带。

**重置为 none。**

```rp
a=;
if random(2)==1{a=1} else{a="x"}
a=;
print a // => none
```

全程不允许带：02 篇原例，`a=;` 之后是普通 `none`，没有额外开销。

**分支内确定赋值后 print。**

```rp
a=1
if random(2)=1{a="1" print a} else{a=true print a}
```

两个 `print a` 都不允许带：各分支里赋值已确定，`a` 在那一步静态已知。

**循环内的死窗口。**

```rp
a=1
while i:0→3{
 if random(2)=1{a="1"} else{a=true}
 a=5
}
print a // => 5
```

循环内窗口和 `print a` 都不允许带：每轮窗口里的值随即被覆盖。

**静态已知的容器元素。**

```rp
b=[1,2]
print b[0]+1 // => 2
```

`b[0]` 和 `+1` 都不允许带：`b[0]` 静态已知是 int-64。

**别名绑到单类型后 print。**

```rp
a=1
a bind b
print b // => 1
```

全程不允许带：`b` 跟随的 `a` 全程静态是 int-64。

**函数输出单类型后 print。**

```rp
f r ↑{r=3}
a=;
a=f()
print a+1 // => 4
```

`a=f()` 和 `print a+1` 都不允许带：输出静态已知是 int-64。

**生成器交出单类型后 print。**

```rp
g{co_yield 1}
it=g()
print it.next() // => 1
```

`print it.next()` 不允许带：`next()` 的返回静态已知是 int-64。
