// 运行时辅助 IR 分片（值运算与转换（binop/neg/len/index/pack/store_elem/strtoi128/conv_*/tobase/frombase））：与 CodegenRuntime.cpp 其余分片拼接为完整 rp.rt.* 文本。
#include "Codegen.h"

namespace rp::cli {

const char* kRtPartValue = R"RPIR(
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

)RPIR";

}  // namespace rp::cli
