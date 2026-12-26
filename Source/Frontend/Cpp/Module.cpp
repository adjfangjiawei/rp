#include "Module.h"

#include "Lexer.h"
#include "Parser.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <utility>

namespace rp::modules {

    namespace {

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

        std::string readAll(const std::filesystem::path& path) {
            std::ifstream input(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(input), {}};
        }

        uint64_t fnvMix(uint64_t hash, const std::string& text) {
            for (const unsigned char c : text) {
                hash ^= c;
                hash *= 1099511628211ULL;
            }
            return hash;
        }

    }  // namespace

    // ---------------- System ----------------

    std::filesystem::path System::canonical(const std::filesystem::path& path) const {
        std::error_code error;
        std::filesystem::path result = std::filesystem::canonical(path, error);
        if (error) result = std::filesystem::absolute(path, error).lexically_normal();
        return result;
    }

    ResolvedFile& System::loadParsed(const std::filesystem::path& canonicalPath, const Location& location, const std::string& display) {
        const auto existing = resolvedFiles.find(canonicalPath);
        if (existing != resolvedFiles.end()) return existing->second;
        std::ifstream input(canonicalPath, std::ios::binary);
        if (!input) throw Error(location, "找不到模块 " + display);
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = canonicalPath.stem().string();
        loaded.parsed.source = {std::istreambuf_iterator<char>(input), {}};
        const std::vector<Token> tokens = tokenize(loaded.parsed.source, display);
        parseModuleFile(tokens, loaded.parsed, named);
        const auto [it, inserted] = resolvedFiles.emplace(canonicalPath, std::move(loaded));
        (void)inserted;
        return it->second;
    }

    void System::addArgumentFile(const std::filesystem::path& path) {
        const std::filesystem::path canon = canonical(path);
        const bool isMain = argumentFiles.empty();
        loadParsed(canon, {path.lexically_normal().string(), 1, 1}, path.lexically_normal().string());
        argumentFiles.push_back(canon);
        if (isMain) mainFile = canon;
    }

    void System::attachModuleFile(const std::string& dotted, const std::filesystem::path& file) {
        if (named.count(dotted)) return;
        const std::vector<std::string> parts = splitDotted(dotted);
        for (size_t i = 0; i < parts.size(); ++i) {
            const std::string prefix = joinParts(parts, i + 1);
            if (!named.count(prefix)) {
                NamedModule module;
                module.full = prefix;
                if (i + 1 == parts.size()) {
                    module.files.insert(file);
                }
                named[prefix] = module;
            }
            if (i > 0) {
                NamedModule& parent = named[joinParts(parts, i)];
                parent.children[parts[i]] = prefix;
                parent.childExported[parts[i]] = true;
            }
        }
    }

