#include "Codegen.h"

namespace rp::cli {

// print 输出优化运行时（专有分片，本文件独立实现 print 功能本身的优化）：
//  - @.rp.outbuf：65536B .bss 静态全缓冲（zeroinitializer，不占可执行文件体积、零初始化开销），
//    光标 @.rp.outcur（i64）紧随其后；
//  - 默认全缓冲：攒满 65536 字节才经 @rp.rt.outflush 一次 write(1,...) 发出；换行不触发刷新
//    （打破终端行缓冲的逐行系统调用）；仅程序退出（top-init 收尾）与显式读入等待前 flush
//    （读入点当前无存活发射路径，flush 恒备）；
//  - 逐字节追加由发射器寄存器直存 buf+cursor 槽位完成（CodegenEmitter::emitOutAppend*），
//    本文件只负责缓冲存储与整批写出；超长字符串（>4096B）走 writev 直通（同文件声明，
//    溢出刷新与超长直通转本文件冷慢路径函数（cold noinline，iovec alloca 只在其 entry 块）一次发齐）。
//  - 零开销准入：本片各部分按用户侧引用可达性组装发射（runtimeDeclsText 判定，见 CodegenRuntime.cpp）；
//    无调用点的慢路径定义不进 IR（iovec alloca 不落任何模块），无法预知的动态长度调用点一律带上。
const char* kRtOutBuf = R"RPIR(@.rp.outbuf = private global [65536 x i8] zeroinitializer, align 64
)RPIR";
const char* kRtOutCur = R"RPIR(@.rp.outcur = private global i64 0, align 8
)RPIR";
const char* kRtRng = R"RPIR(@.rp.rng = private global i64 0, align 8
)RPIR";
const char* kRtWritevDecl = R"RPIR(declare i64 @writev(i32, ptr, i32)
)RPIR";
const char* kRtOutflush = R"RPIR(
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
)RPIR";
const char* kRtFlushAppend = R"RPIR(
define internal void @__rt_flush_and_append(ptr %data, i64 %len) cold noinline {
entry:
  call void @rp.rt.outflush()
  %buf = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0
  %m = call ptr @memcpy(ptr %buf, ptr %data, i64 %len)
  store i64 %len, ptr @.rp.outcur, align 8
  ret void
}
)RPIR";
const char* kRtWriteSlow = R"RPIR(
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
)RPIR";
// 通用动态 double 格式化（运行时函数 @rp.rt.fmt_f64，调用点只出现一次调用）：
// 契约——%dst 至少 28B 可写，函数直写 %dst 并返回实际字节数（不含 NUL），返回值 <= 24。
// 口径为最短往返（与 std::to_chars general 的数字序列一致，呈现层同口径：固定/科学取短者、
// 平局取固定，整数形 fixed 尾部补 ".0"），由精确 Dragon4 算法直接生成最短数字串：
// 状态 (R,S,Mm,Mp) 以 18x64 位定长肢体保存（值域 < 2^1152 留足余量），无限精度区间迭代，
// 无缓存幂表、无 snprintf/strtod。入口先行拦截 inf/nan（指数位全 1）：按符号立即数写入
// inf/-inf/nan/-nan 直接返回。有限值返回长度上界 24B 是数学上界（最长形态
// -1.7976931348623157e+308 为 24B），调用方据此登记 max_len=24 预算（见融合 kind8）。
// 辅助函数 @rp.rt.limb_* 为肢体拷贝/移位初始化/乘小量/减乘/比较/零判，全部纯整数本地运算，
// 整个格式化过程零 libc 调用——含此调用的顶层程序可转裸 _start 入口（准入见 CodegenPrune）。
const char* kRtFmtF64 = R"RPIR(
define internal void @rp.rt.limb_copy(ptr %dst, ptr %src) nounwind willreturn memory(argmem: readwrite) {
entry:
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %done = icmp uge i64 %i, 18
  br i1 %done, label %exit, label %body
body:
  %gd = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 %i
  %gs = getelementptr inbounds [18 x i64], ptr %src, i64 0, i64 %i
  %v = load i64, ptr %gs, align 8
  store i64 %v, ptr %gd, align 8
  %in = add nsw i64 %i, 1
  br label %head
exit:
  ret void
}

