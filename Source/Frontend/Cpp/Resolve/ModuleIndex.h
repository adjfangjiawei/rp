#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "ModuleModel.h"

// 跨运行全局模块名索引（#17 第 3 节第 5 项，GlobalModuleIndex）：在配置缓存目录维护一份
// 持久索引，键为模块全名（另含每文件的文件模块名 stem），值为声明过该模块的规范文件
// 列表及账本三元组（内容哈希+size+mtime）。发现阶段按名查询命中且三元组与接口账本
// 一致时可直达试加载，省去该目录的指纹重算与整目录 peek；校验不过或未命中与旧发现
// 路径完全一致。索引只覆盖此前运行中已加载过的文件，不做跨目录递归发现（裸名找
// 未加载他目录文件仍走引号路径，与 #17 第 3 节第 5 项口径一致）。
//
// 边界：索引内容只允许是模块名→声明文件的声明层事实。成员级索引（变量/函数/结构体/
// 枚举的名字、种类、导出标志）属 #17 明文禁止的越界登记，本类不得演变为成员登记表。
// 落盘与接口账本同 temper：整文件一次原子写（状态与接口账本的落盘批量合流）。
namespace rp::modules {

    class GlobalModuleIndex {
      public:
        struct Entry {
            std::string path;     // 规范路径（账本键同形）
            std::string content;  // 接口账本内容哈希
            unsigned long long size = 0;
            unsigned long long mtime = 0;
            bool operator==(const Entry& o) const {
                return path == o.path && content == o.content && size == o.size && mtime == o.mtime;
            }
        };

        // 登记一个已加载文件的全部模块名（声明文件全名链 + 文件模块名 stem）。
        // 与已存条目逐项一致时不置脏（重复运行零写入）。
        void recordFile(const ParsedFile& parsed, const std::filesystem::path& canonicalPath,
                        const std::string& contentHash, unsigned long long size, unsigned long long mtime);

        // 按全名查声明文件：只返回账本三元组完全一致的条目（去重排序）；无命中返回 false。
        bool lookup(const std::string& fullName, const std::map<std::string, CacheIndexEntry>& interfaceIndex,
                    std::vector<std::filesystem::path>& out);

        // 脏时整文件原子落盘（与接口账本同一批量落盘点调用）；干净时零写入返回。
        void saveIfDirty();

      private:
        void ensureLoaded();
        std::filesystem::path indexPath() const;
        bool loaded_ = false;
        bool dirty_ = false;
        std::map<std::string, std::vector<Entry>> byName_;
        std::map<std::string, std::vector<std::string>> byPath_;  // path → 该文件登记的全部名字
        std::map<std::string, Entry> tripleByPath_;  // path → 已落盘三元组（快速路径：同内容同名，免重建名字列表）
    };

}  // namespace rp::modules
