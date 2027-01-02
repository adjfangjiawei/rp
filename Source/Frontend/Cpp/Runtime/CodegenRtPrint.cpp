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
// 性能结构：辅助函数按有效肢体长度 %len 运算（无符号量上界由 %S 长度 +2 界定，高位恒零），
// 数位循环以最高肢体估商（divq 单指令 128÷64 商 + 至多 5 次修正）代替试商探针，证界如下：
// 记 ti 为 S 最高非零肢体下标、s=S[ti]∈[1,B)、B=2^64、dv=s+1，数位循环不变量 R<10S、真值商 q<=9。
// ①不溢出：R[ti+1]*B^(ti+1)<=R<10S<10*dv*B^ti ⇒ R[ti+1]<10*dv/B<=dv（B>=10），故被除数 <dv*B、
//   商 <B，divq 不触发 #DE；②不过估：N=floor(R/B^ti)=R[ti+1]*B+R[ti]（R<10S<B^(ti+2) 高肢恒零），
//   qhat=floor(N/dv)，由 S<dv*B^ti 得 qhat*S<qhat*dv*B^ti<=N*B^ti<=R ⇒ qhat<=q；
// ③误差：qs*B^ti<=qS<=R<(N+1)*B^ti ⇒ qs<=N<(qhat+1)*dv ⇒ (q-qhat)s<=qhat+s；与
//   qhat=q-(q-qhat)<=9-(q-qhat) 合得 (q-qhat)(s+1)<=9+s ⇒ q-qhat<=5（s=1 最紧）；
// ④s=B-1 时 dv 回绕为 0：跳过 divq（不执行、不触发 #DE），取 qhat=R[ti+1]，由 S<B^(ti+1) 同理 qhat<=q；
// ⑤ti=17 时 R[18] 按数组表示恒 0：加载下标钳至 17 并 select 0，杜绝越界读。
// 呈现阶段游标为 SSA phi 寄存器（零栈往返）。limb_cmp 为无符号比较（含符号量 Mm
// 不经此函数，其符号由 limb_submul 的最终借位逐轮跟踪）。试商/比较探针走
// limb_cmp_mul 流式比较（S*m 逐肢体即时比较，不经临时缓冲）。
const char* kRtFmtF64 = R"RPIR(
define internal void @rp.rt.limb_init_shift(ptr %dst, i64 %val, i64 %shift) nounwind willreturn memory(argmem: readwrite) {
entry:
  %g0 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 0
  store i64 0, ptr %g0, align 8
  %g1 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 1
  store i64 0, ptr %g1, align 8
  %g2 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 2
  store i64 0, ptr %g2, align 8
  %g3 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 3
  store i64 0, ptr %g3, align 8
  %g4 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 4
  store i64 0, ptr %g4, align 8
  %g5 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 5
  store i64 0, ptr %g5, align 8
  %g6 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 6
  store i64 0, ptr %g6, align 8
  %g7 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 7
  store i64 0, ptr %g7, align 8
  %g8 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 8
  store i64 0, ptr %g8, align 8
  %g9 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 9
  store i64 0, ptr %g9, align 8
  %g10 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 10
  store i64 0, ptr %g10, align 8
  %g11 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 11
  store i64 0, ptr %g11, align 8
  %g12 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 12
  store i64 0, ptr %g12, align 8
  %g13 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 13
  store i64 0, ptr %g13, align 8
  %g14 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 14
  store i64 0, ptr %g14, align 8
  %g15 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 15
  store i64 0, ptr %g15, align 8
  %g16 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 16
  store i64 0, ptr %g16, align 8
  %g17 = getelementptr inbounds [18 x i64], ptr %dst, i64 0, i64 17
  store i64 0, ptr %g17, align 8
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

define internal void @rp.rt.limb_mul_small(ptr %a, i64 %m, i64 %len) nounwind willreturn memory(argmem: readwrite) {
entry:
  %mx = zext i64 %m to i128
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %carry = phi i128 [ 0, %entry ], [ %carryNext, %body ]
  %done = icmp uge i64 %i, %len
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
  %hasRoom = icmp ult i64 %len, 18
  br i1 %hasRoom, label %carryStore, label %doneL
carryStore:
  %cg = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %len
  %cv = trunc i128 %carry to i64
  store i64 %cv, ptr %cg, align 8
  br label %doneL
doneL:
  ret void
}

define internal i64 @rp.rt.limb_submul(ptr %a, ptr %s, i64 %q, i64 %len) nounwind willreturn memory(argmem: readwrite) {
entry:
  %qx = zext i64 %q to i128
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %borrow = phi i64 [ 0, %entry ], [ %borrowNext, %body ]
  %carryP = phi i128 [ 0, %entry ], [ %carryNext, %body ]
  %done = icmp uge i64 %i, %len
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
  ret i64 %borrow
}

define internal i64 @rp.rt.limb_cmp(ptr %a, ptr %b, i64 %len) nounwind willreturn memory(argmem: read) {
entry:
  %i0 = sub nsw i64 %len, 1
  br label %head
head:
  %i = phi i64 [ %i0, %entry ], [ %in, %body2 ]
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

define internal i64 @rp.rt.limb_cmp_mul(ptr %a, ptr %b, i64 %m, i64 %len) nounwind willreturn memory(argmem: read) {
entry:
  %mx = zext i64 %m to i128
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %carry = phi i128 [ 0, %entry ], [ %carryNext, %body ]
  %diff = phi i64 [ 0, %entry ], [ %diffNext, %body ]
  %done = icmp uge i64 %i, %len
  br i1 %done, label %exit, label %body
body:
  %ga = getelementptr inbounds [18 x i64], ptr %a, i64 0, i64 %i
  %gb = getelementptr inbounds [18 x i64], ptr %b, i64 0, i64 %i
  %av = load i64, ptr %ga, align 8
  %bv = load i64, ptr %gb, align 8
  %bvx = zext i64 %bv to i128
  %p0 = mul i128 %bvx, %mx
  %prod = add i128 %p0, %carry
  %lo = trunc i128 %prod to i64
  %gt = icmp ugt i64 %av, %lo
  %lt = icmp ult i64 %av, %lo
  %d1 = select i1 %lt, i64 -1, i64 %diff
  %diffNext = select i1 %gt, i64 1, i64 %d1
  %carryNext = lshr i128 %prod, 64
  %in = add nsw i64 %i, 1
  br label %head
exit:
  %hasCarry = icmp ne i128 %carry, 0
  %res = select i1 %hasCarry, i64 -1, i64 %diff
  ret i64 %res
}

define internal i1 @rp.rt.limb_is_zero(ptr %a, i64 %len) nounwind willreturn memory(argmem: read) {
entry:
  br label %head
head:
  %i = phi i64 [ 0, %entry ], [ %in, %body ]
  %acc = phi i1 [ 0, %entry ], [ %accNext, %body ]
  %done = icmp uge i64 %i, %len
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
  %digbuf = alloca [24 x i8]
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
  %ls0a = lshr i64 %k, 6
  %lenS0 = add nsw i64 %ls0a, 1
  %lr0a = add nsw i64 %ek, 52
  %lr0b = lshr i64 %lr0a, 6
  %lenR0 = add nsw i64 %lr0b, 1
  %lm0a = add nsw i64 %shMp, 53
  %lm0b = lshr i64 %lm0a, 6
  %lenMp0 = add nsw i64 %lm0b, 1
  br label %sdChunkHead
sdChunkHead:
  %x = phi i64 [ 0, %initL ], [ %xnext, %sdChunkBody ]
  %ls = phi i64 [ %lenS0, %initL ], [ %lsNext, %sdChunkBody ]
  %ls1 = add nsw i64 %ls, 1
  %rge1 = icmp sge i64 %lenR0, %ls1
  %clSD0 = select i1 %rge1, i64 %lenR0, i64 %ls1
  %clSDc = icmp sge i64 %clSD0, 18
  %clSD = select i1 %clSDc, i64 18, i64 %clSD0
  %cmpSD = call i64 @rp.rt.limb_cmp_mul(ptr %R, ptr %S, i64 10000000000000000000, i64 %clSD)
  %geSD = icmp sge i64 %cmpSD, 0
  br i1 %geSD, label %sdChunkBody, label %sdSingleHead
sdChunkBody:
  call void @rp.rt.limb_mul_small(ptr %S, i64 10000000000000000000, i64 %ls)
  %xnext = add nsw i64 %x, 19
  %lnS = add nsw i64 %ls, 1
  %capS = icmp sge i64 %lnS, 18
  %lsNext = select i1 %capS, i64 18, i64 %lnS
  br label %sdChunkHead
sdSingleHead:
  %x2 = phi i64 [ %x, %sdChunkHead ], [ %x2next, %sdSingleBody ]
  %ls2 = phi i64 [ %ls, %sdChunkHead ], [ %ls2Next, %sdSingleBody ]
  %ls2p1 = add nsw i64 %ls2, 1
  %rge2 = icmp sge i64 %lenR0, %ls2p1
  %clSS0 = select i1 %rge2, i64 %lenR0, i64 %ls2p1
  %clSSc = icmp sge i64 %clSS0, 18
  %clSS = select i1 %clSSc, i64 18, i64 %clSS0
  %cmpSS = call i64 @rp.rt.limb_cmp_mul(ptr %R, ptr %S, i64 10, i64 %clSS)
  %geSS = icmp sge i64 %cmpSS, 0
  br i1 %geSS, label %sdSingleBody, label %suChunkHead
sdSingleBody:
  call void @rp.rt.limb_mul_small(ptr %S, i64 10, i64 %ls2)
  %x2next = add nsw i64 %x2, 1
  %lnS2 = add nsw i64 %ls2, 1
  %capS2 = icmp sge i64 %lnS2, 18
  %ls2Next = select i1 %capS2, i64 18, i64 %lnS2
  br label %sdSingleHead
suChunkHead:
  %x3 = phi i64 [ %x2, %sdSingleHead ], [ %x3next, %suChunkBody ]
  %ls3 = phi i64 [ %ls2, %sdSingleHead ], [ %ls3, %suChunkBody ]
  %lr = phi i64 [ %lenR0, %sdSingleHead ], [ %lrNext, %suChunkBody ]
  %lmp = phi i64 [ %lenMp0, %sdSingleHead ], [ %lmpNext, %suChunkBody ]
  %lr1 = add nsw i64 %lr, 1
  %sge3 = icmp sge i64 %ls3, %lr1
  %clSU0 = select i1 %sge3, i64 %ls3, i64 %lr1
  %clSUc = icmp sge i64 %clSU0, 18
  %clSU = select i1 %clSUc, i64 18, i64 %clSU0
  %cmpSU = call i64 @rp.rt.limb_cmp_mul(ptr %S, ptr %R, i64 10000000000000000000, i64 %clSU)
  %ltSU = icmp sgt i64 %cmpSU, 0
  br i1 %ltSU, label %suChunkBody, label %suSingleHead
suChunkBody:
  call void @rp.rt.limb_mul_small(ptr %R, i64 10000000000000000000, i64 %lr)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10000000000000000000, i64 %lmp)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10000000000000000000, i64 %lmp)
  %x3next = sub nsw i64 %x3, 19
  %lnR = add nsw i64 %lr, 1
  %capR3 = icmp sge i64 %lnR, 18
  %lrNext = select i1 %capR3, i64 18, i64 %lnR
  %lnM = add nsw i64 %lmp, 1
  %capM3 = icmp sge i64 %lnM, 18
  %lmpNext = select i1 %capM3, i64 18, i64 %lnM
  br label %suChunkHead
suSingleHead:
  %x4 = phi i64 [ %x3, %suChunkHead ], [ %x4next, %suSingleBody ]
  %ls4 = phi i64 [ %ls3, %suChunkHead ], [ %ls4, %suSingleBody ]
  %lr2 = phi i64 [ %lr, %suChunkHead ], [ %lr2Next, %suSingleBody ]
  %lmp2 = phi i64 [ %lmp, %suChunkHead ], [ %lmp2Next, %suSingleBody ]
  %sge4 = icmp sge i64 %ls4, %lr2
  %clRS = select i1 %sge4, i64 %ls4, i64 %lr2
  %cmpRvsS = call i64 @rp.rt.limb_cmp(ptr %R, ptr %S, i64 %clRS)
  %ltSS = icmp slt i64 %cmpRvsS, 0
  br i1 %ltSS, label %suSingleBody, label %preLoop
suSingleBody:
  call void @rp.rt.limb_mul_small(ptr %R, i64 10, i64 %lr2)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10, i64 %lmp2)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10, i64 %lmp2)
  %x4next = sub nsw i64 %x4, 1
  %lnR2 = add nsw i64 %lr2, 1
  %capR4 = icmp sge i64 %lnR2, 18
  %lr2Next = select i1 %capR4, i64 18, i64 %lnR2
  %lnM2 = add nsw i64 %lmp2, 1
  %capM4 = icmp sge i64 %lnM2, 18
  %lmp2Next = select i1 %capM4, i64 18, i64 %lnM2
  br label %suSingleHead
