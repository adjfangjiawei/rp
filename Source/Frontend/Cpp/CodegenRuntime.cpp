// 运行时辅助 IR 文本（rp.rt.* 私有函数与外部声明，随每个含表达式层的模块发射）。
// 原与发射器同文件（Codegen.cpp），按职责拆出独立翻译单元。
#include "Codegen.h"

namespace rp::cli {

        // ---------- 运行时辅助（表达式层文件随模块发射的私有函数）----------
        // 值表示沿用 %rp.Value{i64 tag, i64 lo, i64 hi, double, ptr, i64 len}：
        // 0 none / 1 false / 2 true / 3 int(i128 的 lo/hi) / 4 float / 5 string(ptr+字节长) /
        // 6 bytes(ptr+字节长) / 7 tuple(ptr 指向 Value 数组, len=个数)。
        const char* kRuntimeDecls = R"RPIR(
declare i32 @putchar(i32)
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
declare i64 @strlen(ptr)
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
declare void @rp.rt.bytes_set(ptr, %rp.Value, %rp.Value)

@.rp.s.none = private constant [5 x i8] c"none\00"
@.rp.s.false = private constant [6 x i8] c"false\00"
@.rp.s.true = private constant [5 x i8] c"true\00"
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
@.rp.s.space = private constant [1 x i8] c" "
@.rp.s.nl = private constant [1 x i8] c"\0A"

define private %rp.Value @rp.rt.mknone(%rp.Value %x) {
entry:
  %tag = extractvalue %rp.Value %x, 0
  switch i64 %tag, label %mkint [
    i64 0, label %mknoneb
    i64 4, label %mkfloat
    i64 5, label %mkstr
    i64 6, label %mkbytes
    i64 7, label %mktuple
    i64 1, label %mkfalse
    i64 2, label %mkfalse
  ]
mknoneb:
  ret %rp.Value zeroinitializer
mkint:
  %v1 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  ret %rp.Value %v1
mkfloat:
  %v2 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  ret %rp.Value %v2
mkstr:
  %v3 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  ret %rp.Value %v3
mkbytes:
  %v4 = insertvalue %rp.Value zeroinitializer, i64 6, 0
  ret %rp.Value %v4
mktuple:
  %v5 = insertvalue %rp.Value zeroinitializer, i64 7, 0
  ret %rp.Value %v5
mkfalse:
  %v6 = insertvalue %rp.Value zeroinitializer, i64 1, 0
  ret %rp.Value %v6
}

define private %rp.Value @rp.rt.concat(%rp.Value %a, %rp.Value %b) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %pa = extractvalue %rp.Value %a, 4
  %la = extractvalue %rp.Value %a, 5
  %pb = extractvalue %rp.Value %b, 4
  %lb = extractvalue %rp.Value %b, 5
  %tot = add i64 %la, %lb
  %is5 = icmp eq i64 %ta, 5
  %ownsel = select i1 %is5, i64 1, i64 0
  br i1 %is5, label %shead, label %rawbuf
shead:
  %sz5 = add i64 %tot, 8
  %bufbase = call ptr @malloc(i64 %sz5)
  store i64 1, ptr %bufbase
  %buf5 = getelementptr inbounds i8, ptr %bufbase, i64 8
  br label %havebuf
rawbuf:
  %buf6 = call ptr @malloc(i64 %tot)
  br label %havebuf
havebuf:
  %buf = phi ptr [ %buf5, %shead ], [ %buf6, %rawbuf ]
  %la0 = icmp eq i64 %la, 0
  br i1 %la0, label %skipa, label %copya
copya:
  %c1 = call ptr @memcpy(ptr %buf, ptr %pa, i64 %la)
  br label %skipa
skipa:
  %d = getelementptr inbounds i8, ptr %buf, i64 %la
  %lb0 = icmp eq i64 %lb, 0
  br i1 %lb0, label %skipb, label %copyb
copyb:
  %c2 = call ptr @memcpy(ptr %d, ptr %pb, i64 %lb)
  br label %skipb
skipb:
  %v = insertvalue %rp.Value zeroinitializer, i64 %ta, 0
  %v2 = insertvalue %rp.Value %v, ptr %buf, 4
  %v15 = insertvalue %rp.Value %v2, i64 %ownsel, 2
  %v3 = insertvalue %rp.Value %v15, i64 %tot, 5
  ret %rp.Value %v3
}

define private %rp.Value @rp.rt.repeat(%rp.Value %a, i64 %cnt) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %pa = extractvalue %rp.Value %a, 4
  %la = extractvalue %rp.Value %a, 5
  %neg = icmp slt i64 %cnt, 0
  br i1 %neg, label %zero, label %go
zero:
  %vz = insertvalue %rp.Value zeroinitializer, i64 %ta, 0
  ret %rp.Value %vz
go:
  %tot = mul i64 %la, %cnt
  %is5 = icmp eq i64 %ta, 5
  %ownsel = select i1 %is5, i64 1, i64 0
  br i1 %is5, label %shead, label %rawbuf
shead:
  %sz5 = add i64 %tot, 8
  %bufbase = call ptr @malloc(i64 %sz5)
  store i64 1, ptr %bufbase
  %buf5 = getelementptr inbounds i8, ptr %bufbase, i64 8
  br label %loop
rawbuf:
  %buf6 = call ptr @malloc(i64 %tot)
  br label %loop
loop:
  %buf = phi ptr [ %buf5, %shead ], [ %buf6, %rawbuf ], [ %buf, %body ]
  %i = phi i64 [ 0, %shead ], [ 0, %rawbuf ], [ %i2, %body ]
  %done = icmp eq i64 %i, %cnt
  br i1 %done, label %doneblk, label %body
body:
  %off = mul i64 %i, %la
  %dst = getelementptr inbounds i8, ptr %buf, i64 %off
  %c = call ptr @memcpy(ptr %dst, ptr %pa, i64 %la)
  %i2 = add i64 %i, 1
  br label %loop
doneblk:
  %v = insertvalue %rp.Value zeroinitializer, i64 %ta, 0
  %v2 = insertvalue %rp.Value %v, ptr %buf, 4
  %v15 = insertvalue %rp.Value %v2, i64 %ownsel, 2
  %v3 = insertvalue %rp.Value %v15, i64 %tot, 5
  ret %rp.Value %v3
}

define private ptr @rp.rt.cstr(%rp.Value %a) {
entry:
  %p = extractvalue %rp.Value %a, 4
  %l = extractvalue %rp.Value %a, 5
  %sz = add i64 %l, 1
  %buf = call ptr @malloc(i64 %sz)
  %l0 = icmp eq i64 %l, 0
  br i1 %l0, label %term, label %copy
copy:
  %c = call ptr @memcpy(ptr %buf, ptr %p, i64 %l)
  br label %term
term:
  %e = getelementptr inbounds i8, ptr %buf, i64 %l
  store i8 0, ptr %e
  ret ptr %buf
}

define private i64 @rp.rt.estimate(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %len = extractvalue %rp.Value %v, 5
  switch i64 %tag, label %dflt [
    i64 5, label %strc
    i64 6, label %bytesc
    i64 7, label %tuplec
    i64 3, label %intc
    i64 4, label %floatc
  ]
strc:
  %s1 = add i64 %len, 1
  ret i64 %s1
bytesc:
  %m = mul i64 %len, 4
  %s2 = add i64 %m, 16
  ret i64 %s2
intc:
  ret i64 48
floatc:
  ret i64 64
dflt:
  ret i64 16
tuplec:
  %arr = extractvalue %rp.Value %v, 4
  br label %tloop
tloop:
  %i = phi i64 [ 0, %tuplec ], [ %i2, %tbody ]
  %acc = phi i64 [ 1, %tuplec ], [ %acc2, %tbody ]
  %done = icmp eq i64 %i, %len
  br i1 %done, label %tdone, label %tbody
tbody:
  %ep = getelementptr inbounds %rp.Value, ptr %arr, i64 %i
  %ev = load %rp.Value, ptr %ep
  %es = call i64 @rp.rt.estimate(%rp.Value %ev)
  %acc1 = add i64 %acc, %es
  %acc2 = add i64 %acc1, 1
  %i2 = add i64 %i, 1
  br label %tloop
tdone:
  %accf = phi i64 [ %acc, %tloop ]
  ret i64 %accf
}

define private %rp.Value @rp.rt.typename(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  switch i64 %tag, label %tn [
    i64 0, label %t0
    i64 3, label %t3
    i64 4, label %t4
    i64 5, label %t5
    i64 6, label %t6
    i64 7, label %t7
    i64 1, label %tbool
    i64 2, label %tbool
  ]
tn:
  %p0 = getelementptr inbounds [4 x i8], ptr @.rp.s.tn.bool, i64 0, i64 0
  %v0 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v0b = insertvalue %rp.Value %v0, ptr %p0, 4
  %v0c = insertvalue %rp.Value %v0b, i64 4, 5
  ret %rp.Value %v0c
t3:
  %code3 = extractvalue %rp.Value %v, 5
  %isdef3 = icmp eq i64 %code3, 0
  br i1 %isdef3, label %t3d, label %t3n
t3d:
  %p3 = getelementptr inbounds [6 x i8], ptr @.rp.s.tn.int, i64 0, i64 0
  %v3 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v3b = insertvalue %rp.Value %v3, ptr %p3, 4
  %v3c = insertvalue %rp.Value %v3b, i64 6, 5
  ret %rp.Value %v3c
t3n:
  %wid3 = lshr i64 %code3, 8
  %isbig3 = icmp eq i64 %wid3, 0
  %pint = getelementptr inbounds [3 x i8], ptr @.rp.s.tn.intcore, i64 0, i64 0
  br i1 %isbig3, label %tnbig3, label %tnum
tnbig3:
  %pbi = getelementptr inbounds [6 x i8], ptr @.rp.s.tn.bigint, i64 0, i64 0
  %vbi = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %vbib = insertvalue %rp.Value %vbi, ptr %pbi, 4
  %vbic = insertvalue %rp.Value %vbib, i64 6, 5
  ret %rp.Value %vbic
t4:
  %code4 = extractvalue %rp.Value %v, 5
  %isdef4 = icmp eq i64 %code4, 0
  br i1 %isdef4, label %t4d, label %t4n
t4d:
  %p4 = getelementptr inbounds [8 x i8], ptr @.rp.s.tn.float, i64 0, i64 0
  %v4 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v4b = insertvalue %rp.Value %v4, ptr %p4, 4
  %v4c = insertvalue %rp.Value %v4b, i64 8, 5
  ret %rp.Value %v4c
t4n:
  %wid4 = lshr i64 %code4, 8
  %isbig4 = icmp eq i64 %wid4, 0
  %pflt = getelementptr inbounds [5 x i8], ptr @.rp.s.tn.floatcore, i64 0, i64 0
  br i1 %isbig4, label %tnbig4, label %tnum
tnbig4:
  %pbf = getelementptr inbounds [8 x i8], ptr @.rp.s.tn.bigfloat, i64 0, i64 0
  %vbf = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %vbfb = insertvalue %rp.Value %vbf, ptr %pbf, 4
  %vbfc = insertvalue %rp.Value %vbfb, i64 8, 5
  ret %rp.Value %vbfc
tnum:
  %corep = phi ptr [ %pint, %t3n ], [ %pflt, %t4n ]
  %corelen = phi i64 [ 3, %t3n ], [ 5, %t4n ]
  %code = phi i64 [ %code3, %t3n ], [ %code4, %t4n ]
  %base = and i64 %code, 255
  %wid = lshr i64 %code, 8
  %buf = call ptr @malloc(i64 32)
  %is10 = icmp eq i64 %base, 10
  br i1 %is10, label %tncore, label %tnb16
tnb16:
  %is16 = icmp eq i64 %base, 16
  br i1 %is16, label %tnhex, label %tnb2
tnhex:
  %ph = getelementptr inbounds [4 x i8], ptr @.rp.s.tn.prehex, i64 0, i64 0
  %cm1 = call ptr @memcpy(ptr %buf, ptr %ph, i64 4)
  br label %tncore
tnb2:
  %is2 = icmp eq i64 %base, 2
  br i1 %is2, label %tnbin, label %tnbase
tnbin:
  %pb = getelementptr inbounds [7 x i8], ptr @.rp.s.tn.prebin, i64 0, i64 0
  %cm2 = call ptr @memcpy(ptr %buf, ptr %pb, i64 7)
  br label %tncore
tnbase:
  %pbs = getelementptr inbounds [5 x i8], ptr @.rp.s.tn.prebase, i64 0, i64 0
  %cm3 = call ptr @memcpy(ptr %buf, ptr %pbs, i64 5)
  %ge10 = icmp sge i64 %base, 10
  br i1 %ge10, label %tntens, label %tnones
tntens:
  %qt = sdiv i64 %base, 10
  %cht = add i64 %qt, 48
  %bt = trunc i64 %cht to i8
  %pp5 = getelementptr inbounds i8, ptr %buf, i64 5
  store i8 %bt, ptr %pp5
  br label %tnones
tnones:
  %opos = phi i64 [ 5, %tnbase ], [ 6, %tntens ]
  %rem = srem i64 %base, 10
  %cho = add i64 %rem, 48
  %bo = trunc i64 %cho to i8
  %ppo = getelementptr inbounds i8, ptr %buf, i64 %opos
  store i8 %bo, ptr %ppo
  %opos2 = add i64 %opos, 1
  %ppd = getelementptr inbounds i8, ptr %buf, i64 %opos2
  store i8 45, ptr %ppd
  %opos3 = add i64 %opos2, 1
  br label %tncore
tncore:
  %pos = phi i64 [ 0, %tnum ], [ 4, %tnhex ], [ 7, %tnbin ], [ %opos3, %tnones ]
  %dst = getelementptr inbounds i8, ptr %buf, i64 %pos
  %cm4 = call ptr @memcpy(ptr %dst, ptr %corep, i64 %corelen)
  %pos2 = add i64 %pos, %corelen
  %pdash = getelementptr inbounds i8, ptr %buf, i64 %pos2
  store i8 45, ptr %pdash
  %p1off = add i64 %pos2, 1
  %p2off = add i64 %p1off, 1
  %p3off = add i64 %p2off, 1
  %h100 = sdiv i64 %wid, 100
  %q10w = sdiv i64 %wid, 10
  %r10w = srem i64 %q10w, 10
  %r1w = srem i64 %wid, 10
  %ge100 = icmp sge i64 %wid, 100
  %ge10w = icmp sge i64 %wid, 10
  %d1a = select i1 %ge100, i64 %h100, i64 %q10w
  %d1 = select i1 %ge10w, i64 %d1a, i64 %r1w
  %d2 = select i1 %ge100, i64 %r10w, i64 %r1w
  %c1v = add i64 %d1, 48
  %b1v = trunc i64 %c1v to i8
  %pp1 = getelementptr inbounds i8, ptr %buf, i64 %p1off
  store i8 %b1v, ptr %pp1
  %c2v = add i64 %d2, 48
  %b2v = trunc i64 %c2v to i8
  %pp2 = getelementptr inbounds i8, ptr %buf, i64 %p2off
  store i8 %b2v, ptr %pp2
  %c3v = add i64 %r1w, 48
  %b3v = trunc i64 %c3v to i8
  %pp3 = getelementptr inbounds i8, ptr %buf, i64 %p3off
  store i8 %b3v, ptr %pp3
  %ndig1 = select i1 %ge100, i64 3, i64 2
  %ndig = select i1 %ge10w, i64 %ndig1, i64 1
  %tot1 = add i64 %pos2, 1
  %finlen = add i64 %tot1, %ndig
  %vv = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %vv2 = insertvalue %rp.Value %vv, ptr %buf, 4
  %vv3 = insertvalue %rp.Value %vv2, i64 %finlen, 5
  ret %rp.Value %vv3
t5:
  %p5 = getelementptr inbounds [6 x i8], ptr @.rp.s.tn.string, i64 0, i64 0
  %v5 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v5b = insertvalue %rp.Value %v5, ptr %p5, 4
  %v5c = insertvalue %rp.Value %v5b, i64 6, 5
  ret %rp.Value %v5c
t6:
  %p6 = getelementptr inbounds [5 x i8], ptr @.rp.s.tn.bytes, i64 0, i64 0
  %v6 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v6b = insertvalue %rp.Value %v6, ptr %p6, 4
  %v6c = insertvalue %rp.Value %v6b, i64 5, 5
  ret %rp.Value %v6c
t7:
  %p7 = getelementptr inbounds [5 x i8], ptr @.rp.s.tn.tuple, i64 0, i64 0
  %v7 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v7b = insertvalue %rp.Value %v7, ptr %p7, 4
  %v7c = insertvalue %rp.Value %v7b, i64 5, 5
  ret %rp.Value %v7c
tbool:
  br label %tn
t0:
  %pnone = getelementptr inbounds [5 x i8], ptr @.rp.s.none, i64 0, i64 0
  %vn0 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %vn1 = insertvalue %rp.Value %vn0, ptr %pnone, 4
  %vn2 = insertvalue %rp.Value %vn1, i64 4, 5
  ret %rp.Value %vn2
}

