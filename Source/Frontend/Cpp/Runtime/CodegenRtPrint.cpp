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
const char* kRtProf = R"RPIR(
!9101 = !{!"branch_weights", i32 2000, i32 1}
)RPIR";

std::string runtimePrintText(bool keepBuf, bool keepRng, bool keepOutflush, bool keepFlushAppend, bool keepSlow, bool keepProf, bool keepCur) {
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
    if (keepProf) out += kRtProf;
    return out;
}

}  // namespace rp::cli
