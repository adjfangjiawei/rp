// 接口 v19 二进制序列化/读取（顺序分段解码、全文件尾校验和）与接口索引存储（账本读写、闲置龄剪枝）。
// v19 相对 v18：格式不变，仅版本失效——代码生成已变（静态单类型原生存储/签名，表达式统一 TVal），
// 升版使旧版编译的对象/接口不被新版复用。
// v17 相对 v16：格式不变，仅版本失效——v16 曾把含表达式层（exprs/stmts 未序列化）的文件也写入
// 接口，热缓存命中后语句整体丢失（print big.dog 第二次编译报错消失/链接缺 main）；新版加载点
// 对表达式层文件禁止写接口，升版使已污染的 v16 接口不被新版读取。
// v16 相对 v15：priority 改为每块实例属性（declared 记录删优先级字段，模块段后增块 priority 表
// 块号->浮点位）；调用记录增块实例号。含表达式层记录（表达式/语句/模板函数）的文件不写接口
// （见 ModuleSystem 加载点：那批记录无序列化形态，逐次重解析保证键正确）。
// v15 相对 v14：variable 记录尾增基本字面量字段（种类/类型名/整数文字/浮点位/布尔/字节串），值形态 5 为 BasicLit。
// v15 相对 v14：variable 记录尾增基本字面量字段（种类/类型名/整数文字/浮点位/布尔/字节串），值形态 5 为 BasicLit。
// v14 相对 v13：文本三段格式改二进制（varint/长度前缀字符串，见 serializeInterface 处布局注），
//   体积约为文本 1/4~1/5、解码免逐行分词与逐条校验和；魔数行与配置串同步升版，旧缓存靠新配置目录隔离。
// v13 相对 v12：格式不变；经再导出层成员导入定性修复（viaReexports 方向 + Variables 分类穿透）
//   改变了绑定结果，旧版写入的接口（序列化含解析期改写字段）会冻结旧定性，故升版强制失效。
// v12 相对 v11：variable 记录增 ImportBind 形态与 shared/importGlobal/nameImplicit 标志位；
// action import 记录尾增 flags（↑/global/shared）与 enclosingFunc（函数内 import）。
// v11 相对 v10：.rpmod 增 variable 记录（#20 变量声明/赋值源形态），function 记录末增块实例号。
// v10 相对 v9：module 记录末增 priority 字段（块显式优先级，存值+1，0=未指定）；
// v9 相对 v8：.rpmod 增函数/调用两类记录（#18）。版本行与配置串同步升版（旧缓存靠新配置目录隔离）。
// 声明与记录结构见 Interface.h；写入走 FsUtil 的原子写/配对写。
#include "ModuleInternal.h"

#include <bit>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::modules {

namespace {

        // ---- v15 二进制编解码原语：LEB128 varint / zigzag / 长度前缀字符串 ----
        // 布局见 serializeInterface 头注释。读侧游标全程边界校验，任一越界/溢出即失败
        // （回落重解析），与 v13 文本版“损坏即拒绝”语义一致。
        inline void putUvarint(std::string& out, uint64_t v) {
            do {
                unsigned char b = (unsigned char)(v & 0x7fULL);
                v >>= 7;
                if (v) b = (unsigned char)(b | 0x80);
                out.push_back((char)b);
            } while (v);
        }
        inline void putZigzag(std::string& out, long long v) {
            putUvarint(out, (uint64_t)((v << 1) ^ (v >> 63)));
        }
        inline void putStr(std::string& out, const std::string& s) {
            putUvarint(out, (uint64_t)s.size());
            out.append(s);
        }
        inline void putByte(std::string& out, unsigned char b) { out.push_back((char)b); }
        inline uint64_t loadU64LE(const char* p) {
            uint64_t v = 0;
            for (int i = 7; i >= 0; --i) v = (v << 8) | (uint64_t)(unsigned char)p[i];
            return v;
        }
        inline void putU64LE(std::string& out, uint64_t v) {
            for (int i = 0; i < 8; ++i) out.push_back((char)((v >> (8 * i)) & 0xffULL));
        }

