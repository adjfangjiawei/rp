// 两阶段编译管线实现：.rp 输入解析后的扫描图输出/对象构建/链接总入口（runModuleProgram），
// 与只消费扫描映射的第二阶段（runFromScan）。构建原语见 ObjectBuild.cpp，IR 生成见 Codegen.cpp。

#include "Pipeline.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Backend.h"
#include "Codegen.h"
#include "Module.h"
#include "ObjectBuild.h"

namespace rp::cli {

    int runModuleProgram(const Options& options) {
        namespace fs = std::filesystem;
        rp::modules::System system;
        // M6：优化级与目标三元组进配置/对象键（空目标取后端默认三元组，RP_TARGET 环境变量同效）；
        // 真实代码生成接入前目标只影响键，对象字节不变。
        system.configureKeyDimensions(options.level,
                                      options.target.empty() ? rp::backend::defaultTargetTriple() : options.target);
        const auto resolveT0 = std::chrono::steady_clock::now();
        system.addArgumentFile(options.input);
        for (const std::string& file : options.files) system.addArgumentFile(file);
        const auto resolveT1 = std::chrono::steady_clock::now();
        system.resolve();
        const long long parseMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(resolveT1 - resolveT0).count();
        const long long resolveMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - resolveT1).count();

        const std::vector<fs::path> order = system.linkOrder();
        if (options.scan) {
            // 整表先拼进一缓冲一次写出：逐行 cout 插入符在深嵌套单文件（输出量 = O(总名长)）
            // 下为可见常数开销（deep10000 scan 实测 6.25s 中输出路径占绝大部分）；
            // 缓冲拼接为 memcpy 级，输出字节不变。
            std::string out;
            for (const fs::path& path : order) {
                out += "file ";
                out += path.string();
                out += '\n';
                std::vector<fs::path> deps = system.sortedDirectDepPaths(path);
                for (const fs::path& dep : deps) {
                    out += "depends-on ";
                    out += dep.string();
                    out += '\n';
                }
                out += "cache-key ";
                out += path.string();
                out += ' ';
                out += system.cacheKey(path);
                out += '\n';
            }
            const auto& reg = system.registry();
            std::string lastName;  // 上一行输出模块的全名单条备忘：本节点父即上节点时直接续拼
            int lastIdx = -1;      // （深链登记序为父子相邻，免逐节点重走父链拼全名；输出量本身不变）
            for (size_t idx = 1; idx < reg.size(); ++idx) {
                const auto& module = reg[(int)idx];
                if (module.files.empty()) continue;  // 纯中间节点（仅导出标志/路径前缀）不输出，与旧全名表一致
                out += "module ";
                if (reg.parents[idx] == lastIdx) {
                    lastName += '.';
                    lastName += reg.segments[idx];
                } else {
                    lastName = reg.fullName((int)idx);
                }
                lastIdx = (int)idx;
                out += lastName;
                std::vector<fs::path> moduleFiles(module.files.begin(), module.files.end());
                std::sort(moduleFiles.begin(), moduleFiles.end());
                for (const fs::path& f : moduleFiles) {
                    out += ' ';
                    out += f.string();
                }
                out += '\n';
            }
            // 编译参数清单（扫描侧归一化，对应 Clang applyDiscoveredDependencies 写入的 compile_commands.json）：
            // 绑定本扫描文件产生时的配置（opt/target/接口版本），--from-scan 据此校验拒绝错配消费
            out += "compile-manifest ";
            out += rp::modules::configHashHex();
            out += '\n';
            std::fwrite(out.data(), 1, out.size(), stdout);
            return 0;
        }
        if (options.output.ends_with(".o")) {
            if (order.size() != 1) throw std::runtime_error("多个模块不能只编译成一个目标文件，请输出 .so 或可执行程序");
            const std::string irText = moduleIr(system, system.file(order[0]), true, false);
            if (!options.emitIr.empty()) { std::ofstream dump(options.emitIr); dump << irText; }
            rp::backend::compile(irText, options.output, options.level);
            return 0;
        }
        const fs::path cache = rp::modules::cacheDirectory();
        std::error_code error;
        fs::create_directories(cache, error);
        static const bool timing = std::getenv("RP_TIMING") != nullptr;
        using clk = std::chrono::steady_clock;
        const auto msOf = [](clk::time_point a, clk::time_point b) {
            return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
        };
        long long codegenMs = 0;
        std::vector<ObjectItem> items;
        for (const fs::path& path : order) {
            const auto c0 = clk::now();
            const fs::path object = cache / (system.cacheKey(path) + ".o");
            // 对象已在缓存中时免生成 IR（compileCachedObject 命中即直接返回）：逐文件 codegen 是
            // 热编译的主要前端开销。键含表达式层源哈希与配置摘要，命中即同源同配置；对象由
            // 临时文件 rename 原子发布，存在必为曾完整编译成功的产物。
            error.clear();
            const bool cached = fs::exists(object, error) && options.emitIr.empty();
            const std::string ir = cached ? std::string()
                                          : moduleIr(system, system.file(path), path == system.entryFile(),
                                                     !options.output.ends_with(".o") && !options.output.ends_with(".so"));
            if (!options.emitIr.empty() && path == system.entryFile()) {
                std::ofstream dump(options.emitIr);
                dump << ir;
            }
            codegenMs += msOf(c0, clk::now());
            items.push_back({path, system.file(path).parsed.stem, object,
                             system.directDepPaths(path), std::move(ir)});
        }
        const auto b0 = clk::now();
        buildCachedObjects(items, resolveJobs(options), options.level);
        const auto b1 = clk::now();
        std::vector<fs::path> objects;
        for (const ObjectItem& item : items) objects.push_back(item.object);
        rp::backend::link(objects, options.output, options.libraries, options.output.ends_with(".so"));
        if (timing)
            std::cerr << "计时 pipeline: parse=" << parseMs << "ms resolve=" << resolveMs << "ms codegen=" << codegenMs << "ms backend=" << msOf(b0, b1)
                      << "ms link=" << msOf(b1, clk::now()) << "ms\n";
        return 0;
    }

