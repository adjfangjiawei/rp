/-!
# rp 模块系统抽象算法模型（Lean 4 核心库，无 Mathlib 依赖）

本文件对 C++ 前端（`Source/Frontend/Cpp/Parser.cpp`、`Module.cpp`、`Main.cpp`）
核心算法做抽象建模并证明复杂度界：

1. 深嵌套（第 1 节）：只存段名时存储线性；逐层物化全名（map 键）时
   累计字节为平方级——这正是深度 50000/100000 实测被 OOM 杀死的机理。
2. 图遍历（第 2 节）：工作表 DFS 每步势函数恰降 1，步数 ≤ V+E；
   结果无重复、包含全部可达节点（环检测与拓扑加载顺序的地基）。

诚实边界：定理只关于本文件定义的抽象模型，不直接证明任意 C++ 输入的
墙钟时间；每层固定开销、常数因子等按标准结构抽象。模型结论与
`benchmark/results.json` 的实测曲线互相印证，但不互相替代。
-/

namespace RpModel

section DeepNesting

/-- 第 `i` 层全名长度：段长 `segLen i`，段之间有一个点分隔符。 -/
def fullLen (segLen : Nat → Nat) : Nat → Nat
  | 0 => segLen 0
  | i + 1 => fullLen segLen i + 1 + segLen (i + 1)

/-- 每层把当前全名完整物化并存入以全名为键的表中时，累计复制/存储的字符数。 -/
def totalMaterialized (segLen : Nat → Nat) : Nat → Nat
  | 0 => fullLen segLen 0
  | i + 1 => totalMaterialized segLen i + fullLen segLen (i + 1)

/-- 只存段名（声明记录 = 段名 + 父下标）时累计存储量。 -/
def segBytes (segLen : Nat → Nat) : Nat → Nat
  | 0 => segLen 0
  | i + 1 => segBytes segLen i + segLen (i + 1)

/-- 单位段长（每段 1 字符，如段名恒为 `m`）时第 i 层全名长 2i+1。 -/
theorem fullLen_one (i : Nat) : fullLen (fun _ => 1) i = 2 * i + 1 := by
  induction i with
  | zero => rfl
  | succ i ih =>
      show fullLen (fun _ => 1) i + 1 + 1 = 2 * (i + 1) + 1
      omega

/-- 单位段长时段名总字节为深度+1（线性）。 -/
theorem segBytes_one (i : Nat) : segBytes (fun _ => 1) i = i + 1 := by
  induction i with
  | zero => rfl
  | succ i ih =>
      show segBytes (fun _ => 1) i + 1 = i + 1 + 1
      omega

/-- 单位段长时逐层物化全名的总字节恰为 (n+1)²（平方级）。
    这解释了深度 50000（约 2.5e9 字节键存储）/100000（约 1e10 字节）必然 OOM。 -/
theorem totalMaterialized_one (n : Nat) :
    totalMaterialized (fun _ => 1) n = (n + 1) * (n + 1) := by
  induction n with
  | zero => rfl
  | succ n ih =>
      have hexp : (n + 1 + 1) * (n + 1 + 1) = (n + 1) * (n + 1) + (2 * n + 3) := by
        rw [Nat.add_mul, Nat.mul_add, Nat.mul_one, Nat.one_mul]
        omega
      show totalMaterialized (fun _ => 1) n + fullLen (fun _ => 1) (n + 1)
          = (n + 1 + 1) * (n + 1 + 1)
      rw [ih, fullLen_one, hexp]
      omega

/-- 一般段长下全名长 = 段名总长 + 点数（线性关系式）。 -/
theorem fullLen_eq_segBytes_add (segLen : Nat → Nat) (n : Nat) :
    fullLen segLen n = segBytes segLen n + n := by
  induction n with
  | zero => rfl
  | succ i ih =>
      show fullLen segLen i + 1 + segLen (i + 1) = segBytes segLen (i + 1) + (i + 1)
      show fullLen segLen i + 1 + segLen (i + 1) = (segBytes segLen i + segLen (i + 1)) + (i + 1)
      omega

/-- 增量 append（`currentFull` 下行追加段名、上行截断）累计追加字符数
    恰等于最终全名长度——忽略 realloc 几何复制（常数因子 ≤2）后为线性，
    与逐层重拼全部祖先链的平方级形成对照。 -/
def appendWork (segLen : Nat → Nat) (n : Nat) : Nat := segBytes segLen n + n

