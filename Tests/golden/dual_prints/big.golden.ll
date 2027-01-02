; rp module
define void @_start() naked {
entry:
  %t135 = alloca [48 x i8], align 16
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
  %t12 = add nsw i64 %t11, 100000000
  %t13 = mul nsw i64 %t12, 3
  %t14 = add nsw i64 %t13, 7
  %t17 = zext i64 %t12 to i128
  %t18 = mul i128 %t17, 12379400392853802749
  %t19 = lshr i128 %t18, 90
  %t15 = trunc i128 %t19 to i64
  %t20 = mul i64 %t15, 100000000
  %t16 = sub i64 %t12, %t20
  %t21 = add nsw i64 %t15, 48
  %t22 = mul nsw i64 %t16, 109951163
  %t23 = lshr i64 %t22, 40
  %t24 = mul nsw i64 %t23, 10000
  %t25 = sub nsw i64 %t16, %t24
  %t26 = mul nsw i64 %t25, 42949673
  %t27 = lshr i64 %t26, 32
  %t28 = mul nsw i64 %t27, 100
  %t29 = sub nsw i64 %t25, %t28
  %t30 = mul nsw i64 %t27, 103
  %t31 = lshr i64 %t30, 10
  %t32 = mul nsw i64 %t31, 10
  %t33 = sub nsw i64 %t27, %t32
  %t34 = mul nsw i64 %t29, 103
  %t35 = lshr i64 %t34, 10
  %t36 = mul nsw i64 %t35, 10
  %t37 = sub nsw i64 %t29, %t36
  %t38 = add nsw i64 %t31, 48
  %t39 = add nsw i64 %t33, 48
  %t40 = add nsw i64 %t35, 48
  %t41 = add nsw i64 %t37, 48
  %t42 = shl i64 %t39, 8
  %t43 = shl i64 %t40, 16
  %t44 = shl i64 %t41, 24
  %t45 = or i64 %t38, %t42
  %t46 = or i64 %t45, %t43
  %t47 = or i64 %t46, %t44
  %t48 = mul nsw i64 %t23, 42949673
  %t49 = lshr i64 %t48, 32
  %t50 = mul nsw i64 %t49, 100
  %t51 = sub nsw i64 %t23, %t50
  %t52 = mul nsw i64 %t49, 103
  %t53 = lshr i64 %t52, 10
  %t54 = mul nsw i64 %t53, 10
  %t55 = sub nsw i64 %t49, %t54
  %t56 = mul nsw i64 %t51, 103
  %t57 = lshr i64 %t56, 10
  %t58 = mul nsw i64 %t57, 10
  %t59 = sub nsw i64 %t51, %t58
  %t60 = add nsw i64 %t53, 48
  %t61 = add nsw i64 %t55, 48
  %t62 = add nsw i64 %t57, 48
  %t63 = add nsw i64 %t59, 48
  %t64 = shl i64 %t61, 8
  %t65 = shl i64 %t62, 16
  %t66 = shl i64 %t63, 24
  %t67 = or i64 %t60, %t64
  %t68 = or i64 %t67, %t65
  %t69 = or i64 %t68, %t66
  %t70 = shl i64 %t47, 32
  %t71 = or i64 %t69, %t70
  %t72 = shl i64 %t71, 8
  %t73 = or i64 %t21, %t72
  %t74 = lshr i64 %t71, 56
  %t77 = zext i64 %t14 to i128
  %t78 = mul i128 %t77, 12379400392853802749
  %t79 = lshr i128 %t78, 90
  %t75 = trunc i128 %t79 to i64
  %t80 = mul i64 %t75, 100000000
  %t76 = sub i64 %t14, %t80
  %t81 = add nsw i64 %t75, 48
  %t82 = mul nsw i64 %t76, 109951163
  %t83 = lshr i64 %t82, 40
  %t84 = mul nsw i64 %t83, 10000
  %t85 = sub nsw i64 %t76, %t84
  %t86 = mul nsw i64 %t85, 42949673
  %t87 = lshr i64 %t86, 32
  %t88 = mul nsw i64 %t87, 100
  %t89 = sub nsw i64 %t85, %t88
  %t90 = mul nsw i64 %t87, 103
  %t91 = lshr i64 %t90, 10
  %t92 = mul nsw i64 %t91, 10
  %t93 = sub nsw i64 %t87, %t92
  %t94 = mul nsw i64 %t89, 103
  %t95 = lshr i64 %t94, 10
  %t96 = mul nsw i64 %t95, 10
  %t97 = sub nsw i64 %t89, %t96
  %t98 = add nsw i64 %t91, 48
  %t99 = add nsw i64 %t93, 48
  %t100 = add nsw i64 %t95, 48
  %t101 = add nsw i64 %t97, 48
  %t102 = shl i64 %t99, 8
  %t103 = shl i64 %t100, 16
  %t104 = shl i64 %t101, 24
  %t105 = or i64 %t98, %t102
  %t106 = or i64 %t105, %t103
  %t107 = or i64 %t106, %t104
  %t108 = mul nsw i64 %t83, 42949673
  %t109 = lshr i64 %t108, 32
  %t110 = mul nsw i64 %t109, 100
  %t111 = sub nsw i64 %t83, %t110
  %t112 = mul nsw i64 %t109, 103
  %t113 = lshr i64 %t112, 10
  %t114 = mul nsw i64 %t113, 10
  %t115 = sub nsw i64 %t109, %t114
  %t116 = mul nsw i64 %t111, 103
  %t117 = lshr i64 %t116, 10
  %t118 = mul nsw i64 %t117, 10
  %t119 = sub nsw i64 %t111, %t118
  %t120 = add nsw i64 %t113, 48
  %t121 = add nsw i64 %t115, 48
  %t122 = add nsw i64 %t117, 48
  %t123 = add nsw i64 %t119, 48
  %t124 = shl i64 %t121, 8
  %t125 = shl i64 %t122, 16
  %t126 = shl i64 %t123, 24
  %t127 = or i64 %t120, %t124
  %t128 = or i64 %t127, %t125
  %t129 = or i64 %t128, %t126
  %t130 = shl i64 %t107, 32
  %t131 = or i64 %t129, %t130
  %t132 = shl i64 %t131, 8
  %t133 = or i64 %t81, %t132
  %t134 = lshr i64 %t131, 56
  %t136 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 0
  store i64 11257938143586, ptr %t136, align 1
  %t137 = or i64 %t74, 3631987494665062912
  %t138 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 6
  store i64 %t73, ptr %t138, align 1
  %t139 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 14
  store i64 %t137, ptr %t139, align 1
  %t140 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 22
  store i16 2621, ptr %t140, align 1
  %t141 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 24
  store i64 %t133, ptr %t141, align 1
  %t142 = or i64 %t134, 2560
  %t143 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 32
  store i64 %t142, ptr %t143, align 1
  %t144 = getelementptr inbounds [48 x i8], ptr %t135, i64 0, i64 0
  %t145 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t144, i64 34)
  %__exit60 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 0)
  unreachable
}

declare i64 @llvm.readcyclecounter()

