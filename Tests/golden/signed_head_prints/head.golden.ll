; rp module
define void @_start() naked {
entry:
  %t46 = alloca [32 x i8], align 16
  %t0 = call i64 @llvm.readcyclecounter()
  %t1 = add i64 %t0, 4516432122045083318
  %t2 = zext i64 %t1 to i128
  %t3 = mul i128 %t2, 16646288086500911323
  %t4 = lshr i128 %t3, 64
  %t5 = trunc i128 %t4 to i64
  %t6 = trunc i128 %t3 to i64
  %t7 = xor i64 %t5, %t6
  %t8 = zext i64 %t7 to i128
  %t9 = mul i128 %t8, 200
  %t10 = lshr i128 %t9, 64
  %t11 = trunc i128 %t10 to i64
  %t12 = sub nsw i64 %t11, 100
  %t13 = sub nsw i64 0, %t12
  %t14 = icmp slt i64 %t12, 0
  %t15 = select i1 %t14, i64 %t13, i64 %t12
  %t16 = zext i1 %t14 to i64
  %t17 = mul nsw i64 %t15, 42949673
  %t18 = lshr i64 %t17, 32
  %t19 = mul nsw i64 %t18, 100
  %t20 = sub nsw i64 %t15, %t19
  %t21 = mul nsw i64 %t18, 103
  %t22 = lshr i64 %t21, 10
  %t23 = mul nsw i64 %t22, 10
  %t24 = sub nsw i64 %t18, %t23
  %t25 = mul nsw i64 %t20, 103
  %t26 = lshr i64 %t25, 10
  %t27 = mul nsw i64 %t26, 10
  %t28 = sub nsw i64 %t20, %t27
  %t29 = add nsw i64 %t22, 48
  %t30 = add nsw i64 %t24, 48
  %t31 = add nsw i64 %t26, 48
  %t32 = add nsw i64 %t28, 48
  %t33 = shl i64 %t30, 8
  %t34 = shl i64 %t31, 16
  %t35 = shl i64 %t32, 24
  %t36 = or i64 %t29, %t33
  %t37 = or i64 %t36, %t34
  %t38 = or i64 %t37, %t35
  %t39 = icmp uge i64 %t15, 100
  %t40 = icmp uge i64 %t15, 10
  %t41 = select i1 %t40, i64 2, i64 1
  %t42 = select i1 %t39, i64 3, i64 %t41
  %t43 = sub nsw i64 4, %t42
  %t44 = shl i64 %t43, 3
  %t45 = lshr i64 %t38, %t44
  %t47 = shl i64 %t42, 3
  %t48 = shl i64 10, %t47
  %t49 = or i64 %t45, %t48
  %t50 = add nsw i64 %t16, 5
  %t51 = shl i64 %t50, 3
  %t52 = shl i64 %t49, %t51
  %t53 = mul i64 %t16, 49478023249920
  %t54 = or i64 43980185974, %t53
  %t55 = or i64 %t54, %t52
  %t56 = getelementptr inbounds [32 x i8], ptr %t46, i64 0, i64 0
  store i64 %t55, ptr %t56, align 1
  %t57 = sub nsw i64 64, %t51
  %t58 = lshr i64 %t49, %t57
  %t59 = trunc i64 %t58 to i16
  %t60 = getelementptr inbounds [32 x i8], ptr %t46, i64 0, i64 8
  store i16 %t59, ptr %t60, align 1
  %t61 = add nsw i64 5, %t16
  %t62 = add nsw i64 %t61, %t42
  %t63 = add nsw i64 %t62, 1
  %t64 = getelementptr inbounds [32 x i8], ptr %t46, i64 0, i64 %t63
  store i32 174354021, ptr %t64, align 1
  %t65 = add nsw i64 %t63, 4
  %t66 = getelementptr inbounds [32 x i8], ptr %t46, i64 0, i64 0
  %t67 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t66, i64 %t65)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