theorem appendWork_eq_fullLen (segLen : Nat → Nat) (n : Nat) :
    appendWork segLen n = fullLen segLen n :=
  (fullLen_eq_segBytes_add segLen n).symm

/-- 接口文件字节的抽象模型：段名总量 + 每层固定开销 16 字节
    （父序号、行、列、分隔符；深度 < 10^7 时十进制位数 ≤ 7，16 足以覆盖——
    此为模型假设，真实文本格式的数字位数随深度对数增长，结论不变）。 -/
def ifaceBytes (segLen : Nat → Nat) (n : Nat) : Nat :=
  segBytes segLen n + 16 * (n + 1)

theorem ifaceBytes_one (n : Nat) : ifaceBytes (fun _ => 1) n = 17 * (n + 1) := by
  show segBytes (fun _ => 1) n + 16 * (n + 1) = 17 * (n + 1)
  rw [segBytes_one]
  omega

/-- 对照定理：单位段长下，逐层物化全名的总量恰等于段名总量的平方。 -/
theorem materialized_eq_segBytes_sq (n : Nat) :
    totalMaterialized (fun _ => 1) n
      = segBytes (fun _ => 1) n * segBytes (fun _ => 1) n := by
  rw [totalMaterialized_one, segBytes_one]

/-- 深度 ≥ 16 后，物化全名总量已不小于接口总字节，且比值随深度线性发散：
    (n+1)² / (17(n+1)) = (n+1)/17。 -/
theorem materialized_ge_ifaceBytes {n : Nat} (hn : 16 ≤ n) :
    ifaceBytes (fun _ => 1) n ≤ totalMaterialized (fun _ => 1) n := by
  rw [ifaceBytes_one, totalMaterialized_one]
  exact Nat.mul_le_mul (by omega) (Nat.le_refl _)

end DeepNesting

section GraphTraversal

/-- 可达性（自反传递闭包）：边由邻接函数 `adj` 给出。对应 C++ 中
    文件依赖图（import 边）上的可达关系。 -/
inductive Reach (adj : Nat → List Nat) : Nat → Nat → Prop
  | refl (v : Nat) : Reach adj v v
  | step {u w v : Nat} : w ∈ adj u → Reach adj w v → Reach adj u v

/-- 一组节点的出度总和。 -/
def sumDeg (adj : Nat → List Nat) : List Nat → Nat
  | [] => 0
  | v :: rest => (adj v).length + sumDeg adj rest

/-- 势函数：工作表长度 + 全部未访问节点的出度总和。
    DFS 每执行一步恰使势函数减 1（`potential_step_*`），故总步数
    ≤ 初始势函数 = 种子数 + 全图边数，即 O(V+E)。 -/
def potential (V : Nat) (adj : Nat → List Nat) (visited work : List Nat) : Nat :=
  work.length + sumDeg adj ((List.range V).filter (fun x => !(visited.contains x)))

/-- 带显式燃料的工作表 DFS（堆上显式栈的模型版）：节点至多插入 visited 一次，
    其出边在插入时一次性摊入工作表。对应 C++ 前端加载/环检测遍历的
    工作表结构（标记数组 + 显式栈）。结构递归于燃料 ⇒ 模型无条件终止。 -/
def dfsFuel (adj : Nat → List Nat) : Nat → List Nat → List Nat → List Nat
  | 0, visited, _ => visited
  | _ + 1, visited, [] => visited
  | fuel + 1, visited, v :: rest =>
      if v ∈ visited then dfsFuel adj fuel visited rest
      else dfsFuel adj fuel (v :: visited) (adj v ++ rest)

/-- filter 保持无重复（核心库无直接引理名，自证）。 -/
theorem nodup_filter (p : Nat → Bool) :
    ∀ {l : List Nat}, l.Nodup → (l.filter p).Nodup := by
  intro l
  induction l with
  | nil => intro _; exact List.nodup_nil
  | cons x xs ih =>
      intro h
      obtain ⟨hxnot, hxnd⟩ := List.nodup_cons.mp h
      rw [List.filter_cons]
      by_cases hp : p x = true
      · rw [if_pos hp]
        exact List.nodup_cons.mpr
          ⟨fun hm => hxnot (List.mem_filter.mp hm).1, ih hxnd⟩
      · rw [if_neg hp]
        exact ih hxnd

