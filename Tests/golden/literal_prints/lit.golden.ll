; rp module
%rp.Str = type { ptr }
%rp.Bytes = type { ptr, i64, i64, i64 }
@rpS$f0$sc7a7d06a210e915e = private unnamed_addr constant [22 x i8] c"42\0A7\0A1\0A2.5\0Atrue\0Ahello\0A"
define internal void @rpInit$lit$h<PATHHASH>() {
entry:
  %t0 = getelementptr inbounds [22 x i8], ptr @rpS$f0$sc7a7d06a210e915e, i64 0, i64 0
  %t1 = call i64 asm sideeffect "syscall", "={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}"(i64 1, i64 1, ptr %t0, i64 22)
  ret void
}
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @rpInit$lit$h<PATHHASH>, ptr null }]

declare i64 @time(ptr)
declare i64 @write(i32, ptr, i64)
declare i32 @puts(ptr)
declare i32 @snprintf(ptr, i64, ptr, ...)
declare double @strtod(ptr, ptr)
declare i64 @strtoll(ptr, ptr, i32)
declare i32 @rand()
declare ptr @malloc(i64)
declare void @free(ptr)
declare ptr @memcpy(ptr, ptr, i64)
declare ptr @memmove(ptr, ptr, i64)
declare ptr @memset(ptr, i32, i64)
declare i32 @memcmp(ptr, ptr, i64)
declare double @pow(double, double)
declare double @log(double)
declare double @llvm.trunc.f64(double)
declare { i128, i1 } @llvm.umul.with.overflow.i128(i128, i128)
declare { i128, i1 } @llvm.sadd.with.overflow.i128(i128, i128)
declare { i128, i1 } @llvm.ssub.with.overflow.i128(i128, i128)
declare { i128, i1 } @llvm.smul.with.overflow.i128(i128, i128)
declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)

@.rp.s.none = private constant [4 x i8] c"none"
@.rp.s.false = private constant [5 x i8] c"false"
@.rp.s.true = private constant [4 x i8] c"true"
@.rp.s.bytesl = private constant [7 x i8] c"bytes(["
@.rp.s.bytesr = private constant [2 x i8] c"])"
@.rp.s.tn.int = private constant [6 x i8] c"int-64"
@.rp.s.tn.float = private constant [8 x i8] c"float-64"
@.rp.s.tn.string = private constant [6 x i8] c"string"
@.rp.s.tn.bytes = private constant [5 x i8] c"bytes"
@.rp.s.tn.bool = private constant [4 x i8] c"bool"
@.rp.s.tn.tuple = private constant [5 x i8] c"tuple"
@.rp.s.tn.intcore = private constant [3 x i8] c"int"
@.rp.s.tn.floatcore = private constant [5 x i8] c"float"
@.rp.s.tn.prehex = private constant [4 x i8] c"hex-"
@.rp.s.tn.prebin = private constant [7 x i8] c"binary-"
@.rp.s.tn.prebase = private constant [5 x i8] c"base-"
@.rp.s.tn.bigint = private constant [6 x i8] c"bigint"
@.rp.s.tn.bigfloat = private constant [8 x i8] c"bigfloat"
@.rp.s.fmt.g = private constant [5 x i8] c"%.*g\00"
@.rp.s.fmt.g2 = private constant [3 x i8] c"%g\00"
@.rp.s.fmt.g15 = private constant [6 x i8] c"%.15g\00"
@.rp.s.fmt.g17 = private constant [6 x i8] c"%.17g\00"
@.rp.s.fmt.d = private constant [3 x i8] c"%d\00"
define i32 @main() {
entry:
  ret i32 0
}
