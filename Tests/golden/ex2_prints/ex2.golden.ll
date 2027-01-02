; rp module
define void @_start() naked {
entry:
  %t94 = alloca [32 x i8], align 16
  %t0 = call i64 @llvm.readcyclecounter()
  %t1 = add i64 %t0, 4516432122045083318
  %t2 = zext i64 %t1 to i128
  %t3 = mul i128 %t2, 16646288086500911323
  %t4 = lshr i128 %t3, 64
  %t5 = trunc i128 %t4 to i64
  %t6 = trunc i128 %t3 to i64
  %t7 = xor i64 %t5, %t6
  %t8 = zext i64 %t7 to i128
  %t9 = mul i128 %t8, 50000
  %t10 = lshr i128 %t9, 64
  %t11 = trunc i128 %t10 to i64
  %t12 = add i64 %t1, -7046029288634856825
  %t13 = zext i64 %t12 to i128
  %t14 = mul i128 %t13, 16646288086500911323
  %t15 = lshr i128 %t14, 64
  %t16 = trunc i128 %t15 to i64
  %t17 = trunc i128 %t14 to i64
  %t18 = xor i64 %t16, %t17
  %t19 = zext i64 %t18 to i128
  %t20 = mul i128 %t19, 500
  %t21 = lshr i128 %t20, 64
  %t22 = trunc i128 %t21 to i64
  %t23 = mul nsw i64 %t11, 429497
  %t24 = lshr i64 %t23, 32
  %t25 = mul nsw i64 %t24, 10000
  %t26 = sub nsw i64 %t11, %t25
  %t27 = icmp ne i64 %t24, 0
  %t28 = mul nsw i64 %t26, 42949673
  %t29 = lshr i64 %t28, 32
  %t30 = mul nsw i64 %t29, 100
  %t31 = sub nsw i64 %t26, %t30
  %t32 = mul nsw i64 %t29, 103
  %t33 = lshr i64 %t32, 10
  %t34 = mul nsw i64 %t33, 10
  %t35 = sub nsw i64 %t29, %t34
  %t36 = mul nsw i64 %t31, 103
  %t37 = lshr i64 %t36, 10
  %t38 = mul nsw i64 %t37, 10
  %t39 = sub nsw i64 %t31, %t38
  %t40 = add nsw i64 %t33, 48
  %t41 = add nsw i64 %t35, 48
  %t42 = add nsw i64 %t37, 48
  %t43 = add nsw i64 %t39, 48
  %t44 = shl i64 %t41, 8
  %t45 = shl i64 %t42, 16
  %t46 = shl i64 %t43, 24
  %t47 = or i64 %t40, %t44
  %t48 = or i64 %t47, %t45
  %t49 = or i64 %t48, %t46
  %t50 = icmp uge i64 %t26, 100
  %t51 = icmp uge i64 %t26, 10
  %t52 = select i1 %t51, i64 2, i64 1
  %t53 = select i1 %t50, i64 3, i64 %t52
  %t54 = icmp uge i64 %t26, 1000
  %t55 = select i1 %t54, i64 4, i64 %t53
  %t56 = sub nsw i64 4, %t55
  %t57 = shl i64 %t56, 3
  %t58 = lshr i64 %t49, %t57
  %t59 = add nsw i64 %t24, 48
  %t60 = shl i64 %t49, 8
  %t61 = or i64 %t60, %t59
  %t62 = select i1 %t27, i64 %t61, i64 %t58
  %t63 = select i1 %t27, i64 5, i64 %t55
  %t64 = mul nsw i64 %t22, 42949673
  %t65 = lshr i64 %t64, 32
  %t66 = mul nsw i64 %t65, 100
  %t67 = sub nsw i64 %t22, %t66
  %t68 = mul nsw i64 %t65, 103
  %t69 = lshr i64 %t68, 10
  %t70 = mul nsw i64 %t69, 10
  %t71 = sub nsw i64 %t65, %t70
  %t72 = mul nsw i64 %t67, 103
  %t73 = lshr i64 %t72, 10
  %t74 = mul nsw i64 %t73, 10
  %t75 = sub nsw i64 %t67, %t74
  %t76 = add nsw i64 %t69, 48
  %t77 = add nsw i64 %t71, 48
  %t78 = add nsw i64 %t73, 48
  %t79 = add nsw i64 %t75, 48
  %t80 = shl i64 %t77, 8
  %t81 = shl i64 %t78, 16
  %t82 = shl i64 %t79, 24
  %t83 = or i64 %t76, %t80
  %t84 = or i64 %t83, %t81
  %t85 = or i64 %t84, %t82
  %t86 = icmp uge i64 %t22, 100
  %t87 = icmp uge i64 %t22, 10
  %t88 = select i1 %t87, i64 2, i64 1
  %t89 = select i1 %t86, i64 3, i64 %t88
  %t90 = sub nsw i64 4, %t89
  %t91 = shl i64 %t90, 3
  %t92 = lshr i64 %t85, %t91
  %t95 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 0
  store i32 671073, ptr %t95, align 1
  %t96 = shl i64 %t63, 3
  %t97 = shl i64 11258755558410, %t96
  %t98 = or i64 %t62, %t97
  %t99 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 3
  store i64 %t98, ptr %t99, align 1
  %t100 = sub nsw i64 64, %t96
  %t101 = lshr i64 11258755558410, %t100
  %t102 = trunc i64 %t101 to i32
  %t103 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 11
  store i32 %t102, ptr %t103, align 1
  %t104 = add nsw i64 3, %t63
  %t105 = add nsw i64 %t104, 6
  %t106 = shl i64 %t89, 3
  %t107 = shl i64 8001275253809613322, %t106
  %t108 = or i64 %t92, %t107
  %t109 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 %t105
  store i64 %t108, ptr %t109, align 1
  %t110 = sub nsw i64 64, %t106
  %t111 = lshr i64 8001275253809613322, %t110
  %t112 = shl i64 2667, %t106
  %t113 = or i64 %t111, %t112
  %t114 = add nsw i64 %t105, 8
  %t115 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 %t114
  store i64 %t113, ptr %t115, align 1
  %t116 = add nsw i64 %t105, %t89
  %t117 = add nsw i64 %t116, 10
  %t118 = getelementptr inbounds [32 x i8], ptr %t94, i64 0, i64 0
  %t119 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t118, i64 %t117)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

