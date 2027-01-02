// Emitter 方法定义：输出子系统（符号游标 outSym*、合并器落位 flushOutPending、
// emitOut* 送货族与 analyzeRepeat；原在 CodegenEmitter.cpp，类声明在 CodegenEmitter.h）。
#include "CodegenEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"

namespace rp::cli {
    namespace detail {

        void OutEmitter::emitOutFlush() {
            em_.line("call void @rp.rt.outflush()");  // void 调用不得带 SSA 名
        }

        void OutEmitter::outSymSync() {
            if (em_.outSymValid && em_.outSymDirty) {
                em_.ir.append("  store i64 " + em_.outSymCur + ", ptr @.rp.outcur, align 8\n");
                em_.outSymDirty = false;
            }
        }

        void EmitterOut::outSymInvalidate() {
            outSymValid = false;
            outSymCur.clear();
            outSymLo = outSymHi = 0;
            outSymDirty = false;
            outSymDom.clear();
        }

        bool EmitterOut::outSymAcquire(std::string& curExpr, long long& lo, long long& hi) {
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

        void EmitterOut::outSymCommit(const std::string& newCur, long long addLo, long long addHi) {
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

        void OutEmitter::emitOutAppendI8(const std::string& v8) {
            {   // 符号游标快路：区间证明未满时以符号偏移直存并推进区间（免 load/游标写回/满界判定分支）；
                // 不可证则同步写回并失效回退旧路径（旧路径逐字节不变）
                std::string sc; long long slo = 0, shi = 0;
                if (!em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + 1 <= 65536) {
                    em_.outSymGuard = true;
                    const std::string slot = em_.fresh();
                    em_.line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + sc);
                    em_.line("store i8 " + v8 + ", ptr " + slot);
                    const std::string nc = em_.fresh();
                    em_.line(nc + " = add nsw i64 " + sc + ", 1");
                    em_.outSymGuard = false;
                    em_.outSymCommit(nc, 1, 1);
                    return;
                }
                if (!em_.outPosGuard && !em_.outSymGuard) { outSymSync(); em_.outSymInvalidate(); }
            }
            // 缓冲区与光标为 .bss 静态（Runtime/CodegenRtPrint.cpp）：字节寄存器直存 buf+cursor 槽位，
            // 光标增至 65536（全缓冲满）才调 @rp.rt.outflush 一次 write 写出；换行不触发任何刷新
            const std::string cur = em_.fresh();
            em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string slot = em_.fresh();
            em_.line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + cur);
            em_.line("store i8 " + v8 + ", ptr " + slot);  // 寄存器字节直拷缓冲区槽（无中间格、无二次拷贝）
            const std::string cur1 = em_.fresh();
            em_.line(cur1 + " = add nsw i64 " + cur + ", 1");
            em_.line("store i64 " + cur1 + ", ptr @.rp.outcur, align 8");
            const std::string full = em_.fresh();
            em_.line(full + " = icmp eq i64 " + cur1 + ", 65536");
            const std::string Lf = em_.freshLabel(), Lc = em_.freshLabel();
            em_.brIf(full, Lf, Lc);
            em_.block(Lf);
            emitOutFlush();  // 全缓冲已满：一次 write 发出 65536 字节并清零光标
            em_.br(Lc);
            em_.block(Lc);
        }


        void OutEmitter::emitOutAppendByte(const std::string& v8) {
            // 单个运行期字节（长度编译期已知为 1）：光标编译期已知时无条件落位并推进（零判定），
            // 不知时一次满界判定（同 emitOutAppendI8）。仅限单字节通道，禁止作已知文本逐字节送货。
            if (em_.outPosStatic) {
                flushOutPending();
                em_.outPosGuard = true;
                if (em_.outPosStaticVal >= 65536) {
                    em_.line("call void @rp.rt.outflush()");
                    em_.outPosStaticVal = 0;
                    em_.outPendingStart = 0;
                }
                const std::string slot = em_.fresh();
                em_.line(slot + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + std::to_string(em_.outPosStaticVal));
                em_.line("store i8 " + v8 + ", ptr " + slot);
                ++em_.outPosStaticVal;
                em_.line("store i64 " + std::to_string(em_.outPosStaticVal) + ", ptr @.rp.outcur, align 8");
                em_.outPosGuard = false;
                return;
            }
            emitOutAppendI8(v8);
        }



