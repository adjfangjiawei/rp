// 模块系统小工具：点分名拆合、FNV 哈希与配置摘要（M6 键维度）、接口缓存文件名、数字格式化。
// 声明见 ModuleInternal.h；纯函数无状态（键维度经 keyOptLevel/keyTarget 进程内静态注入）。
#include "ModuleInternal.h"
// 构建指纹头由 CMake 按编译器源码内容生成（配置目录 RpBuildFingerprint.h，只给 rpc 加了包含路径）；
// 无指纹头的构建（其他目标若编入本文件）回退常量——键退化为源码内容+配置键，行为与指纹引入前一致。
#if defined(__has_include) && __has_include("RpBuildFingerprint.h")
#include "RpBuildFingerprint.h"
#else
inline constexpr const char* kRpBuildFingerprint = "nofingerprint";
#endif

namespace rp::modules {

        std::string joinParts(const std::vector<std::string>& parts, size_t count) {
            std::string result;
            for (size_t i = 0; i < count; ++i) {
                if (i) result += ".";
                result += parts[i];
            }
            return result;
        }

        std::vector<std::string> splitDotted(const std::string& dotted) {
            std::vector<std::string> parts;
            size_t begin = 0;
            while (begin <= dotted.size()) {
                const size_t dot = dotted.find('.', begin);
                parts.push_back(dotted.substr(begin, dot == std::string::npos ? std::string::npos : dot - begin));
                if (dot == std::string::npos) break;
                begin = dot + 1;
            }
            return parts;
        }

        std::string declaredFullName(const ParsedFile& parsed, size_t di) {
            // 沿父链收集段名一次正向拼接（单条 O(全长)）：不得逐层 segment+'.'+full 重拼父名，
            // 那是每条 O(深度 x 全长)、深链三次方字节搬运。调用方只对需要的条目
            // （带 priority 的声明）调用，无 priority 的文件零成本。
            std::vector<std::string_view> chain;
            size_t total = 0;
            for (int cur = (int)di; cur >= 0; cur = parsed.declared[(size_t)cur].parent) {
                const std::string& seg = parsed.declared[(size_t)cur].segment;
                chain.push_back(seg);
                total += seg.size() + 1;
            }
            std::string full;
            full.reserve(total);
            for (size_t i = chain.size(); i-- > 0;) {
                if (i + 1 < chain.size()) full += '.';
                full += chain[i];
            }
            return full;
        }

        uint64_t fnvMix(uint64_t hash, std::string_view text) {
            for (const unsigned char c : text) {
                hash ^= c;
                hash *= 1099511628211ULL;
            }
            return hash;
        }

