; rp module
define void @_start() naked {
entry:
  %t25 = alloca [32 x i8], align 16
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
  %t12 = mul nsw i64 %t11, 103
  %t13 = lshr i64 %t12, 10
  %t14 = mul nsw i64 %t13, 10
  %t15 = sub nsw i64 %t11, %t14
  %t16 = add nsw i64 %t13, 48
  %t17 = add nsw i64 %t15, 48
  %t19 = icmp ne i64 %t13, 0
  %t20 = select i1 %t19, i64 %t16, i64 %t17
  %t18 = shl i64 %t17, 8
  %t23 = or i64 %t20, %t18
  %t21 = zext i1 %t19 to i64
  %t22 = add nsw i64 %t21, 1
  %t26 = trunc i64 %t23 to i16
  %t27 = getelementptr inbounds [32 x i8], ptr %t25, i64 0, i64 0
  store i16 %t26, ptr %t27, align 1
  %t28 = add nsw i64 %t22, 1
  %t29 = getelementptr inbounds [32 x i8], ptr %t25, i64 0, i64 %t22
  store i8 10, ptr %t29
  %t30 = getelementptr inbounds [32 x i8], ptr %t25, i64 0, i64 %t28
  store i128 3229552879326286277040170344, ptr %t30, align 1
  %t31 = add nsw i64 %t28, 12
  %t32 = getelementptr inbounds [32 x i8], ptr %t25, i64 0, i64 0
  %t33 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t32, i64 %t31)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

