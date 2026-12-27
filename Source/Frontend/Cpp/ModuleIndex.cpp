// 跨运行全局模块名索引实现（#17 第 3 节第 5 项）：懒加载、增量登记、resolve 末尾一次
// 原子落盘。格式（global-module-index.txt，配置目录内）：
//   首行 rp-global-module-index 1
//   每行：全名 \t 规范路径 \t 内容哈希 \t size \t mtime（按名、路径排序，确定性字节）
#include "ModuleInternal.h"

#include "ModuleIndex.h"

#include <algorithm>

namespace rp::modules {
    std::filesystem::path GlobalModuleIndex::indexPath() const {
        return configCacheDir() / "global-module-index.txt";
    }

    void GlobalModuleIndex::ensureLoaded() {
        if (loaded_) return;
        loaded_ = true;
        std::string text;
        if (!readTextFile(indexPath(), text)) return;
        size_t begin = 0;
        bool headerChecked = false;
        while (begin < text.size()) {
            const size_t nl = text.find('\n', begin);
            const std::string line = text.substr(begin, nl == std::string::npos ? std::string::npos : nl - begin);
            begin = nl == std::string::npos ? text.size() : nl + 1;
            if (line.empty()) continue;
            if (!headerChecked) {
                headerChecked = true;
                if (line != "rp-global-module-index 1") return;  // 版本不符：整表作废，与旧发现路径一致
                continue;
            }
            // 按 tab 位置直接取字段（热路径每进程一次全表解析）：恰 4 个 tab 且 name/path 非空
            const size_t t1 = line.find('\t');
            const size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
            const size_t t3 = t2 == std::string::npos ? t2 : line.find('\t', t2 + 1);
            const size_t t4 = t3 == std::string::npos ? t3 : line.find('\t', t3 + 1);
            if (t4 == std::string::npos || line.find('\t', t4 + 1) != std::string::npos) continue;
            if (t1 == 0 || t2 == t1 + 1) continue;
            const std::string name = line.substr(0, t1);
            const std::string path = line.substr(t1 + 1, t2 - t1 - 1);
            const std::string content = line.substr(t2 + 1, t3 - t2 - 1);
            const unsigned long long size = std::strtoull(line.c_str() + t3 + 1, nullptr, 10);
            const unsigned long long mtime = std::strtoull(line.c_str() + t4 + 1, nullptr, 10);
            byName_[name].push_back({path, content, size, mtime});
            byPath_[path].push_back(name);
            tripleByPath_.emplace(path, Entry{path, content, size, mtime});  // 同路径各名三元组一致，首见为准
        }
    }

    void GlobalModuleIndex::recordFile(const ParsedFile& parsed, const std::filesystem::path& canonicalPath,
                                       const std::string& contentHash, unsigned long long size, unsigned long long mtime) {
        ensureLoaded();
        if (contentHash.empty()) return;  // 防御：空哈希不入索引（正常路径 loadParsed 恒传真哈希）
        const std::string pathStr = canonicalPath.string();
        const auto tp = tripleByPath_.find(pathStr);
        if (tp != tripleByPath_.end() && tp->second.content == contentHash && tp->second.size == size && tp->second.mtime == mtime) {
            return;  // 模块名是内容与路径的纯函数：三元组未变则登记结果必同，跳过名字重建与比较（热运行每文件常数级成本）
        }
        std::vector<std::string> names;
        names.push_back(parsed.stem);  // 文件模块名（与 loadParsed 的 loadedByStem 同口径）
        {
            // 全名沿父链备忘拼接（父下标恒小于子下标，声明按打开序追加）：逐节点回溯父链重拼
            // 为每名 O(深度^2) 字符搬运，深链单文件下即三次方（deep_nesting 实测）。
            // 超过上限的全名不登记：索引行长与全表体积随总名长增长，深链必爆（数十万级
            // 名单行即 MB 级）；查找未命中时 Discovery 回落目录发现（指纹/持久映射），
            // 语义不变，仅加速路径不覆盖该名。
            static constexpr size_t kMaxIndexedNameLen = 2048;
            std::vector<std::string> fullNames(parsed.declared.size());
            std::vector<char> tooLong(parsed.declared.size(), 0);
            for (size_t di = 0; di < parsed.declared.size(); ++di) {
                const DeclaredModule& decl = parsed.declared[di];
                if (decl.parent >= 0) {
                    const size_t par = (size_t)decl.parent;
                    if (tooLong[par] || fullNames[par].size() + 1 + decl.segment.size() > kMaxIndexedNameLen) {
                        tooLong[di] = 1;
                        continue;
                    }
                    fullNames[di] = fullNames[par] + "." + decl.segment;
                } else {
                    if (decl.segment.size() > kMaxIndexedNameLen) { tooLong[di] = 1; continue; }
                    fullNames[di] = decl.segment;
                }
                names.push_back(fullNames[di]);
            }
        }
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        const Entry fresh{pathStr, contentHash, size, mtime};
        const auto oldIt = byPath_.find(pathStr);
        if (oldIt != byPath_.end()) {
            std::vector<std::string> oldNames = oldIt->second;
            std::sort(oldNames.begin(), oldNames.end());
            bool same = oldNames == names;
            if (same) {
                for (const std::string& name : names) {
                    bool found = false;
                    for (const Entry& e : byName_[name]) {
                        if (e.path == pathStr) { found = (e == fresh); break; }
                    }
                    if (!found) { same = false; break; }
                }
            }
            if (same) return;  // 无变化不置脏
            for (const std::string& name : oldIt->second) {
                std::vector<Entry>& vec = byName_[name];
                vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const Entry& e) { return e.path == pathStr; }), vec.end());
                if (vec.empty()) byName_.erase(name);
            }
        }
        for (const std::string& name : names) byName_[name].push_back(fresh);
        byPath_[pathStr] = names;
        tripleByPath_[pathStr] = fresh;
        dirty_ = true;
    }

    bool GlobalModuleIndex::lookup(const std::string& fullName, const std::map<std::string, CacheIndexEntry>& interfaceIndex,
                                   std::vector<std::filesystem::path>& out) {
        ensureLoaded();
        const auto it = byName_.find(fullName);
        if (it == byName_.end()) return false;
        std::vector<std::string> hits;
        for (const Entry& e : it->second) {
            const auto idx = interfaceIndex.find(e.path);
            if (idx == interfaceIndex.end()) continue;
            if (idx->second.content == e.content && idx->second.size == e.size && idx->second.mtime == e.mtime) {
                hits.push_back(e.path);
            }
        }
        if (hits.empty()) return false;
        std::sort(hits.begin(), hits.end());
        hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
        out.clear();
        for (const std::string& h : hits) out.emplace_back(h);
        return true;
    }

    void GlobalModuleIndex::saveIfDirty() {
        if (!dirty_) return;
        ensureLoaded();
        std::string text = "rp-global-module-index 1\n";
        for (const auto& [name, entries] : byName_) {
            std::vector<Entry> sorted = entries;
            std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
            sorted.erase(std::unique(sorted.begin(), sorted.end(),
                                     [](const Entry& a, const Entry& b) { return a.path == b.path; }),
                         sorted.end());
            for (const Entry& e : sorted) {
                text += name;
                text += '\t';
                text += e.path;
                text += '\t';
                text += e.content;
                text += '\t';
                appendUint(text, e.size);
                text += '\t';
                appendUint(text, e.mtime);
                text += '\n';
            }
        }
        ensureDirectory(configCacheDir());
        if (writeAtomicUnlocked(indexPath(), text)) dirty_ = false;
    }

}  // namespace rp::modules