    bool System::ensureNamed(const std::string& dotted, const std::filesystem::path& fromFile, const Location& location) {
        if (named.count(dotted)) return true;
        const std::vector<std::string> parts = splitDotted(dotted);
        std::error_code error;
        for (const std::filesystem::path& argument : argumentFiles) {
            if (argument == fromFile && fromFile != mainFile) break;  // 模块只能用排在它前面的文件里声明的
            loadParsed(argument, location, argument.string());
            if (named.count(dotted)) return true;
        }
        if (named.count(dotted)) return true;
        const std::filesystem::path directory = fromFile.parent_path();
        std::filesystem::path leaf;
        bool haveLeaf = false;
        for (size_t count = parts.size(); count > 0; --count) {
            std::filesystem::path candidate = directory;
            for (size_t i = 0; i < count; ++i) candidate /= parts[i];
            candidate += ".rp";
            if (!std::filesystem::is_regular_file(candidate, error)) continue;
            const std::filesystem::path canon = canonical(candidate);
            loadParsed(canon, location, candidate.lexically_normal().string());
            if (named.count(dotted)) return true;
            if (candidate.stem().string() == parts.back()) { leaf = canon; haveLeaf = true; }
        }
        std::optional<Error> failure;
        std::vector<std::filesystem::path> entries;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory.empty() ? std::filesystem::path(".") : directory, error)) {
            if (entry.path().extension() == ".rp") entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        for (const std::filesystem::path& entry : entries) {
            const std::filesystem::path canon = canonical(entry);
            if (canon == fromFile || resolvedFiles.count(canon)) continue;
            bool declares = false;  // 先看它是否声明了 module <根>{...}，无关文件不解析
            try {
                const std::vector<Token> scanned = tokenize(readAll(entry), entry.lexically_normal().string());
                for (size_t i = 0; i + 2 < scanned.size() && !declares; ++i) {
                    declares = scanned[i].kind == Token::Word && scanned[i].text == "module" && scanned[i + 1].kind == Token::Word &&
                               scanned[i + 1].text == parts[0] && scanned[i + 2].kind == Token::Symbol && scanned[i + 2].text == "{";
                }
            } catch (...) {
            }
            if (!declares) continue;
            try {
                loadParsed(canon, location, entry.lexically_normal().string());
            } catch (const Error& caught) {
                if (!failure) failure = caught;
            }
            if (named.count(dotted)) return true;
        }
        if (named.count(dotted)) return true;
        if (haveLeaf) {
            attachModuleFile(dotted, leaf);
            return true;
        }
        if (failure) throw *failure;
        return false;
    }

    void System::validatePublicChain(const std::vector<std::string>& parts, const Location& location) const {
        auto it = named.find(parts[0]);
        if (it == named.end()) throw Error(location, "找不到模块 " + parts[0]);
        const NamedModule* definition = &it->second;
        std::string prefix = parts[0];
        for (size_t i = 1; i < parts.size(); ++i) {
            const std::string full = prefix + "." + parts[i];
            const auto child = definition->children.find(parts[i]);
            const auto nested = named.find(full);
            if (child == definition->children.end() || !definition->childExported.at(parts[i]) || nested == named.end()) {
                throw Error(location, "模块 '" + prefix + "' 中没有公有的 '" + parts[i] + "'，不能导入");
            }
            definition = &nested->second;
            prefix = full;
        }
    }

    std::vector<std::filesystem::path> System::collectNamedFiles(const std::string& full) const {
        std::set<std::filesystem::path> result;
        const std::vector<std::string> parts = splitDotted(full);
        for (size_t i = 1; i <= parts.size(); ++i) {
            const auto it = named.find(joinParts(parts, i));
            if (it != named.end()) result.insert(it->second.files.begin(), it->second.files.end());
        }
        return {result.begin(), result.end()};
    }

    void System::processImport(ResolvedFile& file, const ImportRequest& request) {
        Binding binding;
        std::string bindName = request.bindName;
        std::vector<std::filesystem::path> deps;
        const std::filesystem::path directory = file.parsed.path.parent_path();
        auto loadAndResolve = [&](const std::filesystem::path& path, const std::string& display) {
            const std::filesystem::path canon = canonical(path);
            loadParsed(canon, request.location, display);
            resolveFile(canon, request.location);
            return canon;
        };
        if (request.parts.size() == 1) {
            const std::filesystem::path candidate = directory / (request.parts[0] + ".rp");
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) {
                const std::filesystem::path canon = loadAndResolve(candidate, candidate.lexically_normal().string());
                binding = {false, canon, ""};
                deps = {canon};
                if (bindName.empty()) bindName = request.parts[0];
            } else if (ensureNamed(request.parts[0], file.parsed.path, request.location)) {
                binding = {true, {}, request.parts[0]};
                deps = collectNamedFiles(request.parts[0]);
                if (bindName.empty()) bindName = request.parts[0];
            } else {
                loadAndResolve(candidate, candidate.lexically_normal().string());  // 给出原来的“找不到”报错
                return;
            }
        } else {
            const std::string dotted = joinParts(request.parts, request.parts.size());
            if (!ensureNamed(dotted, file.parsed.path, request.location)) {
                throw Error(request.location, "找不到模块 " + dotted);
            }
            validatePublicChain(request.parts, request.location);
            deps = collectNamedFiles(dotted);
            if (bindName.empty()) {
                bindName = request.parts[0];
                binding = {true, {}, request.parts[0]};
            } else {
                binding = {true, {}, dotted};
            }
        }
        for (const std::filesystem::path& dep : deps) {
            if (std::find(file.parsed.directDeps.begin(), file.parsed.directDeps.end(), dep) == file.parsed.directDeps.end()) {
                file.parsed.directDeps.push_back(dep);
            }
        }
        const auto existing = file.bindings.find(bindName);
        if (existing != file.bindings.end() && !(existing->second == binding)) {
            throw Error(request.location, "'" + bindName + "' 已定义");
        }
        file.bindings[bindName] = binding;
        file.removed.erase(bindName);
    }

    void System::processUnimport(ResolvedFile& file, const UnimportRequest& request) {
        const std::vector<std::string>& parts = request.parts;
        if (parts.size() == 1) {
            const auto it = file.bindings.find(parts[0]);
            if (it == file.bindings.end()) {
                throw Error(request.location, "没有导入的模块名 '" + parts[0] + "'，不能 unimport");
            }
            file.bindings.erase(it);
            file.removed.insert(parts[0]);
            return;
        }
        const auto root = file.bindings.find(parts[0]);
        if (root == file.bindings.end()) {
            throw Error(request.location, "'" + parts[0] + "' 不是导入的模块名，不能 unimport");
        }
        std::string prefix = parts[0];
        if (root->second.named) {
            std::string full = root->second.full;
            for (size_t i = 1; i < parts.size(); ++i) {
                const NamedModule& definition = named.at(full);
                const bool exists = definition.children.count(parts[i]) != 0;
                if (!exists) {
                    throw Error(request.location, "'" + prefix + "' 中没有 '" + parts[i] + "'，不能 unimport");
                }
                if (i + 1 < parts.size()) {
                    const auto child = definition.children.find(parts[i]);
                    if (child == definition.children.end()) {
                        throw Error(request.location, "'" + prefix + "." + parts[i] + "' 中没有 '" + parts[i + 1] + "'，不能 unimport");
                    }
                    full = child->second;
                }
                prefix += "." + parts[i];
            }
        } else {
            throw Error(request.location, "'" + parts[0] + "' 中没有 '" + parts[1] + "'，不能 unimport");
        }
        file.removedPaths.insert(joinParts(parts, parts.size()));
    }

    void System::resolveFile(const std::filesystem::path& canonicalPath, const Location& location) {
        if (resolved.count(canonicalPath)) return;
        if (resolving.count(canonicalPath)) {
            throw Error(location, "模块 " + canonicalPath.string() + " 正在导入，不能互相导入");
        }
        resolving.insert(canonicalPath);
        ResolvedFile& file = resolvedFiles.at(canonicalPath);
        file.bindings.clear();
        const bool isMain = canonicalPath == mainFile;
        const auto argumentIndex = std::find(argumentFiles.begin(), argumentFiles.end(), canonicalPath);
        const bool isArgument = argumentIndex != argumentFiles.end();
        for (const std::filesystem::path& argument : argumentFiles) {
            if (argument == canonicalPath) continue;
            const bool earlier = isArgument && std::find(argumentFiles.begin(), argumentIndex, argument) != argumentIndex;
            if (isMain || !isArgument || earlier) {
                file.bindings[argument.stem().string()] = {false, argument, ""};
            }
        }
        const std::vector<Action> actions = file.parsed.actions;
        for (const Action& action : actions) {
            ResolvedFile& current = resolvedFiles.at(canonicalPath);
            if (action.isImport) processImport(current, action.import);
            else processUnimport(current, action.unimport);
        }
        resolving.erase(canonicalPath);
        resolved.insert(canonicalPath);
    }

    void System::resolve() {
        for (const std::filesystem::path& argument : argumentFiles) {
            resolveFile(argument, {argumentFiles.front().string(), 1, 1});
        }
    }

    std::vector<std::filesystem::path> System::linkOrder() const {
        std::vector<std::filesystem::path> order;
        std::set<std::filesystem::path> visited;
        const std::function<void(const std::filesystem::path&)> visit = [&](const std::filesystem::path& path) {
            if (!visited.insert(path).second) return;
            const auto it = resolvedFiles.find(path);
            if (it != resolvedFiles.end()) {
                for (const std::filesystem::path& dep : it->second.parsed.directDeps) visit(dep);
            }
            order.push_back(path);
        };
        for (const std::filesystem::path& argument : argumentFiles) visit(argument);
        return order;
    }

    const ResolvedFile& System::file(const std::filesystem::path& canonicalPath) const { return resolvedFiles.at(canonicalPath); }

    std::string System::cacheKey(const std::filesystem::path& canonicalPath) {
        const auto cached = keys.find(canonicalPath);
        if (cached != keys.end()) return cached->second;
        const ResolvedFile& file = resolvedFiles.at(canonicalPath);
        uint64_t hash = fnvMix(14695981039346656037ULL, file.parsed.source);
        std::vector<std::filesystem::path> deps = file.parsed.directDeps;
        std::sort(deps.begin(), deps.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) { return a.string() < b.string(); });
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (const std::filesystem::path& dep : deps) {
            hash = fnvMix(hash, dep.string());
            hash = fnvMix(hash, cacheKey(dep));
        }
        char buffer[17];
        std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);
        keys[canonicalPath] = buffer;
        return keys[canonicalPath];
    }

    std::string System::interfaceText(const std::filesystem::path& canonicalPath) const {
        const ParsedFile& parsed = resolvedFiles.at(canonicalPath).parsed;
        std::string out = "module " + parsed.stem + "\n";
        for (const auto& [full, module] : named) {
            if (!module.files.count(parsed.path)) continue;
            out += "module " + full + "\n";
            for (const auto& [childName, childFull] : module.children) {
                out += "child " + childFull + (module.childExported.at(childName) ? " 1\n" : " 0\n");
            }
        }
        return out;
    }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