/-- `v ∉ vs` 时，以 `v::vs` 与 `vs` 作过滤在不含 `v` 的列表上等价。 -/
theorem filter_true (p : Nat → Bool) :
    ∀ {l : List Nat}, (∀ y ∈ l, p y = true) → l.filter p = l := by
  intro l
  induction l with
  | nil => intro _; rfl
  | cons x xs ih =>
      intro h
      rw [List.filter_cons, if_pos (h x List.mem_cons_self),
        ih (fun y hy => h y (List.mem_cons_of_mem x hy))]

theorem bool_eq_false_of_not_eq_true {b : Bool} (h : ¬ (b = true)) : b = false := by
  cases b with
  | false => rfl
  | true => exact (h rfl).elim

theorem filter_not_contains_cons_of_not_mem {vs : List Nat} {v : Nat} (l : List Nat)
    (h : ∀ y ∈ l, y ≠ v) :
    l.filter (fun x => !((v :: vs).contains x)) = l.filter (fun x => !(vs.contains x)) := by
  induction l with
  | nil => rfl
  | cons x xs ih =>
      have hx : x ≠ v := h x List.mem_cons_self
      have hxs : ∀ y ∈ xs, y ≠ v := fun y hy => h y (List.mem_cons_of_mem x hy)
      have hbeq : (x == v) = false := by simp [hx]
      rw [List.filter_cons, List.filter_cons]
      by_cases hc : vs.contains x = true
      · have hcx : (v :: vs).contains x = true := by
          simp only [List.contains_cons, hc, Bool.or_true]
        have hn1 : ¬ ((!((v :: vs).contains x)) = true) := by rw [hcx]; decide
        have hn2 : ¬ ((!(vs.contains x)) = true) := by rw [hc]; decide
        rw [if_neg hn1, if_neg hn2, ih hxs]
      · have hcf : vs.contains x = false := bool_eq_false_of_not_eq_true hc
        have hcx : (v :: vs).contains x = false := by
          simp only [List.contains_cons, hbeq, hcf, Bool.false_or]
        have hp1 : ((!((v :: vs).contains x)) = true) := by simp only [hcx, Bool.not_false]
        have hp2 : ((!(vs.contains x)) = true) := by simp only [hcf, Bool.not_false]
        rw [if_pos hp1, if_pos hp2, ih hxs]

/-- 势函数中未访问出度和的关键恒等式：把 `v` 加入已访问集合后，
    未访问和恰减少 `(adj v).length`（v 本身从未访问集合中被摘除）。 -/
theorem sumDeg_filter_not_contains_cons (adj : Nat → List Nat) (vs : List Nat) (v : Nat)
    (hv : v ∉ vs) :
    ∀ (l : List Nat), v ∈ l → l.Nodup →
      sumDeg adj (l.filter (fun x => !(vs.contains x)))
        = (adj v).length
          + sumDeg adj (l.filter (fun x => !((v :: vs).contains x))) := by
  intro l
  induction l with
  | nil => intro hm _; exact (List.not_mem_nil hm).elim
  | cons x xs ih =>
      intro hm hnd
      obtain ⟨hxnot, hxnd⟩ := List.nodup_cons.mp hnd
      have hvmem : v = x ∨ v ∈ xs := List.mem_cons.mp hm
      rw [List.filter_cons, List.filter_cons]
      by_cases hxv : v = x
      · subst hxv
        have hnotmem : ∀ y ∈ xs, y ≠ v := by
          intro y hy hye
          subst hye
          exact hxnot hy
        have hfil := filter_not_contains_cons_of_not_mem (vs := vs) xs hnotmem
        by_cases hc : vs.contains v = true
        · have hmem : v ∈ vs := by
            rw [List.contains_eq_mem] at hc
            exact of_decide_eq_true hc
          exact (hv hmem).elim
        · have hcf : vs.contains v = false := bool_eq_false_of_not_eq_true hc
          have hcx : (v :: vs).contains v = true := by
            simp only [List.contains_cons, beq_self_eq_true, Bool.true_or]
          have hp1 : ((!(vs.contains v)) = true) := by simp only [hcf, Bool.not_false]
          have hn2 : ¬ ((!((v :: vs).contains v)) = true) := by rw [hcx]; decide
          rw [if_pos hp1, if_neg hn2]
          show (adj v).length + sumDeg adj (xs.filter (fun x => !(vs.contains x)))
              = (adj v).length + sumDeg adj (xs.filter (fun x => !((v :: vs).contains x)))
          rw [hfil]
      · have hvxs : v ∈ xs := hvmem.resolve_left hxv
        have hbeq : (x == v) = false := by
          have hxne : x ≠ v := fun h => hxv h.symm
          simp [hxne]
        by_cases hc : vs.contains x = true
        · have hcx : (v :: vs).contains x = true := by
            simp only [List.contains_cons, hc, Bool.or_true]
          have hn1 : ¬ ((!((v :: vs).contains x)) = true) := by rw [hcx]; decide
          have hn2 : ¬ ((!(vs.contains x)) = true) := by rw [hc]; decide
          rw [if_neg hn1, if_neg hn2]
          exact ih hvxs hxnd
        · have hcf : vs.contains x = false := bool_eq_false_of_not_eq_true hc
          have hcx : (v :: vs).contains x = false := by
            simp only [List.contains_cons, hbeq, hcf, Bool.false_or]
          have hp1 : ((!((v :: vs).contains x)) = true) := by simp only [hcx, Bool.not_false]
          have hp2 : ((!(vs.contains x)) = true) := by simp only [hcf, Bool.not_false]
          rw [if_pos hp1, if_pos hp2]
          show (adj x).length + sumDeg adj (xs.filter (fun x => !(vs.contains x)))
              = (adj v).length
                + ((adj x).length + sumDeg adj (xs.filter (fun x => !((v :: vs).contains x))))
          rw [ih hvxs hxnd]
          omega