define private %rp.Value @rp.rt.tetr(%rp.Value %a, %rp.Value %b) {
entry:
  %alo = extractvalue %rp.Value %a, 1
  %ahi = extractvalue %rp.Value %a, 2
  %ahiz = zext i64 %ahi to i128
  %av = shl i128 %ahiz, 64
  %aloz = zext i64 %alo to i128
  %av1 = or i128 %av, %aloz
  %blo = extractvalue %rp.Value %b, 1
  %bhi = extractvalue %rp.Value %b, 2
  %bhiz = zext i64 %bhi to i128
  %bv = shl i128 %bhiz, 64
  %bloz = zext i64 %blo to i128
  %bv1 = or i128 %bv, %bloz
  %neg = icmp slt i128 %bv1, 0
  br i1 %neg, label %one, label %init
one:
  %vo = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vo2 = insertvalue %rp.Value %vo, i64 1, 1
  ret %rp.Value %vo2
init:
  %lt10 = icmp slt i128 %bv1, 10
  %lim = select i1 %lt10, i128 %bv1, i128 10
  br label %loop
loop:
  %i = phi i128 [ 0, %init ], [ %i2, %body ]
  %acc = phi i128 [ 1, %init ], [ %acc2, %body ]
  %done = icmp sge i128 %i, %lim
  br i1 %done, label %fin, label %body
body:
  %acc2 = call i128 @rp.rt.powi(i128 %av1, i128 %acc)
  %i2 = add i128 %i, 1
  br label %loop
fin:
  %accf = phi i128 [ %acc, %loop ]
  %vf = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %il = trunc i128 %accf to i64
  %vf2 = insertvalue %rp.Value %vf, i64 %il, 1
  %ih = lshr i128 %accf, 64
  %ih64 = trunc i128 %ih to i64
  %vf3 = insertvalue %rp.Value %vf2, i64 %ih64, 2
  ret %rp.Value %vf3
}

define private %rp.Value @rp.rt.logt(%rp.Value %a, %rp.Value %b) {
entry:
  %ata = extractvalue %rp.Value %a, 0
  %bta = extractvalue %rp.Value %b, 0
  %alo = extractvalue %rp.Value %a, 1
  %ahi = extractvalue %rp.Value %a, 2
  %ahiz = zext i64 %ahi to i128
  %av = shl i128 %ahiz, 64
  %aloz = zext i64 %alo to i128
  %av1 = or i128 %av, %aloz
  %blo = extractvalue %rp.Value %b, 1
  %bhi = extractvalue %rp.Value %b, 2
  %bhiz = zext i64 %bhi to i128
  %bv = shl i128 %bhiz, 64
  %bloz = zext i64 %blo to i128
  %bv1 = or i128 %bv, %bloz
  %auf = extractvalue %rp.Value %a, 3
  %buf2 = extractvalue %rp.Value %b, 3
  %ta4 = icmp eq i64 %ata, 4
  %tb4 = icmp eq i64 %bta, 4
  %ad0 = call double @rp.rt.i128tof(i128 %av1)
  %ad = select i1 %ta4, double %auf, double %ad0
  %bd0 = call double @rp.rt.i128tof(i128 %bv1)
  %bd = select i1 %tb4, double %buf2, double %bd0
  %lb = call double @log(double %bd)
  %la = call double @log(double %ad)
  %r = fdiv double %lb, %la
  %v = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %v2 = insertvalue %rp.Value %v, double %r, 3
  ret %rp.Value %v2
}

define private %rp.Value @rp.rt.invtetr(%rp.Value %a, %rp.Value %b) {
entry:
  %ata = extractvalue %rp.Value %a, 0
  %bta = extractvalue %rp.Value %b, 0
  %alo = extractvalue %rp.Value %a, 1
  %ahi = extractvalue %rp.Value %a, 2
  %ahiz = zext i64 %ahi to i128
  %av = shl i128 %ahiz, 64
  %aloz = zext i64 %alo to i128
  %av1 = or i128 %av, %aloz
  %blo = extractvalue %rp.Value %b, 1
  %bhi = extractvalue %rp.Value %b, 2
  %bhiz = zext i64 %bhi to i128
  %bv = shl i128 %bhiz, 64
  %bloz = zext i64 %blo to i128
  %bv1 = or i128 %bv, %bloz
  %auf = extractvalue %rp.Value %a, 3
  %buf2 = extractvalue %rp.Value %b, 3
  %ta4 = icmp eq i64 %ata, 4
  %tb4 = icmp eq i64 %bta, 4
  %ad0 = call double @rp.rt.i128tof(i128 %av1)
  %ad = select i1 %ta4, double %auf, double %ad0
  %bd0 = call double @rp.rt.i128tof(i128 %bv1)
  %bd = select i1 %tb4, double %buf2, double %bd0
  %la = call double @log(double %ad)
  %neg = icmp slt i128 %bv1, 0
  br i1 %neg, label %fin0, label %init
fin0:
  %v0 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %v02 = insertvalue %rp.Value %v0, double %bd, 3
  ret %rp.Value %v02
init:
  %lt10 = icmp slt i128 %bv1, 10
  %lim = select i1 %lt10, i128 %bv1, i128 10
  br label %loop
loop:
  %i = phi i128 [ 0, %init ], [ %i2, %body ]
  %r = phi double [ %bd, %init ], [ %r2, %body ]
  %done = icmp sge i128 %i, %lim
  br i1 %done, label %fin, label %body
body:
  %lr = call double @log(double %r)
  %r2 = fdiv double %lr, %la
  %i2 = add i128 %i, 1
  br label %loop
fin:
  %rf = phi double [ %r, %loop ]
  %v = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %v2 = insertvalue %rp.Value %v, double %rf, 3
  ret %rp.Value %v2
}

define private %rp.Value @rp.rt.append(%rp.Value %a, %rp.Value %b) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %tb = extractvalue %rp.Value %b, 0
  %is7 = icmp eq i64 %ta, 7
  br i1 %is7, label %tuplec, label %chkstr
chkstr:
  %is5 = icmp eq i64 %ta, 5
  %is6 = icmp eq i64 %ta, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %docat, label %doadd
docat:
  %tb9 = icmp eq i64 %tb, 3
  %ta9 = icmp eq i64 %ta, 6
  %bytint9 = and i1 %tb9, %ta9
  br i1 %bytint9, label %byt1, label %docatgo
docatgo:
  %r1 = call %rp.Value @rp.rt.concat(%rp.Value %a, %rp.Value %b)
  br label %join
byt1:
  %bpa9 = extractvalue %rp.Value %a, 4
  %bla9 = extractvalue %rp.Value %a, 5
  %boff9 = extractvalue %rp.Value %a, 1
  %bna9 = add i64 %bla9, 1
  %bbf9 = call ptr @malloc(i64 %bna9)
  %bc9 = call ptr @memcpy(ptr %bbf9, ptr %bpa9, i64 %bla9)
  %bd9 = getelementptr inbounds i8, ptr %bbf9, i64 %bla9
  %bbv9 = extractvalue %rp.Value %b, 1
  %bbyte9 = trunc i64 %bbv9 to i8
  store i8 %bbyte9, ptr %bd9
  %vb9 = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %vb9b = insertvalue %rp.Value %vb9, i64 %boff9, 1
  %vb9c = insertvalue %rp.Value %vb9b, ptr %bbf9, 4
  %vb9d = insertvalue %rp.Value %vb9c, i64 %bna9, 5
  br label %join
doadd:
  %r2 = call %rp.Value @rp.rt.binop(i64 0, %rp.Value %a, %rp.Value %b, i64 0)
  br label %join
tuplec:
  %la = extractvalue %rp.Value %a, 5
  %tb7 = icmp eq i64 %tb, 7
  br i1 %tb7, label %tup2, label %tup1
tup1:
  %pa = extractvalue %rp.Value %a, 4
  %n1 = add i64 %la, 1
  %sz1 = mul i64 %n1, 48
  %sz0 = mul i64 %la, 48
  %buf1 = call ptr @malloc(i64 %sz1)
  %c1 = call ptr @memcpy(ptr %buf1, ptr %pa, i64 %sz0)
  %ep = getelementptr inbounds %rp.Value, ptr %buf1, i64 %la
  %cb1 = call %rp.Value @rp.rt.deepcopy(%rp.Value %b)
  store %rp.Value %cb1, ptr %ep
  %v1 = insertvalue %rp.Value zeroinitializer, i64 7, 0
  %v1b = insertvalue %rp.Value %v1, ptr %buf1, 4
  %v1c = insertvalue %rp.Value %v1b, i64 %n1, 5
  br label %join
tup2:
  %pa2 = extractvalue %rp.Value %a, 4
  %pb = extractvalue %rp.Value %b, 4
  %lb = extractvalue %rp.Value %b, 5
  %nt = add i64 %la, %lb
  %szt = mul i64 %nt, 48
  %buft = call ptr @malloc(i64 %szt)
  br label %aploop
aploop:
  %api = phi i64 [ 0, %tup2 ], [ %api2, %apbd ]
  %apdone = icmp eq i64 %api, %nt
  br i1 %apdone, label %apfin, label %apbd
apbd:
  %apsrc = icmp ult i64 %api, %la
  %apbi = sub i64 %api, %la
  %apsel = select i1 %apsrc, i64 %api, i64 %apbi
  %aparr = select i1 %apsrc, ptr %pa2, ptr %pb
  %apep = getelementptr inbounds %rp.Value, ptr %aparr, i64 %apsel
  %apev = load %rp.Value, ptr %apep
  %apcv = call %rp.Value @rp.rt.deepcopy(%rp.Value %apev)
  %apdp = getelementptr inbounds %rp.Value, ptr %buft, i64 %api
  store %rp.Value %apcv, ptr %apdp
  %api2 = add i64 %api, 1
  br label %aploop
apfin:
  %vt = insertvalue %rp.Value zeroinitializer, i64 7, 0
  %vtb = insertvalue %rp.Value %vt, ptr %buft, 4
  %vtc = insertvalue %rp.Value %vtb, i64 %nt, 5
  br label %join
join:
  %res = phi %rp.Value [ %r1, %docatgo ], [ %r2, %doadd ], [ %v1c, %tup1 ], [ %vtc, %apfin ], [ %vb9d, %byt1 ]
  ret %rp.Value %res
}

define private i64 @rp.rt.format(%rp.Value %v, ptr %buf, i64 %cap) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %lo = extractvalue %rp.Value %v, 1
  %hi = extractvalue %rp.Value %v, 2
  %u = extractvalue %rp.Value %v, 3
  %p = extractvalue %rp.Value %v, 4
  %len = extractvalue %rp.Value %v, 5
  switch i64 %tag, label %blkint [
    i64 0, label %blknone
    i64 1, label %blkfalse
    i64 2, label %blktrue
    i64 3, label %blkint
    i64 4, label %blkfloat
    i64 5, label %blkstr
    i64 6, label %blkbytes
    i64 7, label %blktuple
  ]
blknone:
  %pn0 = getelementptr inbounds [5 x i8], ptr @.rp.s.none, i64 0, i64 0
  %cnone = call ptr @memcpy(ptr %buf, ptr %pn0, i64 4)
  br label %fret
blkfalse:
  %pf0 = getelementptr inbounds [6 x i8], ptr @.rp.s.false, i64 0, i64 0
  %cfalse = call ptr @memcpy(ptr %buf, ptr %pf0, i64 5)
  br label %fret
blktrue:
  %pt0 = getelementptr inbounds [5 x i8], ptr @.rp.s.true, i64 0, i64 0
  %ctrue = call ptr @memcpy(ptr %buf, ptr %pt0, i64 4)
  br label %fret
blkint:
  %tmp = alloca [48 x i8]
  %end = getelementptr inbounds i8, ptr %tmp, i64 48
  %hiz = zext i64 %hi to i128
  %i128v = shl i128 %hiz, 64
  %loz = zext i64 %lo to i128
  %i128b = or i128 %i128v, %loz
  %inegflag = icmp slt i128 %i128b, 0
  %magneg = sub i128 0, %i128b
  %mag = select i1 %inegflag, i128 %magneg, i128 %i128b
  br label %iloop
