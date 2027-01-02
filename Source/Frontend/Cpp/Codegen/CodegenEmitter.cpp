#include "CodegenEmitter.h"

// Emitter 方法定义：发射器基础件（行生成/字面量全局/运行时调用封装）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        std::string Emitter::fresh() { return "%t" + std::to_string(counter++); }

        std::string Emitter::freshLabel() { return "L" + std::to_string(labelCtr++); }

        void Emitter::line(const std::string& s) {
            outTailPos.clear(); outTailStoreLine.clear();  // 尾直写候选随其后任何发射失效（融合发射自身在末行后置位，不受影响）
            // 合并器：任何外部发射行之前先把待落位已知文本整段落位（游标写回至逻辑值），保证时序；
            // 自身落位发射期以 outPosGuard 豁免（flushOutPending 内部调用本函数）
            if (!outPosGuard && (!outPending.empty() || !outPendingUnknown.empty())) flushOutPending();
            // 符号游标逃逸：脏游标遇到会读/写全局游标的外部行（非良性调用/刷出/运行时追加/直写游标）必须先写回——
            // 本行尚未落位、文本位置仍在当前块，写回 store 直接行前追加；直写游标行落位后符号作废。
            // 良性集合同下方静态扫描（@llvm./memcpy 等不触碰输出缓冲）。
            if (!outPosGuard && !outSymGuard && outSymValid && outSymDirty) {
                bool esc = s.find("@rp.rt.outflush") != std::string::npos || s.find("@__rt_") != std::string::npos ||
                           s.find("@.rp.outcur") != std::string::npos;
                const bool escOutcur = s.find("@.rp.outcur") != std::string::npos;
                if (!esc && s.find(" call ") != std::string::npos) {
                    static const char* benign[] = {"@memcpy", "@memmove", "@memset", "@bcmp", "@llvm.",
                                                   "@snprintf", "@strtod", "@strtoll", "@rand", "@pow", "@log", "@free", "@malloc"};
                    bool okCall = false;
                    for (const char* b : benign) if (s.find(b) != std::string::npos) { okCall = true; break; }
                    if (!okCall) esc = true;
                }
                if (esc) {
                    outSymSync();
                    if (escOutcur) outSymInvalidate();
                }
            }
            // 编译期光标跟踪失效扫描：直线段内出现调用用户函数/直写 outcur/不可判定运行时送货调用即失效；
            // outflush 无条件清零、flush_and_append 常量长度可续算。emitOutKnownText 期以 guard 豁免。
            if (outPosStatic && !outPosGuard) {
                if (s.find("@rp.rt.outflush") != std::string::npos) {
                    outPosStaticVal = 0;
                    outPendingStart = 0;
                } else if (s.find("@__rt_flush_and_append") != std::string::npos) {
                    long long v = -1;
                    const size_t pp = s.rfind(", i64 ");
                    if (pp != std::string::npos) {
                        std::string tail = s.substr(pp + 6);
                        const size_t rp = tail.find(')');
                        if (rp != std::string::npos) tail = tail.substr(0, rp);
                        if (!tail.empty() && tail.find_first_not_of("0123456789") == std::string::npos) {
                            try { v = std::stoll(tail); } catch (...) { v = -1; }
                        }
                    }
                    if (v >= 0 && v <= 65536) { outPosStaticVal = v; outPendingStart = v; }
                    else outPosStatic = false;
                } else if (s.find("@.rp.outcur") != std::string::npos) {
                    outPosStatic = false;
                } else if (s.find(" call ") != std::string::npos) {
                    static const char* benign[] = {"@memcpy", "@memmove", "@memset", "@memcmp", "@bcmp", "@llvm.",
                                                   "@snprintf", "@strtod", "@strtoll", "@rand", "@pow", "@log", "@free", "@malloc"};
                    bool okCall = false;
                    for (const char* b : benign) if (s.find(b) != std::string::npos) { okCall = true; break; }
                    if (!okCall) outPosStatic = false;
                }
            }
            const size_t linePos = ir.size();
            ir.append("  ");
            ir.append(s);
            ir.push_back('\n');
            // 块终止行位记账：block() 迟到写回时插回终止行之前（直写 br 行绕过 br() 钩子时）；switch 续行保持首行位
            if (s.rfind("br ", 0) == 0 || s.rfind("ret ", 0) == 0 || s.rfind("unreachable", 0) == 0 || s.rfind("switch ", 0) == 0)
                outSymTermPos = linePos;
            else if (!(outSymTermPos != std::string::npos && (s == "]" || s.rfind("i64 ", 0) == 0)))
                outSymTermPos = std::string::npos;
        }

        void Emitter::block(const std::string& name) {
            if (!outPosGuard && (!outPending.empty() || !outPendingUnknown.empty())) flushOutPending();  // 进块前先落位（控制流的另一侧不认合并器缓冲）
            if (!outSymGuard && !outPosGuard && outSymValid) {
                // 符号游标跨块：仅当本块名在 outSymDom（前驱 br/brIf 登记的支配块）中才保留符号表达式；
                // 其余情形先写回再失效——标签尚未落位，且 br() 钩子通常已在终止行前写回；
                // 直写终止行绕过钩子时脏游标尚存，则插回终止行之前写回（落标签后位置非法）。
                bool dom = false;
                for (const auto& d : outSymDom) if (d == name) { dom = true; break; }
                if (dom) {
                    std::vector<std::string> rest;
                    for (const auto& d : outSymDom) if (d != name) rest.push_back(d);
                    outSymDom.swap(rest);
                } else {
                    if (outSymDirty) {
                        const std::string storeLine = "  store i64 " + outSymCur + ", ptr @.rp.outcur, align 8\n";
                        if (outSymTermPos != std::string::npos && outSymTermPos <= ir.size()) {
                            ir.insert(outSymTermPos, storeLine);
                            outSymTermPos += storeLine.size();
                        } else {
                            ir.append(storeLine);
                        }
                        outSymDirty = false;
                    }
                    outSymInvalidate();
                }
            }
            outPosStatic = false;  // 进控制流块即光标不可知（直线段判定在此终止）
            curBlock = name; ir.append(name); ir.append(":\n");
        }

        bool Emitter::irReplaceFrom(const std::string& from, const std::string& to, size_t pos) {
            if (pos > ir.size()) return false;
            const size_t at = ir.find(from, pos);
            if (at == std::string::npos) return false;
            ir.replace(at, from.size(), to);
            return true;
        }

        void Emitter::br(const std::string& target) {
            // 块终止前符号处理（仍在当前块文本内）：静态精确游标物化为常量形式，脏游标先写回，
            // 再登记本块支配的后继块名——后继 block() 命中登记才可沿用符号表达式（合并块另行失效）。
            if (!outSymGuard && !outPosGuard && outSymValid) {
                if (outPosStatic) { outSymCur = std::to_string(outPosStaticVal); outSymLo = outSymHi = outPosStaticVal; }
                if (outSymDirty) outSymSync();
                outSymDom = {target};
            }
            line("br label %" + target);
        }

        void Emitter::brIf(const std::string& cond, const std::string& t, const std::string& f) {
            if (!outSymGuard && !outPosGuard && outSymValid) {
                if (outPosStatic) { outSymCur = std::to_string(outPosStaticVal); outSymLo = outSymHi = outPosStaticVal; }
                if (outSymDirty) outSymSync();
                outSymDom = {t, f};
            }
            line("br i1 " + cond + ", label %" + t + ", label %" + f);
        }

        std::string Emitter::slotAt(int slot) const {
            if (slot >= 0 && slot < (int)slotPtr.size() && !slotPtr[(size_t)slot].empty())
                return slotPtr[(size_t)slot];
            scrUsed = true;
            return "%scr";
        }

        void Emitter::emitOutFlush() {
            line("call void @rp.rt.outflush()");  // void 调用不得带 SSA 名
        }

        void Emitter::outSymSync() {
            if (outSymValid && outSymDirty) {
                ir.append("  store i64 " + outSymCur + ", ptr @.rp.outcur, align 8\n");
                outSymDirty = false;
            }
        }

        void Emitter::outSymInvalidate() {
            outSymValid = false;
            outSymCur.clear();
            outSymLo = outSymHi = 0;
            outSymDirty = false;
            outSymDom.clear();
        }

        bool Emitter::outSymAcquire(std::string& curExpr, long long& lo, long long& hi) {
            if (!outSymValid) return false;
            if (outPosStatic) {  // 精确模式以静态值为准刷新（合并器待落位字节计入逻辑游标，调用方须先落位再直存）
                curExpr = std::to_string(outPosStaticVal);
                lo = hi = outPosStaticVal;
                return true;
            }
            if (outSymCur.empty()) return false;
            curExpr = outSymCur;
            lo = outSymLo;
            hi = outSymHi;
            return true;
        }

        void Emitter::outSymCommit(const std::string& newCur, long long addLo, long long addHi) {
            if (outPosStatic) { outSymLo = outSymHi = outPosStaticVal; }
            outSymLo += addLo;
            outSymHi += addHi;
            if (outSymLo < 0) outSymLo = 0;
            if (outSymHi > 65536) outSymHi = 65536;
            outSymCur = newCur;
            outSymValid = true;
            outSymDirty = true;
            outPosStatic = false;  // 动态长度送货后精确跟踪终止（区间符号接力）
            outSymDom.clear();
        }

        void Emitter::emitOutAppendI8(const std::string& v8) {
            {   // 符号游标快路：区间证明未满时以符号偏移直存并推进区间（免 load/游标写回/满界判定分支）；
                // 不可证则同步写回并失效回退旧路径（旧路径逐字节不变）
                std::string sc; long long slo = 0, shi = 0;
                if (!outPosGuard && !outSymGuard && outPending.empty() && outPendingUnknown.empty() &&
                    outSymAcquire(sc, slo, shi) && shi + 1 <= 65536) {
                    outSymGuard = true;
                    const std::string slot = fresh();
                    line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + sc);
                    line("store i8 " + v8 + ", ptr " + slot);
                    const std::string nc = fresh();
                    line(nc + " = add nsw i64 " + sc + ", 1");
                    outSymGuard = false;
                    outSymCommit(nc, 1, 1);
                    return;
                }
                if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }
            }
            // 缓冲区与光标为 .bss 静态（Runtime/CodegenRtPrint.cpp）：字节寄存器直存 buf+cursor 槽位，
            // 光标增至 65536（全缓冲满）才调 @rp.rt.outflush 一次 write 写出；换行不触发任何刷新
            const std::string cur = fresh();
            line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string slot = fresh();
            line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + cur);
            line("store i8 " + v8 + ", ptr " + slot);  // 寄存器字节直拷缓冲区槽（无中间格、无二次拷贝）
            const std::string cur1 = fresh();
            line(cur1 + " = add nsw i64 " + cur + ", 1");
            line("store i64 " + cur1 + ", ptr @.rp.outcur, align 8");
            const std::string full = fresh();
            line(full + " = icmp eq i64 " + cur1 + ", 65536");
            const std::string Lf = freshLabel(), Lc = freshLabel();
            brIf(full, Lf, Lc);
            block(Lf);
            emitOutFlush();  // 全缓冲已满：一次 write 发出 65536 字节并清零光标
            br(Lc);
            block(Lc);
        }


        void Emitter::emitOutAppendByte(const std::string& v8) {
            // 单个运行期字节（长度编译期已知为 1）：光标编译期已知时无条件落位并推进（零判定），
            // 不知时一次满界判定（同 emitOutAppendI8）。仅限单字节通道，禁止作已知文本逐字节送货。
            if (outPosStatic) {
                flushOutPending();
                outPosGuard = true;
                if (outPosStaticVal >= 65536) {
                    line("call void @rp.rt.outflush()");
                    outPosStaticVal = 0;
                    outPendingStart = 0;
                }
                const std::string slot = fresh();
                line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + std::to_string(outPosStaticVal));
                line("store i8 " + v8 + ", ptr " + slot);
                ++outPosStaticVal;
                line("store i64 " + std::to_string(outPosStaticVal) + ", ptr @.rp.outcur, align 8");
                outPosGuard = false;
                return;
            }
            emitOutAppendI8(v8);
        }



        Emitter::RepPlan Emitter::analyzeRepeat(long long baseLen, long long staticFactor) const {
            // 指数倍增分析器：总份数 F、基底长 m。直打需 F 次整份拷贝发射；分块倍增需
            // ceil(log2 B)+1 次建块 memcpy + ceil(F/B) 次整块发射 + 余数至多 1 次，发射次数与份数脱钩。
            // 阈值 8：F<8 时直打的拷贝总字节与调用次数都已很小，倍增的前置分支/暂存反而多余；
            // F>=8 起倍增的发射次数至少减半，且 F 越大收益越大（如 m=5,F=1001：1001 次直打 vs 约 12 次）。
            // 块字节上限 8192：暂存块是单个入口提升 alloca，控制在输出缓冲(64KiB)量级以下；
            // m>4096 时两份都放不进块（B<2），倍增建块无从谈起，回落直打。
            RepPlan plan;
            if (baseLen <= 0) return plan;
            long long bc = 1;
            while (bc <= 4096 / baseLen) bc *= 2;  // 最大 2^k 使 bc*baseLen<=8192 且不溢出
            plan.blockCopies = bc;
            plan.blockBytes = bc * baseLen;
            if (bc < 2) return plan;
            if (staticFactor >= 0 && staticFactor < plan.minFactor) return plan;  // 静态已知小份数直打
            plan.mode = RepPlan::Mode::Chunked;  // 运行期未知：发射 >=minFactor 比较，小份数回落直打循环
            return plan;
        }

        void Emitter::emitOutBytes(const std::string& ptrVal, const std::string& lenVal) {
            {   // 符号游标快路：常量长度且区间证明容纳时 memcpy 直落符号偏移（免 load/判定/慢路分支）；
                // 动态长度/不可证则同步写回失效回退旧路径（旧路径逐字节不变）
                long long clen = -1;
                if (!lenVal.empty() && lenVal.find_first_not_of("0123456789") == std::string::npos) {
                    try { clen = std::stoll(lenVal); } catch (...) { clen = -1; }
                }
                std::string sc; long long slo = 0, shi = 0;
                if (clen >= 0 && !outPosGuard && !outSymGuard && outPending.empty() && outPendingUnknown.empty() &&
                    outSymAcquire(sc, slo, shi) && shi + clen <= 65536) {
                    outSymGuard = true;
                    const std::string dst = fresh();
                    line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + sc);
                    line(fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + ptrVal + ", i64 " + lenVal + ")");
                    std::string nc = sc;
                    if (clen > 0) { nc = fresh(); line(nc + " = add nsw i64 " + sc + ", " + lenVal); }
                    outSymGuard = false;
                    outSymCommit(nc, clen, clen);
                    return;
                }
                if (!outPosGuard && !outSymGuard) { outSymSync(); outSymInvalidate(); }
            }
            // 冷热分离：调用点仅内联快路径——检查 pos+len<=65536，满足时寄存器 memcpy 直入 buf+pos
            // 并推进光标（分支权重 !9101 标记快路径 likely）；不满足（缓冲溢出/超长）全部转冷慢路径
            // 运行时函数：常量短串(<=4096)走 @__rt_flush_and_append，动态长度与超长走 @__rt_write_slow
            // （cold noinline；iovec alloca 只在其 entry 块）——调用点零 alloca，rpInit 栈帧严格 0B
            const std::string cur = fresh();
            line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string sum = fresh();
            line(sum + " = add nsw i64 " + cur + ", " + lenVal);
            const std::string fits = fresh();
            line(fits + " = icmp ule i64 " + sum + ", 65536");
            bool shortConst = false;
            if (!lenVal.empty() && lenVal.find_first_not_of("0123456789") == std::string::npos) {
                try { shortConst = std::stoll(lenVal) <= 4096; } catch (...) { shortConst = false; }
            }
            const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ldone = freshLabel();
            line("br i1 " + fits + ", label %" + Lfast + ", label %" + Lslow + ", !prof !9101");
            block(Lfast);
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + cur);
            line(fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + ptrVal + ", i64 " + lenVal + ")");
            const std::string cur3 = fresh();
            line(cur3 + " = add nsw i64 " + cur + ", " + lenVal);
            line("store i64 " + cur3 + ", ptr @.rp.outcur, align 8");
            br(Ldone);
            block(Lslow);
            if (shortConst)
                line("call void @__rt_flush_and_append(ptr " + ptrVal + ", i64 " + lenVal + ")");
            else
                line("call void @__rt_write_slow(ptr " + ptrVal + ", i64 " + lenVal + ")");
            br(Ldone);
            block(Ldone);
        }


        bool Emitter::emitOutKnownText(const std::string& text) {
            // 编译期已知文本入合并器：只入队不发射（游标逻辑值随入队推进），连续已知输出在编译器内存中
            // 拼成整块，待落位时按 8 字节整字切分一次写出、游标只写回末值——消除逐句小粒度存储与
            // 中间游标冗余写入（3→5→7→…），也不再依赖后端 DSE 猜测中间写已死。任何外部发射行/
            // 控制块在 line()/block() 入口先行落位（见 flushOutPending），时序不变。65536 边界在
            // 入队时编译期切段：填满段立即落位并插入 outflush。光标未知返回 false 走整段判定路径。
            // 不变量：outPosStaticVal == outPendingStart + outPending.size()（逻辑游标含待落位字节）。
            if (!outPosStatic || text.empty() || outPosStaticVal < 0 || outPosStaticVal > 65536) return false;
            outPosGuard = true;
            outPending += text;
            outPosStaticVal += (long long)text.size();
            while ((long long)outPending.size() > 65536 - outPendingStart) {
                const long long take = 65536 - outPendingStart;
                emitOutPendingStores(take);
                line("store i64 65536, ptr @.rp.outcur, align 8");
                line("call void @rp.rt.outflush()");
                outPendingStart = 0;
                outPosStaticVal -= 65536;
            }
            outPosGuard = false;
            return true;
        }

        void Emitter::emitOutPendingStores(long long take) {
            // 合并器落位发射（guard 期内调用）：待落位文本前 take 字节在编译期打包立即数直接写入
            // 已知缓冲偏移（如 "10\n" → store i32 667697），满 8 字节整字切分；尾段宽一位整字存储
            //（越界零字节落游标外）或恰贴 65536 时按精确宽度。每条 store 显式标注 align：由已知偏移
            // 的最大公约对齐（不超过类型宽度）计算——省略 align 时 LLVM 按类型 ABI 对齐假设，
            // 在非对齐偏移（如 11）上写 i64 会误报对齐、严格架构上触发 SIGBUS，故必须显式。
            // 调用方须持 outPosGuard（自身发射不触发 line() 落位递归）。
            long long done = 0;
            const long long segEnd = outPendingStart + take;
            while (done < take) {
                const long long rem = take - done;
                int width = 1;
                long long adv = 1;
                if (rem >= 8) { width = 8; adv = 8; }
                else {
                    const int needW = rem >= 5 ? 8 : (rem >= 3 ? 4 : 0);
                    if (needW && segEnd + (needW - rem) <= 65536) { width = needW; adv = rem; }
                    else if (rem >= 4) { width = 4; adv = 4; }
                    else if (rem >= 2) { width = 2; adv = 2; }
                }
                unsigned long long pack = 0;
                for (long long bi = 0; bi < adv; ++bi)
                    pack |= (unsigned long long)(unsigned char)outPending[(size_t)done + (size_t)bi] << (8 * bi);
                long long sv = 0;
                if (width == 8) sv = (long long)pack;
                else if (width == 4) sv = (long long)(int)(unsigned int)pack;
                else if (width == 2) sv = (long long)(short)(unsigned short)pack;
                else sv = (long long)(signed char)(unsigned char)pack;
                const long long offset = outPendingStart + done;
                int al = width;
                while (al > 1 && offset % al != 0) al /= 2;
                const std::string dst = fresh();
                line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + std::to_string(offset));
                line("store i" + std::to_string(width * 8) + " " + std::to_string(sv) + ", ptr " + dst + ", align " + std::to_string(al));
                done += adv;
            }
            outPending.erase(0, (size_t)take);
            outPendingStart += take;
        }

        void Emitter::emitOutImmStores(const std::string& bytes, const std::string& baseExpr, const std::string& bufPtr, const std::string& bufTy, long long slackAfter) {
            // 已知字节整字立即数写入 bufPtr[baseExpr..]：满 16B 用 store i128，次之 i64 + 精确尾宽（i32/i16/i8）；
            // 尾巴 3B/5..7B/9..15B 时若 slackAfter（调用方按最坏块尾偏移证明的缓冲余量）够放过冲字节，
            // 分别用一条 i32/i64/i128 过冲写合并（尾字节填 0，落安全余量内、后被真实数据覆盖或从未读出）。baseExpr 为运行期偏移 SSA 名或
            // 常量文本；运行期偏移一律 align 1（不可假设对齐）
            const auto u128dec = [](unsigned __int128 v) -> std::string {
                if (v == 0) return "0";
                std::string s;
                while (v > 0) { s.push_back(char('0' + (int)(v % 10))); v /= 10; }
                return std::string(s.rbegin(), s.rend());
            };
            const auto i128Str = [&](unsigned __int128 v) -> std::string {
                if (v < ((unsigned __int128)1 << 127)) return u128dec(v);
                return "-" + u128dec((unsigned __int128)0 - v);  // 2^128 - v（v≥2^127 时非零）
            };
            std::string dstBase;
            size_t off = 0;
            while (off < bytes.size()) {
                const size_t rem = bytes.size() - off;
                int width;
                if (rem >= 16) width = 16;
                else if (rem > 8 && slackAfter >= (long long)(16 - rem)) width = 16;
                else if (rem >= 8) width = 8;
                else if (rem >= 5 && slackAfter >= (long long)(8 - rem)) width = 8;  // 5..7B 尾巴一条 i64 过冲合并
                else if (rem >= 4) width = 4;
                else if (rem == 3 && slackAfter >= 1) width = 4;                     // 3B 尾巴一条 i32 过冲合并
                else if (rem >= 2) width = 2;
                else width = 1;
                const size_t nb = rem < (size_t)width ? rem : (size_t)width;
                std::string valStr;
                if (width == 16) {
                    unsigned __int128 pack = 0;
                    for (size_t bi = 0; bi < nb; ++bi)
                        pack |= (unsigned __int128)(unsigned char)bytes[off + bi] << (8 * bi);
                    valStr = i128Str(pack);
                } else {
                    unsigned long long pack = 0;
                    for (size_t bi = 0; bi < nb; ++bi)
                        pack |= (unsigned long long)(unsigned char)bytes[off + bi] << (8 * bi);
                    long long sv = 0;
                    if (width == 8) sv = (long long)pack;
                    else if (width == 4) sv = (long long)(int)(unsigned int)pack;
                    else if (width == 2) sv = (long long)(short)(unsigned short)pack;
                    else sv = (long long)(signed char)(unsigned char)pack;
                    valStr = std::to_string(sv);
                }
                const std::string dst = fresh();
                if (off == 0) {
                    line(dst + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 " + baseExpr);
                    dstBase = dst;
                } else {
                    line(dst + " = getelementptr inbounds i8, ptr " + dstBase + ", i64 " + std::to_string(off));
                }
                line("store i" + std::to_string(width * 8) + " " + valStr + ", ptr " + dst + ", align 1");
                off += (size_t)width;
            }
        }

        void Emitter::emitDirectWrite(const std::string& bufPtr, const std::string& bufTy, const std::string& lenExpr) {
            // 缓冲整段一次直写：与 flushOutPending 直写段同口径（x86_64-linux 内联 syscall，否则 @write 调用；丢弃返回值）
            const std::string gp = fresh();
            line(gp + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 0");
            if (outSyscallInline) {
                line(fresh() + " = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 1, ptr " + gp + ", i64 " + lenExpr + ")");
            } else {
                line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " + lenExpr + ")");
            }
        }

        void Emitter::flushOutPending(bool directFinal) {
            // 符号游标入口处理：动态脏游标先写回再失效（本函数落位段直读/直写全局游标）；
            // 静态精确模式符号由 outPosStaticVal 刷新决定、落位自写全局，保持不动。
            if (!outPosGuard && !outPosStatic) { outSymSync(); outSymInvalidate(); }
            // 合并器落位：缓冲既有内容时序在前。directFinal 仅 rpInit 收尾确定点使用（调用点已保证
            // 其后即程序结束冲刷）：先冲出缓冲既有字节，再把待落位文本作为池常量整段（按 65536 分片）
            // 直接 write(1, ptr, len)，跳过向 @.rp.outbuf 搬运与游标状态维护——与 C++ puts 同形；
            // 其余落位走缓冲立即数存储、整段末尾写回一次游标（边界段除外，物理满格必须先写回再冲刷）。
            // 光标未知段先行落位：与静态段不变式互斥（转静态必经 outflush 行且 line() 入口先落位），
            // directFinal 直写前先以缓冲追加落位，其后既有 outflush 前置保证时序
            if (!outPendingUnknown.empty()) {
                outPosGuard = true;
                const std::string textU = outPendingUnknown;
                outPendingUnknown.clear();
                if (textU.size() <= 65536) {
                    // 已知文本立即数直写落位：一次容量判定（精确宽度存储不越界），快路整字立即数入缓冲；
                    // 慢路先 outflush 再在空缓冲同法直存（文本长恒 <=65536 可容纳）——消 .rodata 池访存与 memcpy
                    const std::string cur = fresh(), sum = fresh(), fits = fresh();
                    line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    line(sum + " = add nsw i64 " + cur + ", " + std::to_string(textU.size()));
                    line(fits + " = icmp ule i64 " + sum + ", 65536");
                    const std::string Lf = freshLabel(), Ls = freshLabel(), Ld = freshLabel();
                    line("br i1 " + fits + ", label %" + Lf + ", label %" + Ls + ", !prof !9101");
                    block(Lf);
                    emitOutImmStores(textU, cur);
                    line("store i64 " + sum + ", ptr @.rp.outcur, align 8");
                    br(Ld);
                    block(Ls);
                    line("call void @rp.rt.outflush()");
                    emitOutImmStores(textU, "0", "@.rp.outbuf", "[65536 x i8]", 65536 - (long long)textU.size());  // 空缓冲基址 0：块尾余量编译期已知
                    line("store i64 " + std::to_string(textU.size()) + ", ptr @.rp.outcur, align 8");
                    br(Ld);
                    block(Ld);
                } else {
                    const std::string symU = litSymFor(fileId, 't', 0, textU, false);
                    const std::string gpU = fresh();
                    line(gpU + " = getelementptr inbounds [" + std::to_string(textU.size()) + " x i8], ptr @" + symU + ", i64 0, i64 0");
                    emitOutBytes(gpU, std::to_string(textU.size()));
                }
                outPosGuard = false;
                if (outPending.empty()) return;
            }
            if (outPending.empty()) return;
            outPosGuard = true;
            if (directFinal) {
                if (outPendingStart > 0) line("call void @rp.rt.outflush()");  // 物理游标此刻恰为 outPendingStart
                const std::string sym = litSymFor(fileId, 't', 0, outPending, false);
                size_t off = 0;
                while (off < outPending.size()) {
                    const size_t remain = outPending.size() - off;
                    const size_t take = remain > 65536 ? 65536 : remain;
                    const std::string gp = fresh();
                    line(gp + " = getelementptr inbounds [" + std::to_string(outPending.size()) + " x i8], ptr @" + sym + ", i64 0, i64 " + std::to_string(off));
                    if (outSyscallInline) {
                        // 内联 syscall 直写（SYS_write=1）：rax=1、rdi=fd=1、rsi=buf、rdx=len；
                        // 号与返回值同在 rax：={rax} 显式绑定（"=r,0" 的 tied 寄存器由分配器自由选，
                        // 极端压力下可能错选致号进错寄存器）；"0" 绑首入参到 rax；syscall 破坏
                        // rcx/r11 声明 clobber；~{memory} 明示内核读 buf 指向内存（LLVM 默认已保守
                        // 假设 asm -touch 全部内存，但显式声明防默认变化、防 DSE 误删上游写入）。
                        // 省 PLT/GOT 跳转与首次延迟绑定；与 libc write 同语义（本路径丢弃返回值）。
                        // 门控外目标（macOS/Windows/ARM…）仍走 @write，保可移植性。
                        line(fresh() + " = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 1, ptr " + gp + ", i64 " + std::to_string(take) + ")");
                    } else {
                        line(fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " + std::to_string(take) + ")");
                    }
                    off += take;
                }
                outPending.clear();
                outPosStaticVal = outPendingStart;
                outPosGuard = false;
                return;
            }
            while (!outPending.empty()) {
                if (outPendingStart >= 65536) {
                    line("store i64 65536, ptr @.rp.outcur, align 8");
                    line("call void @rp.rt.outflush()");
                    outPendingStart = 0;
                    outPosStaticVal -= 65536;
                    continue;
                }
                const long long space = 65536 - outPendingStart;
                const long long take = (long long)outPending.size() < space ? (long long)outPending.size() : space;
                emitOutPendingStores(take);
                line("store i64 " + std::to_string(outPendingStart) + ", ptr @.rp.outcur, align 8");
                if (!outPending.empty()) {
                    line("call void @rp.rt.outflush()");
                    outPendingStart = 0;
                    outPosStaticVal -= 65536;
                }
            }
            outPosGuard = false;
        }

        void Emitter::emitOutTextChunk(const std::string& text) {
            // 已知文本整段送货的统一入口：光标编译期已知直发（emitOutKnownText），
            // 不知则入未知队列与相邻已知文本块合并、落位时整段一次池追加——
            // 任何路径禁止再对已知文本逐字节 emitOutAppendI8。
            // 落位触发与静态段同口径（line()/block() 入口先行落位），时序不变。
            if (text.empty()) return;
            if (emitOutKnownText(text)) return;
            {   // 符号区间快路：光标动态但区间证明容纳、无合并器待落文本时立即数整字直存符号偏移
                // （过冲余量按区间上界证明：块尾最坏偏移 hi+len，余量 65536-(hi+len)>=0）
                std::string sc; long long slo = 0, shi = 0;
                if (!outPosGuard && !outSymGuard && outPending.empty() && outPendingUnknown.empty() &&
                    outSymAcquire(sc, slo, shi) && shi + (long long)text.size() <= 65536) {
                    outSymGuard = true;
                    emitOutImmStores(text, sc, "@.rp.outbuf", "[65536 x i8]", 65536 - (shi + (long long)text.size()));
                    const std::string nc = fresh();
                    line(nc + " = add nsw i64 " + sc + ", " + std::to_string(text.size()));
                    outSymGuard = false;
                    outSymCommit(nc, (long long)text.size(), (long long)text.size());
                    return;
                }
            }
            outPendingUnknown += text;
        }

        void Emitter::dceDeadStrInserts() {
            // 死字面量聚合消除：`%tN = insertvalue %rp.Str zeroinitializer, ptr ..., 0` 若无后续使用命中本定义，整行删除
            //（已知文本 print 直发后赋值点聚合值无人读取的形态；其字面量池随后由 pruneDeadLitPools 按引用回收，
            // %rp.Str 类型行在全体无引用时由 rtPrune 修剪）。SSA 名计数器按阶段重置、同名可在函数内复用，
            // LLVM 解析绑定即「最近定义」顺序语义——故按行顺序 def-use 标记（使用命中最近的前序定义），
            // phi 操作数名整段豁免（回边前向引用不归属顺序标记），形状逐字锚定，宁漏删勿误删。
            std::vector<size_t> cuts;
            cuts.push_back(0);
            for (size_t p = 0; p + 7 <= ir.size(); ++p)
                if ((p == 0 || ir[p - 1] == '\n') && ir.compare(p, 7, "define ") == 0) cuts.push_back(p);
            cuts.push_back(ir.size());
            std::string out;
            out.reserve(ir.size());
            const std::string shapeMid = " = insertvalue %rp.Str zeroinitializer, ptr ";
            for (size_t ci = 0; ci + 1 < cuts.size(); ++ci) {
                const size_t segB = cuts[ci], segE = cuts[ci + 1];
                std::vector<std::pair<size_t, size_t>> lines;  // [begin,end) 不含换行
                for (size_t p = segB; p < segE;) {
                    size_t nl = ir.find('\n', p);
                    if (nl == std::string::npos || nl > segE) nl = segE;
                    lines.emplace_back(p, nl);
                    p = nl + 1;
                }
                std::vector<char> live(lines.size(), 0);
                std::unordered_map<std::string, int> lastDef;
                std::unordered_set<std::string> phiNames;
                const auto nameAt = [&](size_t pos, size_t e2) -> std::string {
                    size_t q = pos + 2;
                    while (q < e2 && ir[q] >= '0' && ir[q] <= '9') ++q;
                    return (q > pos + 2) ? ir.substr(pos, q - pos) : std::string();
                };
                for (size_t li = 0; li < lines.size(); ++li) {
                    const size_t lb = lines[li].first, le = lines[li].second;
                    std::string defName;
                    size_t defPos = std::string::npos;
                    if (le - lb > 3 && ir[lb] == ' ' && ir[lb + 1] == ' ' && ir[lb + 2] == '%') {
                        const std::string nm = nameAt(lb + 2, le);
                        if (!nm.empty() && le - (lb + 2) - nm.size() >= 3 &&
                            ir.compare(lb + 2 + nm.size(), 3, " = ") == 0) {
                            defName = nm;
                            defPos = lb + 2;
                        }
                    }
                    const bool isPhi = ir.find(" = phi ", lb) < le;
                    for (size_t p = lb; p < le; ++p) {
                        if (ir[p] != '%' || p + 1 >= le || ir[p + 1] != 't') continue;
                        if (p == defPos) continue;  // 定义名本身非使用
                        const std::string tok = nameAt(p, le);
                        if (tok.empty()) continue;
                        if (isPhi) phiNames.insert(tok);
                        else {
                            const auto it = lastDef.find(tok);
                            if (it != lastDef.end()) live[(size_t)it->second] = 1;
                        }
                        p += tok.size() - 1;
                    }
                    if (!defName.empty()) lastDef[defName] = (int)li;
                }
                for (size_t li = 0; li < lines.size(); ++li) {
                    const size_t lb = lines[li].first, le = lines[li].second;
                    bool dead = false;
                    if (!live[li] && le - lb > 12 && ir[lb] == ' ' && ir[lb + 1] == ' ' && ir[lb + 2] == '%') {
                        const std::string nm = nameAt(lb + 2, le);
                        const size_t q = lb + 2 + nm.size();
                        if (!nm.empty() && !phiNames.count(nm) &&
                            le - q >= shapeMid.size() && ir.compare(q, shapeMid.size(), shapeMid) == 0 &&
                            ir.compare(le - 3, 3, ", 0") == 0)
                            dead = true;
                    }
                    if (!dead) {
                        out.append(ir, lb, le - lb);
                        if (le < segE) out.push_back('\n');
                    }
                }
            }
            ir.swap(out);
        }

        void Emitter::finishScr() {
            // 本函数全部 alloca 统一提升到入口块：循环体/分支内 alloca 每执行一次新占一份栈空间、返回前不释放
            // （例19 调用实参临时格 200 万轮压栈段错误），提升后临时格复用、原执行点的 store 不动
            {
                const std::string rest = ir.substr(scrPos);
                std::string kept;
                std::string hoisted;
                size_t p = 0;
                while (p < rest.size()) {
                    size_t nl = rest.find('\n', p);
                    const size_t eol = nl == std::string::npos ? rest.size() : nl + 1;
                    const std::string_view line(rest.data() + p, eol - p);
                    if (line.size() > 3 && line[0] == ' ' && line[1] == ' ' && line[2] == '%' &&
                        line.find(" = alloca ") != std::string_view::npos)
                        hoisted.append(line);
                    else
                        kept.append(line);
                    p = eol;
                }
                if (!hoisted.empty()) ir = ir.substr(0, scrPos) + hoisted + kept;
            }
            if (!scrUsed) return;
            scrUsed = false;
            dynGone<void>("finishScr-scr-slot");  // 极严重(已删路径): 共享临时槽原为通用值盒形态, 已删, 命中即崩溃
        }
        std::string Emitter::litSymFor(int file, char tagLetter, int idx, const std::string& text, bool isBytes) {
            // 字面量池按内容去重：同文本/同形态只存一份全局（tag/编号只是命名来路）
            const std::string key = std::to_string(file) + ":" + text;  // 同文本只存一份，不分 string/bytes 视图
            const auto dit = litByText.find(key);
            if (dit != litByText.end()) return dit->second;
            (void)tagLetter; (void)idx;  // 符号按文本确定性命名（与分类器自由函数同公式），tag/idx 仅来路
            const std::string sym = litPooledSymbol(file, text, isBytes);
            if (declaredSyms.insert(sym).second) {
                if (termPoolSyms.count(sym)) termGone("termadd:pool-emit-litSymFor");
                pending += "@" + sym + " = private unnamed_addr constant " +
                           (termPoolSyms.count(sym) ? llvmBytesConstantTerm(text) : llvmBytesConstant(text)) + "\n";  // 共享池只读入 .rodata + unnamed_addr 可合并去重（string/bytes 同口径）；写穿池的下标写形状走既有桩拒/崩溃，不另设保护
            }
            litByText[key] = sym;
            litPoolText[sym] = text;  // 池符号→文本注册（StrCompare 指针比较门禁验单射用）
            return sym;
        }

        std::string Emitter::litSymPrivateFor(int file, int idx, const std::string& text, bool isBytes) {
            // address 绑定的字面量判不可合并时的一份私有副本：符号按目标表达式唯一（同表达式复用同一副本）
            const std::string key = std::to_string(file) + "#" + std::to_string(idx) + (isBytes ? ":b:" : ":s:") + text;
            const auto dit = litPrivByKey.find(key);
            if (dit != litPrivByKey.end()) return dit->second;
            const std::string sym = litPrivateSymbol(file, idx);
            if (declaredSyms.insert(sym).second) {
                pending += "@" + sym + (isBytes ? " = private global " : " = private global ") +
                           llvmBytesConstant(text) + "\n";
            }
            litPrivByKey[key] = sym;
            return sym;
        }

        std::string Emitter::litSymForEncoded(int file, const std::string& encName) {
            // 编码：LITM<b|s><文本>（共享池）/ LITP<目标表达式下标><b|s><文本>（私有副本）
            if (encName.rfind("LITP", 0) == 0) {
                size_t i = 4;
                long long idx = 0;
                bool any = false;
                while (i < encName.size() && encName[i] >= '0' && encName[i] <= '9') { idx = idx * 10 + (encName[i] - '0'); ++i; any = true; }
                if (any && i < encName.size() && (encName[i] == 'B' || encName[i] == 'S'))
                    return litSymPrivateFor(file, (int)idx, encName.substr(i + 1), encName[i] == 'B');
                return {};
            }
            if (encName.rfind("LITM", 0) == 0 && encName.size() >= 5 && (encName[4] == 'B' || encName[4] == 'S'))
                return litSymFor(file, 'e', 0, encName.substr(5), encName[4] == 'B');
            return {};
        }

        // 格全局的定义（owned）必须带 dso_local（与 clang 定义全局一致）：后端是 PIC 模型，
        // 无此属性时格被当作可插入（interposable），每次访问都要先 lea 物化地址进寄存器再解引用
        // （-O0 下 var_div_loop 每轮 14 条 lea，除数 idivq (%rsi) 还要等指针算好）；
        // dso_local 保证本 DSO 内不可插入，代码生成可折叠为 RIP 直接寻址（idivq mem(%rip)）。
        // 外部声明（owned=false，定义在别处）不加：彼时经 GOT 取址，与 clang 外部引用一致。
        void Emitter::ensureCell(const std::string& sym, bool owned, bool guard) {
            if (sym.empty() || !declaredSyms.insert(sym).second) return;
            if (guard) {
                pending += "@" + sym + (owned ? " = dso_local global i8 0, align 1\n" : " = external global i8\n");
                return;
            }
            computeKinds();
            const std::string skey211 = stripCopySuffix(sym);
            // 编译期常量格/SSA直传/寄存器tag零存储：不建格——环携带直传格例外：环头擦直传条目后条件与首读重装载读的就是这张格，必须建（性能纪律下界）
            if (!fwdLoopWrittenKeys.count(skey211) &&
                (constCellBySym.count(skey211) || ssaForwardKeys.count(skey211) || regTagKeys.count(skey211))) return;
            CellInfo info;
            const auto cit = cellInfoBySym.find(stripCopySuffix(sym));
            if (cit != cellInfoBySym.end()) info = cit->second;
            if (info.native()) {
                const std::string ty = tyForInfo(info);
                int align = 8;
                if (info.kind == CellKind::Bool || info.kind == CellKind::None) align = 1;
                else if (info.kind == CellKind::I32 || info.kind == CellKind::F32) align = 4;
                else if (info.kind == CellKind::I64 || info.kind == CellKind::F64) align = 8;
                if (owned && info.kind == CellKind::UnionCompact) unionFreshZero.insert("@" + sym);  // 新建零初始化紧凑格：tag 0 即 none
                if (owned)
                    pending += "@" + sym + " = dso_local global " + ty + " " + zeroTextForInfo(info) +
                               ", align " + std::to_string(align) + "\n";
                else
                    pending += "@" + sym + " = external global " + ty + "\n";
            } else
                // 显式 align 8 与 C++ 静态存储标量对齐一致（通用值盒 最宽字段 8 字节）；不写时后端按大小默认给 16。
                dynGone<void>("dyn-cell-global");  // 极严重(已删路径): 动态格全局原用通用值盒形态, 已删, 命中即崩溃
        }

        std::string Emitter::cellSymOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                                       const std::string& name, int encFunc) {
            if (kind == VarBinding::LiteralGlobal) return litSymForEncoded(cfile, name);
            return cellSymbol(kind, scope, cfile, cblock, name, fileId, encFunc);
        }

        std::string Emitter::cellOf(VarBinding kind, const std::string& scope, int cfile, int cblock, const std::string& name, int encFunc) {
            if (kind == VarBinding::LiteralGlobal) return "@" + cellSymOf(kind, scope, cfile, cblock, name, encFunc);
            if (kind == VarBinding::PrivateGlobal) {
                const auto pit = privPtrByBase.find(privateCellSymbol(fileId, encFunc, name));
                if (pit != privPtrByBase.end()) return pit->second;
            }
            const std::string sym = "@" + cellSymOf(kind, scope, cfile, cblock, name, encFunc);
            const bool owned = cfile < 0 || cfile == fileId;
            ensureCell(sym.substr(1), owned);
            return sym;
        }

        int Emitter::filePathsSize() const { return (int)sys->filePaths().size(); }

    }  // namespace detail
}  // namespace rp::cli

