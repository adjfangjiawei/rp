#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "OutEmitter.h"
#include "LiteralEmitter.h"

// Emitter 方法定义：发射器基础件（行生成/字面量全局/运行时调用封装）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        std::string EmitterCore::fresh() { return "%t" + std::to_string(counter++); }

        std::string EmitterCore::freshLabel() { return "L" + std::to_string(labelCtr++); }

        void Emitter::line(const std::string& s) {
            outTailPos.clear(); outTailStoreLine.clear();  // 尾直写候选随其后任何发射失效（融合发射自身在末行后置位，不受影响）
            // 合并器：任何外部发射行之前先把待落位已知文本整段落位（游标写回至逻辑值），保证时序；
            // 自身落位发射期以 outPosGuard 豁免（flushOutPending 内部调用本函数）
            if (!outPosGuard && (!outPending.empty() || !outPendingUnknown.empty())) OutEmitter(*this).flushOutPending();
            // 符号游标逃逸：脏游标遇到会读/写全局游标的外部行（非良性调用/刷出/运行时追加/直写游标）必须先写回——
            // 本行尚未落位、文本位置仍在当前块，写回 store 直接行前追加；直写游标行落位后符号作废。
            // 良性集合同下方静态扫描（@llvm./memcpy 等不触碰输出缓冲）。
            if (!outPosGuard && !outSymGuard && outSymValid && outSymDirty) {
                bool esc = s.find("@rp.rt.outflush") != std::string::npos || s.find("@__rt_") != std::string::npos ||
                           s.find("@.rp.outcur") != std::string::npos;
                const bool escOutcur = s.find("@.rp.outcur") != std::string::npos;
                if (!esc && s.find(" call ") != std::string::npos) {
                    static const char* benign[] = {"@memcpy", "@memmove", "@memset", "@bcmp", "@llvm.",
                                                   "@rp.rt.fmt_f64", "@snprintf", "@strtod", "@strtoll", "@rand", "@pow", "@log", "@free", "@malloc"};
                    bool okCall = false;
                    for (const char* b : benign) if (s.find(b) != std::string::npos) { okCall = true; break; }
                    if (!okCall) esc = true;
                }
                if (esc) {
                    OutEmitter(*this).outSymSync();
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
                                                   "@rp.rt.fmt_f64", "@snprintf", "@strtod", "@strtoll", "@rand", "@pow", "@log", "@free", "@malloc"};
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
            if (!outPosGuard && (!outPending.empty() || !outPendingUnknown.empty())) OutEmitter(*this).flushOutPending();  // 进块前先落位（控制流的另一侧不认合并器缓冲）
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

        bool EmitterCore::irReplaceFrom(const std::string& from, const std::string& to, size_t pos) {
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
                if (outSymDirty) OutEmitter(*this).outSymSync();
                outSymDom = {target};
            }
            line("br label %" + target);
        }

        void Emitter::brIf(const std::string& cond, const std::string& t, const std::string& f) {
            if (!outSymGuard && !outPosGuard && outSymValid) {
                if (outPosStatic) { outSymCur = std::to_string(outPosStaticVal); outSymLo = outSymHi = outPosStaticVal; }
                if (outSymDirty) OutEmitter(*this).outSymSync();
                outSymDom = {t, f};
            }
            line("br i1 " + cond + ", label %" + t + ", label %" + f);
        }

        std::string EmitterCore::slotAt(int slot) const {
            if (slot >= 0 && slot < (int)slotPtr.size() && !slotPtr[(size_t)slot].empty())
                return slotPtr[(size_t)slot];
            scrUsed = true;
            return "%scr";
        }


        void EmitterCore::dceDeadStrInserts() {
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

        void EmitterCore::dceDeadPureOps() {
            // 死纯运算行消除：`%tN = <纯运算> ...` 最近定义无后续使用命中（phi 名豁免）则整行删除，
            // 链式死代码（死乘法的死操作数）迭代至不动点——典型形态：缩放浮点前端已用整数位运算
            // 直拼显示文本后，源 sitofp/fmul 两条浮点行成孤行（省 XMM 跨域搬运）。纯运算集为
            // 无副作用且运行期不陷阱的算术/移位/比较/转换/select/gep/extract/insertvalue；
            // load/call/alloca 恒保留。def-use 顺序标记与 dceDeadStrInserts 同口径（同名复用取最近定义）。
            static const char* pureOps[] = {"add", "sub", "mul", "udiv", "sdiv", "urem", "srem", "shl", "lshr", "ashr",
                                            "and", "or", "xor", "trunc", "zext", "sext", "sitofp", "uitofp", "fptosi",
                                            "fptoui", "fptrunc", "fpext", "fadd", "fsub", "fmul", "fdiv", "frem", "fneg",
                                            "icmp", "fcmp", "select", "getelementptr", "bitcast", "addrspacecast",
                                            "extractvalue", "insertvalue"};
            for (;;) {
                std::vector<size_t> cuts;
                cuts.push_back(0);
                for (size_t p = 0; p + 7 <= ir.size(); ++p)
                    if ((p == 0 || ir[p - 1] == '\n') && ir.compare(p, 7, "define ") == 0) cuts.push_back(p);
                cuts.push_back(ir.size());
                std::string out;
                out.reserve(ir.size());
                bool changed = false;
                const auto nameAt = [&](size_t pos, size_t e2) -> std::string {
                    size_t q = pos + 2;
                    while (q < e2 && ir[q] >= '0' && ir[q] <= '9') ++q;
                    return (q > pos + 2) ? ir.substr(pos, q - pos) : std::string();
                };
                for (size_t ci = 0; ci + 1 < cuts.size(); ++ci) {
                    const size_t segB = cuts[ci], segE = cuts[ci + 1];
                    std::vector<std::pair<size_t, size_t>> lines;
                    for (size_t p = segB; p < segE;) {
                        size_t nl = ir.find('\n', p);
                        if (nl == std::string::npos || nl > segE) nl = segE;
                        lines.emplace_back(p, nl);
                        p = nl + 1;
                    }
                    std::vector<char> live(lines.size(), 0);
                    std::unordered_map<std::string, int> lastDef;
                    std::unordered_set<std::string> phiNames;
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
                            if (p == defPos) continue;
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
                        if (!live[li] && le - lb > 5 && ir[lb] == ' ' && ir[lb + 1] == ' ' && ir[lb + 2] == '%') {
                            const std::string nm = nameAt(lb + 2, le);
                            const size_t q = lb + 2 + nm.size();
                            if (!nm.empty() && !phiNames.count(nm) && le - q >= 5 &&
                                ir.compare(q, 3, " = ") == 0) {
                                size_t oe = q + 3;
                                while (oe < le && ir[oe] >= 'a' && ir[oe] <= 'z') ++oe;
                                const std::string op = ir.substr(q + 3, oe - (q + 3));
                                for (const char* po : pureOps)
                                    if (op == po) { dead = true; break; }
                            }
                        }
                        if (dead) changed = true;
                        else {
                            out.append(ir, lb, le - lb);
                            if (le < segE) out.push_back('\n');
                        }
                    }
                }
                ir.swap(out);
                if (!changed) break;
            }
        }

        void OutEmitter::finishScr() {
            // 本函数全部 alloca 统一提升到入口块：循环体/分支内 alloca 每执行一次新占一份栈空间、返回前不释放
            // （例19 调用实参临时格 200 万轮压栈段错误），提升后临时格复用、原执行点的 store 不动
            {
                const std::string rest = em_.ir.substr(em_.scrPos);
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
                if (!hoisted.empty()) em_.ir = em_.ir.substr(0, em_.scrPos) + hoisted + kept;
            }
            if (!em_.scrUsed) return;
            em_.scrUsed = false;
            em_.dynGone<void>("finishScr-scr-slot");  // 极严重(已删路径): 共享临时槽原为通用值盒形态, 已删, 命中即崩溃
        }
        std::string LiteralEmitter::litSymFor(int file, char tagLetter, int idx, const std::string& text, bool isBytes) {
            // 字面量池按内容去重：同文本/同形态只存一份全局（tag/编号只是命名来路）
            const std::string key = std::to_string(file) + ":" + text;  // 同文本只存一份，不分 string/bytes 视图
            const auto dit = em_.litByText.find(key);
            if (dit != em_.litByText.end()) return dit->second;
            (void)tagLetter; (void)idx;  // 符号按文本确定性命名（与分类器自由函数同公式），tag/idx 仅来路
            const std::string sym = litPooledSymbol(file, text, isBytes);
            if (em_.declaredSyms.insert(sym).second) {
                if (em_.termPoolSyms.count(sym)) em_.termGone("termadd:pool-emit-litSymFor");
                em_.pending += "@" + sym + " = private unnamed_addr constant " +
                           (em_.termPoolSyms.count(sym) ? llvmBytesConstantTerm(text) : llvmBytesConstant(text)) + "\n";  // 共享池只读入 .rodata + unnamed_addr 可合并去重（string/bytes 同口径）；写穿池的下标写形状走既有桩拒/崩溃，不另设保护
            }
            em_.litByText[key] = sym;
            em_.litPoolText[sym] = text;  // 池符号→文本注册（StrCompare 指针比较门禁验单射用）
            return sym;
        }

        std::string LiteralEmitter::litSymPrivateFor(int file, int idx, const std::string& text, bool isBytes) {
            // address 绑定的字面量判不可合并时的一份私有副本：符号按目标表达式唯一（同表达式复用同一副本）
            const std::string key = std::to_string(file) + "#" + std::to_string(idx) + (isBytes ? ":b:" : ":s:") + text;
            const auto dit = em_.litPrivByKey.find(key);
            if (dit != em_.litPrivByKey.end()) return dit->second;
            const std::string sym = litPrivateSymbol(file, idx);
            if (em_.declaredSyms.insert(sym).second) {
                em_.pending += "@" + sym + (isBytes ? " = private global " : " = private global ") +
                           llvmBytesConstant(text) + "\n";
            }
            em_.litPrivByKey[key] = sym;
            return sym;
        }

        std::string LiteralEmitter::litSymForEncoded(int file, const std::string& encName) {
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
        void LiteralEmitter::ensureCell(const std::string& sym, bool owned, bool guard) {
            if (sym.empty() || !em_.declaredSyms.insert(sym).second) return;
            if (guard) {
                em_.pending += "@" + sym + (owned ? " = dso_local global i8 0, align 1\n" : " = external global i8\n");
                return;
            }
            KindsEmitter(em_).computeKinds();
            const std::string skey211 = em_.stripCopySuffix(sym);
            // 编译期常量格/SSA直传/寄存器tag零存储：不建格——环携带直传格例外：环头擦直传条目后条件与首读重装载读的就是这张格，必须建（性能纪律下界）
            if (!em_.fwdLoopWrittenKeys.count(skey211) &&
                (em_.constCellBySym.count(skey211) || em_.ssaForwardKeys.count(skey211) || em_.regTagKeys.count(skey211))) return;
            CellInfo info;
            const auto cit = em_.cellInfoBySym.find(em_.stripCopySuffix(sym));
            if (cit != em_.cellInfoBySym.end()) info = cit->second;
            if (info.native()) {
                const std::string ty = KindsEmitter(em_).tyForInfo(info);
                int align = 8;
                if (info.kind == CellKind::Bool || info.kind == CellKind::None) align = 1;
                else if (info.kind == CellKind::I32 || info.kind == CellKind::F32) align = 4;
                else if (info.kind == CellKind::I64 || info.kind == CellKind::F64) align = 8;
                if (owned && info.kind == CellKind::UnionCompact) em_.unionFreshZero.insert("@" + sym);  // 新建零初始化紧凑格：tag 0 即 none
                if (owned)
                    em_.pending += "@" + sym + " = dso_local global " + ty + " " + em_.zeroTextForInfo(info) +
                               ", align " + std::to_string(align) + "\n";
                else
                    em_.pending += "@" + sym + " = external global " + ty + "\n";
            } else
                // 显式 align 8 与 C++ 静态存储标量对齐一致（通用值盒 最宽字段 8 字节）；不写时后端按大小默认给 16。
                em_.dynGone<void>("dyn-cell-global");  // 极严重(已删路径): 动态格全局原用通用值盒形态, 已删, 命中即崩溃
        }

        std::string LiteralEmitter::cellSymOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                                       const std::string& name, int encFunc) {
            if (kind == VarBinding::LiteralGlobal) return litSymForEncoded(cfile, name);
            return cellSymbol(kind, scope, cfile, cblock, name, em_.fileId, encFunc);
        }

        std::string LiteralEmitter::cellOf(VarBinding kind, const std::string& scope, int cfile, int cblock, const std::string& name, int encFunc) {
            if (kind == VarBinding::LiteralGlobal) return "@" + cellSymOf(kind, scope, cfile, cblock, name, encFunc);
            if (kind == VarBinding::PrivateGlobal) {
                const auto pit = em_.privPtrByBase.find(privateCellSymbol(em_.fileId, encFunc, name));
                if (pit != em_.privPtrByBase.end()) return pit->second;
            }
            const std::string sym = "@" + cellSymOf(kind, scope, cfile, cblock, name, encFunc);
            const bool owned = cfile < 0 || cfile == em_.fileId;
            ensureCell(sym.substr(1), owned);
            return sym;
        }

        int EmitterCore::filePathsSize() const { return (int)sys->filePaths().size(); }


        bool EmitterCore::isInt64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "int-64";
        }

        bool EmitterCore::isFloat64TypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "float-64";
        }

        bool EmitterCore::isStringTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "string";
        }

        bool EmitterCore::isBytesTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bytes";
        }

        bool EmitterCore::isBoolTypeSet(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return false;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            return ts.size() == 1 && ts[0] == "bool";
        }

        std::string EmitterCore::singleTypeOf(int ix) const {
            if (!pf || ix < 0 || ix >= (int)pf->exprs.size()) return "";
            const std::vector<std::string>& ts = pf->exprs[(size_t)ix].typeSet;
            return ts.size() == 1 ? normalizeTypeName(ts[0]) : std::string();
        }

        std::string EmitterCore::ptrOfLocalish(int owner, int slot) {
            if (owner >= 0 && owner != curEnc)
                return "%c" + std::to_string(owner) + "_" + std::to_string(slot);
            return slotAt(slot);
        }

        std::string EmitterCore::captureArgOf(const CaptureInfo& ci, int which) {
            (void)which;  // 伴随缓冲已删：捕获只传格指针
            if (ci.owner == curEnc) return slotAt(ci.slot);
            return "%c" + std::to_string(ci.owner) + "_" + std::to_string(ci.slot);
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

        bool EmitterCore::mayStr(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts) if (m == "string") return true;
            return false;
        }

        bool EmitterCore::typeNeedsCopy(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts)
                if (m == "bytes" || m == "tuple") return true;
            return false;
        }
    }  // namespace detail
}  // namespace rp::cli

