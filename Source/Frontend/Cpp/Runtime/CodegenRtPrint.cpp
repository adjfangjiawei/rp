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
// 通用动态 double 格式化（运行时函数：调用点旧内联 80 行整段收敛于此，出现次数恒 1）：
// 契约——%dst 至少 28B 可写，本函数以 snprintf 定界 28 直写 %dst 并返回实际字节数（不含 NUL）。
// 入口先行拦截 inf/nan（指数位全 1 的位模式判断）：按符号立即数写入 inf/-inf/nan/-nan 并直接
// 返回，跳过 snprintf/strtod——NaN 与自身 fcmp oeq 恒假，旧往返路径必然白跑两遍格式化。
// 有限值口径与编译期 formatDoubleDisplay 严格一致：%.15g 写出，strtod 往返与原值不等改
// %.17g 重写；整数形（标量串无 '.'/'e'/'E'/'i'/'n'）补 .0，判定由逐字节循环改为 SWAR 并行
// 检查（整词加载 + 零字节检测，长度掩码排除 NUL 后字节），无循环、无 alloca，长度在汇合块 phi。
// 返回长度上界 24：%.17g 最坏 24B（符号 + 17 位有效数字 + '.' + 指数 'e-308' 5B），补 .0 仅
// 整数形（至多符号 + 17 位整数 + 2B = 20B）；调用方据此登记 max_len=24 预算（见融合 kind8）。
// nounwind/willreturn/memory(argmem: readwrite)：只读写 %dst 字节（snprintf/strtod 亦然），无他效应。
// snprintf/strtod 声明与 %.15g/%.17g 格式串由基座片恒备（CodegenRtBase.cpp），本函数零新增声明。
const char* kRtFmtF64 = R"RPIR(
define internal i64 @rp.rt.fmt_f64(double %val, ptr %dst) nounwind willreturn memory(argmem: readwrite) {
entry:
  %bits = bitcast double %val to i64
  %exp = and i64 %bits, 9218868437227405312
  %special = icmp eq i64 %exp, 9218868437227405312
  br i1 %special, label %specialL, label %normalL
specialL:
  %sign = icmp slt i64 %bits, 0
  %mant = and i64 %bits, 4503599627370495
  %isNan = icmp ne i64 %mant, 0
  %wInf = select i1 %sign, i32 1718511917, i32 6712937
  %wNan = select i1 %sign, i32 1851878957, i32 7233902
  %word = select i1 %isNan, i32 %wNan, i32 %wInf
  store i32 %word, ptr %dst, align 1
  %lenS = select i1 %sign, i64 4, i64 3
  ret i64 %lenS
normalL:
  %n15 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %dst, i64 28, ptr @.rp.s.fmt.g15, double %val)
  %len15 = sext i32 %n15 to i64
  %back = call double @strtod(ptr %dst, ptr null)
  %eq = fcmp oeq double %back, %val
  br i1 %eq, label %use15, label %redo17
redo17:
  %n17 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %dst, i64 28, ptr @.rp.s.fmt.g17, double %val)
  %len17 = sext i32 %n17 to i64
  br label %use15
