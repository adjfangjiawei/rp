// 模块 IR 生成（#18 F4 + #20）：按解析结果生成真实 IR——定义成真函数、调用成 call、
// 导出决定链接可见性；变量声明/赋值按绑定生成全局单元存取（块变量/真全局/专有）
// 与局部槽位存取。符号由模块段落/文件与名字确定性编码（不含加载顺序信息），
// 跨文件引用在链接时解析；无函数文件仍返回骨架阶段的空模块文本。
#include "Codegen.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "ModuleInternal.h"

namespace rp::cli {

    namespace {

        // 段名/名字编码为 LLVM 安全标识符片段：`.` 与 `$` 转义，其余非 [$A-Za-z0-9_] 字节十六进制转义
        std::string escapeSymbol(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 4);
            char buf[8];
            for (const unsigned char c : text) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
                    out += (char)c;
                } else if (c == '.') {
                    out += "$d";
                } else if (c == '$') {
                    out += "$s";
                } else {
                    std::snprintf(buf, sizeof(buf), "$x%02x", (unsigned)c);
                    out += buf;
                }
            }
            return out;
        }

        // 数值类型名 -> field5 编码（进制低8位 | 位宽<<8；位宽0 = bigint/bigfloat；空名/缺省宽64进制10 得默认码）
        // int/float 值的 field5 平时空闲（len 只对 string/bytes tag 有意义），借它带静态类型，
        // 使运行期 typename 能区分 int-32/int-64、hex-int-64 等（模板份守卫、并集变量 type() 靠它）。
        long long typeCodeOf(const std::string& name) {
            if (name.empty()) return 0;
            long long base = 10;
            std::string rest = name;
            const auto pre = [&](const char* p) { return rest.rfind(p, 0) == 0; };
            if (pre("hex-")) { base = 16; rest.erase(0, 4); }
            else if (pre("binary-")) { base = 2; rest.erase(0, 7); }
            else if (pre("base-")) {
                const size_t d = rest.find('-', 5);
                if (d != std::string::npos) { base = std::atoll(rest.substr(5, d - 5).c_str()); rest.erase(0, d + 1); }
            }
            long long width = 64;
            if (pre("bigint") || rest.rfind("bigint", 0) == 0 || rest.rfind("bigfloat", 0) == 0) width = 0;
            else {
                const size_t dash = rest.rfind('-');
                if (dash != std::string::npos) {
                    const std::string num = rest.substr(dash + 1);
                    if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                        width = std::atoll(num.c_str());
                }
            }
            return base | (width << 8);
        }

        std::string pathTag(const std::filesystem::path& path) {
            return rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, path.string())).substr(0, 8);
        }

        // 函数的确定性符号名：段落顶层 rpF$<段落>$<名字>；文件顶层带文件路径短标签（同名文件
        // 分属不同目录时不冲突）；嵌套函数在外层符号后追加 $名字链。
        std::string functionSymbol(const rp::modules::System& system, int fileId, int funcIdx) {
            // 带参函数符号带方向序列键（方向重载区分，见 02 篇 9.2）
            const std::filesystem::path& path = system.filePaths()[(size_t)fileId];
            const rp::modules::ParsedFile& pf = system.file(path).parsed;
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)funcIdx];
            const std::string dk = fn.params.empty() ? std::string() : "$" + fn.dirKey();
            if (fn.parentFunc >= 0) {
                return functionSymbol(system, fileId, fn.parentFunc) + "$" + escapeSymbol(fn.name) + dk;
            }
            if (fn.segment.empty()) {
                return "rpF$" + escapeSymbol(pf.stem) + "$h" + pathTag(path) + "$" + escapeSymbol(fn.name) + dk;
            }
            return "rpF$" + escapeSymbol(fn.segment) + "$" + escapeSymbol(fn.name) + dk;
        }

        const rp::modules::FunctionDecl& functionAt(const rp::modules::System& system, int fileId, int funcIdx) {
            return system.file(system.filePaths()[(size_t)fileId]).parsed.functions[(size_t)funcIdx];
        }

        // ---------- 变量单元符号（#20） ----------
        // 值表示：i8 单元，0=none、1=false、2=true（bool/none 两型共用一格，赋值即写整格）。
        std::string trueCellSymbol(const std::string& scope, const std::string& name) {
            return "rpG$" + escapeSymbol(scope) + "$" + escapeSymbol(name);
        }
        std::string blockCellSymbol(int cellFile, int cellBlock, const std::string& name) {
            return "rpB$f" + std::to_string(cellFile) + "$" + std::to_string(cellBlock) + "$" + escapeSymbol(name);
        }
        std::string privateCellSymbol(int fileId, int funcIdx, const std::string& name) {
            return "rpP$f" + std::to_string(fileId) + "$" + std::to_string(funcIdx) + "$" + escapeSymbol(name);
        }
        std::string cellSymbol(rp::modules::VarBinding kind, const std::string& scope, int cellFile, int cellBlock,
                               const std::string& name, int fileId, int encFunc) {
            switch (kind) {
                case rp::modules::VarBinding::TrueGlobal: return trueCellSymbol(scope, name);
                case rp::modules::VarBinding::BlockGlobal: return blockCellSymbol(cellFile, cellBlock, name);
                case rp::modules::VarBinding::PrivateGlobal: return privateCellSymbol(fileId, encFunc, name);
                default: return {};
            }
        }


        std::string formatDoubleIr(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            std::string out = buf;
            if (out.find('.') == std::string::npos) {
                const size_t ep = out.find_first_of("eE");
                if (ep != std::string::npos) out.insert(ep, ".0");
                else if (out != "inf" && out != "-inf" && out != "nan" && out != "-nan") out += ".0";
            }
            return out;
        }
        bool splitI128Text(const std::string& text, uint64_t& lo, uint64_t& hi) {
            lo = 0; hi = 0;
            if (text.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (text[i] == '-') { neg = true; ++i; if (i >= text.size()) return false; }
            unsigned __int128 mag = 0;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (c < '0' || c > '9') return false;
                mag = mag * 10 + (unsigned __int128)(c - '0');
            }
            if (neg) mag = (~mag) + 1;
            lo = (uint64_t)mag;
            hi = (uint64_t)(mag >> 64);
            return true;
        }
        std::string llvmBytesConstant(const std::string& text) {
            static const char* hexd = "0123456789ABCDEF";
            std::string body;
            body.reserve(text.size() * 2);
            for (const unsigned char c : text) {
                if (c == '"') body += "\\22";
                else if (c == '\\') body += "\\5C";
                else if (c >= 0x20 && c < 0x7f) body.push_back((char)c);
                else { body.push_back('\\'); body.push_back(hexd[c >> 4]); body.push_back(hexd[c & 15]); }
            }
            return "[" + std::to_string(text.size()) + " x i8] c\"" + body + "\"";
        }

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

        // ---------- 表达式层发射器（第 2/4/6 篇） ----------
        // 值一律以 %rp.Value（tag,lo,hi,double,ptr,len）在寄存器/栈格中传递；
        // 函数签名：↓ 参数 %rp.Value、↑ 参数 ptr（调用方变量格地址，写回直达）。
        using namespace rp::modules;

        inline bool isLocalish(VarBinding k) {
            return k == VarBinding::Local || k == VarBinding::LoopLocal || k == VarBinding::InitLocal || k == VarBinding::Param;
        }

        // 格存储种类（02 篇：每个程序点变量只有编译期可能类型集，运行期只有值本身）：
        // 静态单类型格/参数按原生类型声明与传递，不带运行期类型信息；并集值只在 overhead
        // 允许的那一步（print/type()/模板选份/守卫求值/转出容器读出等）才物化 %rp.Value。
        // %rp.Value 仅是并集流经中间步时的载体，不是单类型值的表示。
        enum class CellKind : int { Dyn = 0, I64 = 1, F64 = 2, Bool = 3, Str = 4, None = 5, I32 = 6, I128 = 7, F32 = 8, Bytes = 9, Tuple = 10, UnionCompact = 11 };

        struct TypeParseInfo {
            std::string cat = "other";  // none/bool/string/bytes/tuple/int/float/other
            int bits = 64;
            bool big = false;
        };

        struct Emitter {
            const System* sys = nullptr;
            const ParsedFile* pf = nullptr;   // 当前表达式归属文件（默认值切换用）
            int fileId = -1;
            std::string ir;                   // 函数定义正文
            std::string pending;              // 字面量全局/单元/跨文件声明（模块级，发射中增补）
            int counter = 0;
            int labelCtr = 0;
            std::vector<std::string> slotPtr; // 槽号 -> 指针 SSA 名（%sN / 输出参数的入参 ptr）
            mutable bool scrUsed = false;     // %scr 临时槽被引用才在入口块补 alloca（未用则零占用）
            size_t scrPos = 0;                // 入口块起始插入点（finishScr 回填）
            std::unordered_map<std::string, long long> constIntByKey;  // 格/槽键 -> 唯一字面量赋值常量（内容折叠用）
            struct TupleShape {
                std::string llvmTy;
                std::vector<std::string> elemTypes;
                std::vector<std::string> elemTys;
                bool empty() const { return llvmTy.empty(); }
            };
            struct CellInfo {
                CellKind kind = CellKind::Dyn;
                std::string typeName;   // 单类型名（Dyn 时空）
                long long inlineLen = -1;  // kind==Str 且 >=0：内容编译期已知，按内容字节数内联 [N x i8] 存放（无指针/伴随格、无终止符）
                bool nulTerm = false;      // kind==Str 且 inlineLen<0：长度编译期不可决定且读取点之前声明过别的变量，自有存储末尾带 \0
                TupleShape shape;       // kind==Tuple 时有效
                std::string unionTypes; // kind==UnionCompact 时有效：逗号分隔的成员规范类型名（payload 定长、tag 与 %rp.Value 同码：0 none/3 int/4 float/5 string）
                bool native() const { return kind != CellKind::Dyn; }
            };
            std::unordered_map<std::string, CellInfo> cellInfoBySym;   // 全局格符号（去 $k 份后缀）-> 存储信息
            std::unordered_map<std::string, CellInfo> slotInfoByKey;   // file:enc:slot -> 存储信息
            std::vector<CellInfo> curSlotInfo;                         // 当前函数槽号 -> 存储信息（beginFunc 定）
            struct FnSig {
                std::vector<CellKind> inKinds;
                std::vector<std::string> inTypes;
                std::vector<TupleShape> inShapes;
                std::vector<CellKind> outKinds;
                std::vector<std::string> outTypes;
                std::vector<TupleShape> outShapes;
            };
            std::unordered_map<long long, FnSig> fnSigByKey;           // (fid<<32)|fi -> 签名
            std::unordered_map<std::string, FnSig> fnSigBySym;         // 函数符号 -> 签名
            // 表达式值：静态单类型时为原生 LLVM 值（无 tag），并集/动态边界时才是 %rp.Value。
            // aux：string 所有权（0=字面量/共享 1=堆引用计数 2=变量自有存储 3=参数借入）/ bytes own
            // （0=借入 1=堆自有）；未知 -1。%rp.Str 只存指针（第 8 篇）：长度不入格，
            // 由 lenVal 携带（常量文本 = 编译期已知长度，SSA = 动态值字段5），ExprCheck 注解兜底。
            struct TVal {
                CellKind kind = CellKind::Dyn;
                std::string typeName;
                std::string ty = "%rp.Value";
                std::string v = "zeroinitializer";
                TupleShape shape;
                int aux = -1;
                std::string lenVal;
                bool isDyn() const { return kind == CellKind::Dyn; }
            };
            std::unordered_set<std::string> freshTypedStr;
            std::unordered_set<std::string> freshTypedBytes;
            // 原生字符串格事实（流敏感，分支/循环汇合时合并不一致即失效）：
            // cellProv：格 ptr -> 当前所有权类（0 静态/借入 1 堆 2 自有存储 3 参数借入）；
            // cellLen：格 ptr -> 编译期已知长度。跨函数读全局格无事实（aux=-1，逃逸时按长度转堆副本）。
            std::unordered_map<std::string, int> cellProv;
            std::unordered_map<std::string, long long> cellLen;
            // 临时元组 SSA -> 各元素 (aux, lenVal)：buildTupleT 与 Dyn 元组转换时登记
            std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> tupleElemFacts;
            bool kindsComputed = false;
            std::vector<CellInfo> lastCallOutInfos;
            std::vector<std::string> lastCallOutPtrs;
            std::unordered_map<long long, std::string> symCache;
            // 数值打包值的载荷出处（packed SSA 名 -> (lo,hi) / double SSA 名）：落格窄存储用。
            // 只写 tag 与载荷字段，其余字段按 tag 分派永不读（既存字段残留无害），
            // 免整结构体存储在优化后变成逐轮 memset 常量尾部（fn_call_loop 实测瓶颈）。
            std::unordered_map<std::string, std::pair<std::string, std::string>> intPairOf;
            std::unordered_set<std::string> freshStr;   // 新产自有字符串临时值：落格为移动（不增引用计数）
            std::unordered_map<std::string, std::string> floatDblOf;
            std::unordered_set<std::string> ownSyms;
            std::unordered_set<std::string> declaredSyms;
            std::unordered_map<std::string, std::string> litByText;  // 字面量按文本去重（同文一份全局）
            std::unordered_set<std::string> ownCellSyms;  // 本模块拥有的全局格符号（ companion 存储据此定 external/定义）
            std::vector<std::string> compBufPtr, compCapPtr;  // 槽号 -> 自有字符存储指针格/容量格 SSA 名（空=无）
            std::string curBlock = "entry";  // 当前基本块名（phi 前驱用）  // pending 里已输出的名字（单元/字面量/函数声明共用命名空间无冲突规则：字面量 rpS$、单元 rpG$/rpB$/rpP$、函数同形）
            std::unordered_map<int, int> slotMaxByEnc;     // encFunc+1 -> 最大槽号+1（本文件）
            // 模板份专有格（02 篇）：异类型实参各一份，专有变量每份独立。
            // 份键 = 各输入参数在全部调用点的静态类型名组合（笛卡尔积枚举，末尾恒有全空缺省份）；
            // 函数入口按输入参数的实际 typename 选份，专有格读写走选中份的槽。
            std::unordered_map<long long, std::vector<std::vector<std::string>>> privKeyCache;
            std::string retLabel;   // 当前函数统一出口标号（单独 ↑ 返回语句跳转至此）
            std::unordered_map<std::string, std::string> privPtrByBase;    // 专有格基符号 -> 当前份槽指针 SSA
            std::unordered_map<std::string, std::string> privInitByBase;   // 专有格基符号 -> 当前份初始化标志指针 SSA
            // 本文件辅助索引（按 pf 指针缓存，默认值发射会临时切换 pf）：专有格名按 encFunc 分桶 +
            // introLocals 首命中表。原 setupPrivSlots/emitWhile 每（函数/循环）全表扫 pf->variables/exprs，
            // 单文件 O(F·(V+E))；索引建一次后每查 O(1)/O(log n)，内容与原扫描逐项等价（桶序=表序、去重口径不变）。
            struct AuxIndex {
                std::unordered_map<int, std::vector<std::string>> privNamesByEnc;
                std::map<std::pair<int, std::string>, int> introLocalByKey;  // (enc,name) -> 首个匹配变量下标
            };
            std::unordered_map<const ParsedFile*, AuxIndex> auxByPf;
            const AuxIndex& auxIndex() {
                const auto found = auxByPf.find(pf);
                if (found != auxByPf.end()) return found->second;
                AuxIndex idx;
                if (pf) {
                    std::unordered_map<int, std::unordered_set<std::string>> seenByEnc;
                    const auto addName = [&](int enc, const std::string& nm) {
                        if (nm.empty()) return;
                        if (seenByEnc[enc].insert(nm).second) idx.privNamesByEnc[enc].push_back(nm);
                    };
                    for (int vi = 0; vi < (int)pf->variables.size(); ++vi) {
                        const VarStmt& vs = pf->variables[(size_t)vi];
                        if (vs.binding == VarBinding::PrivateGlobal) {
                            addName(vs.enclosingFunc, vs.name);
                            addName(vs.enclosingFunc, vs.cellName);
                        }
                        if (vs.slot >= 0 && isLocalish(vs.binding))
                            idx.introLocalByKey.emplace(std::make_pair(vs.enclosingFunc, vs.name), vi);
                    }
                    for (const Expr& e : pf->exprs)
                        if (e.bindKind == VarBinding::PrivateGlobal) {
                            addName(e.encFunc, e.bindCellName);
                            if (!e.parts.empty()) addName(e.encFunc, e.parts.back());
                        }
                }
                return auxByPf.emplace(pf, std::move(idx)).first->second;
            }

            const std::string& symOf(int fid, int fi) {
                const long long key = ((long long)fid << 32) | (unsigned int)(fi + 1);
                const auto it = symCache.find(key);
                if (it != symCache.end()) return it->second;
                return symCache.emplace(key, functionSymbol(*sys, fid, fi)).first->second;
            }
            std::string fresh() { return "%t" + std::to_string(counter++); }
            std::string freshLabel() { return "L" + std::to_string(labelCtr++); }
            void line(const std::string& s) { ir += "  " + s + "\n"; }
            void block(const std::string& name) { curBlock = name; ir += name + ":\n"; }
            void br(const std::string& target) { line("br label %" + target); }
            void brIf(const std::string& cond, const std::string& t, const std::string& f) {
                line("br i1 " + cond + ", label %" + t + ", label %" + f);
            }
            std::string slotAt(int slot) const {
                if (slot >= 0 && slot < (int)slotPtr.size() && !slotPtr[(size_t)slot].empty())
                    return slotPtr[(size_t)slot];
                scrUsed = true;
                return "%scr";
            }
            void finishScr() {
                if (!scrUsed) return;
                scrUsed = false;
                ir.insert(scrPos, "  %scr = alloca %rp.Value\n  store %rp.Value zeroinitializer, ptr %scr\n");
            }

            // ---- 原生值辅助（静态单类型：只有值本身；并集才物化 %rp.Value）----
            static TypeParseInfo parseTypeLite(const std::string& rawIn) {
                TypeParseInfo ti;
                std::string s2 = rawIn;
                if (s2 == "int") s2 = "int-64";
                if (s2 == "float" || s2 == "double") s2 = "float-64";
                if (s2 == "none") { ti.cat = "none"; return ti; }
                if (s2 == "bool") { ti.cat = "bool"; return ti; }
                if (s2 == "string") { ti.cat = "string"; return ti; }
                if (s2 == "bytes") { ti.cat = "bytes"; return ti; }
                if (s2 == "tuple") { ti.cat = "tuple"; return ti; }
                std::string t = s2;
                if (t.rfind("hex-", 0) == 0) t.erase(0, 4);
                else if (t.rfind("binary-", 0) == 0) t.erase(0, 7);
                else if (t.rfind("base-", 0) == 0) {
                    const size_t d = t.find('-', 5);
                    if (d != std::string::npos) t.erase(0, d + 1);
                }
                const auto eat = [&](const char* w) {
                    const size_t n = std::string(w).size();
                    if (t.rfind(w, 0) == 0) { t.erase(0, n); return true; }
                    return false;
                };
                if (eat("bigint")) { ti.cat = "int"; ti.big = true; }
                else if (eat("bigfloat")) { ti.cat = "float"; ti.big = true; }
                else if (eat("int")) ti.cat = "int";
                else if (eat("float")) ti.cat = "float";
                else return ti;
                if (!t.empty() && t[0] == '-') {
                    const std::string num = t.substr(1);
                    if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                        ti.bits = std::atoi(num.c_str());
                }
                return ti;
            }
            static std::string normalizeTypeName(const std::string& name) {
                if (name == "int") return "int-64";
                if (name == "float" || name == "double") return "float-64";
                return name;
            }
            static int tyBits(const std::string& ty) {
                if (ty == "i1") return 1;
                if (ty == "i8") return 8;
                if (ty == "i32" || ty == "float") return 32;
                if (ty == "i64" || ty == "double") return 64;
                if (ty == "i128") return 128;
                if (ty == "half") return 16;
                return 0;
            }
            static bool isFloatTyStr(const std::string& ty) { return ty == "double" || ty == "float" || ty == "half"; }
            static std::string llvmTyForType(const std::string& name, const TupleShape& shape) {
                const TypeParseInfo ti = parseTypeLite(name);
                if (ti.cat == "none") return "i8";
                if (ti.cat == "bool") return "i1";
                if (ti.cat == "string") return "%rp.Str";
                if (ti.cat == "bytes") return "%rp.Bytes";
                if (ti.cat == "tuple") return shape.empty() ? "%rp.Value" : shape.llvmTy;
                if (ti.cat == "int") return ti.bits <= 32 ? "i32" : ti.bits <= 64 ? "i64" : "i128";
                if (ti.cat == "float") return ti.bits == 32 && !ti.big ? "float" : "double";
                return "%rp.Value";
            }
            static CellKind kindForType(const std::string& name) {
                const TypeParseInfo ti = parseTypeLite(name);
                if (ti.cat == "none") return CellKind::None;
                if (ti.cat == "bool") return CellKind::Bool;
                if (ti.cat == "string") return CellKind::Str;
                if (ti.cat == "bytes") return CellKind::Bytes;
                if (ti.cat == "tuple") return CellKind::Tuple;
                if (ti.cat == "int") return ti.bits <= 32 ? CellKind::I32 : ti.bits <= 64 ? CellKind::I64 : CellKind::I128;
                if (ti.cat == "float") return ti.bits == 32 && !ti.big ? CellKind::F32 : CellKind::F64;
                return CellKind::Dyn;
            }
            static bool representableType(const std::string& name) {
                return parseTypeLite(name).cat != "other";
            }
            static TupleShape shapeFromElemTypes(const std::vector<std::string>& elemTypes, bool& ok) {
                TupleShape sh;
                ok = !elemTypes.empty() && elemTypes.size() <= 64;
                if (!ok) return sh;
                sh.elemTypes = elemTypes;
                std::string ty = "{ ";
                for (size_t i = 0; i < elemTypes.size(); ++i) {
                    const TypeParseInfo ti = parseTypeLite(elemTypes[i]);
                    if (ti.cat == "tuple" || ti.cat == "other") { ok = false; return TupleShape{}; }
                    const std::string et = llvmTyForType(elemTypes[i], TupleShape{});
                    sh.elemTys.push_back(et);
                    if (i) ty += ", ";
                    ty += et;
                }
                ty += " }";
                sh.llvmTy = ty;
                return sh;
            }
            CellInfo infoForType(const std::string& nameIn) {
                CellInfo info;
                const std::string name = normalizeTypeName(nameIn);
                const TypeParseInfo ti = parseTypeLite(name);
                if (ti.cat == "other" || ti.cat == "tuple") return info;
                info.kind = kindForType(name);
                info.typeName = name;
                return info;
            }
            CellInfo tupleInfo(const TupleShape& sh) {
                CellInfo info;
                if (sh.empty()) return info;
                info.kind = CellKind::Tuple;
                info.typeName = "tuple";
                info.shape = sh;
                return info;
            }
            std::string tyForInfo(const CellInfo& info) {
                if (info.kind == CellKind::Dyn) return "%rp.Value";
                if (info.kind == CellKind::Tuple) return info.shape.llvmTy;
                if (info.kind == CellKind::Str && info.inlineLen >= 0)
                    return "[" + std::to_string(info.inlineLen) + " x i8]";
                if (info.kind == CellKind::UnionCompact)
                    return "[" + std::to_string(info.inlineLen + 1) + " x i8]";  // payload + 尾随 1B tag
                return llvmTyForType(info.typeName, TupleShape{});
            }
            std::string zeroTextForInfo(const CellInfo& info) {
                switch (info.kind) {
                    case CellKind::None: return "0";
                    case CellKind::Bool: return "false";
                    case CellKind::I32: case CellKind::I64: case CellKind::I128: return "0";
                    case CellKind::F32: case CellKind::F64: return "0.000000e+00";
                    case CellKind::Str: return info.inlineLen >= 0 ? "zeroinitializer" : "{ ptr null }";
                    case CellKind::Bytes: return "{ ptr null, i64 0, i64 0, i64 0 }";
                    default: return "zeroinitializer";
                }
            }
            TVal makeDynT(const std::string& v) {
                TVal t; t.kind = CellKind::Dyn; t.ty = "%rp.Value"; t.v = v; return t;
            }
            TVal makeNativeT(const CellInfo& info, const std::string& v, int aux = -1) {
                TVal t; t.kind = info.kind; t.typeName = info.typeName; t.ty = tyForInfo(info); t.v = v; t.shape = info.shape; t.aux = aux; return t;
            }
            TVal makeNoneT() { return makeNativeT(infoForType("none"), "0", 0); }
            TVal makeBoolT(const std::string& v) { return makeNativeT(infoForType("bool"), v); }
            std::string extractField(const std::string& ty, const std::string& v, int idx) {
                const std::string t = fresh();
                line(t + " = extractvalue " + ty + " " + v + ", " + std::to_string(idx));
                return t;
            }
            std::string dynField(const std::string& d, int idx) { return extractField("%rp.Value", d, idx); }
            std::string dynI128Of(const std::string& d) {
                const std::string lo = dynField(d, 1), hi = dynField(d, 2);
                const std::string hx = fresh(), hs = fresh(), lx = fresh(), r = fresh();
                line(hx + " = zext i64 " + hi + " to i128");
                line(hs + " = shl i128 " + hx + ", 64");
                line(lx + " = zext i64 " + lo + " to i128");
                line(r + " = or i128 " + hs + ", " + lx);
                return r;
            }
            std::string castIntTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
                if (fromTy == toTy) return v;
                const std::string t = fresh();
                if (tyBits(toTy) > tyBits(fromTy)) line(t + " = sext " + fromTy + " " + v + " to " + toTy);
                else line(t + " = trunc " + fromTy + " " + v + " to " + toTy);
                return t;
            }
            std::string castFloatTo(const std::string& v, const std::string& fromTy, const std::string& toTy) {
                if (fromTy == toTy) return v;
                const std::string t = fresh();
                if (tyBits(toTy) > tyBits(fromTy)) line(t + " = fpext " + fromTy + " " + v + " to " + toTy);
                else line(t + " = fptrunc " + fromTy + " " + v + " to " + toTy);
                return t;
            }
            TVal makeStrFromParts(const std::string& p, const std::string& lenVal, int aux) {
                const std::string t0 = fresh();
                line(t0 + " = insertvalue %rp.Str zeroinitializer, ptr " + p + ", 0");
                TVal t = makeNativeT(infoForType("string"), t0, aux);
                t.lenVal = lenVal;
                return t;
            }
            // 表达式编译期已知字符串长度（ExprCheck 注解），-1 = 未知
            long long exprStrLen(int idx) const {
                if (!pf || idx < 0 || idx >= (int)pf->exprs.size()) return -1;
                const long long L = pf->exprs[(size_t)idx].strLen;
                if (L >= 0) return L;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bytes)
                    return (long long)e.textValue.size();
                return -1;
            }
            // lenVal 文本是否为非负整数常量（编译期长度）
            static bool parseConstLen(const std::string& t, long long& out) {
                if (t.empty() || t.find_first_not_of("0123456789") != std::string::npos) return false;
                try { out = std::stoll(t); } catch (...) { return false; }
                return true;
            }
            int provOf(const std::string& ptr) const {
                const auto it = cellProv.find(ptr);
                return it == cellProv.end() ? -1 : it->second;
            }
            // 格长度事实：运行期长度文本为常量优先，其次表达式编译期注解，最后失效
            void setCellLen(const std::string& ptr, const std::string& lenText, int valExpr) {
                long long cl = -1;
                if (parseConstLen(lenText, cl)) { cellLen[ptr] = cl; return; }
                if (valExpr >= 0) {
                    const long long L = exprStrLen(valExpr);
                    if (L >= 0) { cellLen[ptr] = L; return; }
                }
                cellLen.erase(ptr);
            }
            struct CellFacts {
                std::unordered_map<std::string, int> prov;
                std::unordered_map<std::string, long long> len;
            };
            CellFacts snapFacts() const { return CellFacts{cellProv, cellLen}; }
            void restoreFacts(const CellFacts& f) {
                cellProv = f.prov;
                cellLen = f.len;
            }
            static void mergeFactMaps(auto& a, const auto& b) {
                for (auto it = a.begin(); it != a.end();) {
                    const auto jt = b.find(it->first);
                    if (jt == b.end() || jt->second != it->second) it = a.erase(it);
                    else ++it;
                }
            }
            // 分支汇合：两侧一致才保留（与编译期长度的汇合纪律一致）
            CellFacts mergeFacts(CellFacts a, const CellFacts& b) {
                mergeFactMaps(a.prov, b.prov);
                mergeFactMaps(a.len, b.len);
                return a;
            }
            TVal makeBytesFromParts(const std::string& p, const std::string& off, const std::string& len, const std::string& ownText, int aux) {
                const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
                line(t0 + " = insertvalue %rp.Bytes zeroinitializer, ptr " + p + ", 0");
                line(t1 + " = insertvalue %rp.Bytes " + t0 + ", i64 " + off + ", 1");
                line(t2 + " = insertvalue %rp.Bytes " + t1 + ", i64 " + len + ", 2");
                line(t3 + " = insertvalue %rp.Bytes " + t2 + ", i64 " + ownText + ", 3");
                return makeNativeT(infoForType("bytes"), t3, aux);
            }
            TVal tupleElemTVal(const TVal& t, const TupleShape& sh, size_t i) {
                const std::string ev = extractField(t.ty, t.v, (int)i);
                TVal r = makeNativeT(infoForType(sh.elemTypes[i]), ev);
                const auto it = tupleElemFacts.find(t.v);
                if (it != tupleElemFacts.end() && i < it->second.size()) {
                    r.aux = it->second[i].first;
                    r.lenVal = it->second[i].second;
                }
                return r;
            }
            TVal buildTupleT(const std::vector<TVal>& elems, const TupleShape& sh) {
                std::string cur = "zeroinitializer";
                for (size_t i = 0; i < elems.size(); ++i) {
                    const std::string nt = fresh();
                    line(nt + " = insertvalue " + sh.llvmTy + " " + cur + ", " + sh.elemTys[i] + " " + elems[i].v + ", " + std::to_string(i));
                    cur = nt;
                }
                {
                    std::vector<std::pair<int, std::string>> facts;
                    for (const TVal& el : elems) facts.emplace_back(el.aux, el.lenVal);
                    tupleElemFacts[cur] = std::move(facts);
                }
                return makeNativeT(tupleInfo(sh), cur);
            }
            void nativeStrIncrefPtr(const std::string& p) {
                const std::string hp = fresh(), cnt = fresh(), nn = fresh();
                line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
                line(cnt + " = load i64, ptr " + hp);
                line(nn + " = add i64 " + cnt + ", 1");
                line("store i64 " + nn + ", ptr " + hp);
            }
            void nativeStrDecrefPtrVal(const std::string& p) {
                const std::string hp = fresh(), cnt = fresh(), nn = fresh(), is0 = fresh();
                const std::string Lfree = freshLabel(), Ldone = freshLabel();
                line(hp + " = getelementptr inbounds i8, ptr " + p + ", i64 -8");
                line(cnt + " = load i64, ptr " + hp);
                line(nn + " = sub i64 " + cnt + ", 1");
                line("store i64 " + nn + ", ptr " + hp);
                line(is0 + " = icmp eq i64 " + nn + ", 0");
                brIf(is0, Lfree, Ldone);
                block(Lfree);
                line("call void @free(ptr " + hp + ")");
                br(Ldone);
                block(Ldone);
            }
            void nativeStrIncrefPtrChecked(const std::string& p) {
                const std::string nz = fresh();
                line(nz + " = icmp ne ptr " + p + ", null");
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                brIf(nz, Ldo, Ldone);
                block(Ldo);
                nativeStrIncrefPtr(p);
                br(Ldone);
                block(Ldone);
            }
            void nativeStrDecrefPtrValChecked(const std::string& p) {
                const std::string nz = fresh();
                line(nz + " = icmp ne ptr " + p + ", null");
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                brIf(nz, Ldo, Ldone);
                block(Ldo);
                nativeStrDecrefPtrVal(p);
                br(Ldone);
                block(Ldone);
            }
            // 覆写原生字符串格：仅当格事实为堆所有权（1）才递减旧值；未知事实漏放不误放
            void nativeStrDecrefOld(const std::string& ptr) {
                if (provOf(ptr) != 1) return;
                const TVal old = loadTyped(ptr, infoForType("string"));
                const std::string p = extractField("%rp.Str", old.v, 0);
                nativeStrDecrefPtrValChecked(p);
            }
            void freeOldBytes(const std::string& ptr) {
                const TVal old = loadTyped(ptr, infoForType("bytes"));
                const std::string own = extractField("%rp.Bytes", old.v, 3);
                const std::string c1 = fresh();
                line(c1 + " = icmp eq i64 " + own + ", 1");
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                brIf(c1, Ldo, Ldone);
                block(Ldo);
                const std::string p = extractField("%rp.Bytes", old.v, 0);
                line("call void @free(ptr " + p + ")");
                br(Ldone);
                block(Ldone);
            }
            TVal copyBytesNative(const TVal& t) {
                const std::string p = extractField("%rp.Bytes", t.v, 0);
                const std::string off = extractField("%rp.Bytes", t.v, 1);
                const std::string len = extractField("%rp.Bytes", t.v, 2);
                const std::string nb = fresh();
                line(nb + " = call ptr @malloc(i64 " + len + ")");
                const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
                line(nz + " = icmp ne i64 " + len + ", 0");
                brIf(nz, Lmv, Lend);
                block(Lmv);
                line("call ptr @memcpy(ptr " + nb + ", ptr " + p + ", i64 " + len + ")");
                br(Lend);
                block(Lend);
                TVal r = makeBytesFromParts(nb, off, len, "1", 1);
                freshTypedBytes.insert(r.v);
                return r;
            }
            TVal heapCopyStringNative(const TVal& t) {
                const std::string p = extractField("%rp.Str", t.v, 0);
                const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
                const std::string sz = fresh(), base = fresh(), bufp = fresh();
                line(sz + " = add i64 " + len + ", 8");
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
                line(nz + " = icmp ne i64 " + len + ", 0");
                brIf(nz, Lmv, Lend);
                block(Lmv);
                line("call ptr @memcpy(ptr " + bufp + ", ptr " + p + ", i64 " + len + ")");
                br(Lend);
                block(Lend);
                TVal r = makeStrFromParts(bufp, len, 1);
                freshTypedStr.insert(r.v);
                return r;
            }
            TVal escapeCopyNative(TVal t) {
                if (t.isDyn()) return t;
                if (t.kind == CellKind::Str) {
                    // 所有权类静态已知（格事实/构造点登记）：堆所有权增引用直存，静态字面量借用直存，
                    // 其余（自有存储 2 / 参数借入 3 / 未知 -1）一律转堆副本（须 lenVal 可得：
                    // 注解/格事实/Dyn 字段5 由调用方填充）。
                    if (t.aux == 1) {
                        if (!freshTypedStr.count(t.v)) nativeStrIncrefPtrChecked(extractField("%rp.Str", t.v, 0));
                        return t;
                    }
                    if (t.aux == 0) return t;
                    return heapCopyStringNative(t);
                }
                if (t.kind == CellKind::Bytes) {
                    if (freshTypedBytes.count(t.v)) return t;
                    return copyBytesNative(t);
                }
                if (t.kind == CellKind::Tuple) {
                    std::vector<TVal> elems;
                    for (size_t i = 0; i < t.shape.elemTypes.size(); ++i)
                        elems.push_back(escapeCopyNative(tupleElemTVal(t, t.shape, i)));
                    return buildTupleT(elems, t.shape);
                }
                return t;
            }
            std::string packToDyn(const TVal& tIn, bool escape) {
                TVal t = tIn;
                if (t.isDyn()) return t.v;
                if (escape) t = escapeCopyNative(t);
                switch (t.kind) {
                    case CellKind::None: return "zeroinitializer";
                    case CellKind::Bool: {
                        if (t.v == "true") return tagConst(2);
                        if (t.v == "false") return tagConst(1);
                        const std::string tg = fresh(), v1 = fresh();
                        line(tg + " = select i1 " + t.v + ", i64 2, i64 1");
                        line(v1 + " = insertvalue %rp.Value zeroinitializer, i64 " + tg + ", 0");
                        return v1;
                    }
                    case CellKind::I32: {
                        const std::string x = castIntTo(t.v, "i32", "i64");
                        return packInt64(x);
                    }
                    case CellKind::I64: return packInt64(t.v);
                    case CellKind::I128: return packInt128(t.v);
                    case CellKind::F32: case CellKind::F64: {
                        std::string d = t.v;
                        if (t.ty == "float") {
                            d = fresh();
                            line(d + " = fpext float " + t.v + " to double");
                        }
                        const std::string t0 = fresh(), t1 = fresh();
                        line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 4, 0");
                        line(t1 + " = insertvalue %rp.Value " + t0 + ", double " + d + ", 3");
                        floatDblOf[t1] = d;
                        return t1;
                    }
                    case CellKind::Str: {
                        const std::string p = extractField("%rp.Str", t.v, 0);
                        const std::string len = t.lenVal.empty() ? "0" : t.lenVal;
                        const std::string k = t.aux == 1 ? "1" : t.aux == 2 ? "2" : "0";
                        const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
                        line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                        line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + k + ", 2");
                        line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + p + ", 4");
                        line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
                        if (freshTypedStr.count(t.v)) freshStr.insert(t3);
                        return t3;
                    }
                    case CellKind::Bytes: {
                        const std::string p = extractField("%rp.Bytes", t.v, 0);
                        const std::string off = extractField("%rp.Bytes", t.v, 1);
                        const std::string len = extractField("%rp.Bytes", t.v, 2);
                        const std::string t0 = fresh(), t1 = fresh(), t3 = fresh();
                        std::string t2;
                        line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 6, 0");
                        line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + off + ", 1");
                        t2 = fresh();
                        line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + p + ", 4");
                        line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
                        if (freshTypedBytes.count(t.v)) freshStr.insert(t3);
                        return t3;
                    }
                    case CellKind::Tuple: {
                        const size_t n = t.shape.elemTypes.size();
                        const std::string arr = fresh();
                        line(arr + " = alloca [" + std::to_string(n ? n : 1) + " x %rp.Value]");
                        for (size_t i = 0; i < n; ++i) {
                            TVal ev = tupleElemTVal(t, t.shape, i);
                            const std::string ed = packToDyn(ev, escape);
                            const std::string ep = fresh();
                            line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(i));
                            line("store %rp.Value " + ed + ", ptr " + ep);
                        }
                        return callRt("pack", "ptr " + arr + ", i64 " + std::to_string(n));
                    }
                    default: return "zeroinitializer";
                }
            }
            TVal fromDynToInfo(const TVal& t, const CellInfo& info) {
                if (!t.isDyn()) return convertNativeToInfo(t, info);
                if (info.kind == CellKind::Dyn) return t;
                const std::string d = t.v;
                const std::string ty = tyForInfo(info);
                switch (info.kind) {
                    case CellKind::None: return makeNativeT(info, "0", 0);
                    case CellKind::Bool: {
                        const std::string tg = dynField(d, 0), c = fresh();
                        line(c + " = icmp eq i64 " + tg + ", 2");
                        return makeNativeT(info, c);
                    }
                    case CellKind::I32: case CellKind::I64: case CellKind::I128: {
                        const std::string v128 = dynI128Of(d);
                        return makeNativeT(info, castIntTo(v128, "i128", ty));
                    }
                    case CellKind::F32: case CellKind::F64: {
                        const std::string dv = dynField(d, 3);
                        if (ty == "float") {
                            const std::string f = fresh();
                            line(f + " = fptrunc double " + dv + " to float");
                            return makeNativeT(info, f);
                        }
                        return makeNativeT(info, dv);
                    }
                    case CellKind::Str: {
                        const std::string p = dynField(d, 4), len = dynField(d, 5);
                        return makeStrFromParts(p, len, -1);
                    }
                    case CellKind::Bytes: {
                        const std::string p = dynField(d, 4), off = dynField(d, 1), len = dynField(d, 5);
                        return makeBytesFromParts(p, off, len, "0", 0);
                    }
                    case CellKind::Tuple: {
                        const std::string p = dynField(d, 4);
                        std::string cur = "zeroinitializer";
                        std::vector<std::pair<int, std::string>> facts;
                        for (size_t i = 0; i < info.shape.elemTypes.size(); ++i) {
                            const std::string ep = fresh(), ev = fresh();
                            line(ep + " = getelementptr inbounds %rp.Value, ptr " + p + ", i64 " + std::to_string(i));
                            line(ev + " = load %rp.Value, ptr " + ep);
                            TVal et = fromDynToInfo(makeDynT(ev), infoForType(info.shape.elemTypes[i]));
                            facts.emplace_back(et.aux, et.lenVal);
                            const std::string nt = fresh();
                            line(nt + " = insertvalue " + info.shape.llvmTy + " " + cur + ", " + et.ty + " " + et.v + ", " + std::to_string(i));
                            cur = nt;
                        }
                        if (!facts.empty()) tupleElemFacts[cur] = std::move(facts);
                        return makeNativeT(info, cur);
                    }
                    default: return t;
                }
            }
            TVal convertNativeToInfo(const TVal& t, const CellInfo& info) {
                if (info.kind == CellKind::Dyn) return makeDynT(packToDyn(t, false));
                if (t.isDyn()) return fromDynToInfo(t, info);
                const std::string ty = tyForInfo(info);
                const TypeParseInfo tc = parseTypeLite(t.typeName), tg = parseTypeLite(info.typeName);
                if (t.ty == ty && tc.cat == tg.cat) {
                    TVal r = makeNativeT(info, t.v, t.aux);
                    r.lenVal = t.lenVal;
                    return r;
                }
                if (tg.cat == "int") {
                    if (tc.cat == "int") return makeNativeT(info, castIntTo(t.v, t.ty, ty), t.aux);
                    if (tc.cat == "float") {
                        const std::string x = fresh();
                        line(x + " = fptosi " + t.ty + " " + t.v + " to i128");
                        return makeNativeT(info, castIntTo(x, "i128", ty));
                    }
                    if (tc.cat == "bool") {
                        const std::string x = fresh();
                        line(x + " = zext i1 " + t.v + " to " + ty);
                        return makeNativeT(info, x);
                    }
                    if (tc.cat == "none") return makeNativeT(info, "0");
                }
                if (tg.cat == "float") {
                    if (tc.cat == "int") {
                        const std::string x = fresh();
                        line(x + " = sitofp " + t.ty + " " + t.v + " to " + ty);
                        return makeNativeT(info, x);
                    }
                    if (tc.cat == "float") return makeNativeT(info, castFloatTo(t.v, t.ty, ty));
                    if (tc.cat == "bool") {
                        const std::string x = fresh(), y = fresh();
                        line(x + " = zext i1 " + t.v + " to i64");
                        line(y + " = sitofp i64 " + x + " to " + ty);
                        return makeNativeT(info, y);
                    }
                    if (tc.cat == "none") return makeNativeT(info, zeroTextForInfo(info));
                }
                if (tg.cat == "bool") {
                    if (tc.cat == "int") {
                        const std::string x = fresh();
                        line(x + " = icmp ne " + t.ty + " " + t.v + ", 0");
                        return makeNativeT(info, x);
                    }
                    if (tc.cat == "float") {
                        const std::string x = fresh();
                        line(x + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                        return makeNativeT(info, x);
                    }
                    if (tc.cat == "none") return makeNativeT(info, "false");
                }
                if (tg.cat == "none") return makeNativeT(info, "0", 0);
                return fromDynToInfo(makeDynT(packToDyn(t, false)), info);
            }
            std::optional<TVal> nativeView(const TVal& t, int exprIdx) {
                if (!t.isDyn()) return t;
                if (exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                    const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                    if (ts.size() == 1 && ts[0] != "tuple") {
                        CellInfo info = infoForType(ts[0]);
                        if (info.native()) return fromDynToInfo(t, info);
                    }
                }
                return std::nullopt;
            }
            std::string typedInt64Val(const TVal& t, int exprIdx) {
                if (auto v = nativeView(t, exprIdx)) {
                    if (parseTypeLite(v->typeName).cat == "int")
                        return castIntTo(v->v, v->ty, "i64");
                    if (v->kind == CellKind::Bool) {
                        const std::string x = fresh();
                        line(x + " = zext i1 " + v->v + " to i64");
                        return x;
                    }
                    if (v->kind == CellKind::None) return "0";
                }
                return "";
            }
            bool strFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& len, std::string& knd) {
                if (!t.isDyn() && t.kind == CellKind::Str) {
                    p = extractField("%rp.Str", t.v, 0);
                    len = t.lenVal;
                    if (len.empty() && exprIdx >= 0) {
                        const long long L = exprStrLen(exprIdx);
                        if (L >= 0) len = std::to_string(L);
                    }
                    knd = "";
                    return true;
                }
                if (t.isDyn() && exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                    const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                    if (ts.size() == 1 && ts[0] == "string") {
                        p = dynField(t.v, 4); len = dynField(t.v, 5); knd = dynField(t.v, 2);
                        return true;
                    }
                }
                return false;
            }
            bool bytesFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& off, std::string& len) {
                if (!t.isDyn() && t.kind == CellKind::Bytes) {
                    p = extractField("%rp.Bytes", t.v, 0);
                    off = extractField("%rp.Bytes", t.v, 1);
                    len = extractField("%rp.Bytes", t.v, 2);
                    return true;
                }
                if (t.isDyn() && exprIdx >= 0 && pf && exprIdx < (int)pf->exprs.size()) {
                    const std::vector<std::string>& ts = pf->exprs[(size_t)exprIdx].typeSet;
                    if (ts.size() == 1 && ts[0] == "bytes") {
                        p = dynField(t.v, 4); off = dynField(t.v, 1); len = dynField(t.v, 5);
                        return true;
                    }
                }
                return false;
            }
            // 内联格无长度事实时的有界扫描：自字节 0 起至多 max 字节找 \0（内容较短时其后均为零填充；
            // 内容 == 格宽时以格宽为界停），结果即实际内容长度。合法读取点通常有编译期长度事实，
            // 扫描只是事实缺失时的兜底（len() 本身在未知长度点已被编译层拒绝，不走到这里）。
            std::string inlineScanLen(const std::string& base, long long maxv) {
                const std::string pred0 = curBlock;
                const std::string Lscan = freshLabel(), Lbody = freshLabel(), Ldone = freshLabel();
                line("br label %" + Lscan);
                block(Lscan);
                const std::string i = fresh(), inext = fresh();
                line(i + " = phi i64 [ 0, %" + pred0 + " ], [ " + inext + ", %" + Lbody + " ]");
                const std::string bp = fresh();
                line(bp + " = getelementptr inbounds i8, ptr " + base + ", i64 " + i);
                const std::string b = fresh();
                line(b + " = load i8, ptr " + bp);
                const std::string isz = fresh();
                line(isz + " = icmp eq i8 " + b + ", 0");
                const std::string atmax = fresh();
                line(atmax + " = icmp uge i64 " + i + ", " + std::to_string(maxv));
                const std::string either = fresh();
                line(either + " = or i1 " + isz + ", " + atmax);
                brIf(either, Ldone, Lbody);
                block(Lbody);
                line(inext + " = add i64 " + i + ", 1");
                line("br label %" + Lscan);
                block(Ldone);
                const std::string r = fresh();
                line(r + " = phi i64 [ " + i + ", %" + Lscan + " ]");
                return r;
            }
            TVal loadTyped(const std::string& ptr, const CellInfo& info) {
                const std::string ty = tyForInfo(info);
                const std::string t = fresh();
                if (!(info.kind == CellKind::Str && info.inlineLen >= 0) && info.kind != CellKind::UnionCompact)
                    line(t + " = load " + ty + ", ptr " + ptr);
                if (info.kind == CellKind::Str && info.inlineLen >= 0) {
                    const std::string nn = std::to_string(info.inlineLen);
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                    const std::string ins = fresh();
                    line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                    TVal r; r.kind = CellKind::Str; r.typeName = "string"; r.ty = "%rp.Str";
                    r.v = ins; r.aux = 2;
                    const auto lit2 = cellLen.find(ptr);
                    r.lenVal = lit2 != cellLen.end() ? std::to_string(lit2->second) : inlineScanLen(gp, info.inlineLen);
                    return r;
                }
                if (info.kind == CellKind::UnionCompact) {
                    // 紧凑并集格读：tag 尾随于 payload 之后，按成员码拼 %rp.Value（存储只有 payload+1B）
                    const long long payload = info.inlineLen;
                    bool hasInt = false, hasFloat = false, hasStr = false;
                    { std::string rest = info.unionTypes;
                      while (!rest.empty()) {
                          const size_t cp = rest.find(',');
                          const std::string m = cp == std::string::npos ? rest : rest.substr(0, cp);
                          if (m == "string") hasStr = true;
                          else if (m == "none") {}
                          else { const TypeParseInfo tp = parseTypeLite(m); if (tp.cat == "int") hasInt = true; else if (tp.cat == "float") hasFloat = true; }
                          if (cp == std::string::npos) break;
                          rest = rest.substr(cp + 1);
                      } }
                    const std::string tgp = fresh();
                    line(tgp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + std::to_string(payload));
                    const std::string tagb = fresh();
                    line(tagb + " = load i8, ptr " + tgp);
                    const std::string tag = fresh();
                    line(tag + " = zext i8 " + tagb + " to i64");
                    const std::string pay = fresh();
                    line(pay + " = load i64, ptr " + ptr);
                    const auto isCode = [&](int code) {
                        const std::string c = fresh();
                        line(c + " = icmp eq i64 " + tag + ", " + std::to_string(code));
                        return c;
                    };
                    std::string kindVal = "0";
                    std::string f1 = "0", f2 = "0", f3 = "0.000000e+00", f4 = "null", f5 = "0";
                    if (hasInt) {
                        const std::string ci = isCode(3);
                        const std::string kk = fresh();
                        line(kk + " = select i1 " + ci + ", i64 3, i64 " + kindVal);
                        kindVal = kk;
                        const std::string s1 = fresh();
                        line(s1 + " = select i1 " + ci + ", i64 " + pay + ", i64 0");
                        f1 = s1;
                        const std::string hi = fresh();
                        line(hi + " = ashr i64 " + pay + ", 63");
                        const std::string s2 = fresh();
                        line(s2 + " = select i1 " + ci + ", i64 " + hi + ", i64 0");
                        f2 = s2;
                    }
                    if (hasFloat) {
                        const std::string cf = isCode(4);
                        const std::string kk = fresh();
                        line(kk + " = select i1 " + cf + ", i64 4, i64 " + kindVal);
                        kindVal = kk;
                        const std::string db = fresh();
                        line(db + " = bitcast i64 " + pay + " to double");
                        const std::string s3 = fresh();
                        line(s3 + " = select i1 " + cf + ", double " + db + ", double 0.000000e+00");
                        f3 = s3;
                    }
                    if (hasStr) {
                        const std::string cs = isCode(5);
                        const std::string kk = fresh();
                        line(kk + " = select i1 " + cs + ", i64 5, i64 " + kindVal);
                        kindVal = kk;
                        const std::string gp = fresh();
                        line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                        const auto lit3 = cellLen.find(ptr);
                        const std::string slen = lit3 != cellLen.end() ? std::to_string(lit3->second) : inlineScanLen(gp, payload);
                        const std::string s4 = fresh();
                        line(s4 + " = select i1 " + cs + ", ptr " + gp + ", ptr null");
                        f4 = s4;
                        const std::string s5 = fresh();
                        line(s5 + " = select i1 " + cs + ", i64 " + slen + ", i64 0");
                        f5 = s5;
                    }
                    std::string v = "zeroinitializer";
                    const std::pair<int, std::string> fields[6] = {{0, "i64 " + kindVal}, {1, "i64 " + f1}, {2, "i64 " + f2}, {3, "double " + f3}, {4, "ptr " + f4}, {5, "i64 " + f5}};
                    for (const auto& fd : fields) {
                        const std::string ins = fresh();
                        line(ins + " = insertvalue %rp.Value " + v + ", " + fd.second + ", " + std::to_string(fd.first));
                        v = ins;
                    }
                    if (hasInt) intPairOf[v] = {f1, f2};
                    return makeDynT(v);
                }
                if (info.kind == CellKind::Str) {
                    TVal r = makeNativeT(info, t, provOf(ptr));
                    const auto lit = cellLen.find(ptr);
                    if (lit != cellLen.end()) r.lenVal = std::to_string(lit->second);
                    return r;
                }
                return makeNativeT(info, t);
            }
            CellInfo infoForPtr(const std::string& ptr) {
                CellInfo info;
                if (ptr.size() >= 3 && ptr[0] == '%' && (ptr[1] == 's' || ptr[1] == 'a')) {
                    bool digits = true;
                    for (size_t i = 2; i < ptr.size(); ++i) if (ptr[i] < '0' || ptr[i] > '9') digits = false;
                    if (digits) {
                        const int idx = std::stoi(ptr.substr(2));
                        if (idx >= 0 && idx < (int)curSlotInfo.size()) return curSlotInfo[(size_t)idx];
                    }
                    return info;
                }
                if (!ptr.empty() && ptr[0] == '@') {
                    std::string sym = ptr.substr(1);
                    const size_t kp = sym.rfind("$k");
                    if (kp != std::string::npos && kp + 2 < sym.size() &&
                        sym.find_first_not_of("0123456789", kp + 2) == std::string::npos)
                        sym = sym.substr(0, kp);
                    const auto it = cellInfoBySym.find(sym);
                    if (it != cellInfoBySym.end()) return it->second;
                }
                return info;
            }
            TVal copyForStoreNative(const TVal& t, const CellInfo& info) {
                if (info.kind == CellKind::Dyn) return t;
                TVal sv = convertNativeToInfo(t, info);
                if (info.kind == CellKind::Str) return escapeCopyNative(sv);
                if (info.kind == CellKind::Bytes) {
                    if (freshTypedBytes.count(sv.v)) return sv;
                    return copyBytesNative(sv);
                }
                if (info.kind == CellKind::Tuple) {
                    std::vector<TVal> elems;
                    for (size_t i = 0; i < info.shape.elemTypes.size(); ++i) {
                        TVal ev = tupleElemTVal(sv, info.shape, i);
                        elems.push_back(copyForStoreNative(ev, infoForType(info.shape.elemTypes[i])));
                    }
                    return buildTupleT(elems, info.shape);
                }
                return sv;
            }
            // 内容已知格直写：发常量存储 + 登记格事实，返回 %rp.Str 形态值（指针指向本格内容）
            TVal storeInlineText(const std::string& ptr, const CellInfo& info, const std::string& text) {
                const std::string nn = std::to_string(info.inlineLen);
                // 已知文本写入内联格：字面量去重存一份全局，memcpy 实际内容、其余补零到格宽
                if (text.empty()) {
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                } else {
                    const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
                    const std::string mc = fresh();
                    line(mc + " = call ptr @memcpy(ptr " + ptr + ", ptr @" + sym + ", i64 " +
                         std::to_string(text.size()) + ")");
                    if ((long long)text.size() < info.inlineLen) {
                        const std::string gp0 = fresh();
                        line(gp0 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " +
                             std::to_string(text.size()));
                        const std::string ms = fresh();
                        line(ms + " = call ptr @memset(ptr " + gp0 + ", i32 0, i64 " +
                             std::to_string(info.inlineLen - (long long)text.size()) + ")");
                    }
                }
                cellProv[ptr] = 2;
                setCellLen(ptr, std::to_string(text.size()), -1);
                const std::string gp = fresh();
                line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                const std::string ins = fresh();
                line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                rv.v = ins; rv.aux = 2; rv.lenVal = std::to_string(text.size());
                return rv;
            }
            TVal storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr = -1, bool borrow = false) {
                const std::string ty = tyForInfo(target);
                if (target.kind == CellKind::Dyn) {
                    if (val.isDyn()) {
                        storeTo(ptr, val.v, typeNeedsCopy(valExpr), valExpr);
                        return val;
                    }
                    TVal sv = val;
                    const bool freshB = freshTypedBytes.count(val.v) != 0;
                    if ((val.kind == CellKind::Bytes || val.kind == CellKind::Tuple) && !borrow && !freshB)
                        sv = escapeCopyNative(val);
                    const std::string dv = packToDyn(sv, false);
                    storeTo(ptr, dv, false, valExpr);
                    return makeDynT(dv);
                }
                if (target.kind == CellKind::UnionCompact) {
                    // 紧凑并集格写：payload 按成员形态写、尾随 tag 写成员码；字符串内容零填充至 payload（读端扫描定长依赖此约定）
                    const long long payload = target.inlineLen;
                    const std::string payS = std::to_string(payload);
                    const std::string tagp = fresh();
                    line(tagp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + payS);
                    cellLen.erase(ptr);
                    if (val.isDyn()) {
                        const std::string kd = dynField(val.v, 0);
                        const std::string isS = fresh();
                        line(isS + " = icmp eq i64 " + kd + ", 5");
                        const std::string tag8 = fresh();
                        line(tag8 + " = trunc i64 " + kd + " to i8");
                        const std::string Lstr = freshLabel(), Lnum = freshLabel(), Ljoin = freshLabel();
                        brIf(isS, Lstr, Lnum);
                        block(Lstr);
                        { const std::string sp = dynField(val.v, 4);
                          const std::string ln0 = dynField(val.v, 5);
                          const std::string over = fresh();
                          line(over + " = icmp ugt i64 " + ln0 + ", " + payS);
                          const std::string ln = fresh();
                          line(ln + " = select i1 " + over + ", i64 " + payS + ", i64 " + ln0);
                          const std::string dc = fresh();
                          line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + ln + ")");
                          const std::string rem = fresh();
                          line(rem + " = sub i64 " + payS + ", " + ln);
                          const std::string zp = fresh();
                          line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + ln);
                          const std::string mc = fresh();
                          line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
                        line("store i8 " + tag8 + ", ptr " + tagp);
                        br(Ljoin);
                        block(Lnum);
                        { const std::string f1 = dynField(val.v, 1);
                          const std::string f3d = dynField(val.v, 3);
                          const std::string isF = fresh();
                          line(isF + " = icmp eq i64 " + kd + ", 4");
                          const std::string fbits = fresh();
                          line(fbits + " = bitcast double " + f3d + " to i64");
                          const std::string payv = fresh();
                          line(payv + " = select i1 " + isF + ", i64 " + fbits + ", i64 " + f1);
                          line("store i64 " + payv + ", ptr " + ptr); }
                        line("store i8 " + tag8 + ", ptr " + tagp);
                        br(Ljoin);
                        block(Ljoin);
                        cellProv.erase(ptr);
                        return val;
                    }
                    if (val.kind == CellKind::Str) {
                        std::string text;
                        std::string alen;
                        TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str"; rv.aux = 2;
                        if (valExpr >= 0 && constStringOfExpr(valExpr, text) && (long long)text.size() <= payload) {
                            std::string padded = text;
                            if ((long long)padded.size() < payload) padded.append((size_t)(payload - (long long)padded.size()), '\0');
                            line("store " + llvmBytesConstant(padded) + ", ptr " + ptr);
                            alen = std::to_string(text.size());
                            setCellLen(ptr, alen, -1);
                        } else {
                            std::string sp = extractField("%rp.Str", val.v, 0);
                            alen = val.lenVal;
                            if (alen.empty() && valExpr >= 0) {
                                const long long L0 = exprStrLen(valExpr);
                                if (L0 >= 0) alen = std::to_string(L0);
                            }
                            if (alen.empty()) alen = payS;
                            long long cl = -1;
                            if (parseConstLen(alen, cl) && cl > payload) alen = payS;
                            { const std::string isNull = fresh();
                              line(isNull + " = icmp eq ptr " + sp + ", null");
                              const std::string spG = fresh();
                              line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                              sp = spG;
                              const std::string lenG = fresh();
                              line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                              const std::string over = fresh();
                              line(over + " = icmp ugt i64 " + lenG + ", " + payS);
                              const std::string lenC = fresh();
                              line(lenC + " = select i1 " + over + ", i64 " + payS + ", i64 " + lenG);
                              alen = lenC; }
                            const std::string dc = fresh();
                            line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + alen + ")");
                            if (parseConstLen(alen, cl)) {
                                if (cl < payload) {
                                    const std::string zp = fresh();
                                    line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                                    const std::string mc = fresh();
                                    line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + std::to_string(payload - cl) + ")");
                                }
                                setCellLen(ptr, alen, valExpr);
                            } else {
                                const std::string rem = fresh();
                                line(rem + " = sub i64 " + payS + ", " + alen);
                                const std::string zp = fresh();
                                line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                                const std::string mc = fresh();
                                line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")");
                            }
                        }
                        line("store i8 5, ptr " + tagp);
                        cellProv[ptr] = 2;
                        const std::string gp = fresh();
                        line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                        const std::string ins = fresh();
                        line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                        rv.v = ins; rv.lenVal = alen;
                        return rv;
                    }
                    if (val.kind == CellKind::None) {
                        const std::string mc = fresh();
                        line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + payS + ")");
                        line("store i8 0, ptr " + tagp);
                        cellProv.erase(ptr);
                        return val;
                    }
                    if (val.kind == CellKind::F64 || val.kind == CellKind::F32) {
                        std::string d = val.v;
                        if (val.ty == "float") {
                            d = fresh();
                            line(d + " = fpext float " + val.v + " to double");
                        }
                        const std::string bits = fresh();
                        line(bits + " = bitcast double " + d + " to i64");
                        line("store i64 " + bits + ", ptr " + ptr);
                        line("store i8 4, ptr " + tagp);
                        cellProv.erase(ptr);
                        return val;
                    }
                    if (val.kind == CellKind::I64 || val.kind == CellKind::I32 || val.kind == CellKind::I128) {
                        const std::string x = castIntTo(val.v, val.ty, "i64");
                        line("store i64 " + x + ", ptr " + ptr);
                        line("store i8 3, ptr " + tagp);
                        cellProv.erase(ptr);
                        return val;
                    }
                    // 其它成员形态兜底：装箱后走动态分派通道
                    return storeTyped(ptr, makeDynT(packToDyn(val, false)), target, valExpr, borrow);
                }
                TVal sv = convertNativeToInfo(val, target);
                if (target.kind == CellKind::Str) {
                    if (target.inlineLen >= 0) {
                        // 内容恒定已知格：按字节数直接写内容（分类器保证每次写入都是同长已知内容；
                        // 求值失败兜底按已知长度 memcpy，语义不变）
                        const std::string nn = std::to_string(target.inlineLen);
                        if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                            const std::string mc = fresh();
                            line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                            cellProv[ptr] = 2;
                            setCellLen(ptr, "0", -1);
                            const std::string gp = fresh();
                            line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                            const std::string ins = fresh();
                            line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                            TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                            rv.v = ins; rv.aux = 2; rv.lenVal = "0";
                            return rv;
                        }
                        std::string text;
                        std::string alen;
                        if (valExpr >= 0 && constStringOfExpr(valExpr, text) && (long long)text.size() <= target.inlineLen) {
                            return storeInlineText(ptr, target, text);
                        } else {
                            const std::string sp = extractField("%rp.Str", sv.v, 0);
                            alen = sv.lenVal;
                            { long long cl0 = -1;
                              if (!alen.empty() && !parseConstLen(alen, cl0)) {
                                  const long long L0 = valExpr >= 0 ? exprStrLen(valExpr) : -1;
                                  if (L0 >= 0) alen = std::to_string(L0);
                                  else if (valExpr < 0) alen = nn;  // 入口拷贝：分类器保证实参长 == 格宽，不信装箱字段
                              } }
                            if (alen.empty() && valExpr >= 0) {
                                const long long L0 = exprStrLen(valExpr);
                                if (L0 >= 0) alen = std::to_string(L0);
                            }
                            if (alen.empty()) alen = nn;
                            const std::string alenOrig = alen;
                            const std::string isNull = fresh();
                            line(isNull + " = icmp eq ptr " + sp + ", null");
                            const std::string lenG = fresh();
                            line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                            const std::string over = fresh();
                            line(over + " = icmp ugt i64 " + lenG + ", " + nn);
                            const std::string lenC = fresh();
                            line(lenC + " = select i1 " + over + ", i64 " + nn + ", i64 " + lenG);
                            const std::string spG = fresh();
                            line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                            const std::string dc = fresh();
                            line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + spG + ", i64 " + lenC + ")");
                            { const std::string rem = fresh();
                              line(rem + " = sub i64 " + nn + ", " + lenC);
                              const std::string zp2 = fresh();
                              line(zp2 + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + lenC);
                              const std::string mc = fresh();
                              line(mc + " = call ptr @memset(ptr " + zp2 + ", i32 0, i64 " + rem + ")"); }
                            alen = alenOrig;
                            long long clO = -1;
                            if (parseConstLen(alenOrig, clO) && clO > target.inlineLen) alen = nn;
                        }
                        cellProv[ptr] = 2;
                        setCellLen(ptr, alen, valExpr);
                        const std::string gp = fresh();
                        line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
                        const std::string ins = fresh();
                        line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                        TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str";
                        rv.v = ins; rv.aux = 2; rv.lenVal = alen;
                        return rv;
                    }
                    // 长度走编译期（sv.lenVal；空时用表达式注解补齐），所有权走格事实 cellProv：
                    // aux=2 自有存储拷贝（无 companion 时转堆副本兜底）、aux=1/0 直接存（堆增引用、
                    // 静态借用），aux=-1/3 按格事实/运行时 kind 字段分派（源格恒已知时编译期定案）。
                    const std::string p = extractField("%rp.Str", sv.v, 0);
                    std::string len = sv.lenVal;
                    if (len.empty() && valExpr >= 0) {
                        const long long L = exprStrLen(valExpr);
                        if (L >= 0) len = std::to_string(L);
                    }
                    if (len.empty()) len = "0";  // 末路兜底：len 执法已保证读出点编译期可知
                    sv.lenVal = len;
                    if (sv.aux == 2) {
                        Comp comp;
                        if (compOf(ptr, comp)) {
                            nativeStrDecrefOld(ptr);
                            std::string need = len;
                            if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                            const std::string buf = emitAcquireBuf(comp, need);
                            const std::string nz = fresh(), Lmv = freshLabel(), Lend = freshLabel();
                            line(nz + " = icmp ne i64 " + len + ", 0");
                            brIf(nz, Lmv, Lend);
                            block(Lmv);
                            line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                            br(Lend);
                            block(Lend);
                            if (target.nulTerm) {
                                const std::string zp = fresh();
                                line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                                line("store i8 0, ptr " + zp);
                            }
                            TVal nv = makeStrFromParts(buf, len, 2);
                            line("store %rp.Str " + nv.v + ", ptr " + ptr);
                            cellProv[ptr] = 2;
                            setCellLen(ptr, len, valExpr);
                            return nv;
                        }
                        TVal copiedAux2 = heapCopyStringNative(sv);
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + copiedAux2.v + ", ptr " + ptr);
                        cellProv[ptr] = 1;
                        setCellLen(ptr, len, valExpr);
                        return copiedAux2;
                    }
                    if (sv.aux == 1) {
                        if (!freshTypedStr.count(sv.v)) nativeStrIncrefPtrChecked(p);
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + sv.v + ", ptr " + ptr);
                        cellProv[ptr] = 1;
                        setCellLen(ptr, len, valExpr);

                        return sv;
                    }
                    if (sv.aux == 0 && !target.nulTerm) {
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + sv.v + ", ptr " + ptr);
                        cellProv[ptr] = 0;
                        setCellLen(ptr, len, valExpr);

                        return sv;
                    }
                    // aux=-1（Dyn/未知）或 3（参数借入）：源 kind 静态已知者直行；否则按运行时 kind 字段分派
                    long long cl = -1;
                    const bool hasConst = parseConstLen(len, cl);
                    if (sv.aux == 3) {
                        // 函数参数借入：指针直存不拷贝（长度由读出点注解补齐），覆写不递减源缓冲
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + sv.v + ", ptr " + ptr);
                        cellProv[ptr] = 3;
                        cellLen.erase(ptr);
                        return sv;
                    }
                    if ((sv.aux == -1 && !sv.isDyn()) || (sv.aux == 0 && target.nulTerm)) {
                        // 借入源：目标有 companion 时拷入自有存储，否则按堆副本存（逃逸）；
                        // 目标需要末尾 \0 时字面量借入无尾随空间（只读字面量区会越界），同样走拷贝
                        Comp comp;
                        if (compOf(ptr, comp)) {
                            nativeStrDecrefOld(ptr);
                            std::string need = len;
                            if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                            const std::string buf = emitAcquireBuf(comp, need);
                            const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                            line(nz + " = icmp ne i64 " + len + ", 0");
                            brIf(nz, Lmv, LmvEnd);
                            block(Lmv);
                            line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                            br(LmvEnd);
                            block(LmvEnd);
                            if (target.nulTerm) {
                                const std::string zp = fresh();
                                line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                                line("store i8 0, ptr " + zp);
                            }
                            TVal nv = makeStrFromParts(buf, len, 2);
                            line("store %rp.Str " + nv.v + ", ptr " + ptr);
                            cellProv[ptr] = 2;
                            setCellLen(ptr, len, valExpr);
                            return nv;
                        }
                        TVal copiedB = heapCopyStringNative(sv);
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + copiedB.v + ", ptr " + ptr);
                        cellProv[ptr] = 1;
                        setCellLen(ptr, len, valExpr);
                        return copiedB;
                    }
                    // Dyn 运行期 kind 分派（字段2：1 堆 / 2 自有存储 / 其它静态）：2 拷贝入缓冲或转堆，
                    // 1 增引用直存，其余直存；汇合后格事实失效
                    const std::string k = dynField(sv.v, 2);
                    Comp comp;
                    const bool hasComp = compOf(ptr, comp);
                    std::string res;
                    int resAux = -1;
                    if (hasComp) {
                        const std::string c2 = fresh();
                        line(c2 + " = icmp eq i64 " + k + ", 2");
                        const std::string Lcp = freshLabel(), Lplain = freshLabel(), Ldone = freshLabel();
                        brIf(c2, Lcp, Lplain);
                        block(Lcp);
                        nativeStrDecrefOld(ptr);
                        std::string need = len;
                        if (target.nulTerm) { need = fresh(); line(need + " = add i64 " + len + ", 1"); }
                        const std::string buf = emitAcquireBuf(comp, need);
                        const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                        line(nz + " = icmp ne i64 " + len + ", 0");
                        brIf(nz, Lmv, LmvEnd);
                        block(Lmv);
                        line("call ptr @memmove(ptr " + buf + ", ptr " + p + ", i64 " + len + ")");
                        br(LmvEnd);
                        block(LmvEnd);
                        if (target.nulTerm) {
                            const std::string zp = fresh();
                            line(zp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + len);
                            line("store i8 0, ptr " + zp);
                        }
                        TVal nv = makeStrFromParts(buf, len, 2);
                        const std::string predCp = curBlock;
                        br(Ldone);
                        block(Lplain);
                        const std::string c1 = fresh();
                        line(c1 + " = icmp eq i64 " + k + ", 1");
                        const std::string Linc = freshLabel(), LincDone = freshLabel();
                        brIf(c1, Linc, LincDone);
                        block(Linc);
                        nativeStrIncrefPtr(p);
                        br(LincDone);
                        block(LincDone);
                        nativeStrDecrefOld(ptr);
                        const std::string predPlain = curBlock;
                        br(Ldone);
                        block(Ldone);
                        res = fresh();
                        line(res + " = phi %rp.Str [ " + nv.v + ", %" + predCp + " ], [ " + sv.v + ", %" + predPlain + " ]");
                        resAux = -1;
                    } else {
                        const std::string c1 = fresh();
                        line(c1 + " = icmp eq i64 " + k + ", 1");
                        const std::string Linc = freshLabel(), LincDone = freshLabel();
                        brIf(c1, Linc, LincDone);
                        block(Linc);
                        nativeStrIncrefPtr(p);
                        br(LincDone);
                        block(LincDone);
                        nativeStrDecrefOld(ptr);
                        res = sv.v;
                        resAux = 1;
                    }
                    line("store %rp.Str " + res + ", ptr " + ptr);
                    cellProv.erase(ptr);
                    setCellLen(ptr, len, valExpr);
                    TVal rv = makeNativeT(target, res, resAux);
                    rv.lenVal = len;
                    return rv;
                }
                if (target.kind == CellKind::Bytes) {
                    if (borrow) {
                        const std::string nt = fresh();
                        line(nt + " = insertvalue %rp.Bytes " + sv.v + ", i64 0, 3");
                        TVal nv = makeNativeT(target, nt, 0);
                        line("store %rp.Bytes " + nv.v + ", ptr " + ptr);
                        return nv;
                    }
                    if (freshTypedBytes.count(sv.v)) {
                        freeOldBytes(ptr);
                        line("store %rp.Bytes " + sv.v + ", ptr " + ptr);
                        return sv;
                    }
                    TVal copied = copyBytesNative(sv);
                    freeOldBytes(ptr);
                    line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                    return copied;
                }
                if (target.kind == CellKind::Tuple) {
                    TVal stored = copyForStoreNative(sv, target);
                    line("store " + ty + " " + stored.v + ", ptr " + ptr);
                    return stored;
                }
                (void)valExpr; (void)borrow;
                line("store " + ty + " " + sv.v + ", ptr " + ptr);
                return sv;
            }
            // ---- 静态种类计算（02 篇：每程序点只有编译期可能类型集）----
            // 汇总全程序对每格/每槽的全部赋值来源（变量语句、赋值表达式、调用实参、
            // 缺省值、输出参数回填、名字引用边、影子拷贝、删除置 none 等）与全部读取点
            // 的静态类型集：赋值并集为单一原生类型、读取恒含于其内、且无未知来源时，
            // 该格/槽/参数按原生类型存储；否则动态格。并集只活在静态分析里。
            static bool isPlainNativeType(const std::string& name) {
                if (name == "none" || name == "bool" || name == "string" || name == "bytes" || name == "tuple" ||
                    name == "int-32" || name == "int-64" || name == "int-128" || name == "float-32" || name == "float-64")
                    return true;
                if (name.rfind("bigint-", 0) == 0) {
                    const std::string n = name.substr(7);
                    if (!n.empty() && n.find_first_not_of("0123456789") == std::string::npos) {
                        const int v = std::atoi(n.c_str());
                        return v >= 1 && v <= 128;
                    }
                }
                if (name == "bigfloat-64") return true;
                return false;
            }
            static std::string stripCopySuffix(std::string sym) {
                for (const char* suf : {"$ik", "$k"}) {
                    const size_t p = sym.rfind(suf);
                    if (p != std::string::npos && p + std::string(suf).size() < sym.size() &&
                        sym.find_first_not_of("0123456789", p + std::string(suf).size()) == std::string::npos)
                        return sym.substr(0, p);
                }
                return sym;
            }
            static std::string shapeSigOf(const TupleShape& sh) {
                std::string k;
                for (const std::string& t : sh.elemTypes) { if (!k.empty()) k += ","; k += t; }
                return k;
            }
            void computeKinds() {
                if (kindsComputed || !sys || !pf) return;
                kindsComputed = true;
                struct Acc {
                    std::set<std::string> types;
                    std::set<std::string> readTypes;
                    bool hasRead = false, bad = false, hasAssign = false;
                    bool strInlineBad = false; long long inlineLen = -1;  // 内容已知字符串内联候选（见 promote）
                    bool arrowWrite = false;  // 有箭头写回（s↑ 等）：目标按结果类型原生计数
                    bool arrowBareInt = false;  // 有裸单箭头写回（s↑/s↓ 无右操作数）
                    bool arrowSameCell = false;  // 箭头右操作数与左目标同格（逐步重读，须动态格）
                    std::vector<TupleShape> shapes;
                };
                std::map<std::string, Acc> cells, slots, paramIn;
                std::map<std::string, std::vector<std::pair<bool, std::string>>> nameKeys;
                std::set<std::pair<bool, std::string>> indexBases;
                struct Edge { bool dstCell; std::string dst; bool srcCell; std::string src; };
                std::vector<Edge> edges;
                const auto slotKeyOf = [](int fid, int enc, int slot) {
                    return std::to_string(fid) + ":" + std::to_string(enc) + ":" + std::to_string(slot);
                };
                const auto addTypes = [](Acc& a, const std::vector<std::string>& ts) {
                    a.hasAssign = true;
                    if (ts.empty()) { a.bad = true; return; }
                    for (const std::string& t : ts) a.types.insert(t);
                };
                const auto addShapeFrom = [&](Acc& a, const ParsedFile& pf2, int exprIdx) {
                    if (exprIdx < 0 || exprIdx >= (int)pf2.exprs.size()) return;
                    const Expr& te = pf2.exprs[(size_t)exprIdx];
                    if (te.kind != ExprKind::Tuple) return;
                    std::vector<std::string> ets;
                    for (const int ai : te.args) {
                        if (ai < 0 || ai >= (int)pf2.exprs.size()) return;
                        const std::vector<std::string>& ats = pf2.exprs[(size_t)ai].typeSet;
                        if (ats.size() != 1) return;
                        ets.push_back(normalizeTypeName(ats[0]));
                    }
                    bool ok = false;
                    TupleShape sh = shapeFromElemTypes(ets, ok);
                    if (ok) a.shapes.push_back(sh);
                };
                const auto resolveName = [&](const Expr& e, int fid) -> std::pair<bool, std::string> {
                    if (e.bindModule || e.bindFuncOnly) return {true, ""};
                    if (isLocalish(e.bindKind) && e.bindParam >= 0)
                        return {false, slotKeyOf(fid, e.encFunc, e.bindParam)};
                    if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                        e.bindKind == VarBinding::PrivateGlobal) {
                        const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                            : (e.parts.empty() ? std::string() : e.parts.back());
                        const int cf = e.bindKind == VarBinding::PrivateGlobal
                            ? (e.bindFile >= 0 ? e.bindFile : fid) : e.bindFile;
                        const std::string sym = cellSymbol(e.bindKind, e.bindScope, cf, e.bindBlock, nm, fid, e.encFunc);
                        return {true, sym};
                    }
                    return {true, ""};
                };
                const auto accFor = [&](bool isCell, const std::string& key) -> Acc* {
                    if (key.empty()) return nullptr;
                    return isCell ? &cells[key] : &slots[key];
                };
                const auto dstOfVar = [&](const VarStmt& vs, int fid) -> std::pair<bool, std::string> {
                    if (isLocalish(vs.binding) && vs.slot >= 0)
                        return {false, slotKeyOf(fid, vs.enclosingFunc, vs.slot)};
                    if (vs.binding == VarBinding::BlockGlobal || vs.binding == VarBinding::TrueGlobal ||
                        vs.binding == VarBinding::PrivateGlobal) {
                        const std::string nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                        const int cf = vs.binding == VarBinding::PrivateGlobal ? fid : vs.cellFile;
                        return {true, cellSymbol(vs.binding, vs.cellScope, cf, vs.cellBlock, nm, fid, vs.enclosingFunc)};
                    }
                    return {true, ""};
                };
                const auto basicTypeOfVar = [](const VarStmt& vs) -> std::string {
                    switch (vs.valueKind) {
                        case VarValueKind::TrueLit: case VarValueKind::FalseLit: return "bool";
                        case VarValueKind::BasicLit:
                            switch (vs.basicKind) {
                                case BasicKind::Bool: return "bool";
                                case BasicKind::String: return "string";
                                case BasicKind::Bytes: return "bytes";
                                case BasicKind::None: return "none";
                                default: return vs.basicType.empty() ? "none" : vs.basicType;
                            }
                        default: return "none";
                    }
                };
                // ---- 编译期常量整数表：唯一字面量赋值且全程无写回的格/槽 -> 常量值（内容折叠计数用） ----
                {
                    std::unordered_map<std::string, int> assignCnt;
                    std::unordered_map<std::string, long long> assignVal;
                    std::unordered_set<std::string> written;
                    const auto litIntText = [](const std::string& txt, long long& out) -> bool {
                        uint64_t lo = 0, hi = 0;
                        if (!splitI128Text(txt.empty() ? "0" : txt, lo, hi)) return false;
                        const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                        if (hi != se) return false;
                        out = (long long)lo;
                        return true;
                    };
                    for (int fid = 0; fid < filePathsSize(); ++fid) {
                        const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                        for (const VarStmt& vs : pf2.variables) {
                            long long v = 0;
                            bool isLit = false;
                            if (vs.valueKind == VarValueKind::BasicLit && vs.basicKind == BasicKind::Int)
                                isLit = litIntText(vs.intText, v);
                            else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                                     vs.exprIndex < (int)pf2.exprs.size()) {
                                const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                                if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Int)
                                    isLit = litIntText(ve.intText, v);
                            }
                            const auto dk = dstOfVar(vs, fid);
                            if (dk.second.empty()) continue;
                            if (isLit) { assignCnt[dk.second]++; assignVal[dk.second] = v; }
                            else assignCnt[dk.second] += 2;
                        }
                        const auto markWrite = [&](const Expr& te, int fid2) {
                            if (te.kind != ExprKind::Name) return;
                            const auto dk = resolveName(te, fid2);
                            if (!dk.second.empty()) written.insert(dk.second);
                        };
                        for (const Expr& e : pf2.exprs) {
                            if (e.kind == ExprKind::Assign && e.a >= 0 && e.a < (int)pf2.exprs.size())
                                markWrite(pf2.exprs[(size_t)e.a], fid);
                            if (e.kind == ExprKind::ArrowSeg && e.a >= 0 && e.a < (int)pf2.exprs.size())
                                markWrite(pf2.exprs[(size_t)e.a], fid);
                            if (e.kind == ExprKind::Call && e.callSite >= 0) {
                                const CallSite& cs = pf2.calls[(size_t)e.callSite];
                                if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                    const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                                    for (size_t j = 0; j < e.args.size(); ++j) {
                                        const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                        if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                            e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size())
                                            markWrite(pf2.exprs[(size_t)e.args[j]], fid);
                                    }
                                }
                            }
                        }
                    }
                    for (const auto& kv : assignVal)
                        if (assignCnt[kv.first] == 1 && !written.count(kv.first))
                            constIntByKey[kv.first] = kv.second;
                }
                // ---- 编译期已知内容求值（任意文件）：字面量/拼接/单 ↑ 重复、自重复，与 constStringOfExpr 同口径 ----
                const std::function<bool(const ParsedFile&, int, int, std::string&)> constStrPF =
                    [&](const ParsedFile& pf2, int fid, int idx, std::string& out) -> bool {
                    if (idx < 0 || idx >= (int)pf2.exprs.size()) return false;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                        out = e.textValue;
                        return true;
                    }
                    if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                        std::string L, R;
                        if (!constStrPF(pf2, fid, e.a, L) || !constStrPF(pf2, fid, e.b, R)) return false;
                        if (L.size() + R.size() > kFoldStrMax) return false;
                        out = L + R;
                        return true;
                    }
                    if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                        std::string base;
                        if (!constStrPF(pf2, fid, e.a, base)) return false;
                        if (e.b < 0) {
                            out = base.empty() ? std::string(" ") : base + base;
                            return out.size() <= kFoldStrMax;
                        }
                        if (e.b >= (int)pf2.exprs.size()) return false;
                        const Expr& re = pf2.exprs[(size_t)e.b];
                        long long n = 0;
                        bool haveN = false;
                        if (re.kind == ExprKind::Literal && re.basicKind == BasicKind::Int) {
                            uint64_t lo = 0, hi = 0;
                            if (splitI128Text(re.intText.empty() ? "0" : re.intText, lo, hi)) {
                                const unsigned long long se = (long long)lo < 0 ? ~0ULL : 0ULL;
                                if (hi == se) { n = (long long)lo; haveN = true; }
                            }
                        } else if (re.kind == ExprKind::Name && !re.bindModule && !re.bindFuncOnly) {
                            const auto rk = resolveName(re, fid);
                            if (!rk.second.empty()) {
                                const auto it = constIntByKey.find(rk.second);
                                if (it != constIntByKey.end()) { n = it->second; haveN = true; }
                            }
                        }
                        if (haveN) {
                            if (n < 0) return false;
                            const __int128 tot = (__int128)base.size() * (n + 1);
                            if (tot > (__int128)kFoldStrMax) return false;
                            out.clear();
                            for (long long i = 0; i <= n; ++i) out += base;
                            return true;
                        }
                        std::string rhs;
                        if (constStrPF(pf2, fid, e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax) {
                            out = base + rhs;
                            return true;
                        }
                        return false;
                    }
                    return false;
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    const auto noteStrAssign = [&](Acc& a, bool haveConst, const std::string& text) {
                        // 格按全部赋值的最大内容长度一次定型（预分配、运行期不增长）：
                        // 较短赋值只写自身内容、其余字节零填充
                        if (!haveConst) { a.strInlineBad = true; return; }
                        const long long L = (long long)text.size();
                        if (L > a.inlineLen) a.inlineLen = L;
                    };
                    // ---- 变量记录：声明/赋值的取值类型进目标格 ----
                    for (const VarStmt& vs : pf2.variables) {
                        const auto dst = dstOfVar(vs, fid);
                        Acc* a = accFor(dst.first, dst.second);
                        if (!a) continue;
                        if (!vs.name.empty())
                            nameKeys[std::to_string(fid) + "|" + vs.name].push_back(dst);
                        if (vs.unique || vs.unsafe) a->bad = true;
                        if (vs.binding == VarBinding::PrivateGlobal && vs.enclosingFunc >= 0 &&
                            keysFor(fid, vs.enclosingFunc).size() > 1)
                            a->bad = true;
                        if (vs.form == VarForm::ImportBind && vs.valueKind == VarValueKind::NoneLit) continue;
                        if (vs.form == VarForm::ExternDecl) continue;
                        // 输入参数的声明记录不携带取值（实参/缺省另行汇总），隐式 none 不计入
                        const bool isInParam = vs.binding == VarBinding::Param && vs.enclosingFunc >= 0 &&
                            vs.slot >= 0 && vs.slot < (int)pf2.functions[(size_t)vs.enclosingFunc].params.size() &&
                            !pf2.functions[(size_t)vs.enclosingFunc].params[(size_t)vs.slot].output;
                        switch (vs.valueKind) {
                            case VarValueKind::Expr: {
                                if (vs.clearValue || vs.exprIndex < 0) { addTypes(*a, {"none"}); break; }
                                const Expr& ve = pf2.exprs[(size_t)vs.exprIndex];
                                if (isInParam && vs.valueKind == VarValueKind::ImplicitNone) break;
                                addTypes(*a, ve.typeSet);
                                addShapeFrom(*a, pf2, vs.exprIndex);
                                if (!isInParam) {
                                    bool hasStrT = false, hasBytesT = false;
                                    for (const std::string& tt : ve.typeSet) {
                                        const std::string nt2 = normalizeTypeName(tt);
                                        if (nt2 == "string") hasStrT = true;
                                        if (nt2 == "bytes") hasBytesT = true;
                                    }
                                    if (hasStrT) { std::string cs; noteStrAssign(*a, constStrPF(pf2, fid, vs.exprIndex, cs), cs); }
                                    if (hasBytesT) {
                                        if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                            noteStrAssign(*a, true, ve.textValue);
                                        else a->strInlineBad = true;
                                    }
                                }
                                if (ve.kind == ExprKind::Name) {
                                    const auto src = resolveName(ve, fid);
                                    if (!src.second.empty()) edges.push_back({dst.first, dst.second, src.first, src.second});
                                }
                                break;
                            }
                            case VarValueKind::Ref: {
                                a->strInlineBad = true;
                                if (isLocalish(vs.valueBinding) && vs.valueSlot >= 0)
                                    edges.push_back({dst.first, dst.second, false, slotKeyOf(fid, vs.enclosingFunc, vs.valueSlot)});
                                else if (vs.valueBinding == VarBinding::BlockGlobal || vs.valueBinding == VarBinding::TrueGlobal ||
                                         vs.valueBinding == VarBinding::PrivateGlobal) {
                                    const std::string nm = !vs.valueCellName.empty() ? vs.valueCellName
                                        : (vs.valueParts.empty() ? std::string() : vs.valueParts.back());
                                    const int cf = vs.valueBinding == VarBinding::PrivateGlobal ? fid : vs.valueCellFile;
                                    const std::string sym = cellSymbol(vs.valueBinding, vs.valueScope, cf, vs.valueCellBlock, nm, fid, vs.enclosingFunc);
                                    if (!sym.empty()) edges.push_back({dst.first, dst.second, true, sym});
                                } else addTypes(*a, {"none"});
                                break;
                            }
                            case VarValueKind::ImplicitNone:
                                if (!isInParam) addTypes(*a, {"none"});
                                break;
                            default:
                                addTypes(*a, {basicTypeOfVar(vs)});
                                if (vs.valueKind == VarValueKind::BasicLit &&
                                    (vs.basicKind == BasicKind::String || vs.basicKind == BasicKind::Bytes))
                                    noteStrAssign(*a, true, vs.textValue);
                                else if (basicTypeOfVar(vs) == "string") a->strInlineBad = true;
                                break;
                        }
                        if (vs.clearValue) addTypes(*a, {"none"});
                    }
                    // ---- 表达式：赋值目标、读取点、调用实参 ----
                    for (const Expr& e : pf2.exprs) {
                        if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) &&
                            !e.bindModule && !e.bindFuncOnly &&
                            (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                             e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal)) {
                            const auto rk = resolveName(e, fid);
                            Acc* ra = accFor(rk.first, rk.second);
                            if (ra) {
                                ra->hasRead = true;
                                if (e.typeSet.empty()) ra->bad = true;
                                for (const std::string& t : e.typeSet) ra->readTypes.insert(t);
                                if (e.movedFrom) addTypes(*ra, {"none"});
                            }
                        }
                        if (e.kind == ExprKind::Assign && e.a >= 0) {
                            const Expr& tgt = pf2.exprs[(size_t)e.a];
                            if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                                const auto dk = resolveName(tgt, fid);
                                Acc* a = accFor(dk.first, dk.second);
                                if (a) {
                                    if (e.b < 0) addTypes(*a, {"none"});
                                    else {
                                        const Expr& ve = pf2.exprs[(size_t)e.b];
                                        addTypes(*a, ve.typeSet);
                                        addShapeFrom(*a, pf2, e.b);
                                        { bool hasStrT = false, hasBytesT = false;
                                          for (const std::string& tt : ve.typeSet) {
                                              const std::string nt2 = normalizeTypeName(tt);
                                              if (nt2 == "string") hasStrT = true;
                                              if (nt2 == "bytes") hasBytesT = true;
                                          }
                                          if (hasStrT) { std::string cs; noteStrAssign(*a, constStrPF(pf2, fid, e.b, cs), cs); }
                                          if (hasBytesT) {
                                              if (ve.kind == ExprKind::Literal && ve.basicKind == BasicKind::Bytes)
                                                  noteStrAssign(*a, true, ve.textValue);
                                              else a->strInlineBad = true;
                                          } }
                                        if (ve.kind == ExprKind::Name) {
                                            const auto src = resolveName(ve, fid);
                                            if (!src.second.empty()) edges.push_back({dk.first, dk.second, src.first, src.second});
                                        }
                                    }
                                }
                            } else if (tgt.kind == ExprKind::Index && tgt.a >= 0) {
                                const Expr& base = pf2.exprs[(size_t)tgt.a];
                                if (base.kind == ExprKind::Name) indexBases.insert(resolveName(base, fid));
                            }
                        }
                        if (e.kind == ExprKind::ArrowSeg) {
                            // 右操作数名字不再无条件判坏：并集只是静态分析的类型集合（02 篇），
                            // 右操作数按其静态类型原生存放。仅当左操作数写回且与右操作数同格时，
                            // 旧路径「逐步重读右边」需要动态格；左写回本身同时取消该格内容内联资格。
                            bool leftWriteback = false;
                            std::pair<bool, std::string> leftKey{false, ""};
                            if (e.a >= 0 && e.a < (int)pf2.exprs.size()) {
                                const Expr& le = pf2.exprs[(size_t)e.a];
                                if (le.kind == ExprKind::Name) {
                                    leftKey = resolveName(le, fid);
                                    leftWriteback = !leftKey.second.empty();
                                    if (leftWriteback) {
                                        Acc* la = accFor(leftKey.first, leftKey.second);
                                        if (la) {
                                            la->strInlineBad = true; la->arrowWrite = true;
                                            if (!e.typeSet.empty()) addTypes(*la, e.typeSet);
                                            if (!le.typeSet.empty()) addTypes(*la, le.typeSet);
                                            if (e.b < 0 && (e.arrowRun == "\xE2\x86\x91" || e.arrowRun == "\xE2\x86\x93"))
                                                la->arrowBareInt = true;
                                        }
                                    }
                                }
                            }
                            if (leftWriteback && e.b >= 0 && e.b < (int)pf2.exprs.size() &&
                                pf2.exprs[(size_t)e.b].kind == ExprKind::Name) {
                                const auto dk = resolveName(pf2.exprs[(size_t)e.b], fid);
                                if (dk == leftKey) {
                                    Acc* a = accFor(dk.first, dk.second);
                                    if (a) { a->bad = true; a->arrowSameCell = true; }
                                }
                            }
                        }
                        if (e.kind == ExprKind::Call && e.callSite >= 0) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                            const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                if (pi < 0 || pi >= (int)fnT.params.size()) continue;
                                const int ai = e.args[j];
                                if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                                if (fnT.params[(size_t)pi].output) {
                                    const Expr& ae = pf2.exprs[(size_t)ai];
                                    if (ae.kind == ExprKind::Name) {
                                        const auto dk = resolveName(ae, fid);
                                        if (!dk.second.empty()) {
                                            Acc* oa = accFor(dk.first, dk.second);
                                            if (oa) oa->strInlineBad = true;
                                            edges.push_back({dk.first, dk.second, false,
                                                             slotKeyOf(cs.targetFile, cs.targetFunc, pi)});
                                        }
                                    }
                                } else {
                                    Acc& pa = paramIn[slotKeyOf(cs.targetFile, cs.targetFunc, pi)];
                                    addTypes(pa, pf2.exprs[(size_t)ai].typeSet);
                                    addShapeFrom(pa, pf2, ai);
                                    // 参数内联候选：每个调用点实参内容须编译期已知且同长（入口按定长拷贝）
                                    { std::string cs;
                                      if (constStrPF(pf2, fid, ai, cs)) {
                                          const long long L = (long long)cs.size();
                                          if (pa.inlineLen < 0) pa.inlineLen = L;
                                          else if (pa.inlineLen != L) pa.strInlineBad = true;
                                      } else pa.strInlineBad = true; }
                                }
                            }
                        }
                    }
                    // ---- 语句：解构、删除、范围变量、影子、unique ----
                    for (const Stmt& st : pf2.stmts) {
                        if (st.kind == StmtKind::DestructureStmt) {
                            for (const int ni : st.destructureNames) {
                                if (ni < 0 || ni >= (int)pf2.exprs.size()) continue;
                                const auto dk = resolveName(pf2.exprs[(size_t)ni], fid);
                                Acc* a = accFor(dk.first, dk.second);
                                if (a) a->bad = true;
                            }
                        }
                        if (st.kind == StmtKind::DeleteStmt && !st.deleteName.empty()) {
                            const auto it = nameKeys.find(std::to_string(fid) + "|" + st.deleteName);
                            if (it != nameKeys.end())
                                for (const auto& dk : it->second) {
                                    Acc* a = accFor(dk.first, dk.second);
                                    if (a) addTypes(*a, {"none"});
                                }
                        }
                        if (st.kind == StmtKind::WhileStmt && st.rangeVarExpr >= 0 &&
                            !st.rangeEnds.empty() && st.rangeEnds[0] >= 0 &&
                            st.rangeEnds[0] < (int)pf2.exprs.size()) {
                            const auto dk = resolveName(pf2.exprs[(size_t)st.rangeVarExpr], fid);
                            Acc* a = accFor(dk.first, dk.second);
                            if (a) addTypes(*a, pf2.exprs[(size_t)st.rangeEnds[0]].typeSet);
                        }
                        if (st.kind == StmtKind::UniqueStmt && st.varIndex >= 0 &&
                            st.varIndex < (int)pf2.variables.size()) {
                            const auto dk = dstOfVar(pf2.variables[(size_t)st.varIndex], fid);
                            Acc* a = accFor(dk.first, dk.second);
                            if (a) a->bad = true;
                        }
                        for (const InitShadowInfo& info : st.initShadows) {
                            if (info.shadowRec < 0 || info.shadowRec >= (int)pf2.variables.size()) continue;
                            const VarStmt& sv = pf2.variables[(size_t)info.shadowRec];
                            const auto dk = dstOfVar(sv, fid);
                            if (dk.second.empty()) continue;
                            if (isLocalish(info.outerKind) && info.outerRec >= 0 &&
                                info.outerRec < (int)pf2.variables.size()) {
                                const VarStmt& ov = pf2.variables[(size_t)info.outerRec];
                                if (ov.slot >= 0)
                                    edges.push_back({dk.first, dk.second, false, slotKeyOf(fid, ov.enclosingFunc, ov.slot)});
                            } else if (info.outerKind == VarBinding::BlockGlobal ||
                                       info.outerKind == VarBinding::TrueGlobal) {
                                const std::string sym = cellSymbol(info.outerKind, info.outerScope, info.outerFile,
                                                                   info.outerBlock, info.outerCellName, fid, st.enclosingFunc);
                                if (!sym.empty()) edges.push_back({dk.first, dk.second, true, sym});
                            } else {
                                Acc* a = accFor(dk.first, dk.second);
                                if (a) addTypes(*a, {"none"});
                            }
                        }
                    }
                    // ---- 参数缺省值 ----
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        const FunctionDecl& fn = pf2.functions[(size_t)fi];
                        for (int pi = 0; pi < (int)fn.params.size(); ++pi) {
                            const FuncParam& pm = fn.params[(size_t)pi];
                            if (!pm.hasDefault || pm.defaultExpr < 0) continue;
                            Acc& a = pm.output ? slots[slotKeyOf(fid, fi, pi)] : paramIn[slotKeyOf(fid, fi, pi)];
                            addTypes(a, pf2.exprs[(size_t)pm.defaultExpr].typeSet);
                            addShapeFrom(a, pf2, pm.defaultExpr);
                            if (!pm.output) {
                                std::string cs;
                                if (constStrPF(pf2, fid, pm.defaultExpr, cs)) {
                                    const long long L = (long long)cs.size();
                                    if (a.inlineLen < 0) a.inlineLen = L;
                                    else if (a.inlineLen != L) a.strInlineBad = true;
                                } else a.strInlineBad = true;
                            }
                        }
                    }
                }
                // 引用边固定点传播
                for (int iter = 0; iter < 64; ++iter) {
                    bool changed = false;
                    for (const Edge& ed : edges) {
                        Acc* dst = accFor(ed.dstCell, ed.dst);
                        Acc* src = accFor(ed.srcCell, ed.src);
                        if (!dst || !src || dst == src) continue;
                        for (const std::string& t : src->types)
                            if (dst->types.insert(t).second) changed = true;
                        if (src->hasAssign && !dst->hasAssign) { dst->hasAssign = true; changed = true; }
                        if (src->bad && !dst->bad) { dst->bad = true; changed = true; }
                        for (const TupleShape& sh : src->shapes) {
                            bool seen = false;
                            for (const TupleShape& ds : dst->shapes) if (shapeSigOf(ds) == shapeSigOf(sh)) seen = true;
                            if (!seen) { dst->shapes.push_back(sh); changed = true; }
                        }
                    }
                    if (!changed) break;
                }
                for (const auto& bk : indexBases) {
                    Acc* a = accFor(bk.first, bk.second);
                    if (a && a->types.size() == 1 && *a->types.begin() == "tuple") a->bad = true;
                }
                // 输入参数类型并入槽累积（槽内重赋值与实参同格）
                for (const auto& kv : paramIn) {
                    Acc& sa = slots[kv.first];
                    for (const std::string& t : kv.second.types) sa.types.insert(t);
                    sa.hasAssign = sa.hasAssign || kv.second.hasAssign;
                    sa.bad = sa.bad || kv.second.bad;
                    for (const TupleShape& sh : kv.second.shapes) sa.shapes.push_back(sh);
                    if (kv.second.strInlineBad) sa.strInlineBad = true;
                    if (kv.second.inlineLen > sa.inlineLen) sa.inlineLen = kv.second.inlineLen;
                }
                for (const auto& kv : paramIn) {
                    if (kv.second.strInlineBad || kv.second.inlineLen <= 0) continue;
                    Acc& sa = slots[kv.first];
                    // 入口按参数定长从实参缓冲拷入：实参长必须与格宽相等（不等回退指针槽+伴随）
                    if (sa.inlineLen != kv.second.inlineLen) sa.strInlineBad = true;
                }
                const auto promote = [this](const Acc& a) -> CellInfo {
                    CellInfo info;
                    if (a.bad || !a.hasAssign || a.types.size() != 1) return info;
                    const std::string tn = normalizeTypeName(*a.types.begin());
                    for (const std::string& rt : a.readTypes)
                        if (normalizeTypeName(rt) != tn) return info;
                    if (tn == "tuple") {
                        std::set<std::string> sigs;
                        TupleShape one;
                        for (const TupleShape& sh : a.shapes) {
                            if (sigs.insert(shapeSigOf(sh)).second) one = sh;
                        }
                        if (sigs.size() != 1) return info;
                        for (const std::string& et : one.elemTypes)
                            if (!isPlainNativeType(et) || et == "tuple") return info;
                        return tupleInfo(one);
                    }
                    if (!isPlainNativeType(tn)) return info;
                    info = infoForType(tn);
                    // 内容恒定已知字符串按字节数内联存放、末尾无 \0（08 篇：编译期已知字面量长度
                    // 非运行时元数据）；长度编译期不可决定者末尾必带 \0——包括末尾变量，
                    // 不得靠栈底/RSP 位置定长（后端优化与寄存器溢出会破坏位置假设）
                    if (tn == "string" && !a.strInlineBad && a.inlineLen > 0) info.inlineLen = a.inlineLen;
                    else if (tn == "string") info.nulTerm = true;
                    return info;
                };
                // ---- 语句顺序扫描（格形态精化）：none 是否被读观察到、并集是否在读取前被无条件覆盖坍缩 ----
                // 只在槽/格被单一函数（顶层计一处）触碰且无 bind/delete 污点时生效，保守优先：
                // 漏判至多少用紧凑形态，错判会把并集值当单类型读——故汇合/循环/输出实参一律按“可能被读”处理。
                struct ScanSlot { bool mayNone = false; int state = 0; std::string singleType; };
                using ScanEnv = std::map<std::string, ScanSlot>;
                std::map<std::string, bool> scanNoneObs;
                std::map<std::string, std::string> scanCollapsedType;
                std::map<std::string, std::set<long long>> scanTouched;
                std::set<long long> scanTaintedFuncs;
                long long scanCurTouch = 0;
                const auto scanTouch = [&](const std::string& key) {
                    if (!key.empty()) scanTouched[key].insert(scanCurTouch);
                };
                const auto scanRead = [&](ScanEnv& env, const std::string& key) {
                    if (key.empty()) return;
                    scanTouch(key);
                    ScanSlot& sl = env[key];
                    if (sl.mayNone) scanNoneObs[key] = true;
                    if (sl.state == 2) sl.state = 3;  // 并集被读到：坍缩作废（此后不再记）
                };
                const auto scanAssignTypes = [&](ScanEnv& env, const std::string& key,
                                                 const std::vector<std::string>& types, bool conditional) {
                    if (key.empty()) return;
                    scanTouch(key);
                    ScanSlot& sl = env[key];
                    if (types.size() != 1) {
                        sl.state = 3; sl.mayNone = true; sl.singleType.clear();
                        scanCollapsedType.erase(key);
                        return;
                    }
                    const std::string& T = types[0];
                    if (conditional) {
                        if (sl.state == 1 && sl.singleType != T) {
                            sl.state = 2;
                            scanCollapsedType.erase(key);
                        } else if (sl.state == 0) {
                            sl.state = 1; sl.singleType = T;
                        }
                    } else {
                        if (sl.state == 2) scanCollapsedType[key] = T;  // 并集尚未被读即被覆盖：坍缩为单类型格
                        sl.state = 1; sl.singleType = T;
                    }
                    sl.mayNone = (T == "none");
                };
                const auto scanAssignUnknown = [&](ScanEnv& env, const std::string& key) {
                    if (key.empty()) return;
                    scanTouch(key);
                    ScanSlot& sl = env[key];
                    sl.state = 3; sl.mayNone = true; sl.singleType.clear();
                    scanCollapsedType.erase(key);
                };
                const auto scanJoin = [](const ScanEnv& a, const ScanEnv& b) {
                    ScanEnv r = a;
                    for (const auto& kv : b) {
                        const auto it = r.find(kv.first);
                        if (it == r.end()) { r.emplace(kv.first, kv.second); continue; }
                        ScanSlot& x = it->second;
                        const ScanSlot& y = kv.second;
                        x.mayNone = x.mayNone || y.mayNone;
                        if (x.state == 3 || y.state == 3) { x.state = 3; x.singleType.clear(); }
                        else if (x.state == y.state && (x.state != 1 || x.singleType == y.singleType)) { /* 同态保持 */ }
                        else { x.state = 2; x.singleType.clear(); }
                    }
                    return r;
                };
                const std::function<void(const ParsedFile&, int, int, ScanEnv&, bool, std::set<int>&)> scanWalkExpr =
                    [&](const ParsedFile& pf2, int fid, int idx, ScanEnv& env, bool conditional, std::set<int>& seen) {
                    if (idx < 0 || idx >= (int)pf2.exprs.size() || !seen.insert(idx).second) return;
                    const Expr& e = pf2.exprs[(size_t)idx];
                    const auto normOf = [&](const Expr& ex) {
                        std::vector<std::string> ts;
                        for (const std::string& t : ex.typeSet) {
                            const std::string nt = normalizeTypeName(t);
                            if (std::find(ts.begin(), ts.end(), nt) == ts.end()) ts.push_back(nt);
                        }
                        return ts;
                    };
                    if (e.kind == ExprKind::Assign && e.b >= 0 && e.a >= 0) {
                        scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                        const Expr& tgt = pf2.exprs[(size_t)e.a];
                        if (tgt.kind == ExprKind::Name) {
                            const auto dk = resolveName(tgt, fid);
                            if (!dk.second.empty())
                                scanAssignTypes(env, dk.second, normOf(pf2.exprs[(size_t)e.b]), conditional);
                        } else if (tgt.kind == ExprKind::DotIndex) {
                            scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                            const auto dk = resolveName(tgt, fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        } else {
                            scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                            if (tgt.kind == ExprKind::Index && tgt.a >= 0 &&
                                pf2.exprs[(size_t)tgt.a].kind == ExprKind::Name) {
                                const auto dk = resolveName(pf2.exprs[(size_t)tgt.a], fid);
                                if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                            }
                        }
                        return;
                    }
                    if (e.kind == ExprKind::ArrowSeg) {
                        if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                        if (e.a >= 0 && pf2.exprs[(size_t)e.a].kind == ExprKind::Name) {
                            const auto dk = resolveName(pf2.exprs[(size_t)e.a], fid);
                            if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                        } else if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                        for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                        return;
                    }
                    if (e.kind == ExprKind::Call) {
                        for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                        if (e.callSite >= 0 && e.callSite < (int)pf2.calls.size()) {
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc >= 0 && cs.targetFile >= 0) {
                                const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                                for (size_t j = 0; j < e.args.size(); ++j) {
                                    const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                                    if (pi >= 0 && pi < (int)fnT.params.size() && fnT.params[(size_t)pi].output &&
                                        e.args[j] >= 0 && e.args[j] < (int)pf2.exprs.size() &&
                                        pf2.exprs[(size_t)e.args[j]].kind == ExprKind::Name) {
                                        const auto dk = resolveName(pf2.exprs[(size_t)e.args[j]], fid);
                                        if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                                    }
                                }
                            }
                        }
                        return;
                    }
                    if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && !e.bindModule && !e.bindFuncOnly &&
                        (isLocalish(e.bindKind) || e.bindKind == VarBinding::BlockGlobal ||
                         e.bindKind == VarBinding::TrueGlobal || e.bindKind == VarBinding::PrivateGlobal)) {
                        const auto rk = resolveName(e, fid);
                        if (!rk.second.empty()) scanRead(env, rk.second);
                    }
                    if (e.a >= 0) scanWalkExpr(pf2, fid, e.a, env, conditional, seen);
                    if (e.b >= 0) scanWalkExpr(pf2, fid, e.b, env, conditional, seen);
                    for (const int ai : e.args) scanWalkExpr(pf2, fid, ai, env, conditional, seen);
                };
                std::function<int(const ParsedFile&, int, int, ScanEnv&, bool)> scanProcessStmt;
                std::function<void(const ParsedFile&, int, int, int, ScanEnv&, bool,
                                         const std::vector<std::pair<int, int>>*)> scanWalkRange;
                const auto scanVarEvent = [&](const ParsedFile& pf2, int fid, const VarStmt& vs,
                                              ScanEnv& env, bool conditional, std::set<int>& seen) {
                    const auto dst = dstOfVar(vs, fid);
                    std::vector<std::string> types;
                    bool known = true;
                    if (vs.clearValue) types = {"none"};
                    else if (vs.valueKind == VarValueKind::Expr && vs.exprIndex >= 0 &&
                             vs.exprIndex < (int)pf2.exprs.size()) {
                        scanWalkExpr(pf2, fid, vs.exprIndex, env, conditional, seen);
                        for (const std::string& t : pf2.exprs[(size_t)vs.exprIndex].typeSet) {
                            const std::string nt = normalizeTypeName(t);
                            if (std::find(types.begin(), types.end(), nt) == types.end()) types.push_back(nt);
                        }
                    } else if (vs.valueKind == VarValueKind::ImplicitNone) types = {"none"};
                    else if (vs.valueKind == VarValueKind::BasicLit ||
                             vs.valueKind == VarValueKind::TrueLit || vs.valueKind == VarValueKind::FalseLit ||
                             vs.valueKind == VarValueKind::NoneLit)
                        types = {basicTypeOfVar(vs)};
                    else known = false;
                    if (!dst.second.empty()) {
                        if (known && types.size() == 1)
                            scanAssignTypes(env, dst.second, types, conditional);
                        else
                            scanAssignUnknown(env, dst.second);
                    }
                };
                scanProcessStmt = [&](const ParsedFile& pf2, int fid, int i, ScanEnv& env, bool conditional) -> int {
                    const Stmt& s = pf2.stmts[(size_t)i];
                    std::set<int> seen;
                    const auto walkIdx = [&](int ei) {
                        if (ei >= 0) scanWalkExpr(pf2, fid, ei, env, conditional, seen);
                    };
                    switch (s.kind) {
                        case StmtKind::IfStmt: {
                            walkIdx(s.cond);
                            if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                                scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                            ScanEnv envT = env, envE = env;
                            if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin)
                                scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envT, true, nullptr);
                            if (s.elseBegin >= 0 && s.elseEnd > s.elseBegin)
                                scanWalkRange(pf2, fid, s.elseBegin, s.elseEnd, envE, true, nullptr);
                            env = scanJoin(envT, envE);
                            return stmtSpanEnd(pf2.stmts, i);
                        }
                        case StmtKind::WhileStmt: {
                            walkIdx(s.cond);
                            for (const int ri : s.rangeEnds) walkIdx(ri);
                            if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf2.exprs.size()) {
                                const auto dk = resolveName(pf2.exprs[(size_t)s.rangeVarExpr], fid);
                                if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                            }
                            if (s.initBegin >= 0 && s.initEnd > s.initBegin)
                                scanWalkRange(pf2, fid, s.initBegin, s.initEnd, env, conditional, nullptr);
                            if (s.thenBegin >= 0 && s.thenEnd > s.thenBegin) {
                                ScanEnv envB = env;
                                scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB, true, nullptr);
                                ScanEnv joined = scanJoin(env, envB);
                                ScanEnv envB2 = joined;  // 第二轮：补读“上一轮写入、本轮读到”的污点（none/并集读观察）
                                scanWalkRange(pf2, fid, s.thenBegin, s.thenEnd, envB2, true, nullptr);
                                env = joined;
                            }
                            return stmtSpanEnd(pf2.stmts, i);
                        }
                        case StmtKind::SwitchStmt: {
                            walkIdx(s.expr);
                            ScanEnv joined = env;
                            for (const SwitchCase& cs : s.cases) {
                                for (const int ei : cs.exprs) walkIdx(ei);
                                ScanEnv envC = env;
                                if (cs.begin >= 0 && cs.end > cs.begin)
                                    scanWalkRange(pf2, fid, cs.begin, cs.end, envC, true, nullptr);
                                joined = scanJoin(joined, envC);
                            }
                            env = joined;
                            return stmtSpanEnd(pf2.stmts, i);
                        }
                        case StmtKind::VarDeclStmt:
                        case StmtKind::UniqueStmt: {
                            if (s.varIndex >= 0 && s.varIndex < (int)pf2.variables.size())
                                scanVarEvent(pf2, fid, pf2.variables[(size_t)s.varIndex], env, conditional, seen);
                            break;
                        }
                        case StmtKind::DestructureStmt: {
                            walkIdx(s.expr);
                            for (const int tn : s.destructureNames)
                                if (tn >= 0 && tn < (int)pf2.exprs.size()) {
                                    const auto dk = resolveName(pf2.exprs[(size_t)tn], fid);
                                    if (!dk.second.empty()) scanAssignUnknown(env, dk.second);
                                }
                            break;
                        }
                        case StmtKind::DeleteStmt:
                            scanTaintedFuncs.insert(scanCurTouch);
                            break;
                        case StmtKind::BindStmt:
                            walkIdx(s.expr);
                            scanTaintedFuncs.insert(scanCurTouch);
                            break;
                        default:
                            walkIdx(s.expr);
                            break;
                    }
                    return i + 1;
                };
                scanWalkRange = [&](const ParsedFile& pf2, int fid, int begin, int end, ScanEnv& env, bool conditional,
                                    const std::vector<std::pair<int, int>>* skipRanges) {
                    for (int i = begin; i < end; ) {
                        if (skipRanges) {
                            bool skipped = false;
                            for (const auto& r : *skipRanges)
                                if (i >= r.first && i < r.second) { i = r.second; skipped = true; break; }
                            if (skipped) continue;
                        }
                        if (i < 0 || i >= (int)pf2.stmts.size()) break;
                        i = scanProcessStmt(pf2, fid, i, env, conditional);
                    }
                };
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    // 顶层执行序与发射一致：语句/未覆盖变量记录/裸调用按 (块优先级, 源码位置) 合并事件走
                    std::vector<char> coveredStmt(pf2.stmts.size(), 0);
                    const auto coverRange = [&](int b, int e) {
                        if (b < 0) return;
                        for (int i2 = b; i2 < e && i2 < (int)coveredStmt.size(); ++i2) coveredStmt[(size_t)i2] = 1;
                    };
                    std::set<int> coveredVars2, coveredCalls2;
                    for (const Stmt& s : pf2.stmts) {
                        coverRange(s.initBegin, s.initEnd);
                        coverRange(s.thenBegin, s.thenEnd);
                        coverRange(s.elseBegin, s.elseEnd);
                        for (const SwitchCase& c : s.cases) coverRange(c.begin, c.end);
                        if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0)
                            coveredVars2.insert(s.varIndex);
                    }
                    for (const Expr& e : pf2.exprs)
                        if (e.callSite >= 0) coveredCalls2.insert(e.callSite);
                    struct TopEv2 { double prio; int line, col, kind, idx, seq; };
                    std::vector<TopEv2> events;
                    int seq = 0;
                    const auto prioOf = [&](int blockId) {
                        const auto it = pf2.blockPrios.find(blockId);
                        return it == pf2.blockPrios.end() ? 1e100 : it->second;
                    };
                    for (int ci = 0; ci < (int)pf2.calls.size(); ++ci) {
                        const CallSite& call = pf2.calls[(size_t)ci];
                        if (call.enclosingFunc >= 0 || coveredCalls2.count(ci)) continue;
                        if (call.targetFunc < 0 && call.exprIndex < 0) continue;
                        events.push_back({prioOf(call.blockId), call.location.line, call.location.col, 1, ci, seq++});
                    }
                    for (int vi = 0; vi < (int)pf2.variables.size(); ++vi) {
                        const VarStmt& vs = pf2.variables[(size_t)vi];
                        if (vs.enclosingFunc >= 0 || vs.binding == VarBinding::Unresolved) continue;
                        if (coveredVars2.count(vi)) continue;
                        if (vs.form == VarForm::ImportBind && vs.binding != VarBinding::TrueGlobal &&
                            !(vs.valueKind != VarValueKind::NoneLit && vs.binding == VarBinding::BlockGlobal)) continue;
                        events.push_back({prioOf(vs.blockId), vs.location.line, vs.location.col, 2, vi, seq++});
                    }
                    for (int si = 0; si < (int)pf2.stmts.size(); ++si) {
                        const Stmt& s = pf2.stmts[(size_t)si];
                        if (s.enclosingFunc >= 0 || coveredStmt[(size_t)si]) continue;
                        events.push_back({prioOf(s.blockId), s.location.line, s.location.col, 0, si, seq++});
                    }
                    std::stable_sort(events.begin(), events.end(), [](const TopEv2& a, const TopEv2& b) {
                        if (a.prio != b.prio) return a.prio < b.prio;
                        if (a.line != b.line) return a.line < b.line;
                        if (a.col != b.col) return a.col < b.col;
                        return a.seq < b.seq;
                    });
                    scanCurTouch = ((long long)fid << 20);
                    ScanEnv envTop;
                    for (const TopEv2& ev : events) {
                        if (ev.kind == 0) {
                            if (ev.idx >= 0 && ev.idx < (int)pf2.stmts.size())
                                (void)scanProcessStmt(pf2, fid, ev.idx, envTop, false);
                        } else if (ev.kind == 1) {
                            const CallSite& call = pf2.calls[(size_t)ev.idx];
                            if (call.exprIndex >= 0) {
                                std::set<int> seen;
                                scanWalkExpr(pf2, fid, call.exprIndex, envTop, false, seen);
                            }
                        } else {
                            std::set<int> seen;
                            scanVarEvent(pf2, fid, pf2.variables[(size_t)ev.idx], envTop, false, seen);
                        }
                    }
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        const FunctionDecl& fn = pf2.functions[(size_t)fi];
                        if (fn.bodyBegin < 0 || fn.bodyEnd <= fn.bodyBegin) continue;
                        scanCurTouch = ((long long)fid << 20) | (unsigned int)(fi + 1);
                        ScanEnv envFn;
                        scanWalkRange(pf2, fid, fn.bodyBegin, fn.bodyEnd, envFn, false, nullptr);
                    }
                }
                const auto adjustInfo = [&](const std::string& key, const Acc& a, CellInfo ci, bool isParamSlot) -> CellInfo {
                    // 箭头写回格：只被本函数触碰、结果类型为单一原生数值时按原生格定型；
                    // 类型集为空但只有裸单箭头写回（隐式局部 s↑/s↓）时按检查期规则（none 裸箭头得 int-64）定型 8B。
                    // 右操作数与左目标同格须逐步重读，不在此提升。
                    if (!isParamSlot && a.arrowWrite && !a.arrowSameCell && a.shapes.empty()) {
                        const auto tit0 = scanTouched.find(key);
                        if (tit0 != scanTouched.end() && tit0->second.size() == 1 &&
                            !scanTaintedFuncs.count(*tit0->second.begin())) {
                            if (a.types.size() == 1 && !a.bad) {
                                const std::string tn0 = normalizeTypeName(*a.types.begin());
                                if (tn0 == "int-64" || tn0 == "float-64" || tn0 == "bool")
                                    return infoForType(tn0);
                            } else if (a.types.empty() && a.arrowBareInt) {
                                return infoForType("int-64");
                            }
                        }
                    }
                    if (isParamSlot) {
                        if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                        return ci;
                    }
                    if (a.bad || !a.hasAssign) return ci;
                    const auto tit = scanTouched.find(key);
                    if (tit == scanTouched.end() || tit->second.size() != 1) return ci;
                    if (scanTaintedFuncs.count(*tit->second.begin())) return ci;
                    const auto colIt = scanCollapsedType.find(key);
                    if (colIt != scanCollapsedType.end()) {
                        const std::string& ft = colIt->second;
                        if (ft == "string") {
                            if (!a.strInlineBad && a.inlineLen > 0) {
                                CellInfo r = infoForType("string");
                                r.inlineLen = a.inlineLen;
                                return r;
                            }
                            return ci;
                        }
                        if (isPlainNativeType(ft)) return infoForType(ft);
                        return ci;
                    }
                    if (ci.kind != CellKind::Dyn) return ci;
                    {   // 实型只有 string（或 string/bytes 混合，赋值内容全部编译期已知）且 none 从不被读观察：
                        // 内容字节格按最大赋值内容长度一次定型（string 与 bytes 同为字节序列载荷，格宽不带 tag）
                        std::set<std::string> real;
                        for (const std::string& t : a.types) {
                            const std::string nt = normalizeTypeName(t);
                            if (nt != "none") real.insert(nt);
                        }
                        bool onlySB = !real.empty(), hasStrR = false;
                        for (const std::string& nt : real) {
                            if (nt == "string") hasStrR = true;
                            else if (nt != "bytes") onlySB = false;
                        }
                        if (onlySB && hasStrR && !a.strInlineBad && a.inlineLen > 0 &&
                            !scanNoneObs[key]) {
                            CellInfo r = infoForType("string");
                            r.inlineLen = a.inlineLen;
                            return r;
                        }
                    }
                    if (a.shapes.empty()) {  // 紧凑并集：最大成员载荷 + 1B tag
                        long long payload = 0;
                        std::set<std::string> members;
                        bool ok = true, hasStr = false;
                        for (const std::string& t : a.types) {
                            const std::string nt = normalizeTypeName(t);
                            members.insert(nt);
                            if (nt == "none") {}
                            else if (nt == "string") {
                                hasStr = true;
                                if (a.strInlineBad || a.inlineLen < 0) ok = false;
                                else payload = std::max(payload, a.inlineLen);
                            } else {
                                const TypeParseInfo tp = parseTypeLite(nt);
                                if (tp.cat == "int" && tp.bits == 64 && !tp.big) payload = std::max(payload, 8LL);
                                else if (tp.cat == "float" && tp.bits == 64) payload = std::max(payload, 8LL);
                                else ok = false;
                            }
                        }
                        (void)hasStr;
                        if (ok && members.size() >= 2 && payload > 0) {
                            CellInfo r;
                            r.kind = CellKind::UnionCompact;
                            r.inlineLen = payload;
                            for (const std::string& m : members) {
                                if (!r.unionTypes.empty()) r.unionTypes += ",";
                                r.unionTypes += m;
                            }
                            return r;
                        }
                    }
                    return ci;
                };
                const auto isParamSlotKey = [&](const std::string& key) {
                    int f1 = -1, e1 = -1, s1 = -1;
                    if (std::sscanf(key.c_str(), "%d:%d:%d", &f1, &e1, &s1) != 3) return false;
                    if (f1 < 0 || f1 >= filePathsSize() || e1 < 0 || s1 < 0) return false;
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)f1]).parsed;
                    if (e1 >= (int)pf2.functions.size()) return false;
                    return s1 < (int)pf2.functions[(size_t)e1].params.size();
                };
                for (const auto& kv : cells) cellInfoBySym[kv.first] = adjustInfo(kv.first, kv.second, promote(kv.second), false);
                for (const auto& kv : slots) {
                    CellInfo ci = adjustInfo(kv.first, kv.second, promote(kv.second), isParamSlotKey(kv.first));
                    if (paramIn.count(kv.first)) ci.nulTerm = false;  // 输入参数借入调用方缓冲，不带终止符
                    slotInfoByKey[kv.first] = ci;
                }
                // 函数签名：输入取实参并集，输出取体内赋值并集
                for (int fid = 0; fid < filePathsSize(); ++fid) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                    for (int fi = 0; fi < (int)pf2.functions.size(); ++fi) {
                        const FunctionDecl& fn = pf2.functions[(size_t)fi];
                        FnSig sig;
                        const int np = (int)fn.params.size();
                        sig.inKinds.assign((size_t)np, CellKind::Dyn);
                        sig.outKinds.assign((size_t)np, CellKind::Dyn);
                        sig.inTypes.assign((size_t)np, "");
                        sig.outTypes.assign((size_t)np, "");
                        sig.inShapes.assign((size_t)np, TupleShape{});
                        sig.outShapes.assign((size_t)np, TupleShape{});
                        for (int pi = 0; pi < np; ++pi) {
                            if (fn.params[(size_t)pi].output) {
                                const auto it = slots.find(slotKeyOf(fid, fi, pi));
                                CellInfo ci = it == slots.end() ? CellInfo{} : promote(it->second);
                                if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                                sig.outKinds[(size_t)pi] = ci.kind;
                                sig.outTypes[(size_t)pi] = ci.typeName;
                                sig.outShapes[(size_t)pi] = ci.shape;
                            } else {
                                const auto it = paramIn.find(slotKeyOf(fid, fi, pi));
                                CellInfo ci = it == paramIn.end() ? CellInfo{} : promote(it->second);
                                if (ci.kind == CellKind::UnionCompact) ci = CellInfo{};
                                sig.inKinds[(size_t)pi] = ci.kind;
                                sig.inTypes[(size_t)pi] = ci.typeName;
                                sig.inShapes[(size_t)pi] = ci.shape;
                            }
                        }
                        const long long key = ((long long)fid << 32) | (unsigned int)fi;
                        fnSigByKey[key] = sig;
                        fnSigBySym[functionSymbol(*sys, fid, fi)] = sig;
                    }
                }
                // 输出参数格相容性：签名原生输出与实参格必须同型，不合者降级动态格/签名
                const auto infoKeyOf = [this](bool isCell, const std::string& key) -> std::string {
                    if (key.empty()) return "?";
                    if (isCell) {
                        const auto it = cellInfoBySym.find(key);
                        if (it == cellInfoBySym.end()) return "dyn";
                        return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
                    }
                    const auto it = slotInfoByKey.find(key);
                    if (it == slotInfoByKey.end()) return "dyn";
                    return std::to_string((int)it->second.kind) + ":" + it->second.typeName + ":" + shapeSigOf(it->second.shape);
                };
                for (int round = 0; round < 4; ++round) {
                    bool changed = false;
                    for (int fid = 0; fid < filePathsSize(); ++fid) {
                        const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)fid]).parsed;
                        for (const Expr& e : pf2.exprs) {
                            if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                            const CallSite& cs = pf2.calls[(size_t)e.callSite];
                            if (cs.targetFunc < 0 || cs.targetFile < 0) continue;
                            const FunctionDecl& fnT = functionAt(*sys, cs.targetFile, cs.targetFunc);
                            FnSig& sig = fnSigByKey[((long long)cs.targetFile << 32) | (unsigned int)cs.targetFunc];
                            for (size_t j = 0; j < e.args.size(); ++j) {
                                const int pi = j < e.callArgParams.size() ? e.callArgParams[(size_t)j] : -1;
                                if (pi < 0 || pi >= (int)fnT.params.size() || !fnT.params[(size_t)pi].output) continue;
                                const int ai = e.args[j];
                                if (ai < 0 || ai >= (int)pf2.exprs.size()) continue;
                                const Expr& ae = pf2.exprs[(size_t)ai];
                                if (ae.kind != ExprKind::Name) continue;
                                const auto dk = resolveName(ae, fid);
                                if (dk.second.empty()) continue;
                                CellInfo outInfo;
                                outInfo.kind = sig.outKinds[(size_t)pi];
                                outInfo.typeName = sig.outTypes[(size_t)pi];
                                outInfo.shape = sig.outShapes[(size_t)pi];
                                const std::string want = std::to_string((int)outInfo.kind) + ":" + outInfo.typeName + ":" + shapeSigOf(outInfo.shape);
                                if (infoKeyOf(dk.first, dk.second) == want) continue;
                                if (outInfo.kind != CellKind::Dyn) {
                                    sig.outKinds[(size_t)pi] = CellKind::Dyn;
                                    sig.outTypes[(size_t)pi] = "";
                                    sig.outShapes[(size_t)pi] = TupleShape{};
                                    changed = true;
                                }
                                // 实参格与（降级后的）签名不合 → 实参格动态化
                                if (infoKeyOf(dk.first, dk.second) != want || outInfo.kind == CellKind::Dyn) {
                                    CellInfo dyn;
                                    if (dk.first) cellInfoBySym[dk.second] = dyn;
                                    else slotInfoByKey[dk.second] = dyn;
                                    changed = true;
                                }
                            }
                        }
                    }
                    if (!changed) break;
                }
            }
            CellInfo sigInfoOf(const long long key, bool output, int pi) {
                CellInfo info;
                const auto it = fnSigByKey.find(key);
                if (it == fnSigByKey.end()) return info;
                const FnSig& s = it->second;
                if (output) {
                    if (pi < 0 || pi >= (int)s.outKinds.size()) return info;
                    info.kind = s.outKinds[(size_t)pi]; info.typeName = s.outTypes[(size_t)pi]; info.shape = s.outShapes[(size_t)pi];
                } else {
                    if (pi < 0 || pi >= (int)s.inKinds.size()) return info;
                    info.kind = s.inKinds[(size_t)pi]; info.typeName = s.inTypes[(size_t)pi]; info.shape = s.inShapes[(size_t)pi];
                }
                return info;
            }
            bool sigIsNativeAbi(const long long key, const FunctionDecl& fn) {
                if (fn.params.empty()) return false;
                const auto it = fnSigByKey.find(key);
                if (it == fnSigByKey.end()) return false;
                const FnSig& s = it->second;
                for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                    const CellKind k = fn.params[pi].output ? s.outKinds[pi] : s.inKinds[pi];
                    if (k == CellKind::Dyn) return false;
                }
                return true;
            }
            // ---- 字面量常量文本 ----
            static std::string tagConst(long long tag) {
                return "{ i64 " + std::to_string(tag) + ", i64 0, i64 0, double 0.000000e+00, ptr null, i64 0 }";
            }
            static std::string intConstText(const std::string& text, long long code = 0) {
                uint64_t lo = 0, hi = 0;
                splitI128Text(text.empty() ? "0" : text, lo, hi);
                return "{ i64 3, i64 " + std::to_string(lo) + ", i64 " + std::to_string(hi) +
                       ", double 0.000000e+00, ptr null, i64 " + std::to_string(code) + " }";
            }
            static const char* noneVal() { return "zeroinitializer"; }
            // 字符串/字节字面量全局（登记一次）；file 为归属文件号，tagLetter 'e' 表达式 / 'v' 变量
            std::string litSymFor(int file, char tagLetter, int idx, const std::string& text, bool isBytes) {
                // 字面量池按内容去重：同文本/同形态只存一份全局（tag/编号只是命名来路）
                const std::string key = std::to_string(file) + (isBytes ? ":b:" : ":s:") + text;
                const auto dit = litByText.find(key);
                if (dit != litByText.end()) return dit->second;
                const std::string sym = "rpS$f" + std::to_string(file) + "$" + std::string(1, tagLetter) + std::to_string(idx);
                if (declaredSyms.insert(sym).second) {
                    pending += "@" + sym + (isBytes ? " = private global " : " = private unnamed_addr constant ") +
                               llvmBytesConstant(text) + "\n";
                }
                litByText[key] = sym;
                return sym;
            }
            std::string litConst(BasicKind bk, const std::string& intText, double fv, bool bv,
                                 const std::string& text, const std::string& sym,
                                 const std::string& typeName = "") {
                const long long code = typeCodeOf(typeName);
                switch (bk) {
                    case BasicKind::Bool: return tagConst(bv ? 2 : 1);
                    case BasicKind::Int: return intConstText(intText, code);
                    case BasicKind::Float:
                        return "{ i64 4, i64 0, i64 0, double " + formatDoubleIr(fv) + ", ptr null, i64 " +
                               std::to_string(code) + " }";
                    case BasicKind::String:
                    case BasicKind::Bytes: {
                        const long long tag = bk == BasicKind::String ? 5 : 6;
                        std::string ptr = "ptr null";
                        if (!sym.empty())
                            ptr = "ptr getelementptr inbounds ([" + std::to_string(text.size()) +
                                  " x i8], ptr @" + sym + ", i64 0, i64 0)";
                        return "{ i64 " + std::to_string(tag) + ", i64 0, i64 0, double 0.000000e+00, " +
                               ptr + ", i64 " + std::to_string(text.size()) + " }";
                    }
                    default: return "zeroinitializer";
                }
            }
            // ---- 单元登记 ----
            void ensureCell(const std::string& sym, bool owned, bool guard = false) {
                if (sym.empty() || !declaredSyms.insert(sym).second) return;
                if (owned && !guard) ownCellSyms.insert(sym);
                if (guard) {
                    pending += "@" + sym + (owned ? " = global i8 0, align 1\n" : " = external global i8\n");
                    return;
                }
                computeKinds();
                CellInfo info;
                const auto cit = cellInfoBySym.find(stripCopySuffix(sym));
                if (cit != cellInfoBySym.end()) info = cit->second;
                if (info.native()) {
                    const std::string ty = tyForInfo(info);
                    int align = 8;
                    if (info.kind == CellKind::Bool || info.kind == CellKind::None) align = 1;
                    else if (info.kind == CellKind::I32 || info.kind == CellKind::F32) align = 4;
                    else if (info.kind == CellKind::I64 || info.kind == CellKind::F64) align = 8;
                    if (owned)
                        pending += "@" + sym + " = global " + ty + " " + zeroTextForInfo(info) +
                                   ", align " + std::to_string(align) + "\n";
                    else
                        pending += "@" + sym + " = external global " + ty + "\n";
                } else
                    // 显式 align 8 与 C++ 静态存储标量对齐一致（%rp.Value 最宽字段 8 字节）；不写时后端按大小默认给 16。
                    pending += "@" + sym + (owned ? " = global %rp.Value zeroinitializer, align 8\n" : " = external global %rp.Value\n");
            }
            void ensureTypedCell(const std::string& sym, bool owned) { ensureCell(sym, owned, false); }
            std::string cellOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                               const std::string& name, int encFunc) {
                if (kind == VarBinding::PrivateGlobal) {
                    const auto pit = privPtrByBase.find(privateCellSymbol(fileId, encFunc, name));
                    if (pit != privPtrByBase.end()) return pit->second;
                }
                const std::string sym = "@" + cellSymbol(kind, scope, cfile, cblock, name, fileId, encFunc);
                const bool owned = cfile < 0 || cfile == fileId;
                ensureCell(sym.substr(1), owned);
                return sym;
            }
            // 本函数全部调用点的实参类型 -> 份键枚举（跨文件扫描，缓存）
            const std::vector<std::vector<std::string>>& keysFor(int fid, int fi) {
                const long long cacheKey = ((long long)fid << 32) | (unsigned int)fi;
                const auto cit = privKeyCache.find(cacheKey);
                if (cit != privKeyCache.end()) return cit->second;
                std::vector<std::vector<std::string>> keys;
                const FunctionDecl& fn = functionAt(*sys, fid, fi);
                std::vector<int> inputs;
                for (int i = 0; i < (int)fn.params.size(); ++i)
                    if (!fn.params[(size_t)i].output) inputs.push_back(i);
                const int np = (int)inputs.size();
                std::vector<std::vector<std::string>> members((size_t)np);
                for (int t = 0; t < (int)filePathsSize(); ++t) {
                    const ParsedFile& pf2 = sys->file(sys->filePaths()[(size_t)t]).parsed;
                    for (const Expr& e : pf2.exprs) {
                        if (e.kind != ExprKind::Call || e.callSite < 0) continue;
                        const CallSite& cs = pf2.calls[(size_t)e.callSite];
                        if (cs.targetFile != fid || cs.targetFunc != fi) continue;
                        for (size_t j = 0; j < e.args.size(); ++j) {
                            const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                            int pos = -1;
                            for (int q = 0; q < np; ++q) if (inputs[(size_t)q] == pi) pos = q;
                            if (pos < 0 || e.args[j] < 0 || e.args[j] >= (int)pf2.exprs.size()) continue;
                            for (const std::string& tn : pf2.exprs[(size_t)e.args[j]].typeSet)
                                if (std::find(members[(size_t)pos].begin(), members[(size_t)pos].end(), tn) == members[(size_t)pos].end())
                                    members[(size_t)pos].push_back(tn);
                        }
                    }
                }
                long long total = 1;
                for (int q = 0; q < np; ++q) total *= members[(size_t)q].empty() ? 1 : (long long)members[(size_t)q].size();
                std::vector<std::string> dflt((size_t)np, "");
                if (total <= 24 && np > 0) {
                    std::vector<std::string> cur((size_t)np, "");
                    const std::function<void(int)> gen = [&](int q) {
                        if (q == np) { keys.push_back(cur); return; }
                        if (members[(size_t)q].empty()) { cur[(size_t)q] = ""; gen(q + 1); return; }
                        for (const std::string& tn : members[(size_t)q]) { cur[(size_t)q] = tn; gen(q + 1); }
                    };
                    gen(0);
                }
                bool hasDflt = false;
                for (const auto& k : keys) if (k == dflt) hasDflt = true;
                if (!hasDflt) keys.push_back(dflt);   // 缺省份恒在（无参/旧形态调用落此）
                return privKeyCache.emplace(cacheKey, std::move(keys)).first->second;
            }
            int filePathsSize() const { return (int)sys->filePaths().size(); }
            // 函数入口选份：按输入参数实际 typename 与份键逐项比对，算出份下标并备好各专有格槽指针
            void setupPrivSlots(int encFunc, const FunctionDecl* fn) {
                privPtrByBase.clear();
                privInitByBase.clear();
                if (!fn || encFunc < 0 || !pf || !pf->hasExprLayer()) return;
                const AuxIndex& aux = auxIndex();
                const auto nit = aux.privNamesByEnc.find(encFunc);
                std::vector<std::string> names = nit == aux.privNamesByEnc.end() ? std::vector<std::string>{} : nit->second;
                if (names.empty()) return;
                const std::vector<std::vector<std::string>>& keys = keysFor(fileId, encFunc);
                const int nk = (int)keys.size();
                if (nk <= 1) return;
                std::vector<int> inputs;
                for (int i = 0; i < (int)fn->params.size(); ++i)
                    if (!fn->params[(size_t)i].output) inputs.push_back(i);
                // 各输入参数实际 typename（按需，只算被份键用到的）
                std::unordered_map<int, std::string> tnOf;
                const auto tnFor = [&](int pos) -> const std::string& {
                    const auto it = tnOf.find(pos);
                    if (it != tnOf.end()) return it->second;
                    const std::string v = loadFrom(slotAt(inputs[(size_t)pos]));
                    return tnOf.emplace(pos, callRt("typename", "%rp.Value " + v)).first->second;
                };
                std::string slot = std::to_string(nk - 1);   // 裸值文本，select 两操作数都须带类型
                for (int k = 0; k < nk - 1; ++k) {
                    std::string cond;
                    for (int q = 0; q < (int)inputs.size(); ++q) {
                        const std::string& want = keys[(size_t)k][(size_t)q];
                        if (want.empty()) continue;
                        const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, want, false);
                        const std::string lit = litConst(BasicKind::String, "", 0.0, false, want, sym);
                        const std::string eq = fresh();
                        line(eq + " = call i1 @rp.rt.cmp(i64 0, %rp.Value " + tnFor(q) + ", %rp.Value " + lit + ")");
                        if (cond.empty()) cond = eq;
                        else {
                            const std::string a2 = fresh();
                            line(a2 + " = and i1 " + cond + ", " + eq);
                            cond = a2;
                        }
                    }
                    if (cond.empty()) continue;
                    const std::string sel = fresh();
                    line(sel + " = select i1 " + cond + ", i64 " + std::to_string(k) + ", i64 " + slot);
                    slot = sel;
                }
                for (const std::string& nm : names) {
                    const std::string base = privateCellSymbol(fileId, encFunc, nm);
                    for (int k = 0; k < nk; ++k) {
                        ensureCell(base + "$k" + std::to_string(k), true);
                        ensureCell(base + "$ik" + std::to_string(k), true, true);
                    }
                    std::string ptr = "@" + base + "$k" + std::to_string(nk - 1);
                    std::string iptr = "@" + base + "$ik" + std::to_string(nk - 1);
                    for (int k = nk - 2; k >= 0; --k) {
                        const std::string eqk = fresh();
                        line(eqk + " = icmp eq i64 " + slot + ", " + std::to_string(k));
                        const std::string sel = fresh();
                        line(sel + " = select i1 " + eqk + ", ptr @" + base + "$k" + std::to_string(k) + ", ptr " + ptr);
                        ptr = sel;
                        const std::string seli = fresh();
                        line(seli + " = select i1 " + eqk + ", ptr @" + base + "$ik" + std::to_string(k) + ", ptr " + iptr);
                        iptr = seli;
                    }
                    privPtrByBase[base] = ptr;
                    privInitByBase[base] = iptr;
                }
            }
            bool sigNativeAbiFor(const std::string& sym, const FunctionDecl& fn) {
                if (fn.params.empty()) return false;
                const auto it = fnSigBySym.find(sym);
                if (it == fnSigBySym.end()) return false;
                const FnSig& sg = it->second;
                if (sg.inKinds.size() != fn.params.size()) return false;
                for (size_t i = 0; i < fn.params.size(); ++i) {
                    const CellKind k = fn.params[i].output ? sg.outKinds[i] : sg.inKinds[i];
                    if (k == CellKind::Dyn) return false;
                }
                return true;
            }
            void ensureFnDeclare(const std::string& sym, const FunctionDecl& fn) {
                if (ownSyms.count(sym) || !declaredSyms.insert(sym).second) return;
                computeKinds();
                const bool nativeAbi = sigNativeAbiFor(sym, fn);
                const FnSig* sg = nativeAbi ? &fnSigBySym[sym] : nullptr;
                std::string types;
                for (size_t i = 0; i < fn.params.size(); ++i) {
                    if (i) types += ", ";
                    if (nativeAbi && fn.params[i].output) {
                        CellInfo ci; ci.kind = sg->outKinds[i]; ci.typeName = sg->outTypes[i]; ci.shape = sg->outShapes[i];
                        types += tyForInfo(ci);
                    } else if (nativeAbi) {
                        CellInfo ci; ci.kind = sg->inKinds[i]; ci.typeName = sg->inTypes[i]; ci.shape = sg->inShapes[i];
                        types += tyForInfo(ci);
                    } else types += fn.params[i].output ? "ptr" : "%rp.Value";
                }
                pending += std::string(fn.exported ? "declare void @" : "declare hidden void @") + sym + "(" + types + ")\n";
            }
            // ---- 基本构造 ----
            std::string loadFrom(const std::string& ptr) {
                CellInfo info = infoForPtr(ptr);
                if (info.native()) {
                    TVal t = loadTyped(ptr, info);
                    return packToDyn(t, false);
                }
                const std::string t = fresh();
                line(t + " = load %rp.Value, ptr " + ptr);
                return t;
            }
            // 原生格直读（静态单类型：只有值本身，不经 %rp.Value）
            TVal loadNameTyped(const std::string& ptr) {
                CellInfo info = infoForPtr(ptr);
                if (info.native()) return loadTyped(ptr, info);
                const std::string t = fresh();
                line(t + " = load %rp.Value, ptr " + ptr);
                return makeDynT(t);
            }
            // 数值字面量常量文本解析（intConstText/litConst 形态）：供落格窄存储识别。
            // 只认带完整字段的常量结构体，字段 5 的类型码一并写回，避免窄存后 type() 读旧码。
            static bool literalIntParts(const std::string& v, long long& lo, long long& hi, long long& code) {
                const std::string pfx = "{ i64 3, i64 ";
                if (v.rfind(pfx, 0) != 0) return false;
                const size_t c1 = v.find(',', pfx.size());
                const size_t p2 = c1 == std::string::npos ? c1 : v.find("i64 ", c1 + 1);
                const size_t c2 = p2 == std::string::npos ? p2 : v.find(',', p2);
                const size_t p5 = v.rfind("i64 ");
                const size_t c5 = p5 == std::string::npos ? p5 : v.find(" }", p5);
                if (c1 == std::string::npos || c2 == std::string::npos || c5 == std::string::npos) return false;
                try {
                    lo = (long long)std::stoull(v.substr(pfx.size(), c1 - pfx.size()));
                    hi = (long long)std::stoull(v.substr(p2 + 4, c2 - (p2 + 4)));
                    code = (long long)std::stoull(v.substr(p5 + 4, c5 - (p5 + 4)));
                } catch (...) { return false; }
                return true;
            }
            static bool literalFloatParts(const std::string& v, std::string& dbl, long long& code) {
                const std::string pfx = "{ i64 4, i64 0, i64 0, double ";
                if (v.rfind(pfx, 0) != 0) return false;
                const size_t c1 = v.find(',', pfx.size());
                const size_t p5 = v.rfind("i64 ");
                const size_t c5 = p5 == std::string::npos ? p5 : v.find(" }", p5);
                if (c1 == std::string::npos || c5 == std::string::npos || v.find("ptr null", c1) == std::string::npos) return false;
                try { code = (long long)std::stoull(v.substr(p5 + 4, c5 - (p5 + 4))); } catch (...) { return false; }
                dbl = v.substr(pfx.size(), c1 - pfx.size());
                return !dbl.empty();
            }
            // 表达式静态类型可能含 string（含未知/空类型集）时才发引用计数增减；
            // 自有字符串以字段 2==1 标记、字符指针前 8 字节存引用计数，字面量/静态/共享值恒跳过。
            bool mayStr(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                if (ts.empty()) return true;
                for (const std::string& m : ts) if (m == "string") return true;
                return false;
            }
            void emitStrIncref(const std::string& v) {
                const std::string tg = fresh(), f2 = fresh(), pp = fresh(), c5 = fresh(), c1 = fresh(), cor = fresh();
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                line(tg + " = extractvalue %rp.Value " + v + ", 0");
                line(f2 + " = extractvalue %rp.Value " + v + ", 2");
                line(pp + " = extractvalue %rp.Value " + v + ", 4");
                line(c5 + " = icmp eq i64 " + tg + ", 5");
                line(c1 + " = icmp eq i64 " + f2 + ", 1");
                line(cor + " = and i1 " + c5 + ", " + c1);
                brIf(cor, Ldo, Ldone);
                block(Ldo);
                const std::string hp = fresh(), cnt = fresh(), nn = fresh();
                line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
                line(cnt + " = load i64, ptr " + hp);
                line(nn + " = add i64 " + cnt + ", 1");
                line("store i64 " + nn + ", ptr " + hp);
                br(Ldone);
                block(Ldone);
            }
            void emitStrDecrefVal(const std::string& v) {
                const std::string tg = fresh(), f2 = fresh(), pp = fresh(), c5 = fresh(), c1 = fresh(), cor = fresh();
                const std::string Ldo = freshLabel(), Lfree = freshLabel(), Ldone = freshLabel();
                line(tg + " = extractvalue %rp.Value " + v + ", 0");
                line(f2 + " = extractvalue %rp.Value " + v + ", 2");
                line(pp + " = extractvalue %rp.Value " + v + ", 4");
                line(c5 + " = icmp eq i64 " + tg + ", 5");
                line(c1 + " = icmp eq i64 " + f2 + ", 1");
                line(cor + " = and i1 " + c5 + ", " + c1);
                brIf(cor, Ldo, Ldone);
                block(Ldo);
                const std::string hp = fresh(), cnt = fresh(), nn = fresh(), is0 = fresh();
                line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
                line(cnt + " = load i64, ptr " + hp);
                line(nn + " = sub i64 " + cnt + ", 1");
                line("store i64 " + nn + ", ptr " + hp);
                line(is0 + " = icmp eq i64 " + nn + ", 0");
                brIf(is0, Lfree, Ldone);
                block(Lfree);
                line("call void @free(ptr " + hp + ")");
                br(Ldone);
                block(Ldone);
            }
            void emitStrDecrefSlot(const std::string& ptr) { emitStrDecrefVal(loadFrom(ptr)); }
            // 普通变量格的自有字符存储：局部槽在帧内（alloca），全局格在静态存储区（静态 arena bump，超限终止），与 C++ 内存模型一致（局部栈上、全局静态区、* 堆变量在堆）。
            // 存于此的字符串值以字段 2==2 标记；容量只增，空间不足时倍增扩容，
            // 全局旧块留在静态区（bump 不回收）、局部旧块随帧回收。定位不到存储的格（临时格/select 格/输出形参格）走既有路径原样。
            struct Comp { std::string buf, cap; bool local = false; };
            void ensureCompanionFor(const std::string& sym) {
                const bool owned = ownCellSyms.count(sym) != 0;
                if (declaredSyms.insert(sym + "$sb").second)
                    pending += "@" + sym + "$sb = " + (owned ? "global ptr null, align 8\n" : "external global ptr\n");
                if (declaredSyms.insert(sym + "$sc").second)
                    pending += "@" + sym + "$sc = " + (owned ? "global i64 0, align 8\n" : "external global i64\n");
                // 普通全局/块变量字符存储的静态存储区：全局变量位置与 C++ 内存模型一致在静态区，
                // 不走堆。linkonce_odr 使多翻译单元合并为一份 8MiB 静态 arena（与默认栈上限同量级）；
                // bump 分配超限即写空指针终止（与栈溢出同效果），绝不 malloc 转堆继续跑。
                if (declaredSyms.insert("rpArena$mem").second)
                    pending += "@rpArena$mem = linkonce_odr global [8388608 x i8] zeroinitializer, align 8\n";
                if (declaredSyms.insert("rpArena$off").second)
                    pending += "@rpArena$off = linkonce_odr global i64 0, align 8\n";
            }
            bool compOf(const std::string& ptr, Comp& c) {
                if (!ptr.empty() && ptr[0] == '@') {
                    const std::string sym = ptr.substr(1);
                    ensureCompanionFor(sym);
                    c = Comp{"@" + sym + "$sb", "@" + sym + "$sc", false};
                    return true;
                }
                if (ptr.size() >= 3 && ptr[0] == '%' && ptr[1] == 's') {
                    bool digits = true;
                    for (size_t i = 2; i < ptr.size(); ++i) if (ptr[i] < '0' || ptr[i] > '9') digits = false;
                    if (digits) {
                        const int idx = std::stoi(ptr.substr(2));
                        if (idx >= 0 && idx < (int)compBufPtr.size() && !compBufPtr[(size_t)idx].empty()) {
                            c = Comp{compBufPtr[(size_t)idx], compCapPtr[(size_t)idx], true};
                            return true;
                        }
                    }
                }
                return false;
            }
            // 按需扩容并返回自有字符存储（当前块停在汇合块，可直接续写）
            std::string emitAcquireBuf(const Comp& c, const std::string& need) {
                const std::string cap = fresh(), tight = fresh();
                const std::string Lgrow = freshLabel(), Luse = freshLabel(), Ljoin = freshLabel();
                line(cap + " = load i64, ptr " + c.cap);
                line(tight + " = icmp ugt i64 " + need + ", " + cap);
                brIf(tight, Lgrow, Luse);
                block(Lgrow);
                const std::string cap2 = fresh(), gt = fresh(), nc0 = fresh(), small = fresh(), ncap = fresh();
                line(cap2 + " = mul i64 " + cap + ", 2");
                line(gt + " = icmp ugt i64 " + need + ", " + cap2);
                line(nc0 + " = select i1 " + gt + ", i64 " + need + ", i64 " + cap2);
                line(small + " = icmp ult i64 " + nc0 + ", 16");
                line(ncap + " = select i1 " + small + ", i64 16, i64 " + nc0);
                const std::string nb = fresh();
                std::string growPred = Lgrow;
                if (c.local) {
                    line(nb + " = alloca i8, i64 " + ncap);
                } else {
                    // 静态存储区 bump 分配（全局普通变量）；原子推进偏移，超限写空终止。
                    const std::string a1 = fresh(), nal = fresh(), offOld = fresh(), offNew = fresh(), ovf = fresh();
                    const std::string Lok = freshLabel(), Ltrap = freshLabel();
                    line(a1 + " = add i64 " + ncap + ", 15");
                    line(nal + " = and i64 " + a1 + ", -16");
                    line(offOld + " = atomicrmw add ptr @rpArena$off, i64 " + nal + " seq_cst, align 8");
                    line(offNew + " = add i64 " + offOld + ", " + nal);
                    line(ovf + " = icmp ugt i64 " + offNew + ", 8388608");
                    brIf(ovf, Ltrap, Lok);
                    block(Ltrap);
                    line("store volatile i8 0, ptr null");
                    line("unreachable");
                    block(Lok);
                    growPred = Lok;
                    line(nb + " = getelementptr inbounds [8388608 x i8], ptr @rpArena$mem, i64 0, i64 " + offOld);
                }
                line("store i64 " + ncap + ", ptr " + c.cap);
                line("store ptr " + nb + ", ptr " + c.buf);
                br(Ljoin);
                block(Luse);
                const std::string ob = fresh();
                line(ob + " = load ptr, ptr " + c.buf);
                br(Ljoin);
                block(Ljoin);
                const std::string res = fresh();
                line(res + " = phi ptr [ " + nb + ", %" + growPred + " ], [ " + ob + ", %" + Luse + " ]");
                return res;
            }
            std::string emitStrBufValue(const std::string& buf, const std::string& len) {
                const std::string t0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh();
                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 2, 2");
                line(t2 + " = insertvalue %rp.Value " + t1 + ", ptr " + buf + ", 4");
                line(t3 + " = insertvalue %rp.Value " + t2 + ", i64 " + len + ", 5");
                return t3;
            }
            // 字段 2==2 的值离开普通变量格（进堆上结构）前转成堆副本；其余值经 deepcopy
            // 原样返回（字段 2==1 时 deepcopy 已增引用），结果登记为新产值，调用方不再增减。
            std::string emitStrEscapeCopy(const std::string& v) {
                const std::string tg = fresh(), f2 = fresh(), c5 = fresh(), c2 = fresh(), cor = fresh();
                const std::string Ldo = freshLabel(), Ldone = freshLabel();
                const std::string prev = curBlock;
                line(tg + " = extractvalue %rp.Value " + v + ", 0");
                line(f2 + " = extractvalue %rp.Value " + v + ", 2");
                line(c5 + " = icmp eq i64 " + tg + ", 5");
                line(c2 + " = icmp eq i64 " + f2 + ", 2");
                line(cor + " = and i1 " + c5 + ", " + c2);
                brIf(cor, Ldo, Ldone);
                block(Ldo);
                const std::string r = callRt("deepcopy", "%rp.Value " + v);
                br(Ldone);
                block(Ldone);
                const std::string res = fresh();
                line(res + " = phi %rp.Value [ " + r + ", %" + Ldo + " ], [ " + v + ", %" + prev + " ]");
                freshStr.insert(res);
                return res;
            }
            void storeTo(const std::string& ptr, const std::string& val, bool needCopy = true, int valExpr = -1, bool noStrRef = false, bool compOk = true) {
                // 原生格（静态单类型）：动态值转换后按原生类型存储（值语义副本规则同动态格）
                {
                    CellInfo tinfo = infoForPtr(ptr);
                    if (tinfo.native()) {
                        TVal in = convertNativeToInfo(makeDynT(val), tinfo);
                        if (freshStr.count(val)) {
                            // 新产临时值归属权转移（同旧路径 freshTmp 移动语义）：aux=1 时 storeTyped 不增引用
                            if (tinfo.kind == CellKind::Str) { in.aux = 1; freshTypedStr.insert(in.v); }
                            if (tinfo.kind == CellKind::Bytes) {
                                // %rp.Value 无自有标志：重建 own=1 视图走移动支，覆写时基址才会被释放
                                const std::string bp = extractField("%rp.Bytes", in.v, 0);
                                const std::string bo = extractField("%rp.Bytes", in.v, 1);
                                const std::string bl = extractField("%rp.Bytes", in.v, 2);
                                in = makeBytesFromParts(bp, bo, bl, "1", 1);
                                freshTypedBytes.insert(in.v);
                            }
                        }
                        storeTyped(ptr, in, tinfo, valExpr, false);
                        return;
                    }
                }
                // 数值打包值窄存储：int 只写 tag/lo/hi、float 只写 tag/double（其余字段不经 tag 分派不读），
                // 避免整结构体存储被后端拆成"逐轮 memset 常量尾部"。数值无深拷贝对象，直通等价。
                if (const auto iit = intPairOf.find(val); iit != intPairOf.end()) {
                    const std::string g0 = fresh(), g1 = fresh(), g2 = fresh();
                    line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                    line(g1 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 1");
                    line(g2 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 2");
                    line("store i64 3, ptr " + g0);
                    line("store i64 " + iit->second.first + ", ptr " + g1);
                    line("store i64 " + iit->second.second + ", ptr " + g2);
                    return;
                }
                if (const auto fit = floatDblOf.find(val); fit != floatDblOf.end()) {
                    const std::string g0 = fresh(), g3 = fresh();
                    line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                    line(g3 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 3");
                    line("store i64 4, ptr " + g0);
                    line("store double " + fit->second + ", ptr " + g3);
                    return;
                }
                // 数值字面量同走窄存储：整结构体存储会在优化后变成逐轮 memset 常量尾部
                // （var_div_loop 里 d=3 的重置支实测如此）；类型码字段一并写入。
                {
                    long long llo = 0, lhi = 0, lcode = 0;
                    if (literalIntParts(val, llo, lhi, lcode)) {
                        const std::string g0 = fresh(), g1 = fresh(), g2 = fresh(), g5 = fresh();
                        line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                        line(g1 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 1");
                        line(g2 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 2");
                        line(g5 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 5");
                        line("store i64 3, ptr " + g0);
                        line("store i64 " + std::to_string(llo) + ", ptr " + g1);
                        line("store i64 " + std::to_string(lhi) + ", ptr " + g2);
                        line("store i64 " + std::to_string(lcode) + ", ptr " + g5);
                        return;
                    }
                    std::string ldbl;
                    long long lcode2 = 0;
                    if (literalFloatParts(val, ldbl, lcode2)) {
                        const std::string g0 = fresh(), g3 = fresh(), g5 = fresh();
                        line(g0 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 0");
                        line(g3 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 3");
                        line(g5 + " = getelementptr inbounds %rp.Value, ptr " + ptr + ", i64 0, i32 5");
                        line("store i64 4, ptr " + g0);
                        line("store double " + ldbl + ", ptr " + g3);
                        line("store i64 " + std::to_string(lcode2) + ", ptr " + g5);
                        return;
                    }
                }
                // 值语义：落格即副本（字节串/元组深拷贝，其余直通）；旧路径无运行时不挂钩。
                // needCopy=false：值静态类型不可能为 bytes/tuple（deepcopy 恒直通），或值为 none 零值。
                // 自有字符串落格增引用、覆写递减旧值（归零释放）；新产临时值为移动不增。
                {
                    const bool freshTmp = freshStr.count(val) != 0;
                    const bool strRef = !noStrRef && (freshTmp || mayStr(valExpr));
                    // 常量结构体文本（字面量/布尔/tagConst）字段 2 恒 0、恒非自有：增减皆跳过；
                    // 带 free 的递减分支留在循环里会毒化全局格提升与常量折叠。覆写含自有串的格
                    // 至多漏释放、绝不误释放（字面量覆写路径漏释放属安全侧）。
                    const bool neverOwn = val.rfind("{ i64 ", 0) == 0;
                    std::string v = val;
                    bool copied = false;
                    if (pf->hasExprLayer() && needCopy && val != "zeroinitializer") {
                        v = callRt("deepcopy", "%rp.Value " + val);
                        copied = true;
                    }
                    // 带自有存储的字符串值（字段 2==2）落有存储的普通格：字符写入目标自己的
                    // 存储区（扩容感知），结果仍标记字段 2==2；其余值走既有增减引用路径。
                    // 增引用（仅普通路径）先于减旧值，别名自赋值安全。
                    Comp comp;
                    const bool compTried = compOk && !noStrRef && !copied && mayStr(valExpr) && compOf(ptr, comp);
                    if (compTried) {
                        const std::string tg = fresh(), f2 = fresh(), srcp = fresh(), len = fresh();
                        const std::string c5 = fresh(), c2 = fresh(), cor = fresh();
                        const std::string Lcp = freshLabel(), Lplain = freshLabel(), Ldone = freshLabel();
                        line(tg + " = extractvalue %rp.Value " + v + ", 0");
                        line(f2 + " = extractvalue %rp.Value " + v + ", 2");
                        line(srcp + " = extractvalue %rp.Value " + v + ", 4");
                        line(len + " = extractvalue %rp.Value " + v + ", 5");
                        line(c5 + " = icmp eq i64 " + tg + ", 5");
                        line(c2 + " = icmp eq i64 " + f2 + ", 2");
                        line(cor + " = and i1 " + c5 + ", " + c2);
                        brIf(cor, Lcp, Lplain);
                        block(Lplain);
                        if (strRef) {
                            if (!copied && !freshTmp && !neverOwn) emitStrIncref(val);
                            if (!neverOwn) emitStrDecrefSlot(ptr);
                        }
                        const std::string predPlain = curBlock;
                        br(Ldone);
                        block(Lcp);
                        if (!neverOwn) emitStrDecrefSlot(ptr);
                        const std::string buf = emitAcquireBuf(comp, len);
                        const std::string nz = fresh(), Lmv = freshLabel(), LmvEnd = freshLabel();
                        line(nz + " = icmp ne i64 " + len + ", 0");
                        brIf(nz, Lmv, LmvEnd);
                        block(Lmv);
                        line("call ptr @memmove(ptr " + buf + ", ptr " + srcp + ", i64 " + len + ")");
                        br(LmvEnd);
                        block(LmvEnd);
                        const std::string nv = emitStrBufValue(buf, len);
                        const std::string predCp = curBlock;
                        br(Ldone);
                        block(Ldone);
                        const std::string res = fresh();
                        line(res + " = phi %rp.Value [ " + nv + ", %" + predCp + " ], [ " + v + ", %" + predPlain + " ]");
                        v = res;
                    } else if (strRef) {
                        if (!copied && !freshTmp && !neverOwn) emitStrIncref(val);
                        if (!neverOwn) emitStrDecrefSlot(ptr);
                    }
                    line("store %rp.Value " + v + ", ptr " + ptr);
                }
            }
            // 输入参数落格：只有 bytes/tuple 需要自有副本（值语义），其余标签直存。
            // rt.deepcopy 是递归运行时函数，后端不内联，逐调用无条件调用会留在循环里；
            // 这里按实际标签只在 6/7 时调用，调用点不再预拷贝（副本只做一份）。
            void storeInputParam(const std::string& ptr, const std::string& val) {
                {
                    CellInfo tinfo = infoForPtr(ptr);
                    if (tinfo.native()) {
                        TVal in = convertNativeToInfo(makeDynT(val), tinfo);
                        if (freshStr.count(val)) {
                            if (tinfo.kind == CellKind::Str) { in.aux = 1; freshTypedStr.insert(in.v); }
                            if (tinfo.kind == CellKind::Bytes) {
                                const std::string bp = extractField("%rp.Bytes", in.v, 0);
                                const std::string bo = extractField("%rp.Bytes", in.v, 1);
                                const std::string bl = extractField("%rp.Bytes", in.v, 2);
                                in = makeBytesFromParts(bp, bo, bl, "1", 1);
                                freshTypedBytes.insert(in.v);
                            }
                        }
                        storeTyped(ptr, in, tinfo, -1, false);
                        return;
                    }
                }
                if (!pf || !pf->hasExprLayer() || val == "zeroinitializer") { storeTo(ptr, val, false, -1, false, false); return; }
                const std::string tg = fresh(), c6 = fresh(), c7 = fresh(), cor = fresh();
                const std::string Lcopy = freshLabel(), Lstore = freshLabel(), Ljoin = freshLabel();
                line(tg + " = extractvalue %rp.Value " + val + ", 0");
                line(c6 + " = icmp eq i64 " + tg + ", 6");
                line(c7 + " = icmp eq i64 " + tg + ", 7");
                line(cor + " = or i1 " + c6 + ", " + c7);
                brIf(cor, Lcopy, Lstore);
                block(Lcopy);
                const std::string v = callRt("deepcopy", "%rp.Value " + val);
                line("store %rp.Value " + v + ", ptr " + ptr);
                br(Ljoin);
                block(Lstore);
                storeTo(ptr, val, false, -1, false, false);
                br(Ljoin);
                block(Ljoin);
            }
            std::string callRt(const std::string& name, const std::string& args) {
                const std::string t = fresh();
                line(t + " = call %rp.Value @rp.rt." + name + "(" + args + ")");
                return t;
            }
            // 新产缓冲的运行时调用（concat/repeat/inc1/append）：结果登记为自有字符串临时值。
            std::string freshRt(const std::string& name, const std::string& args) {
                const std::string t = callRt(name, args);
                freshStr.insert(t);
                return t;
            }
            std::string truthy(const std::string& v) {
                const std::string t = callRt("tobool", "%rp.Value " + v);
                const std::string tg = fresh();
                line(tg + " = extractvalue %rp.Value " + t + ", 0");
                const std::string c = fresh();
                line(c + " = icmp eq i64 " + tg + ", 2");
                return c;
            }
            std::string boolFromCond(const std::string& c) {
                const std::string t = fresh();
                line(t + " = select i1 " + c + ", i64 2, i64 1");
                const std::string v = fresh();
                line(v + " = insertvalue %rp.Value zeroinitializer, i64 " + t + ", 0");
                return v;
            }
            // 静态类型不可能含 bytes/tuple 时 deepcopy 恒直通（见 @rp.rt.deepcopy），落格免调用。
            bool typeNeedsCopy(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                if (ts.empty()) return true;
                for (const std::string& m : ts)
                    if (m == "bytes" || m == "tuple") return true;
                return false;
            }
            // 条件真值：比较表达式（标签恒 1/2）与单成员 int-64（lo|hi!=0）可内联判定，免 rt.tobool 调用，
            // 与 tobool 定义逐项一致；其余走通用 truthy。
            std::string truthyExpr(int idx, const std::string& v) {
                if (idx >= 0 && idx < (int)pf->exprs.size()) {
                    const Expr& e = pf->exprs[(size_t)idx];
                    if (e.kind == ExprKind::Compare) {
                        const std::string tg = fresh(), c = fresh();
                        line(tg + " = extractvalue %rp.Value " + v + ", 0");
                        line(c + " = icmp eq i64 " + tg + ", 2");
                        return c;
                    }
                    if (isBoolTypeSet(idx)) {
                        // bool 值即标签本身（2 真 1 假），真值 = tag==2，与 rt.tobool 逐项一致
                        const std::string tg = fresh(), c = fresh();
                        line(tg + " = extractvalue %rp.Value " + v + ", 0");
                        line(c + " = icmp eq i64 " + tg + ", 2");
                        return c;
                    }
                    if (isFloat64TypeSet(idx)) {
                        const std::string d = fresh(), c = fresh();
                        line(d + " = extractvalue %rp.Value " + v + ", 3");
                        line(c + " = fcmp une double " + d + ", 0.000000e+00");
                        return c;
                    }
                    if (isInt64TypeSet(idx)) {
                        const std::string lo = fresh(), hi = fresh(), u = fresh(), c = fresh();
                        line(lo + " = extractvalue %rp.Value " + v + ", 1");
                        line(hi + " = extractvalue %rp.Value " + v + ", 2");
                        line(u + " = or i64 " + lo + ", " + hi);
                        line(c + " = icmp ne i64 " + u + ", 0");
                        return c;
                    }
                }
                return truthy(v);
            }
            // 表达式的 bool 标签（1/2）：And/Or 右操作数免 tobool 调用（口径同 truthyExpr）。
            std::string boolTagOf(int idx, const std::string& v) {
                if (idx >= 0 && idx < (int)pf->exprs.size()) {
                    const Expr& e = pf->exprs[(size_t)idx];
                    if (e.kind == ExprKind::Compare) {
                        const std::string tg = fresh();
                        line(tg + " = extractvalue %rp.Value " + v + ", 0");
                        return tg;
                    }
                    if (isBoolTypeSet(idx)) {
                        const std::string tg = fresh();
                        line(tg + " = extractvalue %rp.Value " + v + ", 0");
                        return tg;
                    }
                    if (isFloat64TypeSet(idx)) {
                        const std::string d = fresh(), nz = fresh(), tg = fresh();
                        line(d + " = extractvalue %rp.Value " + v + ", 3");
                        line(nz + " = fcmp une double " + d + ", 0.000000e+00");
                        line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                        return tg;
                    }
                    if (isInt64TypeSet(idx)) {
                        const std::string lo = fresh(), hi = fresh(), u = fresh(), nz = fresh(), tg = fresh();
                        line(lo + " = extractvalue %rp.Value " + v + ", 1");
                        line(hi + " = extractvalue %rp.Value " + v + ", 2");
                        line(u + " = or i64 " + lo + ", " + hi);
                        line(nz + " = icmp ne i64 " + u + ", 0");
                        line(tg + " = select i1 " + nz + ", i64 2, i64 1");
                        return tg;
                    }
                }
                const std::string t = callRt("tobool", "%rp.Value " + v);
                const std::string tg = fresh();
                line(tg + " = extractvalue %rp.Value " + t + ", 0");
                return tg;
            }
            void shiftWriteback(const Expr& e, const std::string& v) {
                if (e.a >= 0 && e.a < (int)pf->exprs.size()) {
                    const Expr& le = pf->exprs[(size_t)e.a];
                    if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index)
                        storeToExpr(e.a, v);
                }
            }
            std::string binopCall(int code, const std::string& a, const std::string& b, int mode = 0) {
                const std::string t = callRt("binop", "i64 " + std::to_string(code) + ", %rp.Value " + a + ", %rp.Value " + b + ", i64 " + std::to_string(mode));
                freshStr.insert(t);   // 字符串结果恒新产（concat/repeat）；数值结果登记无副作用
                return t;
            }
            // 静态单成员 int-64 表达式的内联快路径：il/ih 合并为 i128 运算、结果回.pack；
            // 超 i128 整除/模与变量除数除零走回退块；加减乘超 i128 为模 2^128 回绕（与 rt.binop 一致）。
            bool isInt64TypeSet(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                return ts.size() == 1 && ts[0] == "int-64";
            }
            bool isFloat64TypeSet(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                return ts.size() == 1 && ts[0] == "float-64";
            }
            bool isStringTypeSet(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                return ts.size() == 1 && ts[0] == "string";
            }
            bool isBytesTypeSet(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                return ts.size() == 1 && ts[0] == "bytes";
            }
            bool isBoolTypeSet(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
                return ts.size() == 1 && ts[0] == "bool";
            }
            // rt.cmp 的 ord 口径（-1/0/1）落比较码：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
            std::string cmpFromOrd(int code, const std::string& ord) {
                const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                const std::string t = fresh();
                line(t + " = icmp " + pred + " i64 " + ord + ", 0");
                return t;
            }
            // string 单成员相加内联：malloc(总长)+两次 memcpy 打包（tag=5），与 rt.concat 本体一致，
            // 免经 rt.binop 分发的调用；空串守卫逐字对齐 rt.concat（长度 0 不 memcpy）。
            std::string fastStringConcat(const std::string& av, const std::string& bv) {
                const std::string pa = fresh(), la = fresh(), pb = fresh(), lb = fresh(), tot = fresh(), buf = fresh();
                line(pa + " = extractvalue %rp.Value " + av + ", 4");
                line(la + " = extractvalue %rp.Value " + av + ", 5");
                line(pb + " = extractvalue %rp.Value " + bv + ", 4");
                line(lb + " = extractvalue %rp.Value " + bv + ", 5");
                line(tot + " = add i64 " + la + ", " + lb);
                const std::string sz = fresh(), base = fresh(), bufp = fresh();
                line(sz + " = add i64 " + tot + ", 8");
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                const std::string Lca = fresh(), Lsa = fresh(), Lcb = fresh(), Ljoin = fresh(), za = fresh(), zb = fresh();
                line(za + " = icmp eq i64 " + la + ", 0");
                line("br i1 " + za + ", label " + Lsa + ", label " + Lca);
                block(Lca.substr(1));
                line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + la + ")");
                line("br label " + Lsa);
                block(Lsa.substr(1));
                const std::string dst = fresh();
                line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + la);
                line(zb + " = icmp eq i64 " + lb + ", 0");
                line("br i1 " + zb + ", label " + Ljoin + ", label " + Lcb);
                block(Lcb.substr(1));
                line("call ptr @memcpy(ptr " + dst + ", ptr " + pb + ", i64 " + lb + ")");
                line("br label " + Ljoin);
                block(Ljoin.substr(1));
                const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                line(t1 + " = insertvalue %rp.Value " + t0 + ", ptr " + bufp + ", 4");
                const std::string t1b = fresh();
                line(t1b + " = insertvalue %rp.Value " + t1 + ", i64 1, 2");
                line(t2 + " = insertvalue %rp.Value " + t1b + ", i64 " + tot + ", 5");
                freshStr.insert(t2);
                return t2;
            }
            // 字面量字符串折叠：左操作数/操作数全为字符串字面量（或整数计数字面量）时，
            // 结果在编译期建成只读常量，与 rt.concat/rt.repeat 的运行时结果逐字节一致。
            // 长度上限防编译期爆炸；超限回退运行时路径（不改变语义）。
            static constexpr size_t kFoldStrMax = 1u << 20;
            bool literalStringOf(int idx, std::string& out) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::String) return false;
                out = e.textValue;
                return true;
            }
            bool literalInt64Of(int idx, long long& out) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
                uint64_t lo = 0, hi = 0;
                if (!splitI128Text(e.intText.empty() ? "0" : e.intText, lo, hi)) return false;
                const unsigned long long signExt = (long long)lo < 0 ? ~0ULL : 0ULL;
                if (hi != signExt) return false;
                out = (long long)lo;
                return true;
            }
            std::string foldedStringConst(const std::string& text) {
                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, text, false);
                return litConst(BasicKind::String, "", 0.0, false, text, sym);
            }
            // 编译期常量整数求值（当前文件）：字面量，或 constIntByKey 中唯一字面量赋值且无写回的格/槽名。
            bool constIntOfExpr(int idx, long long& out) {
                if (idx < 0 || !pf || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Int) {
                    uint64_t lo = 0, hi = 0;
                    if (!splitI128Text(e.intText.empty() ? "0" : e.intText, lo, hi)) return false;
                    const unsigned long long signExt = (long long)lo < 0 ? ~0ULL : 0ULL;
                    if (hi != signExt) return false;
                    out = (long long)lo;
                    return true;
                }
                if (e.kind == ExprKind::Name && !e.bindModule && !e.bindFuncOnly) {
                    std::string key;
                    if (isLocalish(e.bindKind) && e.bindParam >= 0)
                        key = std::to_string(fileId) + ":" + std::to_string(e.encFunc) + ":" + std::to_string(e.bindParam);
                    else if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                             e.bindKind == VarBinding::PrivateGlobal) {
                        const std::string nm = !e.bindCellName.empty() ? e.bindCellName
                            : (e.parts.empty() ? std::string() : e.parts.back());
                        const int cf = e.bindKind == VarBinding::PrivateGlobal
                            ? (e.bindFile >= 0 ? e.bindFile : fileId) : e.bindFile;
                        key = cellSymbol(e.bindKind, e.bindScope, cf, e.bindBlock, nm, fileId, e.encFunc);
                    }
                    if (key.empty()) return false;
                    const auto it = constIntByKey.find(key);
                    if (it == constIntByKey.end()) return false;
                    out = it->second;
                    return true;
                }
                return false;
            }
            // 编译期已知内容求值（当前文件）：字面量、拼接、单 ↑ 重复/追加、自重复。
            // 语义与 emitArrowSeg 折叠路径逐字一致（↑ 接整数再追加 cnt 份、接字符串拼接、
            // 无右操作数自重复一份、空串自重复成一个空格）。
            bool constStringOfExpr(int idx, std::string& out) {
                if (idx < 0 || !pf || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::String) {
                    out = e.textValue;
                    return true;
                }
                if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && e.a >= 0 && e.b >= 0) {
                    std::string L, R;
                    if (!constStringOfExpr(e.a, L) || !constStringOfExpr(e.b, R)) return false;
                    if (L.size() + R.size() > kFoldStrMax) return false;
                    out = L + R;
                    return true;
                }
                if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.a >= 0) {
                    std::string base;
                    if (!constStringOfExpr(e.a, base)) return false;
                    if (e.b < 0) {
                        out = base.empty() ? std::string(" ") : base + base;
                        return out.size() <= kFoldStrMax;
                    }
                    long long n = 0;
                    if (constIntOfExpr(e.b, n)) {
                        if (n < 0) return false;
                        const __int128 tot = (__int128)base.size() * (n + 1);
                        if (tot > (__int128)kFoldStrMax) return false;
                        out.clear();
                        for (long long i = 0; i <= n; ++i) out += base;
                        return true;
                    }
                    std::string rhs;
                    if (constStringOfExpr(e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax) {
                        out = base + rhs;
                        return true;
                    }
                    return false;
                }
                return false;
            }
            // 静态 string 重复内联：与 rt.repeat 本体一致（cnt<0 得空串）。
            // 省 rt.binop 标签分派与一层调用；addOne 为箭头 ↑ 语义（原串保留再追加 cnt 份）。
            std::string fastStringRepeat(const std::string& av, const std::string& cntVal, bool addOne) {
                const std::string pa = fresh(), la = fresh(), cnt0 = fresh();
                line(pa + " = extractvalue %rp.Value " + av + ", 4");
                line(la + " = extractvalue %rp.Value " + av + ", 5");
                line(cnt0 + " = extractvalue %rp.Value " + cntVal + ", 1");
                std::string cnt = cnt0;
                if (addOne) {
                    cnt = fresh();
                    line(cnt + " = add i64 " + cnt0 + ", 1");
                }
                const std::string Lzero = freshLabel(), Lgo = freshLabel();
                const std::string Lloop = freshLabel(), Lbody = freshLabel(), Lcopy = freshLabel(), Lnext = freshLabel();
                const std::string Ldone = freshLabel(), Ljoin = freshLabel();
                const std::string neg = fresh();
                line(neg + " = icmp slt i64 " + cnt + ", 0");
                brIf(neg, Lzero, Lgo);
                block(Lzero);
                const std::string vz = fresh();
                line(vz + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                br(Ljoin);
                block(Lgo);
                const std::string tot = fresh(), buf = fresh();
                const std::string sz = fresh(), base = fresh(), bufp = fresh();
                line(tot + " = mul i64 " + la + ", " + cnt);
                line(sz + " = add i64 " + tot + ", 8");
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                br(Lloop);
                block(Lloop);
                const std::string i = fresh(), i2 = fresh(), done = fresh();
                line(i + " = phi i64 [ 0, %" + Lgo + " ], [ " + i2 + ", %" + Lnext + " ]");
                line(done + " = icmp eq i64 " + i + ", " + cnt);
                brIf(done, Ldone, Lbody);
                block(Lbody);
                const std::string off = fresh(), dst = fresh(), la0 = fresh();
                line(off + " = mul i64 " + i + ", " + la);
                line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + off);
                line(la0 + " = icmp eq i64 " + la + ", 0");
                brIf(la0, Lnext, Lcopy);
                block(Lcopy);
                line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + la + ")");
                br(Lnext);
                block(Lnext);
                line(i2 + " = add i64 " + i + ", 1");
                br(Lloop);
                block(Ldone);
                const std::string v0 = fresh(), v1 = fresh(), v2 = fresh();
                line(v0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                line(v1 + " = insertvalue %rp.Value " + v0 + ", ptr " + bufp + ", 4");
                const std::string v1b = fresh();
                line(v1b + " = insertvalue %rp.Value " + v1 + ", i64 1, 2");
                line(v2 + " = insertvalue %rp.Value " + v1b + ", i64 " + tot + ", 5");
                br(Ljoin);
                block(Ljoin);
                const std::string res = fresh();
                line(res + " = phi %rp.Value [ " + vz + ", %" + Lzero + " ], [ " + v2 + ", %" + Ldone + " ]");
                freshStr.insert(res);
                return res;
            }
            // 无右操作数 ↑ 的字符串自重复：空串成一个空格（02 篇），其余两份直写。
            std::string fastStringSelfRepeat(const std::string& av) {
                const std::string pa = fresh(), len = fresh(), is0 = fresh();
                const std::string Lspace = freshLabel(), Lgo = freshLabel(), Ljoin = freshLabel();
                line(pa + " = extractvalue %rp.Value " + av + ", 4");
                line(len + " = extractvalue %rp.Value " + av + ", 5");
                line(is0 + " = icmp eq i64 " + len + ", 0");
                brIf(is0, Lspace, Lgo);
                block(Lspace);
                const std::string sp = fresh(), s0 = fresh(), s1 = fresh(), s2 = fresh();
                line(sp + " = getelementptr inbounds [1 x i8], ptr @.rp.s.space, i64 0, i64 0");
                line(s0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                line(s1 + " = insertvalue %rp.Value " + s0 + ", ptr " + sp + ", 4");
                line(s2 + " = insertvalue %rp.Value " + s1 + ", i64 1, 5");
                br(Ljoin);
                block(Lgo);
                const std::string buf = fresh(), tot = fresh(), dst = fresh();
                const std::string v0 = fresh(), v1 = fresh(), v2 = fresh();
                line(tot + " = mul i64 " + len + ", 2");
                const std::string sz = fresh(), base = fresh(), bufp = fresh();
                line(sz + " = add i64 " + tot + ", 8");
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + len + ")");
                line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + len);
                line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + len + ")");
                line(v0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                line(v1 + " = insertvalue %rp.Value " + v0 + ", ptr " + bufp + ", 4");
                const std::string v1b = fresh();
                line(v1b + " = insertvalue %rp.Value " + v1 + ", i64 1, 2");
                line(v2 + " = insertvalue %rp.Value " + v1b + ", i64 " + tot + ", 5");
                br(Ljoin);
                block(Ljoin);
                const std::string res = fresh();
                line(res + " = phi %rp.Value [ " + s2 + ", %" + Lspace + " ], [ " + v2 + ", %" + Lgo + " ]");
                freshStr.insert(res);
                return res;
            }
            // float-64 单成员内联：字段 3 (double) 直接 fadd/fsub/fmul/fdiv 打包（tag=4）;
            // IEEE 语义与 rt.binop 浮点分支一致（除零得 inf/nan、溢出得 inf、-0.0 保留）。
            std::string fastFloatBinop(int code, const std::string& av, const std::string& bv) {
                const char* iop = code == 0 ? "fadd" : code == 1 ? "fsub" : code == 2 ? "fmul" : "fdiv";
                const std::string ad = fresh(), bd = fresh(), r = fresh(), t0 = fresh(), t1 = fresh();
                line(ad + " = extractvalue %rp.Value " + av + ", 3");
                line(bd + " = extractvalue %rp.Value " + bv + ", 3");
                line(r + " = " + iop + " double " + ad + ", " + bd);
                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 4, 0");
                line(t1 + " = insertvalue %rp.Value " + t0 + ", double " + r + ", 3");
                floatDblOf[t1] = r;
                return t1;
            }
            std::string valToI128(const std::string& v) {
                const std::string lo = fresh(), hi = fresh(), hx = fresh(), hs = fresh(), lx = fresh(), r = fresh();
                line(lo + " = extractvalue %rp.Value " + v + ", 1");
                line(hi + " = extractvalue %rp.Value " + v + ", 2");
                line(hx + " = zext i64 " + hi + " to i128");
                line(hs + " = shl i128 " + hx + ", 64");
                line(lx + " = zext i64 " + lo + " to i128");
                line(r + " = or i128 " + hs + ", " + lx);
                return r;
            }
            std::string packInt128(const std::string& v128) {
                const std::string hiT = fresh(), lo = fresh(), hi = fresh(), t0 = fresh(), t1 = fresh(), t2 = fresh();
                line(hiT + " = ashr i128 " + v128 + ", 64");
                line(lo + " = trunc i128 " + v128 + " to i64");
                line(hi + " = trunc i128 " + hiT + " to i64");
                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 3, 0");
                line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + lo + ", 1");
                line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 " + hi + ", 2");
                intPairOf[t2] = {lo, hi};
                return t2;
            }
            // i64 结果直接打包（tag=3、hi=符号扩展），免 i128 合并/拆分（fit 路径与整除/模结果域）。
            std::string packInt64(const std::string& lo64) {
                const std::string hi = fresh(), t0 = fresh(), t1 = fresh(), t2 = fresh();
                line(hi + " = ashr i64 " + lo64 + ", 63");
                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 3, 0");
                line(t1 + " = insertvalue %rp.Value " + t0 + ", i64 " + lo64 + ", 1");
                line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 " + hi + ", 2");
                intPairOf[t2] = {lo64, hi};
                return t2;
            }
            // 字面量整数（intConstText 的结构体常量文本）解析：值在 i64 内且非零时返回真。
            // 常量除数可免除数侧检查与"安全除数"select，让后端把 sdiv/srem 化为乘法魔数。
            static bool constInt64Of(const std::string& v, long long& out) {
                const std::string pfx = "{ i64 3, i64 ";
                if (v.rfind(pfx, 0) != 0) return false;
                const size_t pos = pfx.size();
                const size_t comma = v.find(',', pos);
                if (comma == std::string::npos || v.compare(comma, 6, ", i64 ") != 0) return false;
                const size_t pos2 = comma + 6;
                const size_t comma2 = v.find(',', pos2);
                if (comma2 == std::string::npos) return false;
                unsigned long long lo = 0, hi = 0;
                try {
                    lo = std::stoull(v.substr(pos, comma - pos));
                    hi = std::stoull(v.substr(pos2, comma2 - pos2));
                } catch (...) { return false; }
                const unsigned long long signExt = (long long)lo < 0 ? ~0ULL : 0ULL;
                if (hi != signExt || lo == 0) return false;
                out = (long long)lo;
                return true;
            }
            // 静态单成员 int-64 直算（02 篇：溢出静默、类型不升；实现原则三/九：运行期零检查、
            // 静态已知就按静态走）：只取低字段发原生 i64 运算，结果符号扩展回填（packInt64）。
            // 字面量除零已在前端报错；变量除零与 INT64_MIN 除 -1 为静默未定义行为，不加安全除数。
            // code 与 binopCall 同口径（0 加 1 减 2 乘 3 整除 5 模）。
            std::string fastIntBinop(int code, const std::string& av, const std::string& bv) {
                const std::string alo = fresh(), blo = fresh(), r = fresh();
                line(alo + " = extractvalue %rp.Value " + av + ", 1");
                line(blo + " = extractvalue %rp.Value " + bv + ", 1");
                const char* iop = code == 0 ? "add" : code == 1 ? "sub" : code == 2 ? "mul" : code == 3 ? "sdiv" : "srem";
                line(r + " = " + iop + " i64 " + alo + ", " + blo);
                return packInt64(r);
            }
            // 移位按左操作数静态类型的进制乘/除（第 2 篇）；多成员同进制取之，混进制按十进制。
            int shiftBase(int exprIdx) const {
                if (exprIdx < 0 || exprIdx >= (int)pf->exprs.size()) return 10;
                int result = -1;
                for (const std::string& m : pf->exprs[(size_t)exprIdx].typeSet) {
                    int b = 10;
                    if (m.rfind("hex-", 0) == 0) b = 16;
                    else if (m.rfind("binary-", 0) == 0) b = 2;
                    else if (m.rfind("base-", 0) == 0) {
                        int v = 0;
                        for (size_t i = 5; i < m.size() && m[i] >= '0' && m[i] <= '9'; ++i) v = v * 10 + (m[i] - '0');
                        if (v > 0) b = v;
                    }
                    if (result < 0) result = b;
                    else if (result != b) return 10;
                }
                return result < 0 ? 10 : result;
            }
            // 名字/点路径的存储地址（已绑定时）；未绑定返回空
            std::string addrOfName(const Expr& e) {
                if (e.bindModule || e.bindFuncOnly) return {};
                if (isLocalish(e.bindKind)) return slotAt(e.bindParam);
                if (e.bindKind == VarBinding::BlockGlobal || e.bindKind == VarBinding::TrueGlobal ||
                    e.bindKind == VarBinding::PrivateGlobal) {
                    const std::string& nm = !e.bindCellName.empty() ? e.bindCellName
                        : (e.parts.empty() ? std::string() : e.parts.back());
                    const int cf = e.bindKind == VarBinding::PrivateGlobal
                        ? (e.bindFile >= 0 ? e.bindFile : fileId) : e.bindFile;
                    return cellOf(e.bindKind, e.bindScope, cf, e.bindBlock, nm, e.encFunc);
                }
                return {};
            }
            std::string loadName(const Expr& e) {
                const std::string ptr = addrOfName(e);
                if (ptr.empty()) return noneVal();
                return loadFrom(ptr);
            }
            // 锚定下标：直接取整数值（合法范围 [-左补齐数, 长度)，由检查期与运行时判）
            std::string idxRaw(const std::string& idxVal) {
                const std::string ilo = fresh();
                line(ilo + " = extractvalue %rp.Value " + idxVal + ", 1");
                return ilo;
            }
            // 表达式子树是否读到 ptr 所在变量（直写时源先于目标扩容/递减求值，读到目标则放弃直写走通用路径）
            bool exprReadsPtr(int idx, const std::string& ptr) {
                std::vector<int> stack{idx};
                int guard = 0;
                while (!stack.empty()) {
                    const int i = stack.back(); stack.pop_back();
                    if (i < 0 || i >= (int)pf->exprs.size() || ++guard > 512) return true;
                    const Expr& e = pf->exprs[(size_t)i];
                    if ((e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) && addrOfName(e) == ptr) return true;
                    if (e.a >= 0) stack.push_back(e.a);
                    if (e.b >= 0) stack.push_back(e.b);
                    for (const int a : e.args) stack.push_back(a);
                }
                return false;
            }
            // 递归直写：先量出总长（叶子操作数只发射一次并缓存 SSA 值），按总长扩容目标存储，
            // 再把表达式的每个源段直接写入目标存储对应偏移——嵌套拼接/重复/自重复都不产生
            // 中间堆缓冲。叶子为普通表达式（变量、字面量、调用结果等），经 emitValue 取值。
            std::unordered_map<int, std::string> leafValOf, lenOfCache, repCntOf;
            bool isStrAdd(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                return e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add && isStringTypeSet(e.a) && isStringTypeSet(e.b);
            }
            bool isStrArrow(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)idx];
                return e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91";
            }
            std::string measureStrLen(int idx) {
                const auto cit = lenOfCache.find(idx);
                if (cit != lenOfCache.end()) return cit->second;
                const Expr& e = pf->exprs[(size_t)idx];
                std::string r;
                if (isStrAdd(idx)) {
                    const std::string la = measureStrLen(e.a), lb = measureStrLen(e.b);
                    r = fresh();
                    line(r + " = add i64 " + la + ", " + lb);
                } else if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b)) {
                    const std::string la = measureStrLen(e.a), lb = measureStrLen(e.b);
                    r = fresh();
                    line(r + " = add i64 " + la + ", " + lb);
                } else if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b)) {
                    const std::string la = measureStrLen(e.a);
                    const std::string bv = emitValue(e.b);
                    const std::string cnt0 = fresh(), cnt = fresh(), neg = fresh(), eff = fresh();
                    line(cnt0 + " = extractvalue %rp.Value " + bv + ", 1");
                    line(cnt + " = add i64 " + cnt0 + ", 1");
                    line(neg + " = icmp slt i64 " + cnt + ", 0");
                    line(eff + " = select i1 " + neg + ", i64 0, i64 " + cnt);
                    repCntOf[idx] = eff;
                    r = fresh();
                    line(r + " = mul i64 " + la + ", " + eff);
                } else if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) {
                    const std::string la = measureStrLen(e.a);
                    const std::string is0 = fresh(), two = fresh();
                    line(is0 + " = icmp eq i64 " + la + ", 0");
                    line(two + " = mul i64 " + la + ", 2");
                    r = fresh();
                    line(r + " = select i1 " + is0 + ", i64 1, i64 " + two);
                } else {
                    const std::string v = emitValue(idx);
                    leafValOf[idx] = v;
                    r = fresh();
                    line(r + " = extractvalue %rp.Value " + v + ", 5");
                }
                lenOfCache[idx] = r;
                return r;
            }
            // 写入是否全为常量字节存储（字面量叶子<=32B 的整宽写，重复/拼接/自重复递归组合）：
            // 叶子值已在量长阶段缓存为 SSA，二次直写不重复求值（调用与变量读只在量长阶段发生一次）。
            bool writeInlineOnly(int idx) const {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
                std::string lit;
                if (literalStringOf(idx, lit)) return lit.size() <= 32;
                const Expr& e = pf->exprs[(size_t)idx];
                if (isStrAdd(idx)) return writeInlineOnly(e.a) && writeInlineOnly(e.b);
                if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b))
                    return writeInlineOnly(e.a) && writeInlineOnly(e.b);
                if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b))
                    return writeInlineOnly(e.a);
                if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) return writeInlineOnly(e.a);
                return false;
            }
            void writeStrInto(int idx, const std::string& buf, const std::string& off) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (isStrAdd(idx) || (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b))) {
                    writeStrInto(e.a, buf, off);
                    const std::string la = lenOfCache[e.a];
                    const std::string off2 = fresh();
                    line(off2 + " = add i64 " + off + ", " + la);
                    writeStrInto(e.b, buf, off2);
                    return;
                }
                if (isStrArrow(idx) && e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b)) {
                    const std::string la = lenOfCache[e.a], cnt = repCntOf[idx];
                    const std::string la0 = fresh();
                    const std::string Lloop = freshLabel(), Lbody = freshLabel(), Lnext = freshLabel(), Ldone = freshLabel();
                    line(la0 + " = icmp eq i64 " + la + ", 0");
                    brIf(la0, Ldone, Lloop);
                    const std::string entryPred = curBlock;
                    block(Lloop);
                    const size_t phiPos = ir.size();
                    const std::string iPh = fresh();
                    const std::string phiLine = iPh + " = phi i64 [ 0, %" + entryPred + " ], [ 0, %PHNEXT ]\n";
                    ir += "  " + phiLine;
                    const std::string i = iPh, i2 = fresh(), done = fresh();
                    line(done + " = icmp eq i64 " + i + ", " + cnt);
                    brIf(done, Ldone, Lbody);
                    block(Lbody);
                    const std::string rel = fresh(), dstOff = fresh();
                    line(rel + " = mul i64 " + i + ", " + la);
                    line(dstOff + " = add i64 " + off + ", " + rel);
                    writeStrInto(e.a, buf, dstOff);
                    br(Lnext);
                    block(Lnext);
                    line(i2 + " = add i64 " + i + ", 1");
                    br(Lloop);
                    const std::string realPhi = iPh + " = phi i64 [ 0, %" + entryPred + " ], [ " + i2 + ", %" + Lnext + " ]\n";
                    // phi 前驱须为实际跳转块：第二前驱为 Lnext 块（其内 br 回循环）；先占位发射后回填
                    ir.replace(phiPos + 2, phiLine.size(), realPhi);
                    block(Ldone);
                    return;
                }
                if (isStrArrow(idx) && e.b < 0 && isStringTypeSet(e.a)) {
                    const std::string la = lenOfCache[e.a];
                    const std::string is0 = fresh();
                    const std::string Lspace = freshLabel(), Lgo = freshLabel(), Ljoin = freshLabel();
                    line(is0 + " = icmp eq i64 " + la + ", 0");
                    brIf(is0, Lspace, Lgo);
                    block(Lspace);
                    const std::string sp = fresh();
                    line(sp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                    line("store i8 32, ptr " + sp);
                    br(Ljoin);
                    block(Lgo);
                    writeStrInto(e.a, buf, off);
                    const std::string offLa = fresh();
                    line(offLa + " = add i64 " + off + ", " + la);
                    if (writeInlineOnly(e.a)) {
                        // 操作数写入全为常量字节存储：第二份同样直写（叶子 SSA 已缓存，不重复求值），
                        // 免运行时长 memmove 调用；字节序列与补拷第一份逐字一致。
                        writeStrInto(e.a, buf, offLa);
                    } else {
                        const std::string dstp = fresh();
                        line(dstp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + offLa);
                        const std::string srcOff = fresh();
                        line(srcOff + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                        line("call ptr @memmove(ptr " + dstp + ", ptr " + srcOff + ", i64 " + la + ")");
                    }
                    br(Ljoin);
                    block(Ljoin);
                    return;
                }
                {   // 字面量源段：编译期已知字节直接整宽存入目标存储（<=32B），
                    // 免 memcpy 调用与长度守卫；与逐字节拷贝等价（常量字节照抄）。
                    std::string lit;
                    if (literalStringOf(idx, lit) && lit.size() <= 32) {
                        const std::string base = fresh();
                        line(base + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                        size_t pos = 0;
                        while (pos < lit.size()) {
                            const size_t rem = lit.size() - pos;
                            const size_t chunk = rem >= 16 ? 16 : rem >= 8 ? 8 : rem >= 4 ? 4 : rem >= 2 ? 2 : 1;
                            std::string dp = base;
                            if (pos) {
                                dp = fresh();
                                line(dp + " = getelementptr inbounds i8, ptr " + base + ", i64 " + std::to_string(pos));
                            }
                            if (chunk == 1) {
                                line("store i8 " + std::to_string((unsigned char)lit[pos]) + ", ptr " + dp);
                            } else {
                                unsigned __int128 v = 0;
                                for (size_t i = 0; i < chunk; ++i)
                                    v |= (unsigned __int128)(unsigned char)lit[pos + i] << (8 * i);
                                std::string vs;
                                unsigned __int128 t = v;
                                if (t == 0) vs = "0";
                                while (t) { vs.push_back(char('0' + (int)(t % 10))); t /= 10; }
                                std::reverse(vs.begin(), vs.end());
                                line("store i" + std::to_string(chunk * 8) + " " + vs + ", ptr " + dp + ", align 1");
                            }
                            pos += chunk;
                        }
                        return;
                    }
                }
                const std::string v = leafValOf[idx];
                const std::string pa = fresh(), len = fresh();
                line(pa + " = extractvalue %rp.Value " + v + ", 4");
                const std::string dstp = fresh();
                line(dstp + " = getelementptr inbounds i8, ptr " + buf + ", i64 " + off);
                const std::string nz = fresh();
                const std::string Lmv = freshLabel(), LmvEnd = freshLabel();
                line(nz + " = icmp ne i64 " + lenOfCache[idx] + ", 0");
                brIf(nz, Lmv, LmvEnd);
                block(Lmv);
                line("call ptr @memcpy(ptr " + dstp + ", ptr " + pa + ", i64 " + lenOfCache[idx] + ")");
                br(LmvEnd);
                block(LmvEnd);
            }
            // 结果落有自有存储的普通变量且为拼接/重复/自重复（含嵌套）时递归直写其存储；
            // 左右量字面量可折叠或表达式读到目标变量本身时返回 false 走通用路径（语义不变）。
            bool tryDestStringProd(int rhs, const std::string& dst, std::string& out) {
                if (rhs < 0 || rhs >= (int)pf->exprs.size()) return false;
                Comp comp;
                if (!compOf(dst, comp)) return false;
                if (!(isStrAdd(rhs) || isStrArrow(rhs))) return false;
                const Expr& e = pf->exprs[(size_t)rhs];
                if (isStrAdd(rhs)) {
                    if (exprReadsPtr(e.a, dst) || exprReadsPtr(e.b, dst)) return false;
                    std::string la, lb;
                    if (literalStringOf(e.a, la) && literalStringOf(e.b, lb)) return false;
                } else {
                    if (e.a < 0 || !isStringTypeSet(e.a)) return false;
                    if (e.b >= 0 && !isStringTypeSet(e.b) && !isInt64TypeSet(e.b)) return false;
                    const Expr& le = pf->exprs[(size_t)e.a];
                    if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex || le.kind == ExprKind::Index) return false;
                    if (exprReadsPtr(e.a, dst) || (e.b >= 0 && exprReadsPtr(e.b, dst))) return false;
                    std::string lb;
                    if (e.b >= 0 && isStringTypeSet(e.b) && literalStringOf(e.a, lb) && literalStringOf(e.b, lb)) return false;
                    long long n = 0;
                    if (e.b >= 0 && isInt64TypeSet(e.b) && literalStringOf(e.a, lb) && literalInt64Of(e.b, n)) return false;
                    if (e.b < 0 && literalStringOf(e.a, lb)) return false;
                }
                leafValOf.clear(); lenOfCache.clear(); repCntOf.clear();
                const std::string tot = measureStrLen(rhs);
                emitStrDecrefSlot(dst);
                const std::string buf = emitAcquireBuf(comp, tot);
                const std::string isz = fresh();
                line(isz + " = icmp ne i64 " + tot + ", 0");
                const std::string Lwr = freshLabel(), Lend = freshLabel();
                brIf(isz, Lwr, Lend);
                block(Lwr);
                writeStrInto(rhs, buf, "0");
                br(Lend);
                block(Lend);
                for (const auto& kv : leafValOf)
                    if (freshStr.count(kv.second)) emitStrDecrefVal(kv.second);
                out = emitStrBufValue(buf, tot);
                {   // tag5 值窄存储：只写 tag/字段2/ptr/len（字段1/3 不经 tag 分派不读），
                    // 免每轮整格存储拆出的恒零字段写；语义与整格存零一致（同 int/float 窄存储口径）。
                    const std::string g0 = fresh(), g2 = fresh(), g4 = fresh(), g5 = fresh();
                    line(g0 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 0");
                    line(g2 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 2");
                    line(g4 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 4");
                    line(g5 + " = getelementptr inbounds %rp.Value, ptr " + dst + ", i64 0, i32 5");
                    line("store i64 5, ptr " + g0);
                    line("store i64 2, ptr " + g2);
                    line("store ptr " + buf + ", ptr " + g4);
                    line("store i64 " + tot + ", ptr " + g5);
                }
                return true;
            }
            void storeToExpr(int idx, const std::string& val, int valExpr = -1) {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return;
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                    const std::string ptr = addrOfName(e);
                    if (!ptr.empty()) storeTo(ptr, val, typeNeedsCopy(valExpr), valExpr);
                    return;
                }
                if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                    if (storeNativeIndexWrite(e, makeDynT(val), valExpr)) return;
                    // 静态 bytes 写下标：已知是 bytes 时不在同一静态场景里留 7/6/5 三分派。
                    // 字段 1 是偏移、字段 5 是容量；越界（负下标扩展或 >=容量）按 7.6/2 篇
                    // 补 0 扩展规则生成新缓冲，但不经 rt.deepcopy，避免拼完再整段拷一遍。
                    if (isBytesTypeSet(e.a) && isInt64TypeSet(e.b)) {
                        const std::string bptr = addrOfName(pf->exprs[(size_t)e.a]);
                        if (!bptr.empty()) {
                            const std::string baseV = emitValue(e.a);
                            const std::string idxV = emitValue(e.b);
                            const std::string pa = fresh(), la = fresh(), off = fresh(), iraw = idxRaw(idxV);
                            line(pa + " = extractvalue %rp.Value " + baseV + ", 4");
                            line(la + " = extractvalue %rp.Value " + baseV + ", 5");
                            line(off + " = extractvalue %rp.Value " + baseV + ", 1");
                            const std::string Ldone = freshLabel(), Lin = freshLabel(), Lext = freshLabel();
                            const std::string negOff = fresh(), llen = fresh();
                            line(negOff + " = sub i64 0, " + off);
                            line(llen + " = sub i64 " + la + ", " + off);
                            const std::string cLo = fresh(), cHi = fresh(), cIn = fresh();
                            line(cLo + " = icmp sge i64 " + iraw + ", " + negOff);
                            line(cHi + " = icmp slt i64 " + iraw + ", " + llen);
                            line(cIn + " = and i1 " + cLo + ", " + cHi);
                            brIf(cIn, Lin, Lext);
                            block(Lin);
                            const std::string eff = fresh(), eb = fresh(), lo = fresh(), b8 = fresh();
                            line(eff + " = add i64 " + iraw + ", " + off);
                            line(eb + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + eff);
                            line(lo + " = extractvalue %rp.Value " + val + ", 1");
                            line(b8 + " = trunc i64 " + lo + " to i8");
                            line("store i8 " + b8 + ", ptr " + eb);
                            br(Ldone);
                            block(Lext);
                            const std::string negIdx = fresh(), useNeg = fresh(), candOff = fresh(), cOff = fresh(), newOff = fresh();
                            const std::string idx1 = fresh(), cLen = fresh(), newLen = fresh(), tot = fresh();
                            line(negIdx + " = sub i64 0, " + iraw);
                            line(useNeg + " = icmp slt i64 " + iraw + ", 0");
                            line(candOff + " = select i1 " + useNeg + ", i64 " + negIdx + ", i64 " + off);
                            line(cOff + " = icmp ugt i64 " + candOff + ", " + off);
                            line(newOff + " = select i1 " + cOff + ", i64 " + candOff + ", i64 " + off);
                            line(idx1 + " = add i64 " + iraw + ", 1");
                            line(cLen + " = icmp sgt i64 " + idx1 + ", " + llen);
                            line(newLen + " = select i1 " + cLen + ", i64 " + idx1 + ", i64 " + llen);
                            line(tot + " = add i64 " + newOff + ", " + newLen);
                            const std::string nb = fresh(), zsz = fresh();
                            line(nb + " = call ptr @malloc(i64 " + tot + ")");
                            line(zsz + " = icmp ne i64 " + tot + ", 0");
                            const std::string Lz1 = freshLabel(), Lz2 = freshLabel(), Lcp = freshLabel(), Lsk = freshLabel();
                            brIf(zsz, Lz1, Lz2);
                            block(Lz1);
                            line("call ptr @memset(ptr " + nb + ", i32 0, i64 " + tot + ")");
                            br(Lz2);
                            block(Lz2);
                            const std::string dstOff = fresh(), dst = fresh(), srcOk = fresh();
                            line(dstOff + " = sub i64 " + newOff + ", " + off);
                            line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + dstOff);
                            line(srcOk + " = icmp ne i64 " + la + ", 0");
                            brIf(srcOk, Lcp, Lsk);
                            block(Lcp);
                            line("call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + la + ")");
                            br(Lsk);
                            block(Lsk);
                            const std::string epos = fresh(), eptr = fresh(), elo = fresh(), eb8 = fresh();
                            line(epos + " = add i64 " + iraw + ", " + newOff);
                            line(eptr + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + epos);
                            line(elo + " = extractvalue %rp.Value " + val + ", 1");
                            line(eb8 + " = trunc i64 " + elo + " to i8");
                            line("store i8 " + eb8 + ", ptr " + eptr);
                            const std::string g0 = fresh(), g1 = fresh(), g4 = fresh(), g5 = fresh();
                            line(g0 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 0");
                            line(g1 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 1");
                            line(g4 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 4");
                            line(g5 + " = getelementptr inbounds %rp.Value, ptr " + bptr + ", i64 0, i32 5");
                            line("store i64 6, ptr " + g0);
                            line("store i64 " + newOff + ", ptr " + g1);
                            line("store ptr " + nb + ", ptr " + g4);
                            line("store i64 " + tot + ", ptr " + g5);
                            br(Ldone);
                            block(Ldone);
                            return;
                        }
                    }
                    const std::string baseV = emitValue(e.a);
                    const std::string idxV = emitValue(e.b);
                    const std::string ta = fresh();
                    line(ta + " = extractvalue %rp.Value " + baseV + ", 0");
                    const std::string pa = fresh();
                    line(pa + " = extractvalue %rp.Value " + baseV + ", 4");
                    const std::string la = fresh();
                    line(la + " = extractvalue %rp.Value " + baseV + ", 5");
                    const std::string iraw = idxRaw(idxV);
                    const std::string Ldone = freshLabel(), Ltub = freshLabel(), Lchk = freshLabel();
                    const std::string Lbyt = freshLabel(), Lin = freshLabel(), Lext = freshLabel();
                    const std::string Lchk5 = freshLabel(), Lstr = freshLabel();
                    const std::string eq7 = fresh();
                    line(eq7 + " = icmp eq i64 " + ta + ", 7");
                    brIf(eq7, Ltub, Lchk);
                    block(Ltub);
                    const std::string ep = fresh();
                    line(ep + " = getelementptr inbounds %rp.Value, ptr " + pa + ", i64 " + iraw);
                    const std::string dv = callRt("deepcopy", "%rp.Value " + val);
                    line("store %rp.Value " + dv + ", ptr " + ep);
                    br(Ldone);
                    block(Lchk);
                    const std::string eq6 = fresh();
                    line(eq6 + " = icmp eq i64 " + ta + ", 6");
                    brIf(eq6, Lbyt, Lchk5);
                    block(Lchk5);
                    const std::string eq5 = fresh();
                    line(eq5 + " = icmp eq i64 " + ta + ", 5");
                    brIf(eq5, Lstr, Ldone);
                    block(Lstr);
                    {
                        const std::string cLo5 = fresh();
                        line(cLo5 + " = icmp sge i64 " + iraw + ", 0");
                        const std::string cHi5 = fresh();
                        line(cHi5 + " = icmp slt i64 " + iraw + ", " + la);
                        const std::string cIn5 = fresh();
                        line(cIn5 + " = and i1 " + cLo5 + ", " + cHi5);
                        const std::string Lin5 = freshLabel();
                        brIf(cIn5, Lin5, Ldone);
                        block(Lin5);
                        const std::string eb5 = fresh();
                        line(eb5 + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                        const std::string lo5 = fresh();
                        line(lo5 + " = extractvalue %rp.Value " + val + ", 1");
                        const std::string b85 = fresh();
                        line(b85 + " = trunc i64 " + lo5 + " to i8");
                        line("store i8 " + b85 + ", ptr " + eb5);
                    }
                    br(Ldone);
                    block(Lbyt);
                    const std::string off = fresh();
                    line(off + " = extractvalue %rp.Value " + baseV + ", 1");
                    const std::string negOff = fresh();
                    line(negOff + " = sub i64 0, " + off);
                    const std::string llen = fresh();
                    line(llen + " = sub i64 " + la + ", " + off);
                    const std::string cLo = fresh();
                    line(cLo + " = icmp sge i64 " + iraw + ", " + negOff);
                    const std::string cHi = fresh();
                    line(cHi + " = icmp slt i64 " + iraw + ", " + llen);
                    const std::string cIn = fresh();
                    line(cIn + " = and i1 " + cLo + ", " + cHi);
                    brIf(cIn, Lin, Lext);
                    block(Lin);
                    const std::string eff = fresh();
                    line(eff + " = add i64 " + iraw + ", " + off);
                    const std::string eb = fresh();
                    line(eb + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + eff);
                    const std::string lo = fresh();
                    line(lo + " = extractvalue %rp.Value " + val + ", 1");
                    const std::string b8 = fresh();
                    line(b8 + " = trunc i64 " + lo + " to i8");
                    line("store i8 " + b8 + ", ptr " + eb);
                    br(Ldone);
                    block(Lext);
                    // 范围外写：前后补 0 扩展，已有元素下标不变（第 7 篇 7.6、第 2 篇字节）
                    const std::string negIdx = fresh();
                    line(negIdx + " = sub i64 0, " + iraw);
                    const std::string useNeg = fresh();
                    line(useNeg + " = icmp slt i64 " + iraw + ", 0");
                    const std::string candOff = fresh();
                    line(candOff + " = select i1 " + useNeg + ", i64 " + negIdx + ", i64 " + off);
                    const std::string cOff = fresh();
                    line(cOff + " = icmp ugt i64 " + candOff + ", " + off);
                    const std::string newOff = fresh();
                    line(newOff + " = select i1 " + cOff + ", i64 " + candOff + ", i64 " + off);
                    const std::string idx1 = fresh();
                    line(idx1 + " = add i64 " + iraw + ", 1");
                    const std::string cLen = fresh();
                    line(cLen + " = icmp sgt i64 " + idx1 + ", " + llen);
                    const std::string newLen = fresh();
                    line(newLen + " = select i1 " + cLen + ", i64 " + idx1 + ", i64 " + llen);
                    const std::string tot = fresh();
                    line(tot + " = add i64 " + newOff + ", " + newLen);
                    const std::string nb = fresh();
                    line(nb + " = call ptr @malloc(i64 " + tot + ")");
                    const std::string zm = fresh();
                    line(zm + " = call ptr @memset(ptr " + nb + ", i32 0, i64 " + tot + ")");
                    const std::string shift = fresh();
                    line(shift + " = sub i64 " + newOff + ", " + off);
                    const std::string dst = fresh();
                    line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + shift);
                    const std::string oldTot = fresh();
                    line(oldTot + " = add i64 " + la + ", 0");
                    const std::string cp = fresh();
                    line(cp + " = call ptr @memcpy(ptr " + dst + ", ptr " + pa + ", i64 " + oldTot + ")");
                    const std::string eff2 = fresh();
                    line(eff2 + " = add i64 " + iraw + ", " + newOff);
                    const std::string eb2 = fresh();
                    line(eb2 + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + eff2);
                    const std::string lo2 = fresh();
                    line(lo2 + " = extractvalue %rp.Value " + val + ", 1");
                    const std::string b82 = fresh();
                    line(b82 + " = trunc i64 " + lo2 + " to i8");
                    line("store i8 " + b82 + ", ptr " + eb2);
                    const std::string nv0 = fresh(), nv1 = fresh(), nv2 = fresh(), nv3 = fresh();
                    line(nv0 + " = insertvalue %rp.Value zeroinitializer, i64 6, 0");
                    line(nv1 + " = insertvalue %rp.Value " + nv0 + ", i64 " + newOff + ", 1");
                    line(nv2 + " = insertvalue %rp.Value " + nv1 + ", ptr " + nb + ", 4");
                    line(nv3 + " = insertvalue %rp.Value " + nv2 + ", i64 " + tot + ", 5");
                    storeToExpr(e.a, nv3);
                    br(Ldone);
                    block(Ldone);
                }
            }
            std::string emitValueOld(int idx) {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return noneVal();
                const Expr& e = pf->exprs[(size_t)idx];
                switch (e.kind) {
                    case ExprKind::Literal: {
                        std::string sym;
                        if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                            sym = litSymFor(fileId, 'e', idx, e.textValue, e.basicKind == BasicKind::Bytes);
                        return litConst(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
                    }
                    case ExprKind::Name:
                        return e.bindModule ? std::string(noneVal()) : loadName(e);
                    case ExprKind::DotIndex: {
                        const std::string ptr = addrOfName(e);
                        if (!ptr.empty()) return loadFrom(ptr);
                        const std::string baseV = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
                        const std::string& mem = e.parts.empty() ? std::string() : e.parts[0];
                        const bool digits = !mem.empty() && mem.find_first_not_of("0123456789") == std::string::npos;
                        if (digits) return callRt("index", "%rp.Value " + baseV + ", %rp.Value " + intConstText(mem));
                        return noneVal();
                    }
                    case ExprKind::Index: {
                        const std::string bv = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
                        const std::string iv = e.b >= 0 ? emitValue(e.b) : std::string(noneVal());
                        if (e.a >= 0 && e.b >= 0 && isBytesTypeSet(e.a) && isInt64TypeSet(e.b)) {
                            // 静态 bytes 下标直算：rt.index 的 bytes 支（偏移相加后直读字节、零扩展成 int），
                            // 免运行时调用与标签分派；越界不检查，与 rt.index 一致。
                            const std::string pa = fresh(), offa = fresh(), ia = fresh(), sum = fresh(), ep = fresh(), byte = fresh(), bz = fresh();
                            line(pa + " = extractvalue %rp.Value " + bv + ", 4");
                            line(offa + " = extractvalue %rp.Value " + bv + ", 1");
                            line(ia + " = extractvalue %rp.Value " + iv + ", 1");
                            line(sum + " = add i64 " + ia + ", " + offa);
                            line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + sum);
                            line(byte + " = load i8, ptr " + ep);
                            line(bz + " = zext i8 " + byte + " to i64");
                            return packInt64(bz);
                        }
                        return callRt("index", "%rp.Value " + bv + ", %rp.Value " + iv);
                    }
                    case ExprKind::Unary: {
                        const std::string av = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
                        if (e.op == (uint8_t)UnOp::Not) {
                            const std::string c = truthyExpr(e.a, av);
                            const std::string nc = fresh();
                            line(nc + " = xor i1 " + c + ", true");
                            return boolFromCond(nc);
                        }
                        return callRt("neg", "%rp.Value " + av);
                    }
                    case ExprKind::Binary: return emitBinary(e);
                    case ExprKind::Compare: return emitCompare(e);
                    case ExprKind::ArrowSeg: return emitArrowSeg(idx);
                    case ExprKind::ArrowChain: {
                        std::string v = noneVal();
                        for (const int si : e.args) v = emitArrowSeg(si);
                        return v;
                    }
                    case ExprKind::Assign: {
                        if (e.a >= 0 && e.b >= 0 && pf->exprs[(size_t)e.a].kind == ExprKind::Name) {
                            const std::string dst = addrOfName(pf->exprs[(size_t)e.a]);
                            std::string out;
                            if (!dst.empty() && infoForPtr(dst).kind == CellKind::Dyn && tryDestStringProd(e.b, dst, out)) return out;
                        }
                        const std::string v = e.b >= 0 ? emitValue(e.b) : std::string(noneVal());
                        if (e.a >= 0) storeToExpr(e.a, v, e.b);
                        return v;
                    }
                    case ExprKind::Tuple: {
                        const int n = (int)e.args.size();
                        const std::string arr = fresh();
                        line(arr + " = alloca [" + std::to_string(n > 0 ? n : 1) + " x %rp.Value]");
                        for (int i = 0; i < n; ++i) {
                            const std::string v = emitValue(e.args[(size_t)i]);
                            const std::string ep = fresh();
                            line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(i));
                            std::string sv = v;
                            if (mayStr(e.args[(size_t)i])) sv = emitStrEscapeCopy(v);
                            line("store %rp.Value " + sv + ", ptr " + ep);
                        }
                        return callRt("pack", "ptr " + arr + ", i64 " + std::to_string(n));
                    }
                    case ExprKind::Call: return emitCall(e, idx, nullptr);
                }
                return noneVal();
            }
            // ---- 原生求值层：静态单类型表达式走原生 SSA（只有值本身），其余回退动态路径 ----
            std::string singleTypeOf(int ix) const {
                if (!pf || ix < 0 || ix >= (int)pf->exprs.size()) return "";
                const std::vector<std::string>& ts = pf->exprs[(size_t)ix].typeSet;
                return ts.size() == 1 ? normalizeTypeName(ts[0]) : std::string();
            }
            TVal makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv,
                              const std::string& text, const std::string& sym, const std::string& typeName) {
                switch (bk) {
                    case BasicKind::Bool: return makeBoolT(bv ? "true" : "false");
                    case BasicKind::Int: {
                        CellInfo info = infoForType(typeName.empty() ? "int-64" : typeName);
                        if (!info.native() || parseTypeLite(info.typeName).cat != "int")
                            return makeDynT(intConstText(intText, typeCodeOf(typeName)));
                        const std::string ty = tyForInfo(info);
                        const std::string txt = intText.empty() ? "0" : intText;
                        std::string v = txt;
                        if (ty != "i128") {
                            v = fresh();
                            line(v + " = trunc i128 " + txt + " to " + ty);
                        }
                        return makeNativeT(info, v);
                    }
                    case BasicKind::Float: {
                        CellInfo info = infoForType(typeName.empty() ? "float-64" : typeName);
                        if (!info.native() || parseTypeLite(info.typeName).cat != "float")
                            return makeDynT(litConst(BasicKind::Float, intText, fv, bv, text, sym, typeName));
                        const std::string ty = tyForInfo(info);
                        std::string v = formatDoubleIr(fv);
                        if (ty == "float") {
                            v = fresh();
                            line(v + " = fptrunc double " + formatDoubleIr(fv) + " to float");
                        }
                        return makeNativeT(info, v);
                    }
                    case BasicKind::String: {
                        std::string p = "null";
                        if (!sym.empty())
                            p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                                " x i8], ptr @" + sym + ", i64 0, i64 0)";
                        return makeStrFromParts(p, std::to_string(text.size()), 0);
                    }
                    case BasicKind::Bytes: {
                        std::string p = "null";
                        if (!sym.empty())
                            p = "getelementptr inbounds ([" + std::to_string(text.size()) +
                                " x i8], ptr @" + sym + ", i64 0, i64 0)";
                        return makeBytesFromParts(p, "0", std::to_string(text.size()), "0", 0);
                    }
                    default: return makeNoneT();
                }
            }
            std::string truthyT(const TVal& t, int exprIdx) {
                if (!t.isDyn()) {
                    switch (t.kind) {
                        case CellKind::Bool: return t.v;
                        case CellKind::None: return "false";
                        case CellKind::I32: case CellKind::I64: case CellKind::I128: {
                            const std::string c = fresh();
                            line(c + " = icmp ne " + t.ty + " " + t.v + ", 0");
                            return c;
                        }
                        case CellKind::F32: case CellKind::F64: {
                            const std::string c = fresh();
                            line(c + " = fcmp une " + t.ty + " " + t.v + ", 0.000000e+00");
                            return c;
                        }
                        case CellKind::Str: {
                            std::string len = t.lenVal;
                            if (len.empty() && exprIdx >= 0) {
                                const long long L = exprStrLen(exprIdx);
                                if (L >= 0) len = std::to_string(L);
                            }
                            if (!len.empty()) {
                                const std::string c = fresh();
                                line(c + " = icmp ne i64 " + len + ", 0");
                                return c;
                            }
                            // 末路兜底（编译期长度执法下不应到达）：以首字节判空
                            const std::string p = extractField("%rp.Str", t.v, 0);
                            const std::string nz = fresh();
                            line(nz + " = icmp ne ptr " + p + ", null");
                            const std::string pred0 = curBlock;
                            const std::string Lb = freshLabel(), Ld = freshLabel();
                            brIf(nz, Lb, Ld);
                            block(Lb);
                            const std::string ep = fresh(), byte = fresh(), nb = fresh();
                            line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 0");
                            line(byte + " = load i8, ptr " + ep);
                            line(nb + " = icmp ne i8 " + byte + ", 0");
                            const std::string predB = curBlock;
                            br(Ld);
                            block(Ld);
                            const std::string res = fresh();
                            line(res + " = phi i1 [ " + nb + ", %" + predB + " ], [ false, %" + pred0 + " ]");
                            return res;
                        }
                        case CellKind::Bytes: {
                            const std::string len = extractField("%rp.Bytes", t.v, 2);
                            const std::string c = fresh();
                            line(c + " = icmp ne i64 " + len + ", 0");
                            return c;
                        }
                        default: return "";
                    }
                }
                return truthyExpr(exprIdx, t.v);
            }
            std::string int64OfT(const TVal& t, int exprIdx) {
                if (!t.isDyn()) {
                    if (parseTypeLite(t.typeName).cat == "int") return castIntTo(t.v, t.ty, "i64");
                    if (t.kind == CellKind::Bool) {
                        const std::string x = fresh();
                        line(x + " = zext i1 " + t.v + " to i64");
                        return x;
                    }
                    if (t.kind == CellKind::None) return "0";
                    return "";
                }
                return typedInt64Val(t, exprIdx);
            }
            std::string i128OfT(const TVal& t) {
                if (t.ty == "i128") return t.v;
                if (t.ty == "i1") {
                    const std::string x = fresh();
                    line(x + " = zext i1 " + t.v + " to i128");
                    return x;
                }
                return castIntTo(t.v, t.ty, "i128");
            }
            std::string f64OfT(const TVal& t) {
                if (t.ty == "double") return t.v;
                if (t.ty == "float") {
                    const std::string x = fresh();
                    line(x + " = fpext float " + t.v + " to double");
                    return x;
                }
                const std::string x = fresh();
                line(x + " = sitofp " + t.ty + " " + t.v + " to double");
                return x;
            }
            // 原生字符串运算消费新产临时值后释放其缓冲：原生临时（kind 恒 1）直减，
            // 旧路径 %rp.Value 临时（freshStr 登记）按运行时 kind==1 条件递减——
            // 拷贝完成后所有权不滞留，否则循环内每轮泄漏一份（030 篇值语义即时释放）。
            void decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/) {
                if (t.isDyn()) {
                    if (!freshStr.count(t.v)) return;
                    const std::string k = dynField(t.v, 2);
                    const std::string c1 = fresh();
                    line(c1 + " = icmp eq i64 " + k + ", 1");
                    const std::string Ldo = freshLabel(), Ldone = freshLabel();
                    brIf(c1, Ldo, Ldone);
                    block(Ldo);
                    nativeStrDecrefPtrVal(p);
                    br(Ldone);
                    block(Ldone);
                    return;
                }
                // 原生新鲜值恒堆所有权（aux=1 或登记在册的 phi 结果 aux=-1）；空结果 ptr 为 null，
                // 以 ptr 非空为准（kind=0 空串禁止恒减）
                if (t.aux == 1 || (t.aux < 0 && freshTypedStr.count(t.v)))
                    nativeStrDecrefPtrValChecked(p);
            }
            TVal concatStrT(const TVal& a, const TVal& b, int ea, int eb) {
                std::string pa, la, ka, pb, lb, kb;
                if (!strFieldsOf(a, ea, pa, la, ka) || !strFieldsOf(b, eb, pb, lb, kb)) return TVal{};
                const std::string tot = fresh(), sz = fresh(), base = fresh(), bufp = fresh();
                line(tot + " = add i64 " + la + ", " + lb);
                line(sz + " = add i64 " + tot + ", 9");  // +8 堆头 + 末尾 \0（长度由运行期决定时才有）
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                const std::string Lca = freshLabel(), Lsa = freshLabel(), Lcb = freshLabel(), Ljoin = freshLabel();
                const std::string za = fresh(), zb = fresh();
                line(za + " = icmp eq i64 " + la + ", 0");
                brIf(za, Lsa, Lca);
                block(Lca);
                line("call ptr @memcpy(ptr " + bufp + ", ptr " + pa + ", i64 " + la + ")");
                br(Lsa);
                block(Lsa);
                const std::string dst = fresh();
                line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + la);
                line(zb + " = icmp eq i64 " + lb + ", 0");
                brIf(zb, Ljoin, Lcb);
                block(Lcb);
                line("call ptr @memcpy(ptr " + dst + ", ptr " + pb + ", i64 " + lb + ")");
                br(Ljoin);
                block(Ljoin);
                { const std::string zp = fresh(); line(zp + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + tot); line("store i8 0, ptr " + zp); }
                // 新产操作数临时值在拷贝后释放（所有权不滞留为泄漏）
                decrefFreshStrOperand(a, pa, ka);
                if (b.v != a.v) decrefFreshStrOperand(b, pb, kb);
                TVal r = makeStrFromParts(bufp, tot, 1);
                freshTypedStr.insert(r.v);
                return r;
            }
            TVal concatBytesT(const TVal& a, const TVal& b, int ea, int eb) {
                std::string pa, oa, la, pb, ob, lb;
                if (!bytesFieldsOf(a, ea, pa, oa, la) || !bytesFieldsOf(b, eb, pb, ob, lb)) return TVal{};
                const std::string tot = fresh(), nb = fresh();
                line(tot + " = add i64 " + la + ", " + lb);
                line(nb + " = call ptr @malloc(i64 " + tot + ")");
                const std::string Lca = freshLabel(), Lsa = freshLabel(), Lcb = freshLabel(), Ljoin = freshLabel();
                const std::string ea2 = fresh(), srcA = fresh(), eb2 = fresh(), srcB = fresh(), za = fresh(), zb = fresh();
                line(ea2 + " = add i64 " + oa + ", 0");
                line(srcA + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + ea2);
                line(za + " = icmp eq i64 " + la + ", 0");
                brIf(za, Lsa, Lca);
                block(Lca);
                line("call ptr @memcpy(ptr " + nb + ", ptr " + srcA + ", i64 " + la + ")");
                br(Lsa);
                block(Lsa);
                const std::string dst = fresh();
                line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + la);
                line(eb2 + " = add i64 " + ob + ", 0");
                line(srcB + " = getelementptr inbounds i8, ptr " + pb + ", i64 " + eb2);
                line(zb + " = icmp eq i64 " + lb + ", 0");
                brIf(zb, Ljoin, Lcb);
                block(Lcb);
                line("call ptr @memcpy(ptr " + dst + ", ptr " + srcB + ", i64 " + lb + ")");
                br(Ljoin);
                block(Ljoin);
                // 新产操作数拷贝后释放：原生临时直放；旧路径 %rp.Value bytes 临时登记于 freshStr
                // （binopCall/deepcopy 产自有缓冲，借用视图不登记），基址恒为 malloc 指针
                if (freshTypedBytes.count(a.v) || (a.isDyn() && freshStr.count(a.v)))
                    line("call void @free(ptr " + pa + ")");
                if (b.v != a.v && (freshTypedBytes.count(b.v) || (b.isDyn() && freshStr.count(b.v))))
                    line("call void @free(ptr " + pb + ")");
                TVal r = makeBytesFromParts(nb, "0", tot, "1", 1);
                freshTypedBytes.insert(r.v);
                return r;
            }
            TVal repeatStrT(const TVal& a, const std::string& cnt, int ea, bool plusOne) {
                std::string p, len, k;
                if (!strFieldsOf(a, ea, p, len, k)) return TVal{};
                std::string c = cnt;
                if (plusOne) {
                    c = fresh();
                    line(c + " = add i64 " + cnt + ", 1");
                }
                const std::string neg = fresh(), tot = fresh(), sz = fresh(), base = fresh(), bufp = fresh();
                const std::string Lzero = freshLabel(), Lgo = freshLabel();
                line(neg + " = icmp slt i64 " + c + ", 0");
                brIf(neg, Lzero, Lgo);
                block(Lzero);
                TVal vz = makeStrFromParts("null", "0", 0);
                const std::string predZero = curBlock;
                const std::string Ldone0 = freshLabel();
                br(Ldone0);
                block(Lgo);
                line(tot + " = mul i64 " + len + ", " + c);
                line(sz + " = add i64 " + tot + ", 9");  // +8 堆头 + 末尾 \0（长度由运行期计数决定时才有）
                line(base + " = call ptr @malloc(i64 " + sz + ")");
                line("store i64 1, ptr " + base);
                line(bufp + " = getelementptr inbounds i8, ptr " + base + ", i64 8");
                // 倍增拷贝：先放一份源串，再整段自拷贝翻倍至满（与旧直写目标缓冲同一总量级）
                const std::string Lfirst = freshLabel(), Lloop = freshLabel(), Lbody = freshLabel(), Lnext = freshLabel(), Ldone = freshLabel();
                const std::string zl = fresh();
                line(zl + " = icmp eq i64 " + len + ", 0");
                brIf(zl, Ldone, Lfirst);
                block(Lfirst);
                line("call ptr @memcpy(ptr " + bufp + ", ptr " + p + ", i64 " + len + ")");
                const std::string predFirst = curBlock;
                br(Lloop);
                block(Lloop);
                const std::string cur = fresh(), cur2 = fresh(), more = fresh();
                line(cur + " = phi i64 [ " + len + ", %" + predFirst + " ], [ " + cur2 + ", %" + Lnext + " ]");
                line(more + " = icmp ult i64 " + cur + ", " + tot);
                brIf(more, Lbody, Ldone);
                block(Lbody);
                const std::string rem = fresh(), chunk = fresh(), clt = fresh(), dst = fresh();
                line(rem + " = sub i64 " + tot + ", " + cur);
                line(clt + " = icmp ult i64 " + cur + ", " + rem);
                line(chunk + " = select i1 " + clt + ", i64 " + cur + ", i64 " + rem);
                line(dst + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + cur);
                line("call ptr @memcpy(ptr " + dst + ", ptr " + bufp + ", i64 " + chunk + ")");
                br(Lnext);
                block(Lnext);
                line(cur2 + " = add i64 " + cur + ", " + chunk);
                br(Lloop);
                block(Ldone);
                { const std::string zp = fresh(); line(zp + " = getelementptr inbounds i8, ptr " + bufp + ", i64 " + tot); line("store i8 0, ptr " + zp); }
                TVal vd = makeStrFromParts(bufp, tot, 1);
                freshTypedStr.insert(vd.v);
                const std::string predDone = curBlock;
                br(Ldone0);
                block(Ldone0);
                const std::string res = fresh();
                line(res + " = phi %rp.Str [ " + vz.v + ", %" + predZero + " ], [ " + vd.v + ", %" + predDone + " ]");
                const std::string lenRes = fresh();
                line(lenRes + " = phi i64 [ 0, %" + predZero + " ], [ " + tot + ", %" + predDone + " ]");
                decrefFreshStrOperand(a, p, k);
                TVal out = makeNativeT(infoForType("string"), res);
                out.lenVal = lenRes;
                freshTypedStr.insert(out.v);
                return out;
            }
            bool constIntOf(int ix, long long& out) {
                if (ix < 0 || ix >= (int)pf->exprs.size()) return false;
                const Expr& e = pf->exprs[(size_t)ix];
                if (e.kind != ExprKind::Literal || e.basicKind != BasicKind::Int) return false;
                try { out = std::stoll(e.intText); } catch (...) { return false; }
                return true;
            }
            void writebackT(const Expr& e, const TVal& v) {
                if (e.a < 0 || e.a >= (int)pf->exprs.size()) return;
                const Expr& le = pf->exprs[(size_t)e.a];
                if (le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex) {
                    const std::string ptr = addrOfName(le);
                    if (!ptr.empty()) {
                        CellInfo info = infoForPtr(ptr);
                        if (info.native()) { storeTyped(ptr, v, info, e.a); return; }
                    }
                }
                storeToExpr(e.a, packToDyn(v, false));
            }
            TVal emitBinaryT(int idx, const Expr& e) {
                const BinOp op = (BinOp)e.op;
                const std::string ta = singleTypeOf(e.a);
                const std::string tb = e.b >= 0 ? singleTypeOf(e.b) : std::string();
                const std::string tr = singleTypeOf(idx);
                const std::string ca = parseTypeLite(ta).cat, cb = parseTypeLite(tb).cat, cr = parseTypeLite(tr).cat;
                if ((op == BinOp::And || op == BinOp::Or) && ta == "bool" && tb == "bool") {
                    TVal lt = emitValueT(e.a);
                    std::string lc = truthyT(lt, e.a);
                    if (lc.empty()) lc = truthyExpr(e.a, packToDyn(lt, false));
                    const std::string Lrhs = freshLabel(), Lshort = freshLabel(), Ljoin = freshLabel();
                    if (op == BinOp::And) brIf(lc, Lrhs, Lshort);
                    else brIf(lc, Lshort, Lrhs);
                    block(Lshort);
                    const std::string predShort = curBlock;
                    br(Ljoin);
                    const CellFacts snapPreRhs = snapFacts();
                    block(Lrhs);
                    TVal rt2 = emitValueT(e.b);
                    std::string rc = truthyT(rt2, e.b);
                    if (rc.empty()) rc = truthyExpr(e.b, packToDyn(rt2, false));
                    const CellFacts snapPostRhs = snapFacts();
                    const std::string predRhs = curBlock;
                    br(Ljoin);
                    block(Ljoin);
                    restoreFacts(mergeFacts(snapPreRhs, snapPostRhs));
                    const std::string res = fresh();
                    const std::string shortV = op == BinOp::And ? "false" : "true";
                    line(res + " = phi i1 [ " + shortV + ", %" + predShort + " ], [ " + rc + ", %" + predRhs + " ]");
                    return makeBoolT(res);
                }
                long long constK = 0;
                const bool intArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                       op == BinOp::DivInt || op == BinOp::Mod) &&
                                      ca == "int" && cb == "int" && cr == "int" && isPlainNativeType(tr);
                const bool floatArith = (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul ||
                                         op == BinOp::DivReal) &&
                                        ca == "float" && cb == "float" && cr == "float" && isPlainNativeType(tr);
                const bool divRealMixed = op == BinOp::DivReal && cr == "float" && isPlainNativeType(tr) &&
                                          ((ca == "int" || ca == "float") && (cb == "int" || cb == "float")) &&
                                          !(ca == "float" && cb == "float");
                const bool strConcat = op == BinOp::Add && ta == "string" && tb == "string" && tr == "string";
                const bool bytesConcat = op == BinOp::Add && ta == "bytes" && tb == "bytes" && tr == "bytes";
                const bool strRepeatAdd = op == BinOp::Add && ta == "string" && cb == "int" && tr == "string";
                const bool strRepeatMul = op == BinOp::Mul && ta == "string" && cb == "int" && tr == "string";
                const bool appendStr = op == BinOp::Append && ta == "string" && tb == "string" && tr == "string";
                const bool appendBytes = op == BinOp::Append && ta == "bytes" && tb == "bytes" && tr == "bytes";
                const bool intPow = op == BinOp::Pow && ca == "int" && cb == "int" && cr == "int" &&
                                    isPlainNativeType(tr) && constIntOf(e.b, constK) && constK >= 0 && constK <= 32;
                const bool shiftConst = (op == BinOp::ShiftL || op == BinOp::ShiftR) && ca == "int" && cb == "int" &&
                                        cr == "int" && isPlainNativeType(tr) && isPlainNativeType(ta) &&
                                        constIntOf(e.b, constK) && constK >= 0 && constK <= 18;
                if (!intArith && !floatArith && !divRealMixed && !strConcat && !bytesConcat && !strRepeatAdd &&
                    !strRepeatMul && !appendStr && !appendBytes && !intPow && !shiftConst)
                    return makeDynT(emitValueOld(idx));
                TVal lt = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
                TVal rt2 = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
                const auto packFallback = [&](int code) -> TVal {
                    const std::string r = binopCall(code, packToDyn(lt, false), packToDyn(rt2, false), op == BinOp::ShiftL || op == BinOp::ShiftR ? shiftBase(e.a) : 0);
                    return makeDynT(r);
                };
                if (intArith || intPow || shiftConst) {
                    if (lt.isDyn() || rt2.isDyn() || parseTypeLite(lt.typeName).cat != "int" || parseTypeLite(rt2.typeName).cat != "int")
                        return packFallback(op == BinOp::Add ? 0 : op == BinOp::Sub ? 1 : op == BinOp::Mul ? 2 : op == BinOp::DivInt ? 3 : op == BinOp::Mod ? 5 : op == BinOp::Pow ? 6 : op == BinOp::ShiftL ? 9 : 10);
                    const CellInfo rinfo = infoForType(tr);
                    const std::string rty = tyForInfo(rinfo);
                    std::string res;
                    if (intPow) {
                        res = "1";
                        for (long long i = 0; i < constK; ++i) {
                            const std::string m = fresh();
                            line(m + " = mul i128 " + res + ", " + i128OfT(lt));
                            res = m;
                        }
                    } else if (shiftConst) {
                        long long base10 = 1;
                        for (long long i = 0; i < constK; ++i) base10 *= 10;
                        const std::string x128 = i128OfT(lt);
                        const std::string m = fresh();
                        if (op == BinOp::ShiftL) line(m + " = mul i128 " + x128 + ", " + std::to_string(base10));
                        else line(m + " = sdiv i128 " + x128 + ", " + std::to_string(base10));
                        res = m;
                    } else if (op == BinOp::DivInt || op == BinOp::Mod) {
                        // i128 除法在 x86-64 上是 __divti3 库调用（链接行不带 libgcc）：结果非 i128 且
                        // 操作数均 int-32/64 型时走 i64 除法（值域内与 i128 除法等价），否则回退运行时。
                        if (rty != "i128" && lt.ty != "i128" && rt2.ty != "i128") {
                            const char* iop = op == BinOp::DivInt ? "sdiv" : "srem";
                            const std::string a64 = castIntTo(lt.v, lt.ty, "i64");
                            const std::string b64 = castIntTo(rt2.v, rt2.ty, "i64");
                            const std::string r64 = fresh();
                            line(r64 + " = " + std::string(iop) + " i64 " + a64 + ", " + b64);
                            res = castIntTo(r64, "i64", "i128");
                        } else {
                            return packFallback(op == BinOp::DivInt ? 3 : 5);
                        }
                    } else {
                        const char* iop = op == BinOp::Add ? "add" : op == BinOp::Sub ? "sub" : "mul";
                        res = fresh();
                        line(res + " = " + std::string(iop) + " i128 " + i128OfT(lt) + ", " + i128OfT(rt2));
                    }
                    TVal pres = makeNativeT(rinfo, castIntTo(res, "i128", rty));
                    if (shiftConst) writebackT(e, pres);
                    return pres;
                }
                if (floatArith || divRealMixed) {
                    auto numOk = [](const TVal& t) {
                        const std::string c = parseTypeLite(t.typeName).cat;
                        return !t.isDyn() && (c == "int" || c == "float");
                    };
                    if (!numOk(lt) || !numOk(rt2)) return packFallback(op == BinOp::Add ? 0 : op == BinOp::Sub ? 1 : op == BinOp::Mul ? 2 : 4);
                    const CellInfo rinfo = infoForType(tr);
                    const char* fop = op == BinOp::Add ? "fadd" : op == BinOp::Sub ? "fsub" : op == BinOp::Mul ? "fmul" : "fdiv";
                    const std::string r = fresh();
                    line(r + " = " + std::string(fop) + " double " + f64OfT(lt) + ", " + f64OfT(rt2));
                    return makeNativeT(rinfo, castFloatTo(r, "double", tyForInfo(rinfo)));
                }
                if (strConcat || appendStr) {
                    TVal r = concatStrT(lt, rt2, e.a, e.b);
                    if (r.isDyn()) return packFallback(0);
                    if (appendStr) writebackT(e, r);
                    return r;
                }
                if (bytesConcat || appendBytes) {
                    TVal r = concatBytesT(lt, rt2, e.a, e.b);
                    if (r.isDyn()) return packFallback(0);
                    if (appendBytes) writebackT(e, r);
                    return r;
                }
                if (strRepeatAdd || strRepeatMul) {
                    const std::string cnt = int64OfT(rt2, e.b);
                    if (cnt.empty()) return packFallback(op == BinOp::Add ? 0 : 2);
                    TVal r = repeatStrT(lt, cnt, e.a, strRepeatAdd);
                    if (r.isDyn()) return packFallback(op == BinOp::Add ? 0 : 2);
                    return r;
                }
                return makeDynT(emitValueOld(idx));
            }
            TVal emitCompareT(int idx, const Expr& e) {
                if (e.args.empty()) return makeDynT(emitValueOld(idx));
                if (e.typeSet.size() != 1) return makeDynT(emitValueOld(idx));
                std::vector<TVal> vals;
                for (const int ai : e.args) {
                    const std::string tn = singleTypeOf(ai);
                    const std::string c = parseTypeLite(tn).cat;
                    if (tn.empty() || !(c == "int" || c == "float" || c == "bool" || tn == "string" || tn == "bytes"))
                        return makeDynT(emitValueOld(idx));
                    vals.push_back(emitValueT(ai));
                }
                std::string acc;
                const size_t pairs = vals.size() - 1;
                for (size_t i = 0; i < pairs; ++i) {
                    const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                    const TVal& a = vals[i];
                    const TVal& b = vals[i + 1];
                    const std::string ca2 = a.isDyn() ? "" : parseTypeLite(a.typeName).cat;
                    const std::string cb2 = b.isDyn() ? "" : parseTypeLite(b.typeName).cat;
                    std::string t;
                    if (!a.isDyn() && !b.isDyn() && (ca2 == "int" || ca2 == "bool") && (cb2 == "int" || cb2 == "bool")) {
                        const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                        t = fresh();
                        line(t + " = icmp " + std::string(pred) + " i128 " + i128OfT(a) + ", " + i128OfT(b));
                    } else if (!a.isDyn() && !b.isDyn() && ca2 == "float" && cb2 == "float") {
                        const std::string ad = f64OfT(a), bd = f64OfT(b);
                        const std::string flt = fresh(), feq = fresh(), o1 = fresh(), ord = fresh();
                        line(flt + " = fcmp olt double " + ad + ", " + bd);
                        line(feq + " = fcmp oeq double " + ad + ", " + bd);
                        line(o1 + " = select i1 " + flt + ", i64 -1, i64 1");
                        line(ord + " = select i1 " + feq + ", i64 0, i64 " + o1);
                        t = cmpFromOrd(code, ord);
                    } else if (!a.isDyn() && !b.isDyn() &&
                               (a.kind == CellKind::Str || a.kind == CellKind::Bytes) && a.kind == b.kind) {
                        std::string pa, la, pb, lb;
                        if (a.kind == CellKind::Str) {
                            std::string ka, kb;
                            strFieldsOf(a, e.args[i], pa, la, ka);
                            strFieldsOf(b, e.args[i + 1], pb, lb, kb);
                        } else {
                            std::string oa, ob;
                            std::string pa0, pb0;
                            bytesFieldsOf(a, e.args[i], pa0, oa, la);
                            bytesFieldsOf(b, e.args[i + 1], pb0, ob, lb);
                            pa = fresh(); pb = fresh();
                            line(pa + " = getelementptr inbounds i8, ptr " + pa0 + ", i64 " + oa);
                            line(pb + " = getelementptr inbounds i8, ptr " + pb0 + ", i64 " + ob);
                        }
                        if (la.empty() || lb.empty()) {
                            t = fresh();
                            line(t + " = call i1 @rp.rt.cmp(i64 " + std::to_string(code) + ", %rp.Value " +
                                 packToDyn(a, false) + ", %rp.Value " + packToDyn(b, false) + ")");
                        } else {
                        const std::string lalt = fresh(), minlen = fresh(), m = fresh();
                        const std::string meq = fresh(), mneg = fresh(), leneq = fresh();
                        const std::string slt = fresh(), seq = fresh(), o1 = fresh(), ord = fresh();
                        line(lalt + " = icmp ult i64 " + la + ", " + lb);
                        line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                        line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                        line(meq + " = icmp eq i32 " + m + ", 0");
                        line(mneg + " = icmp slt i32 " + m + ", 0");
                        line(leneq + " = icmp eq i64 " + la + ", " + lb);
                        const std::string t1 = fresh();
                        line(t1 + " = and i1 " + meq + ", " + lalt);
                        line(slt + " = or i1 " + mneg + ", " + t1);
                        line(seq + " = and i1 " + meq + ", " + leneq);
                        line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                        line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                        t = cmpFromOrd(code, ord);
                        }
                    } else {
                        t = fresh();
                        line(t + " = call i1 @rp.rt.cmp(i64 " + std::to_string(code) + ", %rp.Value " +
                             packToDyn(a, false) + ", %rp.Value " + packToDyn(b, false) + ")");
                    }
                    if (acc.empty()) acc = t;
                    else {
                        const std::string na = fresh();
                        line(na + " = and i1 " + acc + ", " + t);
                        acc = na;
                    }
                }
                if (acc.empty()) return makeBoolT("true");
                return makeBoolT(acc);
            }
            bool storeNativeIndexWrite(const Expr& e, const TVal& val, int valExpr) {
                if (e.kind != ExprKind::Index || e.a < 0 || e.b < 0) return false;
                const Expr& base = pf->exprs[(size_t)e.a];
                if (base.kind != ExprKind::Name && base.kind != ExprKind::DotIndex) return false;
                const std::string ptr = addrOfName(base);
                if (ptr.empty()) return false;
                CellInfo info = infoForPtr(ptr);
                if (!info.native()) return false;
                TVal idxT = emitValueT(e.b);
                const std::string iraw = int64OfT(idxT, e.b);
                if (iraw.empty()) return false;
                const auto byteOf = [&](const TVal& v) -> std::string {
                    std::string x = int64OfT(v, valExpr);
                    if (x.empty()) x = dynField(packToDyn(v, false), 1);
                    const std::string b8 = fresh();
                    line(b8 + " = trunc i64 " + x + " to i8");
                    return b8;
                };
                if (info.kind == CellKind::Bytes) {
                    TVal bt = loadTyped(ptr, infoForType("bytes"));
                    const std::string p = extractField("%rp.Bytes", bt.v, 0);
                    const std::string off = extractField("%rp.Bytes", bt.v, 1);
                    const std::string la = extractField("%rp.Bytes", bt.v, 2);
                    const std::string own = extractField("%rp.Bytes", bt.v, 3);
                    const std::string negOff = fresh(), llen = fresh(), cLo = fresh(), cHi = fresh(), cIn = fresh();
                    line(negOff + " = sub i64 0, " + off);
                    line(llen + " = sub i64 " + la + ", " + off);
                    line(cLo + " = icmp sge i64 " + iraw + ", " + negOff);
                    line(cHi + " = icmp slt i64 " + iraw + ", " + llen);
                    line(cIn + " = and i1 " + cLo + ", " + cHi);
                    const std::string Lin = freshLabel(), Lext = freshLabel(), Ljoin = freshLabel();
                    brIf(cIn, Lin, Lext);
                    block(Lin);
                    const std::string cOwn = fresh(), Lown = freshLabel(), Lcow = freshLabel(), Lwrite = freshLabel();
                    line(cOwn + " = icmp eq i64 " + own + ", 1");
                    brIf(cOwn, Lown, Lcow);
                    block(Lown);
                    const std::string predOwn = curBlock;
                    br(Lwrite);
                    block(Lcow);
                    TVal copied = copyBytesNative(bt);
                    const std::string cown2 = fresh();
                    line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                    const std::string p2 = extractField("%rp.Bytes", copied.v, 0);
                    const std::string off2 = extractField("%rp.Bytes", copied.v, 1);
                    const std::string predCow = curBlock;
                    br(Lwrite);
                    block(Lwrite);
                    const std::string useP = fresh(), useOff = fresh();
                    line(useP + " = phi ptr [ " + p + ", %" + predOwn + " ], [ " + p2 + ", %" + predCow + " ]");
                    line(useOff + " = phi i64 [ " + off + ", %" + predOwn + " ], [ " + off2 + ", %" + predCow + " ]");
                    const std::string eff = fresh(), eb = fresh();
                    line(eff + " = add i64 " + iraw + ", " + useOff);
                    line(eb + " = getelementptr inbounds i8, ptr " + useP + ", i64 " + eff);
                    line("store i8 " + byteOf(val) + ", ptr " + eb);
                    br(Ljoin);
                    block(Lext);
                    const std::string negIdx = fresh(), useNeg = fresh(), candOff = fresh(), cOff = fresh(), newOff = fresh();
                    const std::string idx1 = fresh(), cLen = fresh(), newLen = fresh(), tot = fresh();
                    line(negIdx + " = sub i64 0, " + iraw);
                    line(useNeg + " = icmp slt i64 " + iraw + ", 0");
                    line(candOff + " = select i1 " + useNeg + ", i64 " + negIdx + ", i64 " + off);
                    line(cOff + " = icmp ugt i64 " + candOff + ", " + off);
                    line(newOff + " = select i1 " + cOff + ", i64 " + candOff + ", i64 " + off);
                    line(idx1 + " = add i64 " + iraw + ", 1");
                    line(cLen + " = icmp sgt i64 " + idx1 + ", " + llen);
                    line(newLen + " = select i1 " + cLen + ", i64 " + idx1 + ", i64 " + llen);
                    line(tot + " = add i64 " + newOff + ", " + newLen);
                    const std::string nb = fresh(), zsz = fresh();
                    line(nb + " = call ptr @malloc(i64 " + tot + ")");
                    line(zsz + " = icmp ne i64 " + tot + ", 0");
                    const std::string Lz1 = freshLabel(), Lz2 = freshLabel(), Lcp = freshLabel(), Lsk = freshLabel();
                    brIf(zsz, Lz1, Lz2);
                    block(Lz1);
                    line("call ptr @memset(ptr " + nb + ", i32 0, i64 " + tot + ")");
                    br(Lz2);
                    block(Lz2);
                    const std::string dstOff = fresh(), dst = fresh(), srcOk = fresh();
                    line(dstOff + " = sub i64 " + newOff + ", " + off);
                    line(dst + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + dstOff);
                    line(srcOk + " = icmp ne i64 " + la + ", 0");
                    brIf(srcOk, Lcp, Lsk);
                    block(Lcp);
                    line("call ptr @memcpy(ptr " + dst + ", ptr " + p + ", i64 " + la + ")");
                    br(Lsk);
                    block(Lsk);
                    const std::string epos = fresh(), eptr = fresh();
                    line(epos + " = add i64 " + iraw + ", " + newOff);
                    line(eptr + " = getelementptr inbounds i8, ptr " + nb + ", i64 " + epos);
                    line("store i8 " + byteOf(val) + ", ptr " + eptr);
                    TVal nv = makeBytesFromParts(nb, newOff, tot, "1", 1);
                    freshTypedBytes.insert(nv.v);
                    freeOldBytes(ptr);
                    line("store %rp.Bytes " + nv.v + ", ptr " + ptr);
                    br(Ljoin);
                    block(Ljoin);
                    return true;
                }
                if (info.kind == CellKind::Str) {
                    TVal bt = loadTyped(ptr, infoForType("string"));
                    std::string p, len, k2;
                    if (!strFieldsOf(bt, e.a, p, len, k2)) return false;
                    if (len.empty()) return false;
                    const std::string cLo = fresh(), cHi = fresh(), cIn = fresh();
                    line(cLo + " = icmp sge i64 " + iraw + ", 0");
                    line(cHi + " = icmp slt i64 " + iraw + ", " + len);
                    line(cIn + " = and i1 " + cLo + ", " + cHi);
                    const std::string Lin = freshLabel(), Ljoin = freshLabel();
                    brIf(cIn, Lin, Ljoin);
                    block(Lin);
                    if (provOf(ptr) == 2) {
                        const std::string eb = fresh();
                        line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 " + iraw);
                        line("store i8 " + byteOf(val) + ", ptr " + eb);
                        br(Ljoin);
                    } else {
                        bt.lenVal = len;
                        TVal copied = heapCopyStringNative(bt);
                        nativeStrDecrefOld(ptr);
                        line("store %rp.Str " + copied.v + ", ptr " + ptr);
                        cellProv[ptr] = 1;
                        setCellLen(ptr, len, e.a);

                        const std::string p2 = extractField("%rp.Str", copied.v, 0);
                        const std::string eb = fresh();
                        line(eb + " = getelementptr inbounds i8, ptr " + p2 + ", i64 " + iraw);
                        line("store i8 " + byteOf(val) + ", ptr " + eb);
                        br(Ljoin);
                    }
                    block(Ljoin);
                    return true;
                }
                if (info.kind == CellKind::Tuple) {
                    long long k = 0;
                    const int n = (int)info.shape.elemTypes.size();
                    std::string elemPtr;
                    if (constIntOf(e.b, k)) {
                        const long long adj = k < 0 ? k + n : k;
                        if (adj < 0 || adj >= n) return false;
                        elemPtr = fresh();
                        line(elemPtr + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(adj));
                        storeTyped(elemPtr, val, infoForType(info.shape.elemTypes[(size_t)adj]), valExpr);
                        return true;
                    }
                    const std::string adj = fresh(), neg = fresh();
                    line(neg + " = icmp slt i64 " + iraw + ", 0");
                    const std::string nn = fresh();
                    line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                    line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                    elemPtr = "";
                    for (int i = 0; i < n; ++i) {
                        const std::string ep = fresh();
                        line(ep + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(i));
                        if (elemPtr.empty()) { elemPtr = ep; continue; }
                        const std::string c = fresh(), sel = fresh();
                        line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                        line(sel + " = select i1 " + c + ", ptr " + ep + ", ptr " + elemPtr);
                        elemPtr = sel;
                    }
                    if (elemPtr.empty()) return false;
                    // 动态下标写异型元组：按元素实际类型分派不可行，退回旧路径（已发射下标表达式，改走旧写路径会重复副作用，故此处按首元素类型存）
                    storeTyped(elemPtr, val, infoForType(info.shape.elemTypes[0]), valExpr);
                    return true;
                }
                return false;
            }
            TVal emitValueT(int idx) {
                TVal r = emitValueTCore(idx);
                if (!r.isDyn() && pf) {
                    if (r.kind == CellKind::Str && r.lenVal.empty()) {
                        const long long L = exprStrLen(idx);
                        if (L >= 0) r.lenVal = std::to_string(L);
                    } else if (r.kind == CellKind::Tuple && idx >= 0 && idx < (int)pf->exprs.size()) {
                        const Expr& ex = pf->exprs[(size_t)idx];
                        const int n = (int)r.shape.elemTypes.size();
                        if (n > 0 && (int)ex.strElemLens.size() == n) {
                            const auto fit = tupleElemFacts.find(r.v);
                            bool need = fit == tupleElemFacts.end();
                            if (!need)
                                for (int i = 0; i < n; ++i)
                                    if (r.shape.elemTypes[(size_t)i] == "string" && fit->second[(size_t)i].second.empty() &&
                                        ex.strElemLens[(size_t)i] >= 0) { need = true; break; }
                            if (need) {
                                std::vector<std::pair<int, std::string>> facts;
                                for (int i = 0; i < n; ++i) {
                                    int aux = -1;
                                    std::string lv;
                                    if (fit != tupleElemFacts.end() && i < (int)fit->second.size()) {
                                        aux = fit->second[(size_t)i].first;
                                        lv = fit->second[(size_t)i].second;
                                    }
                                    if (lv.empty() && ex.strElemLens[(size_t)i] >= 0)
                                        lv = std::to_string(ex.strElemLens[(size_t)i]);
                                    facts.emplace_back(aux, lv);
                                }
                                tupleElemFacts[r.v] = std::move(facts);
                            }
                        }
                    }
                }
                return r;
            }
            TVal emitValueTCore(int idx) {
                if (idx < 0 || idx >= (int)pf->exprs.size()) return makeDynT(noneVal());
                const Expr& e = pf->exprs[(size_t)idx];
                switch (e.kind) {
                    case ExprKind::Literal: {
                        std::string sym;
                        if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                            sym = litSymFor(fileId, 'e', idx, e.textValue, e.basicKind == BasicKind::Bytes);
                        return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
                    }
                    case ExprKind::Name: {
                        if (e.bindModule) return makeDynT(noneVal());
                        const std::string ptr = addrOfName(e);
                        if (!ptr.empty()) return loadNameTyped(ptr);
                        return makeDynT(noneVal());
                    }
                    case ExprKind::DotIndex: {
                        const std::string ptr = addrOfName(e);
                        if (!ptr.empty()) return loadNameTyped(ptr);
                        const std::string& mem = e.parts.empty() ? std::string() : e.parts[0];
                        const bool digits = !mem.empty() && mem.find_first_not_of("0123456789") == std::string::npos;
                        if (digits && e.a >= 0 && singleTypeOf(e.a) == "tuple") {
                            TVal bt = emitValueT(e.a);
                            if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                                long long k = 0;
                                try { k = std::stoll(mem); } catch (...) { k = -1; }
                                const int n = (int)bt.shape.elemTypes.size();
                                const long long adj = k < 0 ? k + n : k;
                                if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                                return makeNoneT();
                            }
                            return makeDynT(callRt("index", "%rp.Value " + packToDyn(bt, true) + ", %rp.Value " + intConstText(mem)));
                        }
                        return makeDynT(emitValueOld(idx));
                    }
                    case ExprKind::Index: {
                        const std::string ta = singleTypeOf(e.a);
                        const std::string tb = singleTypeOf(e.b);
                        if ((ta == "string" || ta == "bytes" || ta == "tuple") && parseTypeLite(tb).cat == "int") {
                            TVal bt = emitValueT(e.a);
                            TVal it = emitValueT(e.b);
                            const std::string iraw = int64OfT(it, e.b);
                            auto packIdxFallback = [&]() -> TVal {
                                return makeDynT(callRt("index", "%rp.Value " + packToDyn(bt, true) + ", %rp.Value " + packToDyn(it, false)));
                            };
                            if (iraw.empty()) return packIdxFallback();
                            if (ta == "string") {
                                std::string p, len, k;
                                if (!strFieldsOf(bt, e.a, p, len, k)) return packIdxFallback();
                                const std::string ep = fresh(), byte = fresh(), buf = fresh();
                                line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + iraw);
                                line(byte + " = load i8, ptr " + ep);
                                line(buf + " = call ptr @malloc(i64 1)");
                                line("store i8 " + byte + ", ptr " + buf);
                                return makeStrFromParts(buf, "1", 0);
                            }
                            if (ta == "bytes") {
                                std::string p, off, len;
                                if (!bytesFieldsOf(bt, e.a, p, off, len)) return packIdxFallback();
                                const std::string eff = fresh(), ep = fresh(), byte = fresh(), bz = fresh();
                                line(eff + " = add i64 " + iraw + ", " + off);
                                line(ep + " = getelementptr inbounds i8, ptr " + p + ", i64 " + eff);
                                line(byte + " = load i8, ptr " + ep);
                                line(bz + " = zext i8 " + byte + " to i64");
                                const std::string tr2 = singleTypeOf(idx);
                                CellInfo rinfo = (parseTypeLite(tr2).cat == "int" && isPlainNativeType(tr2)) ? infoForType(tr2) : infoForType("int-64");
                                return makeNativeT(rinfo, castIntTo(bz, "i64", tyForInfo(rinfo)));
                            }
                            if (!bt.isDyn() && bt.kind == CellKind::Tuple) {
                                const int n = (int)bt.shape.elemTypes.size();
                                long long k = 0;
                                if (constIntOf(e.b, k)) {
                                    const long long adj = k < 0 ? k + n : k;
                                    if (adj >= 0 && adj < n) return tupleElemTVal(bt, bt.shape, (size_t)adj);
                                    return makeNoneT();
                                }
                                bool sameType = n > 0;
                                for (const std::string& et : bt.shape.elemTypes)
                                    if (!isPlainNativeType(et) || et == "tuple" || et != bt.shape.elemTypes[0]) sameType = false;
                                if (sameType) {
                                    const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                    line(neg + " = icmp slt i64 " + iraw + ", 0");
                                    line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                                    line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                    CellInfo einfo = infoForType(bt.shape.elemTypes[0]);
                                    std::string acc = tupleElemTVal(bt, bt.shape, 0).v;
                                    for (int i = 1; i < n; ++i) {
                                        const std::string ev = tupleElemTVal(bt, bt.shape, (size_t)i).v;
                                        const std::string c = fresh(), sel = fresh();
                                        const std::string ety = tyForInfo(einfo);
                                        line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                        line(sel + " = select i1 " + c + ", " + ety + " " + ev + ", " + ety + " " + acc);
                                        acc = sel;
                                    }
                                    return makeNativeT(einfo, acc);
                                }
                            }
                            return packIdxFallback();
                        }
                        return makeDynT(emitValueOld(idx));
                    }
                    case ExprKind::Unary: {
                        if (e.op == (uint8_t)UnOp::Not) {
                            TVal at = e.a >= 0 ? emitValueT(e.a) : makeNoneT();
                            std::string c = truthyT(at, e.a);
                            if (c.empty()) c = truthyExpr(e.a, packToDyn(at, false));
                            const std::string nc = fresh();
                            line(nc + " = xor i1 " + c + ", true");
                            return makeBoolT(nc);
                        }
                        const std::string ta = singleTypeOf(e.a);
                        const std::string tr = singleTypeOf(idx);
                        const std::string ca = parseTypeLite(ta).cat;
                        if ((ca == "int" || ca == "float") && tr == ta && isPlainNativeType(tr)) {
                            TVal at = emitValueT(e.a);
                            if (!at.isDyn() && parseTypeLite(at.typeName).cat == ca) {
                                CellInfo rinfo = infoForType(tr);
                                if (ca == "int") {
                                    const std::string x = fresh();
                                    line(x + " = sub i128 0, " + i128OfT(at));
                                    return makeNativeT(rinfo, castIntTo(x, "i128", tyForInfo(rinfo)));
                                }
                                const std::string x = fresh();
                                line(x + " = fneg " + at.ty + " " + at.v);
                                return makeNativeT(rinfo, castFloatTo(x, at.ty, tyForInfo(rinfo)));
                            }
                            return makeDynT(callRt("neg", "%rp.Value " + packToDyn(at, false)));
                        }
                        return makeDynT(emitValueOld(idx));
                    }
                    case ExprKind::Binary: return emitBinaryT(idx, e);
                    case ExprKind::Compare: return emitCompareT(idx, e);
                    case ExprKind::Assign: {
                        if (e.b >= 0 && e.a >= 0) {
                            const Expr& tgt0 = pf->exprs[(size_t)e.a];
                            if (tgt0.kind == ExprKind::Name) {
                                const std::string ptr0 = addrOfName(tgt0);
                                if (!ptr0.empty()) {
                                    const CellInfo inf0 = infoForPtr(ptr0);
                                    std::string text;
                                    if (inf0.kind == CellKind::Str && inf0.inlineLen > 0 &&
                                        constStringOfExpr(e.b, text) && (long long)text.size() <= inf0.inlineLen) {
                                        return storeInlineText(ptr0, inf0, text);
                                    }
                                }
                            }
                        }
                        TVal v = e.b >= 0 ? emitValueT(e.b) : makeNoneT();
                        if (e.a >= 0) {
                            const Expr& tgt = pf->exprs[(size_t)e.a];
                            if (tgt.kind == ExprKind::Name || tgt.kind == ExprKind::DotIndex) {
                                const std::string ptr = addrOfName(tgt);
                                if (!ptr.empty()) {
                                    CellInfo info = infoForPtr(ptr);
                                    if (info.native()) return storeTyped(ptr, v, info, e.b);
                                    storeTo(ptr, packToDyn(v, false), typeNeedsCopy(e.b), e.b);
                                    return v;
                                }
                            } else if (tgt.kind == ExprKind::Index) {
                                if (storeNativeIndexWrite(tgt, v, e.b)) return v;
                            }
                            storeToExpr(e.a, packToDyn(v, false), e.b);
                        }
                        return v;
                    }
                    case ExprKind::Tuple: {
                        bool can = singleTypeOf(idx) == "tuple" && !e.args.empty() && e.args.size() <= 64;
                        if (can) {
                            for (const int ai : e.args) {
                                const std::string tn = singleTypeOf(ai);
                                if (tn.empty() || tn == "tuple" || !isPlainNativeType(tn)) can = false;
                            }
                        }
                        if (!can) return makeDynT(emitValueOld(idx));
                        std::vector<TVal> elems;
                        bool ok = true;
                        for (const int ai : e.args) {
                            TVal ev = emitValueT(ai);
                            if (ev.isDyn() || ev.kind == CellKind::Tuple) { ok = false; elems.push_back(ev); continue; }
                            elems.push_back(convertNativeToInfo(ev, infoForType(singleTypeOf(ai))));
                        }
                        if (!ok) {
                            const int n = (int)elems.size();
                            const std::string arr = fresh();
                            line(arr + " = alloca [" + std::to_string(n > 0 ? n : 1) + " x %rp.Value]");
                            for (int i = 0; i < n; ++i) {
                                const std::string ep = fresh();
                                line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(i));
                                std::string dv;
                                if (elems[(size_t)i].isDyn()) dv = emitStrEscapeCopy(elems[(size_t)i].v);
                                else dv = packToDyn(escapeCopyNative(elems[(size_t)i]), false);
                                line("store %rp.Value " + dv + ", ptr " + ep);
                            }
                            return makeDynT(callRt("pack", "ptr " + arr + ", i64 " + std::to_string(n)));
                        }
                        std::vector<std::string> ets;
                        for (const int ai : e.args) ets.push_back(singleTypeOf(ai));
                        bool sok = false;
                        TupleShape sh = shapeFromElemTypes(ets, sok);
                        if (!sok) return makeDynT(emitValueOld(idx));
                        return buildTupleT(elems, sh);
                    }
                    case ExprKind::Call: return emitCallT(e, idx, nullptr);
                    case ExprKind::ArrowSeg: {
                        // 单 ↑ 字符串形态原生化：接整数=重复（cnt+1 份）、接字符串=拼接；
                        // 左值为可写回名称时写回（同旧 emitArrowSeg 口径），其余形态回退旧路径。
                        if (e.arrowRun == "\xE2\x86\x91" && e.a >= 0 && e.b >= 0 && singleTypeOf(idx) == "string") {
                            const std::string ta = singleTypeOf(e.a), tb = singleTypeOf(e.b);
                            const Expr& le = pf->exprs[(size_t)e.a];
                            if (le.kind != ExprKind::Index) {
                                const bool wb = le.kind == ExprKind::Name || le.kind == ExprKind::DotIndex;
                                if (ta == "string" && parseTypeLite(tb).cat == "int") {
                                    TVal lt = emitValueT(e.a);
                                    TVal rt2 = emitValueT(e.b);
                                    const std::string cnt = int64OfT(rt2, e.b);
                                    if (!cnt.empty()) {
                                        TVal r = repeatStrT(lt, cnt, e.a, true);
                                        if (!r.isDyn()) { if (wb) writebackT(e, r); return r; }
                                    }
                                } else if (ta == "string" && tb == "string") {
                                    TVal lt = emitValueT(e.a);
                                    TVal rt2 = emitValueT(e.b);
                                    TVal r = concatStrT(lt, rt2, e.a, e.b);
                                    if (!r.isDyn()) { if (wb) writebackT(e, r); return r; }
                                }
                            }
                        }
                        return makeDynT(emitValueOld(idx));
                    }
                    default: return makeDynT(emitValueOld(idx));
                }
            }
            std::string emitValue(int idx) {
                TVal t = emitValueT(idx);
                if (t.kind == CellKind::Tuple) return packToDyn(t, true);
                return packToDyn(t, false);
            }
            std::string emitBinary(const Expr& e) {
                const BinOp op = (BinOp)e.op;
                // 字面量串拼接/重复在编译期折叠成只读常量（负计数得空串，与 rt.repeat 一致）。
                if (op == BinOp::Add) {
                    std::string la, rb;
                    if (literalStringOf(e.a, la) && literalStringOf(e.b, rb) && la.size() + rb.size() <= kFoldStrMax)
                        return foldedStringConst(la + rb);
                }
                const std::string av = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
                if (op == BinOp::And || op == BinOp::Or) {
                    const std::string c = truthyExpr(e.a, av);
                    const std::string Lrhs = freshLabel(), Lshort = freshLabel(), Ljoin = freshLabel();
                    if (op == BinOp::And) brIf(c, Lrhs, Lshort); else brIf(c, Lshort, Lrhs);
                    block(Lshort);
                    br(Ljoin);
                    block(Lrhs);
                    const std::string bv = e.b >= 0 ? emitValue(e.b) : std::string(noneVal());
                    const std::string tg = boolTagOf(e.b, bv);
                    br(Ljoin);
                    block(Ljoin);
                    const std::string tag = fresh();
                    const std::string shortTag = op == BinOp::And ? "1" : "2";
                    line(tag + " = phi i64 [ " + shortTag + ", %" + Lshort + " ], [ " + tg + ", %" + Lrhs + " ]");
                    const std::string v = fresh();
                    line(v + " = insertvalue %rp.Value zeroinitializer, i64 " + tag + ", 0");
                    return v;
                }
                std::string bv;
                bool hasB = e.b >= 0;
                if (hasB) bv = emitValue(e.b);
                else if (op == BinOp::ShiftL || op == BinOp::ShiftR) { bv = intConstText("1"); hasB = true; }
                else if (op == BinOp::RemoveFirst) { bv = intConstText("-1"); hasB = true; }
                if (!hasB) return av;
                const bool fastInt = e.b >= 0 && isInt64TypeSet(e.a) && isInt64TypeSet(e.b);
                const bool fastFloat = e.b >= 0 && isFloat64TypeSet(e.a) && isFloat64TypeSet(e.b);
                const bool fastString = e.b >= 0 && isStringTypeSet(e.a) && isStringTypeSet(e.b);
                const bool fastStringInt = e.b >= 0 && isStringTypeSet(e.a) && isInt64TypeSet(e.b);
                switch (op) {
                    case BinOp::Add: return fastInt ? fastIntBinop(0, av, bv) : fastFloat ? fastFloatBinop(0, av, bv) : fastString ? fastStringConcat(av, bv) : fastStringInt ? fastStringRepeat(av, bv, true) : binopCall(0, av, bv);
                    case BinOp::Sub: return fastInt ? fastIntBinop(1, av, bv) : fastFloat ? fastFloatBinop(1, av, bv) : binopCall(1, av, bv);
                    case BinOp::Mul: return fastInt ? fastIntBinop(2, av, bv) : fastFloat ? fastFloatBinop(2, av, bv) : binopCall(2, av, bv);
                    case BinOp::DivInt: return fastInt ? fastIntBinop(3, av, bv) : binopCall(3, av, bv);
                    case BinOp::DivReal: return fastFloat ? fastFloatBinop(4, av, bv) : binopCall(4, av, bv);
                    case BinOp::Mod: return fastInt ? fastIntBinop(5, av, bv) : binopCall(5, av, bv);
                    case BinOp::Pow: return binopCall(6, av, bv);
                    case BinOp::Append: {
                        const std::string r = freshRt("append", "%rp.Value " + av + ", %rp.Value " + bv);
                        shiftWriteback(e, r);
                        return r;
                    }
                    case BinOp::RemoveFirst: {
                        const std::string r = binopCall(8, av, bv);
                        shiftWriteback(e, r);
                        return r;
                    }
                    case BinOp::ShiftL: {
                        const std::string r = binopCall(9, av, bv, shiftBase(e.a));
                        shiftWriteback(e, r);
                        return r;
                    }
                    case BinOp::ShiftR: {
                        const std::string r = binopCall(10, av, bv, shiftBase(e.a));
                        shiftWriteback(e, r);
                        return r;
                    }
                    default: return binopCall(0, av, bv);
                }
            }
            std::string emitCompare(const Expr& e) {
                if (e.args.empty()) return tagConst(2);
                std::vector<std::string> vals;
                for (const int ai : e.args) vals.push_back(emitValue(ai));
                std::string acc;
                const size_t pairs = vals.size() - 1;
                for (size_t i = 0; i < pairs; ++i) {
                    const int code = i < e.ops.size() ? (int)e.ops[i] : 0;
                    std::string t;
                    if (isInt64TypeSet(e.args[i]) && isInt64TypeSet(e.args[i + 1])) {
                        // rt.cmp 码口径：0 等 1 不等 2 小于 3 大于 4 小于等于 5 大于等于
                        const char* pred = code == 0 ? "eq" : code == 1 ? "ne" : code == 2 ? "slt" : code == 3 ? "sgt" : code == 4 ? "sle" : "sge";
                        const std::string alo2 = fresh(), blo2 = fresh();
                        line(alo2 + " = extractvalue %rp.Value " + vals[i] + ", 1");
                        line(blo2 + " = extractvalue %rp.Value " + vals[i + 1] + ", 1");
                        t = fresh();
                        line(t + " = icmp " + pred + " i64 " + alo2 + ", " + blo2);
                    } else if (isFloat64TypeSet(e.args[i]) && isFloat64TypeSet(e.args[i + 1])) {
                        // float-64 直算：fcmp 出 ord 再落码，与 rt.cmp 浮点路（含 NaN）逐项一致
                        const std::string ad = fresh(), bd = fresh(), flt = fresh(), feq = fresh();
                        const std::string o1 = fresh(), ord = fresh();
                        line(ad + " = extractvalue %rp.Value " + vals[i] + ", 3");
                        line(bd + " = extractvalue %rp.Value " + vals[i + 1] + ", 3");
                        line(flt + " = fcmp olt double " + ad + ", " + bd);
                        line(feq + " = fcmp oeq double " + ad + ", " + bd);
                        line(o1 + " = select i1 " + flt + ", i64 -1, i64 1");
                        line(ord + " = select i1 " + feq + ", i64 0, i64 " + o1);
                        t = cmpFromOrd(code, ord);
                    } else if ((isStringTypeSet(e.args[i]) && isStringTypeSet(e.args[i + 1])) ||
                               (isBytesTypeSet(e.args[i]) && isBytesTypeSet(e.args[i + 1]))) {
                        // string/bytes 直算：minlen memcmp + 长度破平，与 rt.cmp strpath 逐项一致
                        const std::string pa = fresh(), pb = fresh(), la = fresh(), lb = fresh();
                        const std::string lalt = fresh(), minlen = fresh(), m = fresh();
                        const std::string meq = fresh(), mneg = fresh(), leneq = fresh();
                        const std::string slt = fresh(), seq = fresh(), o1 = fresh(), ord = fresh();
                        line(pa + " = extractvalue %rp.Value " + vals[i] + ", 4");
                        line(pb + " = extractvalue %rp.Value " + vals[i + 1] + ", 4");
                        line(la + " = extractvalue %rp.Value " + vals[i] + ", 5");
                        line(lb + " = extractvalue %rp.Value " + vals[i + 1] + ", 5");
                        line(lalt + " = icmp ult i64 " + la + ", " + lb);
                        line(minlen + " = select i1 " + lalt + ", i64 " + la + ", i64 " + lb);
                        line(m + " = call i32 @memcmp(ptr " + pa + ", ptr " + pb + ", i64 " + minlen + ")");
                        line(meq + " = icmp eq i32 " + m + ", 0");
                        line(mneg + " = icmp slt i32 " + m + ", 0");
                        line(leneq + " = icmp eq i64 " + la + ", " + lb);
                        const std::string t1 = fresh(), t2 = fresh();
                        line(t1 + " = and i1 " + meq + ", " + lalt);
                        line(slt + " = or i1 " + mneg + ", " + t1);
                        line(seq + " = and i1 " + meq + ", " + leneq);
                        line(o1 + " = select i1 " + slt + ", i64 -1, i64 1");
                        line(ord + " = select i1 " + seq + ", i64 0, i64 " + o1);
                        (void)t2;
                        t = cmpFromOrd(code, ord);
                    } else {
                        t = fresh();
                        line(t + " = call i1 @rp.rt.cmp(i64 " + std::to_string(code) + ", %rp.Value " + vals[i] +
                             ", %rp.Value " + vals[i + 1] + ")");
                    }
                    if (acc.empty()) acc = t;
                    else {
                        const std::string na = fresh();
                        line(na + " = and i1 " + acc + ", " + t);
                        acc = na;
                    }
                }
                if (acc.empty()) return tagConst(2);
                return boolFromCond(acc);
            }
            std::string emitArrowSeg(int idx) {
                const Expr& e = pf->exprs[(size_t)idx];
                // 单个 ↑ 且两侧为字面量时编译期折叠（02 篇字符串 ↑：接字符串=拼接、接整数=再追加 cnt 份，
                // 无右侧=自重复一份、空串成一个空格）；负计数得空串，与 rt.repeat/rt.inc1 一致。
                if (e.arrowRun == "\xE2\x86\x91") {
                    std::string base;
                    if (literalStringOf(e.a, base)) {
                        if (e.b >= 0) {
                            long long n = 0;
                            if (literalInt64Of(e.b, n)) {
                                const __int128 copies = (__int128)n + 1;
                                const __int128 tot = copies <= 0 ? 0 : (__int128)base.size() * copies;
                                if (tot <= (__int128)kFoldStrMax) {
                                    std::string out;
                                    out.reserve((size_t)tot);
                                    for (__int128 i = 0; i < copies; ++i) out += base;
                                    return foldedStringConst(out);
                                }
                            } else {
                                std::string rhs;
                                if (literalStringOf(e.b, rhs) && base.size() + rhs.size() <= kFoldStrMax)
                                    return foldedStringConst(base + rhs);
                            }
                        } else {
                            return foldedStringConst(base.empty() ? std::string(" ") : base + base);
                        }
                    }
                }
                std::string cur = e.a >= 0 ? emitValue(e.a) : std::string(noneVal());
                struct Grp { bool up; int k; };
                std::vector<Grp> groups;
                for (size_t i = 0; i + 3 <= e.arrowRun.size(); i += 3) {
                    const unsigned char b2 = (unsigned char)e.arrowRun[i + 1];
                    const unsigned char b3 = (unsigned char)e.arrowRun[i + 2];
                    const bool up = (b2 == 0x86 && b3 == 0x91);
                    if (!groups.empty() && groups.back().up == up) groups.back().k++;
                    else groups.push_back({up, 1});
                }
                const bool hasRight = e.b >= 0;
                // 数值箭头静态单成员直算：与 Binary 快路径同口径（↑ 加、↓ 减、↑↑ 乘、
                // 无右操作数加/减 1），免 rt.binop/rt.inc1 标签分派；↓↓ 结果恒 float，
                // 其后组按 float 口径续算；异型/未知组回退通用路径，语义不变。
                bool curInt = e.a >= 0 && isInt64TypeSet(e.a);
                bool curFloat = e.a >= 0 && isFloat64TypeSet(e.a);
                bool curString = e.a >= 0 && isStringTypeSet(e.a);
                const bool rightInt = hasRight && isInt64TypeSet(e.b);
                const bool rightFloat = hasRight && isFloat64TypeSet(e.b);
                const bool rightString = hasRight && isStringTypeSet(e.b);
                const std::string oneIntTxt = intConstText("1");
                const std::string oneFloatTxt = "{ i64 4, i64 0, i64 0, double 1.000000e+00, ptr null, i64 0 }";
                const bool leftWriteable = e.a >= 0 && e.a < (int)pf->exprs.size() &&
                    (pf->exprs[(size_t)e.a].kind == ExprKind::Name ||
                     pf->exprs[(size_t)e.a].kind == ExprKind::DotIndex ||
                     pf->exprs[(size_t)e.a].kind == ExprKind::Index);
                for (const Grp& g : groups) {
                    // 每一步重读右边变量（01 篇）：右边与左边同名时须见上一步写回结果，
                    // 故右边逐步重发、左变量逐步写回（a↓↑a：5-5=0 后读到的右边是 0）
                    const std::string right = hasRight ? emitValue(e.b) : std::string();
                    if (!hasRight) {
                        if (g.k == 1) {
                            if (curInt) cur = fastIntBinop(g.up ? 0 : 1, cur, oneIntTxt);
                            else if (curFloat) cur = fastFloatBinop(g.up ? 0 : 1, cur, oneFloatTxt);
                            else if (g.up && curString) cur = fastStringSelfRepeat(cur);
                            else if (g.up) cur = freshRt("inc1", "%rp.Value " + cur + ", i64 0");
                            else cur = binopCall(1, cur, oneIntTxt);
                        }
                    } else if (g.up) {
                        if (g.k == 1) {
                            if (curInt && rightInt) cur = fastIntBinop(0, cur, right);
                            else if (curFloat && rightFloat) cur = fastFloatBinop(0, cur, right);
                            else if (curString && rightInt) cur = fastStringRepeat(cur, right, true);
                            else if (curString && rightString) cur = fastStringConcat(cur, right);
                            else { cur = binopCall(0, cur, right); curString = false; }
                        }
                        else if (g.k == 2) cur = (curInt && rightInt) ? fastIntBinop(2, cur, right) : (curFloat && rightFloat) ? fastFloatBinop(2, cur, right) : binopCall(2, cur, right);
                        else if (g.k == 3) { cur = binopCall(6, cur, right); curString = false; }
                        else { cur = callRt("tetr", "%rp.Value " + cur + ", %rp.Value " + right); curInt = curFloat = false; }
                    } else {
                        if (g.k == 1) cur = (curInt && rightInt) ? fastIntBinop(1, cur, right) : (curFloat && rightFloat) ? fastFloatBinop(1, cur, right) : binopCall(1, cur, right);
                        else if (g.k == 2) {
                            cur = (curFloat && rightFloat) ? fastFloatBinop(4, cur, right) : binopCall(4, cur, right);
                            curInt = false; curFloat = true;   // ↓↓ 结果恒 float-64（01 篇）
                        }
                        else if (g.k == 3) { cur = callRt("logt", "%rp.Value " + cur + ", %rp.Value " + right); curInt = curFloat = false; }
                        else { cur = callRt("invtetr", "%rp.Value " + cur + ", %rp.Value " + right); curInt = curFloat = false; }
                    }
                    if (leftWriteable) storeToExpr(e.a, cur);
                }
                return cur;
            }
            std::string addrOfArg(int idx) {
                const Expr& e = pf->exprs[(size_t)idx];
                if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                    const std::string p = addrOfName(e);
                    if (!p.empty()) return p;
                }
                if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                    const std::string baseV = emitValue(e.a);
                    const std::string idxV = emitValue(e.b);
                    const std::string ta = fresh();
                    line(ta + " = extractvalue %rp.Value " + baseV + ", 0");
                    const std::string pa = fresh();
                    line(pa + " = extractvalue %rp.Value " + baseV + ", 4");
                    const std::string la = fresh();
                    line(la + " = extractvalue %rp.Value " + baseV + ", 5");
                    const std::string Ltub = freshLabel(), Loth = freshLabel(), Ljoin = freshLabel();
                    const std::string eq7 = fresh();
                    line(eq7 + " = icmp eq i64 " + ta + ", 7");
                    brIf(eq7, Ltub, Loth);
                    block(Ltub);
                    const std::string adj = idxRaw(idxV);
                    const std::string ep = fresh();
                    line(ep + " = getelementptr inbounds %rp.Value, ptr " + pa + ", i64 " + adj);
                    br(Ljoin);
                    block(Loth);
                    const std::string tmp = fresh();
                    line(tmp + " = alloca %rp.Value");
                    const std::string iv2 = callRt("index", "%rp.Value " + baseV + ", %rp.Value " + idxV);
                    storeTo(tmp, iv2);
                    br(Ljoin);
                    block(Ljoin);
                    const std::string res = fresh();
                    line(res + " = phi ptr [ " + ep + ", %" + Ltub + " ], [ " + tmp + ", %" + Loth + " ]");
                    return res;
                }
                const std::string v = emitValue(idx);
                const std::string tmp = fresh();
                line(tmp + " = alloca %rp.Value");
                storeTo(tmp, v);
                return tmp;
            }
            std::string emitForeignDefault(int targetFile, int exprIdx) {
                const ParsedFile* savePf = pf;
                const int saveFid = fileId;
                pf = &sys->file(sys->filePaths()[(size_t)targetFile]).parsed;
                fileId = targetFile;
                std::string v = emitValue(exprIdx);
                pf = savePf;
                fileId = saveFid;
                return v;
            }
            // ---- 调用原生层：单类型签名走原生参数/输出传递，其余回退动态 ABI ----
            TVal emitForeignDefaultT(int targetFile, int exprIdx) {
                const ParsedFile* savePf = pf;
                const int saveFid = fileId;
                pf = &sys->file(sys->filePaths()[(size_t)targetFile]).parsed;
                fileId = targetFile;
                TVal v = emitValueT(exprIdx);
                pf = savePf;
                fileId = saveFid;
                return v;
            }
            TVal emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
                if (e.foldedBasic) {
                    std::string sym;
                    if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                        sym = litSymFor(fileId, 'e', eidx, e.textValue, e.basicKind == BasicKind::Bytes);
                    for (const int ai : e.args) (void)emitValueT(ai);
                    return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
                }
                const std::string last = e.parts.empty() ? std::string() : e.parts.back();
                const bool single = e.parts.size() == 1;
                std::string canon;
                if (single && isConversionCallName(last, canon)) {
                    std::vector<TVal> av2;
                    for (const int ai : e.args) av2.push_back(emitValueT(ai));
                    TVal v = av2.empty() ? makeNoneT() : av2[0];
                    const CellInfo tinfo = infoForType(canon);
                    if (tinfo.native() && isPlainNativeType(normalizeTypeName(canon)) && !v.isDyn()) {
                        const std::string vc = parseTypeLite(v.typeName).cat;
                        if (vc == "int" || vc == "float" || vc == "bool" || vc == "none")
                            return convertNativeToInfo(v, tinfo);
                    }
                    const long long ccode = typeCodeOf(canon);
                    const auto stampCode = [&](const std::string& r) -> std::string {
                        if (ccode == 0) return r;
                        const std::string r2 = fresh();
                        line(r2 + " = insertvalue %rp.Value " + r + ", i64 " + std::to_string(ccode) + ", 5");
                        return r2;
                    };
                    const std::string dv = packToDyn(v, false);
                    if (canon.rfind("hex-", 0) == 0) return makeDynT(stampCode(callRt("frombase", "%rp.Value " + dv + ", i64 16")));
                    if (canon.rfind("binary-", 0) == 0) return makeDynT(stampCode(callRt("frombase", "%rp.Value " + dv + ", i64 2")));
                    if (canon.rfind("base-", 0) == 0) {
                        const size_t d = canon.find('-', 5);
                        long long base = 10;
                        if (d != std::string::npos && d > 5) base = std::atoll(canon.substr(5, d - 5).c_str());
                        return makeDynT(stampCode(callRt("frombase", "%rp.Value " + dv + ", i64 " + std::to_string(base))));
                    }
                    if (canon.find("float") != std::string::npos) return makeDynT(stampCode(callRt("conv_float", "%rp.Value " + dv)));
                    return makeDynT(stampCode(callRt("conv_int", "%rp.Value " + dv + ", i64 0")));
                }
                if (single && isExprBuiltinName(last)) {
                    if (last == "ord" && !e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                        const Expr& ae = pf->exprs[(size_t)e.args[0]];
                        if (ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0 && isStringTypeSet(ae.a) && isInt64TypeSet(ae.b)) {
                            TVal bv = emitValueT(ae.a);
                            TVal iv = emitValueT(ae.b);
                            std::string pa, la2, ka;
                            const std::string iraw = int64OfT(iv, ae.b);
                            if (!iraw.empty() && strFieldsOf(bv, ae.a, pa, la2, ka)) {
                                const std::string ep = fresh(), byte = fresh(), bz = fresh(), lt = fresh();
                                line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                                line(byte + " = load i8, ptr " + ep);
                                line(bz + " = zext i8 " + byte + " to i64");
                                line(lt + " = icmp ult i64 " + bz + ", 128");
                                const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                                brIf(lt, Lfast, Lslow);
                                block(Lfast);
                                const std::string predF = curBlock;
                                br(Ljoin);
                                block(Lslow);
                                const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
                                line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                                line(t1 + " = insertvalue %rp.Value " + t0 + ", ptr " + ep + ", 4");
                                line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 1, 5");
                                const std::string rs = callRt("ord", "%rp.Value " + t2);
                                const std::string rlo = dynField(rs, 1);
                                const std::string predS = curBlock;
                                br(Ljoin);
                                block(Ljoin);
                                const std::string res = fresh();
                                line(res + " = phi i64 [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                                return makeNativeT(infoForType("int-64"), res);
                            }
                            return fromDynToInfo(makeDynT(callRt("ord", "%rp.Value " + packToDyn(bv, false))), infoForType("int-64"));
                        }
                    }
                    std::vector<TVal> av;
                    for (const int ai : e.args) av.push_back(emitValueT(ai));
                    const auto A = [&](size_t i) -> TVal {
                        return i < av.size() ? av[i] : makeNoneT();
                    };
                    const auto Adyn = [&](size_t i) -> std::string { return packToDyn(A(i), false); };
                    const int ai0 = e.args.empty() ? -1 : e.args[0];
                    if (last == "str") {
                        if (!A(0).isDyn() && A(0).kind == CellKind::Str) return A(0);
                        return fromDynToInfo(makeDynT(callRt("str", "%rp.Value " + Adyn(0))), infoForType("string"));
                    }
                    if (last == "type") {
                        if (ai0 >= 0 && ai0 < (int)pf->exprs.size()) {
                            const Expr& ae = pf->exprs[(size_t)ai0];
                            if (ae.kind == ExprKind::Name && ae.bindModule) {
                                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, "module", false);
                                return makeLiteralT(BasicKind::String, "", 0.0, false, "module", sym, "string");
                            }
                            if (ae.typeSet.size() == 1) {
                                const std::string& tn = ae.typeSet[0];
                                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, tn, false);
                                return makeLiteralT(BasicKind::String, "", 0.0, false, tn, sym, "string");
                            }
                        }
                        return fromDynToInfo(makeDynT(callRt("typename", "%rp.Value " + Adyn(0))), infoForType("string"));
                    }
                    if (last == "len") {
                        std::string p, len, k, off;
                        if (strFieldsOf(A(0), ai0, p, len, k) && !len.empty())
                            return makeNativeT(infoForType("int-64"), len);
                        if (bytesFieldsOf(A(0), ai0, p, off, len) && !len.empty())
                            return makeNativeT(infoForType("int-64"), len);
                        if (isInt64TypeSet(ai0) || isFloat64TypeSet(ai0)) return makeNativeT(infoForType("int-64"), "0");
                        return fromDynToInfo(makeDynT(callRt("len", "%rp.Value " + Adyn(0))), infoForType("int-64"));
                    }
                    if (last == "number") return makeDynT(callRt("number", "%rp.Value " + Adyn(0)));
                    if (last == "bytes") {
                        if (!A(0).isDyn() && A(0).kind == CellKind::Bytes) return A(0);
                        return fromDynToInfo(makeDynT(callRt("bytesconv", "%rp.Value " + Adyn(0))), infoForType("bytes"));
                    }
                    if (last == "bool") {
                        const std::string c = truthyT(A(0), ai0);
                        if (!c.empty()) return makeBoolT(c);
                        return makeDynT(boolFromCond(truthyExpr(ai0, Adyn(0))));
                    }
                    if (last == "chr") return fromDynToInfo(makeDynT(callRt("chr", "%rp.Value " + Adyn(0))), infoForType("string"));
                    if (last == "ord") {
                        std::string p, len, k;
                        if (strFieldsOf(A(0), ai0, p, len, k)) {
                            const CellInfo rinfo = infoForType("int-64");
                            const std::string emp = fresh(), Lzero = freshLabel(), Lgo = freshLabel();
                            const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                            line(emp + " = icmp eq i64 " + len + ", 0");
                            brIf(emp, Lzero, Lgo);
                            block(Lzero);
                            br(Ljoin);
                            block(Lgo);
                            const std::string byte = fresh(), bz = fresh(), lt = fresh();
                            line(byte + " = load i8, ptr " + p);
                            line(bz + " = zext i8 " + byte + " to i64");
                            line(lt + " = icmp ult i64 " + bz + ", 128");
                            brIf(lt, Lfast, Lslow);
                            block(Lfast);
                            const std::string predF = curBlock;
                            br(Ljoin);
                            block(Lslow);
                            const std::string rs = callRt("ord", "%rp.Value " + Adyn(0));
                            const std::string rlo = dynField(rs, 1);
                            const std::string predS = curBlock;
                            br(Ljoin);
                            block(Ljoin);
                            const std::string res = fresh();
                            line(res + " = phi i64 [ 0, %" + Lzero + " ], [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                            return makeNativeT(rinfo, res);
                        }
                        return fromDynToInfo(makeDynT(callRt("ord", "%rp.Value " + Adyn(0))), infoForType("int-64"));
                    }
                    if (last == "hex") return fromDynToInfo(makeDynT(callRt("tobase", "%rp.Value " + Adyn(0) + ", i64 16")), infoForType("string"));
                    if (last == "bin") return fromDynToInfo(makeDynT(callRt("tobase", "%rp.Value " + Adyn(0) + ", i64 2")), infoForType("string"));
                    if (last == "frombase") {
                        std::string b64 = "10";
                        std::string codeDyn;
                        if (av.size() > 1) {
                            const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                            if (!b1.empty()) {
                                b64 = b1;
                                codeDyn = fresh();
                                line(codeDyn + " = or i64 " + b64 + ", 16384");
                            } else {
                                b64 = dynField(Adyn(1), 1);
                                codeDyn = fresh();
                                line(codeDyn + " = or i64 " + b64 + ", 16384");
                            }
                        }
                        const std::string r = callRt("frombase", "%rp.Value " + Adyn(0) + ", i64 " + b64);
                        if (codeDyn.empty()) {
                            const std::string r2 = fresh();
                            line(r2 + " = insertvalue %rp.Value " + r + ", i64 16394, 5");
                            return makeDynT(r2);
                        }
                        const std::string r2 = fresh();
                        line(r2 + " = insertvalue %rp.Value " + r + ", i64 " + codeDyn + ", 5");
                        return makeDynT(r2);
                    }
                    if (last == "tobase") {
                        std::string b64 = "10";
                        if (av.size() > 1) {
                            const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                            b64 = b1.empty() ? dynField(Adyn(1), 1) : b1;
                        }
                        return fromDynToInfo(makeDynT(callRt("tobase", "%rp.Value " + Adyn(0) + ", i64 " + b64)), infoForType("string"));
                    }
                    if (last == "random") {
                        if (av.empty()) return makeDynT(callRt("rand", "i64 0"));
                        const std::string r = callRt("rand", "i64 1");
                        return makeDynT(binopCall(5, r, Adyn(0)));
                    }
                    return makeNoneT();
                }
                const CallSite* cs = (e.callSite >= 0 && e.callSite < (int)pf->calls.size())
                    ? &pf->calls[(size_t)e.callSite] : nullptr;
                if (!cs || cs->targetFunc < 0 || cs->targetFile < 0) {
                    for (const int ai : e.args) (void)emitValueT(ai);
                    return makeNoneT();
                }
                const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
                const std::string sym = symOf(cs->targetFile, cs->targetFunc);
                ensureFnDeclare(sym, fn);
                const long long sigKey = ((long long)cs->targetFile << 32) | (unsigned int)cs->targetFunc;
                const bool nativeAbi = sigNativeAbiFor(sym, fn);
                const int np = (int)fn.params.size();
                std::vector<TVal> paramArgT((size_t)np);
                std::vector<char> hasArgT((size_t)np, 0);
                std::vector<std::string> paramPtr((size_t)np);
                std::vector<char> argUsed(e.args.size(), 0);
                const auto resolveOut = [&](int aidx, const CellInfo& oi) -> std::string {
                    const Expr& ae = pf->exprs[(size_t)aidx];
                    if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                        const std::string pp = addrOfName(ae);
                        if (!pp.empty()) return pp;
                    }
                    if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                        const Expr& base = pf->exprs[(size_t)ae.a];
                        if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                            const std::string bp = addrOfName(base);
                            if (!bp.empty()) {
                                CellInfo binfo = infoForPtr(bp);
                                if (binfo.kind == CellKind::Tuple) {
                                    TVal it = emitValueT(ae.b);
                                    const std::string iraw = int64OfT(it, ae.b);
                                    if (!iraw.empty()) {
                                        const int n = (int)binfo.shape.elemTypes.size();
                                        const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                        line(neg + " = icmp slt i64 " + iraw + ", 0");
                                        line(nn + " = add i64 " + iraw + ", " + std::to_string(n));
                                        line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                        std::string sel;
                                        for (int i = 0; i < n; ++i) {
                                            const std::string ep = fresh();
                                            line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                            if (sel.empty()) { sel = ep; continue; }
                                            const std::string c = fresh(), s2 = fresh();
                                            line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                            line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                            sel = s2;
                                        }
                                        if (!sel.empty()) return sel;
                                    }
                                }
                            }
                        }
                    }
                    if (nativeAbi || oi.native()) {
                        TVal v = emitValueT(aidx);
                        const std::string tmp = fresh();
                        const std::string ty = tyForInfo(oi);
                        line(tmp + " = alloca " + ty);
                        line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                        storeTyped(tmp, v, oi, aidx);
                        return tmp;
                    }
                    return addrOfArg(aidx);
                };
                for (size_t j = 0; j < e.args.size(); ++j) {
                    const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                    if (pi >= 0 && pi < np) {
                        argUsed[j] = 1;
                        if (fn.params[(size_t)pi].output)
                            paramPtr[(size_t)pi] = resolveOut(e.args[j], sigInfoOf(sigKey, true, pi));
                        else {
                            paramArgT[(size_t)pi] = emitValueT(e.args[j]);
                            hasArgT[(size_t)pi] = 1;
                        }
                    }
                }
                for (size_t j = 0; j < e.args.size(); ++j)
                    if (!argUsed[j]) (void)emitValueT(e.args[j]);
                for (int i = 0; i < np; ++i) {
                    const FuncParam& pm = fn.params[(size_t)i];
                    if (pm.output) {
                        if (paramPtr[(size_t)i].empty()) {
                            const CellInfo oi = sigInfoOf(sigKey, true, i);
                            if (nativeAbi || oi.native()) {
                                const std::string tmp = fresh();
                                const std::string ty = tyForInfo(oi);
                                line(tmp + " = alloca " + ty);
                                line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                                if (pm.hasDefault && pm.defaultExpr >= 0)
                                    storeTyped(tmp, emitForeignDefaultT(cs->targetFile, pm.defaultExpr), oi);
                                paramPtr[(size_t)i] = tmp;
                            } else {
                                const std::string tmp = fresh();
                                line(tmp + " = alloca %rp.Value");
                                if (pm.hasDefault && pm.defaultExpr >= 0)
                                    storeTo(tmp, emitForeignDefault(cs->targetFile, pm.defaultExpr));
                                else
                                    storeTo(tmp, noneVal());
                                paramPtr[(size_t)i] = tmp;
                            }
                        }
                    } else if (!hasArgT[(size_t)i]) {
                        if (pm.hasDefault && pm.defaultExpr >= 0)
                            paramArgT[(size_t)i] = nativeAbi ? emitForeignDefaultT(cs->targetFile, pm.defaultExpr)
                                                             : makeDynT(emitForeignDefault(cs->targetFile, pm.defaultExpr));
                        else
                            paramArgT[(size_t)i] = makeNoneT();
                        hasArgT[(size_t)i] = 1;
                    }
                }
                std::string sig;
                for (int i = 0; i < np; ++i) {
                    if (i) sig += ", ";
                    if (fn.params[(size_t)i].output) sig += "ptr " + paramPtr[(size_t)i];
                    else if (nativeAbi) {
                        const CellInfo ii = sigInfoOf(sigKey, false, i);
                        TVal cv = convertNativeToInfo(paramArgT[(size_t)i], ii);
                        sig += tyForInfo(ii) + " " + cv.v;
                    } else sig += "%rp.Value " + packToDyn(paramArgT[(size_t)i], false);
                }
                line("call void @" + sym + "(" + sig + ")");
                for (size_t j = 0; j < e.args.size(); ++j) {
                    const Expr& ae = pf->exprs[(size_t)e.args[j]];
                    if (ae.movedFrom) {
                        const std::string pp = addrOfName(ae);
                        if (!pp.empty()) storeTo(pp, noneVal());
                    }
                }
                std::vector<int> outs;
                for (int i = 0; i < np; ++i) if (fn.params[(size_t)i].output) outs.push_back(i);
                lastCallOutPtrs.clear();
                lastCallOutInfos.clear();
                for (const int oi2 : outs) {
                    lastCallOutPtrs.push_back(paramPtr[(size_t)oi2]);
                    lastCallOutInfos.push_back(sigInfoOf(sigKey, true, oi2));
                }
                if (outPtrs) *outPtrs = paramPtr;
                if (outs.empty()) return makeNoneT();
                if (outs.size() == 1) {
                    const CellInfo oi = sigInfoOf(sigKey, true, outs[0]);
                    if (oi.native()) return loadTyped(paramPtr[(size_t)outs[0]], oi);
                    return makeDynT(loadFrom(paramPtr[(size_t)outs[0]]));
                }
                if (nativeAbi) {
                    bool allNat = true;
                    for (const int oi2 : outs) {
                        const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                        if (!oi.native() || oi.kind == CellKind::Tuple) allNat = false;
                    }
                    if (allNat) {
                        TupleShape sh;
                        std::vector<TVal> elems;
                        for (const int oi2 : outs) {
                            const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                            sh.elemTypes.push_back(oi.typeName);
                            sh.elemTys.push_back(tyForInfo(oi));
                            elems.push_back(loadTyped(paramPtr[(size_t)oi2], oi));
                        }
                        sh.llvmTy = "{ ";
                        for (size_t i = 0; i < sh.elemTys.size(); ++i) {
                            if (i) sh.llvmTy += ", ";
                            sh.llvmTy += sh.elemTys[i];
                        }
                        sh.llvmTy += " }";
                        return buildTupleT(elems, sh);
                    }
                }
                {
                    const std::string arr = fresh();
                    line(arr + " = alloca [" + std::to_string(outs.size()) + " x %rp.Value]");
                    for (size_t k = 0; k < outs.size(); ++k) {
                        const int pi = outs[k];
                        const CellInfo oi = sigInfoOf(sigKey, true, pi);
                        std::string dv;
                        if (oi.native()) dv = packToDyn(escapeCopyNative(loadTyped(paramPtr[(size_t)pi], oi)), false);
                        else dv = emitStrEscapeCopy(loadFrom(paramPtr[(size_t)pi]));
                        const std::string ep = fresh();
                        line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(k));
                        line("store %rp.Value " + dv + ", ptr " + ep);
                    }
                    return makeDynT(callRt("pack", "ptr " + arr + ", i64 " + std::to_string(outs.size())));
                }
            }
            std::string emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
                TVal t = emitCallT(e, eidx, outPtrs);
                if (t.kind == CellKind::Tuple) return packToDyn(t, true);
                return packToDyn(t, false);
            }
            std::string emitCallOld(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
                if (e.foldedBasic) {
                    std::string sym;
                    if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                        sym = litSymFor(fileId, 'e', eidx, e.textValue, e.basicKind == BasicKind::Bytes);
                    for (const int ai : e.args) (void)emitValue(ai);
                    return litConst(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
                }
                const std::string last = e.parts.empty() ? std::string() : e.parts.back();
                const bool single = e.parts.size() == 1;
                std::string canon;
                if (single && isConversionCallName(last, canon)) {
                    std::string v;
                    for (size_t i = 0; i < e.args.size(); ++i) {
                        std::string x = emitValue(e.args[i]);
                        if (i == 0) v = x;
                    }
                    if (v.empty()) v = noneVal();
                    const auto stampCode = [&](const std::string& r, long long code) {
                        if (code == 0) return r;
                        const std::string r2 = fresh();
                        line(r2 + " = insertvalue %rp.Value " + r + ", i64 " + std::to_string(code) + ", 5");
                        return r2;
                    };
                    const long long ccode = typeCodeOf(canon);
                    if (canon.rfind("hex-", 0) == 0) return stampCode(callRt("frombase", "%rp.Value " + v + ", i64 16"), ccode);
                    if (canon.rfind("binary-", 0) == 0) return stampCode(callRt("frombase", "%rp.Value " + v + ", i64 2"), ccode);
                    if (canon.rfind("base-", 0) == 0) {
                        const size_t d = canon.find('-', 5);
                        long long base = 10;
                        if (d != std::string::npos && d > 5) base = std::atoll(canon.substr(5, d - 5).c_str());
                        return stampCode(callRt("frombase", "%rp.Value " + v + ", i64 " + std::to_string(base)), ccode);
                    }
                    if (canon.find("float") != std::string::npos) return stampCode(callRt("conv_float", "%rp.Value " + v), ccode);
                    return stampCode(callRt("conv_int", "%rp.Value " + v + ", i64 0"), ccode);
                }
                if (single && isExprBuiltinName(last)) {
                    if (last == "ord" && !e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                        const Expr& ae = pf->exprs[(size_t)e.args[0]];
                        if (ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0 && isStringTypeSet(ae.a) && isInt64TypeSet(ae.b)) {
                            // 静态 string 下标接 ord：直读字节，免 rt.index 建单字串缓冲与 rt.ord 标签分派
                            // （与两运行时串接语义一致）；字节 ≥128 需按 UTF-8 解码，回退单字串视图调 rt.ord。
                            const std::string bv = emitValue(ae.a);
                            const std::string iv = emitValue(ae.b);
                            const std::string pa = fresh(), ia = fresh(), ep = fresh(), byte = fresh(), bz = fresh(), lt = fresh();
                            line(pa + " = extractvalue %rp.Value " + bv + ", 4");
                            line(ia + " = extractvalue %rp.Value " + iv + ", 1");
                            line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + ia);
                            line(byte + " = load i8, ptr " + ep);
                            line(bz + " = zext i8 " + byte + " to i64");
                            line(lt + " = icmp ult i64 " + bz + ", 128");
                            const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                            brIf(lt, Lfast, Lslow);
                            block(Lfast);
                            const std::string rf = packInt64(bz);
                            br(Ljoin);
                            block(Lslow);
                            const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
                            line(t0 + " = insertvalue %rp.Value zeroinitializer, i64 5, 0");
                            line(t1 + " = insertvalue %rp.Value " + t0 + ", ptr " + ep + ", 4");
                            line(t2 + " = insertvalue %rp.Value " + t1 + ", i64 1, 5");
                            const std::string rs = callRt("ord", "%rp.Value " + t2);
                            br(Ljoin);
                            block(Ljoin);
                            const std::string res = fresh();
                            line(res + " = phi %rp.Value [ " + rf + ", %" + Lfast + " ], [ " + rs + ", %" + Lslow + " ]");
                            return res;
                        }
                    }
                    std::vector<std::string> av;
                    for (const int ai : e.args) av.push_back(emitValue(ai));
                    const auto A = [&](size_t i) -> std::string {
                        return i < av.size() ? av[i] : std::string(noneVal());
                    };
                    if (last == "str") return callRt("str", "%rp.Value " + A(0));
                    if (last == "type") {
                        // 静态类型单一时直接发类型名常量（宽度/进制/结构体名运行期值里没有）；
                        // 多成员时走运行时 typename 按标签分（成员同标签不可能，见 ExprCheck）。
                        if (!e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                            const Expr& ae = pf->exprs[(size_t)e.args[0]];
                            if (ae.kind == ExprKind::Name && ae.bindModule) {
                                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, "module", false);
                                return litConst(BasicKind::String, "", 0.0, false, "module", sym);
                            }
                            if (ae.typeSet.size() == 1) {
                                const std::string& tn = ae.typeSet[0];
                                const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, tn, false);
                                return litConst(BasicKind::String, "", 0.0, false, tn, sym);
                            }
                        }
                        return callRt("typename", "%rp.Value " + A(0));
                    }
                    if (last == "len") {
                        const int ai0 = e.args.empty() ? -1 : e.args[0];
                        if (isStringTypeSet(ai0) || isBytesTypeSet(ai0)) {
                            // 静态 string/bytes：长度恒在字段 5（rt.len 本体除数值归零外即取字段 5）
                            const std::string ln = fresh();
                            line(ln + " = extractvalue %rp.Value " + A(0) + ", 5");
                            return packInt64(ln);
                        }
                        if (isInt64TypeSet(ai0) || isFloat64TypeSet(ai0)) return packInt64("0");
                        return callRt("len", "%rp.Value " + A(0));
                    }
                    if (last == "number") return callRt("number", "%rp.Value " + A(0));
                    if (last == "bytes") return callRt("bytesconv", "%rp.Value " + A(0));
                    if (last == "bool") return boolFromCond(truthyExpr(e.args.empty() ? -1 : e.args[0], A(0)));
                    if (last == "chr") return callRt("chr", "%rp.Value " + A(0));
                    if (last == "ord") {
                        const int ai0 = e.args.empty() ? -1 : e.args[0];
                        if (isStringTypeSet(ai0)) {
                            // 静态 string 的 ord：空串归零、首字节 <128 直算（与 rt.ord 的 one 支一致），其余回退 rt.ord 解码。
                            const std::string v = A(0);
                            const std::string p = fresh(), len = fresh(), emp = fresh();
                            line(p + " = extractvalue %rp.Value " + v + ", 4");
                            line(len + " = extractvalue %rp.Value " + v + ", 5");
                            line(emp + " = icmp eq i64 " + len + ", 0");
                            const std::string Lzero = freshLabel(), Lgo = freshLabel(), Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                            brIf(emp, Lzero, Lgo);
                            block(Lzero);
                            const std::string rz = packInt64("0");
                            br(Ljoin);
                            block(Lgo);
                            const std::string byte = fresh(), bz = fresh(), lt = fresh();
                            line(byte + " = load i8, ptr " + p);
                            line(bz + " = zext i8 " + byte + " to i64");
                            line(lt + " = icmp ult i64 " + bz + ", 128");
                            brIf(lt, Lfast, Lslow);
                            block(Lfast);
                            const std::string rf = packInt64(bz);
                            br(Ljoin);
                            block(Lslow);
                            const std::string rs = callRt("ord", "%rp.Value " + v);
                            br(Ljoin);
                            block(Ljoin);
                            const std::string res = fresh();
                            line(res + " = phi %rp.Value [ " + rz + ", %" + Lzero + " ], [ " + rf + ", %" + Lfast + " ], [ " + rs + ", %" + Lslow + " ]");
                            return res;
                        }
                        return callRt("ord", "%rp.Value " + A(0));
                    }
                    if (last == "hex") return callRt("tobase", "%rp.Value " + A(0) + ", i64 16");
                    if (last == "bin") return callRt("tobase", "%rp.Value " + A(0) + ", i64 2");
                    if (last == "frombase") {
                        std::string b64 = "10";
                        std::string codeDyn;
                        if (av.size() > 1) {
                            b64 = fresh();
                            line(b64 + " = extractvalue %rp.Value " + av[1] + ", 1");
                            codeDyn = fresh();
                            line(codeDyn + " = or i64 " + b64 + ", 16384");
                        }
                        const std::string r = callRt("frombase", "%rp.Value " + A(0) + ", i64 " + b64);
                        if (codeDyn.empty()) {
                            const std::string r2 = fresh();
                            line(r2 + " = insertvalue %rp.Value " + r + ", i64 16394, 5");
                            return r2;
                        }
                        const std::string r2 = fresh();
                        line(r2 + " = insertvalue %rp.Value " + r + ", i64 " + codeDyn + ", 5");
                        return r2;
                    }
                    if (last == "tobase") {
                        std::string b64 = "10";
                        if (av.size() > 1) {
                            b64 = fresh();
                            line(b64 + " = extractvalue %rp.Value " + av[1] + ", 1");
                        }
                        return callRt("tobase", "%rp.Value " + A(0) + ", i64 " + b64);
                    }
                    if (last == "random") {
                        if (av.empty()) return callRt("rand", "i64 0");
                        const std::string r = callRt("rand", "i64 1");
                        return binopCall(5, r, A(0));
                    }
                    return noneVal();
                }
                const CallSite* cs = (e.callSite >= 0 && e.callSite < (int)pf->calls.size())
                    ? &pf->calls[(size_t)e.callSite] : nullptr;
                if (!cs || cs->targetFunc < 0 || cs->targetFile < 0) {
                    for (const int ai : e.args) (void)emitValue(ai);
                    return noneVal();
                }
                const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
                const std::string sym = symOf(cs->targetFile, cs->targetFunc);
                ensureFnDeclare(sym, fn);
                const int np = (int)fn.params.size();
                std::vector<std::string> paramArg((size_t)np), paramPtr((size_t)np);
                std::vector<char> argUsed(e.args.size(), 0);
                for (size_t j = 0; j < e.args.size(); ++j) {
                    const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                    if (pi >= 0 && pi < np) {
                        argUsed[j] = 1;
                        if (fn.params[(size_t)pi].output) paramPtr[(size_t)pi] = addrOfArg(e.args[j]);
                        else paramArg[(size_t)pi] = emitValue(e.args[j]);
                    }
                }
                for (size_t j = 0; j < e.args.size(); ++j)
                    if (!argUsed[j]) (void)emitValue(e.args[j]);
                for (int i = 0; i < np; ++i) {
                    const FuncParam& pm = fn.params[(size_t)i];
                    if (pm.output) {
                        if (paramPtr[(size_t)i].empty()) {
                            const std::string tmp = fresh();
                            line(tmp + " = alloca %rp.Value");
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                storeTo(tmp, emitForeignDefault(cs->targetFile, pm.defaultExpr));
                            else
                                storeTo(tmp, noneVal());
                            paramPtr[(size_t)i] = tmp;
                        }
                    } else if (paramArg[(size_t)i].empty()) {
                        if (pm.hasDefault && pm.defaultExpr >= 0)
                            paramArg[(size_t)i] = emitForeignDefault(cs->targetFile, pm.defaultExpr);
                        else
                            paramArg[(size_t)i] = noneVal();
                    }
                }
                // 实参副本不在调用点做：被调函数入口 storeInputParam 按实际标签只对 bytes/tuple 拷一份，
                // 其余直传；调用点预拷贝会与入口拷贝叠成两次整段拷贝（实现原则五）。
                std::string sig;
                for (int i = 0; i < np; ++i) {
                    if (i) sig += ", ";
                    sig += fn.params[(size_t)i].output ? "ptr " + paramPtr[(size_t)i] : "%rp.Value " + paramArg[(size_t)i];
                }
                line("call void @" + sym + "(" + sig + ")");
                for (size_t j = 0; j < e.args.size(); ++j) {
                    const Expr& ae = pf->exprs[(size_t)e.args[j]];
                    if (ae.movedFrom) {
                        const std::string p = addrOfName(ae);
                        if (!p.empty()) storeTo(p, noneVal());
                    }
                }
                std::vector<int> outs;
                for (int i = 0; i < np; ++i) if (fn.params[(size_t)i].output) outs.push_back(i);
                if (outPtrs) *outPtrs = paramPtr;
                if (outs.empty()) return noneVal();
                if (outs.size() == 1) return loadFrom(paramPtr[(size_t)outs[0]]);
                const std::string arr = fresh();
                line(arr + " = alloca [" + std::to_string(outs.size()) + " x %rp.Value]");
                for (size_t k = 0; k < outs.size(); ++k) {
                    const std::string v = loadFrom(paramPtr[(size_t)outs[k]]);
                    const std::string ep = fresh();
                    line(ep + " = getelementptr inbounds %rp.Value, ptr " + arr + ", i64 " + std::to_string(k));
                    const std::string sv = emitStrEscapeCopy(v);
                    line("store %rp.Value " + sv + ", ptr " + ep);
                }
                return callRt("pack", "ptr " + arr + ", i64 " + std::to_string(outs.size()));
            }
            void emitVarStmtByIndex(int vi) {
                const VarStmt& st = pf->variables[(size_t)vi];
                const auto stmtValue = [&]() -> std::string {
                    if (st.clearValue) return noneVal();
                    switch (st.valueKind) {
                        case VarValueKind::Expr:
                            return st.exprIndex >= 0 ? emitValue(st.exprIndex) : std::string(noneVal());
                        case VarValueKind::Ref: {
                            if (isLocalish(st.valueBinding)) {
                                return loadFrom(slotAt(st.valueSlot));
                            } else if (st.valueBinding == VarBinding::BlockGlobal ||
                                       st.valueBinding == VarBinding::TrueGlobal ||
                                       st.valueBinding == VarBinding::PrivateGlobal) {
                                const std::string nm = !st.valueCellName.empty() ? st.valueCellName
                                    : (st.valueParts.empty() ? std::string() : st.valueParts.back());
                                const int cf = st.valueBinding == VarBinding::PrivateGlobal ? fileId : st.valueCellFile;
                                return loadFrom(cellOf(st.valueBinding, st.valueScope, cf, st.valueCellBlock, nm, st.enclosingFunc));
                            }
                            return noneVal();
                        }
                        case VarValueKind::BasicLit: {
                            std::string sym;
                            if (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)
                                sym = litSymFor(fileId, 'v', vi, st.textValue, st.basicKind == BasicKind::Bytes);
                            return litConst(st.basicKind, st.intText, st.floatValue, st.boolValue, st.textValue, sym, st.basicType);
                        }
                        case VarValueKind::TrueLit: return tagConst(2);
                        case VarValueKind::FalseLit: return tagConst(1);
                        default: return noneVal();
                    }
                };
                const auto storeInit = [&](const std::string& ptr) {
                    {
                        const CellInfo inf = infoForPtr(ptr);
                        if (inf.kind == CellKind::Str && inf.inlineLen > 0) {
                            std::string text;
                            bool ok = false;
                            if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0 && constStringOfExpr(st.exprIndex, text)) ok = true;
                            else if (st.valueKind == VarValueKind::BasicLit &&
                                     (st.basicKind == BasicKind::String || st.basicKind == BasicKind::Bytes)) { text = st.textValue; ok = true; }
                            if (ok && (long long)text.size() <= inf.inlineLen) {
                                storeInlineText(ptr, inf, text);
                                return;
                            }
                        }
                    }
                    if (st.valueKind == VarValueKind::Expr && st.exprIndex >= 0 && infoForPtr(ptr).kind == CellKind::Dyn) {
                        std::string out;
                        if (tryDestStringProd(st.exprIndex, ptr, out)) return;
                    }
                    storeTo(ptr, stmtValue(), typeNeedsCopy(st.exprIndex), st.exprIndex);
                };
                if (st.form == VarForm::ImportBind) {
                    // 导入绑定：成员导入指向源格（带 =值 时在绑定点向源格存初值）；
                    // shared 模块导入的真全局格声明即建格（模块值不存格，后续点分读写定源）。
                    const bool hasValue = st.valueKind != VarValueKind::NoneLit;
                    if (st.binding == VarBinding::TrueGlobal) {
                        const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                        const std::string ptr = cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc);
                        if (hasValue) storeInit(ptr);
                    } else if (hasValue && st.binding == VarBinding::BlockGlobal) {
                        const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                        storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
                    } else if (hasValue && isLocalish(st.binding)) {
                        storeInit(slotAt(st.slot));
                    }
                    return;
                }
                if (st.form == VarForm::ExternDecl) return;
                if (isLocalish(st.binding)) { storeInit(slotAt(st.slot)); return; }
                if (st.binding == VarBinding::PrivateGlobal) {
                    const std::string cellSym = privateCellSymbol(fileId, st.enclosingFunc, st.name);
                    const auto pit2 = privPtrByBase.find(cellSym);
                    if (pit2 != privPtrByBase.end()) {
                        const std::string& ptr = pit2->second;
                        const std::string& iptr = privInitByBase[cellSym];
                        if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                            const std::string g = fresh(), c = fresh();
                            const std::string Ldo = freshLabel() + "d", Lskip = freshLabel() + "s", Ljoin = freshLabel() + "j";
                            line(g + " = load i8, ptr " + iptr);
                            line(c + " = icmp eq i8 " + g + ", 0");
                            brIf(c, Ldo, Lskip);
                            block(Ldo);
                            storeInit(ptr);
                            line("store i8 1, ptr " + iptr);
                            br(Ljoin);
                            block(Lskip);
                            br(Ljoin);
                            block(Ljoin);
                        } else {
                            storeInit(ptr);
                        }
                        return;
                    }
                    if (st.form == VarForm::GlobalSemi || st.form == VarForm::GlobalAssign) {
                        ensureCell(cellSym, true);
                        ensureCell(cellSym + "$init", true, true);
                        const std::string g = fresh(), c = fresh();
                        const std::string Ldo = freshLabel() + "d", Lskip = freshLabel() + "s", Ljoin = freshLabel() + "j";
                        line(g + " = load i8, ptr @" + cellSym + "$init");
                        line(c + " = icmp eq i8 " + g + ", 0");
                        brIf(c, Ldo, Lskip);
                        block(Ldo);
                        storeInit("@" + cellSym);
                        line("store i8 1, ptr @" + cellSym + "$init");
                        br(Ljoin);
                        block(Lskip);
                        br(Ljoin);
                        block(Ljoin);
                    } else {
                        ensureCell(cellSym, true);
                        storeInit("@" + cellSym);
                    }
                    return;
                }
                if (st.binding == VarBinding::BlockGlobal || st.binding == VarBinding::TrueGlobal) {
                    const std::string nm = !st.cellName.empty() ? st.cellName : st.name;
                    storeInit(cellOf(st.binding, st.cellScope, st.cellFile, st.cellBlock, nm, st.enclosingFunc));
                }
            }
            void detachFreshForCellLoad(const std::string& v) {
                // 影子拷入原生格：源值仅被读引用，摘除新鲜登记免后续误判为可移动/可释放临时值
                freshStr.erase(v); freshTypedStr.erase(v); freshTypedBytes.erase(v);
            }
            void copyInShadows(const Stmt& s) {
                for (const InitShadowInfo& info : s.initShadows) {
                    if (info.shadowRec < 0 || info.shadowRec >= (int)pf->variables.size()) continue;
                    const std::string dst = slotAt(pf->variables[(size_t)info.shadowRec].slot);
                    std::string v = noneVal();
                    if (isLocalish(info.outerKind)) v = loadFrom(slotAt(info.outerRec));
                    else if (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)
                        v = loadFrom(cellOf(info.outerKind, info.outerScope, info.outerFile, info.outerBlock,
                                            info.outerCellName, s.enclosingFunc));
                    storeTo(dst, v);
                    if (infoForPtr(dst).native()) detachFreshForCellLoad(v);
                }
            }
            std::vector<char> stmtDone;
            int litGlobalCtr = 0;
            void emitStmtRange(int b, int e);
            void emitStmt(const Stmt& s) {
                switch (s.kind) {
                    case StmtKind::ReturnStmt:
                        if (!retLabel.empty()) {
                            line("br label %" + retLabel);
                            block(freshLabel());   // 返回后的不可达续块，承接其后语句
                        }
                        return;
                    case StmtKind::DeleteStmt: {
                        // 释放变量堆指针并置 none（登记保留，再赋值重新分配；未绑定则无事发生）
                        if (s.expr >= 0 && s.expr < (int)pf->exprs.size()) {
                            const std::string ptr = addrOfName(pf->exprs[(size_t)s.expr]);
                            if (!ptr.empty()) {
                                // 只释放自有拷贝缓冲：bytes(6)/tuple(7) 经 deepcopy 必为新缓冲；
                                // 字符串(5)仅自有（field2==1）时递减引用归零释放，字面量与共享别名不动
                                const std::string v = loadFrom(ptr);
                                const std::string tg = fresh(), c6 = fresh(), c7 = fresh(), cor = fresh();
                                const std::string Lok = freshLabel(), Ldone = freshLabel();
                                line(tg + " = extractvalue %rp.Value " + v + ", 0");
                                line(c6 + " = icmp eq i64 " + tg + ", 6");
                                line(c7 + " = icmp eq i64 " + tg + ", 7");
                                line(cor + " = or i1 " + c6 + ", " + c7);
                                brIf(cor, Lok, Ldone);
                                block(Lok);
                                const std::string dp = fresh();
                                line(dp + " = extractvalue %rp.Value " + v + ", 4");
                                line("call void @free(ptr " + dp + ")");
                                br(Ldone);
                                block(Ldone);
                                emitStrDecrefVal(v);
                                storeTo(ptr, noneVal(), true, -1, true);
                            }
                        }
                        return;
                    }
                    case StmtKind::VarDeclStmt:
                    case StmtKind::UniqueStmt:
                        if (s.varIndex >= 0) emitVarStmtByIndex(s.varIndex);
                        return;
                    case StmtKind::ExprStmt:
                    case StmtKind::BindStmt:
                        if (s.expr >= 0) (void)emitValue(s.expr);
                        return;
                    case StmtKind::PrintStmt: {
                        // 字符串拼接打印分段直打：不物化拼接结果、不占额外存储（段序即求值序）
                        std::vector<int> segs;
                        const std::function<bool(int)> collect = [&](int ei) -> bool {
                            if (ei < 0 || ei >= (int)pf->exprs.size()) return false;
                            const Expr& e = pf->exprs[(size_t)ei];
                            if (singleTypeOf(ei) != "string") return false;
                            if (e.kind == ExprKind::Binary && (BinOp)e.op == BinOp::Add)
                                return collect(e.a) && collect(e.b);
                            if (e.kind == ExprKind::ArrowSeg && e.arrowRun == "\xE2\x86\x91" && e.b >= 0 &&
                                singleTypeOf(e.b) == "string")
                                return collect(e.a) && collect(e.b);
                            segs.push_back(ei);
                            return true;
                        };
                        if (s.expr >= 0 && collect(s.expr) && segs.size() >= 2) {
                            for (const int ei : segs) {
                                const std::string v = emitValue(ei);
                                line("call void @rp.rt.writeval(%rp.Value " + v + ")");
                            }
                            { const std::string nls = litSymFor(fileId, 't', litGlobalCtr++, "\n", false);
                              const std::string nlp = fresh();
                              line(nlp + " = getelementptr inbounds [1 x i8], ptr @" + nls + ", i64 0, i64 0");
                              const std::string nw = fresh();
                              line(nw + " = call i64 @write(i32 1, ptr " + nlp + ", i64 1)"); }
                            return;
                        }
                        const std::string v = s.expr >= 0 ? emitValue(s.expr) : std::string(noneVal());
                        line("call void @rp.rt.print(%rp.Value " + v + ")");
                        return;
                    }
                    case StmtKind::DestructureStmt: emitDestructure(s); return;
                    case StmtKind::IfStmt: emitIf(s); return;
                    case StmtKind::WhileStmt: emitWhile(s); return;
                    case StmtKind::SwitchStmt: emitSwitch(s); return;
                }
            }
            void emitDestructure(const Stmt& s) {
                if (s.expr < 0 || s.expr >= (int)pf->exprs.size()) return;
                const Expr& root = pf->exprs[(size_t)s.expr];
                if (root.kind == ExprKind::Call) {
                    std::vector<std::string> ptrs;
                    (void)emitCall(root, s.expr, &ptrs);
                    const CallSite* cs = (root.callSite >= 0 && root.callSite < (int)pf->calls.size())
                        ? &pf->calls[(size_t)root.callSite] : nullptr;
                    if (cs && cs->targetFunc >= 0 && cs->targetFile >= 0) {
                        const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
                        size_t oi = 0;
                        for (size_t i = 0; i < fn.params.size(); ++i) {
                            if (!fn.params[i].output) continue;
                            if (oi < s.destructureNames.size() && i < ptrs.size() && !ptrs[i].empty()) {
                                std::string dv;
                                if (oi < lastCallOutInfos.size() && lastCallOutInfos[oi].native())
                                    dv = packToDyn(loadTyped(ptrs[i], lastCallOutInfos[oi]), false);
                                else dv = loadFrom(ptrs[i]);
                                storeToExpr(s.destructureNames[oi], dv);
                            }
                            ++oi;
                        }
                    }
                    return;
                }
                const std::string v = emitValue(s.expr);
                for (size_t i = 0; i < s.destructureNames.size(); ++i) {
                    const std::string ev = callRt("index", "%rp.Value " + v + ", %rp.Value " +
                        intConstText(std::to_string(i)));
                    storeToExpr(s.destructureNames[i], ev);
                }
            }
            void emitIf(const Stmt& s) {
                copyInShadows(s);
                emitStmtRange(s.initBegin, s.initEnd);
                const std::string cv = s.cond >= 0 ? emitValue(s.cond) : std::string(tagConst(2));
                const std::string c = truthyExpr(s.cond, cv);
                const CellFacts snapPre = snapFacts();
                const std::string Lt = freshLabel(), Le = freshLabel(), Lend = freshLabel();
                const bool hasElse = s.elseBegin >= 0 && s.elseEnd > s.elseBegin;
                brIf(c, Lt, hasElse ? Le : Lend);
                block(Lt);
                emitStmtRange(s.thenBegin, s.thenEnd);
                const CellFacts snapT = snapFacts();
                br(Lend);
                CellFacts merged;
                if (hasElse) {
                    restoreFacts(snapPre);
                    block(Le);
                    emitStmtRange(s.elseBegin, s.elseEnd);
                    const CellFacts snapE = snapFacts();
                    br(Lend);
                    merged = mergeFacts(snapT, snapE);
                } else {
                    merged = mergeFacts(snapT, snapPre);
                }
                block(Lend);
                restoreFacts(merged);
            }
            void emitWhile(const Stmt& s) {
                copyInShadows(s);
                emitStmtRange(s.initBegin, s.initEnd);
                {
                    const AuxIndex& aux = auxIndex();
                    for (const std::string& nm : s.introLocals) {
                        const auto iit = aux.introLocalByKey.find(std::make_pair(s.enclosingFunc, nm));
                        if (iit != aux.introLocalByKey.end())
                            storeTo(slotAt(pf->variables[(size_t)iit->second].slot), noneVal());
                    }
                }
                const bool isRange = s.rangeEnds.size() >= 2 && !s.rangeDirs.empty();
                if (!isRange) {
                    if (rp::modules::stmtIsOnce(s)) { emitStmtRange(s.thenBegin, s.thenEnd); return; }  // while{} 只跑一遍：introLocals 已建格，体内直走一遍
                    if (s.cond < 0) return;
                    const CellFacts snapPre = snapFacts();
                    const std::string Lhead = freshLabel(), Lbody = freshLabel(), Lexit = freshLabel();
                    br(Lhead);
                    block(Lhead);
                    const std::string cv = emitValue(s.cond);
                    const std::string c = truthyExpr(s.cond, cv);
                    brIf(c, Lbody, Lexit);
                    block(Lbody);
                    // 回边第二轮起事实不可知：体内起点清空（读格走注解/安全路径），出口与入前汇合
                    cellProv.clear();
                    cellLen.clear();
                    emitStmtRange(s.thenBegin, s.thenEnd);
                    const CellFacts snapBody = snapFacts();
                    br(Lhead);
                    block(Lexit);
                    restoreFacts(mergeFacts(snapPre, snapBody));
                    return;
                }
                std::vector<std::string> ends;
                for (const int ei : s.rangeEnds) ends.push_back(ei >= 0 ? emitValue(ei) : std::string(noneVal()));
                std::string varPtr;
                if (s.rangeVarExpr >= 0 && s.rangeVarExpr < (int)pf->exprs.size()) {
                    const Expr& re = pf->exprs[(size_t)s.rangeVarExpr];
                    if (isLocalish(re.bindKind)) varPtr = slotAt(re.bindParam);
                }
                if (varPtr.empty()) {
                    varPtr = fresh();
                    line(varPtr + " = alloca %rp.Value");
                    storeTo(varPtr, noneVal());
                }
                const std::string rcur = fresh(), rstart = fresh(), rend = fresh();
                line(rcur + " = alloca %rp.Value");
                line(rstart + " = alloca %rp.Value");
                line(rend + " = alloca %rp.Value");
                const std::string Lexit = freshLabel();
                const int nseg = (int)std::min(s.rangeDirs.size(), ends.size() > 0 ? ends.size() - 1 : 0);
                for (int si = 0; si < nseg; ++si) {
                    const CellFacts snapSeg = snapFacts();
                    const bool toRight = s.rangeDirs[(size_t)si] == 'R';
                    const std::string& segStart = toRight ? ends[(size_t)si] : ends[(size_t)si + 1];
                    const std::string& segEnd = toRight ? ends[(size_t)si + 1] : ends[(size_t)si];
                    const std::string Linit = freshLabel(), Lhead = freshLabel(), Lbody = freshLabel();
                    const std::string Lnext = freshLabel(), Linc = freshLabel(), Ldec = freshLabel();
                    br(Linit);
                    block(Linit);
                    storeTo(rcur, segStart, true, -1, true);
                    storeTo(rstart, segStart, true, -1, true);
                    storeTo(rend, segEnd, true, -1, true);
                    br(Lhead);
                    block(Lhead);
                    const std::string cur = loadFrom(rcur);
                    const std::string st0 = loadFrom(rstart);
                    const std::string en0 = loadFrom(rend);
                    const std::string up = fresh();
                    line(up + " = call i1 @rp.rt.cmp(i64 2, %rp.Value " + st0 + ", %rp.Value " + en0 + ")");
                    const std::string dn = fresh();
                    line(dn + " = call i1 @rp.rt.cmp(i64 3, %rp.Value " + st0 + ", %rp.Value " + en0 + ")");
                    const std::string cl = fresh();
                    line(cl + " = call i1 @rp.rt.cmp(i64 2, %rp.Value " + cur + ", %rp.Value " + en0 + ")");
                    const std::string cg = fresh();
                    line(cg + " = call i1 @rp.rt.cmp(i64 3, %rp.Value " + cur + ", %rp.Value " + en0 + ")");
                    const std::string t1 = fresh();
                    line(t1 + " = and i1 " + up + ", " + cl);
                    const std::string t2 = fresh();
                    line(t2 + " = and i1 " + dn + ", " + cg);
                    const std::string cont = fresh();
                    line(cont + " = or i1 " + t1 + ", " + t2);
                    brIf(cont, Lbody, Lnext);
                    block(Lbody);
                    storeTo(varPtr, cur, true, -1, true);
                    cellProv.clear();
                    cellLen.clear();
                    emitStmtRange(s.thenBegin, s.thenEnd);
                    {
                        const CellFacts snapSegBody = snapFacts();
                        restoreFacts(mergeFacts(snapSeg, snapSegBody));
                    }
                    brIf(up, Linc, Ldec);
                    block(Linc);
                    storeTo(rcur, binopCall(0, cur, intConstText("1")), true, -1, true);
                    br(Lhead);
                    block(Ldec);
                    storeTo(rcur, binopCall(1, cur, intConstText("1")), true, -1, true);
                    br(Lhead);
                    block(Lnext);
                }
                br(Lexit);
                block(Lexit);
            }
            void emitSwitch(const Stmt& s) {
                const int nc = (int)s.cases.size();
                if (nc == 0) return;
                const std::string ov = s.expr >= 0 ? emitValue(s.expr) : std::string(noneVal());
                std::vector<std::string> bodyL((size_t)nc), testL((size_t)nc + 1);
                for (auto& x : bodyL) x = freshLabel();
                for (auto& x : testL) x = freshLabel();
                const std::string Lend = freshLabel();
                const CellFacts snapPre = snapFacts();
                CellFacts mergedFacts = snapPre;
                br(testL[0]);
                for (int ci = 0; ci < nc; ++ci) {
                    const SwitchCase& sc = s.cases[(size_t)ci];
                    block(testL[(size_t)ci]);
                    bool truthyMode = false;
                    if (sc.exprs.size() == 1 && sc.exprs[0] >= 0 && sc.exprs[0] < (int)pf->exprs.size()) {
                        const Expr& ce = pf->exprs[(size_t)sc.exprs[0]];
                        truthyMode = !ce.typeSet.empty() &&
                            std::all_of(ce.typeSet.begin(), ce.typeSet.end(),
                                        [](const std::string& t) { return t == "bool"; });
                    }
                    std::string match;
                    if (truthyMode) {
                        match = truthy(emitValue(sc.exprs[0]));
                    } else {
                        for (const int ei : sc.exprs) {
                            const std::string cv = emitValue(ei);
                            const std::string t = fresh();
                            line(t + " = call i1 @rp.rt.cmp(i64 0, %rp.Value " + ov + ", %rp.Value " + cv + ")");
                            if (match.empty()) match = t;
                            else {
                                const std::string na = fresh();
                                line(na + " = or i1 " + match + ", " + t);
                                match = na;
                            }
                        }
                    }
                    if (match.empty()) br(testL[(size_t)ci + 1]);
                    else brIf(match, bodyL[(size_t)ci], testL[(size_t)ci + 1]);
                }
                block(testL[(size_t)nc]);
                br(Lend);
                for (int ci = 0; ci < nc; ++ci) {
                    block(bodyL[(size_t)ci]);
                    restoreFacts(snapPre);
                    emitStmtRange(s.cases[(size_t)ci].begin, s.cases[(size_t)ci].end);
                    mergedFacts = mergeFacts(mergedFacts, snapFacts());
                    if (s.cases[(size_t)ci].fallthrough && ci + 1 < nc) br(bodyL[(size_t)ci + 1]);
                    else br(Lend);
                }
                block(Lend);
                restoreFacts(mergedFacts);
            }
        };

        inline void Emitter::emitStmtRange(int b, int e) {
            if (b < 0) return;
            // 直接子节点迭代：嵌套语句由父语句发射负责，扁平逐个访问随深度指数重复（stmtDone 守卫仍保留）
            for (int i = b; i < e && i < (int)pf->stmts.size();) {
                const int nx = rp::modules::stmtSpanEnd(pf->stmts, i);
                if (!(i < (int)stmtDone.size() && stmtDone[(size_t)i])) {
                    if (i < (int)stmtDone.size()) stmtDone[(size_t)i] = 1;
                    emitStmt(pf->stmts[(size_t)i]);
                }
                i = nx > i ? nx : i + 1;
            }
        }

        // 函数入口布格：输出参数格直接用入参 ptr，输入参数与局部一律新建格并清零
        void beginFunc(Emitter& em, int encFunc, const FunctionDecl* fn) {
            if (em.pf) em.stmtDone.assign(em.pf->stmts.size(), 0);
            em.counter = 0;
            em.labelCtr = 0;
            em.retLabel = fn ? em.freshLabel() + "R" : std::string();
            int maxSlot = 0;
            const auto it = em.slotMaxByEnc.find(encFunc + 1);
            if (it != em.slotMaxByEnc.end()) maxSlot = it->second;
            if (fn) maxSlot = std::max(maxSlot, (int)fn->params.size());
            em.slotPtr.assign((size_t)maxSlot, "");
            em.compBufPtr.assign((size_t)maxSlot, "");
            em.compCapPtr.assign((size_t)maxSlot, "");
            em.computeKinds();
            const long long sigKey = ((long long)em.fileId << 32) | (unsigned int)encFunc;
            const bool nativeAbi = fn && encFunc >= 0 && em.sigIsNativeAbi(sigKey, *fn);
            em.curSlotInfo.assign((size_t)maxSlot, Emitter::CellInfo{});
            em.cellProv.clear();
            em.cellLen.clear();
            em.tupleElemFacts.clear();
            for (int i = 0; i < maxSlot; ++i) {
                Emitter::CellInfo ci;
                if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output)
                    ci = em.sigInfoOf(sigKey, true, i);
                else if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && nativeAbi) {
                    ci = em.sigInfoOf(sigKey, false, i);
                    // 签名只带种类/类型名：内容已知内联定长从槽分类叠加（实参同长已由分类器保证）
                    const auto sit2 = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit2 != em.slotInfoByKey.end() && ci.kind == CellKind::Str && sit2->second.inlineLen >= 0)
                        ci.inlineLen = sit2->second.inlineLen;
                }
                else {
                    const auto sit = em.slotInfoByKey.find(std::to_string(em.fileId) + ":" + std::to_string(encFunc) + ":" + std::to_string(i));
                    if (sit != em.slotInfoByKey.end()) ci = sit->second;
                    if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output) { ci.inlineLen = -1; ci.nulTerm = false; }  // 输出形参写回调用方格，不内联
                    else if (fn && i < (int)fn->params.size()) ci.nulTerm = false;  // 输入形参借入缓冲，不带终止符
                    if (fn && i < (int)fn->params.size() && !fn->params[(size_t)i].output && ci.kind == CellKind::Dyn && nativeAbi)
                        ci = em.sigInfoOf(sigKey, false, i);
                }
                em.curSlotInfo[(size_t)i] = ci;
            }
            em.curBlock = "entry";
            // %scr 仅在确有回退引用时补（slotAt 置位、finishScr 回填入口块），未用则零占用
            em.scrUsed = false;
            em.scrPos = em.ir.size();
            std::vector<char> ownedSlot((size_t)maxSlot, 0);
            if (fn) for (int i = 0; i < maxSlot && i < (int)fn->params.size(); ++i) ownedSlot[(size_t)i] = 1;
            if (em.pf) {
                for (const VarStmt& vs : em.pf->variables)
                    if (vs.enclosingFunc == encFunc && vs.slot >= 0 && vs.slot < maxSlot) ownedSlot[(size_t)vs.slot] = 1;
                for (const Expr& e : em.pf->exprs)
                    if (e.encFunc == encFunc && isLocalish(e.bindKind) && e.bindParam >= 0 && e.bindParam < maxSlot)
                        ownedSlot[(size_t)e.bindParam] = 1;
            }
            for (int i = 0; i < maxSlot; ++i) {
                if (fn && i < (int)fn->params.size() && fn->params[(size_t)i].output) {
                    em.slotPtr[(size_t)i] = "%a" + std::to_string(i);
                    continue;
                }
                if (fn && em.pf && !ownedSlot[(size_t)i]) {
                    // 未被任何变量/表达式引用的编号空洞（如 extern 声明占号但直绑外层格）：不分配帧槽
                    em.slotPtr[(size_t)i] = "";
                    continue;
                }
                const std::string s = "%s" + std::to_string(i);
                em.slotPtr[(size_t)i] = s;
                const Emitter::CellInfo& ci = em.curSlotInfo[(size_t)i];
                if (ci.native()) {
                    const std::string ty = em.tyForInfo(ci);
                    em.line(s + " = alloca " + ty);
                    em.line("store " + ty + " " + em.zeroTextForInfo(ci) + ", ptr " + s);
                } else {
                    em.line(s + " = alloca %rp.Value");
                    em.storeTo(s, "zeroinitializer", true, -1, true);
                }
                if (ci.kind == CellKind::Dyn || (ci.kind == CellKind::Str && ci.inlineLen < 0)) {
                    const std::string sb = "%sb" + std::to_string(i);
                    const std::string sc = "%sc" + std::to_string(i);
                    em.line(sb + " = alloca ptr");
                    em.line("store ptr null, ptr " + sb);
                    em.line(sc + " = alloca i64");
                    em.line("store i64 0, ptr " + sc);
                    em.compBufPtr[(size_t)i] = sb;
                    em.compCapPtr[(size_t)i] = sc;
                }
            }
            if (fn) {
                for (int i = 0; i < (int)fn->params.size(); ++i) {
                    if (fn->params[(size_t)i].output) continue;
                    if (nativeAbi) {
                        Emitter::TVal av = em.makeNativeT(em.sigInfoOf(sigKey, false, i), "%a" + std::to_string(i), 3);
                        em.storeTyped(em.slotPtr[(size_t)i], av, em.curSlotInfo[(size_t)i], -1, false);
                    } else em.storeInputParam(em.slotPtr[(size_t)i], "%a" + std::to_string(i));
                }
            }
            em.setupPrivSlots(encFunc, fn);
        }

    }  // namespace

    std::string moduleIr(const rp::modules::System& system, const rp::modules::ResolvedFile& file, bool isEntry, bool forExecutable) {
        using namespace rp::modules;
        // RP_DUMP_IR=<路径>: 调试用, 把最终 IR 写到该路径(正常运行零开销的 getenv)}
        static const bool dumpIrOn = std::getenv("RP_DUMP_IR") != nullptr;
        const auto dumpVerify = [](const std::string& irText) {
            if (!dumpIrOn) return;
            const char* dp = std::getenv("RP_DUMP_IR");
            if (!dp) return;
            std::ofstream out(dp);
            out << irText;
        };
        const ParsedFile& pf = file.parsed;
        std::vector<char> coveredStmt(pf.stmts.size(), 0);
        const auto coverRange = [&](int b, int e) {
            if (b < 0) return;
            for (int i = b; i < e && i < (int)coveredStmt.size(); ++i) coveredStmt[(size_t)i] = 1;
        };
        std::unordered_set<int> coveredVars, coveredCalls;
        for (const Stmt& s : pf.stmts) {
            coverRange(s.initBegin, s.initEnd);
            coverRange(s.thenBegin, s.thenEnd);
            coverRange(s.elseBegin, s.elseEnd);
            for (const SwitchCase& c : s.cases) coverRange(c.begin, c.end);
            if ((s.kind == StmtKind::VarDeclStmt || s.kind == StmtKind::UniqueStmt) && s.varIndex >= 0)
                coveredVars.insert(s.varIndex);
        }
        for (const Expr& e : pf.exprs)
            if (e.callSite >= 0) coveredCalls.insert(e.callSite);
        bool hasTopCall = false, hasTopVar = false, hasTopStmt = false;
        for (const CallSite& call : pf.calls)
            if (call.enclosingFunc < 0 && call.targetFunc >= 0) hasTopCall = true;
        for (const VarStmt& var : pf.variables)
            if (var.enclosingFunc < 0 && var.binding != VarBinding::Unresolved &&
                (var.form != VarForm::ImportBind ||
                 (var.valueKind != VarValueKind::NoneLit && var.binding == VarBinding::BlockGlobal))) { hasTopVar = true; break; }
        for (size_t i = 0; i < pf.stmts.size(); ++i)
            if (pf.stmts[i].enclosingFunc < 0 && !coveredStmt[i]) { hasTopStmt = true; break; }
        if (pf.functions.empty() && !hasTopCall && !hasTopVar && !hasTopStmt) return "; rp 预编译模块\n";

        Emitter em;
        em.sys = &system;
        em.pf = &pf;
        em.fileId = pf.fileId;
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
            em.ownSyms.insert(functionSymbol(system, pf.fileId, fi));
        em.computeKinds();
        const auto noteSlot = [&](int enc, int slot) {
            if (slot < 0) return;
            int& m = em.slotMaxByEnc[enc + 1];
            if (slot + 1 > m) m = slot + 1;
        };
        for (const VarStmt& vs : pf.variables) noteSlot(vs.enclosingFunc, vs.slot);
        for (const Expr& e : pf.exprs)
            if (isLocalish(e.bindKind)) noteSlot(e.encFunc, e.bindParam);
        for (int fi = 0; fi < (int)pf.functions.size(); ++fi)
            noteSlot(fi, (int)pf.functions[(size_t)fi].params.size() - 1);

        std::vector<std::vector<int>> callsByFunc(pf.functions.size()), varsByFunc(pf.functions.size());
        for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
            const int enc = pf.calls[(size_t)ci].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) callsByFunc[(size_t)enc].push_back(ci);
        }
        for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
            const int enc = pf.variables[(size_t)vi].enclosingFunc;
            if (enc >= 0 && enc < (int)pf.functions.size()) varsByFunc[(size_t)enc].push_back(vi);
        }
        const auto emitLegacyCall = [&](const CallSite& call) {
            if (call.exprIndex >= 0) { (void)em.emitValue(call.exprIndex); return; }
            if (call.targetFunc < 0 || call.targetFile < 0) return;
            const std::string sym = em.symOf(call.targetFile, call.targetFunc);
            em.ensureFnDeclare(sym, functionAt(system, call.targetFile, call.targetFunc));
            em.line("call void @" + sym + "()");
        };
        const auto emitLegacyBody = [&](int fi) {
            struct Ev { int line; int col; bool isCall; int idx; };
            std::vector<Ev> events;
            for (const int ci : callsByFunc[(size_t)fi]) {
                if (coveredCalls.count(ci)) continue;
                events.push_back({pf.calls[(size_t)ci].location.line, pf.calls[(size_t)ci].location.col, true, ci});
            }
            for (const int vi : varsByFunc[(size_t)fi]) {
                if (coveredVars.count(vi)) continue;
                events.push_back({pf.variables[(size_t)vi].location.line, pf.variables[(size_t)vi].location.col, false, vi});
            }
            std::stable_sort(events.begin(), events.end(), [](const Ev& a, const Ev& b) {
                return a.line != b.line ? a.line < b.line : a.col < b.col;
            });
            for (const Ev& ev : events) {
                if (ev.isCall) emitLegacyCall(pf.calls[(size_t)ev.idx]);
                else em.emitVarStmtByIndex(ev.idx);
            }
        };

        for (int fi = 0; fi < (int)pf.functions.size(); ++fi) {
            const FunctionDecl& fn = pf.functions[(size_t)fi];
            const char* linkage = fn.parentFunc >= 0 ? "define internal void @" : (fn.exported ? "define void @" : "define hidden void @");
            const long long fsigKey = ((long long)pf.fileId << 32) | (unsigned int)fi;
            const bool nativeAbi = em.sigIsNativeAbi(fsigKey, fn);
            std::string sig;
            for (size_t pi = 0; pi < fn.params.size(); ++pi) {
                if (pi) sig += ", ";
                if (nativeAbi) {
                    const Emitter::CellInfo ci = em.sigInfoOf(fsigKey, fn.params[pi].output, (int)pi);
                    const std::string ty = em.tyForInfo(ci);
                    sig += fn.params[pi].output ? ty + "* %a" + std::to_string(pi) : ty + " %a" + std::to_string(pi);
                } else sig += fn.params[pi].output ? "ptr %a" + std::to_string(pi) : "%rp.Value %a" + std::to_string(pi);
            }
            em.ir += linkage;
            em.ir += em.symOf(pf.fileId, fi);
            em.ir += "(" + sig + ") {\nentry:\n";
            beginFunc(em, fi, &fn);
            if (fn.bodyBegin >= 0) em.emitStmtRange(fn.bodyBegin, fn.bodyEnd);
            else emitLegacyBody(fi);
            if (!em.retLabel.empty()) {
                em.line("br label %" + em.retLabel);
                em.ir += em.retLabel + ":\n";
            }
            em.finishScr();
            em.ir += "  ret void\n}\n";
        }

        if (hasTopCall || hasTopVar || hasTopStmt) {
            const std::string initSym = "rpInit$" + escapeSymbol(pf.stem) + "$h" + pathTag(pf.path);
            const auto keyOf = [&](int blockId) {
                const auto it = pf.blockPrios.find(blockId);
                return it == pf.blockPrios.end() ? 1e100 : it->second;
            };
            struct TopEv { double prio; int line; int col; int kind; int idx; int seq; };
            std::vector<TopEv> events;
            int seq = 0;
            for (int ci = 0; ci < (int)pf.calls.size(); ++ci) {
                const CallSite& call = pf.calls[(size_t)ci];
                if (call.enclosingFunc >= 0 || coveredCalls.count(ci)) continue;
                if (call.targetFunc < 0 && call.exprIndex < 0) continue;
                events.push_back({keyOf(call.blockId), call.location.line, call.location.col, 1, ci, seq++});
            }
            for (int vi = 0; vi < (int)pf.variables.size(); ++vi) {
                const VarStmt& stmt = pf.variables[(size_t)vi];
                if (stmt.enclosingFunc >= 0 || stmt.binding == VarBinding::Unresolved ||
                    coveredVars.count(vi)) continue;
                if (stmt.form == VarForm::ImportBind && stmt.binding != VarBinding::TrueGlobal &&
                    !(stmt.valueKind != VarValueKind::NoneLit && stmt.binding == VarBinding::BlockGlobal)) continue;
                events.push_back({keyOf(stmt.blockId), stmt.location.line, stmt.location.col, 2, vi, seq++});
            }
            for (int si = 0; si < (int)pf.stmts.size(); ++si) {
                const Stmt& s = pf.stmts[(size_t)si];
                if (s.enclosingFunc >= 0 || coveredStmt[(size_t)si]) continue;
                events.push_back({keyOf(s.blockId), s.location.line, s.location.col, 0, si, seq++});
            }
            std::stable_sort(events.begin(), events.end(), [](const TopEv& a, const TopEv& b) {
                if (a.prio != b.prio) return a.prio < b.prio;
                if (a.line != b.line) return a.line < b.line;
                if (a.col != b.col) return a.col < b.col;
                return a.seq < b.seq;
            });
            em.ir += "define internal void @";
            em.ir += initSym;
            em.ir += "() {\nentry:\n";
            beginFunc(em, -1, nullptr);
            for (const TopEv& ev : events) {
                if (ev.kind == 0) em.emitStmt(pf.stmts[(size_t)ev.idx]);
                else if (ev.kind == 1) emitLegacyCall(pf.calls[(size_t)ev.idx]);
                else em.emitVarStmtByIndex(ev.idx);
            }
            em.finishScr();
            em.ir += "  ret void\n}\n";
            em.ir += "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @";
            em.ir += initSym;
            em.ir += ", ptr null }]\n";
        }

        std::string ir = "; rp module\n";
        ir += "%rp.Value = type { i64, i64, i64, double, ptr, i64 }\n";
        ir += "%rp.Str = type { ptr }\n";
        ir += "%rp.Bytes = type { ptr, i64, i64, i64 }\n";
        ir += em.pending;
        ir += kRuntimeDecls;  // 无表达式层的模块落格亦可引用运行时符号，声明恒拼接
        ir += em.ir;
        if (isEntry && (forExecutable || hasTopCall)) {
            ir += "define i32 @main() {\nentry:\n  ret i32 0\n}\n";
        }
        dumpVerify(ir);
        return ir;
    }

}  // namespace rp::cli