iloop:
  %pos = phi ptr [ %end, %blkint ], [ %pos2, %ibody ]
  %cur = phi i128 [ %mag, %blkint ], [ %qq, %ibody ]
  %first = phi i1 [ true, %blkint ], [ false, %ibody ]
  %notzero = icmp ne i128 %cur, 0
  %go = or i1 %first, %notzero
  br i1 %go, label %ibody, label %idone
ibody:
  %dm = call { i128, i128 } @rp.rt.divmod128(i128 %cur, i128 10)
  %r = extractvalue { i128, i128 } %dm, 1
  %ri = trunc i128 %r to i8
  %dig = add i8 %ri, 48
  %pos2 = getelementptr inbounds i8, ptr %pos, i64 -1
  store i8 %dig, ptr %pos2
  %qq = extractvalue { i128, i128 } %dm, 0
  br label %iloop
idone:
  %posf = phi ptr [ %pos, %iloop ]
  %ende = ptrtoint ptr %end to i64
  %posv = ptrtoint ptr %posf to i64
  %dlen = sub i64 %ende, %posv
  br i1 %inegflag, label %inegblk, label %iposblk
iposblk:
  %cipos = call ptr @memcpy(ptr %buf, ptr %posf, i64 %dlen)
  br label %iret
inegblk:
  store i8 45, ptr %buf
  %dstn = getelementptr inbounds i8, ptr %buf, i64 1
  %cineg = call ptr @memcpy(ptr %dstn, ptr %posf, i64 %dlen)
  %dlen2 = add i64 %dlen, 1
  br label %iret
iret:
  %ilen = phi i64 [ %dlen, %iposblk ], [ %dlen2, %inegblk ]
  br label %fret
blkfloat:
  %fm15 = getelementptr inbounds [6 x i8], ptr @.rp.s.fmt.g15, i64 0, i64 0
  %n1 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %buf, i64 %cap, ptr %fm15, double %u)
  %back1 = call double @strtod(ptr %buf, ptr null)
  %same1 = fcmp oeq double %back1, %u
  %n1x = sext i32 %n1 to i64
  br i1 %same1, label %fscan, label %fredo
fredo:
  %fm17 = getelementptr inbounds [6 x i8], ptr @.rp.s.fmt.g17, i64 0, i64 0
  %n2 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %buf, i64 %cap, ptr %fm17, double %u)
  %n2x = sext i32 %n2 to i64
  br label %fscan
fscan:
  %fn = phi i64 [ %n1x, %blkfloat ], [ %n2x, %fredo ]
  br label %fsloop
fsloop:
  %fi = phi i64 [ 0, %fscan ], [ %fi2, %fsbody ]
  %ffound = phi i1 [ false, %fscan ], [ %ffound2, %fsbody ]
  %fdone1 = icmp sge i64 %fi, %fn
  br i1 %fdone1, label %fsdone, label %fsbody
fsbody:
  %fep = getelementptr inbounds i8, ptr %buf, i64 %fi
  %fch = load i8, ptr %fep
  %fisdot = icmp eq i8 %fch, 46
  %fise = icmp eq i8 %fch, 101
  %fisE = icmp eq i8 %fch, 69
  %fisn = icmp eq i8 %fch, 110
  %fisi = icmp eq i8 %fch, 105
  %ff1 = or i1 %fisdot, %fise
  %ff2 = or i1 %fisE, %fisn
  %ff3 = or i1 %ff1, %ff2
  %ff4 = or i1 %ff3, %fisi
  %ffound2 = or i1 %ffound, %ff4
  %fi2 = add i64 %fi, 1
  br label %fsloop
fsdone:
  %ffoundf = phi i1 [ %ffound, %fsloop ]
  br i1 %ffoundf, label %fdone, label %fappend
fappend:
  %fpd = getelementptr inbounds i8, ptr %buf, i64 %fn
  store i8 46, ptr %fpd
  %fn1 = add i64 %fn, 1
  %fpz = getelementptr inbounds i8, ptr %buf, i64 %fn1
  store i8 48, ptr %fpz
  %nfin = add i64 %fn, 2
  br label %fdone
fdone:
  %nfinf = phi i64 [ %fn, %fsdone ], [ %nfin, %fappend ]
  br label %fret
blkstr:
  %sz = icmp eq i64 %len, 0
  br i1 %sz, label %stremp, label %strcmp0
strcmp0:
  %cstr0 = call ptr @memcpy(ptr %buf, ptr %p, i64 %len)
  br label %strret
stremp:
  br label %strret
strret:
  %slen = phi i64 [ %len, %strcmp0 ], [ 0, %stremp ]
  br label %fret
blkbytes:
  %bxp0 = getelementptr inbounds i8, ptr %p, i64 0
  %pre = getelementptr inbounds [7 x i8], ptr @.rp.s.bytesl, i64 0, i64 0
  %cpre = call ptr @memcpy(ptr %buf, ptr %pre, i64 7)
  br label %bloop
bloop:
  %bi = phi i64 [ 0, %blkbytes ], [ %bi2, %bdig ]
  %bused = phi i64 [ 7, %blkbytes ], [ %bused2, %bdig ]
  %bdone = icmp eq i64 %bi, %len
  br i1 %bdone, label %bdoneblk, label %bchk
bchk:
  %bis0 = icmp eq i64 %bi, 0
  br i1 %bis0, label %bnosep, label %bsepblk
bsepblk:
  %bs1 = getelementptr inbounds i8, ptr %buf, i64 %bused
  store i8 44, ptr %bs1
  %bused1 = add i64 %bused, 1
  br label %bdig
bnosep:
  br label %bdig
bdig:
  %bused0 = phi i64 [ %bused1, %bsepblk ], [ %bused, %bnosep ]
  %bp = getelementptr inbounds i8, ptr %bxp0, i64 %bi
  %bv = load i8, ptr %bp
  %be = zext i8 %bv to i64
  %btmp = alloca [8 x i8]
  %btmpp = getelementptr inbounds [8 x i8], ptr %btmp, i64 0, i64 0
  %bfmt = getelementptr inbounds [3 x i8], ptr @.rp.s.fmt.d, i64 0, i64 0
  %bnb = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %btmpp, i64 8, ptr %bfmt, i64 %be)
  %bnbl = sext i32 %bnb to i64
  %bdst = getelementptr inbounds i8, ptr %buf, i64 %bused0
  %cb = call ptr @memcpy(ptr %bdst, ptr %btmpp, i64 %bnbl)
  %bused2 = add i64 %bused0, %bnbl
  %bi2 = add i64 %bi, 1
  br label %bloop
bdoneblk:
  %busedf = phi i64 [ %bused, %bloop ]
  %suf = getelementptr inbounds [2 x i8], ptr @.rp.s.bytesr, i64 0, i64 0
  %sufdst = getelementptr inbounds i8, ptr %buf, i64 %busedf
  %csuf = call ptr @memcpy(ptr %sufdst, ptr %suf, i64 2)
  %btot = add i64 %busedf, 2
  br label %fret
blktuple:
  br label %tloop
tloop:
  %ti = phi i64 [ 0, %blktuple ], [ %ti2, %tdigblk ]
  %tused = phi i64 [ 0, %blktuple ], [ %tused2, %tdigblk ]
  %tdone = icmp eq i64 %ti, %len
  br i1 %tdone, label %tdoneblk, label %tchk
tchk:
  %tis0 = icmp eq i64 %ti, 0
  br i1 %tis0, label %tnosep, label %tsepblk
tsepblk:
  %ts1 = getelementptr inbounds i8, ptr %buf, i64 %tused
  store i8 44, ptr %ts1
  %ts2 = getelementptr inbounds i8, ptr %ts1, i64 1
  store i8 32, ptr %ts2
  %tused1 = add i64 %tused, 2
  br label %tdigblk
tnosep:
  br label %tdigblk
tdigblk:
  %tused0 = phi i64 [ %tused1, %tsepblk ], [ %tused, %tnosep ]
  %tdst = getelementptr inbounds i8, ptr %buf, i64 %tused0
  %trem = sub i64 %cap, %tused0
  %tep = getelementptr inbounds %rp.Value, ptr %p, i64 %ti
  %tev = load %rp.Value, ptr %tep
  %tew = call i64 @rp.rt.format(%rp.Value %tev, ptr %tdst, i64 %trem)
  %tused2 = add i64 %tused0, %tew
  %ti2 = add i64 %ti, 1
  br label %tloop
tdoneblk:
  %tusedf = phi i64 [ %tused, %tloop ]
  br label %fret
fret:
  %flen = phi i64 [ 4, %blknone ], [ 5, %blkfalse ], [ 4, %blktrue ], [ %ilen, %iret ], [ %nfinf, %fdone ], [ %slen, %strret ], [ %btot, %bdoneblk ], [ %tusedf, %tdoneblk ]
  ret i64 %flen
}

define private void @rp.rt.writeval(%rp.Value %v) {
entry:
  %sz = call i64 @rp.rt.estimate(%rp.Value %v)
  %tot = add i64 %sz, 64
  %buf = call ptr @malloc(i64 %tot)
  %n = call i64 @rp.rt.format(%rp.Value %v, ptr %buf, i64 %tot)
  %w = call i64 @write(i32 1, ptr %buf, i64 %n)
  ret void
}

define private void @rp.rt.print(%rp.Value %v) {
entry:
  call void @rp.rt.writeval(%rp.Value %v)
  %nlp = getelementptr inbounds [1 x i8], ptr @.rp.s.nl, i64 0, i64 0
  %w = call i64 @write(i32 1, ptr %nlp, i64 1)
  ret void
}

define private %rp.Value @rp.rt.str(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is5 = icmp eq i64 %tag, 5
  br i1 %is5, label %asis, label %chk6
asis:
  ret %rp.Value %v
chk6:
  %is6 = icmp eq i64 %tag, 6
  br i1 %is6, label %chkutf, label %fmt
chkutf:
  %p6 = extractvalue %rp.Value %v, 4
  %of6 = extractvalue %rp.Value %v, 1
  %l6 = extractvalue %rp.Value %v, 5
  %tot6 = add i64 %l6, 0
  %buf6 = call ptr @malloc(i64 %tot6)
  %cp6 = call ptr @memcpy(ptr %buf6, ptr %p6, i64 %tot6)
  %nv6 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %nv62 = insertvalue %rp.Value %nv6, ptr %buf6, 4
  %nv63 = insertvalue %rp.Value %nv62, i64 %tot6, 5
  ret %rp.Value %nv63
fmt:
  %sz = call i64 @rp.rt.estimate(%rp.Value %v)
  %tot = add i64 %sz, 64
  %buf = call ptr @malloc(i64 %tot)
  %n = call i64 @rp.rt.format(%rp.Value %v, ptr %buf, i64 %tot)
  %nv = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %nv2 = insertvalue %rp.Value %nv, ptr %buf, 4
  %nv3 = insertvalue %rp.Value %nv2, i64 %n, 5
  ret %rp.Value %nv3
}

define private i1 @rp.rt.cmp(i64 %op, %rp.Value %a, %rp.Value %b) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %tb = extractvalue %rp.Value %b, 0
  %alo = extractvalue %rp.Value %a, 1
  %ahi = extractvalue %rp.Value %a, 2
  %blo = extractvalue %rp.Value %b, 1
  %bhi = extractvalue %rp.Value %b, 2
  %auf = extractvalue %rp.Value %a, 3
  %buf2 = extractvalue %rp.Value %b, 3
  %pa = extractvalue %rp.Value %a, 4
  %pb = extractvalue %rp.Value %b, 4
  %la = extractvalue %rp.Value %a, 5
  %lb = extractvalue %rp.Value %b, 5
  %ahiz = zext i64 %ahi to i128
  %av0 = shl i128 %ahiz, 64
  %aloz = zext i64 %alo to i128
  %av1 = or i128 %av0, %aloz
  %bhiz = zext i64 %bhi to i128
  %bv0 = shl i128 %bhiz, 64
  %bloz = zext i64 %blo to i128
  %bv1 = or i128 %bv0, %bloz
  %tab = icmp eq i64 %ta, 1
  %tab2 = icmp eq i64 %ta, 2
  %tahb = or i1 %tab, %tab2
  %taz = zext i64 %ta to i128
  %av = select i1 %tahb, i128 %taz, i128 %av1
  %tbb = icmp eq i64 %tb, 1
  %tbb2 = icmp eq i64 %tb, 2
  %tbhb = or i1 %tbb, %tbb2
  %tbz = zext i64 %tb to i128
  %bv = select i1 %tbhb, i128 %tbz, i128 %bv1
  %ta5 = icmp eq i64 %ta, 5
  %ta6 = icmp eq i64 %ta, 6
  %tas = or i1 %ta5, %ta6
  br i1 %tas, label %strpath, label %numpath
strpath:
  %lalt = icmp ult i64 %la, %lb
  %minlen = select i1 %lalt, i64 %la, i64 %lb
  %mem = call i32 @memcmp(ptr %pa, ptr %pb, i64 %minlen)
  %mneg = icmp slt i32 %mem, 0
  %meq = icmp eq i32 %mem, 0
  %mpos = icmp sgt i32 %mem, 0
  %lenlt = icmp ult i64 %la, %lb
  %leneq = icmp eq i64 %la, %lb
  %leng = icmp ugt i64 %la, %lb
  %slt1 = and i1 %meq, %lenlt
  %slt2 = or i1 %mneg, %slt1
  %seq1 = and i1 %meq, %leneq
  %sgt1 = and i1 %meq, %leng
  %sgt2 = or i1 %mpos, %sgt1
  %sord1 = select i1 %slt2, i64 -1, i64 1
  %sord2 = select i1 %seq1, i64 0, i64 %sord1
  %ords = select i1 %sgt2, i64 1, i64 %sord2
  %ords2 = select i1 %seq1, i64 0, i64 %ords
  br label %join2
numpath:
  %ta4 = icmp eq i64 %ta, 4
  %tb4 = icmp eq i64 %tb, 4
  %anyf = or i1 %ta4, %tb4
  br i1 %anyf, label %fcmpblk, label %icmpblk
fcmpblk:
  %ad0 = call double @rp.rt.i128tof(i128 %av)
  %ad = select i1 %ta4, double %auf, double %ad0
  %bd0 = call double @rp.rt.i128tof(i128 %bv)
  %bd = select i1 %tb4, double %buf2, double %bd0
  %flt = fcmp olt double %ad, %bd
  %feq = fcmp oeq double %ad, %bd
  %ford1 = select i1 %flt, i64 -1, i64 1
  %ordf = select i1 %feq, i64 0, i64 %ford1
  br label %join2