preLoop:
  br label %scanHead
scanHead:
  %ti = phi i64 [ 17, %preLoop ], [ %tinext, %scanBody ]
  %sgpT = getelementptr inbounds [18 x i64], ptr %S, i64 0, i64 %ti
  %sTopVal = load i64, ptr %sgpT, align 8
  %snz = icmp ne i64 %sTopVal, 0
  br i1 %snz, label %foundTop, label %scanBody
scanBody:
  %tinext = sub nsw i64 %ti, 1
  br label %scanHead
foundTop:
  %ls4p1 = add nsw i64 %ls4, 1
  %rgtR = icmp sge i64 %lr2, %ls4p1
  %lrdR0 = select i1 %rgtR, i64 %lr2, i64 %ls4p1
  %capRD = icmp sge i64 %lrdR0, 18
  %lenRD_R = select i1 %capRD, i64 18, i64 %lrdR0
  %rgtM = icmp sge i64 %lmp2, %ls4p1
  %lrdM0 = select i1 %rgtM, i64 %lmp2, i64 %ls4p1
  %capMD = icmp sge i64 %lrdM0, 18
  %lenRD_M = select i1 %capMD, i64 18, i64 %lrdM0
  %tip1 = add nsw i64 %ti, 1
  %tiMax = icmp eq i64 %ti, 17
  %tip1c = select i1 %tiMax, i64 17, i64 %tip1
  br label %loopL