use15:
  %len = phi i64 [ %len15, %normalL ], [ %len17, %redo17 ]
  %rem = and i64 %len, 7
  %sh = shl i64 %rem, 3
  %p1 = shl i64 1, %sh
  %pmask = sub nsw i64 %p1, 1
  %ge8 = icmp uge i64 %len, 8
  %mask0 = select i1 %ge8, i64 -1, i64 %pmask
  %gt8 = icmp ugt i64 %len, 8
  %ge16 = icmp uge i64 %len, 16
  %mask1a = select i1 %gt8, i64 %pmask, i64 0
  %mask1 = select i1 %ge16, i64 -1, i64 %mask1a
  %gt16 = icmp ugt i64 %len, 16
  %ge24 = icmp uge i64 %len, 24
  %mask2a = select i1 %gt16, i64 %pmask, i64 0
  %mask2 = select i1 %ge24, i64 -1, i64 %mask2a
  %w0 = load i64, ptr %dst, align 1
  %mw0 = and i64 %w0, %mask0
  %p8 = getelementptr inbounds i8, ptr %dst, i64 8
  %w1 = load i64, ptr %p8, align 1
  %mw1 = and i64 %w1, %mask1
  %p16 = getelementptr inbounds i8, ptr %dst, i64 16
  %w2 = load i64, ptr %p16, align 1
  %mw2 = and i64 %w2, %mask2
  %t00 = xor i64 %mw0, 3327647950551526958
  %z00 = sub nsw i64 %t00, 72340172838076673
  %n00 = xor i64 %t00, -1
  %h00 = and i64 %z00, %n00
  %g00 = and i64 %h00, -9187201950435737472
  %f00 = icmp ne i64 %g00, 0
  %t01 = xor i64 %mw0, 7306357456645743973
  %z01 = sub nsw i64 %t01, 72340172838076673
  %n01 = xor i64 %t01, -1
  %h01 = and i64 %z01, %n01
  %g01 = and i64 %h01, -9187201950435737472
  %f01 = icmp ne i64 %g01, 0
  %a01 = or i1 %f00, %f01
  %t02 = xor i64 %mw0, 4991471925827290437
  %z02 = sub nsw i64 %t02, 72340172838076673
  %n02 = xor i64 %t02, -1
  %h02 = and i64 %z02, %n02
  %g02 = and i64 %h02, -9187201950435737472
  %f02 = icmp ne i64 %g02, 0
  %a02 = or i1 %a01, %f02
  %t03 = xor i64 %mw0, 7595718147998050665
  %z03 = sub nsw i64 %t03, 72340172838076673
  %n03 = xor i64 %t03, -1
  %h03 = and i64 %z03, %n03
  %g03 = and i64 %h03, -9187201950435737472
  %f03 = icmp ne i64 %g03, 0
  %a03 = or i1 %a02, %f03
  %t04 = xor i64 %mw0, 7957419012188434030
  %z04 = sub nsw i64 %t04, 72340172838076673
  %n04 = xor i64 %t04, -1
  %h04 = and i64 %z04, %n04
  %g04 = and i64 %h04, -9187201950435737472
  %f04 = icmp ne i64 %g04, 0
  %a04 = or i1 %a03, %f04
  %t10 = xor i64 %mw1, 3327647950551526958
  %z10 = sub nsw i64 %t10, 72340172838076673
  %n10 = xor i64 %t10, -1
  %h10 = and i64 %z10, %n10
  %g10 = and i64 %h10, -9187201950435737472
  %f10 = icmp ne i64 %g10, 0
  %a10 = or i1 %a04, %f10
  %t11 = xor i64 %mw1, 7306357456645743973
  %z11 = sub nsw i64 %t11, 72340172838076673
  %n11 = xor i64 %t11, -1
  %h11 = and i64 %z11, %n11
  %g11 = and i64 %h11, -9187201950435737472
  %f11 = icmp ne i64 %g11, 0
  %a11 = or i1 %a10, %f11
  %t12 = xor i64 %mw1, 4991471925827290437
  %z12 = sub nsw i64 %t12, 72340172838076673
  %n12 = xor i64 %t12, -1
  %h12 = and i64 %z12, %n12
  %g12 = and i64 %h12, -9187201950435737472
  %f12 = icmp ne i64 %g12, 0
  %a12 = or i1 %a11, %f12
  %t13 = xor i64 %mw1, 7595718147998050665
  %z13 = sub nsw i64 %t13, 72340172838076673
  %n13 = xor i64 %t13, -1
  %h13 = and i64 %z13, %n13
  %g13 = and i64 %h13, -9187201950435737472
  %f13 = icmp ne i64 %g13, 0
  %a13 = or i1 %a12, %f13
  %t14 = xor i64 %mw1, 7957419012188434030
  %z14 = sub nsw i64 %t14, 72340172838076673
  %n14 = xor i64 %t14, -1
  %h14 = and i64 %z14, %n14
  %g14 = and i64 %h14, -9187201950435737472
  %f14 = icmp ne i64 %g14, 0
  %a14 = or i1 %a13, %f14
  %t20 = xor i64 %mw2, 3327647950551526958
  %z20 = sub nsw i64 %t20, 72340172838076673
  %n20 = xor i64 %t20, -1
  %h20 = and i64 %z20, %n20
  %g20 = and i64 %h20, -9187201950435737472
  %f20 = icmp ne i64 %g20, 0
  %a20 = or i1 %a14, %f20
  %t21 = xor i64 %mw2, 7306357456645743973
  %z21 = sub nsw i64 %t21, 72340172838076673
  %n21 = xor i64 %t21, -1
  %h21 = and i64 %z21, %n21
  %g21 = and i64 %h21, -9187201950435737472
  %f21 = icmp ne i64 %g21, 0
  %a21 = or i1 %a20, %f21
  %t22 = xor i64 %mw2, 4991471925827290437
  %z22 = sub nsw i64 %t22, 72340172838076673
  %n22 = xor i64 %t22, -1
  %h22 = and i64 %z22, %n22
  %g22 = and i64 %h22, -9187201950435737472
  %f22 = icmp ne i64 %g22, 0
  %a22 = or i1 %a21, %f22
  %t23 = xor i64 %mw2, 7595718147998050665
  %z23 = sub nsw i64 %t23, 72340172838076673
  %n23 = xor i64 %t23, -1
  %h23 = and i64 %z23, %n23
  %g23 = and i64 %h23, -9187201950435737472
  %f23 = icmp ne i64 %g23, 0
  %a23 = or i1 %a22, %f23
  %t24 = xor i64 %mw2, 7957419012188434030
  %z24 = sub nsw i64 %t24, 72340172838076673
  %n24 = xor i64 %t24, -1
  %h24 = and i64 %z24, %n24
  %g24 = and i64 %h24, -9187201950435737472
  %f24 = icmp ne i64 %g24, 0
  %any = or i1 %a23, %f24
  br i1 %any, label %finish, label %appendDot
appendDot:
  %ap1 = getelementptr inbounds i8, ptr %dst, i64 %len
  store i8 46, ptr %ap1, align 1
  %len1 = add nsw i64 %len, 1
  %ap2 = getelementptr inbounds i8, ptr %dst, i64 %len1
  store i8 48, ptr %ap2, align 1
  %len2 = add nsw i64 %len, 2
  ret i64 %len2
finish:
  ret i64 %len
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
