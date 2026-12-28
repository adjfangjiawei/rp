// 接口 v13 文本序列化/读取（三阶段定位校验、按需分读）与接口索引存储（账本读写、闲置龄剪枝）。
// v13 相对 v12：格式不变；经再导出层成员导入定性修复（viaReexports 方向 + Variables 分类穿透）
//   改变了绑定结果，旧版写入的接口（序列化含解析期改写字段）会冻结旧定性，故升版强制失效。
// v12 相对 v11：variable 记录增 ImportBind 形态与 shared/importGlobal/nameImplicit 标志位；
// action import 记录尾增 flags（↑/global/shared）与 enclosingFunc（函数内 import）。
// v11 相对 v10：.rpmod 增 variable 记录（#20 变量声明/赋值源形态），function 记录末增块实例号。
// v10 相对 v9：module 记录末增 priority 字段（块显式优先级，存值+1，0=未指定）；
// v9 相对 v8：.rpmod 增函数/调用两类记录（#18）。版本行与配置串同步升版（旧缓存靠新配置目录隔离）。
// 声明与记录结构见 Interface.h；写入走 FsUtil 的原子写/配对写。
#include "ModuleInternal.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::modules {

        std::pair<std::string, std::string> serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            const size_t moduleCount = parsed.declared.size();
            const size_t funcCount = parsed.functions.size();
            const size_t callCount = parsed.calls.size();
            const size_t varCount = parsed.variables.size();
            const size_t actionCount = parsed.actions.size();
            const size_t recordCount = moduleCount + funcCount + callCount + varCount + actionCount;
            std::string scratch;
                        const auto buildRecord = [&](size_t i, std::string& out) {
                out.clear();
                if (i < moduleCount) {
                    const DeclaredModule& decl = parsed.declared[i];
                    out += "module ";
                    if (decl.parent < 0) out += "-1";
                    else appendUint(out, (uint64_t)decl.parent);
                    out += ' ';
                    out += decl.segment;
                    out += ' ';
                    appendUint(out, decl.line);
                    out += ' ';
                    appendUint(out, decl.col);
                    out += ' ';
                    if (decl.childHead < 0) {
                        out += '-';
                    } else {
                        bool firstChild = true;
                        for (const DeclaredChild& child : parsed.childrenOf(decl)) {
                            if (!firstChild) out += ',';
                            firstChild = false;
                            out += child.name;
                            out += ':';
                            out += child.exported ? '1' : '0';
                            out += ':';
                            appendUint(out, child.line);
                            out += ':';
                            appendUint(out, child.col);
                        }
                    }
                    out += ' ';
                    appendUint(out, (uint64_t)(decl.priority + 1));
                } else if (i < moduleCount + funcCount) {
                    const FunctionDecl& fn = parsed.functions[i - moduleCount];
                    out += "function ";
                    out += fn.name;
                    out += ' ';
                    out += fn.segment.empty() ? "-" : fn.segment;
                    out += ' ';
                    if (fn.parentFunc < 0) out += "-1";
                    else appendUint(out, (uint64_t)fn.parentFunc);
                    out += ' ';
                    out += fn.exported ? '1' : '0';
                    out += ' ';
                    appendUint(out, fn.location.line);
                    out += ' ';
                    appendUint(out, fn.location.col);
                    out += ' ';
                    if (fn.blockId < 0) out += "-1";
                    else appendUint(out, (uint64_t)fn.blockId);  // v11：块实例号
                } else if (i < moduleCount + funcCount + callCount) {
                    const CallSite& call = parsed.calls[i - moduleCount - funcCount];
                    out += "call ";
                    out += call.segment.empty() ? "-" : call.segment;
                    out += ' ';
                    if (call.enclosingFunc < 0) out += "-1";
                    else appendUint(out, (uint64_t)call.enclosingFunc);
                    out += ' ';
                    out += call.paren ? '1' : '0';
                    out += ' ';
                    appendUint(out, call.location.line);
                    out += ' ';
                    appendUint(out, call.location.col);
                    out += ' ';
                    for (size_t pi = 0; pi < call.parts.size(); ++pi) {
                        if (pi) out += '.';
                        out += call.parts[pi];
                    }
                } else if (i < moduleCount + funcCount + callCount + varCount) {
                    const VarStmt& var = parsed.variables[i - moduleCount - funcCount - callCount];
                    out += "variable ";
                    out += var.segment.empty() ? "-" : var.segment;
                    out += ' ';
                    if (var.enclosingFunc < 0) out += "-1";
                    else appendUint(out, (uint64_t)var.enclosingFunc);
                    out += ' ';
                    if (var.blockId < 0) out += "-1";
                    else appendUint(out, (uint64_t)var.blockId);
                    out += ' ';
                    // packed 紧凑字段（'.' 分隔，点分路径只出现在末字段）：form.vkind.exp.flags.line.col.name.lhs(+分隔).value
                    // flags 位：1=colonEq 2=shared 4=importGlobal 8=nameImplicit
                    appendUint(out, (uint64_t)(uint8_t)var.form);
                    out += '.';
                    appendUint(out, (uint64_t)(uint8_t)var.valueKind);
                    out += '.';
                    out += var.exported ? '1' : '0';
                    out += '.';
                    appendUint(out, (uint64_t)((var.colonEq ? 1u : 0u) | (var.shared ? 2u : 0u) | (var.importGlobal ? 4u : 0u) | (var.nameImplicit ? 8u : 0u)));
                    out += '.';
                    appendUint(out, var.location.line);
                    out += '.';
                    appendUint(out, var.location.col);
                    out += '.';
                    out += var.name;
                    out += '.';
                    for (size_t pi = 0; pi < var.lhsParts.size(); ++pi) {
                        if (pi) out += '+';
                        out += var.lhsParts[pi];
                    }
                    out += '.';
                    if (var.valueKind != VarValueKind::Ref) {
                        out += '-';
                    } else {
                        for (size_t pi = 0; pi < var.valueParts.size(); ++pi) {
                            if (pi) out += '.';
                            out += var.valueParts[pi];
                        }
                    }
                } else {
                    const Action& action = parsed.actions[i - moduleCount - funcCount - callCount - varCount];
                    const auto appendJoined = [&](const std::vector<std::string>& parts) {
                        for (size_t pi = 0; pi < parts.size(); ++pi) {
                            if (pi) out += '.';
                            out += parts[pi];
                        }
                    };
                    if (action.isImport) {
                        out += "action import ";
                        appendUint(out, action.location.line);
                        out += ' ';
                        appendUint(out, action.location.col);
                        out += ' ';
                        out += action.bindName.empty() ? "-" : action.bindName;
                        out += ' ';
                        if (action.parts.empty()) out += '-';
                        else appendJoined(action.parts);
                        out += ' ';
                        if (action.path.empty()) {
                            out += '-';
                        } else {
                            appendUint(out, (uint64_t)action.path.size());
                            out += ':';
                            out += action.path;
                        }
                        out += ' ';
                        out += action.segment.empty() ? "-" : action.segment;
                        out += ' ';
                        appendUint(out, (uint64_t)((action.reexported ? 1u : 0u) | (action.globalImport ? 2u : 0u) | (action.sharedImport ? 4u : 0u)));
                        out += ' ';
                        if (action.enclosingFunc < 0) out += "-1";
                        else appendUint(out, (uint64_t)action.enclosingFunc);
                    } else {
                        out += "action unimport ";
                        appendUint(out, action.location.line);
                        out += ' ';
                        appendUint(out, action.location.col);
                        out += ' ';
                        appendJoined(action.parts);
                        out += ' ';
                        out += action.segment.empty() ? "-" : action.segment;
                    }
                }
            };

            std::vector<size_t> recordSizes;
            std::vector<uint64_t> checksums;
            recordSizes.reserve(recordCount);
            checksums.reserve(recordCount);
            // 记录正文单遍建成（旧实现第二遍逐条 buildRecord 重拼进 text，正文构建成本付两遍）：
            // 先算尺寸/校验并把正文顺序落入 recordsText，偏移不动点只用尺寸做算术，最后拼装落盘。
            size_t estimate = 0;
            for (const DeclaredModule& decl : parsed.declared) {
                estimate += 28 + decl.segment.size();
                for (const DeclaredChild& child : parsed.childrenOf(decl)) estimate += child.name.size() + 14;
            }
            for (const FunctionDecl& fn : parsed.functions) estimate += 24 + fn.name.size() + fn.segment.size();
            for (const CallSite& call : parsed.calls) {
                estimate += 24 + call.segment.size();
                for (const std::string& part : call.parts) estimate += part.size() + 1;
            }
            for (const VarStmt& var : parsed.variables) {
                estimate += 48 + var.segment.size() + var.name.size();
                for (const std::string& part : var.lhsParts) estimate += part.size() + 1;
                for (const std::string& part : var.valueParts) estimate += part.size() + 1;
            }
            for (const Action& action : parsed.actions) {
                estimate += 40;
                if (action.isImport) {
                    for (const std::string& part : action.parts) estimate += part.size() + 1;
                    estimate += action.path.size() + action.bindName.size() + action.segment.size();
                } else {
                    for (const std::string& part : action.parts) estimate += part.size() + 1;
                    estimate += action.segment.size();
                }
            }
            std::string modulesText;
            std::string actionsText;
            modulesText.reserve(estimate);
            for (size_t i = 0; i < recordCount; ++i) {
                buildRecord(i, scratch);
                recordSizes.push_back(scratch.size());
                uint64_t h = fnvMix(14695981039346656037ULL, scratch);
                h = fnvMix(h, "\n");
                checksums.push_back(h);
                std::string& partText = i < moduleCount + funcCount + callCount + varCount ? modulesText : actionsText;
                partText += scratch;
                partText += '\n';
            }

            std::string headerCommon = "config ";
            headerCommon += configHashHexImpl();
            headerCommon += "\ncontent ";
            headerCommon += contentHash;
            headerCommon += "\nstem ";
            headerCommon += parsed.stem;
            headerCommon += "\nledger ";
            appendUint(headerCommon, size);
            headerCommon += ' ';
            appendUint(headerCommon, mtime);
            headerCommon += ' ';
            headerCommon += contentHash;
            headerCommon += '\n';
            const std::string checksumLine = "index-checksum 0000000000000000\n";
            const std::string recordsLine = "records\n";
            // 单文件拼装（.rpmod/.bnd 共用同一组装）：版本行+公共头+本文件索引计数，
            // 索引序号为本文件内序号，偏移不动点在本文件内迭代；字段/校验格式与 v7 单文件版同构。
            const auto assemble = [&](const char* firstLine, bool isModule, size_t partBegin, size_t partCount,
                                      const std::string& partText) -> std::string {
                std::string header = firstLine;
                header += headerCommon;
                header += "index ";
                appendUint(header, partCount);
                header += '\n';
                const auto kindPrefix = [&](size_t k) -> const char* {
                    if (!isModule) return "action ";
                    if (k < moduleCount) return "module ";
                    if (k < moduleCount + funcCount) return "function ";
                    if (k < moduleCount + funcCount + callCount) return "call ";
                    return "variable ";
                };
                const auto indexLineLength = [&](size_t num, uint64_t offset, size_t recSize) -> size_t {
                    // "<kind> i off len hex\n"：仅算字符数，不拼字符串
                    return std::string_view(kindPrefix(num)).size() + digits10(num) + 1 + digits10(offset) + 1 + digits10(recSize + 1) + 1 + 16 + 1;
                };
                std::vector<uint64_t> offsets(partCount, 0);
                std::vector<uint64_t> nextOffsets(partCount, 0);
                for (int iteration = 0; iteration < 32; ++iteration) {
                    uint64_t position = header.size() + checksumLine.size() + recordsLine.size();
                    for (size_t k = 0; k < partCount; ++k) position += indexLineLength(k, offsets[k], recordSizes[partBegin + k]);
                    uint64_t current = position;
                    for (size_t k = 0; k < partCount; ++k) {
                        nextOffsets[k] = current;
                        current += recordSizes[partBegin + k] + 1;
                    }
                    if (nextOffsets == offsets) break;
                    offsets.swap(nextOffsets);
                }
                std::string text;
                text.reserve(header.size() + checksumLine.size() + recordsLine.size() + partText.size() + partCount * 40);
                text += header;
                for (size_t k = 0; k < partCount; ++k) {
                    text += kindPrefix(k);
                    appendUint(text, k);
                    text += ' ';
                    appendUint(text, offsets[k]);
                    text += ' ';
                    appendUint(text, recordSizes[partBegin + k] + 1);
                    text += ' ';
                    appendHex64(text, checksums[partBegin + k]);
                    text += '\n';
                }
                // 索引整体校验覆盖已写出的头+索引段(text 前缀), 直接在视图上算, 免 consumed 拷贝
                const uint64_t indexHash = fnvMix(14695981039346656037ULL, std::string_view(text));
                text += "index-checksum ";
                appendHex64(text, indexHash);
                text += '\n';
                text += recordsLine;
                text += partText;
                return text;
            };
            return {assemble("rp-module-interface 13\n", true, 0, moduleCount + funcCount + callCount + varCount, modulesText),
                    assemble("rp-binding-data 13\n", false, moduleCount + funcCount + callCount + varCount, actionCount, actionsText)};
        }

        // 接口读取（mmap）：文件映射后按头→索引→记录三阶段在视图上前进，
        // 记录只按索引偏移取其字节范围并逐条校验；未被索引的字节不触碰（由 OS 按页换入）。
        // modulesOnly/actionsOnly：只物化对应类记录（逐条校验仍全做）；v8 两文件各含一类，
        // 调用方分读 .rpmod/.bnd 后自行合并（data 在入口重置，合并须用临时 InterfaceData）

        bool readInterface(const std::filesystem::path& path, InterfaceData& data, bool modulesOnly, bool actionsOnly) {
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
            // 栈上分词(免每行/每记录一次 vector 分配); 超过 8 个 token 以 count=9 哨兵
            // 让所有既有“t.size()==N”检查失败, 与旧的“多于预期即拒绝”语义一致。
            struct SplitTokens {
                std::string_view parts[8];
                size_t count = 0;
                const std::string_view& operator[](size_t i) const { return parts[i]; }
            };
            const auto splitTokens = [](std::string_view text) {
                SplitTokens result;
                size_t i = 0;
                while (i < text.size()) {
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) ++i;
                    if (i >= text.size()) break;
                    const size_t begin = i;
                    while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') ++i;
                    if (result.count >= 8) { result.count = 9; return result; }
                    result.parts[result.count++] = text.substr(begin, i - begin);
                }
                return result;
            };
            // 手工十进制解析: 旧 std::stoull(std::string(...)) 每字段一次堆分配+locale+异常路径;
            // 非法字符/空串仍抛异常被外层捕获拒绝, 与旧语义一致。
            const auto parseULL = [](std::string_view text) -> unsigned long long {
                if (text.empty()) throw std::runtime_error("bad number");
                unsigned long long value = 0;
                for (const char ch : text) {
                    if (ch < '0' || ch > '9') throw std::runtime_error("bad number");
                    value = value * 10ULL + (unsigned long long)(ch - '0');
                }
                return value;
            };
            const auto parseInt = [&](std::string_view text) -> int {
                if (!text.empty() && text[0] == '-') return -(int)parseULL(text.substr(1));
                return (int)parseULL(text);
            };
            const auto parseHex64 = [](std::string_view text, uint64_t& value) -> bool {
                if (text.size() != 16) return false;
                uint64_t result = 0;
                for (const char ch : text) {
                    result <<= 4;
                    if (ch >= '0' && ch <= '9') result |= (uint64_t)(ch - '0');
                    else if (ch >= 'a' && ch <= 'f') result |= (uint64_t)(ch - 'a' + 10);
                    else if (ch >= 'A' && ch <= 'F') result |= (uint64_t)(ch - 'A' + 10);
                    else return false;
                }
                value = result;
                return true;
            };
            size_t cursor = 0;
            auto nextLine = [&]() -> std::string_view {
                if (cursor >= whole.size()) return {};
                const size_t newline = whole.find('\n', cursor);
                if (newline == std::string_view::npos) return {};
                std::string_view line = whole.substr(cursor, newline - cursor);
                cursor = newline + 1;
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                return line;
            };
            struct IndexEntry {
                int kind = 0;  // 0 module / 1 action / 2 function / 3 call
                std::string_view key;
                uint64_t offset = 0;
                uint64_t length = 0;
                uint64_t checksum = 0;
            };
            std::vector<IndexEntry> entries;
            try {
                std::string_view line = nextLine();  // 阶段一：头（只读视图头部若干行）
                if (line != "rp-module-interface 13" && line != "rp-binding-data 13") return false;
                line = nextLine();
                const auto config = splitTokens(line);
                if (config.count != 2 || config[0] != "config" || config[1] != configHashHexImpl()) return false;
                line = nextLine();
                const auto content = splitTokens(line);
                if (content.count != 2 || content[0] != "content") return false;
                data.content = std::string(content[1]);
                line = nextLine();
                const auto stemLine = splitTokens(line);
                if (stemLine.count != 2 || stemLine[0] != "stem") return false;
                data.stem = std::string(stemLine[1]);
                line = nextLine();
                const auto ledger = splitTokens(line);
                if (ledger.count != 4 || ledger[0] != "ledger" || ledger[3] != data.content) return false;
                data.size = parseULL(ledger[1]);
                data.mtime = parseULL(ledger[2]);
                line = nextLine();
                const auto index = splitTokens(line);
                if (index.count != 2 || index[0] != "index") return false;
                const unsigned long long count = parseULL(index[1]);
                entries.reserve(count <= size ? (size_t)count : 0);  // 畸形大计数不预留(后续逐行必失败)
                for (unsigned long long i = 0; i < count; ++i) {  // 阶段二：索引（整体校验在下方）
                    line = nextLine();
                    const auto t = splitTokens(line);
                    if (t.count != 5 || (t[0] != "module" && t[0] != "action" && t[0] != "function" && t[0] != "call" && t[0] != "variable")) return false;
                    IndexEntry entry;
                    entry.kind = t[0] == "module" ? 0 : t[0] == "action" ? 1 : t[0] == "function" ? 2 : t[0] == "variable" ? 4 : 3;
                    entry.key = t[1];
                    entry.offset = parseULL(t[2]);
                    entry.length = parseULL(t[3]);
                    if (!parseHex64(t[4], entry.checksum)) return false;
                    entries.push_back(entry);
                }
                const size_t beforeChecksum = cursor;
                line = nextLine();
                const auto checksum = splitTokens(line);
                uint64_t wantChecksum = 0;
                if (checksum.count != 2 || checksum[0] != "index-checksum" || !parseHex64(checksum[1], wantChecksum) ||
                    wantChecksum != fnvMix(14695981039346656037ULL, whole.substr(0, beforeChecksum)))
                    return false;
                line = nextLine();
                if (line != "records") return false;
                if (!actionsOnly) data.modules.reserve(entries.size());
                if (!modulesOnly) data.actions.reserve(entries.size());
                if (!actionsOnly) {  // 函数/调用/变量三类按索引种类计数预留：免逐条 push_back 增长搬移（大文件数十万条记录时为可见份额）
                    size_t funcCount = 0, callCount = 0, varCount = 0;
                    for (const IndexEntry& e : entries) {
                        if (e.kind == 2) ++funcCount;
                        else if (e.kind == 3) ++callCount;
                        else if (e.kind == 4) ++varCount;
                    }
                    data.functions.reserve(funcCount);
                    data.calls.reserve(callCount);
                    data.variables.reserve(varCount);
                }
                // 索引键为本文件内记录全局序号（writer assemble 的 k），非类内序号——旧 reader 按
                // 类内计数校验，模块后跟函数/调用/变量记录的文件永远读失败、账本永不命中（warm
                // 白付读接口+重解析+重序列化）。校验改为条目在索引中的位置序号。
                for (size_t entryPos = 0; entryPos < entries.size(); ++entryPos) {
                    const IndexEntry& entry = entries[entryPos];  // 阶段三：按索引偏移读记录字节并验每条校验
                    if (entry.offset > size || entry.length > size - (size_t)entry.offset) return false;
                    const std::string_view record = whole.substr((size_t)entry.offset, (size_t)entry.length);
                    if (fnvMix(14695981039346656037ULL, record) != entry.checksum) return false;
                    if (entry.kind == 1 && modulesOnly) continue;  // .rpmod 侧只需模块/函数/调用（v9 起同文件），只跳动作（逐条校验仍做）
                    if (entry.kind != 1 && actionsOnly) continue;  // 只需动作时跳过其余记录物化（逐条校验仍做）
                    const auto t = splitTokens(record);
                    if (entry.kind == 0) {
                        if (t.count != 7 || t[0] != "module") return false;
                        if (parseULL(std::string_view(entry.key)) != entryPos) return false;
                        NamedDecl decl;
                        decl.parent = parseInt(t[1]);
                        if (decl.parent < -1 || decl.parent >= (int)data.modules.size()) return false;
                        decl.segment = std::string(t[2]);
                        decl.line = parseInt(t[3]);
                        decl.col = parseInt(t[4]);
                        decl.priority = parseInt(t[6]) - 1;
                        if (t[5] != "-") {
                            const std::string_view spec = t[5];
                            size_t begin = 0;
                            while (begin < spec.size()) {
                                const size_t comma = spec.find(',', begin);
                                const std::string_view item =
                                    spec.substr(begin, comma == std::string_view::npos ? std::string_view::npos : comma - begin);
                                const size_t c1 = item.find(':');
                                const size_t c2 = c1 == std::string_view::npos ? std::string_view::npos : item.find(':', c1 + 1);
                                const size_t c3 = c2 == std::string_view::npos ? std::string_view::npos : item.find(':', c2 + 1);
                                if (c1 == std::string_view::npos || c2 == std::string_view::npos || c3 == std::string_view::npos)
                                    return false;
                                const std::string_view flag = item.substr(c1 + 1, c2 - c1 - 1);
                                if (flag != "0" && flag != "1") return false;
                                DeclaredChild child;
                                child.exported = flag == "1";
                                child.line = parseInt(item.substr(c2 + 1, c3 - c2 - 1));
                                child.col = parseInt(item.substr(c3 + 1));
                                child.name = std::string(item.substr(0, c1));
                                decl.children.push_back(child);
                                if (comma == std::string_view::npos) break;
                                begin = comma + 1;
                            }
                        }
                        data.modules.push_back(std::move(decl));
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "import") {
                        if (t.count < 6) return false;
                        Action action;
                        action.isImport = true;
                        action.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.bindName = t[4] == "-" ? "" : std::string(t[4]);
                        action.parts = t[5] == "-" ? std::vector<std::string>{} : splitDotted(std::string(t[5]));
                        // 第 7 字段为引号路径(长度前缀, 可含空格): 不能用 splitTokens 整条切分,
                        // 手工扫过前 6 个字段后取其余字节(v6 记录恒有此字段, "-" 表示无路径)。
                        size_t scanPos = 0;
                        for (int k = 0; k < 6; ++k) {
                            while (scanPos < record.size() && record[scanPos] == ' ') ++scanPos;
                            while (scanPos < record.size() && record[scanPos] != ' ') ++scanPos;
                        }
                        if (scanPos >= record.size() || record[scanPos] != ' ') return false;
                        const std::string_view rest = record.substr(scanPos + 1);
                        std::string_view tail;
                        if (!rest.empty() && rest.front() == '-') {
                            if (rest.size() < 3 || rest[1] != ' ') return false;
                            tail = rest.substr(2);
                        } else {
                            const size_t colon = rest.find(':');
                            if (colon == std::string_view::npos) return false;
                            const unsigned long long pathLen = parseULL(rest.substr(0, colon));
                            const size_t pathEnd = colon + 1 + (size_t)pathLen;
                            if (rest.size() <= pathEnd || rest[pathEnd] != ' ') return false;
                            action.path = std::string(rest.substr(colon + 1, (size_t)pathLen));
                            tail = rest.substr(pathEnd + 1);
                        }
                        if (!tail.empty() && tail.back() == '\n') tail.remove_suffix(1);
                        // v12 尾：segment flags enclosingFunc（segment 本身无空格，逐个空格切出后两字段）
                        const size_t sp1 = tail.find(' ');
                        if (sp1 == std::string_view::npos) return false;
                        const size_t sp2 = tail.find(' ', sp1 + 1);
                        if (sp2 == std::string_view::npos) return false;
                        const std::string_view segToken = tail.substr(0, sp1);
                        const std::string_view encToken = tail.substr(sp2 + 1);
                        if (segToken.empty() || encToken.empty() || encToken.find(' ') != std::string_view::npos) return false;
                        const int actFlags = parseInt(tail.substr(sp1 + 1, sp2 - sp1 - 1));
                        if (actFlags < 0 || actFlags > 7) return false;
                        action.reexported = (actFlags & 1) != 0;
                        action.globalImport = (actFlags & 2) != 0;
                        action.sharedImport = (actFlags & 4) != 0;
                        action.enclosingFunc = parseInt(encToken);
                        if (action.enclosingFunc < -1) return false;
                        action.segment = segToken == "-" ? "" : std::string(segToken);
                        data.actions.push_back(std::move(action));
                    } else if (t.count >= 2 && t[0] == "action" && t[1] == "unimport") {
                        if (t.count != 6) return false;
                        Action action;
                        action.isImport = false;
                        action.location = {"", parseInt(t[2]), parseInt(t[3])};
                        action.parts = splitDotted(std::string(t[4]));
                        action.segment = t[5] == "-" ? "" : std::string(t[5]);
                        data.actions.push_back(std::move(action));
                    } else if (entry.kind == 2) {
                        if (t.count != 8 || t[0] != "function") return false;
                        if (parseULL(std::string_view(entry.key)) != entryPos) return false;
                        FunctionDecl fn;
                        fn.name = std::string(t[1]);
                        fn.segment = t[2] == "-" ? "" : std::string(t[2]);
                        fn.parentFunc = parseInt(t[3]);
                        fn.exported = t[4] == "1";
                        fn.location = {"", parseInt(t[5]), parseInt(t[6])};
                        fn.blockId = parseInt(t[7]);  // v11：块实例号
                        data.functions.push_back(std::move(fn));
                    } else if (entry.kind == 3) {
                        if (t.count != 7 || t[0] != "call") return false;
                        if (parseULL(std::string_view(entry.key)) != entryPos) return false;
                        CallSite call;
                        call.segment = t[1] == "-" ? "" : std::string(t[1]);
                        call.enclosingFunc = parseInt(t[2]);
                        call.paren = t[3] == "1";
                        call.location = {"", parseInt(t[4]), parseInt(t[5])};
                        call.parts = splitDotted(std::string(t[6]));
                        data.calls.push_back(std::move(call));
                    } else if (entry.kind == 4) {
                        if (t.count != 5 || t[0] != "variable") return false;
                        if (parseULL(std::string_view(entry.key)) != entryPos) return false;
                        VarStmt var;
                        var.segment = t[1] == "-" ? "" : std::string(t[1]);
                        var.enclosingFunc = parseInt(t[2]);
                        var.blockId = parseInt(t[3]);
                        // packed 按 '.' 切前 8 字段，余部为值字段（可含点分路径）
                        std::string_view fields[8];
                        std::string_view rest = t[4];
                        for (int fk = 0; fk < 8; ++fk) {
                            const size_t dot = rest.find('.');
                            if (dot == std::string_view::npos) return false;
                            fields[fk] = rest.substr(0, dot);
                            rest = rest.substr(dot + 1);
                        }
                        const int formNum = parseInt(fields[0]);
                        const int vkindNum = parseInt(fields[1]);
                        if (formNum < 0 || formNum > 7 || vkindNum < 0 || vkindNum > 4) return false;
                        if (fields[2] != "0" && fields[2] != "1") return false;
                        const int varFlags = parseInt(fields[3]);
                        if (varFlags < 0 || varFlags > 15) return false;
                        var.form = static_cast<VarForm>(formNum);
                        var.valueKind = static_cast<VarValueKind>(vkindNum);
                        var.exported = fields[2] == "1";
                        var.colonEq = (varFlags & 1) != 0;
                        var.shared = (varFlags & 2) != 0;
                        var.importGlobal = (varFlags & 4) != 0;
                        var.nameImplicit = (varFlags & 8) != 0;
                        var.location = {"", parseInt(fields[4]), parseInt(fields[5])};
                        var.name = std::string(fields[6]);
                        {
                            std::string lhsText(fields[7]);
                            for (char& ch : lhsText) if (ch == '+') ch = '.';
                            // ImportBind 引号路径形态 lhsParts 为空（源在 Action 的 path）；其余形态末段须为 name
                            var.lhsParts = lhsText.empty() ? std::vector<std::string>{} : splitDotted(lhsText);
                            if (var.form != VarForm::ImportBind &&
                                (var.lhsParts.empty() || var.lhsParts.back() != var.name)) return false;
                        }
                        if (var.valueKind == VarValueKind::Ref) {
                            if (rest.empty() || rest == "-") return false;
                            var.valueParts = splitDotted(std::string(rest));
                        } else if (rest != "-") {
                            return false;
                        }
                        data.variables.push_back(std::move(var));
                    } else {
                        return false;
                    }
                }
            } catch (...) {
                return false;
            }
            return true;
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