loopL:
  %idx = phi i64 [ 0, %foundTop ], [ %idxnext, %bsDone ]
  %negP = phi i1 [ 0, %foundTop ], [ %negNow, %bsDone ]
  %gtp1 = getelementptr inbounds [18 x i64], ptr %R, i64 0, i64 %tip1c
  %rh1raw = load i64, ptr %gtp1, align 8
  %rh1 = select i1 %tiMax, i64 0, i64 %rh1raw
  %gtp0 = getelementptr inbounds [18 x i64], ptr %R, i64 0, i64 %ti
  %rh0 = load i64, ptr %gtp0, align 8
  %stopMax = icmp eq i64 %sTopVal, -1
  %dv0 = add i64 %sTopVal, 1
  br i1 %stopMax, label %skipDiv, label %doDiv
doDiv:
  %qAsm = call i64 asm sideeffect "divq $3", "={rax},0,{rdx},r"(i64 %rh0, i64 %rh1, i64 %dv0)
  br label %joinDiv
skipDiv:
  br label %joinDiv
joinDiv:
  %qAsmP = phi i64 [ %qAsm, %doDiv ], [ 0, %skipDiv ]
  %qhat0 = select i1 %stopMax, i64 %rh1, i64 %qAsmP
  %qbig = icmp ugt i64 %qhat0, 9
  %q0 = select i1 %qbig, i64 9, i64 %qhat0
  %bwEst = call i64 @rp.rt.limb_submul(ptr %R, ptr %S, i64 %q0, i64 %lenRD_R)
  br label %corrHead