namespace {

    bool isCacheKeyText(const std::string& key) {
        if (key.size() != 16) return false;
        for (const char c : key) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }

    // 第二阶段：读 --scan 写出的映射（file 顺序即链接顺序、depends-on 边、cache-key）建缓存
    // 对象后链接。全部对象已在缓存中时不打开任何 .rp 源码（对象按扫描键命名直接命中）；
    // 有缺失时才按源文件全量 resolve 生成 IR（键与顺序仍以映射为准）。

}  // namespace

    int runFromScan(const Options& options) {
        namespace fs = std::filesystem;
        {   // 配置维度须与扫描时一致才算得出同一 compile-manifest（原实现漏注入必然不一致）
            rp::modules::System configure;
            configure.configureKeyDimensions(options.level,
                                             options.target.empty() ? rp::backend::defaultTargetTriple() : options.target);
        }
        std::ifstream input(options.fromScan);
        if (!input) throw std::runtime_error("不能读取扫描映射 " + options.fromScan);
        std::vector<fs::path> nodes;
        std::unordered_map<fs::path, size_t> nodeIndex;
        std::unordered_map<fs::path, std::vector<fs::path>> depsByPath;
        std::unordered_map<fs::path, std::string> keys;
        std::string lineText;
        size_t lineNo = 0;
        while (std::getline(input, lineText)) {
            ++lineNo;
            // 手工分段: 首词为行类型, 其后为路径(可含空格, 直接取子串);
            // cache-key 行末词为键。逐行 istringstream+words 分配在十万行扫描文件上开销显著。
            const std::string_view line(lineText);
            size_t begin = 0;
            while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
            if (begin >= line.size()) continue;
            size_t kindEnd = begin;
            while (kindEnd < line.size() && line[kindEnd] != ' ' && line[kindEnd] != '\t') ++kindEnd;
            const std::string_view kind = line.substr(begin, kindEnd - begin);
            size_t restBegin = kindEnd;
            while (restBegin < line.size() && (line[restBegin] == ' ' || line[restBegin] == '\t')) ++restBegin;
            const std::string_view rest = line.substr(restBegin);
            const std::string where = "扫描映射第 " + std::to_string(lineNo) + " 行";
            if (kind == "file") {
                if (rest.empty()) throw std::runtime_error(where + "缺少文件路径");
                const fs::path path = std::string(rest);
                if (nodeIndex.count(path)) throw std::runtime_error(where + "重复列出文件 " + path.string());
                nodeIndex[path] = nodes.size();
                nodes.push_back(path);
                depsByPath[path] = {};
            } else if (kind == "depends-on") {
                if (rest.empty() || nodes.empty()) throw std::runtime_error(where + "的 depends-on 没有所属文件");
                depsByPath[nodes.back()].push_back(fs::path(std::string(rest)));
            } else if (kind == "cache-key") {
                size_t split = rest.rfind(' ');
                if (split == std::string_view::npos) split = rest.rfind('\t');
                if (split == std::string_view::npos) throw std::runtime_error(where + "缺少缓存键");
                const std::string key(rest.substr(split + 1));
                if (!isCacheKeyText(key)) throw std::runtime_error(where + "的缓存键不合法: " + key);
                keys[fs::path(std::string(rest.substr(0, split)))] = key;
            } else if (kind == "module") {
                continue;  // 扫描阶段的模块映射在第二阶段不需要重查
            } else if (kind == "compile-manifest") {
                // 存在清单行时须与当前运行配置一致（旧扫描文件无此行则跳过校验，向后兼容）：
                // 缓存键虽已内嵌配置，但账本/接口按当前配置目录装载，清单不一致意味着整批键与接口成对错位
                const std::string manifest(rest);
                if (!isCacheKeyText(manifest)) throw std::runtime_error(where + "的 compile-manifest 不合法: " + manifest);
                if (manifest != rp::modules::configHashHex())
                    throw std::runtime_error(where + "的 compile-manifest 与当前编译参数不一致，请以相同参数重新扫描");
            } else {
                throw std::runtime_error(where + "无法识别: " + lineText);
            }
        }
        if (nodes.empty()) throw std::runtime_error("扫描映射为空");
        for (auto& [path, deps] : depsByPath) {
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            for (const fs::path& dep : deps) {
                if (!nodeIndex.count(dep)) throw std::runtime_error("扫描映射的 depends-on 引用了未列出的文件: " + dep.string());
            }
        }
        const fs::path cache = rp::modules::cacheDirectory();
        std::error_code error;
        fs::create_directories(cache, error);
        std::vector<ObjectItem> items;
        for (const fs::path& path : nodes) {
            const auto key = keys.find(path);
            if (key == keys.end()) throw std::runtime_error("扫描映射缺少 cache-key: " + path.string());
            items.push_back({path, path.stem().string(), cache / (key->second + ".o"), depsByPath[path], ""});
        }
        const auto resolveIrs = [&]() {
            rp::modules::System sys;
            sys.configureKeyDimensions(options.level,
                                       options.target.empty() ? rp::backend::defaultTargetTriple() : options.target);
            for (const fs::path& node : nodes) sys.addArgumentFile(node);
            sys.resolve();
            for (size_t i = 0; i < nodes.size(); ++i) {
                std::error_code ec;
                fs::path canon = fs::canonical(nodes[i], ec);
                if (ec) canon = fs::absolute(nodes[i], ec).lexically_normal();
                items[i].ir = moduleIr(sys, sys.file(canon), nodes[i] == nodes.back(),
                                       !options.output.ends_with(".o") && !options.output.ends_with(".so"));
                if (!options.emitIr.empty() && nodes[i] == nodes.back()) {
                    std::ofstream dump(options.emitIr);
                    dump << items[i].ir;
                }
            }
        };
        if (options.output.ends_with(".o")) {
            if (items.size() != 1) throw std::runtime_error("多个模块不能只编译成一个目标文件，请输出 .so 或可执行程序");
            resolveIrs();
            rp::backend::compile(items[0].ir, options.output, options.level);
            return 0;
        }
        {
            bool allCached = true;
            for (const ObjectItem& item : items) {
                if (!fs::exists(item.object, error)) allCached = false;
            }
            if (!allCached) resolveIrs();
        }
        buildCachedObjects(items, resolveJobs(options), options.level);
        std::vector<fs::path> objects;
        for (const ObjectItem& item : items) objects.push_back(item.object);
        rp::backend::link(objects, options.output, options.libraries, options.output.ends_with(".so"));
        return 0;
    }

}  // namespace rp::cli
