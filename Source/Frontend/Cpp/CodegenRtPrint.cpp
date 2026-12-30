// 运行时辅助 IR 分片（字符串追加/格式化/打印/比较与移位（append/format/writeval/print/str/cmp/powi/strshift/bytshift））：与 CodegenRuntime.cpp 其余分片拼接为完整 rp.rt.* 文本。
#include "Codegen.h"

namespace rp::cli {

const char* kRtPartPrint = R"RPIR(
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


)RPIR";

}  // namespace rp::cli
