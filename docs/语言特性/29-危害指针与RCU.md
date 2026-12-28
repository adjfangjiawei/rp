## 29. 危害指针与 RCU

本篇是危害指针与 RCU 这一语言特性的设计。
锁无关结构的交往与回收在本篇。
记法与判定在 29.4 与第 13 篇。

### 29.1 危害指针

**`hazptr()` 建一个危害指针格。**

格属于当前线程。
纤程与所在线程共用格。
一格一次只保护一个单元。

**`p=h.protect(a)` 保护原子变量 a 当前指向的单元。**

protect 把 a 的当前值写进格。
再重读 a。
两次值相同才返回该单元。
不同则重新保护。
返回后该单元不会被回收。
直到 `clear` 或换保护。
保护期间解引用该单元是安全的。

```rp
atomic a=new 0
h=hazptr()
p=h.protect(a)
print p // => 0
h.clear()
```

`h.clear()` 清掉格的保护。
`h.reset(a)` 换保护到 a 的当前单元。

### 29.2 回收

**`retire(p)` 登记单元待回收。**

p 是 unique 堆单元。
传入即移交。
登记后，经 weak 读该单元得 `none`，见第 8 篇。
没有任何格保护该单元时，存储回收。
还有格保护时，回收等最后一个格放开。

```rp
unique *p=10
retire(p)
```

### 29.3 RCU

**`rcu_lock()` 进读区，`rcu_unlock()` 出读区。**

一个线程可以嵌套多层。
读区内用 `p=rcu_read(a)` 取原子变量 a 的当前单元。
该单元在读区存续期间不会回收。

**`rcu_synchronize()` 等全部读者出读区。**

写者换新单元后调它。
返回后旧单元可回收。
旧单元的回收在返回后做。

```rp
atomic a=new 1
rcu_lock()
p=rcu_read(a)
print p // => 1
rcu_unlock()
```

### 29.4 与效应

`protect` 记读目标原子变量。
`clear`、`reset` 记写该格所在的变量。
`retire` 记写该单元。
`rcu_lock`、`rcu_unlock` 不记。
`rcu_synchronize` 记写读区状态。
`rcu_read` 记读目标原子变量。

**两块回收同一单元，冲突。**

两块都记写该单元。
同一单元配成对，无序时按 13.6 冲突，报错：

```rp
module a{↑ global shared unique *p=10}
module a{retire(p)}
module a{retire(p)} // 报错：两块都记写 p 的单元，无序冲突
```

**两块保护同一原子变量，不冲突。**

两块都记读 `a`。
配成对，两边都只读。
按 13.6 不冲突：

```rp
module a{↑ global shared atomic a=new 0}
module a{h=hazptr() x=h.protect(a)}
module a{h=hazptr() y=h.protect(a)} // 不报错：两块都读 a，两边只读
```