icmpblk:
  %ilt = icmp slt i128 %av, %bv
  %ieq = icmp eq i128 %av, %bv
  %iord1 = select i1 %ilt, i64 -1, i64 1
  %ordi = select i1 %ieq, i64 0, i64 %iord1
  br label %join2
join2:
  %ord = phi i64 [ %ords2, %strpath ], [ %ordf, %fcmpblk ], [ %ordi, %icmpblk ]
  %o0 = icmp eq i64 %ord, 0
  %oneg = icmp slt i64 %ord, 0
  %opos = icmp sgt i64 %ord, 0
  %ole = or i1 %oneg, %o0
  %oge = or i1 %opos, %o0
  %one1 = sub i1 true, %o0
  %c0 = icmp eq i64 %op, 0
  %c1 = icmp eq i64 %op, 1
  %c2 = icmp eq i64 %op, 2
  %c3 = icmp eq i64 %op, 3
  %c4 = icmp eq i64 %op, 4
  %s1 = select i1 %c4, i1 %ole, i1 %oge
  %s2 = select i1 %c3, i1 %opos, i1 %s1
  %s3 = select i1 %c2, i1 %oneg, i1 %s2
  %s4 = select i1 %c1, i1 %one1, i1 %s3
  %final = select i1 %c0, i1 %o0, i1 %s4
  ret i1 %final
}

define private i128 @rp.rt.powi(i128 %b, i128 %e) {
entry:
  %neg = icmp slt i128 %e, 0
  br i1 %neg, label %one, label %init
one:
  ret i128 1
init:
  br label %loop
loop:
  %base = phi i128 [ %b, %init ], [ %b2, %sq ]
  %exp = phi i128 [ %e, %init ], [ %e2, %sq ]
  %acc = phi i128 [ 1, %init ], [ %acc2, %sq ]
  %done = icmp eq i128 %exp, 0
  br i1 %done, label %fin, label %chk
chk:
  %lsb = trunc i128 %exp to i1
  br i1 %lsb, label %mulacc, label %skipmul
mulacc:
  %acc1 = mul i128 %acc, %base
  br label %sq
skipmul:
  br label %sq
sq:
  %acc2 = phi i128 [ %acc1, %mulacc ], [ %acc, %skipmul ]
  %b2 = mul i128 %base, %base
  %e2 = lshr i128 %exp, 1
  br label %loop
fin:
  %accf = phi i128 [ %acc, %loop ]
  ret i128 %accf
}

define private %rp.Value @rp.rt.strshift(%rp.Value %v, i64 %k0, i64 %dir) {
entry:
  %p = extractvalue %rp.Value %v, 4
  %len = extractvalue %rp.Value %v, 5
  %kneg = icmp slt i64 %k0, 0
  %k1 = select i1 %kneg, i64 0, i64 %k0
  %kbig = icmp sgt i64 %k1, %len
  %k = select i1 %kbig, i64 %len, i64 %k1
  %isright = icmp eq i64 %dir, 1
  br i1 %isright, label %right, label %left
left:
  br label %lwalk
lwalk:
  %off = phi i64 [ 0, %left ], [ %offc, %lbody ]
  %lrem = phi i64 [ %k, %left ], [ %lrem2, %lbody ]
  %lstop = icmp eq i64 %lrem, 0
  %latend = icmp sge i64 %off, %len
  %ldone = or i1 %lstop, %latend
  br i1 %ldone, label %lfin, label %lbody
lbody:
  %ep = getelementptr inbounds i8, ptr %p, i64 %off
  %ch = load i8, ptr %ep
  %u = zext i8 %ch to i64
  %c1v = icmp ult i64 %u, 128
  %c2v = icmp ult i64 %u, 224
  %c3v = icmp ult i64 %u, 240
  %cl2 = select i1 %c1v, i64 1, i64 2
  %cl3 = select i1 %c2v, i64 %cl2, i64 3
  %cl = select i1 %c3v, i64 %cl3, i64 4
  %off1 = add i64 %off, %cl
  %over = icmp sgt i64 %off1, %len
  %offc = select i1 %over, i64 %len, i64 %off1
  %lrem2 = sub i64 %lrem, 1
  br label %lwalk
lfin:
  %offf = phi i64 [ %off, %lwalk ]
  %tail = sub i64 %len, %offf
  %newlen = add i64 %tail, %k
  %buf = call ptr @malloc(i64 %newlen)
  %srcf = getelementptr inbounds i8, ptr %p, i64 %offf
  %rc1 = call ptr @memcpy(ptr %buf, ptr %srcf, i64 %tail)
  %padp = getelementptr inbounds i8, ptr %buf, i64 %tail
  %rc2 = call ptr @memset(ptr %padp, i32 32, i64 %k)
  %nv = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %nv2 = insertvalue %rp.Value %nv, ptr %buf, 4
  %nv3 = insertvalue %rp.Value %nv2, i64 %newlen, 5
  ret %rp.Value %nv3
right:
  br label %rwalk
rwalk:
  %end = phi i64 [ %len, %right ], [ %end2, %rend ]
  %rrem = phi i64 [ %k, %right ], [ %rrem2, %rend ]
  %rstop = icmp eq i64 %rrem, 0
  %ratend = icmp eq i64 %end, 0
  %rdone = or i1 %rstop, %ratend
  br i1 %rdone, label %rfin, label %rbody
rbody:
  %e1 = sub i64 %end, 1
  br label %rback
rback:
  %pos = phi i64 [ %e1, %rbody ], [ %pos2, %rbackbody ]
  %iszero = icmp eq i64 %pos, 0
  br i1 %iszero, label %rend, label %rchk
rchk:
  %ep3 = getelementptr inbounds i8, ptr %p, i64 %pos
  %b3 = load i8, ptr %ep3
  %u3 = zext i8 %b3 to i64
  %cb1 = icmp uge i64 %u3, 128
  %cb2 = icmp ule i64 %u3, 191
  %iscont = and i1 %cb1, %cb2
  br i1 %iscont, label %rbackbody, label %rend
rbackbody:
  %pos2 = sub i64 %pos, 1
  br label %rback
rend:
  %end2 = phi i64 [ %pos, %rback ], [ %pos, %rchk ]
  %rrem2 = sub i64 %rrem, 1
  br label %rwalk
rfin:
  %endf = phi i64 [ %end, %rwalk ]
  %newlen2 = add i64 %k, %endf
  %buf2 = call ptr @malloc(i64 %newlen2)
  %rc3 = call ptr @memset(ptr %buf2, i32 32, i64 %k)
  %dst = getelementptr inbounds i8, ptr %buf2, i64 %k
  %rc4 = call ptr @memcpy(ptr %dst, ptr %p, i64 %endf)
  %nvR = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %nvR2 = insertvalue %rp.Value %nvR, ptr %buf2, 4
  %nvR3 = insertvalue %rp.Value %nvR2, i64 %newlen2, 5
  ret %rp.Value %nvR3
}

define private %rp.Value @rp.rt.bytshift(%rp.Value %v, i64 %k0, i64 %dir) {
entry:
  %p = extractvalue %rp.Value %v, 4
  %len = extractvalue %rp.Value %v, 5
  %kneg = icmp slt i64 %k0, 0
  %k1 = select i1 %kneg, i64 0, i64 %k0
  %kbig = icmp sgt i64 %k1, %len
  %k = select i1 %kbig, i64 %len, i64 %k1
  %newlen = sub i64 %len, %k
  %buf = call ptr @malloc(i64 %newlen)
  %isright = icmp eq i64 %dir, 1
  br i1 %isright, label %right, label %left
left:
  %src = getelementptr inbounds i8, ptr %p, i64 %k
  %rc1 = call ptr @memcpy(ptr %buf, ptr %src, i64 %newlen)
  br label %fin
right:
  %rc2 = call ptr @memcpy(ptr %buf, ptr %p, i64 %newlen)
  br label %fin
fin:
  %nv = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %nv2 = insertvalue %rp.Value %nv, ptr %buf, 4
  %nv3 = insertvalue %rp.Value %nv2, i64 %newlen, 5
  ret %rp.Value %nv3
}


define private %rp.Value @rp.rt.binop(i64 %op, %rp.Value %a, %rp.Value %b, i64 %r2) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %tb = extractvalue %rp.Value %b, 0
  %alo = extractvalue %rp.Value %a, 1
  %ahi = extractvalue %rp.Value %a, 2
  %blo = extractvalue %rp.Value %b, 1
  %bhi = extractvalue %rp.Value %b, 2
  %auf = extractvalue %rp.Value %a, 3
  %buf2 = extractvalue %rp.Value %b, 3
  %pa = extractvalue %rp.Value %a, 4
  %la = extractvalue %rp.Value %a, 5
  %ahiz = zext i64 %ahi to i128
  %av0 = shl i128 %ahiz, 64
  %aloz = zext i64 %alo to i128
  %av = or i128 %av0, %aloz
  %bhiz = zext i64 %bhi to i128
  %bv0 = shl i128 %bhiz, 64
  %bloz = zext i64 %blo to i128
  %bv = or i128 %bv0, %bloz
  %o8 = icmp eq i64 %op, 8
  br i1 %o8, label %rmfirst, label %chk9
chk9:
  %o9 = icmp eq i64 %op, 9
  br i1 %o9, label %shiftl, label %chk10
chk10:
  %o10 = icmp eq i64 %op, 10
  br i1 %o10, label %shiftr, label %dispatch
shiftl:
  %sh5 = icmp eq i64 %ta, 5
  br i1 %sh5, label %shLstr, label %shLchk6
shLchk6:
  %sh6 = icmp eq i64 %ta, 6
  br i1 %sh6, label %shLbyt, label %shLnum
shLstr:
  %slk = call %rp.Value @rp.rt.strshift(%rp.Value %a, i64 %blo, i64 0)
  br label %join
shLbyt:
  %sbk = call %rp.Value @rp.rt.bytshift(%rp.Value %a, i64 %blo, i64 0)
  br label %join
shLnum:
  %sh3 = icmp eq i64 %ta, 3
  br i1 %sh3, label %shLint, label %shLoth
shLoth:
  %sh4 = icmp eq i64 %ta, 4
  br i1 %sh4, label %shLflt, label %shLpass
shLpass:
  br label %join
shLint:
  %shn0 = icmp slt i64 %blo, 0
  %shcnt = select i1 %shn0, i64 0, i64 %blo
  %shcntz = zext i64 %shcnt to i128
  %shbasez = zext i64 %r2 to i128
  %shfac = call i128 @rp.rt.powi(i128 %shbasez, i128 %shcntz)
  %shrl = mul i128 %av, %shfac
  %shv8 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %shrlol = trunc i128 %shrl to i64
  %shv8b = insertvalue %rp.Value %shv8, i64 %shrlol, 1
  %shrh = lshr i128 %shrl, 64
  %shrh64 = trunc i128 %shrh to i64
  %shv8c = insertvalue %rp.Value %shv8b, i64 %shrh64, 2
  br label %join
shLflt:
  %shn0f = icmp slt i64 %blo, 0
  %shcnt64 = select i1 %shn0f, i64 0, i64 %blo
  %shbased = sitofp i64 %r2 to double
  %shcntd = sitofp i64 %shcnt64 to double
  %shfacd = call double @pow(double %shbased, double %shcntd)
  %shresd = fmul double %auf, %shfacd
  %shfv8 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %shfv8b = insertvalue %rp.Value %shfv8, double %shresd, 3
  br label %join
shiftr:
  %sh5r = icmp eq i64 %ta, 5
  br i1 %sh5r, label %shRstr, label %shRchk6
shRchk6:
  %sh6r = icmp eq i64 %ta, 6
  br i1 %sh6r, label %shRbyt, label %shRnum
shRstr:
  %srk = call %rp.Value @rp.rt.strshift(%rp.Value %a, i64 %blo, i64 1)
  br label %join
shRbyt:
  %sbk2 = call %rp.Value @rp.rt.bytshift(%rp.Value %a, i64 %blo, i64 1)
  br label %join
shRnum:
  %sh3r = icmp eq i64 %ta, 3
  br i1 %sh3r, label %shRint, label %shRoth
shRoth:
  %sh4r = icmp eq i64 %ta, 4
  br i1 %sh4r, label %shRflt, label %shRpass
shRpass:
  br label %join
shRint:
  %shrn0 = icmp slt i64 %blo, 0
  %shrcnt = select i1 %shrn0, i64 0, i64 %blo
  %shrcntz = zext i64 %shrcnt to i128
  %shrbasez = zext i64 %r2 to i128
  %shrfac = call i128 @rp.rt.powi(i128 %shrbasez, i128 %shrcntz)
  %shdm = call { i128, i128 } @rp.rt.sdivmod128(i128 %av, i128 %shrfac)
  %shrq = extractvalue { i128, i128 } %shdm, 0
  %shv9 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %shrlor = trunc i128 %shrq to i64
  %shv9b = insertvalue %rp.Value %shv9, i64 %shrlor, 1
  %shrhir = lshr i128 %shrq, 64
  %shrhir64 = trunc i128 %shrhir to i64
  %shv9c = insertvalue %rp.Value %shv9b, i64 %shrhir64, 2
  br label %join
shRflt:
  %shrn0f = icmp slt i64 %blo, 0
  %shrcnt64 = select i1 %shrn0f, i64 0, i64 %blo
  %shrbased = sitofp i64 %r2 to double
  %shrcntd = sitofp i64 %shrcnt64 to double
  %shrfacd = call double @pow(double %shrbased, double %shrcntd)
  %shresdr = fdiv double %auf, %shrfacd
  %shfv9 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %shfv9b = insertvalue %rp.Value %shfv9, double %shresdr, 3
  br label %join
rmfirst:
  %rmpb = extractvalue %rp.Value %b, 4
  %rmblen = extractvalue %rp.Value %b, 5
  %rmta6 = icmp eq i64 %ta, 6
  %rmaoff = select i1 %rmta6, i64 %alo, i64 0
  %rmllen = sub i64 %la, %rmaoff
  %rmtb3 = icmp eq i64 %tb, 3
  %rmneg1 = icmp eq i64 %blo, -1
  %rmwantlast = and i1 %rmneg1, %rmtb3
  br i1 %rmwantlast, label %rmlast, label %rmprep
