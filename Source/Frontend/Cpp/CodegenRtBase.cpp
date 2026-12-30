// 运行时辅助 IR 分片（基础声明、私有字符串常量与字符串基础函数（mknone/concat/repeat/cstr/estimate/typename/tetr/logt/invtetr））：与 CodegenRuntime.cpp 其余分片拼接为完整 rp.rt.* 文本。
#include "Codegen.h"

namespace rp::cli {

const char* kRtPartBase = R"RPIR(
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

)RPIR";

}  // namespace rp::cli
