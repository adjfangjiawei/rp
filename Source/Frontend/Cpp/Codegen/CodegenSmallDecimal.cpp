#include "CodegenEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// Emitter 方法定义：十进制拆位与定宽打包直发（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void PrintEmitter::emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline) {
            // 寄存器 SWAR 十进制直发（运行期整数打印唯一形态，全程无循环）：
            // 1) 绝对值仅做两次按 10^8 的 divmod 切块（b0/b1 各 8 位、b2 ≤922），是全程仅有的两处除法；
            // 2) 每块用魔数乘法平行拆位成 ASCII 打包寄存器：块内 /10000 与 /100、个位拆分全用
            //    定点乘法+逻辑右移（(x*109951163)>>40、(x*42949673)>>32、(p*103)>>10，沙箱全量域验证：
            //    x<10^8 / y<10^4 / p<100 逐值核对），移位量全为立即数——无变长位移、无除数搜索循环、
            //    无逐位串行除法依赖链；各块互不依赖、指令级并行；
            // 3) 前导零抑制：总位数由 ctlz 比特位长查表 + 一次阈值比较定出（digtab/powtab），
            //    各块位数由总量切分，打包寄存器按位数单次变长右移，低字节即首位数字；
            // 4) 送货只做一次边界判定（cur+len+8B 过冲余量(+换行)≤65536）：快路符号字节（正数时被
            //    首块覆盖）+ 按块存在性守卫整字直存（顶部块以下不存在的块零存储，常见小整数只写
            //    一个 8B 块），超冲零字节落在游标外由后续块/输出覆盖，余量保证不出界；慢路先无条件
            //    outflush 再在空缓冲同样直存。全程零栈缓冲——数字从寄存器直接拷贝到输出缓冲区。
            const std::string nv0 = em_.fresh();
            em_.line(nv0 + " = sub nsw " + wty + " 0, " + iv);  // 铁律：带符号运算一律保留 nsw，任何理由下都不准去掉 nsw（去 nsw 是极严重的恶性 bug 类别）；INT64_MIN 取负溢出得 poison、结果错误——允许结果出错，也绝不去 nsw 绕行
            const std::string isNeg = em_.fresh();
            em_.line(isNeg + " = icmp slt " + wty + " " + iv + ", 0");
            const std::string uvw = em_.fresh();
            em_.line(uvw + " = select i1 " + isNeg + ", " + wty + " " + nv0 + ", " + wty + " " + iv);
            std::string uv = uvw;
            if (wty == "i32") { uv = em_.fresh(); em_.line(uv + " = zext i32 " + uvw + " to i64"); }
            const std::string signLen = em_.fresh();
            em_.line(signLen + " = zext i1 " + isNeg + " to i64");
            const std::string b0 = em_.fresh(), rest = em_.fresh(), b1 = em_.fresh(), b2v = em_.fresh();
            em_.line(b0 + " = urem i64 " + uv + ", 100000000");
            em_.line(rest + " = udiv i64 " + uv + ", 100000000");
            em_.line(b1 + " = urem i64 " + rest + ", 100000000");
            em_.line(b2v + " = udiv i64 " + rest + ", 100000000");
            auto convPair = [&](const std::string& pv) -> std::string {
                // pv<100 → 两数字字符打包低 16 位（十位在前）
                const std::string q1 = em_.fresh(), q = em_.fresh(), tt = em_.fresh(), r = em_.fresh();
                const std::string a1 = em_.fresh(), a2 = em_.fresh(), a2s = em_.fresh(), pk = em_.fresh();
                em_.line(q1 + " = mul nsw i64 " + pv + ", 103");
                em_.line(q + " = lshr i64 " + q1 + ", 10");
                em_.line(tt + " = mul nsw i64 " + q + ", 10");
                em_.line(r + " = sub nsw i64 " + pv + ", " + tt);
                em_.line(a1 + " = add nsw i64 " + q + ", 48");
                em_.line(a2 + " = add nsw i64 " + r + ", 48");
                em_.line(a2s + " = shl i64 " + a2 + ", 8");
                em_.line(pk + " = or i64 " + a1 + ", " + a2s);
                return pk;
            };
            std::function<std::string(const std::string&)> conv4 = [&](const std::string& y) -> std::string {
                // y<10000 → 四数字字符打包低 32 位（千位在前）
                const std::string mp = em_.fresh(), hi2 = em_.fresh(), tt = em_.fresh(), lo2 = em_.fresh();
                const std::string pLoS = em_.fresh(), pk = em_.fresh();
                em_.line(mp + " = mul nsw i64 " + y + ", 42949673");
                em_.line(hi2 + " = lshr i64 " + mp + ", 32");
                em_.line(tt + " = mul nsw i64 " + hi2 + ", 100");
                em_.line(lo2 + " = sub nsw i64 " + y + ", " + tt);
                const std::string pHi = convPair(hi2);
                const std::string pLo = convPair(lo2);
                em_.line(pLoS + " = shl i64 " + pLo + ", 16");
                em_.line(pk + " = or i64 " + pHi + ", " + pLoS);
                return pk;
            };
            auto conv8 = [&](const std::string& x) -> std::string {
                // x<10^8 → 八数字字符打包满 64 位（最高位在最低地址字节）
                const std::string mp = em_.fresh(), hi4 = em_.fresh(), tt = em_.fresh(), lo4 = em_.fresh();
                const std::string pLoS = em_.fresh(), pk = em_.fresh();
                em_.line(mp + " = mul nsw i64 " + x + ", 109951163");
                em_.line(hi4 + " = lshr i64 " + mp + ", 40");
                em_.line(tt + " = mul nsw i64 " + hi4 + ", 10000");
                em_.line(lo4 + " = sub nsw i64 " + x + ", " + tt);
                const std::string pHi = conv4(hi4);
                const std::string pLo = conv4(lo4);
                em_.line(pLoS + " = shl i64 " + pLo + ", 32");
                em_.line(pk + " = or i64 " + pHi + ", " + pLoS);
                return pk;
            };
            const std::string pack0 = conv8(b0);
            const std::string pack1 = conv8(b1);
            const std::string pack2 = conv4(b2v);
            // 位数定出（ctlz 查表）：总位数一次定出，各块位数由总量切分（替代逐块比较累加链）
            em_.ensureDecimalTabs();
            const std::string ctlzV = em_.fresh(), bitsL = em_.fresh(), digG = em_.fresh(), dig8 = em_.fresh(), digZ = em_.fresh();
            em_.line(ctlzV + " = call i64 @llvm.ctlz.i64(i64 " + uv + ", i1 false)");
            em_.line(bitsL + " = sub nsw i64 64, " + ctlzV);  // uv=0 时 ctlz(false)=64 → bits=0
            em_.line(digG + " = getelementptr inbounds [65 x i8], ptr @rp.digtab, i64 0, i64 " + bitsL);
            em_.line(dig8 + " = load i8, ptr " + digG + ", align 1");
            em_.line(digZ + " = zext i8 " + dig8 + " to i64");
            const std::string thrG = em_.fresh(), thrL = em_.fresh(), below = em_.fresh(), belZ = em_.fresh();
            em_.line(thrG + " = getelementptr inbounds [65 x i64], ptr @rp.powtab, i64 0, i64 " + bitsL);
            em_.line(thrL + " = load i64, ptr " + thrG + ", align 8");
            em_.line(below + " = icmp ult i64 " + uv + ", " + thrL);
            em_.line(belZ + " = zext i1 " + below + " to i64");
            const std::string ndigits = em_.fresh(), lenNum = em_.fresh();
            em_.line(ndigits + " = sub nsw i64 " + digZ + ", " + belZ);
            em_.line(lenNum + " = add nsw i64 " + ndigits + ", " + signLen);
            const std::string dGt16 = em_.fresh(), dm16 = em_.fresh(), d2 = em_.fresh();
            const std::string t8 = em_.fresh(), t8gt0 = em_.fresh(), t8gt8 = em_.fresh(), d1hi = em_.fresh(), d1 = em_.fresh(), d20 = em_.fresh(), d0 = em_.fresh();
            em_.line(dGt16 + " = icmp sgt i64 " + ndigits + ", 16");
            em_.line(dm16 + " = sub nsw i64 " + ndigits + ", 16");
            em_.line(d2 + " = select i1 " + dGt16 + ", i64 " + dm16 + ", i64 0");
            em_.line(t8 + " = sub nsw i64 " + ndigits + ", 8");
            em_.line(t8gt0 + " = icmp sgt i64 " + t8 + ", 0");
            em_.line(t8gt8 + " = icmp sgt i64 " + t8 + ", 8");
            em_.line(d1hi + " = select i1 " + t8gt8 + ", i64 8, i64 " + t8);
            em_.line(d1 + " = select i1 " + t8gt0 + ", i64 " + d1hi + ", i64 0");
            em_.line(d20 + " = sub nsw i64 " + ndigits + ", " + d2);
            em_.line(d0 + " = sub nsw i64 " + d20 + ", " + d1);
            auto shiftedPack = [&](const std::string& pack, const std::string& digits, int widthBytes) -> std::string {
                // 前导零抑制：按块位数变长右移一次（块不存在时位数钳到 1 档，避 lshr 满宽毒化；
                // 移位后低字节即首位数字，其后零字节由后续块/游标外覆盖，与旧 select 链同口径）
                const std::string zc = em_.fresh(), dc = em_.fresh(), shv = em_.fresh(), shs = em_.fresh(), res = em_.fresh();
                em_.line(zc + " = icmp eq i64 " + digits + ", 0");
                em_.line(dc + " = select i1 " + zc + ", i64 1, i64 " + digits);
                em_.line(shv + " = sub nsw i64 " + std::to_string(widthBytes) + ", " + dc);
                em_.line(shs + " = shl i64 " + shv + ", 3");
                em_.line(res + " = lshr i64 " + pack + ", " + shs);
                return res;
            };
            const std::string pack2s = shiftedPack(pack2, d2, 4);
            const std::string pack1s = shiftedPack(pack1, d1, 8);
            const std::string pack0s = shiftedPack(pack0, d0, 8);
            // 符号游标分流：区间证明容纳（最坏 20B（19 位数字+符号）+换行 + 8B 定宽过冲余量，同旧 sum2 口径）
            // 时免 load/判定/phi，基址直取符号表达式；不可证则同步写回失效回退旧送货（旧路径逐字节不变）。
            const long long symWorstP = 20 + (withNewline ? 1 : 0);
            const long long symBestP = 1 + (withNewline ? 1 : 0);
            std::string base;
            bool symFastP = false;
            {
                std::string sc; long long slo = 0, shi = 0;
                if (!em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + symWorstP + 8 <= 65536) {
                    symFastP = true;
                    base = sc;
                    em_.outSymGuard = true;  // 块内数字块分支全程豁免逃逸处理，提交点在尾部统一登记
                } else {
                    if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }
                    const std::string cur = em_.fresh(), sum = em_.fresh(), sum2 = em_.fresh(), fits = em_.fresh();
                    em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    em_.line(sum + " = add nsw i64 " + cur + ", " + lenNum);
                    em_.line(sum2 + " = add nsw i64 " + sum + ", " + std::to_string(8 + (withNewline ? 1 : 0)));
                    em_.line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                    const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ldeliver = em_.freshLabel();
                    em_.brIf(fits, Lfast, Lslow);
                    em_.block(Lfast);
                    em_.br(Ldeliver);
                    em_.block(Lslow);
                    em_.line("call void @rp.rt.outflush()");
                    em_.br(Ldeliver);
                    em_.block(Ldeliver);
                    base = em_.fresh();
                    em_.line(base + " = phi i64 [ " + cur + ", %" + Lfast + " ], [ 0, %" + Lslow + " ]");
                }
            }
            auto gepAt = [&](const std::string& at) {
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + at);
                return gp;
            };
            em_.line("store i8 45, ptr " + gepAt(base));  // '-' 先落位：正数时随即被首块覆盖
            const std::string pos1 = em_.fresh(), pos2 = em_.fresh(), pos3 = em_.fresh();
            em_.line(pos1 + " = add nsw i64 " + base + ", " + signLen);
            const std::string c2n = em_.fresh(), c1n = em_.fresh();
            em_.line(c2n + " = icmp ne i64 " + d2 + ", 0");
            const std::string Ls2 = em_.freshLabel(), La1 = em_.freshLabel(), Ls1 = em_.freshLabel(), La0 = em_.freshLabel();
            em_.brIf(c2n, Ls2, La1);
            em_.block(Ls2);
            const std::string pk2t = em_.fresh();
            em_.line(pk2t + " = trunc i64 " + pack2s + " to i32");
            em_.line("store i32 " + pk2t + ", ptr " + gepAt(pos1) + ", align 1");  // 运行期偏移：显式 align 1（假定对齐在严格架构可致 SIGBUS）
            em_.br(La1);
            em_.block(La1);
            em_.line(pos2 + " = add nsw i64 " + pos1 + ", " + d2);
            em_.line(c1n + " = icmp ne i64 " + d1 + ", 0");
            em_.brIf(c1n, Ls1, La0);
            em_.block(Ls1);
            em_.line("store i64 " + pack1s + ", ptr " + gepAt(pos2) + ", align 1");
            em_.br(La0);
            em_.block(La0);
            em_.line(pos3 + " = add nsw i64 " + pos2 + ", " + d1);
            em_.line("store i64 " + pack0s + ", ptr " + gepAt(pos3) + ", align 1");
            std::string lenTot = lenNum;
            if (withNewline) {
                const std::string posN = em_.fresh(), lenTot1 = em_.fresh();
                em_.line(posN + " = add nsw i64 " + base + ", " + lenNum);
                em_.line("store i8 10, ptr " + gepAt(posN));
                em_.line(lenTot1 + " = add nsw i64 " + lenNum + ", 1");
                lenTot = lenTot1;
            }
            const std::string newCur = em_.fresh();
            em_.line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastP) {
                em_.br(Lexit);  // 守卫内终止（钩子跳过）：出口块支配由下方登记（Lexit 唯一前驱即定 newCur 的块）
                em_.outSymGuard = false;
                em_.outSymCommit(newCur, symBestP, symWorstP);
                em_.outSymDom = {Lexit};
                return;
            }
            em_.line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            em_.br(Lexit);
        }

        void PrintEmitter::computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound,
                                          std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut) {
            // 小整数拆位计算段（emitDecimalSmall 与连续 print 融合送货共用）：值域 0<=v<bound<=100000000 由调用方
            // modBound 事实保证；bound<=100 两位数、<=10000 四位数、<=100000 五位数（万位+零填充四位数）、
            // 余八位数（高低双四位数零填充打包 + icmp 树定长，零查表）。
            // 输出数字字节打包寄存器（低字节=首位数字）、位数 SSA 与定宽存储类型名，送货由调用方负责。
            std::string uv = iv0;
            if (wty == "i32") { uv = em_.fresh(); em_.line(uv + " = zext i32 " + iv0 + " to i64"); }
            std::string lenNum, word, storeTy;
            if (bound <= 100) {
                computeSmallDecimal2(uv, word, lenNum);
                storeTy = "i16";  // 一位数时第二字节落游标外（零字节），后续输出/换行覆盖
            } else if (bound <= 100000) {
                computeSmallDecimal45(uv, bound, word, lenNum, storeTy);
            } else {
                computeSmallDecimal8(uv, bound, word, lenNum, storeTy);
            }
            wordOut = word;
            lenNumOut = lenNum;
            storeTyOut = storeTy;
        }

        std::string PrintEmitter::packFourDigits(const std::string& x) {
            const std::string mp = em_.fresh(), hun = em_.fresh(), t100 = em_.fresh(), lo2 = em_.fresh();
            const std::string m1 = em_.fresh(), th = em_.fresh(), t10a = em_.fresh(), hu = em_.fresh();
            const std::string m2 = em_.fresh(), te = em_.fresh(), t10b = em_.fresh(), on = em_.fresh();
            em_.line(mp + " = mul nsw i64 " + x + ", 42949673");
            em_.line(hun + " = lshr i64 " + mp + ", 32");
            em_.line(t100 + " = mul nsw i64 " + hun + ", 100");
            em_.line(lo2 + " = sub nsw i64 " + x + ", " + t100);
            em_.line(m1 + " = mul nsw i64 " + hun + ", 103");
            em_.line(th + " = lshr i64 " + m1 + ", 10");
            em_.line(t10a + " = mul nsw i64 " + th + ", 10");
            em_.line(hu + " = sub nsw i64 " + hun + ", " + t10a);
            em_.line(m2 + " = mul nsw i64 " + lo2 + ", 103");
            em_.line(te + " = lshr i64 " + m2 + ", 10");
            em_.line(t10b + " = mul nsw i64 " + te + ", 10");
            em_.line(on + " = sub nsw i64 " + lo2 + ", " + t10b);
            const std::string c3 = em_.fresh(), c2 = em_.fresh(), c1 = em_.fresh(), c0 = em_.fresh();
            const std::string s2 = em_.fresh(), s3 = em_.fresh(), s4 = em_.fresh(), pw = em_.fresh(), p2v = em_.fresh(), p3v = em_.fresh();
            em_.line(c3 + " = add nsw i64 " + th + ", 48");
            em_.line(c2 + " = add nsw i64 " + hu + ", 48");
            em_.line(c1 + " = add nsw i64 " + te + ", 48");
            em_.line(c0 + " = add nsw i64 " + on + ", 48");
            em_.line(s2 + " = shl i64 " + c2 + ", 8");
            em_.line(s3 + " = shl i64 " + c1 + ", 16");
            em_.line(s4 + " = shl i64 " + c0 + ", 24");
            em_.line(pw + " = or i64 " + c3 + ", " + s2);
            em_.line(p2v + " = or i64 " + pw + ", " + s3);
            em_.line(p3v + " = or i64 " + p2v + ", " + s4);
            return p3v;
        }

        void PrintEmitter::computeSmallDecimal2(const std::string& uv, std::string& word, std::string& lenNum) {
            // bound<=100 两位数档：商/个位直拼，短值首字节回退个位、长度 1
            const std::string q1 = em_.fresh(), tens = em_.fresh(), t10 = em_.fresh(), ones = em_.fresh();
            const std::string hc1 = em_.fresh(), hc0 = em_.fresh(), hc0s = em_.fresh(), is2 = em_.fresh(), fc = em_.fresh(), z2 = em_.fresh(), ln1 = em_.fresh();
            em_.line(q1 + " = mul nsw i64 " + uv + ", 103");
            em_.line(tens + " = lshr i64 " + q1 + ", 10");
            em_.line(t10 + " = mul nsw i64 " + tens + ", 10");
            em_.line(ones + " = sub nsw i64 " + uv + ", " + t10);
            em_.line(hc1 + " = add nsw i64 " + tens + ", 48");
            em_.line(hc0 + " = add nsw i64 " + ones + ", 48");
            em_.line(is2 + " = icmp ne i64 " + tens + ", 0");
            em_.line(fc + " = select i1 " + is2 + ", i64 " + hc1 + ", i64 " + hc0);  // 一位数时首字节是个数字符
            em_.line(hc0s + " = shl i64 " + hc0 + ", 8");
            word = em_.fresh();
            em_.line(word + " = or i64 " + fc + ", " + hc0s);
            em_.line(z2 + " = zext i1 " + is2 + " to i64");
            em_.line(ln1 + " = add nsw i64 " + z2 + ", 1");
            lenNum = ln1;
        }

        void PrintEmitter::computeSmallDecimal45(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy) {
            // bound<=100000 四/五位数档：零填充四位数打包（+五位数时万位前置整字）
            const bool five = bound > 10000;
            std::string uv4 = uv, hiD, hiNz;
            if (five) {
                // v<100000：万位 (v*429497)>>32（穷举 0..99999 验证）、其余为零填充四位数
                const std::string mq = em_.fresh(), hi5 = em_.fresh(), t5 = em_.fresh(), lo5 = em_.fresh();
                em_.line(mq + " = mul nsw i64 " + uv + ", 429497");
                em_.line(hi5 + " = lshr i64 " + mq + ", 32");
                em_.line(t5 + " = mul nsw i64 " + hi5 + ", 10000");
                em_.line(lo5 + " = sub nsw i64 " + uv + ", " + t5);
                uv4 = lo5;
                hiD = hi5;
                hiNz = em_.fresh();
                em_.line(hiNz + " = icmp ne i64 " + hi5 + ", 0");
            }
            const std::string p3v = packFourDigits(uv4);
            const std::string g2 = em_.fresh(), g1 = em_.fresh(), w1 = em_.fresh(), w2 = em_.fresh();
            std::string wdt;
            em_.line(g2 + " = icmp uge i64 " + uv4 + ", 100");
            em_.line(g1 + " = icmp uge i64 " + uv4 + ", 10");
            em_.line(w1 + " = select i1 " + g1 + ", i64 2, i64 1");
            em_.line(w2 + " = select i1 " + g2 + ", i64 3, i64 " + w1);
            if (bound > 1000) {  // bound<=1000 时 uv4<1000 恒成立，>=1000 比较与最高位选择整级裁剪
                const std::string g3 = em_.fresh(), w4 = em_.fresh();
                em_.line(g3 + " = icmp uge i64 " + uv4 + ", 1000");
                em_.line(w4 + " = select i1 " + g3 + ", i64 4, i64 " + w2);
                wdt = w4;
            } else {
                wdt = w2;
            }
            const std::string sh0 = em_.fresh(), shs = em_.fresh();
            em_.line(sh0 + " = sub nsw i64 4, " + wdt);
            em_.line(shs + " = shl i64 " + sh0 + ", 3");
            word = em_.fresh();
            em_.line(word + " = lshr i64 " + p3v + ", " + shs);  // 低字节对齐首位数字
            lenNum = wdt;
            storeTy = "i32";  // 不足四位时高字节落游标外（零字节），后续输出/换行覆盖
            if (five) {
                // 五位数整打包：万位字符 | （零填充四位数 << 8）；万位为 0 时退上文变长四位打包
                const std::string hc5 = em_.fresh(), p5s = em_.fresh(), w5 = em_.fresh(), wsel = em_.fresh(), ln5 = em_.fresh();
                em_.line(hc5 + " = add nsw i64 " + hiD + ", 48");
                em_.line(p5s + " = shl i64 " + p3v + ", 8");
                em_.line(w5 + " = or i64 " + p5s + ", " + hc5);
                em_.line(wsel + " = select i1 " + hiNz + ", i64 " + w5 + ", i64 " + word);
                word = wsel;
                em_.line(ln5 + " = select i1 " + hiNz + ", i64 5, i64 " + wdt);
                lenNum = ln5;
                storeTy = "i64";  // 五字节整字存（高三字节零，落送货 +8 余量内）
            }
        }

        void PrintEmitter::computeSmallDecimal8(const std::string& uv, long long bound, std::string& word, std::string& lenNum, std::string& storeTy) {
            // ≤8 位数档（bound<=100000000）：(v*109951163)>>40 取万位以上四位数（与通用路径
            // 10^8 分块同魔数）、双四位数零填充打包、icmp 树定长（零查表零分支）、lshr 对齐首位单字存
            const std::string mq = em_.fresh(), hi4 = em_.fresh(), t4 = em_.fresh(), lo4 = em_.fresh();
            em_.line(mq + " = mul nsw i64 " + uv + ", 109951163");
            em_.line(hi4 + " = lshr i64 " + mq + ", 40");
            em_.line(t4 + " = mul nsw i64 " + hi4 + ", 10000");
            em_.line(lo4 + " = sub nsw i64 " + uv + ", " + t4);
            const std::string pLo = packFourDigits(lo4), pHi = packFourDigits(hi4);
            const std::string pLoS = em_.fresh(), pack8 = em_.fresh();
            em_.line(pLoS + " = shl i64 " + pLo + ", 32");
            em_.line(pack8 + " = or i64 " + pHi + ", " + pLoS);  // 低字节=首位数字：高四位组在前、低四位组在后
            // 长度链按阈值逐级生成：阈值 >= bound 时 uv<bound 使该比较恒假，整级裁剪
            //（如 bound=123456 时 >=1000000 与 >=10000000 两级不生成）。
            const long long thrByDigit[9] = {0, 0, 10, 100, 1000, 10000, 100000, 1000000, 10000000};
            std::string cmpByDigit[9];
            for (int d = 8; d >= 2; --d) {
                if (thrByDigit[d] < bound) {
                    cmpByDigit[d] = em_.fresh();
                    em_.line(cmpByDigit[d] + " = icmp uge i64 " + uv + ", " + std::to_string(thrByDigit[d]));
                }
            }
            std::string lenChain;
            for (int d = 2; d <= 8; ++d) {
                if (cmpByDigit[d].empty()) continue;
                const std::string w = em_.fresh();
                if (lenChain.empty()) em_.line(w + " = select i1 " + cmpByDigit[d] + ", i64 2, i64 1");
                else em_.line(w + " = select i1 " + cmpByDigit[d] + ", i64 " + std::to_string(d) + ", i64 " + lenChain);
                lenChain = w;
            }
            lenNum = lenChain;
            const std::string shb = em_.fresh(), shs = em_.fresh();
            em_.line(shb + " = sub nsw i64 8, " + lenNum);
            em_.line(shs + " = shl i64 " + shb + ", 3");
            word = em_.fresh();
            em_.line(word + " = lshr i64 " + pack8 + ", " + shs);  // 低字节对齐首位数字
            storeTy = "i64";  // 八字节整字存（不足八位时高字节零，落送货 +8 余量内）
        }

        void PrintEmitter::emitDecimalSmall(const std::string& iv0, const std::string& wty, long long bound,
                                       const std::string& Lexit, bool withNewline) {
            // 值域已知非负小整数直打（调用方以 modBound 事实保证 0<=v<bound<=100000000）：拆位计算见 computeSmallDecimal，
            // 本函数只做一次边界判定送货（缓冲协议与 emitDecimalPacked 同口径，慢路先 outflush 再直存）。
            std::string word, lenNum, storeTy;
            computeSmallDecimal(iv0, wty, bound, word, lenNum, storeTy);
            std::string lenTot = lenNum;
            if (withNewline) {
                lenTot = em_.fresh();
                em_.line(lenTot + " = add nsw i64 " + lenNum + ", 1");
            }
            // 符号游标分流：界内最坏位数+换行+8B 定宽过冲余量可证明容纳时免 load/判定/phi（同 Packed 口径）。
            const long long symWorstS = tierDigitsOfBound(bound) + (withNewline ? 1 : 0);
            const long long symBestS = 1 + (withNewline ? 1 : 0);
            std::string base;
            bool symFastS = false;
            {
                std::string sc; long long slo = 0, shi = 0;
                if (!em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + symWorstS + 8 <= 65536) {
                    symFastS = true;
                    base = sc;
                    em_.outSymGuard = true;
                } else {
                    if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }
                    const std::string cur = em_.fresh(), sum = em_.fresh(), sum2 = em_.fresh(), fits = em_.fresh();
                    em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    em_.line(sum + " = add nsw i64 " + cur + ", " + lenTot);
                    em_.line(sum2 + " = add nsw i64 " + sum + ", 8");
                    em_.line(fits + " = icmp ule i64 " + sum2 + ", 65536");
                    const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ldeliver = em_.freshLabel();
                    em_.brIf(fits, Lfast, Lslow);
                    em_.block(Lfast);
                    em_.br(Ldeliver);
                    em_.block(Lslow);
                    em_.line("call void @rp.rt.outflush()");
                    em_.br(Ldeliver);
                    em_.block(Ldeliver);
                    base = em_.fresh();
                    em_.line(base + " = phi i64 [ " + cur + ", %" + Lfast + " ], [ 0, %" + Lslow + " ]");
                }
            }
            auto gepAtS = [&](const std::string& at) {
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + at);
                return gp;
            };
            const std::string tw = (storeTy == "i64") ? word : em_.fresh();
            if (tw != word) em_.line(tw + " = trunc i64 " + word + " to " + storeTy);
            em_.line("store " + storeTy + " " + tw + ", ptr " + gepAtS(base) + ", align 1");  // 运行期偏移：显式 align 1
            if (withNewline) {
                const std::string posN = em_.fresh();
                em_.line(posN + " = add nsw i64 " + base + ", " + lenNum);
                em_.line("store i8 10, ptr " + gepAtS(posN));
            }
            const std::string newCur = em_.fresh();
            em_.line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastS) {
                em_.br(Lexit);  // 守卫内终止（同 Packed 登记口径）：出口块唯一前驱即本块
                em_.outSymGuard = false;
                em_.outSymCommit(newCur, symBestS, symWorstS);
                em_.outSymDom = {Lexit};
                return;
            }
            em_.line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            em_.br(Lexit);
        }

        void EmitterCore::ensureDecimalTabs() {
            // 十进制位数查表（emitDecimalPacked 专用，惰性发射一份）：
            // digtab[bits] = 2^bits-1 的十进制位数（bits=0 哨兵 1）；
            // powtab[bits] = 该位数下限阈值 10^(位数-1)（bits=0 哨兵 0）——
            // uv 的位数 = digtab[bits] - (uv < powtab[bits])，投票一次比较即精确。
            if (declaredSyms.insert("rp.digtab").second) {
                std::string dig;
                dig.reserve(65);
                for (int b = 0; b <= 64; ++b) {
                    unsigned __int128 t = (b == 0) ? 0 : (((unsigned __int128)1 << b) - 1);
                    int d = 1;
                    if (t != 0) { d = 0; while (t != 0) { ++d; t /= 10; } }
                    dig.push_back((char)d);
                }
                pending += "@rp.digtab = private unnamed_addr constant " + llvmBytesConstant(dig) + "\n";
            }
            if (declaredSyms.insert("rp.powtab").second) {
                std::string s = "@rp.powtab = private unnamed_addr constant [65 x i64] [";
                for (int b = 0; b <= 64; ++b) {
                    unsigned long long thr = 0;
                    if (b > 0) {
                        unsigned __int128 t = ((unsigned __int128)1 << b) - 1;
                        int d = 0;
                        while (t != 0) { ++d; t /= 10; }
                        thr = 1;
                        for (int i = 1; i < d; ++i) thr *= 10ULL;
                    }
                    if (b > 0) s += ", ";
                    s += "i64 " + std::to_string((long long)thr);
                }
                s += "]\n";
                pending += s;
            }
        }

        void PrintEmitter::emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline) {
            emitDecimalPacked(iv, "i64", Lexit, withNewline);
        }

        int PrintEmitter::regTagPrintRun(int i, int e, std::string& keyOut) {
            const auto keyOfPrint = [&](int si) -> std::string {
                const Stmt& st = em_.pf->stmts[(size_t)si];
                if (st.kind != StmtKind::PrintStmt || st.expr < 0 || st.expr >= (int)em_.pf->exprs.size()) return "";
                const Expr& pe = em_.pf->exprs[(size_t)st.expr];
                if (pe.kind != ExprKind::Name) return "";
                { TVal ovr; if (em_.inlineParamOf(pe, ovr)) return ""; }  // 内联形参无格键、快检跳过（addrOfName 空槽会污染 %scr）
                const std::string ptr = ValueEmitter(em_).addrOfName(pe);
                if (ptr.empty() || ptr[0] != '@') return "";
                const std::string key = em_.stripCopySuffix(ptr.substr(1));
                if (!em_.regTagOptions.count(key) || !em_.regTagBySym.count(key)) return "";
                return key;
            };
            const std::string k0 = keyOfPrint(i);
            if (k0.empty()) return 0;
            int run = 1;
            for (int j = i + 1; j < e && j < (int)em_.pf->stmts.size(); ++j) {
                if (rp::modules::stmtSpanEnd(em_.pf->stmts, j) != j + 1) break;  // 仅单语句跨度的直属 PrintStmt 可连折
                if (keyOfPrint(j) != k0) break;
                ++run;
            }
            if (run < 2) return 0;
            keyOut = k0;
            return run;
        }

        void PrintEmitter::emitPrintRegTagRun(const std::string& key, int count) {
            // 寄存器 tag 连打分派（与 PrintStmt 单次分派同形）：tag 只判一次，各选项块内值连打 count 遍（每遍带换行）
            if (!em_.outPosGuard && !em_.outSymGuard) { OutEmitter(em_).outSymSync(); em_.outSymInvalidate(); }  // 分派块内送货自全局起算（switch 多路汇合不沿用符号）
            const auto& opts = em_.regTagOptions[key];
            const std::string tagv = em_.regTagBySym[key];
            const std::string pvI = em_.regPayloadBySym.count(key) ? em_.regPayloadBySym[key] : "0";  // kind3 int 载荷寄存器
            const std::string Ljoin = em_.freshLabel(), Ldef = em_.freshLabel();
            std::vector<std::string> optL(opts.size());
            for (auto& x : optL) x = em_.freshLabel();
            em_.line("switch i64 " + tagv + ", label %" + Ldef + " [");
            for (size_t oi = 0; oi < opts.size(); ++oi)
                em_.line("i64 " + std::to_string(oi) + ", label %" + optL[oi]);
            em_.line("]");
            const auto emitOnce = [&](const RegTagOption& op) {
                if (op.kind == 1) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, op.text, false);
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(op.text.size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    OutEmitter(em_).emitOutBytes(gp, std::to_string(op.text.size()));
                } else if (op.kind == 2) {
                    OutEmitter(em_).emitOutTextChunk(op.text);
                } else if (op.kind == 3) {
                    const std::string Lcont = em_.freshLabel();
                    emitI64Decimal(pvI, Lcont, true);
                    em_.block(Lcont);  // 换行已随打包送货落位，下一遍连打在出口块继续
                } else {
                    const std::string ngp = em_.fresh();
                    em_.line(ngp + " = getelementptr inbounds [4 x i8], ptr @.rp.s.none, i64 0, i64 0");
                    OutEmitter(em_).emitOutBytes(ngp, "4");
                }
                if (op.kind != 3) OutEmitter(em_).emitOutTextChunk("\n");  // kind3 换行已并入打包送货
            };
            for (size_t oi = 0; oi < opts.size(); ++oi) {
                em_.block(optL[oi]);
                for (int k = 0; k < count; ++k) emitOnce(opts[oi]);
                em_.br(Ljoin);
            }
            em_.block(Ldef);
            { const RegTagOption noneOpt{0, ""};
              for (int k = 0; k < count; ++k) emitOnce(noneOpt); }
            em_.br(Ljoin);
            em_.block(Ljoin);
        }


    }  // namespace detail
}  // namespace rp::cli
