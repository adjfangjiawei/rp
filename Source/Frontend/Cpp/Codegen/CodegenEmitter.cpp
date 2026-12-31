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