        std::string fnvHex(uint64_t hash) {
            char buffer[17];
            std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);
            return buffer;
        }

        uint64_t fnvMixHex(uint64_t hash, uint64_t value) {
            // 与 fnvHex 的 "%016llx" 输出逐字节一致（小写、零填充 16 位），直接逐位混合免格式化与分配
            char buffer[16];
            for (int i = 15; i >= 0; --i) {
                const unsigned nibble = (unsigned)(value & 0xfULL);
                buffer[i] = (char)(nibble < 10 ? '0' + nibble : 'a' + nibble - 10);
                value >>= 4;
            }
            return fnvMix(hash, std::string_view(buffer, sizeof(buffer)));
        }

        size_t digits10(uint64_t value) {
            size_t n = 1;
            while (value >= 10) { value /= 10; ++n; }
            return n;
        }

        // M6 键维度（优化级、目标三元组）与构建指纹：配置哈希的输入，决定接口缓存目录、接口头校验与
        // cacheKey，从而决定对象命名。指纹随编译器源码变更而变（CMakeLists.txt 生成），使重建的 rpc
        // 不会复用旧二进制编出的模块对象/接口。空目标只在未注入时出现（Main 注入前已解析为后端默认三元组）。

        int& keyOptLevel() { static int level = 0; return level; }  // 未注入回退须与 CLI 默认 -O0 同口径
        std::string& keyTarget() { static std::string target; return target; }

        std::string configHashHexImpl() {
            return fnvHex(fnvMix(14695981039346656037ULL,
                                 "rp-module-interface-v22|rpc-3|build=" + std::string(kRpBuildFingerprint) +
                                 "|opt=" + std::to_string(keyOptLevel()) + "|target=" + keyTarget()));
        }

        // 接口缓存文件名: 内容哈希与文件 stem 的配对哈希(见 loadParsed 调用点说明)。

        std::string interfaceFileName(const std::string& contentHash, const std::string& stem) {
            uint64_t h = fnvMix(14695981039346656037ULL, contentHash);
            h = fnvMix(h, ":");
            h = fnvMix(h, stem);
            return fnvHex(h) + ".rpmod";
        }

        // 动作记录文件名与声明接口同哈希配对、异后缀（接口 v8 的 .bnd 分离，见 serializeInterface）

        std::string bindingFileName(const std::string& contentHash, const std::string& stem) {
            std::string name = interfaceFileName(contentHash, stem);
            name.replace(name.size() - 6, 6, ".bnd");
            return name;
        }

        std::filesystem::path configCacheDir() { return cacheDirectory() / configHashHexImpl(); }

        void appendUint(std::string& out, uint64_t value) {
            char buffer[24];
            size_t pos = sizeof(buffer);
            do {
                buffer[--pos] = (char)('0' + value % 10);
                value /= 10;
            } while (value != 0);
            out.append(buffer + pos, sizeof(buffer) - pos);
        }

        void appendHex64(std::string& out, uint64_t value) {
            static const char* const hexDigits = "0123456789abcdef";
            char buffer[16];
            for (int i = 0; i < 16; ++i) buffer[i] = hexDigits[(value >> (60 - 4 * i)) & 0xFULL];
            out.append(buffer, 16);
        }

        // 接口序列化：记录按需重建两遍(先算长度/校验与索引偏移, 后写入正文), 输出字节与旧实现逐字一致,
        // 但不再为每条记录与每条校验存一份字符串(深嵌套/大文件时省去数万次分配)。
        // 接口 v8：声明记录落 .rpmod、动作记录落 .bnd（GCC 式定位与成员分离）
        // 两文件共享配置/内容/账本头，各自独立索引与整体校验；命中路径按需分读
        // （探测只读 .rpmod，后续代码生成可只读 .bnd），任一文件损坏即整体未命中重解析。

        std::string normalizeTypeName(const std::string& name) {
            if (name == "int") return "int-64";
            if (name == "float" || name == "double") return "float-64";
            return name;
        }

        TInfo parseTypeName(const std::string& raw) {
            TInfo ti;
            std::string s = normalizeTypeName(raw);
            if (s == "none") { ti.kind = TKind::None; return ti; }
            if (s == "bool") { ti.kind = TKind::Bool; return ti; }
            if (s == "string") { ti.kind = TKind::String; return ti; }
            if (s == "bytes") { ti.kind = TKind::Bytes; return ti; }
            if (s == "tuple") { ti.kind = TKind::Tuple; return ti; }
            const auto startsWith = [&](const std::string& pre) { return s.rfind(pre, 0) == 0; };
            if (startsWith("hex-")) { ti.prefix = "hex-"; s.erase(0, 4); }
            else if (startsWith("binary-")) { ti.prefix = "binary-"; s.erase(0, 7); }
            else if (startsWith("base-")) {
                const size_t dash = s.find('-', 5);
                if (dash != std::string::npos) { ti.prefix = s.substr(0, dash + 1); s.erase(0, dash + 1); }
            }
            const auto eat = [&](const std::string& w) {
                if (s.rfind(w, 0) == 0) { s.erase(0, w.size()); return true; }
                return false;
            };
            if (eat("bigint")) { ti.kind = TKind::Int; ti.big = true; }
            else if (eat("bigfloat")) { ti.kind = TKind::Float; ti.big = true; }
            else if (eat("int")) ti.kind = TKind::Int;
            else if (eat("float")) ti.kind = TKind::Float;
            else return ti;
            if (!s.empty() && s[0] == '-') {
                const std::string num = s.substr(1);
                if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                    ti.bits = std::atoi(num.c_str());
            }
            return ti;
        }

}  // namespace rp::modules
