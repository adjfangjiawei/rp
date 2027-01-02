// 接口索引存储：账本读写与闲置龄剪枝（自由函数声明见 Interface.h；编解码原语在 InterfaceInternal.h）。
#include "ModuleInternal.h"
#include "InterfaceInternal.h"

#include <bit>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::modules {
    using namespace interface_detail;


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

}  // namespace rp::modules