        RepPlan OutEmitter::analyzeRepeat(long long baseLen, long long staticFactor) const {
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

        void OutEmitter::emitOutBytes(const std::string& ptrVal, const std::string& lenVal) {
            {   // 符号游标快路：常量长度且区间证明容纳时 memcpy 直落符号偏移（免 load/判定/慢路分支）；
                // 动态长度/不可证则同步写回失效回退旧路径（旧路径逐字节不变）
                long long clen = -1;
                if (!lenVal.empty() && lenVal.find_first_not_of("0123456789") == std::string::npos) {
                    try { clen = std::stoll(lenVal); } catch (...) { clen = -1; }
                }
                std::string sc; long long slo = 0, shi = 0;
                if (clen >= 0 && !em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + clen <= 65536) {
                    em_.outSymGuard = true;
                    const std::string dst = em_.fresh();
                    em_.line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + sc);
                    em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + ptrVal + ", i64 " + lenVal + ")");
                    std::string nc = sc;
                    if (clen > 0) { nc = em_.fresh(); em_.line(nc + " = add nsw i64 " + sc + ", " + lenVal); }
                    em_.outSymGuard = false;
                    em_.outSymCommit(nc, clen, clen);
                    return;
                }
                if (!em_.outPosGuard && !em_.outSymGuard) { outSymSync(); em_.outSymInvalidate(); }
            }
            // 冷热分离：调用点仅内联快路径——检查 pos+len<=65536，满足时寄存器 memcpy 直入 buf+pos
            // 并推进光标（分支权重 !9101 标记快路径 likely）；不满足（缓冲溢出/超长）全部转冷慢路径
            // 运行时函数：常量短串(<=4096)走 @__rt_flush_and_append，动态长度与超长走 @__rt_write_slow
            // （cold noinline；iovec alloca 只在其 entry 块）——调用点零 alloca，rpInit 栈帧严格 0B
            const std::string cur = em_.fresh();
            em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string sum = em_.fresh();
            em_.line(sum + " = add nsw i64 " + cur + ", " + lenVal);
            const std::string fits = em_.fresh();
            em_.line(fits + " = icmp ule i64 " + sum + ", 65536");
            bool shortConst = false;
            if (!lenVal.empty() && lenVal.find_first_not_of("0123456789") == std::string::npos) {
                try { shortConst = std::stoll(lenVal) <= 4096; } catch (...) { shortConst = false; }
            }
            const std::string Lfast = em_.freshLabel(), Lslow = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.line("br i1 " + fits + ", label %" + Lfast + ", label %" + Lslow + ", !prof !9101");
            em_.block(Lfast);
            const std::string dst = em_.fresh();
            em_.line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + cur);
            em_.line(em_.fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + ptrVal + ", i64 " + lenVal + ")");
            const std::string cur3 = em_.fresh();
            em_.line(cur3 + " = add nsw i64 " + cur + ", " + lenVal);
            em_.line("store i64 " + cur3 + ", ptr @.rp.outcur, align 8");
            em_.br(Ldone);
            em_.block(Lslow);
            if (shortConst)
                em_.line("call void @__rt_flush_and_append(ptr " + ptrVal + ", i64 " + lenVal + ")");
            else
                em_.line("call void @__rt_write_slow(ptr " + ptrVal + ", i64 " + lenVal + ")");
            em_.br(Ldone);
            em_.block(Ldone);
        }


        bool OutEmitter::emitOutKnownText(const std::string& text) {
            // 编译期已知文本入合并器：只入队不发射（游标逻辑值随入队推进），连续已知输出在编译器内存中
            // 拼成整块，待落位时按 8 字节整字切分一次写出、游标只写回末值——消除逐句小粒度存储与
            // 中间游标冗余写入（3→5→7→…），也不再依赖后端 DSE 猜测中间写已死。任何外部发射行/
            // 控制块在 line()/block() 入口先行落位（见 flushOutPending），时序不变。65536 边界在
            // 入队时编译期切段：填满段立即落位并插入 outflush。光标未知返回 false 走整段判定路径。
            // 不变量：outPosStaticVal == outPendingStart + outPending.size()（逻辑游标含待落位字节）。
            if (!em_.outPosStatic || text.empty() || em_.outPosStaticVal < 0 || em_.outPosStaticVal > 65536) return false;
            em_.outPosGuard = true;
            em_.outPending += text;
            em_.outPosStaticVal += (long long)text.size();
            while ((long long)em_.outPending.size() > 65536 - em_.outPendingStart) {
                const long long take = 65536 - em_.outPendingStart;
                emitOutPendingStores(take);
                em_.line("store i64 65536, ptr @.rp.outcur, align 8");
                em_.line("call void @rp.rt.outflush()");
                em_.outPendingStart = 0;
                em_.outPosStaticVal -= 65536;
            }
            em_.outPosGuard = false;
            return true;
        }

        void OutEmitter::emitOutPendingStores(long long take) {
            // 合并器落位发射（guard 期内调用）：待落位文本前 take 字节在编译期打包立即数直接写入
            // 已知缓冲偏移（如 "10\n" → store i32 667697），满 8 字节整字切分；尾段宽一位整字存储
            //（越界零字节落游标外）或恰贴 65536 时按精确宽度。每条 store 显式标注 align：由已知偏移
            // 的最大公约对齐（不超过类型宽度）计算——省略 align 时 LLVM 按类型 ABI 对齐假设，
            // 在非对齐偏移（如 11）上写 i64 会误报对齐、严格架构上触发 SIGBUS，故必须显式。
            // 调用方须持 outPosGuard（自身发射不触发 line() 落位递归）。
            long long done = 0;
            const long long segEnd = em_.outPendingStart + take;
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
                const unsigned long long pack = packBytesLE64(em_.outPending, (size_t)done, (size_t)adv);
                const long long sv = signedForWidth(pack, width);
                const long long offset = em_.outPendingStart + done;
                int al = width;
                while (al > 1 && offset % al != 0) al /= 2;
                const std::string dst = em_.fresh();
                em_.line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + std::to_string(offset));
                em_.line("store i" + std::to_string(width * 8) + " " + std::to_string(sv) + ", ptr " + dst + ", align " + std::to_string(al));
                done += adv;
            }
            em_.outPending.erase(0, (size_t)take);
            em_.outPendingStart += take;
        }

        void OutEmitter::emitOutImmStores(const std::string& bytes, const std::string& baseExpr, const std::string& bufPtr, const std::string& bufTy, long long slackAfter) {
            // 已知字节整字立即数写入 bufPtr[baseExpr..]：满 16B 用 store i128，次之 i64 + 精确尾宽（i32/i16/i8）；
            // 尾巴 3B/5..7B/9..15B 时若 slackAfter（调用方按最坏块尾偏移证明的缓冲余量）够放过冲字节，
            // 分别用一条 i32/i64/i128 过冲写合并（尾字节填 0，落安全余量内、后被真实数据覆盖或从未读出）。baseExpr 为运行期偏移 SSA 名或
            // 常量文本；运行期偏移一律 align 1（不可假设对齐）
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
                    valStr = i128ToString(packBytesLE128(bytes, off, nb));
                } else {
                    valStr = std::to_string(signedForWidth(packBytesLE64(bytes, off, nb), width));
                }
                const std::string dst = em_.fresh();
                if (off == 0) {
                    em_.line(dst + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 " + baseExpr);
                    dstBase = dst;
                } else {
                    em_.line(dst + " = getelementptr inbounds i8, ptr " + dstBase + ", i64 " + std::to_string(off));
                }
                em_.line("store i" + std::to_string(width * 8) + " " + valStr + ", ptr " + dst + ", align 1");
                off += (size_t)width;
            }
        }

        void OutEmitter::emitDirectWrite(const std::string& bufPtr, const std::string& bufTy, const std::string& lenExpr) {
            // 缓冲整段一次直写：与 flushOutPending 直写段同口径（x86_64-linux 内联 syscall，否则 @write 调用；丢弃返回值）
            const std::string gp = em_.fresh();
            em_.line(gp + " = getelementptr inbounds " + bufTy + ", ptr " + bufPtr + ", i64 0, i64 0");
            if (em_.outSyscallInline) {
                em_.line(em_.fresh() + " = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 1, ptr " + gp + ", i64 " + lenExpr + ")");
            } else {
                em_.line(em_.fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " + lenExpr + ")");
            }
        }

        void OutEmitter::flushOutPending(bool directFinal) {
            // 符号游标入口处理：动态脏游标先写回再失效（本函数落位段直读/直写全局游标）；
            // 静态精确模式符号由 outPosStaticVal 刷新决定、落位自写全局，保持不动。
            if (!em_.outPosGuard && !em_.outPosStatic) { outSymSync(); em_.outSymInvalidate(); }
            // 合并器落位：缓冲既有内容时序在前。directFinal 仅 rpInit 收尾确定点使用（调用点已保证
            // 其后即程序结束冲刷）：先冲出缓冲既有字节，再把待落位文本作为池常量整段（按 65536 分片）
            // 直接 write(1, ptr, len)，跳过向 @.rp.outbuf 搬运与游标状态维护——与 C++ puts 同形；
            // 其余落位走缓冲立即数存储、整段末尾写回一次游标（边界段除外，物理满格必须先写回再冲刷）。
            // 光标未知段先行落位：与静态段不变式互斥（转静态必经 outflush 行且 line() 入口先落位），
            // directFinal 直写前先以缓冲追加落位，其后既有 outflush 前置保证时序
            if (!em_.outPendingUnknown.empty()) {
                em_.outPosGuard = true;
                const std::string textU = em_.outPendingUnknown;
                em_.outPendingUnknown.clear();
                if (textU.size() <= 65536) {
                    // 已知文本立即数直写落位：一次容量判定（精确宽度存储不越界），快路整字立即数入缓冲；
                    // 慢路先 outflush 再在空缓冲同法直存（文本长恒 <=65536 可容纳）——消 .rodata 池访存与 memcpy
                    const std::string cur = em_.fresh(), sum = em_.fresh(), fits = em_.fresh();
                    em_.line(cur + " = load i64, ptr @.rp.outcur, align 8");
                    em_.line(sum + " = add nsw i64 " + cur + ", " + std::to_string(textU.size()));
                    em_.line(fits + " = icmp ule i64 " + sum + ", 65536");
                    const std::string Lf = em_.freshLabel(), Ls = em_.freshLabel(), Ld = em_.freshLabel();
                    em_.line("br i1 " + fits + ", label %" + Lf + ", label %" + Ls + ", !prof !9101");
                    em_.block(Lf);
                    emitOutImmStores(textU, cur);
                    em_.line("store i64 " + sum + ", ptr @.rp.outcur, align 8");
                    em_.br(Ld);
                    em_.block(Ls);
                    em_.line("call void @rp.rt.outflush()");
                    emitOutImmStores(textU, "0", "@.rp.outbuf", "[65536 x i8]", 65536 - (long long)textU.size());  // 空缓冲基址 0：块尾余量编译期已知
                    em_.line("store i64 " + std::to_string(textU.size()) + ", ptr @.rp.outcur, align 8");
                    em_.br(Ld);
                    em_.block(Ld);
                } else {
                    const std::string symU = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, textU, false);
                    const std::string gpU = em_.fresh();
                    em_.line(gpU + " = getelementptr inbounds [" + std::to_string(textU.size()) + " x i8], ptr @" + symU + ", i64 0, i64 0");
                    emitOutBytes(gpU, std::to_string(textU.size()));
                }
                em_.outPosGuard = false;
                if (em_.outPending.empty()) return;
            }
            if (em_.outPending.empty()) return;
            em_.outPosGuard = true;
            if (directFinal) {
                if (em_.outPendingStart > 0) em_.line("call void @rp.rt.outflush()");  // 物理游标此刻恰为 outPendingStart
                const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, em_.outPending, false);
                size_t off = 0;
                while (off < em_.outPending.size()) {
                    const size_t remain = em_.outPending.size() - off;
                    const size_t take = remain > 65536 ? 65536 : remain;
                    const std::string gp = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(em_.outPending.size()) + " x i8], ptr @" + sym + ", i64 0, i64 " + std::to_string(off));
                    if (em_.outSyscallInline) {
                        // 内联 syscall 直写（SYS_write=1）：rax=1、rdi=fd=1、rsi=buf、rdx=len；
                        // 号与返回值同在 rax：={rax} 显式绑定（"=r,0" 的 tied 寄存器由分配器自由选，
                        // 极端压力下可能错选致号进错寄存器）；"0" 绑首入参到 rax；syscall 破坏
                        // rcx/r11 声明 clobber；~{memory} 明示内核读 buf 指向内存（LLVM 默认已保守
                        // 假设 asm -touch 全部内存，但显式声明防默认变化、防 DSE 误删上游写入）。
                        // 省 PLT/GOT 跳转与首次延迟绑定；与 libc write 同语义（本路径丢弃返回值）。
                        // 门控外目标（macOS/Windows/ARM…）仍走 @write，保可移植性。
                        em_.line(em_.fresh() + " = call i64 asm sideeffect \"syscall\", \"={rax},0,{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 1, ptr " + gp + ", i64 " + std::to_string(take) + ")");
                    } else {
                        em_.line(em_.fresh() + " = call i64 @write(i32 1, ptr " + gp + ", i64 " + std::to_string(take) + ")");
                    }
                    off += take;
                }
                em_.outPending.clear();
                em_.outPosStaticVal = em_.outPendingStart;
                em_.outPosGuard = false;
                return;
            }
            while (!em_.outPending.empty()) {
                if (em_.outPendingStart >= 65536) {
                    em_.line("store i64 65536, ptr @.rp.outcur, align 8");
                    em_.line("call void @rp.rt.outflush()");
                    em_.outPendingStart = 0;
                    em_.outPosStaticVal -= 65536;
                    continue;
                }
                const long long space = 65536 - em_.outPendingStart;
                const long long take = (long long)em_.outPending.size() < space ? (long long)em_.outPending.size() : space;
                emitOutPendingStores(take);
                em_.line("store i64 " + std::to_string(em_.outPendingStart) + ", ptr @.rp.outcur, align 8");
                if (!em_.outPending.empty()) {
                    em_.line("call void @rp.rt.outflush()");
                    em_.outPendingStart = 0;
                    em_.outPosStaticVal -= 65536;
                }
            }
            em_.outPosGuard = false;
        }

        void OutEmitter::emitOutTextChunk(const std::string& text) {
            // 已知文本整段送货的统一入口：光标编译期已知直发（emitOutKnownText），
            // 不知则入未知队列与相邻已知文本块合并、落位时整段一次池追加——
            // 任何路径禁止再对已知文本逐字节 emitOutAppendI8。
            // 落位触发与静态段同口径（line()/block() 入口先行落位），时序不变。
            if (text.empty()) return;
            if (emitOutKnownText(text)) return;
            {   // 符号区间快路：光标动态但区间证明容纳、无合并器待落文本时立即数整字直存符号偏移
                // （过冲余量按区间上界证明：块尾最坏偏移 hi+len，余量 65536-(hi+len)>=0）
                std::string sc; long long slo = 0, shi = 0;
                if (!em_.outPosGuard && !em_.outSymGuard && em_.outPending.empty() && em_.outPendingUnknown.empty() &&
                    em_.outSymAcquire(sc, slo, shi) && shi + (long long)text.size() <= 65536) {
                    em_.outSymGuard = true;
                    emitOutImmStores(text, sc, "@.rp.outbuf", "[65536 x i8]", 65536 - (shi + (long long)text.size()));
                    const std::string nc = em_.fresh();
                    em_.line(nc + " = add nsw i64 " + sc + ", " + std::to_string(text.size()));
                    em_.outSymGuard = false;
                    em_.outSymCommit(nc, (long long)text.size(), (long long)text.size());
                    return;
                }
            }
            em_.outPendingUnknown += text;
        }

    }  // namespace detail
}  // namespace rp::cli