corrHead:
  %q = phi i64 [ %q0, %joinDiv ], [ %qnext, %corrBody ]
  %ccQ = call i64 @rp.rt.limb_cmp(ptr %R, ptr %S, i64 %lenRD_R)
  %cgeQ = icmp sge i64 %ccQ, 0
  br i1 %cgeQ, label %corrBody, label %bsDone
corrBody:
  %bwC = call i64 @rp.rt.limb_submul(ptr %R, ptr %S, i64 1, i64 %lenRD_R)
  %qnext = add nsw i64 %q, 1
  br label %corrHead
bsDone:
  %dgp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %idx
  %qb = trunc i64 %q to i8
  store i8 %qb, ptr %dgp, align 1
  call void @rp.rt.limb_mul_small(ptr %R, i64 10, i64 %lenRD_R)
  %bwM = call i64 @rp.rt.limb_submul(ptr %Mm, ptr %S, i64 %q, i64 %lenRD_M)
  call void @rp.rt.limb_mul_small(ptr %Mm, i64 10, i64 %lenRD_M)
  %bwMp = call i64 @rp.rt.limb_submul(ptr %Mp, ptr %S, i64 %q, i64 %lenRD_M)
  call void @rp.rt.limb_mul_small(ptr %Mp, i64 10, i64 %lenRD_M)
  %idxnext = add nsw i64 %idx, 1
  %bwMne = icmp ne i64 %bwM, 0
  %negNow = or i1 %negP, %bwMne
  %zm = call i1 @rp.rt.limb_is_zero(ptr %Mm, i64 %lenRD_M)
  %downEq = and i1 %zm, %even
  %downOk = or i1 %negNow, %downEq
  %cmpUp = call i64 @rp.rt.limb_cmp_mul(ptr %Mp, ptr %S, i64 10, i64 %lenRD_M)
  %upGt = icmp sgt i64 %cmpUp, 0
  %upEq0 = icmp eq i64 %cmpUp, 0
  %upEqIncl = and i1 %upEq0, %even
  %upOk = or i1 %upGt, %upEqIncl
  %stop = or i1 %downOk, %upOk
  br i1 %stop, label %decideL, label %loopL