define internal void @rp.rt.limb_init_shift(ptr %dst, i64 %val, i64 %shift) nounwind willreturn memory(argmem: readwrite) {
entry:
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %done = icmp uge i64 %i, 18
  br i1 %done, label %place, label %body
body:
  %gp = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 %i
  store i64 0, ptr %gp, align 8
  %in = add nsw i64 %i, 1
  br label %head
place:
  %wi = lshr i64 %shift, 6
  %bs = and i64 %shift, 63
  %gpw = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 %wi
  %old = load i64, ptr %gpw, align 8
  %sh = shl i64 %val, %bs
  %new = or i64 %old, %sh
  store i64 %new, ptr %gpw, align 8
  %hasHi = icmp ne i64 %bs, 0
  br i1 %hasHi, label %hi, label %exit
hi:
  %wi1 = add nsw i64 %wi, 1
  %rem = sub nsw i64 64, %bs
  %sh1 = lshr i64 %val, %rem
  %gp1 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 %wi1
  %old1 = load i64, ptr %gp1, align 8
  %new1 = or i64 %old1, %sh1
  store i64 %new1, ptr %gp1, align 8
  br label %exit
exit:
  ret void
}

define internal void @rp.rt.limb_mul_small(ptr %a, i64 %m) nounwind willreturn memory(argmem: readwrite) {
entry:
  %mx = zext i64 %m to i128
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %carry = phi i128 [ 0, %entry ], [ %carryNext, %body ]
  %done = icmp uge i64 %i, 18
  br i1 %done, label %exit, label %body
body:
  %gp = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %i
  %cur = load i64, ptr %gp, align 8
  %curx = zext i64 %cur to i128
  %p0 = mul i128 %curx, %mx
  %prod = add i128 %p0, %carry
  %lo = trunc i128 %prod to i64
  store i64 %lo, ptr %gp, align 8
  %carryNext = lshr i128 %prod, 64
  %in = add nsw i64 %i, 1
  br label %head
exit:
  ret void
}

define internal void @rp.rt.limb_submul(ptr %a, ptr %s, i64 %q) nounwind willreturn memory(argmem: readwrite) {
entry:
  %qx = zext i64 %q to i128
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %borrow = phi i64 [ 0, %entry ], [ %borrowNext, %body ]
  %carryP = phi i128 [ 0, %entry ], [ %carryNext, %body ]
  %done = icmp uge i64 %i, 18
  br i1 %done, label %exit, label %body
body:
  %ga = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %i
  %gs = getelementptr inbounds [18 x i64], ptr %s, i64 0, i64 %i
  %av = load i64, ptr %ga, align 8
  %sv = load i64, ptr %gs, align 8
  %svx = zext i64 %sv to i128
  %p0 = mul i128 %svx, %qx
  %prod = add i128 %p0, %carryP
  %lo = trunc i128 %prod to i64
  %b1 = icmp ult i64 %av, %lo
  %b1x = zext i1 %b1 to i64
  %s1 = sub i64 %av, %lo
  %b2 = icmp ult i64 %s1, %borrow
  %b2x = zext i1 %b2 to i64
  %s2 = sub i64 %s1, %borrow
  store i64 %s2, ptr %ga, align 8
  %borrowNext = add nsw i64 %b1x, %b2x
  %carryNext = lshr i128 %prod, 64
  %in = add nsw i64 %i, 1
  br label %head
exit:
  ret void
}

define internal i64 @rp.rt.limb_cmp(ptr %a, ptr %b) nounwind willreturn memory(argmem: read) {
entry:
  %ga = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 17
  %gb = getelementptr inbounds [18 x i64], ptr %b, i64 0, i64 17
  %av0 = load i64, ptr %ga, align 8
  %bv0 = load i64, ptr %gb, align 8
  %sa = icmp slt i64 %av0, 0
  %sb = icmp slt i64 %bv0, 0
  %diff = xor i1 %sa, %sb
  br i1 %diff, label %signDiff, label %head
signDiff:
  %rs = select i1 %sa, i64 -1, i64 1
  ret i64 %rs
head:
  %i = phi i64 [ 17, %entry ], [ %in, %body2 ]
  %done = icmp slt i64 %i, 0
  br i1 %done, label %eqL, label %body
body:
  %ga2 = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %i
  %gb2 = getelementptr inbounds [18 x i64], ptr %b, i64 0, i64 %i
  %av = load i64, ptr %ga2, align 8
  %bv = load i64, ptr %gb2, align 8
  %ne = icmp ne i64 %av, %bv
  br i1 %ne, label %diffL, label %body2
body2:
  %in = add nsw i64 %i, -1
  br label %head
diffL:
  %gt = icmp ugt i64 %av, %bv
  %rd = select i1 %gt, i64 1, i64 -1
  ret i64 %rd
eqL:
  ret i64 0
}