        struct BinCursor {
            const char* p;
            const char* end;
            bool ok = true;
            uint64_t uvarint() {
                uint64_t v = 0;
                for (int shift = 0; shift < 70; shift += 7) {
                    if (p >= end) { ok = false; return 0; }
                    const unsigned char b = (unsigned char)*p++;
                    if (shift == 63 && b > 1) { ok = false; return 0; }  // 溢出 64 位（含续位）
                    v |= (uint64_t)(b & 0x7f) << shift;
                    if (!(b & 0x80)) return v;
                }
                ok = false;
                return 0;
            }
            int uvarintInt() {
                const uint64_t v = uvarint();
                if (v > 2147483647ULL) { ok = false; return 0; }
                return (int)v;
            }
            int zigzagInt() {
                const uint64_t v = uvarint();
                const long long s = (long long)((v >> 1) ^ (uint64_t)(-(long long)(v & 1ULL)));
                if (s < -2147483648LL || s > 2147483647LL) { ok = false; return 0; }
                return (int)s;
            }
            unsigned char byte() {
                if (p >= end) { ok = false; return 0; }
                return (unsigned char)*p++;
            }
            bool boolean() {
                const unsigned char b = byte();
                if (b > 1) ok = false;
                return b != 0;
            }
            std::string str() {
                const uint64_t len = uvarint();
                if (!ok || len > (uint64_t)(end - p)) { ok = false; return {}; }
                std::string s(p, (size_t)len);
                p += len;
                return s;
            }
            // 记录计数护栏：每条记录至少占 1 字节，计数大于剩余字节必为损坏（先于校验和拦住巨额预留）
            bool countSane(uint64_t n) { return ok && n <= (uint64_t)(end - p); }
        };

}  // namespace

        // v19 二进制布局（两文件同头，尾随全文件 FNV-1a 64 校验和；v19 与 v18 布局一致，仅魔数升版）：
        //   魔数行 "rp-module-interface 19\n" / "rp-binding-data 19\n"
        //   公共头：str config / str content / str stem / uvarint size / uvarint mtime
        //   .rpmod 段：uvarint 模块数 [zigzag 父 / str 段名 / line / col /
        //     uvarint 子数 (str 名 / byte 导出 / line / col)...]、
        //     uvarint 块priority数 [zigzag 块号 / u64 浮点位...]（v16 每块属性）、uvarint 函数数
        //     [str 名 / str 段 / zigzag 父函数 / byte 导出 / line / col / zigzag 块号]、
        //     uvarint 调用数 [str 段 / zigzag 所在函数 / zigzag 块号 / byte 带括号 / line / col / uvarint 路径段数+str...]、
        //     uvarint 变量数 [str 段 / zigzag 所在函数 / zigzag 块号 / byte 形态 / byte 值形态 /
        //     byte 标志(1导出2冒号等式4shared8importGlobal16名隐式) / line / col / str 名 /
        //     uvarint lhs段数+str... / uvarint 值段数+str... / byte 基本种类 / str 类型名 / str 整数文字 / u64 浮点位 / byte 布尔 / str 字节串]
        //   .bnd 段：uvarint 动作数 [byte 是否导入 / line / col / (导入: str 绑定名 / uvarint 路径段数+str... /
        //     str 引号路径 / str 段 / byte 标志(1再导出2global4shared) / zigzag 所在函数；
        //     取消导入: uvarint 路径段数+str... / str 段)]
        // 相对 v13 文本格式：无索引段/逐条校验/行切分，顺序解码、单遍全文件校验，
        //   体积约为文本 1/4~1/5（vardecl40000 的 .rpmod 31MB→约 8MB），解码免逐行分词与堆分配。
        std::pair<std::string, std::string> serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            const auto buildHeader = [&](const char* magicLine) {
                std::string out = magicLine;
                putStr(out, configHashHexImpl());
                putStr(out, contentHash);
                putStr(out, parsed.stem);
                putUvarint(out, size);
                putUvarint(out, (uint64_t)mtime);
                return out;
            };
            const auto reserveFor = [&](std::string& out) {
                out.reserve(4096 + parsed.declared.size() * 24 + parsed.functions.size() * 24 +
                            parsed.calls.size() * 16 + parsed.variables.size() * 40 + parsed.actions.size() * 24);
            };
            std::string rpmod = buildHeader("rp-module-interface 19\n");
            reserveFor(rpmod);
            putUvarint(rpmod, (uint64_t)parsed.declared.size());
            for (const DeclaredModule& decl : parsed.declared) {
                putZigzag(rpmod, decl.parent);
                putStr(rpmod, decl.segment);
                putUvarint(rpmod, (uint64_t)decl.line);
                putUvarint(rpmod, (uint64_t)decl.col);
                putUvarint(rpmod, (uint64_t)decl.childCount);
                for (const DeclaredChild& child : parsed.childrenOf(decl)) {
                    putStr(rpmod, child.name);
                    putByte(rpmod, child.exported ? 1 : 0);
                    putUvarint(rpmod, (uint64_t)child.line);
                    putUvarint(rpmod, (uint64_t)child.col);
                }
            }
            putUvarint(rpmod, (uint64_t)parsed.blockPrios.size());
            for (const auto& [bid, pv] : parsed.blockPrios) {
                putZigzag(rpmod, bid);
                putU64LE(rpmod, std::bit_cast<uint64_t>(pv));
            }
            putUvarint(rpmod, (uint64_t)parsed.functions.size());
            for (const FunctionDecl& fn : parsed.functions) {
                putStr(rpmod, fn.name);
                putStr(rpmod, fn.segment);
                putZigzag(rpmod, fn.parentFunc);
                putByte(rpmod, fn.exported ? 1 : 0);
                putUvarint(rpmod, (uint64_t)fn.location.line);
                putUvarint(rpmod, (uint64_t)fn.location.col);
                putZigzag(rpmod, fn.blockId);
            }
            putUvarint(rpmod, (uint64_t)parsed.calls.size());
            for (const CallSite& call : parsed.calls) {
                putStr(rpmod, call.segment);
                putZigzag(rpmod, call.enclosingFunc);
                putZigzag(rpmod, call.blockId);
                putByte(rpmod, call.paren ? 1 : 0);
                putUvarint(rpmod, (uint64_t)call.location.line);
                putUvarint(rpmod, (uint64_t)call.location.col);
                putUvarint(rpmod, (uint64_t)call.parts.size());
                for (const std::string& part : call.parts) putStr(rpmod, part);
            }
            putUvarint(rpmod, (uint64_t)parsed.variables.size());
            for (const VarStmt& var : parsed.variables) {
                putStr(rpmod, var.segment);
                putZigzag(rpmod, var.enclosingFunc);
                putZigzag(rpmod, var.blockId);
                putByte(rpmod, (unsigned char)var.form);
                putByte(rpmod, (unsigned char)var.valueKind);
                putByte(rpmod, (unsigned char)((var.exported ? 1 : 0) | (var.colonEq ? 2 : 0) | (var.shared ? 4 : 0) |
                                                (var.importGlobal ? 8 : 0) | (var.nameImplicit ? 16 : 0) | (var.unsafe ? 32 : 0) |
                                                (var.heap ? 64 : 0) | (var.weak ? 128 : 0)));
                putUvarint(rpmod, (uint64_t)var.location.line);
                putUvarint(rpmod, (uint64_t)var.location.col);
                putStr(rpmod, var.name);
                putUvarint(rpmod, (uint64_t)var.lhsParts.size());
                for (const std::string& part : var.lhsParts) putStr(rpmod, part);
                putUvarint(rpmod, (uint64_t)var.valueParts.size());
                for (const std::string& part : var.valueParts) putStr(rpmod, part);
                putByte(rpmod, (unsigned char)var.basicKind);
                putStr(rpmod, var.basicType);
                putStr(rpmod, var.intText);
                putU64LE(rpmod, std::bit_cast<unsigned long long>(var.floatValue));
                putByte(rpmod, var.boolValue ? 1 : 0);
                putStr(rpmod, var.textValue);
            }
            putU64LE(rpmod, fnvMix(14695981039346656037ULL, std::string_view(rpmod)));

            std::string bnd = buildHeader("rp-binding-data 19\n");
            reserveFor(bnd);
            putUvarint(bnd, (uint64_t)parsed.actions.size());
            for (const Action& action : parsed.actions) {
                putByte(bnd, action.isImport ? 1 : 0);
                putUvarint(bnd, (uint64_t)action.location.line);
                putUvarint(bnd, (uint64_t)action.location.col);
                if (action.isImport) {
                    putStr(bnd, action.bindName);
                    putUvarint(bnd, (uint64_t)action.parts.size());
                    for (const std::string& part : action.parts) putStr(bnd, part);
                    putStr(bnd, action.path);
                    putStr(bnd, action.segment);
                    putByte(bnd, (unsigned char)((action.reexported ? 1 : 0) | (action.globalImport ? 2 : 0) |
                                                  (action.sharedImport ? 4 : 0)));
                    putZigzag(bnd, action.enclosingFunc);
                } else {
                    putUvarint(bnd, (uint64_t)action.parts.size());
                    for (const std::string& part : action.parts) putStr(bnd, part);
                    putStr(bnd, action.segment);
                }
            }
            putU64LE(bnd, fnvMix(14695981039346656037ULL, std::string_view(bnd)));
            return {std::move(rpmod), std::move(bnd)};
        }

        // v15 参数 modulesOnly/actionsOnly 保留签名兼容：二进制单遍顺序解码，文件种类由魔数行
        // 决定（.rpmod 解声明四段、.bnd 解动作段），两参数不再改变解码范围（v13 modulesOnly
        // 本就物化函数/调用/变量三段，仅跳动作；.rpmod 内无动作记录）。
        bool readInterface(const std::filesystem::path& path, InterfaceData& data, bool modulesOnly, bool actionsOnly) {
            (void)modulesOnly;
            (void)actionsOnly;
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return false;
            struct stat info {};
            if (::fstat(fd, &info) != 0 || info.st_size <= 0) {
                ::close(fd);
                return false;
            }
            const size_t size = (size_t)info.st_size;
            void* mapped = nullptr;
            struct MappingGuard {
                void* address;
                size_t length;
                int fd;
                ~MappingGuard() {
                    if (address) ::munmap(address, length);
                    ::close(fd);
                }
            };
            std::string owned;
            // 小接口(常态: 每文件数百字节~数十 KB)直接 read 入缓冲: open/read/close 三个
            // 系统调用, 省去 mmap/munmap 与按页换入; 大接口(深嵌套单文件 MB 级)仍 mmap,
            // 按索引偏移只触碰被读记录的页, 不整文件拷贝。
            if (size <= 65536) {
                owned.resize(size);
                size_t got = 0;
                while (got < size) {
                    const ssize_t part = ::read(fd, owned.data() + got, size - got);
                    if (part <= 0) { ::close(fd); return false; }
                    got += (size_t)part;
                }
            } else {
                mapped = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                if (mapped == MAP_FAILED) { ::close(fd); return false; }
            }
            MappingGuard guard{mapped, size, fd};
            const std::string_view whole = mapped ? std::string_view(static_cast<const char*>(mapped), size)
                                                  : std::string_view(owned);
            data = InterfaceData{};
            try {
                const size_t nl = whole.find('\n');
                if (nl == std::string_view::npos || whole.size() < nl + 1 + 8) return false;
                const std::string_view magic = whole.substr(0, nl);
                const bool isBinding = magic == "rp-binding-data 19";
                if (!isBinding && magic != "rp-module-interface 19") return false;
                BinCursor cur{whole.data() + nl + 1, whole.data() + whole.size() - 8};
                if (cur.str() != configHashHexImpl()) return false;
                data.content = cur.str();
                data.stem = cur.str();
                data.size = cur.uvarint();
                data.mtime = (unsigned long long)cur.uvarint();
                if (!cur.ok) return false;
                const auto readParts = [&]() {
                    std::vector<std::string> parts;
                    const uint64_t n = cur.uvarint();
                    if (!cur.countSane(n)) return parts;
                    parts.reserve((size_t)n);
                    for (uint64_t i = 0; i < n; ++i) parts.push_back(cur.str());
                    return parts;
                };
                if (isBinding) {
                    const uint64_t count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    data.actions.reserve((size_t)count);
                    for (uint64_t i = 0; i < count; ++i) {
                        Action action;
                        action.isImport = cur.boolean();
                        action.location = {"", cur.uvarintInt(), cur.uvarintInt()};
                        if (action.isImport) {
                            action.bindName = cur.str();
                            action.parts = readParts();
                            action.path = cur.str();
                            action.segment = cur.str();
                            const unsigned char flags = cur.byte();
                            if ((flags & ~7u) != 0) cur.ok = false;
                            action.reexported = (flags & 1) != 0;
                            action.globalImport = (flags & 2) != 0;
                            action.sharedImport = (flags & 4) != 0;
                            action.enclosingFunc = cur.zigzagInt();
                        } else {
                            action.parts = readParts();
                            action.segment = cur.str();
                        }
                        if (!cur.ok) return false;
                        data.actions.push_back(std::move(action));
                    }
                } else {
                    uint64_t count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    data.modules.reserve((size_t)count);
                    for (uint64_t i = 0; i < count; ++i) {
                        NamedDecl decl;
                        decl.parent = cur.zigzagInt();
                        decl.segment = cur.str();
                        decl.line = cur.uvarintInt();
                        decl.col = cur.uvarintInt();
                        const uint64_t childCount = cur.uvarint();
                        if (!cur.countSane(childCount)) return false;
                        decl.children.reserve((size_t)childCount);
                        for (uint64_t ci = 0; ci < childCount; ++ci) {
                            DeclaredChild child;
                            child.name = cur.str();
                            child.exported = cur.boolean();
                            child.line = cur.uvarintInt();
                            child.col = cur.uvarintInt();
                            decl.children.push_back(std::move(child));
                        }
                        if (!cur.ok) return false;
                        if (decl.parent < -1 || decl.parent >= (int)data.modules.size()) return false;
                        data.modules.push_back(std::move(decl));
                    }
                    count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    for (uint64_t i = 0; i < count; ++i) {
                        const int bid = cur.zigzagInt();
                        if ((size_t)(cur.end - cur.p) < 8) { cur.ok = false; break; }
                        const double pv = std::bit_cast<double>(loadU64LE(cur.p));
                        cur.p += 8;
                        if (cur.ok) data.blockPrios[bid] = pv;
                    }
                    if (!cur.ok) return false;
                    count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    data.functions.reserve((size_t)count);
                    for (uint64_t i = 0; i < count; ++i) {
                        FunctionDecl fn;
                        fn.name = cur.str();
                        fn.segment = cur.str();
                        fn.parentFunc = cur.zigzagInt();
                        fn.exported = cur.boolean();
                        fn.location = {"", cur.uvarintInt(), cur.uvarintInt()};
                        fn.blockId = cur.zigzagInt();
                        if (!cur.ok) return false;
                        data.functions.push_back(std::move(fn));
                    }
                    count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    data.calls.reserve((size_t)count);
                    for (uint64_t i = 0; i < count; ++i) {
                        CallSite call;
                        call.segment = cur.str();
                        call.enclosingFunc = cur.zigzagInt();
                        call.blockId = cur.zigzagInt();
                        call.paren = cur.boolean();
                        call.location = {"", cur.uvarintInt(), cur.uvarintInt()};
                        call.parts = readParts();
                        if (!cur.ok) return false;
                        data.calls.push_back(std::move(call));
                    }
                    count = cur.uvarint();
                    if (!cur.countSane(count)) return false;
                    data.variables.reserve((size_t)count);
                    for (uint64_t i = 0; i < count; ++i) {
                        VarStmt var;
                        var.segment = cur.str();
                        var.enclosingFunc = cur.zigzagInt();
                        var.blockId = cur.zigzagInt();
                        const unsigned char form = cur.byte();
                        const unsigned char vkind = cur.byte();
                        const unsigned char flags = cur.byte();
                        if (form > 7 || vkind > 5) cur.ok = false;
                        var.form = static_cast<VarForm>(form);
                        var.valueKind = static_cast<VarValueKind>(vkind);
                        var.exported = (flags & 1) != 0;
                        var.colonEq = (flags & 2) != 0;
                        var.shared = (flags & 4) != 0;
                        var.importGlobal = (flags & 8) != 0;
                        var.nameImplicit = (flags & 16) != 0;
                        var.unsafe = (flags & 32) != 0;
                        var.heap = ((flags & 64) != 0) || var.unsafe;
                        var.weak = (flags & 128) != 0;
                        var.location = {"", cur.uvarintInt(), cur.uvarintInt()};
                        var.name = cur.str();
                        var.lhsParts = readParts();
                        var.valueParts = readParts();
                        const unsigned char bkind = cur.byte();
                        if (bkind > 5) cur.ok = false;
                        var.basicKind = static_cast<BasicKind>(bkind);
                        var.basicType = cur.str();
                        var.intText = cur.str();
                        uint64_t fbits = 0;
                        if ((size_t)(cur.end - cur.p) < 8) cur.ok = false;
                        else { fbits = loadU64LE(cur.p); cur.p += 8; }
                        var.floatValue = std::bit_cast<double>(fbits);
                        var.boolValue = cur.boolean();
                        var.textValue = cur.str();
                        if (!cur.ok) return false;
                        data.variables.push_back(std::move(var));
                    }
                }
                if (!cur.ok || cur.p != cur.end) return false;
                return loadU64LE(whole.data() + whole.size() - 8) ==
                       fnvMix(14695981039346656037ULL, whole.substr(0, whole.size() - 8));
            } catch (...) {
                return false;
            }
        }

        std::map<std::string, CacheIndexEntry> readIndex(const std::filesystem::path& path) {
            std::map<std::string, CacheIndexEntry> result;
            std::string text;
            if (!readTextFile(path, text)) return result;
            // 手工按行/制表分段 + 手工十进制解析(旧 istringstream+stoull 每行构造流并分配):
            // 字段数异常或数字非法跳过该行, 与旧 catch 后 continue 语义一致(含负号回绕)。
            const auto parseLegacyULL = [](std::string_view field, unsigned long long& value) -> bool {
                if (field.empty()) return false;
                bool negative = false;
                if (field[0] == '-') { negative = true; field.remove_prefix(1); }
                else if (field[0] == '+') field.remove_prefix(1);
                if (field.empty()) return false;
                unsigned long long parsed = 0;
                for (const char ch : field) {
                    if (ch < '0' || ch > '9') return false;
                    parsed = parsed * 10ULL + (unsigned long long)(ch - '0');
                }
                value = negative ? 0ULL - parsed : parsed;
                return true;
            };
            const std::string_view whole(text);
            size_t cursor = 0;
            while (cursor < whole.size()) {
                const size_t newline = whole.find('\n', cursor);
                const std::string_view line = whole.substr(cursor, newline == std::string_view::npos ? std::string_view::npos : newline - cursor);
                cursor = newline == std::string_view::npos ? whole.size() : newline + 1;
                if (line.empty()) continue;
                std::string_view fields[4];
                size_t fieldCount = 0;
                size_t begin = 0;
                while (true) {
                    const size_t tab = line.find('\t', begin);
                    const std::string_view field = line.substr(begin, tab == std::string_view::npos ? std::string_view::npos : tab - begin);
                    if (fieldCount >= 4) { fieldCount = 5; break; }
                    fields[fieldCount++] = field;
                    if (tab == std::string_view::npos) break;
                    begin = tab + 1;
                }
                if (fieldCount != 4) continue;
                unsigned long long size = 0, mtime = 0;
                if (!parseLegacyULL(fields[2], size) || !parseLegacyULL(fields[3], mtime)) continue;
                result[std::string(fields[0])] = {std::string(fields[1]), size, mtime};
            }
            return result;
        }

        void writeIndex(const std::filesystem::path& path, const std::map<std::string, CacheIndexEntry>& index) {
            try {
                FileLock lock(path.string() + ".lock");
                std::map<std::string, CacheIndexEntry> merged = readIndex(path);  // 锁内合并，避免并发进程丢条目
                for (const auto& [key, entry] : index) merged[key] = entry;
                std::string text;
                for (const auto& [key, entry] : merged) {
                    text += key + "\t" + entry.content + "\t" + std::to_string(entry.size) + "\t" + std::to_string(entry.mtime) + "\n";
                }
                writeAtomicUnlocked(path, text);
            } catch (...) {
            }
        }


        // 缓存剪枝（按闲置时长）：接口文件名由 (内容哈希,stem) 派生，内容变更后的旧接口成孤儿，
        // 长期运行下缓存目录只增不减。落盘轮次结束时扫一遍：未被现行索引引用、且在
        // RP_MODULE_CACHE_PRUNE_DAYS 天（默认 30，<=0 关闭）内未被写过的 .rpmod 删除。
        // 只在本次运行索引规模达阈值的轮次执行（小运行不为大缓存目录付扫描成本）；
        // 年龄阈值同时保护并发进程刚写出、尚未进索引的文件。任何失败一律吞掉，绝不影响编译。

        void pruneStaleInterfaces(size_t indexSize, const std::map<std::string, CacheIndexEntry>* loadedIndex) {
            try {
                if (indexSize < 256) return;
                long days = 30;
                if (const char* env = std::getenv("RP_MODULE_CACHE_PRUNE_DAYS"); env && *env) {
                    char* end = nullptr;
                    days = std::strtol(env, &end, 10);
                    if (end == env) days = 30;
                }
                if (days <= 0) return;
                if (days > 36500) days = 36500;
                const std::filesystem::path dir = configCacheDir();
                std::unordered_set<std::string> referenced;
                // 索引已完整加载在内存时引用集即内存映射（免落盘后回读解析整份 index.tsv）；
                // 未加载才回读（writeIndex 已把本轮条目合并落盘，回读结果即当前引用集）
                const std::map<std::string, CacheIndexEntry> fresh = loadedIndex ? *loadedIndex : readIndex(dir / "index.tsv");
                for (const auto& entry : fresh) {
                    referenced.insert(interfaceFileName(entry.second.content, std::filesystem::path(entry.first).stem().string()));
                    referenced.insert(bindingFileName(entry.second.content, std::filesystem::path(entry.first).stem().string()));
                }
                const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days);
                std::error_code error;
                for (const std::filesystem::directory_entry& item : std::filesystem::directory_iterator(dir, error)) {
                    const std::filesystem::path& path = item.path();
                    if (path.extension() != ".rpmod" && path.extension() != ".bnd") continue;
                    if (referenced.count(path.filename().string())) continue;
                    std::error_code timeError;
                    const auto written = std::filesystem::last_write_time(path, timeError);
                    if (timeError || written >= cutoff) continue;
                    std::error_code removeError;
                    std::filesystem::remove(path, removeError);
                }
            } catch (...) {
            }
        }

        // ---- 目录指纹与持久发现映射 ----
        // 指纹只用 stat（文件名+size+mtime），不读文件内容。指纹不变时直接用持久映射
        // （根名->声明文件）定位候选，不重扫目录、不 peek；指纹变化才重扫，且只 peek 模块声明行。

}  // namespace rp::modules
