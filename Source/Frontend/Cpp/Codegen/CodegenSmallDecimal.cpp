#include "CodegenEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "PrintEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"
#include "CodegenKindsInternal.h"
#include <cstdlib>

// PrintEmitter 方法定义：寄存器打包十进制直发（emitDecimalPacked/emitI64Decimal；类声明在 PrintEmitter.h；小整数计算段见 CodegenSmallDecimalCalc.cpp）。

// Emitter 方法定义：十进制拆位与定宽打包直发（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        void PrintEmitter::emitDecimalPacked(const std::string& iv, const std::string& wty, const std::string& Lexit, bool withNewline) {
            // 寄存器 SWAR 十进制直发（运行期整数打印唯一形态，全程无循环）：
            // 1) 绝对值仅做两次按 10^8 的 divmod 切块（b0/b1 各 8 位、b2 ≤922），除法全用前端定点魔数乘法
            //    (q=(v*12379400392853802749)>>90、r=v-q*10^8，对全部 uint64 精确)，不落硬件 div；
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
            const auto divmod1e8 = [&](const std::string& x, const std::string& rOut, const std::string& qOut) {
                const std::string x128 = em_.fresh(), mp128 = em_.fresh(), q128 = em_.fresh(), q100 = em_.fresh();
                em_.line(x128 + " = zext i64 " + x + " to i128");
                em_.line(mp128 + " = mul i128 " + x128 + ", 12379400392853802749");
                em_.line(q128 + " = lshr i128 " + mp128 + ", 90");
                em_.line(qOut + " = trunc i128 " + q128 + " to i64");
                em_.line(q100 + " = mul i64 " + qOut + ", 100000000");
                em_.line(rOut + " = sub i64 " + x + ", " + q100);
            };
            divmod1e8(uv, b0, rest);
            divmod1e8(rest, b1, b2v);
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

        void PrintEmitter::emitI64Decimal(const std::string& iv, const std::string& Lexit, bool withNewline) {
            emitDecimalPacked(iv, "i64", Lexit, withNewline);
        }


    }  // namespace detail
}  // namespace rp::cli