decideL:
  %cmpHalf = call i64 @rp.rt.limb_cmp_mul(ptr %R, ptr %S, i64 5, i64 %lenRD_R)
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
  br i1 %sign, label %signStore, label %sciDecide
signStore:
  %sgp2 = getelementptr inbounds i8, ptr %dst, i64 0
  store i8 45, ptr %sgp2, align 1
  br label %sciDecide
sciDecide:
  %posSD = phi i64 [ %signLen, %stripDone ], [ 1, %signStore ]
  br i1 %useSci, label %sciBlock, label %fixedDecide
sciBlock:
  %d0gp = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 0
  %d0 = load i8, ptr %d0gp, align 1
  %d0c = add i8 %d0, 48
  %pg1 = getelementptr inbounds i8, ptr %dst, i64 %posSD
  store i8 %d0c, ptr %pg1, align 1
  %pos1 = add nsw i64 %posSD, 1
  br i1 %keffGt1, label %sciFrac, label %sciExp
sciFrac:
  %pg2 = getelementptr inbounds i8, ptr %dst, i64 %pos1
  store i8 46, ptr %pg2, align 1
  %pos2 = add nsw i64 %pos1, 1
  br label %run1Head
run1Head:
  %rj1 = phi i64 [ 1, %sciFrac ], [ %rj1n, %run1Body ]
  %posJ1 = phi i64 [ %pos2, %sciFrac ], [ %posJn1, %run1Body ]
  %rdone1 = icmp sge i64 %rj1, %keff
  br i1 %rdone1, label %run1Done, label %run1Body
run1Body:
  %rgp1 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj1
  %rd8_1 = load i8, ptr %rgp1, align 1
  %rdc1 = add i8 %rd8_1, 48
  %rp1 = getelementptr inbounds i8, ptr %dst, i64 %posJ1
  store i8 %rdc1, ptr %rp1, align 1
  %posJn1 = add nsw i64 %posJ1, 1
  %rj1n = add nsw i64 %rj1, 1
  br label %run1Head
run1Done:
  br label %sciExp
sciExp:
  %posSE = phi i64 [ %pos1, %sciBlock ], [ %posJ1, %run1Done ]
  %pg3 = getelementptr inbounds i8, ptr %dst, i64 %posSE
  store i8 101, ptr %pg3, align 1
  %pos3 = add nsw i64 %posSE, 1
  %xge = icmp sge i64 %X0, 0
  %esig = select i1 %xge, i8 43, i8 45
  %pg4 = getelementptr inbounds i8, ptr %dst, i64 %pos3
  store i8 %esig, ptr %pg4, align 1
  %pos4 = add nsw i64 %pos3, 1
  br i1 %ge100, label %exp3, label %expChk10
expChk10:
  %ge10 = icmp sge i64 %absX, 10
  br i1 %ge10, label %exp2, label %exp1
