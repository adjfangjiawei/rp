#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ModuleModel.h"

// 接口文件（.rpmod 声明＋函数/调用/变量记录 / .bnd 动作，v15）的二进制序列化与接口索引存储：
// 顺序分段布局 + 尾随全文件校验和（细节见 Interface.cpp serializeInterface 处注），写入产出成对
// 二进制，读取单遍顺序解码（文件种类由魔数行决定，两模式参数仅保留签名兼容）。
// 接口索引（index.tsv）：内容哈希账本的读写与闲置龄剪枝。声明见本头，实现在 Interface.cpp。
namespace rp::modules {

        struct NamedDecl {
            std::string segment;
            int parent = -1;
            int line = 1;
            int col = 1;
            std::vector<DeclaredChild> children;  // 接口文本中按段名有序，读入即有序
        };

        struct InterfaceData {
            std::string stem;
            std::string content;
            uint64_t size = 0;
            unsigned long long mtime = 0;
            std::vector<NamedDecl> modules;
            std::vector<Action> actions;
            std::vector<FunctionDecl> functions;  // v9：无参函数定义记录（#18）
            std::vector<CallSite> calls;          // v9：无参调用记录（#18）
            std::vector<VarStmt> variables;       // v11 引入、v12 增 ImportBind：变量声明/赋值记录（#20）
            std::map<int, double> blockPrios;     // v16：块实例号 -> priority 浮点值（未指定者不在表内）
        };
    std::pair<std::string, std::string> serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime);
    bool readInterface(const std::filesystem::path& path, InterfaceData& data, bool modulesOnly = false, bool actionsOnly = false);
    std::map<std::string, CacheIndexEntry> readIndex(const std::filesystem::path& path);
    void writeIndex(const std::filesystem::path& path, const std::map<std::string, CacheIndexEntry>& index);
    void pruneStaleInterfaces(size_t indexSize, const std::map<std::string, CacheIndexEntry>* loadedIndex);

}  // namespace rp::modules