define internal i1 @rp.rt.limb_is_zero(ptr %a) nounwind willreturn memory(argmem: read) {
entry:
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %acc = phi i1 [ 0, %entry ], [ %accNext, %body ]
  %done = icmp uge i64 %i, 18
  br i1 %done, label %exit, label %body
body:
  %gp = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %i
  %v = load i64, ptr %gp, align 8
  %nz = icmp ne i64 %v, 0
  %accNext = or i1 %acc, %nz
  %in = add nsw i64 %i, 1
  br label %head
exit:
  %is0 = icmp eq i1 %acc, 0
  ret i1 %is0
}

define internal i64 @rp.rt.fmt_f64(double %val, ptr %dst) nounwind willreturn memory(argmem: readwrite) {
entry:
  %R = alloca [18 x i64]
  %S = alloca [18 x i64]
  %Mm = alloca [18 x i64]
  %Mp = alloca [18 x i64]
  %tmp = alloca [18 x i64]
  %digbuf = alloca [24 x i8]
  %outPos = alloca i64
  %bits = bitcast double %val to i64
  %sign = icmp slt i64 %bits, 0
  %exp = and i64 %bits, 9218868437227405312
  %special = icmp eq i64 %exp, 9218868437227405312
  br i1 %special, label %specialL, label %decode
specialL:
  %mant = and i64 %bits, 4503599627370495
  %isNan = icmp ne i64 %mant, 0
  %wInf = select i1 %sign, i32 1718511917, i32 6712937
  %wNan = select i1 %sign, i32 1851878957, i32 7233902
  %word = select i1 %isNan, i32 %wNan, i32 %wInf
  store i32 %word, ptr %dst, align 1
  %lenS = select i1 %sign, i64 4, i64 3
  ret i64 %lenS
decode:
  %e0 = lshr i64 %bits, 52
  %expbits = and i64 %e0, 2047
  %frac = and i64 %bits, 4503599627370495
  %sub = icmp eq i64 %expbits, 0
  %fracH = add nsw i64 %frac, 4503599627370496
  %f = select i1 %sub, i64 %frac, i64 %fracH
  %eN = sub nsw i64 %expbits, 1075
  %e = select i1 %sub, i64 -1074, i64 %eN
  %isZeroF = icmp eq i64 %f, 0
  br i1 %isZeroF, label %zeroL, label %initL
zeroL:
  %dz = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 0
  store i8 0, ptr %dz, align 1
  br label %presentJoin
initL:
  %isBottomF = icmp eq i64 %f, 4503599627370496
  %notSub = icmp eq i1 %sub, 0
  %binade = and i1 %isBottomF, %notSub
  %k1 = sub nsw i64 1, %e
  %k2 = sub nsw i64 2, %e
  %kbase = select i1 %binade, i64 %k2, i64 %k1
  %kneg = icmp slt i64 %kbase, 0
  %k = select i1 %kneg, i64 0, i64 %kbase
  %odd = and i64 %f, 1
  %even = icmp eq i64 %odd, 0
  %f2 = shl i64 %f, 1
  %f4 = shl i64 %f, 2
  %vMmReg = sub nsw i64 %f2, 1
  %vMp = add nsw i64 %f2, 1
  %vMmBot = sub nsw i64 %f4, 1
  %vMm = select i1 %binade, i64 %vMmBot, i64 %vMmReg
  %ek = add nsw i64 %e, %k
  %shMp = sub nsw i64 %ek, 1
  %shMmB = select i1 %binade, i64 %shMp, i64 %shMp
  %shMm = sub nsw i64 %shMmB, 1
  %shMmFinal = select i1 %binade, i64 %shMm, i64 %shMp
  call void @rp.rt.limb_init_shift(ptr %R, i64 %f, i64 %ek)
  call void @rp.rt.limb_init_shift(ptr %S, i64 1, i64 %k)
  call void @rp.rt.limb_init_shift(ptr %Mm, i64 %vMm, i64 %shMmFinal)
  call void @rp.rt.limb_init_shift(ptr %Mp, i64 %vMp, i64 %shMp)
  br label %sdChunkHead
sdChunkHead:
  %x = phi i64 [ 0, %initL ], [ %xnext, %sdChunkBody ]
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 10000000000000000000)
  %cmpSD = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %geSD = icmp sge i64 %cmpSD, 0
  br i1 %geSD, label %sdChunkBody, label %sdSingleHead
sdChunkBody:
  call void @rp.rt.limb_mul_small(ptr %S, i64 10000000000000000000)
  %xnext = add nsw i64 %x, 19
  br label %sdChunkHead
sdSingleHead:
  %x2 = phi i64 [ %x, %sdChunkHead ], [ %x2next, %sdSingleBody ]
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 10)
  %cmpSS = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %geSS = icmp sge i64 %cmpSS, 0
  br i1 %geSS, label %sdSingleBody, label %suChunkHead
