; rp module
@rpS$f0$sc7a7d06a210e915e = private unnamed_addr constant [22 x i8] c"42\0A7\0A1\0A2.5\0Atrue\0Ahello\0A"
define void @_start() naked {
entry:
  %t0 = getelementptr inbounds [22 x i8], ptr @rpS$f0$sc7a7d06a210e915e, i64 0, i64 0
  %t1 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t0, i64 22)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}


