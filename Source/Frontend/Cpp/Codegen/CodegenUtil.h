#pragma once

// 发射器文件级辅助：符号编码、字面量池命名、双精度文本、i128 文本拆分、字节常量与
// 位数/整数文本等无状态助手（原与 Emitter 类声明同处 CodegenEmitter.h）。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        // 段名/名字编码为 LLVM 安全标识符片段：`.` 与 `$` 转义，其余非 [$A-Za-z0-9_] 字节十六进制转义
        inline std::string escapeSymbol(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 4);
            char buf[8];
            for (const unsigned char c : text) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
                    out += (char)c;
                } else if (c == '.') {
                    out += "$d";
                } else if (c == '$') {
                    out += "$s";
                } else {
                    std::snprintf(buf, sizeof(buf), "$x%02x", (unsigned)c);
                    out += buf;
                }
            }
            return out;
        }

        // 数值类型名 -> field5 编码（进制低8位 | 位宽<<8；位宽0 = bigint/bigfloat；空名/缺省宽64进制10 得默认码）
        // int/float 值的 field5 平时空闲（len 只对 string/bytes tag 有意义），借它带静态类型，
        // 使运行期 typename 能区分 int-32/int-64、hex-int-64 等（模板份守卫、并集变量 type() 靠它）。
        inline long long typeCodeOf(const std::string& name) {
            if (name.empty()) return 0;
            long long base = 10;
            std::string rest = name;
            const auto pre = [&](const char* p) { return rest.rfind(p, 0) == 0; };
            if (pre("hex-")) { base = 16; rest.erase(0, 4); }
            else if (pre("binary-")) { base = 2; rest.erase(0, 7); }
            else if (pre("base-")) {
                const size_t d = rest.find('-', 5);
                if (d != std::string::npos) { base = std::atoll(rest.substr(5, d - 5).c_str()); rest.erase(0, d + 1); }
            }
            long long width = 64;
            if (pre("bigint") || rest.rfind("bigint", 0) == 0 || rest.rfind("bigfloat", 0) == 0) width = 0;
            else {
                const size_t dash = rest.rfind('-');
                if (dash != std::string::npos) {
                    const std::string num = rest.substr(dash + 1);
                    if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                        width = std::atoll(num.c_str());
                }
            }
            return base | (width << 8);
        }

        inline std::string pathTag(const std::filesystem::path& path) {
            return rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, path.string())).substr(0, 8);
        }

        // 函数的确定性符号名：段落顶层 rpF$<段落>$<名字>；文件顶层带文件路径短标签（同名文件
        // 分属不同目录时不冲突）；嵌套函数在外层符号后追加 $名字链。
        inline std::string functionSymbol(const rp::modules::System& system, int fileId, int funcIdx) {
            // 带参函数符号带方向序列键（方向重载区分，见 02 篇 9.2）
            const std::filesystem::path& path = system.filePaths()[(size_t)fileId];
            const rp::modules::ParsedFile& pf = system.file(path).parsed;
            const rp::modules::FunctionDecl& fn = pf.functions[(size_t)funcIdx];
            const std::string dk = fn.params.empty() ? std::string() : "$" + fn.dirKey();
            if (fn.parentFunc >= 0) {
                return functionSymbol(system, fileId, fn.parentFunc) + "$" + escapeSymbol(fn.name) + dk;
            }
            if (fn.segment.empty()) {
                return "rpF$" + escapeSymbol(pf.stem) + "$h" + pathTag(path) + "$" + escapeSymbol(fn.name) + dk;
            }
            return "rpF$" + escapeSymbol(fn.segment) + "$" + escapeSymbol(fn.name) + dk;
        }

        inline const rp::modules::FunctionDecl& functionAt(const rp::modules::System& system, int fileId, int funcIdx) {
            return system.file(system.filePaths()[(size_t)fileId]).parsed.functions[(size_t)funcIdx];
        }

        // ---------- 变量单元符号（#20） ----------
        // 值表示：i8 单元，0=none、1=false、2=true（bool/none 两型共用一格，赋值即写整格）。
        inline std::string trueCellSymbol(const std::string& scope, const std::string& name) {
            return "rpG$" + escapeSymbol(scope) + "$" + escapeSymbol(name);
        }
        inline std::string blockCellSymbol(int cellFile, int cellBlock, const std::string& name) {
            return "rpB$f" + std::to_string(cellFile) + "$" + std::to_string(cellBlock) + "$" + escapeSymbol(name);
        }
        inline std::string privateCellSymbol(int fileId, int funcIdx, const std::string& name) {
            return "rpP$f" + std::to_string(fileId) + "$" + std::to_string(funcIdx) + "$" + escapeSymbol(name);
        }
        // 字面量全局确定性命名（分类器自由函数与发射器共用同一公式）：
        // 共享池按文本哈希去重——同文本只存一份，string 与 bytes 视图共用同一池格
        // （isBytes 不进键；格的类型视图由分类器按绑定形态分别记在 cellName 编码里）；
        // address 私有副本按目标表达式下标。
        inline std::string litPooledSymbol(int file, const std::string& text, bool isBytes) {
            (void)isBytes;
            return "rpS$f" + std::to_string(file) + "$s" +
                   rp::modules::fnvHex(rp::modules::fnvMix(14695981039346656037ULL, std::string_view(text)));
        }
        inline std::string litPrivateSymbol(int file, int idx) {
            return "rpS$f" + std::to_string(file) + "$a" + std::to_string(idx);
        }
        // LiteralGlobal 格名编码 -> 字面量符号：LITM<b|s><文本> / LITP<下标><b|s><文本>
        inline std::string litEncodedSymbol(int file, const std::string& encName) {
            if (encName.rfind("LITP", 0) == 0) {
                size_t i = 4;
                long long idx = 0;
                bool any = false;
                while (i < encName.size() && encName[i] >= '0' && encName[i] <= '9') { idx = idx * 10 + (encName[i] - '0'); ++i; any = true; }
                if (any) return litPrivateSymbol(file, (int)idx);
                return {};
            }
            if (encName.rfind("LITM", 0) == 0 && encName.size() >= 5)
                return litPooledSymbol(file, encName.substr(5), encName[4] == 'B');
            return {};
        }

        inline std::string cellSymbol(rp::modules::VarBinding kind, const std::string& scope, int cellFile, int cellBlock,
                               const std::string& name, int fileId, int encFunc) {
            if (kind == rp::modules::VarBinding::LiteralGlobal) return litEncodedSymbol(cellFile, name);
            switch (kind) {
                case rp::modules::VarBinding::TrueGlobal: return trueCellSymbol(scope, name);
                case rp::modules::VarBinding::BlockGlobal: return blockCellSymbol(cellFile, cellBlock, name);
                case rp::modules::VarBinding::PrivateGlobal: return privateCellSymbol(fileId, encFunc, name);
                default: return {};
            }
        }


        inline std::string formatDoubleIr(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            std::string out = buf;
            if (out.find('.') == std::string::npos) {
                const size_t ep = out.find_first_of("eE");
                if (ep != std::string::npos) out.insert(ep, ".0");
                else if (out != "inf" && out != "-inf" && out != "nan" && out != "-nan") out += ".0";
            }
            return out;
        }
        // 打印显示形态（规范 02「打印取最短往返写法」）：先按 15 位有效数字写出，读回与原值完全
        // 一致就用之，否则按 17 位；整数形后补 .0，指数形原样（inf/nan 原样）。算法与 ExprCheck
        // 的 floatRepr 同口径。注意 formatDoubleIr 是 IR 字面量形态（%.17g 精确值），不可当显示
        // 文本：0.1 经它会印成 0.10000000000000001，规格要求 0.1。
        inline std::string formatDoubleDisplay(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.15g", v);
            std::string out = buf;
            if (std::strtod(buf, nullptr) != v) {
                std::snprintf(buf, sizeof(buf), "%.17g", v);
                out = buf;
            }
            if (out.find_first_of(".eEin") != std::string::npos) return out;
            return out + ".0";
        }
        inline bool splitI128Text(const std::string& text, uint64_t& lo, uint64_t& hi) {
            lo = 0; hi = 0;
            if (text.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (text[i] == '-') { neg = true; ++i; if (i >= text.size()) return false; }
            unsigned __int128 mag = 0;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (c < '0' || c > '9') return false;
                mag = mag * 10 + (unsigned __int128)(c - '0');
            }
            if (neg) mag = (~mag) + 1;
            lo = (uint64_t)mag;
            hi = (uint64_t)(mag >> 64);
            return true;
        }
        inline std::string llvmBytesConstant(const std::string& text) {
            static const char* hexd = "0123456789ABCDEF";
            std::string body;
            body.reserve(text.size() * 2);
            for (const unsigned char c : text) {
                if (c == '"') body += "\\22";
                else if (c == '\\') body += "\\5C";
                else if (c >= 0x20 && c < 0x7f) body.push_back((char)c);
                else { body.push_back('\\'); body.push_back(hexd[c >> 4]); body.push_back(hexd[c & 15]); }
            }
            return "[" + std::to_string(text.size()) + " x i8] c\"" + body + "\"";
        }
        // 带尾随 \0 槽的字面量池格常量：[N+1 x i8] c"...\00"（第 8 篇：读点长度不唯一时格带 \0）
        inline std::string llvmBytesConstantTerm(const std::string& text) {
            const std::string full = llvmBytesConstant(text);
            return "[" + std::to_string(text.size() + 1) + " x i8] c\"" +
                   full.substr(full.find('"') + 1, full.size() - full.find('"') - 2) + "\\00\"";
        }

        // ---------- 表达式层发射器（第 2/4/6 篇） ----------
        // 值按静态可能性集以原生/最小判别形态传递；函数签名：↓ 参数按签名定形、↑ 参数 ptr（调用方变量格地址，写回直达）。
        using namespace rp::modules;

        inline bool isLocalish(VarBinding k) {
            return k == VarBinding::Local || k == VarBinding::LoopLocal || k == VarBinding::InitLocal || k == VarBinding::Param;
        }

        // 格存储种类（02 篇：每个程序点变量只有编译期可能类型集，运行期只有值本身）：
        // 静态单类型格/参数按原生类型声明与传递，不带运行期类型信息；并集值只在 overhead
        // 允许的那一步（print/type()/模板选份/守卫求值/转出容器读出等）才按最小判别形态物化。
        enum class CellKind : int { Dyn = 0, I64 = 1, F64 = 2, Bool = 3, Str = 4, None = 5, I32 = 6, I128 = 7, F32 = 8, Bytes = 9, Tuple = 10, UnionCompact = 11, Tagged = 12 };

        // 函数值标签（8 = 函数，ptr 字段存跳转地址；原通用值布局已整段删除）
        inline constexpr long long kFuncValueTag = 8;



        // ---------- 位数与整数文本（小整数直打/融合送货共用） ----------

        // 界的档位位数（保守档位：<=100→2、<=10000→4、<=100000→5、其余→8），仅供
        // 融合准入扫描等需要粗界的场合；精确最大位数用 exactDigitsOfBound。
        inline long long tierDigitsOfBound(long long b) {
            return b <= 100 ? 2 : (b <= 10000 ? 4 : (b <= 100000 ? 5 : 8));
        }

        // 0<=v<bound 的精确最大位数（bound-1 的十进制位数；bound<=1 时为 1）。
        inline long long exactDigitsOfBound(long long b) {
            if (b <= 1) return 1;
            long long maxv = b - 1, d = 1;
            while (maxv >= 10) { maxv /= 10; ++d; }
            return d;
        }

        // 非负整数值本身的十进制位数（exactDigitsOfBound(v+1)；调用方须保证 v<10^18 防溢出）
        inline long long exactDigitsOfValue(long long v) { return exactDigitsOfBound(v + 1); }

        // 缩放浮点事实准入（值 = 源整数 * 2^exp2，源非负）：|源|<=10^12 时 sitofp 与 2 的幂缩放全精确、
        // 精确十进制至多 15 位有效数字且量级 <10^15（%.15g 定点形与精确展开一致），exp2 限 [-3,3]。
        inline bool fintFactUsable(long long lo, long long hi, long long exp2) {
            return lo >= 0 && hi <= 1000000000000LL && exp2 >= -3 && exp2 <= 3;
        }
        inline long long fintQBound(long long hi, long long exp2) {  // 整数部值域上界+1（调用方保证 hi>=0、exp2 已准入）
            return exp2 >= 0 ? ((hi << exp2) + 1) : ((hi >> (-exp2)) + 1);
        }
        inline long long fintQLo(long long lo, long long exp2) { return exp2 >= 0 ? (lo << exp2) : (lo >> (-exp2)); }
        inline long long fintSufMax(long long exp2) { return exp2 >= 0 ? 3 : (-exp2 + 2); }  // 最长小数后缀字节（含换行）：".0\n"=3 .. ".125\n"=5

        inline std::string u128ToString(unsigned __int128 v) {
            if (v == 0) return "0";
            std::string t;
            while (v > 0) { t.push_back(char('0' + (int)(v % 10))); v /= 10; }
            return std::string(t.rbegin(), t.rend());
        }

        // i128 立即数文本：高位在时以负数补码书写（2^128-v）。
        inline std::string i128ToString(unsigned __int128 v) {
            if (v < ((unsigned __int128)1 << 127)) return u128ToString(v);
            return "-" + u128ToString((unsigned __int128)0 - v);
        }

        // uint64 位模式的 i64 立即数文本。
        inline std::string i64ToString(unsigned long long v) {
            if (v <= 0x7fffffffffffffffULL) return std::to_string((long long)v);
            return "-" + std::to_string(0ULL - v);
        }

        // 小端打包：bytes[off..off+n) 低字节在前。
        inline unsigned __int128 packBytesLE128(const std::string& bytes, size_t off, size_t n) {
            unsigned __int128 pack = 0;
            for (size_t bi = 0; bi < n; ++bi)
                pack |= (unsigned __int128)(unsigned char)bytes[off + bi] << (8 * bi);
            return pack;
        }

        inline unsigned long long packBytesLE64(const std::string& bytes, size_t off, size_t n) {
            unsigned long long pack = 0;
            for (size_t bi = 0; bi < n; ++bi)
                pack |= (unsigned long long)(unsigned char)bytes[off + bi] << (8 * bi);
            return pack;
        }

        // 按存储宽度（1/2/4/8 字节）把位模式解释为相应宽度的有符号立即数。
        inline long long signedForWidth(unsigned long long pack, int width) {
            if (width == 8) return (long long)pack;
            if (width == 4) return (long long)(int)(unsigned int)pack;
            if (width == 2) return (long long)(short)(unsigned short)pack;
            return (long long)(signed char)(unsigned char)pack;
        }

    }  // namespace detail
}  // namespace rp::cli