sdSingleBody:
  call void @rp.rt.limb_mul_small(ptr %S, i64 10)
  %x2next = add nsw i64 %x2, 1
  br label %sdSingleHead
suChunkHead:
  %x3 = phi i64 [ %x2, %sdSingleHead ], [ %x3next, %suChunkBody ]
  call void @rp.rt.limb_copy(ptr %tmp, ptr %R)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 10000000000000000000)
  %cmpSU = call i64 @rp.rt.limb_cmp(ptr %tmp, ptr %S)
  %ltSU = icmp slt i64 %cmpSU, 0
  br i1 %ltSU, label %suChunkBody, label %suSingleHead
suChunkBody:
  call void @rp.rt.limb_mul_small(ptr %R, i64 10000000000000000000)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10000000000000000000)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10000000000000000000)
  %x3next = sub nsw i64 %x3, 19
  br label %suChunkHead
suSingleHead:
  %x4 = phi i64 [ %x3, %suChunkHead ], [ %x4next, %suSingleBody ]
  %cmpRvsS = call i64 @rp.rt.limb_cmp(ptr %R, ptr %S)
  %ltSS = icmp slt i64 %cmpRvsS, 0
  br i1 %ltSS, label %suSingleBody, label %loopL
suSingleBody:
  call void @rp.rt.limb_mul_small(ptr %R, i64 10)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10)
  %x4next = sub nsw i64 %x4, 1
  br label %suSingleHead
loopL:
  %idx = phi i64 [ 0, %suSingleHead ], [ %idxnext, %loopL ]
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 9)
  %cmp9 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c9 = icmp sge i64 %cmp9, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 8)
  %cmp8 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c8 = icmp sge i64 %cmp8, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 7)
  %cmp7 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c7 = icmp sge i64 %cmp7, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 6)
  %cmp6 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c6 = icmp sge i64 %cmp6, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 5)
  %cmp5 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c5 = icmp sge i64 %cmp5, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 4)
  %cmp4 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c4 = icmp sge i64 %cmp4, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 3)
  %cmp3 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c3 = icmp sge i64 %cmp3, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 2)
  %cmp2 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c2 = icmp sge i64 %cmp2, 0
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 1)
  %cmp1 = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %c1 = icmp sge i64 %cmp1, 0
  %qnext1 = select i1 %c1, i64 1, i64 0
  %qnext2 = select i1 %c2, i64 2, i64 %qnext1
  %qnext3 = select i1 %c3, i64 3, i64 %qnext2
  %qnext4 = select i1 %c4, i64 4, i64 %qnext3
  %qnext5 = select i1 %c5, i64 5, i64 %qnext4
  %qnext6 = select i1 %c6, i64 6, i64 %qnext5
  %qnext7 = select i1 %c7, i64 7, i64 %qnext6
  %qnext8 = select i1 %c8, i64 8, i64 %qnext7
  %q = select i1 %c9, i64 9, i64 %qnext8
  %dgp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %idx
  %qb = trunc i64 %q to i8
  store i8 %qb, ptr %dgp, align 1
  call void @rp.rt.limb_submul(ptr %R, ptr %S, i64 %q)
  call void @rp.rt.limb_mul_small(ptr %R, i64 10)
  call void @rp.rt.limb_submul(ptr %Mm, ptr %S, i64 %q)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10)
  call void @rp.rt.limb_submul(ptr %Mp, ptr %S, i64 %q)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10)
  %idxnext = add nsw i64 %idx, 1
  %mmTopG = getelementptr inbounds [18 x i64], ptr %Mm, i64 0, i64 17
  %mmTop = load i64, ptr %mmTopG, align 8
  %negMm = icmp slt i64 %mmTop, 0
  %zm = call i1 @rp.rt.limb_is_zero(ptr %Mm)
  %downEq = and i1 %zm, %even
  %downOk = or i1 %negMm, %downEq
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 10)
  %cmpUp = call i64 @rp.rt.limb_cmp(ptr %Mp, ptr %tmp)
  %upGt = icmp sgt i64 %cmpUp, 0
  %upEq0 = icmp eq i64 %cmpUp, 0
  %upEqIncl = and i1 %upEq0, %even
  %upOk = or i1 %upGt, %upEqIncl
  %stop = or i1 %downOk, %upOk
  br i1 %stop, label %decideL, label %loopL
