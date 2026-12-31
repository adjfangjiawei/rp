#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "Cli.h"

// 模块对象缓存构建（rp::cli）：按直接依赖图拓扑层并行编译各模块的缓存对象
// （内容键命名、进程内备忘与硬链接快路径、每输出咨询锁，见 ObjectBuild.cpp 实现注释）。
namespace rp::cli {

        struct ObjectItem {
        std::filesystem::path path;
        std::string stem;
        std::filesystem::path object;
        std::vector<std::filesystem::path> deps;
        std::string ir;  // 本文件按解析结果生成的 IR（#18）；空串仅用于 from-scan 的已缓存对象快路径
    };

    int resolveJobs(const Options& options);
    void buildCachedObjects(const std::vector<ObjectItem>& items, int jobs, int level);

}  // namespace rp::cli