/-- 丢弃一步（队首已访问）：势函数恰降 1（工作表长度减 1）。 -/
theorem potential_step_discard {V : Nat} {adj : Nat → List Nat}
    {visited rest : List Nat} {v : Nat} :
    potential V adj visited (v :: rest) = potential V adj visited rest + 1 := by
  simp only [potential, List.length_cons]
  omega

/-- 访问一步（队首未访问）：其出边全部摊入工作表，未访问出度和同步减少，
    势函数恰降 1。 -/
theorem potential_step_visit {V : Nat} {adj : Nat → List Nat}
    {visited rest : List Nat} {v : Nat}
    (hnd : visited.Nodup) (hv : v ∉ visited) (hvV : v < V) :
    potential V adj visited (v :: rest)
      = potential V adj (v :: visited) (adj v ++ rest) + 1 := by
  have hsum := sumDeg_filter_not_contains_cons adj visited v hv (List.range V)
    (List.mem_range.mpr hvV) List.nodup_range
  simp only [potential, List.length_cons, List.length_append]
  omega

/-- 已访问节点不会从结果中丢失（单调性）。 -/
theorem mem_dfsFuel_of_mem_visited (adj : Nat → List Nat) :
    ∀ (fuel : Nat) (visited work : List Nat) {x : Nat},
      x ∈ visited → x ∈ dfsFuel adj fuel visited work := by
  intro fuel
  induction fuel with
  | zero => intro visited _ x hx; exact hx
  | succ fuel ih =>
      intro visited work x hx
      cases work with
      | nil => exact hx
      | cons v rest =>
          simp only [dfsFuel]
          by_cases hv : v ∈ visited
          · rw [if_pos hv]; exact ih visited rest hx
          · rw [if_neg hv]
            exact ih (v :: visited) (adj v ++ rest) (List.mem_cons_of_mem v hx)

/-- 结果无重复：visited 只增不减且插入时查重 ⇒ 每个节点至多处理一次。 -/
theorem nodup_dfsFuel (adj : Nat → List Nat) :
    ∀ (fuel : Nat) (visited work : List Nat),
      visited.Nodup → (dfsFuel adj fuel visited work).Nodup := by
  intro fuel
  induction fuel with
  | zero => intro visited _ h; exact h
  | succ fuel ih =>
      intro visited work h
      cases work with
      | nil => exact h
      | cons v rest =>
          simp only [dfsFuel]
          by_cases hv : v ∈ visited
          · rw [if_pos hv]; exact ih visited rest h
          · rw [if_neg hv]
            exact ih (v :: visited) (adj v ++ rest)
              (List.nodup_cons.mpr ⟨hv, h⟩)

