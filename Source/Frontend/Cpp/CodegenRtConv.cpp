// 运行时辅助 IR 分片（字符/数转换与深拷贝（chr/ord/number/deepcopy/bytesconv/tobool/rand/inc1/128 位运算））：与 CodegenRuntime.cpp 其余分片拼接为完整 rp.rt.* 文本。
#include "Codegen.h"

namespace rp::cli {

const char* kRtPartConv = R"RPIR(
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

}  // namespace rp::cli