decideL:
  call void @rp.rt.limb_copy(ptr %tmp, ptr %S)
  call void @rp.rt.limb_mul_small(ptr %tmp, i64 5)
  %cmpHalf = call i64 @rp.rt.limb_cmp(ptr %R, ptr %tmp)
  %lastIdx = sub nsw i64 %idxnext, 1
  %lgp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %lastIdx
  %ld8 = load i8, ptr %lgp, align 1
  %ld = zext i8 %ld8 to i64
  %lodd = and i64 %ld, 1
  %isOdd = icmp ne i64 %lodd, 0
  %gt5 = icmp sgt i64 %cmpHalf, 0
  %eq5 = icmp eq i64 %cmpHalf, 0
  %eqOdd = and i1 %eq5, %isOdd
  %bothUp = or i1 %gt5, %eqOdd
  %both = and i1 %downOk, %upOk
  %bothUpSel = and i1 %both, %bothUp
  %notDown = icmp eq i1 %downOk, 0
  %upOnly = and i1 %upOk, %notDown
  %doIncr = or i1 %upOnly, %bothUpSel
  br i1 %doIncr, label %incrHead, label %presentJoin
incrHead:
  %pos = phi i64 [ %lastIdx, %decideL ], [ %posnext, %incrCarry ]
  %xcur = phi i64 [ %x4, %decideL ], [ %xcur, %incrCarry ]
  %gp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %pos
  %d8 = load i8, ptr %gp, align 1
  %d = zext i8 %d8 to i64
  %is9 = icmp eq i64 %d, 9
  br i1 %is9, label %incrCarry, label %incrDone1
incrCarry:
  store i8 0, ptr %gp, align 1
  %posnext = sub nsw i64 %pos, 1
  %neg = icmp slt i64 %posnext, 0
  br i1 %neg, label %incrOverflow, label %incrHead
incrDone1:
  %d1 = add nsw i64 %d, 1
  %d1b = trunc i64 %d1 to i8
  store i8 %d1b, ptr %gp, align 1
  br label %presentJoin
incrOverflow:
  %gpE = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 0
  store i8 1, ptr %gpE, align 1
  %idxOv = add nsw i64 0, 1
  %xOv = add nsw i64 %xcur, 1
  br label %presentJoin
presentJoin:
  %k0 = phi i64 [ %idxnext, %decideL ], [ %idxnext, %incrDone1 ], [ %idxOv, %incrOverflow ], [ 1, %zeroL ]
  %X0 = phi i64 [ %x4, %decideL ], [ %xcur, %incrDone1 ], [ %xOv, %incrOverflow ], [ 0, %zeroL ]
  br label %stripHead
stripHead:
  %si = phi i64 [ %k0, %presentJoin ], [ %sinext, %stripBody ]
  %dec = sub nsw i64 %si, 1
  %sgp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %dec
  %sd8 = load i8, ptr %sgp, align 1
  %sd = zext i8 %sd8 to i64
  %szero = icmp eq i64 %sd, 0
  %sgt1 = icmp sgt i64 %si, 1
  %scont = and i1 %szero, %sgt1
  br i1 %scont, label %stripBody, label %stripDone
stripBody:
  %sinext = sub nsw i64 %si, 1
  br label %stripHead
stripDone:
  %keff = phi i64 [ %si, %stripHead ]
  %signLen = zext i1 %sign to i64
  %pointPos = add nsw i64 %X0, 1
  %xneg = icmp slt i64 %X0, 0
  %nx = sub nsw i64 0, %X0
  %absX = select i1 %xneg, i64 %nx, i64 %X0
  %ge100 = icmp sge i64 %absX, 100
  %expDig = select i1 %ge100, i64 3, i64 2
  %keffGt1 = icmp sgt i64 %keff, 1
  %sciExtra = select i1 %keffGt1, i64 1, i64 0
  %sciLen1 = add nsw i64 %signLen, %keff
  %sciLen2 = add nsw i64 %sciLen1, %sciExtra
  %sciLen3 = add nsw i64 %sciLen2, 2
  %sciLen = add nsw i64 %sciLen3, %expDig
  %condA = icmp sge i64 %pointPos, %keff
  %lenA0 = add nsw i64 %pointPos, 2
  %lenA = add nsw i64 %signLen, %lenA0
  %condB = icmp sgt i64 %pointPos, 0
  %lenB0 = add nsw i64 %keff, 1
  %lenB = add nsw i64 %lenB0, %signLen
  %negPP = sub nsw i64 0, %pointPos
  %lenC0 = add nsw i64 %negPP, %keff
  %lenC1 = add nsw i64 %lenC0, 2
  %lenC = add nsw i64 %lenC1, %signLen
  %fixedLen0 = select i1 %condB, i64 %lenB, i64 %lenC
  %fixedLen = select i1 %condA, i64 %lenA, i64 %fixedLen0
  %useSci = icmp ult i64 %sciLen, %fixedLen
  store i64 0, ptr %outPos, align 8
  br i1 %sign, label %signStore, label %sciDecide
