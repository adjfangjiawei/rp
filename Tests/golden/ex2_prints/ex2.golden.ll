; rp module
define void @_start() naked {
entry:
  %t95 = alloca [32 x i8], align 16
  %t0 = call i64 @llvm.readcyclecounter()
  %t1 = add i64 %t0, -7046029288634856825
  %t2 = add i64 %t0, 4516432122045083318
  %t3 = zext i64 %t2 to i128
  %t4 = mul i128 %t3, 16646288086500911323
  %t5 = lshr i128 %t4, 64
  %t6 = trunc i128 %t5 to i64
  %t7 = trunc i128 %t4 to i64
  %t8 = xor i64 %t6, %t7
  %t9 = zext i64 %t8 to i128
  %t10 = mul i128 %t9, 50000
  %t11 = lshr i128 %t10, 64
  %t12 = trunc i128 %t11 to i64
  %t13 = add i64 %t1, 4516432122045083318
  %t14 = zext i64 %t13 to i128
  %t15 = mul i128 %t14, 16646288086500911323
  %t16 = lshr i128 %t15, 64
  %t17 = trunc i128 %t16 to i64
  %t18 = trunc i128 %t15 to i64
  %t19 = xor i64 %t17, %t18
  %t20 = zext i64 %t19 to i128
  %t21 = mul i128 %t20, 500
  %t22 = lshr i128 %t21, 64
  %t23 = trunc i128 %t22 to i64
  %t24 = mul nsw i64 %t12, 429497
  %t25 = lshr i64 %t24, 32
  %t26 = mul nsw i64 %t25, 10000
  %t27 = sub nsw i64 %t12, %t26
  %t28 = icmp ne i64 %t25, 0
  %t29 = mul nsw i64 %t27, 42949673
  %t30 = lshr i64 %t29, 32
  %t31 = mul nsw i64 %t30, 100
  %t32 = sub nsw i64 %t27, %t31
  %t33 = mul nsw i64 %t30, 103
  %t34 = lshr i64 %t33, 10
  %t35 = mul nsw i64 %t34, 10
  %t36 = sub nsw i64 %t30, %t35
  %t37 = mul nsw i64 %t32, 103
  %t38 = lshr i64 %t37, 10
  %t39 = mul nsw i64 %t38, 10
  %t40 = sub nsw i64 %t32, %t39
  %t41 = add nsw i64 %t34, 48
  %t42 = add nsw i64 %t36, 48
  %t43 = add nsw i64 %t38, 48
  %t44 = add nsw i64 %t40, 48
  %t45 = shl i64 %t42, 8
  %t46 = shl i64 %t43, 16
  %t47 = shl i64 %t44, 24
  %t48 = or i64 %t41, %t45
  %t49 = or i64 %t48, %t46
  %t50 = or i64 %t49, %t47
  %t51 = icmp uge i64 %t27, 100
  %t52 = icmp uge i64 %t27, 10
  %t53 = select i1 %t52, i64 2, i64 1
  %t54 = select i1 %t51, i64 3, i64 %t53
  %t55 = icmp uge i64 %t27, 1000
  %t56 = select i1 %t55, i64 4, i64 %t54
  %t57 = sub nsw i64 4, %t56
  %t58 = shl i64 %t57, 3
  %t59 = lshr i64 %t50, %t58
  %t60 = add nsw i64 %t25, 48
  %t61 = shl i64 %t50, 8
  %t62 = or i64 %t61, %t60
  %t63 = select i1 %t28, i64 %t62, i64 %t59
  %t64 = select i1 %t28, i64 5, i64 %t56
  %t65 = mul nsw i64 %t23, 42949673
  %t66 = lshr i64 %t65, 32
  %t67 = mul nsw i64 %t66, 100
  %t68 = sub nsw i64 %t23, %t67
  %t69 = mul nsw i64 %t66, 103
  %t70 = lshr i64 %t69, 10
  %t71 = mul nsw i64 %t70, 10
  %t72 = sub nsw i64 %t66, %t71
  %t73 = mul nsw i64 %t68, 103
  %t74 = lshr i64 %t73, 10
  %t75 = mul nsw i64 %t74, 10
  %t76 = sub nsw i64 %t68, %t75
  %t77 = add nsw i64 %t70, 48
  %t78 = add nsw i64 %t72, 48
  %t79 = add nsw i64 %t74, 48
  %t80 = add nsw i64 %t76, 48
  %t81 = shl i64 %t78, 8
  %t82 = shl i64 %t79, 16
  %t83 = shl i64 %t80, 24
  %t84 = or i64 %t77, %t81
  %t85 = or i64 %t84, %t82
  %t86 = or i64 %t85, %t83
  %t87 = icmp uge i64 %t23, 100
  %t88 = icmp uge i64 %t23, 10
  %t89 = select i1 %t88, i64 2, i64 1
  %t90 = select i1 %t87, i64 3, i64 %t89
  %t91 = sub nsw i64 4, %t90
  %t92 = shl i64 %t91, 3
  %t93 = lshr i64 %t86, %t92
  %t96 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 0
  store i32 671073, ptr %t96, align 1
  %t97 = shl i64 %t64, 3
  %t98 = shl i64 11258755558410, %t97
  %t99 = or i64 %t63, %t98
  %t100 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 3
  store i64 %t99, ptr %t100, align 1
  %t101 = sub nsw i64 64, %t97
  %t102 = lshr i64 11258755558410, %t101
  %t103 = trunc i64 %t102 to i32
  %t104 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 11
  store i32 %t103, ptr %t104, align 1
  %t105 = add nsw i64 3, %t64
  %t106 = add nsw i64 %t105, 6
  %t107 = shl i64 %t90, 3
  %t108 = shl i64 8001275253809613322, %t107
  %t109 = or i64 %t93, %t108
  %t110 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 %t106
  store i64 %t109, ptr %t110, align 1
  %t111 = sub nsw i64 64, %t107
  %t112 = lshr i64 8001275253809613322, %t111
  %t113 = shl i64 2667, %t107
  %t114 = or i64 %t112, %t113
  %t115 = add nsw i64 %t106, 8
  %t116 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 %t115
  store i64 %t114, ptr %t116, align 1
  %t117 = add nsw i64 %t106, %t90
  %t118 = add nsw i64 %t117, 10
  %t119 = getelementptr inbounds [32 x i8], ptr %t95, i64 0, i64 0
  %t120 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t119, i64 %t118)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

