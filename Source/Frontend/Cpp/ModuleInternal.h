#pragma once

#include "Module.h"
#include "Interface.h"
#include "ModuleIndex.h"
#include "NameOnlyScan.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>

// 模块系统内部共享声明（仅供本目录各实现 TU 互用，不属公共头，外部代码勿引用）：
// 点分名工具、FNV 哈希与配置键、文件读写/stat、目录发现映射的落盘读写、接口配对写，
// 以及单文件本地内容哈希。公共接口见 System.h/Registry.h/Diag.h。
namespace rp::modules {

    std::string joinParts(const std::vector<std::string>& parts, size_t count);
    std::vector<std::string> splitDotted(const std::string& dotted);
    std::string declaredFullName(const ParsedFile& parsed, size_t di);  // 单条声明沿父链一次拼全名 O(全长)
    uint64_t fnvMix(uint64_t hash, std::string_view text);
    std::string fnvHex(uint64_t hash);
    std::string normalizeTypeName(const std::string& name);  // int->int-64、float/double->float-64，其余原样
    enum class TKind { None, Bool, String, Bytes, Int, Float, Tuple, Other };
    struct TInfo {
        TKind kind = TKind::Other;
        std::string prefix;   // "", "hex-", "binary-", "base-N-"
        int bits = 64;
        bool big = false;
    };
    TInfo parseTypeName(const std::string& raw);  // 数值类型名解析（含 hex-/binary-/base-N- 前缀与 -N 位宽后缀）
    uint64_t fnvMixHex(uint64_t hash, uint64_t value);  // 等价 fnvMix(hash, fnvHex(value))，免 snprintf 与堆分配
    int& keyOptLevel();
    std::string& keyTarget();
    std::string configHashHexImpl();
    std::filesystem::path configCacheDir();
    std::string interfaceFileName(const std::string& contentHash, const std::string& stem);
    std::string bindingFileName(const std::string& contentHash, const std::string& stem);
    size_t digits10(uint64_t value);
    void appendUint(std::string& out, uint64_t value);
    void appendHex64(std::string& out, uint64_t value);
    unsigned long long statMtimeTicks(const std::filesystem::path& path, uint64_t* sizeOut = nullptr);
    bool statFileInfo(const std::filesystem::path& path, uint64_t* sizeOut, unsigned long long* ticksOut, bool* regularOut);
    bool readTextFile(const std::filesystem::path& path, std::string& out);
    void ensureDirectory(const std::filesystem::path& dir);
    bool writeAtomicUnlocked(const std::filesystem::path& path, const std::string& content);
    bool writeAtomic(const std::filesystem::path& path, const std::string& content);
    bool writeInterfacePair(const std::filesystem::path& rpmodPath, const std::string& rpmodText,
                            const std::filesystem::path& bndPath, const std::string& bndText);
    std::map<std::filesystem::path, DirectoryMap> readDirectoryMapsFile();
    void writeDirectoryMapsFile(const std::map<std::filesystem::path, DirectoryMap>& maps);
    uint64_t localContentHash(const ParsedFile& parsed);
    uint64_t hashFunctionRecords(uint64_t hash, const ParsedFile& parsed);  // 函数/调用记录混合（Functions.cpp）
    uint64_t hashVariableRecords(uint64_t hash, const ParsedFile& parsed);  // 变量记录混合（Variables.cpp）

}  // namespace rp::modules