signStore:
  %sgp2 = getelementptr inbounds i8, ptr %dst, i64 0
  store i8 45, ptr %sgp2, align 1
  store i64 1, ptr %outPos, align 8
  br label %sciDecide
sciDecide:
  br i1 %useSci, label %sciBlock, label %fixedDecide
sciBlock:
  %d0gp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 0
  %d0 = load i8, ptr %d0gp, align 1
  %d0c = add i8 %d0, 48
  %o1 = load i64, ptr %outPos, align 8
  %p1 = getelementptr inbounds i8, ptr %dst, i64 %o1
  store i8 %d0c, ptr %p1, align 1
  %o1n = add nsw i64 %o1, 1
  store i64 %o1n, ptr %outPos, align 8
  br i1 %keffGt1, label %sciFrac, label %sciExp
sciFrac:
  %dot1 = load i64, ptr %outPos, align 8
  %dot1p = getelementptr inbounds i8, ptr %dst, i64 %dot1
  store i8 46, ptr %dot1p, align 1
  %dot1n = add nsw i64 %dot1, 1
  store i64 %dot1n, ptr %outPos, align 8
  br label %run1Head
run1Head:
  %rj1 = phi i64 [ 1, %sciFrac ], [ %rj1n, %run1Body ]
  %rdone1 = icmp sge i64 %rj1, %keff
  br i1 %rdone1, label %run1Done, label %run1Body
run1Body:
  %rgp1 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj1
  %rd8_1 = load i8, ptr %rgp1, align 1
  %ro1 = load i64, ptr %outPos, align 8
  %rp1 = getelementptr inbounds i8, ptr %dst, i64 %ro1
  %rdc1 = add i8 %rd8_1, 48
  store i8 %rdc1, ptr %rp1, align 1
  %ron1 = add nsw i64 %ro1, 1
  store i64 %ron1, ptr %outPos, align 8
  %rj1n = add nsw i64 %rj1, 1
  br label %run1Head
run1Done:
  br label %sciExp
sciExp:
  %ech = load i64, ptr %outPos, align 8
  %echp = getelementptr inbounds i8, ptr %dst, i64 %ech
  store i8 101, ptr %echp, align 1
  %echn = add nsw i64 %ech, 1
  store i64 %echn, ptr %outPos, align 8
  %xge = icmp sge i64 %X0, 0
  %esig = select i1 %xge, i8 43, i8 45
  %o2 = load i64, ptr %outPos, align 8
  %p2 = getelementptr inbounds i8, ptr %dst, i64 %o2
  store i8 %esig, ptr %p2, align 1
  %o2n = add nsw i64 %o2, 1
  store i64 %o2n, ptr %outPos, align 8
  br i1 %ge100, label %exp3, label %expChk10
expChk10:
  %ge10 = icmp sge i64 %absX, 10
  br i1 %ge10, label %exp2, label %exp1
exp3:
  %eh = sdiv i64 %absX, 100
  %eh8 = trunc i64 %eh to i8
  %ehc = add i8 %eh8, 48
  %o3 = load i64, ptr %outPos, align 8
  %p3 = getelementptr inbounds i8, ptr %dst, i64 %o3
  store i8 %ehc, ptr %p3, align 1
  %o3n = add nsw i64 %o3, 1
  store i64 %o3n, ptr %outPos, align 8
  %er1 = srem i64 %absX, 100
  %et3 = sdiv i64 %er1, 10
  %et3b = trunc i64 %et3 to i8
  %etc3 = add i8 %et3b, 48
  %o4 = load i64, ptr %outPos, align 8
  %p4 = getelementptr inbounds i8, ptr %dst, i64 %o4
  store i8 %etc3, ptr %p4, align 1
  %o4n = add nsw i64 %o4, 1
  store i64 %o4n, ptr %outPos, align 8
  %eo3 = srem i64 %er1, 10
  %eo3b = trunc i64 %eo3 to i8
  %eoc3 = add i8 %eo3b, 48
  %o5 = load i64, ptr %outPos, align 8
  %p5 = getelementptr inbounds i8, ptr %dst, i64 %o5
  store i8 %eoc3, ptr %p5, align 1
  %o5n = add nsw i64 %o5, 1
  store i64 %o5n, ptr %outPos, align 8
  br label %finishL
