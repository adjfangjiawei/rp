#include "CodegenEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// PrintEmitter 方法定义：小整数拆位计算段（computeSmallDecimal*/packFourDigits 与 emitDecimalSmall 送货；类声明在 PrintEmitter.h；自 CodegenSmallDecimal.cpp 拆出）。

// Emitter 方法定义：十进制拆位与定宽打包直发（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void PrintEmitter::computeSmallDecimal(const std::string& iv0, const std::string& wty, long long bound,
                                          std::string& wordOut, std::string& lenNumOut, std::string& storeTyOut, bool cleanTwo) {
            // 小整数拆位计算段（emitDecimalSmall 与连续 print 融合送货共用）：值域 0<=v<bound<=100000000 由调用方
            // modBound 事实保证；bound<=100 两位数、<=10000 四位数、<=100000 五位数（万位+零填充四位数）、
            // 余八位数（高低双四位数零填充打包 + icmp 树定长，零查表）。
            // 输出数字字节打包寄存器（低字节=首位数字）、位数 SSA 与定宽存储类型名，送货由调用方负责。
            std::string uv = iv0;
            if (wty == "i32") { uv = em_.fresh(); em_.line(uv + " = zext i32 " + iv0 + " to i64"); }
            std::string lenNum, word, storeTy;
            if (bound <= 10) {
                // 一位数档：v<bound<=10 恒一位，word=uv+48 仅低字节（高字节恒零），len 恒 1 以立即数表示
                word = em_.fresh();
                em_.line(word + " = add nsw i64 " + uv + ", 48");
                lenNum = "1";
                storeTy = "i16";
            } else if (bound <= 100) {
                computeSmallDecimal2(uv, word, lenNum, cleanTwo);
                storeTy = "i16";  // 一位数时第二字节落游标外，后续输出/换行覆盖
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

        void PrintEmitter::computeSmallDecimal2(const std::string& uv, std::string& word, std::string& lenNum, bool cleanTwo) {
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
            em_.line(hc0s + " = shl i64 " + hc0 + ", 8");
            if (cleanTwo) {
                // 融合送货专用洁净包：两位数时 hc1|hc0s；一位数时取个位数单字节（高字节恒零），换行可直接或进包尾字节（构包仍三条）
                em_.line(fc + " = or i64 " + hc1 + ", " + hc0s);
                word = em_.fresh();
                em_.line(word + " = select i1 " + is2 + ", i64 " + fc + ", i64 " + hc0);
            } else {
                em_.line(fc + " = select i1 " + is2 + ", i64 " + hc1 + ", i64 " + hc0);  // 一位数时首字节是个数字符
                word = em_.fresh();
                em_.line(word + " = or i64 " + fc + ", " + hc0s);
            }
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
            if (lenChain.empty()) lenChain = "1";  // bound<=10 时无阈值级（恒一位），长度链以常数 1 计
            lenNum = lenChain;
            const std::string shb = em_.fresh(), shs = em_.fresh();
            em_.line(shb + " = sub nsw i64 8, " + lenNum);
            em_.line(shs + " = shl i64 " + shb + ", 3");
            word = em_.fresh();
            em_.line(word + " = lshr i64 " + pack8 + ", " + shs);  // 低字节对齐首位数字
            storeTy = "i64";  // 八字节整字存（不足八位时高字节零，落送货 +8 余量内）
        }


        void PrintEmitter::computeSmallDecimalDual(const std::string& iv0, const std::string& wty, long long bound, long long loBound,
                                              std::string& wordOut, std::string& word2Out, std::string& lenNumOut, std::string& storeTyOut) {
            // 9~16 位数双寄存器档（1e8<bound<=1e16，调用方以区间事实保证 loBound<=v<bound、loBound>=0）：
            // 一次定点除拆 hi/lo（各 <=8 位），低位零填充满包、高位八位包按位数右移对齐；word=高位包、word2=低位包。
            // 精确位数（loBound 与 bound-1 同位数）时长度与移位全为编译期常数、零比较树；否则 select 按 hi 是否为零选包。
            std::string uv = iv0;
            if (wty == "i32") { uv = em_.fresh(); em_.line(uv + " = zext i32 " + iv0 + " to i64"); }
            const std::string hi = em_.fresh(), lo = em_.fresh();
            // 定点除拆 10^8（前端魔数乘法，不依赖后端常数除法展开，-O0 亦不落硬件 div）：
            // q=(uv*12379400392853802749)>>90，M=ceil(2^90/10^8)，对全部 uint64 精确；r=uv-q*10^8。
            const std::string uv128 = em_.fresh(), mp128 = em_.fresh(), q128 = em_.fresh(), q100 = em_.fresh();
            em_.line(uv128 + " = zext i64 " + uv + " to i128");
            em_.line(mp128 + " = mul i128 " + uv128 + ", 12379400392853802749");
            em_.line(q128 + " = lshr i128 " + mp128 + ", 90");
            em_.line(hi + " = trunc i128 " + q128 + " to i64");
            em_.line(q100 + " = mul i64 " + hi + ", 100000000");
            em_.line(lo + " = sub i64 " + uv + ", " + q100);
            const auto pack8Full = [&](const std::string& x) -> std::string {
                // x<10^8 零填充八位包（同八位档双四位打包口径）
                const std::string mq = em_.fresh(), hi4 = em_.fresh(), t4 = em_.fresh(), lo4 = em_.fresh();
                em_.line(mq + " = mul nsw i64 " + x + ", 109951163");
                em_.line(hi4 + " = lshr i64 " + mq + ", 40");
                em_.line(t4 + " = mul nsw i64 " + hi4 + ", 10000");
                em_.line(lo4 + " = sub nsw i64 " + x + ", " + t4);
                const std::string pLo = packFourDigits(lo4), pHi = packFourDigits(hi4);
                const std::string pLoS = em_.fresh(), pack = em_.fresh();
                em_.line(pLoS + " = shl i64 " + pLo + ", 32");
                em_.line(pack + " = or i64 " + pHi + ", " + pLoS);
                return pack;
            };
            const auto packExact = [&](const std::string& x, long long digits) -> std::string {
                // x 恰为 digits 位（1..8）：零填充包右移对齐首位数字（常数移位）
                if (digits == 1) {
                    const std::string c = em_.fresh();
                    em_.line(c + " = add nsw i64 " + x + ", 48");
                    return c;
                }
                if (digits <= 4) {
                    std::string p = packFourDigits(x);
                    if (digits < 4) {
                        const std::string s = em_.fresh();
                        em_.line(s + " = lshr i64 " + p + ", " + std::to_string((4 - digits) * 8));
                        p = s;
                    }
                    return p;
                }
                std::string p = pack8Full(x);
                if (digits < 8) {
                    const std::string s = em_.fresh();
                    em_.line(s + " = lshr i64 " + p + ", " + std::to_string((8 - digits) * 8));
                    p = s;
                }
                return p;
            };
            const long long D = exactDigitsOfBound(bound - 1);
            if (loBound >= 0 && exactDigitsOfValue(loBound) == D) {
                // 统一表示：word=前 8 字节（高位包 | 低包左移 hiDigits*8）、word2=其余低位字节（右移对齐）
                const long long hd = D - 8;
                const std::string hiP = packExact(hi, hd);
                const std::string loF = pack8Full(lo);
                if (hd == 8) {
                    wordOut = hiP; word2Out = loF;
                } else {
                    const std::string loS = em_.fresh();
                    em_.line(loS + " = shl i64 " + loF + ", " + std::to_string(hd * 8));
                    wordOut = em_.fresh();
                    em_.line(wordOut + " = or i64 " + hiP + ", " + loS);
                    word2Out = em_.fresh();
                    em_.line(word2Out + " = lshr i64 " + loF + ", " + std::to_string((8 - hd) * 8));
                }
                lenNumOut = std::to_string(D);
                storeTyOut = "i64x2";
                return;
            }
            std::string hiWord, hiLen, hiTy, loWord, loLen, loTy;
            computeSmallDecimal8(hi, (bound - 1) / 100000000 + 1, hiWord, hiLen, hiTy);
            computeSmallDecimal8(lo, 100000000, loWord, loLen, loTy);
            const std::string loFull = pack8Full(lo);
            // 首字拼接：hiWord | (loFull << hiLen*8)（hiLen=8 时移位达 64，以 63 掩码 + select 清零路避毒化，同融合后缀口径）
            const std::string sh64 = em_.fresh();
            em_.line(sh64 + " = shl i64 " + hiLen + ", 3");
            const std::string sh63 = em_.fresh();
            em_.line(sh63 + " = and i64 " + sh64 + ", 63");
            const std::string keep = em_.fresh();
            em_.line(keep + " = icmp ne i64 " + sh64 + ", 64");
            const std::string loS0 = em_.fresh();
            em_.line(loS0 + " = shl i64 " + loFull + ", " + sh63);
            const std::string loS = em_.fresh();
            em_.line(loS + " = select i1 " + keep + ", i64 " + loS0 + ", i64 0");
            const std::string wordHi = em_.fresh();
            em_.line(wordHi + " = or i64 " + hiWord + ", " + loS);
            const std::string ramt = em_.fresh();
            em_.line(ramt + " = sub nsw i64 64, " + sh64);
            const std::string word2Hi = em_.fresh();
            em_.line(word2Hi + " = lshr i64 " + loFull + ", " + ramt);
            const std::string hiPos = em_.fresh();
            em_.line(hiPos + " = icmp ne i64 " + hi + ", 0");
            wordOut = em_.fresh();
            em_.line(wordOut + " = select i1 " + hiPos + ", i64 " + wordHi + ", i64 " + loWord);
            word2Out = em_.fresh();
            em_.line(word2Out + " = select i1 " + hiPos + ", i64 " + word2Hi + ", i64 0");
            const std::string lenHi = em_.fresh();
            em_.line(lenHi + " = add nsw i64 " + hiLen + ", 8");
            lenNumOut = em_.fresh();
            em_.line(lenNumOut + " = select i1 " + hiPos + ", i64 " + lenHi + ", i64 " + loLen);
            storeTyOut = "i64x2";
        }

        void PrintEmitter::computeScaledFloatPayload(const std::string& srcV, const std::string& srcTy, long long lo, long long hi, long long exp2,
                                              std::string& wordOut, std::string& word2Out, std::string& lenNumOut, std::string& storeTyOut,
                                              std::string& sufWordOut, std::string& sufLenOut) {
            // 缩放浮点载荷（值 = 源整数 * 2^exp2，准入已由 fintFactUsable 保证全精确）：
            // 整数部 q 按二进制移位取（非负源 lshr/shl），数字包走既有小整数/双寄存器档；
            // 小数后缀（含换行）exp2>=0 恒 ".0\n"，exp2=-k 由余数 r 选择：frac=r*5^k 按 k 位
            // 零填充再去尾零拼 "."+frac+"\n"（r=0 时 ".0\n"），k<=3 共至多 8 档 select 链。
            std::string n = srcV;
            if (srcTy == "i32") { n = em_.fresh(); em_.line(n + " = zext i32 " + srcV + " to i64"); }
            const long long k = exp2 < 0 ? -exp2 : 0;
            const long long qBound = fintQBound(hi, exp2);
            std::string q = n;
            if (exp2 > 0) { q = em_.fresh(); em_.line(q + " = shl i64 " + n + ", " + std::to_string(exp2)); }
            else if (exp2 < 0) { q = em_.fresh(); em_.line(q + " = lshr i64 " + n + ", " + std::to_string(k)); }
            if (qBound <= 100000000) computeSmallDecimal(q, "i64", qBound, wordOut, lenNumOut, storeTyOut, true);
            else computeSmallDecimalDual(q, "i64", qBound, fintQLo(lo, exp2), wordOut, word2Out, lenNumOut, storeTyOut);
            if (k == 0) {
                sufWordOut = "667694";  // ".0\n" 小端包: 46 | 48<<8 | 10<<16
                sufLenOut = "3";
                return;
            }
            const std::string r = em_.fresh();
            em_.line(r + " = and i64 " + n + ", " + std::to_string((1LL << k) - 1));
            long long pow5 = 1;
            for (long long i = 0; i < k; ++i) pow5 *= 5;
            const long long rcount = 1LL << k;
            std::vector<std::string> packs((size_t)rcount), lens((size_t)rcount);
            bool uniformLen = true;
            for (long long rv = 0; rv < rcount; ++rv) {
                std::string digs = std::to_string(rv * pow5);
                digs = std::string((size_t)(k - (long long)digs.size()), '0') + digs;
                while (!digs.empty() && digs.back() == '0') digs.pop_back();
                const std::string suf = digs.empty() ? ".0\n" : "." + digs + "\n";
                unsigned long long pack = 0;
                for (size_t bi = 0; bi < suf.size(); ++bi) pack |= (unsigned long long)(unsigned char)suf[bi] << (8 * bi);
                packs[(size_t)rv] = std::to_string(pack);
                lens[(size_t)rv] = std::to_string(suf.size());
                if (lens[(size_t)rv] != lens[0]) uniformLen = false;
            }
            // 后缀长恒等（如 k=1 两档皆 ".x\n" 3B）时长度直接以常数计出，省整链 select
            std::string curW = packs[(size_t)(rcount - 1)], curL = lens[(size_t)(rcount - 1)];
            for (long long rv = rcount - 2; rv >= 0; --rv) {
                const std::string ce = em_.fresh();
                em_.line(ce + " = icmp eq i64 " + r + ", " + std::to_string(rv));
                const std::string nw = em_.fresh();
                em_.line(nw + " = select i1 " + ce + ", i64 " + packs[(size_t)rv] + ", i64 " + curW);
                curW = nw;
                if (!uniformLen) {
                    const std::string nl = em_.fresh();
                    em_.line(nl + " = select i1 " + ce + ", i64 " + lens[(size_t)rv] + ", i64 " + curL);
                    curL = nl;
                }
            }
            sufWordOut = curW; sufLenOut = uniformLen ? lens[0] : curL;
        }

        void PrintEmitter::emitDecimalSmallDual(const std::string& iv0, const std::string& wty, long long bound, long long loBound,
                                           const std::string& Lexit, bool withNewline) {
            // 双寄存器档独立送货（0<=v<bound<=10^16，loBound<=v）：两次定宽 i64 写高/低包；精确位数且
            // D<16 时换行以常数移位并入低包尾字节，D=16 或一般形态走单独换行写。
            // 容量：符号游标界按 max 位数+8 过冲复核（物理 16B 落点在界内）、慢路按 cur+24<=65536 复核。
            std::string word, word2, lenNum, storeTy;
            computeSmallDecimalDual(iv0, wty, bound, loBound, word, word2, lenNum, storeTy);
            const long long D = exactDigitsOfBound(bound - 1);
            const bool exact = loBound >= 0 && exactDigitsOfValue(loBound) == D;
            std::string lenTot = lenNum;
            if (withNewline) {
                lenTot = em_.fresh();
                em_.line(lenTot + " = add nsw i64 " + lenNum + ", 1");
            }
            const long long symWorstS = D + (withNewline ? 1 : 0);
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
                    const std::string cur = em_.fresh(), sum = em_.fresh(), fits = em_.fresh();
                    em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    em_.line(sum + " = add nsw i64 " + cur + ", 24");  // 双字落点 16B + 8B 过冲余量
                    em_.line(fits + " = icmp ule i64 " + sum + ", 65536");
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
            const std::string pos8 = em_.fresh();
            em_.line(pos8 + " = add nsw i64 " + base + ", 8");
            em_.line("store i64 " + word + ", ptr " + gepAtS(base) + ", align 1");
            if (withNewline && exact && D < 16) {
                const std::string withNl = em_.fresh();
                em_.line(withNl + " = or i64 " + word2 + ", " + i64ToString(10ULL << (8 * (D - 8))));
                em_.line("store i64 " + withNl + ", ptr " + gepAtS(pos8) + ", align 1");
            } else {
                em_.line("store i64 " + word2 + ", ptr " + gepAtS(pos8) + ", align 1");
                if (withNewline) {
                    const std::string posN = em_.fresh();
                    em_.line(posN + " = add nsw i64 " + base + ", " + lenNum);
                    em_.line("store i8 10, ptr " + gepAtS(posN));
                }
            }
            const std::string newCur = em_.fresh();
            em_.line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastS) {
                em_.br(Lexit);
                em_.outSymGuard = false;
                em_.outSymCommit(newCur, symBestS, symWorstS);
                em_.outSymDom = {Lexit};
                return;
            }
            em_.line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            em_.br(Lexit);
        }

        void PrintEmitter::emitDecimalSmall(const std::string& iv0, const std::string& wty, long long bound,
                                       const std::string& Lexit, bool withNewline) {
            // 值域已知非负小整数直打（调用方以 modBound 事实保证 0<=v<bound<=100000000）：拆位计算见 computeSmallDecimal，
            // 本函数只做一次边界判定送货（缓冲协议与 emitDecimalPacked 同口径，慢路先 outflush 再直存）。
            std::string word, lenNum, storeTy;
            computeSmallDecimal(iv0, wty, bound, word, lenNum, storeTy, true);  // cleanTwo：两位数档洁净包供扩宽融合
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
            if (withNewline && storeTy == "i16" && bound <= 10) {
                // 一位数档融合换行（bound<=10 时 len 恒 1、word=uv+48 仅低字节，高字节恒零，直接或入换行字节，i16 一次写两字节）。
                // 容量：两条送货路守卫均含 lenTot+8B 过冲余量，i16 存储终点不超 base+lenTot+8。
                const std::string withNl = em_.fresh();
                em_.line(withNl + " = or i64 " + word + ", 2560");
                const std::string tw16 = em_.fresh();
                em_.line(tw16 + " = trunc i64 " + withNl + " to i16");
                em_.line("store i16 " + tw16 + ", ptr " + gepAtS(base) + ", align 1");
            } else if (withNewline && storeTy == "i16" && bound <= 100) {
                // 两位数档扩宽融合（洁净包高位恒零）：换行左移 len*8 并入 word，扩宽 i32 一次写三字节；容量同上守卫 lenTot+8 覆盖
                const std::string shW = em_.fresh();
                em_.line(shW + " = shl i64 " + lenNum + ", 3");
                const std::string nlW = em_.fresh();
                em_.line(nlW + " = shl i64 10, " + shW);
                const std::string withNlW = em_.fresh();
                em_.line(withNlW + " = or i64 " + word + ", " + nlW);
                const std::string tw32W = em_.fresh();
                em_.line(tw32W + " = trunc i64 " + withNlW + " to i32");
                em_.line("store i32 " + tw32W + ", ptr " + gepAtS(base) + ", align 1");
            } else {
                const std::string tw = (storeTy == "i64") ? word : em_.fresh();
                if (tw != word) em_.line(tw + " = trunc i64 " + word + " to " + storeTy);
                em_.line("store " + storeTy + " " + tw + ", ptr " + gepAtS(base) + ", align 1");  // 运行期偏移：显式 align 1
                if (withNewline) {
                    const std::string posN = em_.fresh();
                    em_.line(posN + " = add nsw i64 " + base + ", " + lenNum);
                    em_.line("store i8 10, ptr " + gepAtS(posN));
                }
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

        void PrintEmitter::emitDecimalSmallSigned(const std::string& iv0, const std::string& wty, long long absBound,
                                                  const std::string& Lexit, bool withNewline) {
            // 有符号窄界小整数直打（调用方以 absBound 事实保证 |v|<=absBound<=99999999）：绝对值走
            // computeSmallDecimal 无分支拆位（至多 8 位），负号字节先落位、数字包按 isNeg 偏移直存覆盖
            // （正数偏移 0 正好覆写负号位），总长 = 位数+isNeg(+换行)；一次边界判定送货，缓冲协议与
            // emitDecimalSmall 同口径（容量证明含负号位与定宽存储过冲余量）。
            std::string iv = iv0;
            if (wty == "i32") { iv = em_.fresh(); em_.line(iv + " = zext i32 " + iv0 + " to i64"); }
            const std::string negV = em_.fresh(), isNegC = em_.fresh(), absV = em_.fresh(), signVal = em_.fresh();
            em_.line(negV + " = sub nsw i64 0, " + iv);
            em_.line(isNegC + " = icmp slt i64 " + iv + ", 0");
            em_.line(absV + " = select i1 " + isNegC + ", i64 " + negV + ", i64 " + iv);
            em_.line(signVal + " = zext i1 " + isNegC + " to i64");
            std::string word, lenNum, storeTy;
            computeSmallDecimal(absV, "i64", absBound + 1, word, lenNum, storeTy, true);  // cleanTwo 同上
            const std::string lenDig = em_.fresh();
            em_.line(lenDig + " = add nsw i64 " + lenNum + ", " + signVal);
            std::string lenTot = lenDig;
            if (withNewline) {
                const std::string lt1 = em_.fresh();
                em_.line(lt1 + " = add nsw i64 " + lenDig + ", 1");
                lenTot = lt1;
            }
            const long long symWorstS = tierDigitsOfBound(absBound + 1) + 1 + (withNewline ? 1 : 0);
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
            em_.line("store i8 45, ptr " + gepAtS(base));
            const std::string dpos = em_.fresh();
            em_.line(dpos + " = add nsw i64 " + base + ", " + signVal);
            // 换行前向融合（同融合送货有符号项口径）：相对数字包起点左移 len*8 并入 word 一次定宽存储；
            // i16 档仅一位数融合（word 高字节恒零）、i32 四位数档扩宽 i64。容量由上方两条守卫路的 lenTot(+sign)+8B 余量覆盖
            //（存储终点 base+sign+宽 <= base+lenTot+8：len>=1 且宽<=8），符号游标界 symWorstS 已含负号位。
            const long long worstDigS = exactDigitsOfBound(absBound + 1);
            const long long sW = (storeTy == "i64") ? (worstDigS < 8 ? 8 : 0)  // 八位数档数字包已满 8B，换行无处安放（位移将达 64），不融合
                                 : (storeTy == "i32") ? (worstDigS == 4 ? 8 : 4)
                                 : (storeTy == "i16" && worstDigS == 2) ? 4  // 两位数档洁净包高位恒零，扩宽 i32 并入
                                 : (storeTy == "i16" && worstDigS == 1) ? 2 : 0;
            const bool fuseNlS = withNewline && sW > 0;
            if (fuseNlS && sW == 2) {
                const std::string withNl = em_.fresh();
                em_.line(withNl + " = or i64 " + word + ", 2560");
                const std::string tw16 = em_.fresh();
                em_.line(tw16 + " = trunc i64 " + withNl + " to i16");
                em_.line("store i16 " + tw16 + ", ptr " + gepAtS(dpos) + ", align 1");
            } else if (fuseNlS) {
                const std::string shS = em_.fresh();
                em_.line(shS + " = shl i64 " + lenNum + ", 3");
                const std::string nlS = em_.fresh();
                em_.line(nlS + " = shl i64 10, " + shS);
                const std::string withNl = em_.fresh();
                em_.line(withNl + " = or i64 " + word + ", " + nlS);
                if (sW == 8) {
                    em_.line("store i64 " + withNl + ", ptr " + gepAtS(dpos) + ", align 1");
                } else {
                    const std::string tw32 = em_.fresh();
                    em_.line(tw32 + " = trunc i64 " + withNl + " to i32");
                    em_.line("store i32 " + tw32 + ", ptr " + gepAtS(dpos) + ", align 1");
                }
            } else {
                const std::string tw = (storeTy == "i64") ? word : em_.fresh();
                if (tw != word) em_.line(tw + " = trunc i64 " + word + " to " + storeTy);
                em_.line("store " + storeTy + " " + tw + ", ptr " + gepAtS(dpos) + ", align 1");
                if (withNewline) {
                    const std::string posN = em_.fresh();
                    em_.line(posN + " = add nsw i64 " + dpos + ", " + lenNum);
                    em_.line("store i8 10, ptr " + gepAtS(posN));
                }
            }
            const std::string newCur = em_.fresh();
            em_.line(newCur + " = add nsw i64 " + base + ", " + lenTot);
            if (symFastS) {
                em_.br(Lexit);  // 守卫内终止（同 emitDecimalSmall 登记口径）：出口块唯一前驱即本块
                em_.outSymGuard = false;
                em_.outSymCommit(newCur, symBestS, symWorstS);
                em_.outSymDom = {Lexit};
                return;
            }
            em_.line("store i64 " + newCur + ", ptr @.rp.outcur, align 8");
            em_.br(Lexit);
        }

    }  // namespace detail
}  // namespace rp::cli