/-- 健全性：结果只含在封闭谓词 P 下成立的节点（不会无中生有可达节点）。 -/
theorem mem_dfsFuel_imp (adj : Nat → List Nat) (P : Nat → Prop)
    (hclosed : ∀ v, P v → ∀ w ∈ adj v, P w) :
    ∀ (fuel : Nat) (visited work : List Nat),
      (∀ x ∈ visited, P x) → (∀ x ∈ work, P x) →
      ∀ x ∈ dfsFuel adj fuel visited work, P x := by
  intro fuel
  induction fuel with
  | zero =>
      intro visited _ hv _ x hx
      exact hv x hx
  | succ fuel ih =>
      intro visited work hv hw x hx
      cases work with
      | nil =>
          simp only [dfsFuel] at hx
          exact hv x hx
      | cons v rest =>
          have hPv : P v := hw v (List.mem_cons_self)
          simp only [dfsFuel] at hx
          by_cases hvm : v ∈ visited
          · rw [if_pos hvm] at hx
            exact ih visited rest hv
              (fun y hy => hw y (List.mem_cons_of_mem v hy)) x hx
          · rw [if_neg hvm] at hx
            apply ih (v :: visited) (adj v ++ rest) _ _ x hx
            · intro y hy
              cases List.mem_cons.mp hy with
              | inl h => exact h.symm ▸ hPv
              | inr h => exact hv y h
            · intro y hy
              cases List.mem_append.mp hy with
              | inl h => exact hclosed v hPv y h
              | inr h => exact hw y (List.mem_cons_of_mem v h)

/-- 可达路径分解：要么已到终点，要么存在第一步。 -/
theorem reach_cases_self (adj : Nat → List Nat) {v x : Nat} (h : Reach adj v x) :
    v = x ∨ ∃ w ∈ adj v, Reach adj w x := by
  cases h with
  | refl => exact Or.inl rfl
  | step hw hr => exact Or.inr ⟨_, hw, hr⟩

/-- 可达路径可向终点之后延边：u→*v 且 v→w 则 u→*w。 -/
theorem reach_snoc (adj : Nat → List Nat) :
    ∀ {u v w : Nat}, Reach adj u v → w ∈ adj v → Reach adj u w := by
  intro u v w h
  induction h with
  | refl x =>
      intro hw
      exact Reach.step hw (Reach.refl _)
  | step hb _ ih =>
      intro hw
      exact Reach.step hb (ih hw)

/-- 工作表为空时，已访问节点的全部可达后继都已访问
    （已访问不变量：其出边已在 visited ∪ work 中）。 -/
