; rp module
define i32 @main() {
entry:
  %t15 = alloca [32 x i8]
  %t18 = alloca i64
  %t26 = alloca i64
  %t27 = alloca i64
  %t56 = alloca [32 x i8]
  %t65 = alloca i64
  %t73 = alloca i64
  %t74 = alloca i64
  %t0 = call i64 @llvm.readcyclecounter()
  %t1 = add i64 %t0, 4516432122045083318
  %t2 = zext i64 %t1 to i128
  %t3 = mul i128 %t2, 16646288086500911323
  %t4 = lshr i128 %t3, 64
  %t5 = trunc i128 %t4 to i64
  %t6 = trunc i128 %t3 to i64
  %t7 = xor i64 %t5, %t6
  %t8 = zext i64 %t7 to i128
  %t9 = mul i128 %t8, 1000
  %t10 = lshr i128 %t9, 64
  %t11 = trunc i128 %t10 to i64
  %t12 = sitofp i64 %t11 to double
  %t13 = fmul double %t12, 0.123
  %t14 = fdiv double %t13, 7.0
  %t16 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  store i32 171782502, ptr %t16, align 4
  store i64 4, ptr @.rp.outcur, align 8
  %t17 = getelementptr inbounds [32 x i8], ptr %t15, i64 0, i64 0
  %t19 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %t17, i64 32, ptr @.rp.s.fmt.g15, double %t13)
  %t20 = sext i32 %t19 to i64
  store i64 %t20, ptr %t18
  %t21 = call double @strtod(ptr %t17, ptr null)
  %t22 = fcmp oeq double %t21, %t13
  br i1 %t22, label %L1, label %L0
L0:
  %t23 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %t17, i64 32, ptr @.rp.s.fmt.g17, double %t13)
  %t24 = sext i32 %t23 to i64
  store i64 %t24, ptr %t18
  br label %L1
L1:
  %t25 = load i64, ptr %t18
  store i64 0, ptr %t26
  store i64 0, ptr %t27
  br label %L2
L2:
  %t28 = load i64, ptr %t26
  %t29 = icmp uge i64 %t28, %t25
  br i1 %t29, label %L6, label %L3
L3:
  %t30 = getelementptr inbounds [32 x i8], ptr %t15, i64 0, i64 %t28
  %t31 = load i8, ptr %t30, align 1
  %t32 = icmp eq i8 %t31, 46
  %t33 = icmp eq i8 %t31, 101
  %t34 = or i1 %t32, %t33
  %t35 = icmp eq i8 %t31, 69
  %t36 = or i1 %t34, %t35
  %t37 = icmp eq i8 %t31, 105
  %t38 = or i1 %t36, %t37
  %t39 = icmp eq i8 %t31, 110
  %t40 = or i1 %t38, %t39
  br i1 %t40, label %L4, label %L5
L4:
  store i64 1, ptr %t27
  br label %L6
L5:
  %t41 = load i64, ptr %t26
  %t42 = add nsw i64 %t41, 1
  store i64 %t42, ptr %t26
  br label %L2
L6:
  %t43 = load i64, ptr %t27
  %t44 = icmp eq i64 %t43, 0
  br i1 %t44, label %L7, label %L8
L7:
  %t45 = getelementptr inbounds [32 x i8], ptr %t15, i64 0, i64 %t25
  store i8 46, ptr %t45, align 1
  %t46 = add nsw i64 %t25, 1
  %t47 = getelementptr inbounds [32 x i8], ptr %t15, i64 0, i64 %t46
  store i8 48, ptr %t47, align 1
  %t48 = add nsw i64 %t25, 2
  store i64 %t48, ptr %t18
  br label %L8
L8:
  %t49 = load i64, ptr %t18
  %t50 = load i64, ptr @.rp.outcur, align 8
  %t51 = add nsw i64 %t50, %t49
  %t52 = icmp ule i64 %t51, 65536
  br i1 %t52, label %L9, label %L10, !prof !9101