exp2:
  %et = sdiv i64 %absX, 10
  %etb = trunc i64 %et to i8
  %etc = add i8 %etb, 48
  %o6 = load i64, ptr %outPos, align 8
  %p6 = getelementptr inbounds i8, ptr %dst, i64 %o6
  store i8 %etc, ptr %p6, align 1
  %o6n = add nsw i64 %o6, 1
  store i64 %o6n, ptr %outPos, align 8
  %eo = srem i64 %absX, 10
  %eob = trunc i64 %eo to i8
  %eoc = add i8 %eob, 48
  %o7 = load i64, ptr %outPos, align 8
  %p7 = getelementptr inbounds i8, ptr %dst, i64 %o7
  store i8 %eoc, ptr %p7, align 1
  %o7n = add nsw i64 %o7, 1
  store i64 %o7n, ptr %outPos, align 8
  br label %finishL
exp1:
  %zero1 = load i64, ptr %outPos, align 8
  %zero1p = getelementptr inbounds i8, ptr %dst, i64 %zero1
  store i8 48, ptr %zero1p, align 1
  %zero1n = add nsw i64 %zero1, 1
  store i64 %zero1n, ptr %outPos, align 8
  %eo1b = trunc i64 %absX to i8
  %eoc1 = add i8 %eo1b, 48
  %o8 = load i64, ptr %outPos, align 8
  %p8 = getelementptr inbounds i8, ptr %dst, i64 %o8
  store i8 %eoc1, ptr %p8, align 1
  %o8n = add nsw i64 %o8, 1
  store i64 %o8n, ptr %outPos, align 8
  br label %finishL
fixedDecide:
  br i1 %condA, label %fixedInt, label %fixedFracDecide
fixedInt:
  br label %run2Head
run2Head:
  %rj2 = phi i64 [ 0, %fixedInt ], [ %rj2n, %run2Body ]
  %rdone2 = icmp sge i64 %rj2, %keff
  br i1 %rdone2, label %run2Done, label %run2Body
run2Body:
  %rgp2 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj2
  %rd8_2 = load i8, ptr %rgp2, align 1
  %ro2 = load i64, ptr %outPos, align 8
  %rp2 = getelementptr inbounds i8, ptr %dst, i64 %ro2
  %rdc2 = add i8 %rd8_2, 48
  store i8 %rdc2, ptr %rp2, align 1
  %ron2 = add nsw i64 %ro2, 1
  store i64 %ron2, ptr %outPos, align 8
  %rj2n = add nsw i64 %rj2, 1
  br label %run2Head
run2Done:
  %zcnt = sub nsw i64 %pointPos, %keff
  br label %z3Head
z3Head:
  %rc3 = phi i64 [ %zcnt, %run2Done ], [ %rc3n, %z3Body ]
  %rzdone3 = icmp sle i64 %rc3, 0
  br i1 %rzdone3, label %z3Done, label %z3Body
z3Body:
  %zo3 = load i64, ptr %outPos, align 8
  %zp3 = getelementptr inbounds i8, ptr %dst, i64 %zo3
  store i8 48, ptr %zp3, align 1
  %zon3 = add nsw i64 %zo3, 1
  store i64 %zon3, ptr %outPos, align 8
  %rc3n = sub nsw i64 %rc3, 1
  br label %z3Head
z3Done:
  %dot2 = load i64, ptr %outPos, align 8
  %dot2p = getelementptr inbounds i8, ptr %dst, i64 %dot2
  store i8 46, ptr %dot2p, align 1
  %dot2n = add nsw i64 %dot2, 1
  store i64 %dot2n, ptr %outPos, align 8
  %zero2 = load i64, ptr %outPos, align 8
  %zero2p = getelementptr inbounds i8, ptr %dst, i64 %zero2
  store i8 48, ptr %zero2p, align 1
  %zero2n = add nsw i64 %zero2, 1
  store i64 %zero2n, ptr %outPos, align 8
  br label %finishL
fixedFracDecide:
  br i1 %condB, label %fixedMid, label %fixedSmall
fixedMid:
  br label %run4Head
run4Head:
  %rj4 = phi i64 [ 0, %fixedMid ], [ %rj4n, %run4Body ]
  %rdone4 = icmp sge i64 %rj4, %pointPos
  br i1 %rdone4, label %run4Done, label %run4Body
run4Body:
  %rgp4 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj4
  %rd8_4 = load i8, ptr %rgp4, align 1
  %ro4 = load i64, ptr %outPos, align 8
  %rp4 = getelementptr inbounds i8, ptr %dst, i64 %ro4
  %rdc4 = add i8 %rd8_4, 48
  store i8 %rdc4, ptr %rp4, align 1
  %ron4 = add nsw i64 %ro4, 1
  store i64 %ron4, ptr %outPos, align 8
  %rj4n = add nsw i64 %rj4, 1
  br label %run4Head