rmlast:
  %rmlastidx = sub i64 %rmllen, 1
  %rmhas = icmp sgt i64 %rmllen, 0
  br i1 %rmhas, label %rmdolast, label %rmnok
rmdolast:
  br label %rmdo
rmprep:
  %rmtb6 = icmp eq i64 %tb, 6
  %rmpstart = select i1 %rmtb6, i64 %blo, i64 0
  %rmplen0 = sub i64 %rmblen, %rmpstart
  %rmpbyte1 = trunc i64 %blo to i8
  %rmplen = select i1 %rmtb3, i64 1, i64 %rmplen0
  %rmmax = sub i64 %rmllen, %rmplen
  br label %rmsearch
rmsearch:
  %rmsi = phi i64 [ 0, %rmprep ], [ %rmsi2, %rmnext ]
  %rmin = icmp sle i64 %rmsi, %rmmax
  br i1 %rmin, label %rmcmp, label %rmnok
rmcmp:
  %rmci = phi i64 [ 0, %rmsearch ], [ %rmci2, %rmcmpnext ]
  %rmcdone = icmp sge i64 %rmci, %rmplen
  br i1 %rmcdone, label %rmmatch, label %rmcmpbyte
rmcmpbyte:
  %rmapos = add i64 %rmaoff, %rmsi
  %rmapos2 = add i64 %rmapos, %rmci
  %rmape = getelementptr inbounds i8, ptr %pa, i64 %rmapos2
  %rmabyte = load i8, ptr %rmape
  br i1 %rmtb3, label %rmcmpint, label %rmcmpstr
rmcmpint:
  br label %rmcmpeq
rmcmpstr:
  %rmppos = add i64 %rmpstart, %rmci
  %rmppe = getelementptr inbounds i8, ptr %rmpb, i64 %rmppos
  %rmpload = load i8, ptr %rmppe
  br label %rmcmpeq
rmcmpeq:
  %rmpbyte = phi i8 [ %rmpbyte1, %rmcmpint ], [ %rmpload, %rmcmpstr ]
  %rmpeq = icmp eq i8 %rmabyte, %rmpbyte
  br i1 %rmpeq, label %rmcmpnext, label %rmnext
rmcmpnext:
  %rmci2 = add i64 %rmci, 1
  br label %rmcmp
rmnext:
  %rmsi2 = add i64 %rmsi, 1
  br label %rmsearch
rmmatch:
  br label %rmdo
rmnok:
  %rmnbuf = call ptr @malloc(i64 %rmllen)
  %rmsrc0 = getelementptr inbounds i8, ptr %pa, i64 %rmaoff
  %rmnc = call ptr @memcpy(ptr %rmnbuf, ptr %rmsrc0, i64 %rmllen)
  %rmrvn = insertvalue %rp.Value zeroinitializer, i64 %ta, 0
  %rmrvn2 = insertvalue %rp.Value %rmrvn, ptr %rmnbuf, 4
  %rmrvn3 = insertvalue %rp.Value %rmrvn2, i64 %rmllen, 5
  br label %join
rmdo:
  %rmsidx = phi i64 [ %rmlastidx, %rmdolast ], [ %rmsi, %rmmatch ]
  %rmplen2 = phi i64 [ 1, %rmdolast ], [ %rmplen, %rmmatch ]
  %rmnl = sub i64 %rmllen, %rmplen2
  %rmbuf2 = call ptr @malloc(i64 %rmnl)
  %rmsrc1 = getelementptr inbounds i8, ptr %pa, i64 %rmaoff
  %rmc1 = call ptr @memcpy(ptr %rmbuf2, ptr %rmsrc1, i64 %rmsidx)
  %rmsrc2pos = add i64 %rmaoff, %rmsidx
  %rmsrc2pos2 = add i64 %rmsrc2pos, %rmplen2
  %rmsrc2 = getelementptr inbounds i8, ptr %pa, i64 %rmsrc2pos2
  %rmdst = getelementptr inbounds i8, ptr %rmbuf2, i64 %rmsidx
  %rmrem0 = add i64 %rmsidx, %rmplen2
  %rmrem = sub i64 %rmllen, %rmrem0
  %rmc2 = call ptr @memcpy(ptr %rmdst, ptr %rmsrc2, i64 %rmrem)
  %rmrv7 = insertvalue %rp.Value zeroinitializer, i64 %ta, 0
  %rmrv7b = insertvalue %rp.Value %rmrv7, ptr %rmbuf2, 4
  %rmrv7c = insertvalue %rp.Value %rmrv7b, i64 %rmnl, 5
  br label %join
dispatch:
  %ta5 = icmp eq i64 %ta, 5
  %ta6 = icmp eq i64 %ta, 6
  %tas = or i1 %ta5, %ta6
  br i1 %tas, label %strblk, label %numblk
strblk:
  %tb3s = icmp eq i64 %tb, 3
  %o0 = icmp eq i64 %op, 0
  br i1 %o0, label %stradd, label %strchk0
stradd:
  br i1 %tb3s, label %dorepadd, label %doconcat
strchk0:
  %o7 = icmp eq i64 %op, 7
  br i1 %o7, label %doconcat, label %strchk2
strchk2:
  %o6 = icmp eq i64 %op, 6
  %o2 = icmp eq i64 %op, 2
  %isrep = or i1 %o6, %o2
  br i1 %isrep, label %dorep, label %doconcat
doconcat:
  %rv1 = call %rp.Value @rp.rt.concat(%rp.Value %a, %rp.Value %b)
  br label %join
dorep:
  %tb4 = icmp eq i64 %tb, 4
  %bfi = fptosi double %buf2 to i64
  %cnt = select i1 %tb4, i64 %bfi, i64 %blo
  %rv2 = call %rp.Value @rp.rt.repeat(%rp.Value %a, i64 %cnt)
  br label %join
dorepadd:
  %cntadd = add i64 %blo, 1
  %rvadd = call %rp.Value @rp.rt.repeat(%rp.Value %a, i64 %cntadd)
  br label %join
numblk:
  %ta3 = icmp eq i64 %ta, 3
  %tb3 = icmp eq i64 %tb, 3
  %bothint = and i1 %ta3, %tb3
  %ta4 = icmp eq i64 %ta, 4
  %tb4b = icmp eq i64 %tb, 4
  %anyf = or i1 %ta4, %tb4b
  %o4 = icmp eq i64 %op, 4
  %usefloat = or i1 %anyf, %o4
  br i1 %usefloat, label %fltpath, label %numchk2
numchk2:
  %ta0 = icmp eq i64 %ta, 0
  %useint = or i1 %bothint, %ta0
  br i1 %useint, label %intpath, label %boolpath
boolpath:
  %at = icmp eq i64 %ta, 2
  %bt = icmp eq i64 %tb, 2
  %bc0 = icmp eq i64 %op, 0
  %bc2 = icmp eq i64 %op, 2
  %bor = or i1 %at, %bt
  %band = and i1 %at, %bt
  %bres1 = select i1 %bc0, i1 %bor, i1 false
  %bres2 = select i1 %bc2, i1 %band, i1 %bres1
  %bres = select i1 %bc0, i1 %bor, i1 %bres2
  %btag = select i1 %bres2, i64 2, i64 1
  %rv5 = insertvalue %rp.Value zeroinitializer, i64 %btag, 0
  br label %join
intpath:
  %iadd = add i128 %av, %bv
  %isub = sub i128 %av, %bv
  %imul = mul i128 %av, %bv
  %bz = icmp eq i128 %bv, 0
  %dm = call { i128, i128 } @rp.rt.sdivmod128(i128 %av, i128 %bv)
  %idiv0 = extractvalue { i128, i128 } %dm, 0
  %idiv = select i1 %bz, i128 0, i128 %idiv0
  %irem0 = extractvalue { i128, i128 } %dm, 1
  %irem = select i1 %bz, i128 0, i128 %irem0
  %ipow = call i128 @rp.rt.powi(i128 %av, i128 %bv)
  %ic0 = icmp eq i64 %op, 0
  %ic1 = icmp eq i64 %op, 1
  %ic2 = icmp eq i64 %op, 2
  %ic3 = icmp eq i64 %op, 3
  %ic5 = icmp eq i64 %op, 5
  %ir1 = select i1 %ic0, i128 %iadd, i128 %isub
  %ir2 = select i1 %ic1, i128 %isub, i128 %ir1
  %ir3 = select i1 %ic2, i128 %imul, i128 %ir2
  %ir4 = select i1 %ic3, i128 %idiv, i128 %ir3
  %ir5 = select i1 %ic5, i128 %irem, i128 %ir4
  %ires = select i1 %ic5, i128 %irem, i128 %ir5
  %ires2 = select i1 %ic0, i128 %iadd, i128 %ires
  %ires3 = select i1 %ic1, i128 %isub, i128 %ires2
  %ires4 = select i1 %ic2, i128 %imul, i128 %ires3
  %ires5 = select i1 %ic3, i128 %idiv, i128 %ires4
  %ires6 = select i1 %ic5, i128 %irem, i128 %ires5
  br label %imake
fltpath:
  %ad0 = call double @rp.rt.i128tof(i128 %av)
  %ad = select i1 %ta4, double %auf, double %ad0
  %bd0 = call double @rp.rt.i128tof(i128 %bv)
  %bd = select i1 %tb4b, double %buf2, double %bd0
  %fadd2 = fadd double %ad, %bd
  %fsub2 = fsub double %ad, %bd
  %fmul2 = fmul double %ad, %bd
  %fdiv2 = fdiv double %ad, %bd
  %ftr = call double @llvm.trunc.f64(double %fdiv2)
  %frem2 = frem double %ad, %bd
  %fpow = call double @pow(double %ad, double %bd)
  %fc0 = icmp eq i64 %op, 0
  %fc1 = icmp eq i64 %op, 1
  %fc2 = icmp eq i64 %op, 2
  %fc3 = icmp eq i64 %op, 3
  %fc4 = icmp eq i64 %op, 4
  %fc5 = icmp eq i64 %op, 5
  %fc6 = icmp eq i64 %op, 6
  %fr1 = select i1 %fc0, double %fadd2, double %fsub2
  %fr2 = select i1 %fc1, double %fsub2, double %fr1
  %fr3 = select i1 %fc2, double %fmul2, double %fr2
  %fr4 = select i1 %fc3, double %ftr, double %fr3
  %fr5 = select i1 %fc4, double %fdiv2, double %fr4
  %fr6 = select i1 %fc5, double %frem2, double %fr5
  %fres = select i1 %fc6, double %fpow, double %fr6
  %fv = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %fv2 = insertvalue %rp.Value %fv, double %fres, 3
  br label %join
imake:
  %ic6 = icmp eq i64 %op, 6
  %ifinal = select i1 %ic6, i128 %ipow, i128 %ires6
  %iv = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %ilo2 = trunc i128 %ifinal to i64
  %iv2 = insertvalue %rp.Value %iv, i64 %ilo2, 1
  %ihi2 = lshr i128 %ifinal, 64
  %ihi264 = trunc i128 %ihi2 to i64
  %rv3 = insertvalue %rp.Value %iv2, i64 %ihi264, 2
  br label %join
join:
  %res = phi %rp.Value [ %rv1, %doconcat ], [ %rv2, %dorep ], [ %rvadd, %dorepadd ], [ %rv3, %imake ], [ %fv2, %fltpath ], [ %rv5, %boolpath ], [ %rmrvn3, %rmnok ], [ %rmrv7c, %rmdo ], [ %slk, %shLstr ], [ %sbk, %shLbyt ], [ %shv8c, %shLint ], [ %shfv8b, %shLflt ], [ %a, %shLpass ], [ %srk, %shRstr ], [ %sbk2, %shRbyt ], [ %shv9c, %shRint ], [ %shfv9b, %shRflt ], [ %a, %shRpass ]
  ret %rp.Value %res
}

define private %rp.Value @rp.rt.neg(%rp.Value %x) {
entry:
  %tag = extractvalue %rp.Value %x, 0
  %isf = icmp eq i64 %tag, 4
  br i1 %isf, label %fneg, label %ineg
fneg:
  %u = extractvalue %rp.Value %x, 3
  %r = fneg double %u
  %v = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %v2 = insertvalue %rp.Value %v, double %r, 3
  br label %join
ineg:
  %lo = extractvalue %rp.Value %x, 1
  %hi = extractvalue %rp.Value %x, 2
  %hiz = zext i64 %hi to i128
  %v0 = shl i128 %hiz, 64
  %loz = zext i64 %lo to i128
  %iv = or i128 %v0, %loz
  %nr = sub i128 0, %iv
  %v3 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %lo2 = trunc i128 %nr to i64
  %v4 = insertvalue %rp.Value %v3, i64 %lo2, 1
  %hi2 = lshr i128 %nr, 64
  %hi264 = trunc i128 %hi2 to i64
  %v5 = insertvalue %rp.Value %v4, i64 %hi264, 2
  br label %join
join:
  %res = phi %rp.Value [ %v2, %fneg ], [ %v5, %ineg ]
  ret %rp.Value %res
}

define private %rp.Value @rp.rt.len(%rp.Value %x) {
entry:
  %tag = extractvalue %rp.Value %x, 0
  %isint = icmp eq i64 %tag, 3
  %isfloat = icmp eq i64 %tag, 4
  %isnum = or i1 %isint, %isfloat
  %lenr = extractvalue %rp.Value %x, 5
  %len = select i1 %isnum, i64 0, i64 %lenr
  %v = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %v2 = insertvalue %rp.Value %v, i64 %len, 1
  ret %rp.Value %v2
}

define private %rp.Value @rp.rt.index(%rp.Value %a, %rp.Value %b) {
entry:
  %ta = extractvalue %rp.Value %a, 0
  %pa = extractvalue %rp.Value %a, 4
  %la = extractvalue %rp.Value %a, 5
  %ilo = extractvalue %rp.Value %b, 1
  %is5 = icmp eq i64 %ta, 5
  %is6 = icmp eq i64 %ta, 6
  %is7 = icmp eq i64 %ta, 7
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %sidx, label %chk7
chk7:
  br i1 %is7, label %tidx, label %other
other:
  %v0 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  br label %join
sidx:
  %offa = extractvalue %rp.Value %a, 1
  %is6a = icmp eq i64 %ta, 6
  %off = select i1 %is6a, i64 %offa, i64 0
  %idx = add i64 %ilo, %off
  br label %schar
schar:
  %ep = getelementptr inbounds i8, ptr %pa, i64 %idx
  %byte = load i8, ptr %ep
  br i1 %is6, label %bchar, label %cchar
cchar:
  %buf = call ptr @malloc(i64 1)
  store i8 %byte, ptr %buf
  %vc = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %vc2 = insertvalue %rp.Value %vc, ptr %buf, 4
  %vc3 = insertvalue %rp.Value %vc2, i64 1, 5
  br label %join
bchar:
  %bz = zext i8 %byte to i64
  %vb = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vb2 = insertvalue %rp.Value %vb, i64 %bz, 1
  br label %join
tidx:
  br label %tload
tload:
  %tep = getelementptr inbounds %rp.Value, ptr %pa, i64 %ilo
  %tev = load %rp.Value, ptr %tep
  br label %join
join:
  %res = phi %rp.Value [ %vc3, %cchar ], [ %vb2, %bchar ], [ %tev, %tload ], [ %v0, %other ]
  ret %rp.Value %res
}