L9:
  %t53 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 %t50
  %t54 = call ptr @memcpy(ptr %t53, ptr %t17, i64 %t49)
  %t55 = add nsw i64 %t50, %t49
  store i64 %t55, ptr @.rp.outcur, align 8
  br label %L11
L10:
  call void @__rt_write_slow(ptr %t17, i64 %t49)
  br label %L11
L11:
  %t57 = load i64, ptr @.rp.outcur, align 8
  %t58 = add nsw i64 %t57, 7
  %t59 = icmp ule i64 %t58, 65536
  br i1 %t59, label %L12, label %L13, !prof !9101
L12:
  %t60 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 %t57
  store i32 1713384458, ptr %t60, align 1
  %t61 = getelementptr inbounds i8, ptr %t60, i64 4
  store i16 15666, ptr %t61, align 1
  %t62 = getelementptr inbounds i8, ptr %t60, i64 6
  store i8 10, ptr %t62, align 1
  store i64 %t58, ptr @.rp.outcur, align 8
  br label %L14
L13:
  call void @rp.rt.outflush()
  %t63 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  store i64 2882036438150154, ptr %t63, align 1
  store i64 7, ptr @.rp.outcur, align 8
  br label %L14
L14:
  %t64 = getelementptr inbounds [32 x i8], ptr %t56, i64 0, i64 0
  %t66 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %t64, i64 32, ptr @.rp.s.fmt.g15, double %t14)
  %t67 = sext i32 %t66 to i64
  store i64 %t67, ptr %t65
  %t68 = call double @strtod(ptr %t64, ptr null)
  %t69 = fcmp oeq double %t68, %t14
  br i1 %t69, label %L16, label %L15
L15:
  %t70 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %t64, i64 32, ptr @.rp.s.fmt.g17, double %t14)
  %t71 = sext i32 %t70 to i64
  store i64 %t71, ptr %t65
  br label %L16
L16:
  %t72 = load i64, ptr %t65
  store i64 0, ptr %t73
  store i64 0, ptr %t74
  br label %L17
L17:
  %t75 = load i64, ptr %t73
  %t76 = icmp uge i64 %t75, %t72
  br i1 %t76, label %L21, label %L18
L18:
  %t77 = getelementptr inbounds [32 x i8], ptr %t56, i64 0, i64 %t75
  %t78 = load i8, ptr %t77, align 1
  %t79 = icmp eq i8 %t78, 46
  %t80 = icmp eq i8 %t78, 101
  %t81 = or i1 %t79, %t80
  %t82 = icmp eq i8 %t78, 69
  %t83 = or i1 %t81, %t82
  %t84 = icmp eq i8 %t78, 105
  %t85 = or i1 %t83, %t84
  %t86 = icmp eq i8 %t78, 110
  %t87 = or i1 %t85, %t86
  br i1 %t87, label %L19, label %L20
L19:
  store i64 1, ptr %t74
  br label %L21
L20:
  %t88 = load i64, ptr %t73
  %t89 = add nsw i64 %t88, 1
  store i64 %t89, ptr %t73
  br label %L17
L21:
  %t90 = load i64, ptr %t74
  %t91 = icmp eq i64 %t90, 0
  br i1 %t91, label %L22, label %L23
L22:
  %t92 = getelementptr inbounds [32 x i8], ptr %t56, i64 0, i64 %t72
  store i8 46, ptr %t92, align 1
  %t93 = add nsw i64 %t72, 1
  %t94 = getelementptr inbounds [32 x i8], ptr %t56, i64 0, i64 %t93
  store i8 48, ptr %t94, align 1
  %t95 = add nsw i64 %t72, 2
  store i64 %t95, ptr %t65
  br label %L23
L23:
  %t96 = load i64, ptr %t65
  %t97 = load i64, ptr @.rp.outcur, align 8
  %t98 = add nsw i64 %t97, %t96
  %t99 = icmp ule i64 %t98, 65536
  br i1 %t99, label %L24, label %L25, !prof !9101
