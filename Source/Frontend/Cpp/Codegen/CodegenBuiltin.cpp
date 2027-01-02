// 内置函数分派助手（自 emitBuiltinCallT 拆出）：type/len/ord/frombase/tobase/
// random/getaddress 各分支体；emitBuiltinCallT 本体（CodegenCallEmit.cpp）只剩
// ord 静态折叠预分支、实参求值与分派。av/ai0 为预求值实参（求值序不变）。
#include "CodegenEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "CallEmitter.h"
#include "ModuleInternal.h"
#include "StrCompare.h"

namespace rp::cli {
    namespace detail {

        TVal CallEmitter::emitBuiltinTypeT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            if (ai0 >= 0 && ai0 < (int)em_.pf->exprs.size()) {
                const Expr& ae = em_.pf->exprs[(size_t)ai0];
                if (ae.kind == ExprKind::Name && ae.bindModule) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, "module", false);
                    return ValueEmitter(em_).makeLiteralT(BasicKind::String, "", 0.0, false, "module", sym, "string");
                }
                if (ae.typeSet.size() == 1) {
                    const std::string& tn = ae.typeSet[0];
                    // 系统常量区已有整串类型名时直用系统符号（零新增池字节，禁止再池一份同名重复字面量）；
                    // 其余类型名（int-32/bigint-N 等）仍按既有口径入用户池
                    std::string sym;
                    if (tn == "none") sym = ".rp.s.none";
                    else if (tn == "bool") sym = ".rp.s.tn.bool";
                    else if (tn == "int-64") sym = ".rp.s.tn.int";
                    else if (tn == "float-64") sym = ".rp.s.tn.float";
                    else if (tn == "string") sym = ".rp.s.tn.string";
                    else if (tn == "bytes") sym = ".rp.s.tn.bytes";
                    else if (tn == "tuple") sym = ".rp.s.tn.tuple";
                    else if (tn == "bigint") sym = ".rp.s.tn.bigint";
                    else if (tn == "bigfloat") sym = ".rp.s.tn.bigfloat";
                    else sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', em_.litGlobalCtr++, tn, false);
                    return ValueEmitter(em_).makeLiteralT(BasicKind::String, "", 0.0, false, tn, sym, "string");
                }
            }
            return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
        }

        TVal CallEmitter::emitBuiltinLenT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            std::string p, len, k, off;
            if (ValueEmitter(em_).strFieldsOf(A(0), ai0, p, len, k) && !len.empty())
                return ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), len);
            if (ValueEmitter(em_).bytesFieldsOf(A(0), ai0, p, off, len) && !len.empty())
                return ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), len);
            if (em_.isInt64TypeSet(ai0) || em_.isFloat64TypeSet(ai0)) return ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), "0");
            return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("int-64"));
        }

        TVal CallEmitter::emitBuiltinOrdT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            std::string p, len, k;
            if (ValueEmitter(em_).strFieldsOf(A(0), ai0, p, len, k)) {
                const CellInfo rinfo = em_.infoForType("int-64");
                const std::string emp = em_.fresh(), Lzero = em_.freshLabel(), Lgo = em_.freshLabel();
                const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ljoin = em_.freshLabel();
                em_.line(emp + " = icmp eq i64 " + len + ", 0");
                em_.brIf(emp, Lzero, Lgo);
                em_.block(Lzero);
                em_.br(Ljoin);
                em_.block(Lgo);
                const std::string byte = em_.fresh(), bz = em_.fresh(), lt = em_.fresh();
                em_.line(byte + " = load i8, ptr " + p);
                em_.line(bz + " = zext i8 " + byte + " to i64");
                em_.line(lt + " = icmp ult i64 " + bz + ", 128");
                em_.brIf(lt, Lfast, Lslow);
                em_.block(Lfast);
                const std::string predF = em_.curBlock;
                em_.br(Ljoin);
                em_.block(Lslow);
                const std::string rs = em_.dynGone<std::string>("callRt");
                const std::string rlo = em_.dynGone<std::string>("dynField");
                const std::string predS = em_.curBlock;
                em_.br(Ljoin);
                em_.block(Ljoin);
                const std::string res = em_.fresh();
                em_.line(res + " = phi i64 [ 0, %" + Lzero + " ], [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                return ValueEmitter(em_).makeNativeT(rinfo, res);
            }
            return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("int-64"));
        }

        TVal CallEmitter::emitBuiltinFromBaseT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            std::string b64 = "10";
            std::string codeDyn;
            if (av.size() > 1) {
                const std::string b1 = ValueEmitter(em_).int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                if (!b1.empty()) {
                    b64 = b1;
                    codeDyn = em_.fresh();
                    em_.line(codeDyn + " = or i64 " + b64 + ", 16384");
                } else {
                    b64 = em_.dynGone<std::string>("dynField");
                    codeDyn = em_.fresh();
                    em_.line(codeDyn + " = or i64 " + b64 + ", 16384");
                }
            }
            const std::string r = em_.dynGone<std::string>("callRt");
            if (codeDyn.empty()) {
                const std::string r2 = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                return em_.dynGone<TVal>("makeDynT");
            }
            const std::string r2 = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return em_.dynGone<TVal>("makeDynT");
        }

        TVal CallEmitter::emitBuiltinToBaseT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            std::string b64 = "10";
            if (av.size() > 1) {
                const std::string b1 = ValueEmitter(em_).int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                b64 = b1.empty() ? em_.dynGone<std::string>("dynField") : b1;
            }
            return ValueEmitter(em_).fromDynToInfo(em_.dynGone<TVal>("makeDynT"), em_.infoForType("string"));
        }

        TVal CallEmitter::emitBuiltinRandomT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            if (av.empty()) return em_.dynGone<TVal>("makeDynT");
            // wyhash 步：状态 + splitmix 步常数 → 128 位乘法（mul）→ 高低折叠异或 → 界归约（Lemire 高位映射）。
            // 状态存 .rp.rng 并逐调用推进，首次调用以 readcyclecounter 播种（旧实现逐调用以 time(秒) 为种子，
            // 同秒内多次调用恒等、循环内 random 失效）；单个 i64 运行期全局，无栈无堆。 非 * 开头变量永远不能持有堆存储。
            long long bound = 0;
            long long rangeLo = 0;
            const auto litArg = [&](int ai, long long& out) -> bool {
                if (ai < 0 || ai >= (int)e.args.size() || e.args[(size_t)ai] < 0 || e.args[(size_t)ai] >= (int)em_.pf->exprs.size()) return false;
                const Expr& be = em_.pf->exprs[(size_t)e.args[(size_t)ai]];
                if (be.kind != ExprKind::Literal || be.basicKind != BasicKind::Int) return false;
                try { size_t used = 0; out = std::stoll(be.intText, &used); return used == be.intText.size(); } catch (...) { return false; }
            };
            if (e.args.size() == 1) {
                long long b1v = 0;
                if (litArg(0, b1v) && b1v > 0) bound = b1v;
            } else if (e.args.size() == 2) {
                // random(a,b) 返回 a..b-1 (25 篇): 界宽 b-a 界归约后加 a; 结果类型编译期定死 int-64, 不记录运行期类型。
                long long ra = 0, rb = 0;
                if (litArg(0, ra) && litArg(1, rb)) {
                    const __int128 w = (__int128)rb - (__int128)ra;
                    if (w <= 0) throw std::runtime_error("random(a,b) 要求 a 小于 b");
                    if (w <= 0x7fffffffffffffffLL) { bound = (long long)w; rangeLo = ra; }
                }
            }
            if (bound <= 0) return em_.dynGone<TVal>("makeDynT");  // 非字面量界: 待后续逐例重写
            std::string sd;
            std::string hashBase;  // 哈希步加数：与状态步同源前态——两常数在哈希侧编译期合并为一步（kMix）
            const long long kMix = (long long)((unsigned long long)(-7046029288634856825LL) + (unsigned long long)(-6884282663029611473LL));
            std::string s1;
            bool hashDone = false;  // 线程化路自发 s1（哈希链接力），统一发射跳过
            if (em_.rngOnce) {
                // 无状态播种：全文件唯一 random 调用点且顶层直线恰执行一次（Codegen.cpp scanRngOnce），
                // .rp.rng 本模块无后续读者——种子直取寄存器，load/icmp/select/store 全省、全局随修剪消失；
                // 状态值本无人读，只发合并哈希步（下方统一发射），轨迹定义与两步串加恒等
                const std::string baseS = em_.fresh();
                em_.line(baseS + " = call i64 @llvm.readcyclecounter()");
                hashBase = baseS;
                sd = baseS;
            } else if (em_.rngThread) {
                // 线程化（scanRngThread：全部位点顶层直线恰各一次）：哈希输入 SSA 接力——首位点 rdtsc 播种后
                // s1=种子+kMix，其后位点 s1=上一位点 s1+步常数（与旧状态接力逐位点恒等：状态每步+S、哈希为状态+kMix，
                // 故哈希输入链亦每步+S），每位点只发一条哈希加法、无 load/store、无重复 rdtsc，
                // @.rp.rng 无发射点引用（随按需裁剪消失）；非最后位点才把 s1 登记为接力值
                if (em_.rngThreadState.empty()) {
                    const std::string baseS = em_.fresh();
                    em_.line(baseS + " = call i64 @llvm.readcyclecounter()");
                    s1 = em_.fresh();
                    em_.line(s1 + " = add i64 " + baseS + ", " + std::to_string(kMix));  // 首位点合并哈希步（同下方统一发射口径）
                } else {
                    s1 = em_.fresh();
                    em_.line(s1 + " = add i64 " + em_.rngThreadState + ", -7046029288634856825");  // splitmix 步常数加在哈希链上（无 nsw：全域加法防毒化）
                }
                hashDone = true;
                sd = s1;
                if (em_.rngThreadRemain > 1) em_.rngThreadState = s1;
                if (em_.rngThreadRemain > 0) --em_.rngThreadRemain;
            } else {
                const std::string oldS = em_.fresh();
                em_.line(oldS + " = load i64, ptr @.rp.rng, align 8");
                const std::string isNew = em_.fresh();
                em_.line(isNew + " = icmp eq i64 " + oldS + ", 0");
                const std::string tmS = em_.fresh();
                em_.line(tmS + " = call i64 @llvm.readcyclecounter()");
                const std::string baseS = em_.fresh();
                em_.line(baseS + " = select i1 " + isNew + ", i64 " + tmS + ", i64 " + oldS);
                hashBase = baseS;
                sd = em_.fresh();
                em_.line(sd + " = add i64 " + hashBase + ", -7046029288634856825");  // 0x9E3779B97F4A7C15（splitmix 步常数；无 nsw：全域加法防毒化）
                em_.line("store i64 " + sd + ", ptr @.rp.rng, align 8");
            }
            if (!hashDone) {
                s1 = em_.fresh();
                em_.line(s1 + " = add i64 " + hashBase + ", " + std::to_string(kMix));  // 0x9E3779B97F4A7C15+0xA0761D6478BD642F（编译期合并；无 nsw：全域加法防毒化）
            }
            const std::string e1 = em_.fresh();
            em_.line(e1 + " = zext i64 " + s1 + " to i128");
            const std::string pr = em_.fresh();
            em_.line(pr + " = mul i128 " + e1 + ", 16646288086500911323");  // 0xE7037ED1A0B428DB（乘法常数；无 nsw：zext 全域输入防毒化）
            const std::string hp = em_.fresh();
            em_.line(hp + " = lshr i128 " + pr + ", 64");
            const std::string hi64 = em_.fresh();
            em_.line(hi64 + " = trunc i128 " + hp + " to i64");
            const std::string lo64 = em_.fresh();
            em_.line(lo64 + " = trunc i128 " + pr + " to i64");
            const std::string xr = em_.fresh();
            em_.line(xr + " = xor i64 " + hi64 + ", " + lo64);
            // 界归约：Lemire 高位映射 hi64(x*bound)（128 位乘法取高半部分）——值域 [0,bound) 严格成立
            //（x<=2^64-1 → x*bound < bound*2^64 → hi<=bound-1），无硬件除法；偏差与 urem 同量级
            //（各值前像差 ≤1），同一种子流输出值与旧 urem 映射不同、分布类别不变
            const std::string ext = em_.fresh(), prod = em_.fresh(), hihi = em_.fresh(), m = em_.fresh();
            em_.line(ext + " = zext i64 " + xr + " to i128");
            em_.line(prod + " = mul i128 " + ext + ", " + std::to_string(bound));
            em_.line(hihi + " = lshr i128 " + prod + ", 64");
            em_.line(m + " = trunc i128 " + hihi + " to i64");
            const std::string res = (e.args.size() == 2 && rangeLo != 0) ? em_.fresh() : m;
            if (res != m) em_.line(res + " = add nsw i64 " + m + ", " + std::to_string(rangeLo));
            TVal tv = ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), res);
            tv.modBound = e.args.size() == 2 ? 0 : bound;  // 范围值不在 [0,bound) 内, 不记界事实
            tv.absBound = (e.args.size() == 2 || bound < 1 || bound - 1 > 99999999) ? 0 : bound - 1;  // |v|<=bound-1（单参 [0,bound)）
            tv.ivKnown = true; tv.ivLo = rangeLo; tv.ivHi = rangeLo + bound - 1;  // random 精确区间（单参 [0,bound)、两参 [a,b)）
            return tv;
        }

        TVal CallEmitter::emitBuiltinGetAddressT(const Expr& e, const std::vector<TVal>& av, int ai0) {
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : ValueEmitter(em_).makeNoneT();
            };
            // 取单元地址：只是普通地址值（i64 记号），不穿透；穿透只经 address(...) 绑定（第 8 篇）。
            // 操作数为临时表达式（转换结果等）时无单元可指，取其已求值的值——
            // address(getaddress(临时)) 按普通变量格处理（临时值逃逸到绑定变量自身存储）
            std::string ptr;
            if (ai0 >= 0 && ai0 < (int)em_.pf->exprs.size()) {
                const Expr& ae = em_.pf->exprs[(size_t)ai0];
                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) ptr = ValueEmitter(em_).addrOfName(ae);
                else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String)
                    ptr = "@" + LiteralEmitter(em_).litSymFor(em_.fileId, 'a', em_.litGlobalCtr++, ae.textValue, false);
                else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Bytes)
                    ptr = "@" + LiteralEmitter(em_).litSymFor(em_.fileId, 'a', em_.litGlobalCtr++, ae.textValue, true);
            }
            if (!ptr.empty()) {
                const std::string tok = em_.fresh();
                em_.line(tok + " = ptrtoint ptr " + ptr + " to i64");
                return ValueEmitter(em_).makeNativeT(em_.infoForType("int-64"), tok);
            }
            if (!av.empty()) return A(0);
            return ValueEmitter(em_).makeNoneT();
        }

    }  // namespace detail
}  // namespace rp::cli