run4Done:
  %dot3 = load i64, ptr %outPos, align 8
  %dot3p = getelementptr inbounds i8, ptr %dst, i64 %dot3
  store i8 46, ptr %dot3p, align 1
  %dot3n = add nsw i64 %dot3, 1
  store i64 %dot3n, ptr %outPos, align 8
  br label %run5Head
run5Head:
  %rj5 = phi i64 [ %pointPos, %run4Done ], [ %rj5n, %run5Body ]
  %rdone5 = icmp sge i64 %rj5, %keff
  br i1 %rdone5, label %run5Done, label %run5Body
run5Body:
  %rgp5 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj5
  %rd8_5 = load i8, ptr %rgp5, align 1
  %ro5 = load i64, ptr %outPos, align 8
  %rp5 = getelementptr inbounds i8, ptr %dst, i64 %ro5
  %rdc5 = add i8 %rd8_5, 48
  store i8 %rdc5, ptr %rp5, align 1
  %ron5 = add nsw i64 %ro5, 1
  store i64 %ron5, ptr %outPos, align 8
  %rj5n = add nsw i64 %rj5, 1
  br label %run5Head
run5Done:
  br label %finishL
fixedSmall:
  %zero3 = load i64, ptr %outPos, align 8
  %zero3p = getelementptr inbounds i8, ptr %dst, i64 %zero3
  store i8 48, ptr %zero3p, align 1
  %zero3n = add nsw i64 %zero3, 1
  store i64 %zero3n, ptr %outPos, align 8
  %dot4 = load i64, ptr %outPos, align 8
  %dot4p = getelementptr inbounds i8, ptr %dst, i64 %dot4
  store i8 46, ptr %dot4p, align 1
  %dot4n = add nsw i64 %dot4, 1
  store i64 %dot4n, ptr %outPos, align 8
  %zcnt2 = sub nsw i64 0, %pointPos
  br label %z6Head
z6Head:
  %rc6 = phi i64 [ %zcnt2, %fixedSmall ], [ %rc6n, %z6Body ]
  %rzdone6 = icmp sle i64 %rc6, 0
  br i1 %rzdone6, label %z6Done, label %z6Body
z6Body:
  %zo6 = load i64, ptr %outPos, align 8
  %zp6 = getelementptr inbounds i8, ptr %dst, i64 %zo6
  store i8 48, ptr %zp6, align 1
  %zon6 = add nsw i64 %zo6, 1
  store i64 %zon6, ptr %outPos, align 8
  %rc6n = sub nsw i64 %rc6, 1
  br label %z6Head
z6Done:
  br label %run7Head
run7Head:
  %rj7 = phi i64 [ 0, %z6Done ], [ %rj7n, %run7Body ]
  %rdone7 = icmp sge i64 %rj7, %keff
  br i1 %rdone7, label %run7Done, label %run7Body
run7Body:
  %rgp7 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj7
  %rd8_7 = load i8, ptr %rgp7, align 1
  %ro7 = load i64, ptr %outPos, align 8
  %rp7 = getelementptr inbounds i8, ptr %dst, i64 %ro7
  %rdc7 = add i8 %rd8_7, 48
  store i8 %rdc7, ptr %rp7, align 1
  %ron7 = add nsw i64 %ro7, 1
  store i64 %ron7, ptr %outPos, align 8
  %rj7n = add nsw i64 %rj7, 1
  br label %run7Head
run7Done:
  br label %finishL
finishL:
  %flen = load i64, ptr %outPos, align 8
  ret i64 %flen
}
)RPIR";

const char* kRtProf = R"RPIR(
!9101 = !{!"branch_weights", i32 2000, i32 1}
)RPIR";

std::string runtimePrintText(bool keepBuf, bool keepRng, bool keepOutflush, bool keepFlushAppend, bool keepSlow, bool keepProf, bool keepCur, bool keepFmtF64) {
    // 编译期可达性组装：判定依据见 CodegenRuntime.cpp 的 runtimeDeclsText；被裁剪部分不进 IR。
    // 全保留时与旧整片文本逐字一致（分块边界即旧文本的空行分隔处）。
    std::string out;
    if (keepBuf) out += kRtOutBuf;
    if (keepCur) out += kRtOutCur;
    if (keepRng) out += kRtRng;
    if (keepSlow) out += kRtWritevDecl;
    if (keepOutflush) out += kRtOutflush;
    if (keepFlushAppend) out += kRtFlushAppend;
    if (keepSlow) out += kRtWriteSlow;
    if (keepFmtF64) out += kRtFmtF64;
    if (keepProf) out += kRtProf;
    return out;
}

}  // namespace rp::cli