define private %rp.Value @rp.rt.pack(ptr %arr, i64 %n) {
entry:
  %sz = mul i64 %n, 48
  %buf = call ptr @malloc(i64 %sz)
  %c = call ptr @memcpy(ptr %buf, ptr %arr, i64 %sz)
  %v = insertvalue %rp.Value zeroinitializer, i64 7, 0
  %v2 = insertvalue %rp.Value %v, ptr %buf, 4
  %v3 = insertvalue %rp.Value %v2, i64 %n, 5
  ret %rp.Value %v3
}

define private void @rp.rt.store_elem(ptr %dest, %rp.Value %v, i64 %i) {
entry:
  %tage = extractvalue %rp.Value %v, 0
  %is5e = icmp eq i64 %tage, 5
  br i1 %is5e, label %chkowne, label %dostore
chkowne:
  %f2e = extractvalue %rp.Value %v, 2
  %owne = icmp eq i64 %f2e, 1
  br i1 %owne, label %inc5e, label %dostore
inc5e:
  %ppe = extractvalue %rp.Value %v, 4
  %hpe = getelementptr inbounds i8, ptr %ppe, i64 -8
  %cnte = load i64, ptr %hpe
  %cnten = add i64 %cnte, 1
  store i64 %cnten, ptr %hpe
  br label %dostore
dostore:
  %p = getelementptr inbounds %rp.Value, ptr %dest, i64 %i
  store %rp.Value %v, ptr %p
  ret void
}

define private { i128, i64 } @rp.rt.strtoi128(ptr %cs) {
entry:
  %i0 = getelementptr inbounds i8, ptr %cs, i64 0
  br label %wschk
wschk:
  %cp = phi ptr [ %i0, %entry ], [ %cp2, %wsbody ]
  %ch = load i8, ptr %cp
  %c32 = icmp eq i8 %ch, 32
  %c9 = icmp eq i8 %ch, 9
  %c10 = icmp eq i8 %ch, 10
  %c11 = icmp eq i8 %ch, 11
  %c12 = icmp eq i8 %ch, 12
  %c13 = icmp eq i8 %ch, 13
  %w1 = or i1 %c32, %c9
  %w2 = or i1 %c10, %c11
  %w3 = or i1 %c12, %c13
  %w4 = or i1 %w1, %w2
  %isws = or i1 %w4, %w3
  br i1 %isws, label %wsbody, label %signchk
wsbody:
  %cp2 = getelementptr inbounds i8, ptr %cp, i64 1
  br label %wschk
signchk:
  %isminus = icmp eq i8 %ch, 45
  %isplus = icmp eq i8 %ch, 43
  %issign = or i1 %isminus, %isplus
  br i1 %issign, label %signbody, label %digentry
signbody:
  %cp3 = getelementptr inbounds i8, ptr %cp, i64 1
  br label %digentry
digentry:
  %dp0 = phi ptr [ %cp, %signchk ], [ %cp3, %signbody ]
  %neg = phi i1 [ false, %signchk ], [ %isminus, %signbody ]
  br label %digloop
digloop:
  %dp = phi ptr [ %dp0, %digentry ], [ %dp2, %digbody ]
  %acc = phi i128 [ 0, %digentry ], [ %acc2, %digbody ]
  %any = phi i1 [ false, %digentry ], [ true, %digbody ]
  %dch = load i8, ptr %dp
  %dlo = icmp uge i8 %dch, 48
  %dhi = icmp ule i8 %dch, 57
  %isdig = and i1 %dlo, %dhi
  br i1 %isdig, label %digbody, label %fin
digbody:
  %dv = sub i8 %dch, 48
  %dvz = zext i8 %dv to i128
  %acc1 = mul i128 %acc, 10
  %acc2 = add i128 %acc1, %dvz
  %dp2 = getelementptr inbounds i8, ptr %dp, i64 1
  br label %digloop
fin:
  %accf = phi i128 [ %acc, %digloop ]
  %anyf = phi i1 [ %any, %digloop ]
  %negf = phi i1 [ %neg, %digloop ]
  %nacc = sub i128 0, %accf
  %val = select i1 %negf, i128 %nacc, i128 %accf
  %mv = select i1 %anyf, i64 1, i64 0
  %r0 = insertvalue { i128, i64 } zeroinitializer, i128 %val, 0
  %r1 = insertvalue { i128, i64 } %r0, i64 %mv, 1
  ret { i128, i64 } %r1
}

define private %rp.Value @rp.rt.conv_int(%rp.Value %v, i64 %mode) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %lo = extractvalue %rp.Value %v, 1
  %hi = extractvalue %rp.Value %v, 2
  %u = extractvalue %rp.Value %v, 3
  %is3 = icmp eq i64 %tag, 3
  br i1 %is3, label %asis, label %chk4
asis:
  ret %rp.Value %v
chk4:
  %is4 = icmp eq i64 %tag, 4
  br i1 %is4, label %fromfloat, label %chkstr
fromfloat:
  %iv = call i128 @rp.rt.ftoi128(double %u)
  %fv = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %il = trunc i128 %iv to i64
  %fv2 = insertvalue %rp.Value %fv, i64 %il, 1
  %ih = lshr i128 %iv, 64
  %ih64 = trunc i128 %ih to i64
  %fv3 = insertvalue %rp.Value %fv2, i64 %ih64, 2
  ret %rp.Value %fv3
chkstr:
  %is5 = icmp eq i64 %tag, 5
  %is6 = icmp eq i64 %tag, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %parse, label %other
other:
  %ist2 = icmp eq i64 %tag, 2
  %olo = select i1 %ist2, i64 1, i64 0
  %ov = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %ov2 = insertvalue %rp.Value %ov, i64 %olo, 1
  ret %rp.Value %ov2
parse:
  %cs = call ptr @rp.rt.cstr(%rp.Value %v)
  %endp = alloca ptr
  %pr = call { i128, i64 } @rp.rt.strtoi128(ptr %cs)
  %piv = extractvalue { i128, i64 } %pr, 0
  %mv = extractvalue { i128, i64 } %pr, 1
  %moved = icmp ne i64 %mv, 0
  br i1 %moved, label %pin, label %pfloat
pin:
  %pv = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %ilp = trunc i128 %piv to i64
  %pv2 = insertvalue %rp.Value %pv, i64 %ilp, 1
  %ihp = lshr i128 %piv, 64
  %ihp64 = trunc i128 %ihp to i64
  %pv3 = insertvalue %rp.Value %pv2, i64 %ihp64, 2
  ret %rp.Value %pv3
pfloat:
  %d = call double @strtod(ptr %cs, ptr %endp)
  %ep2 = load ptr, ptr %endp
  %moved2 = icmp ne ptr %ep2, %cs
  br i1 %moved2, label %pff, label %pzero
pff:
  %iv2 = call i128 @rp.rt.ftoi128(double %d)
  %fv9 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %il9 = trunc i128 %iv2 to i64
  %fv92 = insertvalue %rp.Value %fv9, i64 %il9, 1
  %ih9 = lshr i128 %iv2, 64
  %ih964 = trunc i128 %ih9 to i64
  %fv93 = insertvalue %rp.Value %fv92, i64 %ih964, 2
  ret %rp.Value %fv93
pzero:
  %zv = insertvalue %rp.Value zeroinitializer, i64 3, 0
  ret %rp.Value %zv
}

define private %rp.Value @rp.rt.conv_float(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %lo = extractvalue %rp.Value %v, 1
  %hi = extractvalue %rp.Value %v, 2
  %u = extractvalue %rp.Value %v, 3
  %is4 = icmp eq i64 %tag, 4
  br i1 %is4, label %asis, label %chk3
asis:
  ret %rp.Value %v
chk3:
  %is3 = icmp eq i64 %tag, 3
  br i1 %is3, label %fromint, label %chkstr
fromint:
  %hiz = zext i64 %hi to i128
  %v0 = shl i128 %hiz, 64
  %loz = zext i64 %lo to i128
  %iv = or i128 %v0, %loz
  %d = call double @rp.rt.i128tof(i128 %iv)
  %fv = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %fv2 = insertvalue %rp.Value %fv, double %d, 3
  ret %rp.Value %fv2
chkstr:
  %is5 = icmp eq i64 %tag, 5
  %is6 = icmp eq i64 %tag, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %parse, label %other
other:
  %ist2b = icmp eq i64 %tag, 2
  %od = select i1 %ist2b, double 1.0, double 0.0
  %ov = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %ov2 = insertvalue %rp.Value %ov, double %od, 3
  ret %rp.Value %ov2
parse:
  %cs = call ptr @rp.rt.cstr(%rp.Value %v)
  %endp = alloca ptr
  %dp = call double @strtod(ptr %cs, ptr %endp)
  %fv9 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %fv92 = insertvalue %rp.Value %fv9, double %dp, 3
  ret %rp.Value %fv92
}

define private %rp.Value @rp.rt.tobase(%rp.Value %v, i64 %base) {
entry:
  %ivv = call %rp.Value @rp.rt.conv_int(%rp.Value %v, i64 0)
  %lo = extractvalue %rp.Value %ivv, 1
  %hi = extractvalue %rp.Value %ivv, 2
  %hiz = zext i64 %hi to i128
  %v0 = shl i128 %hiz, 64
  %loz = zext i64 %lo to i128
  %iv = or i128 %v0, %loz
  %bad1 = icmp ult i64 %base, 2
  %bad2 = icmp ugt i64 %base, 36
  %bad = or i1 %bad1, %bad2
  br i1 %bad, label %empty, label %go
empty:
  %sp = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0
  %ve = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %ve2 = insertvalue %rp.Value %ve, ptr %sp, 4
  ret %rp.Value %ve2
go:
  %tmp = alloca [48 x i8]
  %end = getelementptr inbounds i8, ptr %tmp, i64 48
  %neg = icmp slt i128 %iv, 0
  %magneg2 = sub i128 0, %iv
  %mag = select i1 %neg, i128 %magneg2, i128 %iv
  %base128 = zext i64 %base to i128
  br label %loop
loop:
  %pos = phi ptr [ %end, %go ], [ %pos2, %body ]
  %cur = phi i128 [ %mag, %go ], [ %qq, %body ]
  %first = phi i1 [ true, %go ], [ false, %body ]
  %notzero = icmp ne i128 %cur, 0
  %go2 = or i1 %first, %notzero
  br i1 %go2, label %body, label %done
body:
  %dm = call { i128, i128 } @rp.rt.divmod128(i128 %cur, i128 %base128)
  %r = extractvalue { i128, i128 } %dm, 1
  %ri = trunc i128 %r to i8
  %ch1 = add i8 %ri, 48
  %ch2 = add i8 %ri, 87
  %isdig = icmp ult i128 %r, 10
  %ch = select i1 %isdig, i8 %ch1, i8 %ch2
  %pos2 = getelementptr inbounds i8, ptr %pos, i64 -1
  store i8 %ch, ptr %pos2
  %qq = extractvalue { i128, i128 } %dm, 0
  br label %loop
done:
  %posf = phi ptr [ %pos, %loop ]
  %ende = ptrtoint ptr %end to i64
  %posv = ptrtoint ptr %posf to i64
  %dlen = sub i64 %ende, %posv
  br i1 %neg, label %withsign, label %nosign
nosign:
  %buf = call ptr @malloc(i64 %dlen)
  %c1 = call ptr @memcpy(ptr %buf, ptr %posf, i64 %dlen)
  %v1 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v1b = insertvalue %rp.Value %v1, ptr %buf, 4
  %v1c = insertvalue %rp.Value %v1b, i64 %dlen, 5
  ret %rp.Value %v1c
withsign:
  %tot = add i64 %dlen, 1
  %buf2 = call ptr @malloc(i64 %tot)
  store i8 45, ptr %buf2
  %dst = getelementptr inbounds i8, ptr %buf2, i64 1
  %c2 = call ptr @memcpy(ptr %dst, ptr %posf, i64 %dlen)
  %v2 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v2b = insertvalue %rp.Value %v2, ptr %buf2, 4
  %v2c = insertvalue %rp.Value %v2b, i64 %tot, 5
  ret %rp.Value %v2c
}

define private %rp.Value @rp.rt.frombase(%rp.Value %v, i64 %base) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is5 = icmp eq i64 %tag, 5
  %is6 = icmp eq i64 %tag, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %go, label %zero
zero:
  %vz = insertvalue %rp.Value zeroinitializer, i64 3, 0
  ret %rp.Value %vz
go:
  %p = extractvalue %rp.Value %v, 4
  %len = extractvalue %rp.Value %v, 5
  br label %loopentry
loopentry:
  %i0 = phi i64 [ 0, %go ], [ %i1, %body ]
  %acc0 = phi i128 [ 0, %go ], [ %accf, %body ]
  %neg0 = phi i1 [ false, %go ], [ %neg1, %body ]
  %done = icmp sge i64 %i0, %len
  br i1 %done, label %fin, label %body
