#include "CodegenEmitter.h"

// Emitter 方法定义：发射器基础件（行生成/字面量全局/运行时调用封装）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        std::string Emitter::fresh() { return "%t" + std::to_string(counter++); }

        std::string Emitter::freshLabel() { return "L" + std::to_string(labelCtr++); }

        void Emitter::line(const std::string& s) {
            // 编译期光标跟踪失效扫描：直线段内出现调用用户函数/直写 outcur/不可判定运行时送货调用即失效；
            // outflush 无条件清零、flush_and_append 常量长度可续算。emitOutKnownText 期以 guard 豁免。
            if (outPosStatic && !outPosGuard) {
                if (s.find("@rp.rt.outflush") != std::string::npos) {
                    outPosStaticVal = 0;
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
                    if (v >= 0 && v <= 65536) outPosStaticVal = v;
                    else outPosStatic = false;
                } else if (s.find("@.rp.outcur") != std::string::npos) {
                    outPosStatic = false;
                } else if (s.find(" call ") != std::string::npos) {
                    static const char* benign[] = {"@memcpy", "@memmove", "@memset", "@memcmp", "@bcmp", "@llvm.",
                                                   "@snprintf", "@strtod", "@strtoll", "@rand", "@time", "@pow", "@log", "@free", "@malloc"};
                    bool okCall = false;
                    for (const char* b : benign) if (s.find(b) != std::string::npos) { okCall = true; break; }
                    if (!okCall) outPosStatic = false;
                }
            }
            ir += "  " + s + "\n";
        }

        void Emitter::block(const std::string& name) {
            outPosStatic = false;  // 进控制流块即光标不可知（直线段判定在此终止）
            curBlock = name; ir += name + ":\n";
        }

        bool Emitter::irReplaceFrom(const std::string& from, const std::string& to, size_t pos) {
            if (pos > ir.size()) return false;
            const size_t at = ir.find(from, pos);
            if (at == std::string::npos) return false;
            ir.replace(at, from.size(), to);
            return true;
        }

        void Emitter::br(const std::string& target) { line("br label %" + target); }

        void Emitter::brIf(const std::string& cond, const std::string& t, const std::string& f) {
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

        void Emitter::emitOutAppendI8(const std::string& v8) {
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
                outPosGuard = true;
                if (outPosStaticVal >= 65536) {
                    line("call void @rp.rt.outflush()");
                    outPosStaticVal = 0;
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
            // 编译期已知文本 + 编译期已知光标：文本字节在编译期打包为整数立即数
            //（如 print 10 → "10\n" 打包 0x0a3031），运行时直接 store 到已知缓冲偏移——
            // 不建池、不 memcpy、不经后端常量折叠（-O0 与 -O2 同形）。65536 边界编译期切段，
            // 触界处编译期插入 outflush 并写回光标常量；越界余量允许时尾段以宽一位的整字存储
            //（多出的 0 字节落在游标外、由后续输出覆盖），恰贴边界时按 4/2/1 精确宽度落位。
            // 零运行时判定、零菱形分支——杜绝逐字节 emitOutAppendI8 经后端尾复制整份翻倍的膨胀。
            if (!outPosStatic || text.empty() || outPosStaticVal < 0 || outPosStaticVal > 65536) return false;
            outPosGuard = true;
            long long pos = outPosStaticVal;
            size_t off = 0;
            auto decVal = [](unsigned long long v, int width) {
                // LLVM 词法会把 0x... 读作十六进制浮点，立即数以有符号十进制等值写出（同一字节打包）
                long long sv = 0;
                if (width == 8) sv = (long long)v;
                else if (width == 4) sv = (long long)(int)(unsigned int)v;
                else if (width == 2) sv = (long long)(short)(unsigned short)v;
                else sv = (long long)(signed char)(unsigned char)v;
                return std::to_string(sv);
            };
            while (off < text.size()) {
                if (pos >= 65536) {
                    line("call void @rp.rt.outflush()");
                    pos = 0;
                }
                const long long space = 65536 - pos;
                const long long remain = (long long)(text.size() - off);
                const long long take = remain < space ? remain : space;
                const long long segEnd = pos + take;
                long long done = 0;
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
                        pack |= (unsigned long long)(unsigned char)text[off + (size_t)done + (size_t)bi] << (8 * bi);
                    const std::string dst = fresh();
                    line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + std::to_string(pos + done));
                    line("store i" + std::to_string(width * 8) + " " + decVal(pack, width) + ", ptr " + dst);
                    done += adv;
                }
                pos = segEnd;
                off += (size_t)take;
                line("store i64 " + std::to_string(pos) + ", ptr @.rp.outcur, align 8");
            }
            outPosGuard = false;
            outPosStaticVal = pos;
            return true;
        }

        void Emitter::emitOutTextChunk(const std::string& text) {
            // 已知文本整段送货的统一入口：光标编译期已知直发（emitOutKnownText），
            // 不知则整段一次 emitOutBytes 判定——任何路径禁止再对已知文本逐字节 emitOutAppendI8。
            if (text.empty()) return;
            if (emitOutKnownText(text)) return;
            const std::string sym = litSymFor(fileId, 't', 0, text, false);
            const std::string gp = fresh();
            line(gp + " = getelementptr inbounds [" + std::to_string(text.size()) + " x i8], ptr @" + sym + ", i64 0, i64 0");
            emitOutBytes(gp, std::to_string(text.size()));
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
                pending += "@" + sym + (isBytes ? " = private global " : " = private global ") +
                           (termPoolSyms.count(sym) ? llvmBytesConstantTerm(text) : llvmBytesConstant(text)) + "\n";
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