exp3:
  %eh = sdiv i64 %absX, 100
  %eh8 = trunc i64 %eh to i8
  %ehc = add i8 %eh8, 48
  %er1 = srem i64 %absX, 100
  %et3 = sdiv i64 %er1, 10
  %et3b = trunc i64 %et3 to i8
  %etc3 = add i8 %et3b, 48
  %eo3 = srem i64 %er1, 10
  %eo3b = trunc i64 %eo3 to i8
  %eoc3 = add i8 %eo3b, 48
  %pw5_0 = zext i8 %ehc to i64
  %pw5_1 = zext i8 %etc3 to i64
  %pw5_1s = shl i64 %pw5_1, 8
  %pw5_2 = zext i8 %eoc3 to i64
  %pw5_2s = shl i64 %pw5_2, 16
  %pw5_01 = or i64 %pw5_0, %pw5_1s
  %pw5 = or i64 %pw5_01, %pw5_2s
  %pw5_32 = trunc i64 %pw5 to i32
  %pg5 = getelementptr inbounds i8, ptr %dst, i64 %pos4
  store i32 %pw5_32, ptr %pg5, align 1
  %pos5 = add nsw i64 %pos4, 3
  br label %finishL
exp2:
  %et = sdiv i64 %absX, 10
  %etb = trunc i64 %et to i8
  %etc = add i8 %etb, 48
  %eo = srem i64 %absX, 10
  %eob = trunc i64 %eo to i8
  %eoc = add i8 %eob, 48
  %pw6_0 = zext i8 %etc to i64
  %pw6_1 = zext i8 %eoc to i64
  %pw6_1s = shl i64 %pw6_1, 8
  %pw6 = or i64 %pw6_0, %pw6_1s
  %pw6_16 = trunc i64 %pw6 to i16
  %pg6 = getelementptr inbounds i8, ptr %dst, i64 %pos4
  store i16 %pw6_16, ptr %pg6, align 1
  %pos6 = add nsw i64 %pos4, 2
  br label %finishL
exp1:
  %pg7 = getelementptr inbounds i8, ptr %dst, i64 %pos4
  store i8 48, ptr %pg7, align 1
  %pos7 = add nsw i64 %pos4, 1
  %eo1b = trunc i64 %absX to i8
  %eoc1 = add i8 %eo1b, 48
  %pg8 = getelementptr inbounds i8, ptr %dst, i64 %pos7
  store i8 %eoc1, ptr %pg8, align 1
  %pos8 = add nsw i64 %pos7, 1
  br label %finishL
fixedDecide:
  br i1 %condA, label %fixedInt, label %fixedFracDecide
fixedInt:
  br label %run2Head
run2Head:
  %rj2 = phi i64 [ 0, %fixedInt ], [ %rj2n, %run2Body ]
  %posJ2 = phi i64 [ %posSD, %fixedInt ], [ %posJn2, %run2Body ]
  %rdone2 = icmp sge i64 %rj2, %keff
  br i1 %rdone2, label %run2Done, label %run2Body
run2Body:
  %rgp2 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj2
  %rd8_2 = load i8, ptr %rgp2, align 1
  %rdc2 = add i8 %rd8_2, 48
  %rp2 = getelementptr inbounds i8, ptr %dst, i64 %posJ2
  store i8 %rdc2, ptr %rp2, align 1
  %posJn2 = add nsw i64 %posJ2, 1
  %rj2n = add nsw i64 %rj2, 1
  br label %run2Head
run2Done:
  %zcnt = sub nsw i64 %pointPos, %keff
  br label %z3Head
z3Head:
  %rc3 = phi i64 [ %zcnt, %run2Done ], [ %rc3n, %z3Body ]
  %posJ3 = phi i64 [ %posJ2, %run2Done ], [ %posJn3, %z3Body ]
  %rzdone3 = icmp sle i64 %rc3, 0
  br i1 %rzdone3, label %z3Done, label %z3Body
z3Body:
  %zp3 = getelementptr inbounds i8, ptr %dst, i64 %posJ3
  store i8 48, ptr %zp3, align 1
  %posJn3 = add nsw i64 %posJ3, 1
  %rc3n = sub nsw i64 %rc3, 1
  br label %z3Head
z3Done:
  %pg9 = getelementptr inbounds i8, ptr %dst, i64 %posJ3
  store i16 12334, ptr %pg9, align 1
  %pos9 = add nsw i64 %posJ3, 2
  br label %finishL
fixedFracDecide:
  br i1 %condB, label %fixedMid, label %fixedSmall
