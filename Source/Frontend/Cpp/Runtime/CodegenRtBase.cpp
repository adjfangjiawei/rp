// 运行时辅助 IR 分片（基础声明与私有字符串常量）：与 CodegenRuntime.cpp 其余分片拼接为完整 rp.rt.* 文本。
#include "Codegen.h"

namespace rp::cli {

const char* kRtPartBase = R"RPIR(
declare i64 @llvm.readcyclecounter()
declare i64 @llvm.ctlz.i64(i64, i1 immarg)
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

@.rp.s.none = private unnamed_addr constant [4 x i8] c"none"
@.rp.s.false = private unnamed_addr constant [5 x i8] c"false"
@.rp.s.true = private unnamed_addr constant [4 x i8] c"true"
@.rp.s.bytesl = private unnamed_addr constant [7 x i8] c"bytes(["
@.rp.s.bytesr = private unnamed_addr constant [2 x i8] c"])"
@.rp.s.tn.int = private unnamed_addr constant [6 x i8] c"int-64"
@.rp.s.tn.float = private unnamed_addr constant [8 x i8] c"float-64"
@.rp.s.tn.string = private unnamed_addr constant [6 x i8] c"string"
@.rp.s.tn.bytes = private unnamed_addr constant [5 x i8] c"bytes"
@.rp.s.tn.bool = private unnamed_addr constant [4 x i8] c"bool"
@.rp.s.tn.tuple = private unnamed_addr constant [5 x i8] c"tuple"
@.rp.s.tn.intcore = private unnamed_addr constant [3 x i8] c"int"
@.rp.s.tn.floatcore = private unnamed_addr constant [5 x i8] c"float"
@.rp.s.tn.prehex = private unnamed_addr constant [4 x i8] c"hex-"
@.rp.s.tn.prebin = private unnamed_addr constant [7 x i8] c"binary-"
@.rp.s.tn.prebase = private unnamed_addr constant [5 x i8] c"base-"
@.rp.s.tn.bigint = private unnamed_addr constant [6 x i8] c"bigint"
@.rp.s.tn.bigfloat = private unnamed_addr constant [8 x i8] c"bigfloat"
@.rp.s.fmt.g = private unnamed_addr constant [5 x i8] c"%.*g\00"
@.rp.s.fmt.g2 = private unnamed_addr constant [3 x i8] c"%g\00"
@.rp.s.fmt.g15 = private unnamed_addr constant [6 x i8] c"%.15g\00"
@.rp.s.fmt.g17 = private unnamed_addr constant [6 x i8] c"%.17g\00"
@.rp.s.fmt.d = private unnamed_addr constant [3 x i8] c"%d\00"
)RPIR";

}  // namespace rp::cli