body:
  %ep = getelementptr inbounds i8, ptr %p, i64 %i0
  %ch = load i8, ptr %ep
  %isminus = icmp eq i8 %ch, 45
  %neg1 = select i1 %isminus, i1 true, i1 %neg0
  %isdig1 = icmp uge i8 %ch, 48
  %isdig2 = icmp ule i8 %ch, 57
  %isdig = and i1 %isdig1, %isdig2
  %tmp1 = sub i8 %ch, 48
  %dz1 = zext i8 %tmp1 to i128
  %islow1 = icmp uge i8 %ch, 97
  %islow2 = icmp ule i8 %ch, 122
  %islow = and i1 %islow1, %islow2
  %tmp2 = sub i8 %ch, 87
  %dz2 = zext i8 %tmp2 to i128
  %isup1 = icmp uge i8 %ch, 65
  %isup2 = icmp ule i8 %ch, 90
  %isup = and i1 %isup1, %isup2
  %tmp3 = sub i8 %ch, 55
  %dz3 = zext i8 %tmp3 to i128
  %d1 = select i1 %isdig, i128 %dz1, i128 %dz2
  %d = select i1 %isup, i128 %dz3, i128 %d1
  %isval = or i1 %isdig, %islow
  %isval2 = or i1 %isval, %isup
  %base128 = zext i64 %base to i128
  %mulv = mul i128 %acc0, %base128
  %acc1 = select i1 %isval2, i128 %mulv, i128 %acc0
  %acc2 = select i1 %isval2, i128 %acc1, i128 %acc1
  %acc3 = select i1 %isval2, i128 0, i128 %acc2
  %acc4 = add i128 %acc1, %d
  %accf = select i1 %isval2, i128 %acc4, i128 %acc1
  %i1 = add i64 %i0, 1
  br label %loopentry
fin:
  %accf2 = phi i128 [ %acc0, %loopentry ]
  %negf = phi i1 [ %neg0, %loopentry ]
  %resn = sub i128 0, %accf2
  %res = select i1 %negf, i128 %resn, i128 %accf2
  %vf = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %il = trunc i128 %res to i64
  %vf2 = insertvalue %rp.Value %vf, i64 %il, 1
  %ih = lshr i128 %res, 64
  %ih64 = trunc i128 %ih to i64
  %vf3 = insertvalue %rp.Value %vf2, i64 %ih64, 2
  ret %rp.Value %vf3
}

define private %rp.Value @rp.rt.chr(%rp.Value %v) {
entry:
  %ivv = call %rp.Value @rp.rt.conv_int(%rp.Value %v, i64 0)
  %cp = extractvalue %rp.Value %ivv, 1
  %neg = icmp slt i64 %cp, 0
  br i1 %neg, label %empty, label %chk2
empty:
  %sp = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0
  %ve = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %ve2 = insertvalue %rp.Value %ve, ptr %sp, 4
  ret %rp.Value %ve2
chk2:
  %lt128 = icmp ult i64 %cp, 128
  br i1 %lt128, label %one, label %chk3
chk3:
  %lt2048 = icmp ult i64 %cp, 2048
  br i1 %lt2048, label %two, label %chk4
chk4:
  %lt65536 = icmp ult i64 %cp, 65536
  br i1 %lt65536, label %three, label %four
one:
  %buf1 = call ptr @malloc(i64 9)
  store i64 1, ptr %buf1
  %bp1 = getelementptr inbounds i8, ptr %buf1, i64 8
  %b1 = trunc i64 %cp to i8
  store i8 %b1, ptr %bp1
  %v1 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v1b = insertvalue %rp.Value %v1, ptr %bp1, 4
  %v1bx = insertvalue %rp.Value %v1b, i64 1, 2
  %v1c = insertvalue %rp.Value %v1bx, i64 1, 5
  ret %rp.Value %v1c
two:
  %buf2 = call ptr @malloc(i64 10)
  store i64 1, ptr %buf2
  %bp2 = getelementptr inbounds i8, ptr %buf2, i64 8
  %x1 = lshr i64 %cp, 6
  %t1 = trunc i64 %x1 to i8
  %t1b = or i8 %t1, 192
  store i8 %t1b, ptr %bp2
  %p2 = getelementptr inbounds i8, ptr %bp2, i64 1
  %x2 = and i64 %cp, 63
  %t2 = trunc i64 %x2 to i8
  %t2b = or i8 %t2, 128
  store i8 %t2b, ptr %p2
  %v2 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v2b = insertvalue %rp.Value %v2, ptr %bp2, 4
  %v2bx = insertvalue %rp.Value %v2b, i64 1, 2
  %v2c = insertvalue %rp.Value %v2bx, i64 2, 5
  ret %rp.Value %v2c
three:
  %buf3 = call ptr @malloc(i64 11)
  store i64 1, ptr %buf3
  %bp3 = getelementptr inbounds i8, ptr %buf3, i64 8
  %y1 = lshr i64 %cp, 12
  %u1 = trunc i64 %y1 to i8
  %u1b = or i8 %u1, 224
  store i8 %u1b, ptr %bp3
  %p32 = getelementptr inbounds i8, ptr %bp3, i64 1
  %y2 = lshr i64 %cp, 6
  %y2m = and i64 %y2, 63
  %u2 = trunc i64 %y2m to i8
  %u2b = or i8 %u2, 128
  store i8 %u2b, ptr %p32
  %p33 = getelementptr inbounds i8, ptr %p32, i64 1
  %y3 = and i64 %cp, 63
  %u3 = trunc i64 %y3 to i8
  %u3b = or i8 %u3, 128
  store i8 %u3b, ptr %p33
  %v3 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v3b = insertvalue %rp.Value %v3, ptr %bp3, 4
  %v3bx = insertvalue %rp.Value %v3b, i64 1, 2
  %v3c = insertvalue %rp.Value %v3bx, i64 3, 5
  ret %rp.Value %v3c
four:
  %buf4 = call ptr @malloc(i64 12)
  store i64 1, ptr %buf4
  %bp4 = getelementptr inbounds i8, ptr %buf4, i64 8
  %z1 = lshr i64 %cp, 18
  %w1 = trunc i64 %z1 to i8
  %w1b = or i8 %w1, 240
  store i8 %w1b, ptr %bp4
  %p42 = getelementptr inbounds i8, ptr %bp4, i64 1
  %z2 = lshr i64 %cp, 12
  %z2m = and i64 %z2, 63
  %w2 = trunc i64 %z2m to i8
  %w2b = or i8 %w2, 128
  store i8 %w2b, ptr %p42
  %p43 = getelementptr inbounds i8, ptr %p42, i64 1
  %z3 = lshr i64 %cp, 6
  %z3m = and i64 %z3, 63
  %w3 = trunc i64 %z3m to i8
  %w3b = or i8 %w3, 128
  store i8 %w3b, ptr %p43
  %p44 = getelementptr inbounds i8, ptr %p43, i64 1
  %z4 = and i64 %cp, 63
  %w4 = trunc i64 %z4 to i8
  %w4b = or i8 %w4, 128
  store i8 %w4b, ptr %p44
  %v4 = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %v4b = insertvalue %rp.Value %v4, ptr %bp4, 4
  %v4bx = insertvalue %rp.Value %v4b, i64 1, 2
  %v4c = insertvalue %rp.Value %v4bx, i64 4, 5
  ret %rp.Value %v4c
}

define private %rp.Value @rp.rt.ord(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is3 = icmp eq i64 %tag, 3
  br i1 %is3, label %asis, label %chkstr
asis:
  ret %rp.Value %v
chkstr:
  %p = extractvalue %rp.Value %v, 4
  %len = extractvalue %rp.Value %v, 5
  %isempty = icmp eq i64 %len, 0
  br i1 %isempty, label %zero, label %go
zero:
  %vz = insertvalue %rp.Value zeroinitializer, i64 3, 0
  ret %rp.Value %vz
go:
  %b0 = load i8, ptr %p
  %b0z = zext i8 %b0 to i64
  %lt128 = icmp ult i64 %b0z, 128
  br i1 %lt128, label %one, label %chk2
chk2:
  %lt224 = icmp ult i64 %b0z, 224
  br i1 %lt224, label %two, label %chk3
chk3:
  %lt240 = icmp ult i64 %b0z, 240
  br i1 %lt240, label %three, label %four
one:
  %vone = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vone2 = insertvalue %rp.Value %vone, i64 %b0z, 1
  ret %rp.Value %vone2
two:
  %p1 = getelementptr inbounds i8, ptr %p, i64 1
  %b1 = load i8, ptr %p1
  %b1z = zext i8 %b1 to i64
  %b1m = and i64 %b1z, 63
  %c1 = and i64 %b0z, 31
  %cp2 = shl i64 %c1, 5
  %cp = or i64 %cp2, %b1m
  %vt = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vt2 = insertvalue %rp.Value %vt, i64 %cp, 1
  ret %rp.Value %vt2
three:
  %q1 = getelementptr inbounds i8, ptr %p, i64 1
  %d1 = load i8, ptr %q1
  %d1z = zext i8 %d1 to i64
  %d1m = and i64 %d1z, 63
  %q2 = getelementptr inbounds i8, ptr %q1, i64 1
  %d2 = load i8, ptr %q2
  %d2z = zext i8 %d2 to i64
  %d2m = and i64 %d2z, 63
  %c3 = and i64 %b0z, 15
  %s3 = shl i64 %c3, 12
  %s3b = shl i64 %d1m, 6
  %s3c = or i64 %s3, %s3b
  %cp3 = or i64 %s3c, %d2m
  %vth = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vth2 = insertvalue %rp.Value %vth, i64 %cp3, 1
  ret %rp.Value %vth2
four:
  %e1p = getelementptr inbounds i8, ptr %p, i64 1
  %e1 = load i8, ptr %e1p
  %e1z = zext i8 %e1 to i64
  %e1m = and i64 %e1z, 63
  %e2p = getelementptr inbounds i8, ptr %e1p, i64 1
  %e2 = load i8, ptr %e2p
  %e2z = zext i8 %e2 to i64
  %e2m = and i64 %e2z, 63
  %e3p = getelementptr inbounds i8, ptr %e2p, i64 1
  %e3 = load i8, ptr %e3p
  %e3z = zext i8 %e3 to i64
  %e3m = and i64 %e3z, 63
  %c4 = and i64 %b0z, 7
  %s4 = shl i64 %c4, 18
  %s4b = shl i64 %e1m, 12
  %s4c = or i64 %s4, %s4b
  %s4d = shl i64 %e2m, 6
  %s4e = or i64 %s4c, %s4d
  %cp4 = or i64 %s4e, %e3m
  %vf4 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %vf42 = insertvalue %rp.Value %vf4, i64 %cp4, 1
  ret %rp.Value %vf42
}

define private %rp.Value @rp.rt.number(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is3 = icmp eq i64 %tag, 3
  br i1 %is3, label %asis, label %chk4
asis:
  ret %rp.Value %v
chk4:
  %is4 = icmp eq i64 %tag, 4
  br i1 %is4, label %asis, label %chkstr
chkstr:
  %is5 = icmp eq i64 %tag, 5
  %is6 = icmp eq i64 %tag, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %parse, label %other
other:
  br label %asis
parse:
  %cs = call ptr @rp.rt.cstr(%rp.Value %v)
  %endp = alloca ptr
  %r = call i64 @strtoll(ptr %cs, ptr %endp, i32 10)
  %epv = load ptr, ptr %endp
  %ec = load i8, ptr %epv
  %atend = icmp eq i8 %ec, 0
  %moved = icmp ne ptr %epv, %cs
  %full = and i1 %atend, %moved
  br i1 %full, label %pin, label %pfloat
pin:
  %pv = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %pv2 = insertvalue %rp.Value %pv, i64 %r, 1
  %sgn = icmp slt i64 %r, 0
  %ph = select i1 %sgn, i64 -1, i64 0
  %pv3 = insertvalue %rp.Value %pv2, i64 %ph, 2
  ret %rp.Value %pv3
pfloat:
  %d = call double @strtod(ptr %cs, ptr %endp)
  %ep2 = load ptr, ptr %endp
  %ec2 = load i8, ptr %ep2
  %atend2 = icmp eq i8 %ec2, 0
  %moved2 = icmp ne ptr %ep2, %cs
  %full2 = and i1 %atend2, %moved2
  br i1 %full2, label %pff, label %pnone
pff:
  %fv9 = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %fv92 = insertvalue %rp.Value %fv9, double %d, 3
  ret %rp.Value %fv92
pnone:
  ret %rp.Value zeroinitializer
}

define private %rp.Value @rp.rt.deepcopy(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is6 = icmp eq i64 %tag, 6
  br i1 %is6, label %cp6, label %chk7
cp6:
  %p = extractvalue %rp.Value %v, 4
  %off = extractvalue %rp.Value %v, 1
  %len = extractvalue %rp.Value %v, 5
  %buf = call ptr @malloc(i64 %len)
  %c = call ptr @memcpy(ptr %buf, ptr %p, i64 %len)
  %nv = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %nv1 = insertvalue %rp.Value %nv, i64 %off, 1
  %nv2 = insertvalue %rp.Value %nv1, ptr %buf, 4
  %nv3 = insertvalue %rp.Value %nv2, i64 %len, 5
  ret %rp.Value %nv3
chk7:
  %is7 = icmp eq i64 %tag, 7
  br i1 %is7, label %cp7, label %dcasis
dcasis:
  %is5d = icmp eq i64 %tag, 5
  br i1 %is5d, label %chkown, label %dcasret
chkown:
  %f2d = extractvalue %rp.Value %v, 2
  %own5 = icmp eq i64 %f2d, 1
  br i1 %own5, label %inc5, label %chkown2
chkown2:
  %own2 = icmp eq i64 %f2d, 2
  br i1 %own2, label %cp5s, label %dcasret
cp5s:
  %p5s = extractvalue %rp.Value %v, 4
  %l5s = extractvalue %rp.Value %v, 5
  %sz5s = add i64 %l5s, 8
  %base5s = call ptr @malloc(i64 %sz5s)
  store i64 1, ptr %base5s
  %buf5s = getelementptr inbounds i8, ptr %base5s, i64 8
  %nv5s = insertvalue %rp.Value zeroinitializer, i64 5, 0
  %nv5s1 = insertvalue %rp.Value %nv5s, i64 1, 2
  %nv5s2 = insertvalue %rp.Value %nv5s1, ptr %buf5s, 4
  %nv5s3 = insertvalue %rp.Value %nv5s2, i64 %l5s, 5
  %is0s = icmp eq i64 %l5s, 0
  br i1 %is0s, label %dcasret2, label %cp5sgo
cp5sgo:
  %c5s = call ptr @memcpy(ptr %buf5s, ptr %p5s, i64 %l5s)
  br label %dcasret2
dcasret2:
  %res5s = phi %rp.Value [ %nv5s3, %cp5s ], [ %nv5s3, %cp5sgo ]
  ret %rp.Value %res5s
inc5:
  %p5 = extractvalue %rp.Value %v, 4
  %hp5 = getelementptr inbounds i8, ptr %p5, i64 -8
  %cnt5 = load i64, ptr %hp5
  %cnt5n = add i64 %cnt5, 1
  store i64 %cnt5n, ptr %hp5
  br label %dcasret
dcasret:
  ret %rp.Value %v
cp7:
  %pt = extractvalue %rp.Value %v, 4
  %ln = extractvalue %rp.Value %v, 5
  %sz = mul i64 %ln, 48
  %buf7 = call ptr @malloc(i64 %sz)
  br label %lp7
lp7:
  %i = phi i64 [ 0, %cp7 ], [ %i2, %bd7 ]
  %done = icmp eq i64 %i, %ln
  br i1 %done, label %fin7, label %bd7
bd7:
  %ep = getelementptr inbounds %rp.Value, ptr %pt, i64 %i
  %ev = load %rp.Value, ptr %ep
  %cv = call %rp.Value @rp.rt.deepcopy(%rp.Value %ev)
  %dp = getelementptr inbounds %rp.Value, ptr %buf7, i64 %i
  store %rp.Value %cv, ptr %dp
  %i2 = add i64 %i, 1
  br label %lp7
fin7:
  %v7 = insertvalue %rp.Value zeroinitializer, i64 7, 0
  %v72 = insertvalue %rp.Value %v7, ptr %buf7, 4
  %v73 = insertvalue %rp.Value %v72, i64 %ln, 5
  ret %rp.Value %v73
}

