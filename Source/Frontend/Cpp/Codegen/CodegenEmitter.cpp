#include "CodegenEmitter.h"

// Emitter 方法定义：发射器基础件（行生成/字面量全局/运行时调用封装）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        std::string Emitter::fresh() { return "%t" + std::to_string(counter++); }

        std::string Emitter::freshLabel() { return "L" + std::to_string(labelCtr++); }

        void Emitter::line(const std::string& s) { ir += "  " + s + "\n"; }

        void Emitter::block(const std::string& name) { curBlock = name; ir += name + ":\n"; }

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

        void Emitter::emitOutAppendI64(const std::string& v64) {
            const std::string v8 = fresh();
            line(v8 + " = trunc i64 " + v64 + " to i8");
            emitOutAppendI8(v8);
        }

        void Emitter::emitOutAppendI32(const std::string& v32) {
            const std::string v8 = fresh();
            line(v8 + " = trunc i32 " + v32 + " to i8");
            emitOutAppendI8(v8);
        }

        void Emitter::emitOutBytes(const std::string& ptrVal, const std::string& lenVal) {
            // 字节段统一入全缓冲：>4096B 走 writev 直通（emitOutWriteBig）；cursor+len 超 65536 先整批写出；
            // 其余 memcpy 直入 buf+cursor（源指针为寄存器直参），光标恰满 65536 时顺势整批写出
            const std::string big = fresh();
            line(big + " = icmp ugt i64 " + lenVal + ", 4096");
            const std::string Lbig = freshLabel(), Lfit = freshLabel(), LflushB = freshLabel(), Lcopy = freshLabel(), Ldone = freshLabel(), Lfull = freshLabel();
            brIf(big, Lbig, Lfit);
            block(Lbig);
            emitOutWriteBig(ptrVal, lenVal);
            br(Ldone);
            block(Lfit);
            const std::string cur = fresh();
            line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string sum = fresh();
            line(sum + " = add nsw i64 " + cur + ", " + lenVal);
            const std::string over = fresh();
            line(over + " = icmp ugt i64 " + sum + ", 65536");
            brIf(over, LflushB, Lcopy);
            block(LflushB);
            emitOutFlush();
            br(Lcopy);
            block(Lcopy);
            const std::string cur2 = fresh();
            line(cur2 + " = load i64, ptr @.rp.outcur, align 8");
            const std::string dst = fresh();
            line(dst + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 " + cur2);
            line(fresh() + " = call ptr @memcpy(ptr " + dst + ", ptr " + ptrVal + ", i64 " + lenVal + ")");
            const std::string cur3 = fresh();
            line(cur3 + " = add nsw i64 " + cur2 + ", " + lenVal);
            line("store i64 " + cur3 + ", ptr @.rp.outcur, align 8");
            const std::string full = fresh();
            line(full + " = icmp eq i64 " + cur3 + ", 65536");
            brIf(full, Lfull, Ldone);
            block(Lfull);
            emitOutFlush();
            br(Ldone);
            block(Ldone);
        }

        void Emitter::emitOutWriteBig(const std::string& ptrVal, const std::string& lenVal) {
            // 超长字符串零拷贝直通：iovec[0]=缓冲区已攒字节、iovec[1]=源串原址，一次 writev(1, iov, 2) 发齐
            const std::string iov = fresh();
            line(iov + " = alloca [2 x { ptr, i64 }], align 8");
            const std::string cur = fresh();
            line(cur + " = load i64, ptr @.rp.outcur, align 8");
            const std::string buf = fresh();
            line(buf + " = getelementptr inbounds [65536 x i8], ptr @.rp.outbuf, i64 0, i64 0");
            const std::string p0 = fresh();
            line(p0 + " = getelementptr inbounds [2 x { ptr, i64 }], ptr " + iov + ", i64 0, i64 0");
            const std::string f0 = fresh();
            line(f0 + " = getelementptr inbounds { ptr, i64 }, ptr " + p0 + ", i32 0, i32 0");
            line("store ptr " + buf + ", ptr " + f0 + ", align 8");
            const std::string f1 = fresh();
            line(f1 + " = getelementptr inbounds { ptr, i64 }, ptr " + p0 + ", i32 0, i32 1");
            line("store i64 " + cur + ", ptr " + f1 + ", align 8");
            const std::string p1 = fresh();
            line(p1 + " = getelementptr inbounds [2 x { ptr, i64 }], ptr " + iov + ", i64 0, i64 1");
            const std::string f2 = fresh();
            line(f2 + " = getelementptr inbounds { ptr, i64 }, ptr " + p1 + ", i32 0, i32 0");
            line("store ptr " + ptrVal + ", ptr " + f2 + ", align 8");
            const std::string f3 = fresh();
            line(f3 + " = getelementptr inbounds { ptr, i64 }, ptr " + p1 + ", i32 0, i32 1");
            line("store i64 " + lenVal + ", ptr " + f3 + ", align 8");
            line(fresh() + " = call i64 @writev(i32 1, ptr " + iov + ", i32 2)");
            line("store i64 0, ptr @.rp.outcur, align 8");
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
                pending += "@" + sym + (isBytes ? " = private global " : " = private global ") +
                           (termPoolSyms.count(sym) ? llvmBytesConstantTerm(text) : llvmBytesConstant(text)) + "\n";
            }
            litByText[key] = sym;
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

        void Emitter::ensureCell(const std::string& sym, bool owned, bool guard) {
            if (sym.empty() || !declaredSyms.insert(sym).second) return;
            if (guard) {
                pending += "@" + sym + (owned ? " = global i8 0, align 1\n" : " = external global i8\n");
                return;
            }
            computeKinds();
            if (constCellBySym.count(stripCopySuffix(sym)) || ssaForwardKeys.count(stripCopySuffix(sym)) || regTagKeys.count(stripCopySuffix(sym))) return;  // 编译期常量格/SSA直传/寄存器tag零存储：不建格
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
                    pending += "@" + sym + " = global " + ty + " " + zeroTextForInfo(info) +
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