theorem mem_visited_of_reach (adj : Nat → List Nat) {visited work : List Nat}
    (hcl : ∀ u ∈ visited, ∀ w ∈ adj u, w ∈ visited ∨ w ∈ work)
    (hwork : work = []) :
    ∀ {u x : Nat}, Reach adj u x → u ∈ visited → x ∈ visited := by
  intro u x hr
  induction hr with
  | refl v => intro hv; exact hv
  | @step u w x hw _ ih =>
      intro hv
      cases hcl u hv w hw with
      | inl hw' => exact ih hw'
      | inr hw' =>
          rw [hwork] at hw'
          exact (List.not_mem_nil hw').elim

/-- 完备性 + 步数界（核心定理）：燃料 ≥ 初始势函数时，
    从 visited/work 前沿可达的全部节点都进入结果；
    每步势函数恰降 1，故总步数 ≤ 初始势函数 ≤ |work₀| + E。 -/
theorem mem_dfsFuel_of_reach (adj : Nat → List Nat) (V : Nat)
    (hclosedV : ∀ v, v < V → ∀ w ∈ adj v, w < V) :
    ∀ (fuel : Nat) (visited work : List Nat),
      visited.Nodup →
      (∀ x ∈ visited, x < V) →
      (∀ x ∈ work, x < V) →
      (∀ u ∈ visited, ∀ w ∈ adj u, w ∈ visited ∨ w ∈ work) →
      potential V adj visited work ≤ fuel →
      ∀ {x : Nat}, (∃ u, (u ∈ visited ∨ u ∈ work) ∧ Reach adj u x) →
        x ∈ dfsFuel adj fuel visited work := by
  intro fuel
  induction fuel with
  | zero =>
      intro visited work _ _ _ hcl hpot x hx
      have hwork : work = [] := by
        cases work with
        | nil => rfl
        | cons y ys =>
            exfalso
            simp only [potential, List.length_cons] at hpot
            omega
      obtain ⟨u, hu, hr⟩ := hx
      have hu' : u ∈ visited := by
        cases hu with
        | inl h => exact h
        | inr h => rw [hwork] at h; exact (List.not_mem_nil h).elim
      exact mem_dfsFuel_of_mem_visited adj 0 visited work
        (mem_visited_of_reach adj hcl hwork hr hu')
  | succ fuel ih =>
      intro visited work hnd hvlt hwlt hcl hpot x hx
      cases work with
      | nil =>
          obtain ⟨u, hu, hr⟩ := hx
          have hu' : u ∈ visited := by
            cases hu with
            | inl h => exact h
            | inr h => exact (List.not_mem_nil h).elim
          exact mem_dfsFuel_of_mem_visited adj (fuel + 1) visited []
            (mem_visited_of_reach adj hcl rfl hr hu')
      | cons v rest =>
          have hvV : v < V := hwlt v (List.mem_cons_self)
          have hrestlt : ∀ y ∈ rest, y < V :=
            fun y hy => hwlt y (List.mem_cons_of_mem v hy)
          obtain ⟨u, hu, hr⟩ := hx
          simp only [dfsFuel]
          by_cases hvm : v ∈ visited
          · rw [if_pos hvm]
            have hpot' : potential V adj visited rest ≤ fuel := by
              have h := potential_step_discard (V := V) (adj := adj)
                (visited := visited) (rest := rest) (v := v)
              omega
            refine ih visited rest hnd hvlt hrestlt ?_ hpot' ?_
            · intro a ha w hw
              cases hcl a ha w hw with
              | inl h => exact Or.inl h
              | inr h =>
                  cases List.mem_cons.mp h with
                  | inl h' => exact Or.inl (h'.symm ▸ hvm)
                  | inr h' => exact Or.inr h'
            · refine ⟨u, ?_, hr⟩
              cases hu with
              | inl h => exact Or.inl h
              | inr h =>
                  cases List.mem_cons.mp h with
                  | inl h' => exact Or.inl (h'.symm ▸ hvm)
                  | inr h' => exact Or.inr h'
          · rw [if_neg hvm]
            have hpot' : potential V adj (v :: visited) (adj v ++ rest) ≤ fuel := by
              have h := potential_step_visit hnd hvm hvV (V := V) (adj := adj)
                (visited := visited) (rest := rest) (v := v)
              omega
            refine ih (v :: visited) (adj v ++ rest)
              (List.nodup_cons.mpr ⟨hvm, hnd⟩) ?_ ?_ ?_ hpot' ?_
            · intro y hy
              cases List.mem_cons.mp hy with
              | inl h => exact h.symm ▸ hvV
              | inr h => exact hvlt y h
            · intro y hy
              cases List.mem_append.mp hy with
              | inl h => exact hclosedV v hvV y h
              | inr h => exact hrestlt y h
            · intro a ha w hw
              cases List.mem_cons.mp ha with
              | inl h =>
                  subst h
                  exact Or.inr (List.mem_append.mpr (Or.inl hw))
              | inr h =>
                  cases hcl a h w hw with
                  | inl h' => exact Or.inl (List.mem_cons_of_mem v h')
                  | inr h' =>
                      cases List.mem_cons.mp h' with
                      | inl h'' => exact Or.inl (h''.symm ▸ List.mem_cons_self)
                      | inr h'' => exact Or.inr (List.mem_append.mpr (Or.inr h''))
            · cases hu with
              | inl h =>
                  exact ⟨u, Or.inl (List.mem_cons_of_mem v h), hr⟩
              | inr h =>
                  cases List.mem_cons.mp h with
                  | inl h' =>
                      subst h'
                      cases reach_cases_self adj hr with
                      | inl hEq =>
                          subst hEq
                          exact ⟨u, Or.inl (List.mem_cons_self), Reach.refl u⟩
                      | inr hStep =>
                          obtain ⟨w, hw, hr'⟩ := hStep
                          exact ⟨w, Or.inr (List.mem_append.mpr (Or.inl hw)),
                            hr'⟩
                  | inr h' =>
                      exact ⟨u, Or.inr (List.mem_append.mpr (Or.inr h')), hr⟩

/-- 出度总和单调性：无重复子列表的出度和不超过无重复超列表。 -/
theorem sumDeg_erase_cons (adj : Nat → List Nat) {a : Nat} :
    ∀ {l : List Nat}, l.Nodup → a ∈ l →
      sumDeg adj l = (adj a).length + sumDeg adj (l.erase a) := by
  intro l
  induction l with
  | nil => intro _ ha; exact (List.not_mem_nil ha).elim
  | cons x xs ih =>
      intro hnd ha
      obtain ⟨hxnot, hxnd⟩ := List.nodup_cons.mp hnd
      by_cases hxa : a = x
      · subst hxa
        rw [List.erase_cons_head]
        rfl
      · have ha' : a ∈ xs := (List.mem_cons.mp ha).resolve_left hxa
        have hxane : x ≠ a := fun h => hxa h.symm
        have hbeq : (x == a) = false := by simp [hxane]
        have herase : (x :: xs).erase a = x :: xs.erase a := by
          simp [List.erase_cons, hbeq]
        rw [herase]
        show (adj x).length + sumDeg adj xs
            = (adj a).length + ((adj x).length + sumDeg adj (xs.erase a))
        simp only [ih hxnd ha']
        omega

theorem mem_erase_imp (a : Nat) :
    ∀ {l : List Nat} {y : Nat}, l.Nodup → y ∈ l.erase a → y ∈ l ∧ y ≠ a := by
  intro l
  induction l with
  | nil => intro y _ hy; exact (List.not_mem_nil hy).elim
  | cons x xs ih =>
      intro y hnd hy
      obtain ⟨hxnot, hxnd⟩ := List.nodup_cons.mp hnd
      by_cases hxa : a = x
      · subst hxa
        rw [List.erase_cons_head] at hy
        exact ⟨List.mem_cons_of_mem a hy, fun h => hxnot (h ▸ hy)⟩
      · have hxane : x ≠ a := fun h => hxa h.symm
        have hbeq : (x == a) = false := by simp [hxane]
        have herase : (x :: xs).erase a = x :: xs.erase a := by
          simp [hbeq]
        rw [herase] at hy
        cases List.mem_cons.mp hy with
        | inl h =>
            subst h
            exact ⟨List.mem_cons_self, hxane⟩
        | inr h =>
            obtain ⟨h1, h2⟩ := ih hxnd h
            exact ⟨List.mem_cons_of_mem x h1, h2⟩

theorem sumDeg_mono (adj : Nat → List Nat) :
    ∀ {l₁ l₂ : List Nat}, l₁.Nodup → l₁ ⊆ l₂ → l₂.Nodup →
      sumDeg adj l₁ ≤ sumDeg adj l₂ := by
  intro l₁ l₂
  induction l₂ generalizing l₁ with
  | nil =>
      intro _ hsub _
      have : l₁ = [] := by
        cases l₁ with
        | nil => rfl
        | cons y ys =>
            exact (List.not_mem_nil (hsub (List.mem_cons_self))).elim
      rw [this]
      exact Nat.le_refl _
  | cons a s ih =>
      intro hnd1 hsub hnd2
      obtain ⟨hanot, hsnd⟩ := List.nodup_cons.mp hnd2
      by_cases ha : a ∈ l₁
      · have h1 : sumDeg adj l₁ = (adj a).length + sumDeg adj (l₁.erase a) :=
          sumDeg_erase_cons adj hnd1 ha
        have herase_sub : l₁.erase a ⊆ s := by
          intro y hy
          obtain ⟨hy1, hyne⟩ := mem_erase_imp a hnd1 hy
          cases List.mem_cons.mp (hsub hy1) with
          | inl h => exact (hyne h).elim
          | inr h => exact h
        have h2 := ih (List.Nodup.erase a hnd1) herase_sub hsnd
        show sumDeg adj l₁ ≤ (adj a).length + sumDeg adj s
        omega
      · have hsub' : l₁ ⊆ s := by
          intro y hy
          cases List.mem_cons.mp (hsub hy) with
          | inl h => exact (ha (h ▸ hy)).elim
          | inr h => exact h
        have h2 := ih hnd1 hsub' hsnd
        show sumDeg adj l₁ ≤ (adj a).length + sumDeg adj s
        omega

/-- 主推论：以全图边数 E 加种子数作燃料，DFS 结果恰为种子的可达闭包，
    且所需燃料 ≤ |seeds| + E（步数界）；结果无重复、长度 ≤ V。 -/
theorem dfsFuel_correct (adj : Nat → List Nat) (V : Nat)
    (hclosedV : ∀ v, v < V → ∀ w ∈ adj v, w < V) (seeds : List Nat)
    (hseeds : ∀ x ∈ seeds, x < V) (x : Nat) :
    x ∈ dfsFuel adj (seeds.length + sumDeg adj (List.range V)) [] seeds
      ↔ ∃ u ∈ seeds, Reach adj u x := by
  have hpot : potential V adj [] seeds
      ≤ seeds.length + sumDeg adj (List.range V) := by
    have hfil : (List.range V).filter (fun y => !([].contains y)) = List.range V :=
      filter_true _ (fun y _ => rfl)
    simp only [potential, hfil]
    exact Nat.le_refl _
  constructor
  · intro hx
    exact mem_dfsFuel_imp adj (fun y => ∃ u ∈ seeds, Reach adj u y)
      (fun v hv w hw => by
        obtain ⟨u, hu, hr⟩ := hv
        exact ⟨u, hu, reach_snoc adj hr hw⟩)
      _ [] seeds (fun y hy => (List.not_mem_nil hy).elim)
      (fun y hy => ⟨y, hy, Reach.refl y⟩) x hx
  · intro hx
    obtain ⟨u, hu, hr⟩ := hx
    exact mem_dfsFuel_of_reach adj V hclosedV (seeds.length + sumDeg adj (List.range V)) [] seeds List.nodup_nil
      (fun y hy => (List.not_mem_nil hy).elim) hseeds
      (fun y hy => (List.not_mem_nil hy).elim) hpot ⟨u, Or.inr hu, hr⟩

theorem dfsFuel_length_le (adj : Nat → List Nat) (V : Nat)
    (hclosedV : ∀ v, v < V → ∀ w ∈ adj v, w < V) (seeds : List Nat)
    (hseeds : ∀ x ∈ seeds, x < V) :
    (dfsFuel adj (seeds.length + sumDeg adj (List.range V)) [] seeds).length ≤ V := by
  have hnd := nodup_dfsFuel adj (seeds.length + sumDeg adj (List.range V)) [] seeds List.nodup_nil
  have hsub : dfsFuel adj (seeds.length + sumDeg adj (List.range V)) [] seeds
      ⊆ List.range V := by
    intro y hy
    rw [List.mem_range]
    exact mem_dfsFuel_imp adj (fun z => z < V)
      (fun v hv w hw => hclosedV v hv w hw)
      _ [] seeds (fun z hz => (List.not_mem_nil hz).elim) hseeds y hy
  calc (dfsFuel adj (seeds.length + sumDeg adj (List.range V)) [] seeds).length
      ≤ (List.range V).length := List.Nodup.length_le_of_subset hnd hsub
    _ = V := List.length_range

/-- 节点是否在有向环上（存在从其后继回到自身的路径）。 -/
def inCycle (adj : Nat → List Nat) (v : Nat) : Prop :=
  ∃ w ∈ adj v, Reach adj w v

/-- 单节点环检测恰由一次以该节点后继为种子的 DFS 判定，
    燃料 ≤ (adj v).length + E ≤ 2E；全图逐节点检测总步数 ≤ 2·V·E。
    （C++ 实际采用单趟三色 DFS，O(V+E)，强于本模型；多项式界形状一致。） -/
theorem inCycle_iff (adj : Nat → List Nat) (V : Nat)
    (hclosedV : ∀ v, v < V → ∀ w ∈ adj v, w < V) (v : Nat) (hv : v < V) :
    inCycle adj v
      ↔ v ∈ dfsFuel adj ((adj v).length + sumDeg adj (List.range V)) [] (adj v) := by
  show (∃ w ∈ adj v, Reach adj w v) ↔ _
  exact (dfsFuel_correct adj V hclosedV (adj v) (fun w hw => hclosedV v hv w hw) v).symm

theorem outdeg_le_totalEdges (adj : Nat → List Nat) (V : Nat) {v : Nat} (hv : v < V) :
    (adj v).length ≤ sumDeg adj (List.range V) := by
  have hsub : [v] ⊆ List.range V := by
    intro y hy
    rw [List.mem_singleton] at hy
    rw [hy]
    exact List.mem_range.mpr hv
  have h := sumDeg_mono adj (l₁ := [v]) (l₂ := List.range V)
    (List.nodup_cons.mpr ⟨List.not_mem_nil, List.nodup_nil⟩) hsub List.nodup_range
  exact h

theorem cycle_node_fuel_le (adj : Nat → List Nat) (V : Nat) {v : Nat} (hv : v < V) :
    (adj v).length + sumDeg adj (List.range V) ≤ 2 * sumDeg adj (List.range V) := by
  have h := outdeg_le_totalEdges adj V hv
  omega

end GraphTraversal

end RpModel
