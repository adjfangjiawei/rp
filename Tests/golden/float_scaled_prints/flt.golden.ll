; rp module
define void @_start() naked {
entry:
  %t30 = alloca [80 x i8], align 16
  %t0 = call i64 @llvm.readcyclecounter()
  %t1 = add i64 %t0, 4516432122045083318
  %t2 = zext i64 %t1 to i128
  %t3 = mul i128 %t2, 16646288086500911323
  %t4 = lshr i128 %t3, 64
  %t5 = trunc i128 %t4 to i64
  %t6 = trunc i128 %t3 to i64
  %t7 = xor i64 %t5, %t6
  %t8 = zext i64 %t7 to i128
  %t9 = mul i128 %t8, 100
  %t10 = lshr i128 %t9, 64
  %t11 = trunc i128 %t10 to i64
  %t14 = lshr i64 %t11, 1
  %t15 = mul nsw i64 %t14, 103
  %t16 = lshr i64 %t15, 10
  %t17 = mul nsw i64 %t16, 10
  %t18 = sub nsw i64 %t14, %t17
  %t19 = add nsw i64 %t16, 48
  %t20 = add nsw i64 %t18, 48
  %t22 = icmp ne i64 %t16, 0
  %t21 = shl i64 %t20, 8
  %t23 = or i64 %t19, %t21
  %t26 = select i1 %t22, i64 %t23, i64 %t20
  %t24 = zext i1 %t22 to i64
  %t25 = add nsw i64 %t24, 1
  %t27 = and i64 %t11, 1
  %t28 = icmp eq i64 %t27, 0
  %t29 = select i1 %t28, i64 667694, i64 668974
  %t31 = getelementptr inbounds [80 x i8], ptr %t30, i64 0, i64 0
  store i64 3760837960581081456, ptr %t31, align 1
  %t32 = getelementptr inbounds i8, ptr %t31, i64 8
  store i64 7017488017895535921, ptr %t32, align 1
  %t33 = getelementptr inbounds i8, ptr %t31, i64 16
  store i64 4050757203772924780, ptr %t33, align 1
  %t34 = getelementptr inbounds i8, ptr %t31, i64 24
  store i64 7018895392779022643, ptr %t34, align 1
  %t35 = getelementptr inbounds i8, ptr %t31, i64 32
  store i32 171796076, ptr %t35, align 1
  %t36 = shl i64 %t25, 3
  %t37 = shl i64 %t29, %t36
  %t38 = or i64 %t26, %t37
  %t39 = getelementptr inbounds [80 x i8], ptr %t30, i64 0, i64 36
  store i64 %t38, ptr %t39, align 1
  %t40 = add nsw i64 39, %t25
  %t41 = getelementptr inbounds [80 x i8], ptr %t30, i64 0, i64 %t40
  store i64 3762244516588776550, ptr %t41, align 1
  %t42 = getelementptr inbounds i8, ptr %t41, i64 8
  store i64 3903904413830112778, ptr %t42, align 1
  %t43 = getelementptr inbounds i8, ptr %t41, i64 16
  store i64 3275349960193083956, ptr %t43, align 1
  %t44 = getelementptr inbounds i8, ptr %t41, i64 24
  store i32 668726, ptr %t44, align 1
  %t45 = add nsw i64 %t40, 27
  %t46 = getelementptr inbounds [80 x i8], ptr %t30, i64 0, i64 0
  %t47 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t46, i64 %t45)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

