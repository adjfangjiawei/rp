#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ModuleModel.h"

// 接口文件（.rpmod 声明＋函数/调用/变量记录 / .bnd 动作，v13）的文本序列化与接口索引存储：
// 三段格式（头段→索引段→记录段，索引整体校验），写入产出成对文本，读取按需分读
// （modulesOnly 只读声明供目录探测，actionsOnly 只读动作供后续代码生成消费）。
// 接口索引（index.tsv）：内容哈希账本的读写与闲置龄剪枝。声明见本头，实现在 Interface.cpp。
namespace rp::modules {

        struct NamedDecl {
            std::string segment;
            int parent = -1;
            int line = 1;
            int col = 1;
            std::vector<DeclaredChild> children;  // 接口文本中按段名有序，读入即有序
            int priority = -1;  // v10：显式块优先级（-1 = 未指定），记录末字段存 priority+1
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
        };
    std::pair<std::string, std::string> serializeInterface(const ParsedFile& parsed, const std::string& contentHash, uint64_t size, unsigned long long mtime);
    bool readInterface(const std::filesystem::path& path, InterfaceData& data, bool modulesOnly = false, bool actionsOnly = false);
    std::map<std::string, CacheIndexEntry> readIndex(const std::filesystem::path& path);
    void writeIndex(const std::filesystem::path& path, const std::map<std::string, CacheIndexEntry>& index);
    void pruneStaleInterfaces(size_t indexSize, const std::map<std::string, CacheIndexEntry>* loadedIndex);

}  // namespace rp::modules
