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
#include "InterfaceInternal.h"

#include <bit>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::modules {
    using namespace interface_detail;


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

}  // namespace rp::modules
