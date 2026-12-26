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
#include <sstream>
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

        std::string fnvHex(uint64_t hash) {
            char buffer[17];
            std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);
            return buffer;
        }

        std::string configHashHex() { return fnvHex(fnvMix(14695981039346656037ULL, "rp-module-interface-v2|rpc-2")); }

        bool readTextFile(const std::filesystem::path& path, std::string& out) {
            std::ifstream input(path, std::ios::binary);
            if (!input) return false;
            out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            return true;
        }

        bool writeAtomic(const std::filesystem::path& path, const std::string& content) {
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            const std::filesystem::path temp(path.string() + ".tmp");
            {
                std::ofstream output(temp, std::ios::binary | std::ios::trunc);
                if (!output) return false;
                output << content;
                output.flush();
                if (!output) {
                    std::error_code ignored;
                    std::filesystem::remove(temp, ignored);
                    return false;
                }
            }
            std::filesystem::rename(temp, path, error);
            if (error) {
                std::error_code ignored;
                std::filesystem::remove(temp, ignored);
                return false;
            }
            return true;
        }

        struct NamedDecl {
            std::string full;
            int line = 1;
            int col = 1;
            std::map<std::string, std::string> children;
            std::map<std::string, bool> exported;
        };

        struct InterfaceData {
            std::string stem;
            std::string content;
            std::string ledgerContent;
            uint64_t size = 0;
            unsigned long long mtime = 0;
            std::vector<NamedDecl> modules;
            std::vector<Action> actions;
        };

        std::string serializeInterface(const ParsedFile& parsed, const std::map<std::string, NamedModule>& named,
                                       const std::string& contentHash, uint64_t size, unsigned long long mtime) {
            std::string body = "rp-module-interface 2\nconfig " + configHashHex() + "\ncontent " + contentHash + "\nstem " + parsed.stem +
                               "\nledger " + std::to_string(size) + " " + std::to_string(mtime) + " " + contentHash + "\n";
            for (const auto& [full, module] : named) {
                if (!module.files.count(parsed.path)) continue;
                std::string children;
                for (const auto& [childName, childFull] : module.children) {
                    if (!children.empty()) children += ",";
                    children += childName + "=" + childFull + ":" + (module.childExported.at(childName) ? "1" : "0");
                }
                if (children.empty()) children = "-";
                body += "module " + full + " " + std::to_string(module.declLine) + " " + std::to_string(module.declCol) + " " + children + "\n";
            }
            for (const auto& action : parsed.actions) {
                if (action.isImport) {
                    body += "action import " + std::to_string(action.import.location.line) + " " + std::to_string(action.import.location.col) + " " +
                            (action.import.bindName.empty() ? "-" : action.import.bindName) + " " +
                            joinParts(action.import.parts, action.import.parts.size()) + "\n";
                } else {
                    body += "action unimport " + std::to_string(action.unimport.location.line) + " " + std::to_string(action.unimport.location.col) + " " +
                            joinParts(action.unimport.parts, action.unimport.parts.size()) + "\n";
                }
            }
            return body + "checksum " + fnvHex(fnvMix(14695981039346656037ULL, body)) + "\n";
        }

        bool parseInterface(const std::string& text, InterfaceData& data) {
            const size_t cpos = text.rfind("\nchecksum ");
            if (cpos == std::string::npos) return false;
            const std::string body = text.substr(0, cpos + 1);
            std::string expect;
            {
                std::istringstream tail(text.substr(cpos + 1));
                std::string word;
                if (!(tail >> word >> expect)) return false;
            }
            if (fnvHex(fnvMix(14695981039346656037ULL, body)) != expect) return false;
            std::vector<std::string> lines;
            {
                std::istringstream input(body);
                std::string line;
                while (std::getline(input, line)) {
                    if (!line.empty()) lines.push_back(line);
                }
            }
            if (lines.size() < 5 || lines[0] != "rp-module-interface 2") return false;
            const auto splitLine = [](const std::string& line) {
                std::vector<std::string> parts;
                std::istringstream ss(line);
                std::string w;
                while (ss >> w) parts.push_back(w);
                return parts;
            };
            try {
                const auto config = splitLine(lines[1]);
                if (config.size() != 2 || config[0] != "config" || config[1] != configHashHex()) return false;
                const auto content = splitLine(lines[2]);
                if (content.size() != 2 || content[0] != "content") return false;
                data.content = content[1];
                const auto stemLine = splitLine(lines[3]);
                if (stemLine.size() != 2 || stemLine[0] != "stem") return false;
                data.stem = stemLine[1];
                const auto ledger = splitLine(lines[4]);
                if (ledger.size() != 4 || ledger[0] != "ledger") return false;
                data.size = std::stoull(ledger[1]);
                data.mtime = std::stoull(ledger[2]);
                data.ledgerContent = ledger[3];
                if (data.ledgerContent != data.content) return false;
                for (size_t i = 5; i < lines.size(); ++i) {
                    const auto t = splitLine(lines[i]);
                    if (t.size() >= 2 && t[0] == "module") {
                        if (t.size() != 5) return false;
                        NamedDecl decl;
                        decl.full = t[1];
                        decl.line = std::stoi(t[2]);
                        decl.col = std::stoi(t[3]);
                        if (t[4] != "-") {
                            size_t begin = 0;
                            while (begin < t[4].size()) {
                                const size_t comma = t[4].find(',', begin);
                                const std::string entry = t[4].substr(begin, comma == std::string::npos ? std::string::npos : comma - begin);
                                const size_t eq = entry.find('=');
                                const size_t colon = entry.rfind(':');
                                if (eq == std::string::npos || colon == std::string::npos || colon <= eq + 1) return false;
                                const char flag = entry.back();
                                if (flag != '0' && flag != '1') return false;
                                const std::string childName = entry.substr(0, eq);
                                decl.children[childName] = entry.substr(eq + 1, colon - eq - 1);
                                decl.exported[childName] = flag == '1';
                                if (comma == std::string::npos) break;
                                begin = comma + 1;
                            }
                        }
                        data.modules.push_back(std::move(decl));
                    } else if (t.size() >= 2 && t[0] == "action" && t[1] == "import") {
                        if (t.size() != 6) return false;
                        Action action;
                        action.isImport = true;
                        action.import.location = {"", std::stoi(t[2]), std::stoi(t[3])};
                        action.import.bindName = t[4] == "-" ? "" : t[4];
                        action.import.parts = splitDotted(t[5]);
                        data.actions.push_back(std::move(action));
                    } else if (t.size() >= 2 && t[0] == "action" && t[1] == "unimport") {
                        if (t.size() != 5) return false;
                        Action action;
                        action.isImport = false;
                        action.unimport.location = {"", std::stoi(t[2]), std::stoi(t[3])};
                        action.unimport.parts = splitDotted(t[4]);
                        data.actions.push_back(std::move(action));
                    } else {
                        return false;
                    }
                }
            } catch (...) {
                return false;
            }
            return true;
        }

        std::map<std::string, CacheIndexEntry> readIndex(const std::filesystem::path& path) {
            std::map<std::string, CacheIndexEntry> result;
            std::string text;
            if (!readTextFile(path, text)) return result;
            std::istringstream input(text);
            std::string line;
            while (std::getline(input, line)) {
                if (line.empty()) continue;
                std::vector<std::string> fields;
                size_t begin = 0;
                while (true) {
                    const size_t tab = line.find('\t', begin);
                    fields.push_back(line.substr(begin, tab == std::string::npos ? std::string::npos : tab - begin));
                    if (tab == std::string::npos) break;
                    begin = tab + 1;
                }
                if (fields.size() != 4) continue;
                try {
                    result[fields[0]] = {fields[1], std::stoull(fields[2]), std::stoull(fields[3])};
                } catch (...) {
                }
            }
            return result;
        }

        void writeIndex(const std::filesystem::path& path, const std::map<std::string, CacheIndexEntry>& index) {
            std::string text;
            for (const auto& [key, entry] : index) {
                text += key + "\t" + entry.content + "\t" + std::to_string(entry.size) + "\t" + std::to_string(entry.mtime) + "\n";
            }
            writeAtomic(path, text);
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
        const std::string stem = canonicalPath.stem().string();
        std::error_code ec;
        const auto status = std::filesystem::status(canonicalPath, ec);
        uint64_t fileSize = 0;
        unsigned long long mtime = 0;
        if (!ec && status.type() == std::filesystem::file_type::regular) {
            const auto sz = std::filesystem::file_size(canonicalPath, ec);
            if (!ec) fileSize = (uint64_t)sz;
            const auto wt = std::filesystem::last_write_time(canonicalPath, ec);
            if (!ec) mtime = (unsigned long long)wt.time_since_epoch().count();
        }
        const std::filesystem::path cfgDir = cacheDirectory() / configHashHex();
        if (!interfaceIndexLoaded) {
            interfaceIndex = readIndex(cfgDir / "index.tsv");
            interfaceIndexLoaded = true;
        }
        InterfaceData data;
        bool hit = false;
        std::string hitHash;
        std::string source;
        const auto idx = interfaceIndex.find(canonicalPath.string());
        if (idx != interfaceIndex.end()) {  // 先按 stat 账本命中：不读源码、不词法、不解析
            std::string text;
            if (readTextFile(cfgDir / (idx->second.content + ".rpmod"), text) && parseInterface(text, data) && data.stem == stem &&
                data.size == fileSize && idx->second.size == fileSize && idx->second.mtime == mtime && data.content == idx->second.content) {
                hit = true;
                hitHash = idx->second.content;
            }
        }
        std::string contentHash;
        if (!hit) {
            std::ifstream input(canonicalPath, std::ios::binary);
            if (!input) throw Error(location, "找不到模块 " + display);
            source.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            contentHash = fnvHex(fnvMix(14695981039346656037ULL, source));
            std::string text;
            if (readTextFile(cfgDir / (contentHash + ".rpmod"), text) && parseInterface(text, data) && data.stem == stem &&
                data.size == source.size() && data.content == contentHash) {  // 内容哈希命中（mtime 变了也认）
                hit = true;
                hitHash = contentHash;
            }
        }
        ResolvedFile loaded;
        loaded.parsed.path = canonicalPath;
        loaded.parsed.stem = stem;
        if (hit) {
            loaded.parsed.source = source;
            loaded.parsed.contentHash = hitHash;
            loaded.parsed.actions = data.actions;
            for (auto& action : loaded.parsed.actions) {
                Location& loc = action.isImport ? action.import.location : action.unimport.location;
                loc.file = display;
            }
            for (const auto& decl : data.modules) {
                NamedModule& module = named[decl.full];
                module.full = decl.full;
                module.declLine = decl.line;
                module.declCol = decl.col;
                module.files.insert(canonicalPath);
                for (const auto& [childName, childFull] : decl.children) {
                    module.children[childName] = childFull;
                    module.childExported[childName] = decl.exported.at(childName);
                }
            }
            if (idx == interfaceIndex.end() || idx->second.mtime != mtime || idx->second.content != hitHash) {
                interfaceIndex[canonicalPath.string()] = {hitHash, fileSize, mtime};
                writeIndex(cfgDir / "index.tsv", interfaceIndex);
            }
        } else {
            loaded.parsed.source = source;
            loaded.parsed.contentHash = contentHash;
            const std::vector<Token> tokens = tokenize(source, display);
            parseModuleFile(tokens, loaded.parsed, named);
            try {  // 接口落盘失败不影响本次编译，只损失下次命中
                const std::string text = serializeInterface(loaded.parsed, named, contentHash, source.size(), mtime);
                writeAtomic(cfgDir / (contentHash + ".rpmod"), text);
                interfaceIndex[canonicalPath.string()] = {contentHash, fileSize, mtime};
                writeIndex(cfgDir / "index.tsv", interfaceIndex);
            } catch (...) {
            }
        }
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
            if (interfaceIndex.count(canon.string())) {  // 已有接口账本：先走接口命中，避免为发现而重读源码
                try {
                    loadParsed(canon, location, entry.lexically_normal().string());
                } catch (const Error& caught) {
                    if (!failure) failure = caught;
                }
                if (named.count(dotted)) return true;
                continue;
            }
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
        std::string records = "stem=" + file.parsed.stem + "\n";
        for (const auto& [full, module] : named) {
            if (!module.files.count(file.parsed.path)) continue;
            records += "module " + full + " " + std::to_string(module.declLine) + ":" + std::to_string(module.declCol);
            for (const auto& [childName, childFull] : module.children) {
                records += " " + childName + "=" + childFull + ":" + (module.childExported.at(childName) ? "1" : "0");
            }
            records += "\n";
        }
        for (const auto& action : file.parsed.actions) {
            if (action.isImport) {
                records += "import " + action.import.bindName + " " + joinParts(action.import.parts, action.import.parts.size()) + " " +
                           std::to_string(action.import.location.line) + ":" + std::to_string(action.import.location.col) + "\n";
            } else {
                records += "unimport " + joinParts(action.unimport.parts, action.unimport.parts.size()) + " " +
                           std::to_string(action.unimport.location.line) + ":" + std::to_string(action.unimport.location.col) + "\n";
            }
        }
        uint64_t hash = fnvMix(14695981039346656037ULL, records);
        std::vector<std::filesystem::path> deps = file.parsed.directDeps;
        std::sort(deps.begin(), deps.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) { return a.string() < b.string(); });
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (const std::filesystem::path& dep : deps) hash = fnvMix(hash, cacheKey(dep));
        const std::string key = fnvHex(fnvMix(14695981039346656037ULL, configHashHex() + ":" + fnvHex(hash)));
        keys[canonicalPath] = key;
        return keys[canonicalPath];
    }

    std::filesystem::path cacheDirectory() {
        std::error_code error;
        if (const char* value = std::getenv("RP_MODULE_CACHE"); value && *value) return value;
        if (const char* value = std::getenv("XDG_CACHE_HOME"); value && *value) return std::filesystem::path(value) / "rp" / "modules";
        if (const char* value = std::getenv("HOME"); value && *value) return std::filesystem::path(value) / ".cache" / "rp" / "modules";
        return std::filesystem::temp_directory_path(error) / "rp" / "modules";
    }

}  // namespace rp::modules