define private %rp.Value @rp.rt.bytesconv(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is6 = icmp eq i64 %tag, 6
  br i1 %is6, label %asis, label %chk5
asis:
  %bcp = extractvalue %rp.Value %v, 4
  %bco = extractvalue %rp.Value %v, 1
  %bcl = extractvalue %rp.Value %v, 5
  %bcbuf = call ptr @malloc(i64 %bcl)
  %bcc = call ptr @memcpy(ptr %bcbuf, ptr %bcp, i64 %bcl)
  %bcv = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %bcv1 = insertvalue %rp.Value %bcv, i64 %bco, 1
  %bcv2 = insertvalue %rp.Value %bcv1, ptr %bcbuf, 4
  %bcv3 = insertvalue %rp.Value %bcv2, i64 %bcl, 5
  ret %rp.Value %bcv3
chk5:
  %is5 = icmp eq i64 %tag, 5
  br i1 %is5, label %fromstr, label %chk7
fromstr:
  %fsp = extractvalue %rp.Value %v, 4
  %fsl = extractvalue %rp.Value %v, 5
  %fsbuf = call ptr @malloc(i64 %fsl)
  %fsc = call ptr @memcpy(ptr %fsbuf, ptr %fsp, i64 %fsl)
  %fsv = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %fsv2 = insertvalue %rp.Value %fsv, ptr %fsbuf, 4
  %fsv3 = insertvalue %rp.Value %fsv2, i64 %fsl, 5
  ret %rp.Value %fsv3
chk7:
  %is7 = icmp eq i64 %tag, 7
  br i1 %is7, label %fromtuple, label %other
fromtuple:
  %pt = extractvalue %rp.Value %v, 4
  %lent = extractvalue %rp.Value %v, 5
  %buf = call ptr @malloc(i64 %lent)
  br label %loop
loop:
  %i = phi i64 [ 0, %fromtuple ], [ %i2, %body ]
  %done = icmp eq i64 %i, %lent
  br i1 %done, label %fin, label %body
body:
  %ep = getelementptr inbounds %rp.Value, ptr %pt, i64 %i
  %ev = load %rp.Value, ptr %ep
  %elo = extractvalue %rp.Value %ev, 1
  %eb = trunc i64 %elo to i8
  %dp = getelementptr inbounds i8, ptr %buf, i64 %i
  store i8 %eb, ptr %dp
  %i2 = add i64 %i, 1
  br label %loop
fin:
  %vv9 = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %vv92 = insertvalue %rp.Value %vv9, ptr %buf, 4
  %vv93 = insertvalue %rp.Value %vv92, i64 %lent, 5
  ret %rp.Value %vv93
other:
  %is3 = icmp eq i64 %tag, 3
  br i1 %is3, label %onebyte, label %empty
onebyte:
  %lo = extractvalue %rp.Value %v, 1
  %nonpos = icmp sle i64 %lo, 0
  br i1 %nonpos, label %empty, label %zeros
zeros:
  %buf1 = call ptr @malloc(i64 %lo)
  %zm = call ptr @memset(ptr %buf1, i32 0, i64 %lo)
  %vo = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %vo2 = insertvalue %rp.Value %vo, ptr %buf1, 4
  %vo3 = insertvalue %rp.Value %vo2, i64 %lo, 5
  ret %rp.Value %vo3
empty:
  %sp = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0
  %ve = insertvalue %rp.Value zeroinitializer, i64 6, 0
  %ve2 = insertvalue %rp.Value %ve, ptr %sp, 4
  ret %rp.Value %ve2
}

define private %rp.Value @rp.rt.tobool(%rp.Value %v) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %lo = extractvalue %rp.Value %v, 1
  %hi = extractvalue %rp.Value %v, 2
  %u = extractvalue %rp.Value %v, 3
  %len = extractvalue %rp.Value %v, 5
  switch i64 %tag, label %other [
    i64 2, label %istrue
    i64 1, label %isfalse
    i64 3, label %intc
    i64 4, label %floatc
    i64 5, label %lenc
    i64 6, label %lenc
    i64 7, label %lenc
    i64 0, label %isfalse
  ]
istrue:
  %vt = insertvalue %rp.Value zeroinitializer, i64 2, 0
  ret %rp.Value %vt
isfalse:
  %vf = insertvalue %rp.Value zeroinitializer, i64 1, 0
  ret %rp.Value %vf
intc:
  %nz = or i64 %lo, %hi
  %nzt = icmp ne i64 %nz, 0
  br i1 %nzt, label %istrue, label %isfalse
floatc:
  %fne = fcmp une double %u, 0.0
  br i1 %fne, label %istrue, label %isfalse
lenc:
  %lnz = icmp ne i64 %len, 0
  br i1 %lnz, label %istrue, label %isfalse
other:
  br label %isfalse
}

define private %rp.Value @rp.rt.rand(i64 %mode) {
entry:
  %ism = icmp eq i64 %mode, 1
  br i1 %ism, label %intm, label %floatm
floatm:
  %r = call i32 @rand()
  %rf = uitofp i32 %r to double
  %d = fdiv double %rf, 2147483648.0
  %v = insertvalue %rp.Value zeroinitializer, i64 4, 0
  %v2 = insertvalue %rp.Value %v, double %d, 3
  ret %rp.Value %v2
intm:
  %r2 = call i32 @rand()
  %rz = zext i32 %r2 to i64
  %v9 = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %v92 = insertvalue %rp.Value %v9, i64 %rz, 1
  ret %rp.Value %v92
}

define private %rp.Value @rp.rt.inc1(%rp.Value %v, i64 %mode) {
entry:
  %tag = extractvalue %rp.Value %v, 0
  %is5 = icmp eq i64 %tag, 5
  %is6 = icmp eq i64 %tag, 6
  %isstr = or i1 %is5, %is6
  br i1 %isstr, label %chkempty, label %numc
chkempty:
  %len = extractvalue %rp.Value %v, 5
  %is0 = icmp eq i64 %len, 0
  br i1 %is0, label %space, label %rep
space:
  %sp = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0
  %vs = insertvalue %rp.Value zeroinitializer, i64 %tag, 0
  %vs2 = insertvalue %rp.Value %vs, ptr %sp, 4
  %vs3 = insertvalue %rp.Value %vs2, i64 1, 5
  ret %rp.Value %vs3
rep:
  %rv = call %rp.Value @rp.rt.repeat(%rp.Value %v, i64 2)
  ret %rp.Value %rv
numc:
  %one = insertvalue %rp.Value zeroinitializer, i64 3, 0
  %one2 = insertvalue %rp.Value %one, i64 1, 1
  %r = call %rp.Value @rp.rt.binop(i64 0, %rp.Value %v, %rp.Value %one2, i64 0)
  ret %rp.Value %r
}

declare i128 @llvm.ctlz.i128(i128, i1)

define private { i128, i128 } @rp.rt.divmod128(i128 %n, i128 %d) {
entry:
  %dz = icmp eq i128 %d, 0
  br i1 %dz, label %zblk, label %init
zblk:
  %q0 = insertvalue { i128, i128 } zeroinitializer, i128 0, 0
  %q0b = insertvalue { i128, i128 } %q0, i128 %n, 1
  ret { i128, i128 } %q0b
init:
  br label %loop
loop:
  %i = phi i64 [ 127, %init ], [ %i2, %body ]
  %q = phi i128 [ 0, %init ], [ %q2, %body ]
  %r = phi i128 [ 0, %init ], [ %r2, %body ]
  %done = icmp slt i64 %i, 0
  br i1 %done, label %fin, label %body
body:
  %ia = zext i64 %i to i128
  %shr = lshr i128 %n, %ia
  %bit = trunc i128 %shr to i1
  %bitz = zext i1 %bit to i128
  %r1 = shl i128 %r, 1
  %r1b = or i128 %r1, %bitz
  %ge = icmp uge i128 %r1b, %d
  %subr = sub i128 %r1b, %d
  %r2 = select i1 %ge, i128 %subr, i128 %r1b
  %qb = shl i128 1, %ia
  %qadd = select i1 %ge, i128 %qb, i128 0
  %q2 = or i128 %q, %qadd
  %i2 = sub i64 %i, 1
  br label %loop
fin:
  %qf = phi i128 [ %q, %loop ]
  %rf = phi i128 [ %r, %loop ]
  %v = insertvalue { i128, i128 } zeroinitializer, i128 %qf, 0
  %v2 = insertvalue { i128, i128 } %v, i128 %rf, 1
  ret { i128, i128 } %v2
}

define private { i128, i128 } @rp.rt.sdivmod128(i128 %n, i128 %d) {
entry:
  %dz = icmp eq i128 %d, 0
  br i1 %dz, label %zblk, label %go
zblk:
  ret { i128, i128 } zeroinitializer
go:
  %nn = icmp slt i128 %n, 0
  %nd = icmp slt i128 %d, 0
  %ann = sub i128 0, %n
  %an = select i1 %nn, i128 %ann, i128 %n
  %adn = sub i128 0, %d
  %ad = select i1 %nd, i128 %adn, i128 %d
  %dm = call { i128, i128 } @rp.rt.divmod128(i128 %an, i128 %ad)
  %q = extractvalue { i128, i128 } %dm, 0
  %r = extractvalue { i128, i128 } %dm, 1
  %qn = xor i1 %nn, %nd
  %qn2 = sub i128 0, %q
  %qf = select i1 %qn, i128 %qn2, i128 %q
  %rn2 = sub i128 0, %r
  %rf = select i1 %nn, i128 %rn2, i128 %r
  %v = insertvalue { i128, i128 } zeroinitializer, i128 %qf, 0
  %v2 = insertvalue { i128, i128 } %v, i128 %rf, 1
  ret { i128, i128 } %v2
}

define private double @rp.rt.i128tof(i128 %v) {
entry:
  %neg = icmp slt i128 %v, 0
  %magneg3 = sub i128 0, %v
  %mag = select i1 %neg, i128 %magneg3, i128 %v
  %iszero = icmp eq i128 %mag, 0
  br i1 %iszero, label %zero, label %go
zero:
  ret double 0.000000e+00
go:
  %lz = call i128 @llvm.ctlz.i128(i128 %mag, i1 false)
  %h = sub i128 127, %lz
  %gt52 = icmp ugt i128 %h, 52
  br i1 %gt52, label %big, label %small
small:
  %lo = trunc i128 %mag to i64
  %d0 = uitofp i64 %lo to double
  br i1 %neg, label %negs, label %poss
poss:
  br label %join
negs:
  %dn = fneg double %d0
  br label %join
join:
  %res = phi double [ %d0, %poss ], [ %dn, %negs ]
  ret double %res
big:
  %shift = sub i128 %h, 52
  %mant = lshr i128 %mag, %shift
  %one = shl i128 1, %shift
  %mask = sub i128 %one, 1
  %rem = and i128 %mag, %mask
  %half = lshr i128 %one, 1
  %gt = icmp ugt i128 %rem, %half
  %eqh = icmp eq i128 %rem, %half
  %odd = trunc i128 %mant to i1
  %roundup1 = and i1 %eqh, %odd
  %roundup = or i1 %gt, %roundup1
  %inc = zext i1 %roundup to i128
  %mant2 = add i128 %mant, %inc
  %big53 = icmp eq i128 %mant2, 9007199254740992
  %mshr = lshr i128 %mant2, 1
  %mant3 = select i1 %big53, i128 %mshr, i128 %mant2
  %eadj = select i1 %big53, i128 1, i128 0
  %m64 = trunc i128 %mant3 to i64
  %md = uitofp i64 %m64 to double
  %sexp = add i128 %shift, %eadj
  %se64 = trunc i128 %sexp to i64
  %eb = add i64 %se64, 1023
  %bits = shl i64 %eb, 52
  %pow2 = bitcast i64 %bits to double
  %d1 = fmul double %md, %pow2
  br i1 %neg, label %negb, label %posb
posb:
  br label %joinb
negb:
  %d2 = fneg double %d1
  br label %joinb
joinb:
  %resb = phi double [ %d1, %posb ], [ %d2, %negb ]
  ret double %resb
}

define private i128 @rp.rt.ftoi128(double %d) {
entry:
  %bits = bitcast double %d to i64
  %neg = icmp slt i64 %bits, 0
  %e0 = lshr i64 %bits, 52
  %e = and i64 %e0, 2047
  %small = icmp ule i64 %e, 1022
  br i1 %small, label %zero, label %go
zero:
  ret i128 0
go:
  %frac = and i64 %bits, 4503599627370495
  %mant = or i64 %frac, 4503599627370496
  %mant128 = zext i64 %mant to i128
  %exps = sub i64 %e, 1075
  %lt0 = icmp slt i64 %exps, 0
  br i1 %lt0, label %shiftr, label %shiftl
shiftl:
  %toolarge = icmp ugt i64 %exps, 127
  %amt64 = select i1 %toolarge, i64 127, i64 %exps
  %amt = zext i64 %amt64 to i128
  %r1 = shl i128 %mant128, %amt
  br label %apply
shiftr:
  %n = sub i64 0, %exps
  %amt2 = zext i64 %n to i128
  %r2 = lshr i128 %mant128, %amt2
  br label %apply
apply:
  %r = phi i128 [ %r1, %shiftl ], [ %r2, %shiftr ]
  %rn = sub i128 0, %r
  %res = select i1 %neg, i128 %rn, i128 %r
  ret i128 %res
}
)RPIR";

    const char* runtimeDeclsText() { return kRuntimeDecls; }

}  // namespace rp::cli