L24:
  %t100 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 %t97
  %t101 = call ptr @memcpy(ptr %t100, ptr %t64, i64 %t96)
  %t102 = add nsw i64 %t97, %t96
  store i64 %t102, ptr @.rp.outcur, align 8
  br label %L26
L25:
  call void @__rt_write_slow(ptr %t64, i64 %t96)
  br label %L26
L26:
  %t103 = load i64, ptr @.rp.outcur, align 8
  %t104 = add nsw i64 %t103, 1
  %t105 = icmp ule i64 %t104, 65536
  br i1 %t105, label %L27, label %L28, !prof !9101
L27:
  %t106 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 %t103
  store i8 10, ptr %t106, align 1
  store i64 %t104, ptr @.rp.outcur, align 8
  br label %L29
L28:
  call void @rp.rt.outflush()
  %t107 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  store i8 10, ptr %t107, align 1
  store i64 1, ptr @.rp.outcur, align 8
  br label %L29
L29:
  call void @rp.rt.outflush()
  ret i32 0
}

declare i64 @llvm.readcyclecounter()
declare i64 @write(i32, ptr, i64)
declare i32 @snprintf(ptr, i64, ptr, ...)
declare double @strtod(ptr, ptr)
declare ptr @memcpy(ptr, ptr, i64)

@.rp.s.fmt.g15 = private unnamed_addr constant [6 x i8] c"%.15g\00"
@.rp.s.fmt.g17 = private unnamed_addr constant [6 x i8] c"%.17g\00"
@.rp.outbuf = private global [65536 x i8] zeroinitializer, align 64
@.rp.outcur = private global i64 0, align 8
declare i64 @writev(i32, ptr, i32)

define internal void @rp.rt.outflush() memory(readwrite, argmem: none, inaccessiblemem: none) nounwind {
  %len = load i64, ptr @.rp.outcur, align 8
  %nz = icmp ne i64 %len, 0
  br i1 %nz, label %go, label %done
go:
  %buf = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  %w = call i64 @write(i32 1, ptr %buf, i64 %len)
  store i64 0, ptr @.rp.outcur, align 8
  br label %done
done:
  ret void
}

define internal void @__rt_write_slow(ptr %data, i64 %len) cold noinline {
entry:
  %iov = alloca [2 x { ptr, i64 }], align 8
  %big = icmp ugt i64 %len, 4096
  br i1 %big, label %bigL, label %smallL
bigL:
  %cur = load i64, ptr @.rp.outcur, align 8
  %buf = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  %p0 = getelementptr inbounds [2 x { ptr, i64 }], ptr %iov, i64 0, i64 0
  %f0 = getelementptr inbounds { ptr, i64 }, ptr %p0, i32 0, i32 0
  store ptr %buf, ptr %f0, align 8
  %f1 = getelementptr inbounds { ptr, i64 }, ptr %p0, i32 0, i32 1
  store i64 %cur, ptr %f1, align 8
  %p1 = getelementptr inbounds [2 x { ptr, i64 }], ptr %iov, i64 0, i64 1
  %f2 = getelementptr inbounds { ptr, i64 }, ptr %p1, i32 0, i32 0
  store ptr %data, ptr %f2, align 8
  %f3 = getelementptr inbounds { ptr, i64 }, ptr %p1, i32 0, i32 1
  store i64 %len, ptr %f3, align 8
  %w = call i64 @writev(i32 1, ptr %iov, i32 2)
  store i64 0, ptr @.rp.outcur, align 8
  br label %done
smallL:
  call void @rp.rt.outflush()
  %buf2 = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  %m = call ptr @memcpy(ptr %buf2, ptr %data, i64 %len)
  store i64 %len, ptr @.rp.outcur, align 8
  br label %done
done:
  ret void
}

!9101 = !{!"branch_weights", i32 2000, i32 1}