fixedMid:
  br label %run4Head
run4Head:
  %rj4 = phi i64 [ 0, %fixedMid ], [ %rj4n, %run4Body ]
  %posJ4 = phi i64 [ %posSD, %fixedMid ], [ %posJn4, %run4Body ]
  %rdone4 = icmp sge i64 %rj4, %pointPos
  br i1 %rdone4, label %run4Done, label %run4Body
run4Body:
  %rgp4 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj4
  %rd8_4 = load i8, ptr %rgp4, align 1
  %rdc4 = add i8 %rd8_4, 48
  %rp4 = getelementptr inbounds i8, ptr %dst, i64 %posJ4
  store i8 %rdc4, ptr %rp4, align 1
  %posJn4 = add nsw i64 %posJ4, 1
  %rj4n = add nsw i64 %rj4, 1
  br label %run4Head
run4Done:
  %pg10 = getelementptr inbounds i8, ptr %dst, i64 %posJ4
  store i8 46, ptr %pg10, align 1
  %pos10 = add nsw i64 %posJ4, 1
  br label %run5Head
run5Head:
  %rj5 = phi i64 [ %pointPos, %run4Done ], [ %rj5n, %run5Body ]
  %posJ5 = phi i64 [ %pos10, %run4Done ], [ %posJn5, %run5Body ]
  %rdone5 = icmp sge i64 %rj5, %keff
  br i1 %rdone5, label %run5Done, label %run5Body
run5Body:
  %rgp5 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj5
  %rd8_5 = load i8, ptr %rgp5, align 1
  %rdc5 = add i8 %rd8_5, 48
  %rp5 = getelementptr inbounds i8, ptr %dst, i64 %posJ5
  store i8 %rdc5, ptr %rp5, align 1
  %posJn5 = add nsw i64 %posJ5, 1
  %rj5n = add nsw i64 %rj5, 1
  br label %run5Head
run5Done:
  br label %finishL
fixedSmall:
  %pg11 = getelementptr inbounds i8, ptr %dst, i64 %posSD
  store i8 48, ptr %pg11, align 1
  %pos11 = add nsw i64 %posSD, 1
  %pg12 = getelementptr inbounds i8, ptr %dst, i64 %pos11
  store i8 46, ptr %pg12, align 1
  %pos12 = add nsw i64 %pos11, 1
  %zcnt2 = sub nsw i64 0, %pointPos
  br label %z6Head
z6Head:
  %rc6 = phi i64 [ %zcnt2, %fixedSmall ], [ %rc6n, %z6Body ]
  %posJ6 = phi i64 [ %pos12, %fixedSmall ], [ %posJn6, %z6Body ]
  %rzdone6 = icmp sle i64 %rc6, 0
  br i1 %rzdone6, label %z6Done, label %z6Body
z6Body:
  %zp6 = getelementptr inbounds i8, ptr %dst, i64 %posJ6
  store i8 48, ptr %zp6, align 1
  %posJn6 = add nsw i64 %posJ6, 1
  %rc6n = sub nsw i64 %rc6, 1
  br label %z6Head
z6Done:
  br label %run7Head
run7Head:
  %rj7 = phi i64 [ 0, %z6Done ], [ %rj7n, %run7Body ]
  %posJ7 = phi i64 [ %posJ6, %z6Done ], [ %posJn7, %run7Body ]
  %rdone7 = icmp sge i64 %rj7, %keff
  br i1 %rdone7, label %run7Done, label %run7Body
run7Body:
  %rgp7 = getelementptr inbounds [24 x i8], ptr %digbuf, i64 0, i64 %rj7
  %rd8_7 = load i8, ptr %rgp7, align 1
  %rdc7 = add i8 %rd8_7, 48
  %rp7 = getelementptr inbounds i8, ptr %dst, i64 %posJ7
  store i8 %rdc7, ptr %rp7, align 1
  %posJn7 = add nsw i64 %posJ7, 1
  %rj7n = add nsw i64 %rj7, 1
  br label %run7Head
run7Done:
  br label %finishL
finishL:
  %flen = phi i64 [ %pos5, %exp3 ], [ %pos6, %exp2 ], [ %pos8, %exp1 ], [ %pos9, %z3Done ], [ %posJ5, %run5Done ], [ %posJ7, %run7Done ]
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
