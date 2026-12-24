#include "Cpp.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

#include "Bytes.h"

#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace rp {

    namespace {

        // ---- 编译 ----

#ifndef _WIN32

        std::vector<std::string> split(const char* text) {
            std::istringstream input(text ? text : "");
            return {std::istream_iterator<std::string>(input), {}};
        }

        // 执行程序，输出写到文件 log。没有这个程序时返回 127
        int execute(const std::vector<std::string>& command, const std::string& log) {
            std::vector<char*> arguments;
            for (const std::string& argument : command) arguments.push_back(const_cast<char*>(argument.c_str()));
            arguments.push_back(nullptr);
            std::string locale = "LC_ALL=C";  // 按英文的格式找出错误信息
            std::vector<char*> environment;
            for (char** item = environ; *item; ++item) {
                if (std::strncmp(*item, "LC_ALL=", 7) != 0) environment.push_back(*item);
            }
            environment.push_back(locale.data());
            environment.push_back(nullptr);

            const pid_t process = ::fork();
            if (process < 0) return -1;
            if (process == 0) {
                const int file = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
                const int empty = ::open("/dev/null", O_RDONLY);
                if (file < 0 || empty < 0) ::_exit(126);
                ::dup2(empty, 0);
                ::dup2(file, 1);
                ::dup2(file, 2);
                environ = environment.data();
                ::execvp(arguments[0], arguments.data());
                ::_exit(errno == ENOENT || errno == EACCES ? 127 : 126);
            }
            int status = 0;
            while (::waitpid(process, &status, 0) < 0) {
                if (errno != EINTR) return -1;
            }
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }

        std::string readFile(const std::filesystem::path& path) {
            std::ifstream input(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(input), {}};
        }

        // 从编译器的输出中找出第一个错误
        [[noreturn]] void reportCompiler(const std::string& log, const CppBlock& block, const std::string& name, Location location) {
            std::istringstream input(log);
            std::string first;
            for (std::string line; std::getline(input, line);) {
                if (first.empty()) first = line;
                size_t found = line.find("error: ");
                if (found != std::string::npos) {
                    const std::string message = line.substr(found + 7);
                    int row = 0;
                    int column = 0;
                    if (std::sscanf(line.c_str(), "rp:%d:%d:", &row, &column) == 2) {
                        throw Error({row, column, block.location.file}, "C++ 编译错误: " + message);
                    }
                    throw Error(location, "C++ 函数 '" + name + "' 编译错误: " + message);
                }
                found = std::min(line.find("undefined "), line.find("cannot find "));  // 链接时的错误
                if (found != std::string::npos) throw Error(location, "C++ 函数 '" + name + "' 链接错误: " + line.substr(found));
            }
            throw Error(location, "C++ 函数 '" + name + "' 编译失败: " + first);
        }

        // 编译结果留在这里供以后使用，不能使用时为空
        std::filesystem::path cacheDirectory() {
            const char* base = std::getenv("XDG_CACHE_HOME");
            const char* home = std::getenv("HOME");
            std::filesystem::path path;
            if (base && *base == '/') {
                path = std::filesystem::path(base) / "rp";
            } else if (home && *home == '/') {
                path = std::filesystem::path(home) / ".cache" / "rp";
            } else {
                return {};
            }
            std::error_code error;
            std::filesystem::create_directories(path, error);
            struct stat info {};
            // 会执行其中的代码，因此不能让别人写入
            if (::stat(path.c_str(), &info) != 0 || info.st_uid != ::geteuid()) return {};
            if ((info.st_mode & 022) != 0 && ::chmod(path.c_str(), 0700) != 0) return {};
            return ::access(path.c_str(), W_OK) == 0 ? path : std::filesystem::path{};
        }

        void* load(const std::filesystem::path& path) { return ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL); }

        // 编译成动态库并加载，相同的代码只做一次
        void* build(const std::string& source, const CppBlock& block, const std::string& name, Location location) {
            const char* chosen = std::getenv("RP_CXX");
            const char* flags = std::getenv("RP_CXXFLAGS");
            const std::string key = "// " + std::string(chosen ? chosen : "") + " | " + (flags ? flags : "") + " | " + block.flags + " | " +
                                    (block.includes ? block.directory : "") + "\n" + source;
            static std::map<std::string, void*> loaded;
            if (const auto found = loaded.find(key); found != loaded.end()) return found->second;

            const std::filesystem::path cache = block.includes ? std::filesystem::path{} : cacheDirectory();
            std::uint64_t hash = 14695981039346656037u;
            for (const char c : key) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211u;
            const std::string base = std::to_string(hash) + "-" + std::to_string(sizeof(void*) * 8);
            if (!cache.empty() && readFile(cache / (base + ".cpp")) == key) {
                if (void* library = load(cache / (base + ".so"))) return loaded[key] = library;
            }

            std::error_code error;
            std::string directory = (std::filesystem::temp_directory_path(error) / "rp-cpp-XXXXXX").string();
            if (error || !::mkdtemp(directory.data())) throw Error(location, "不能建立临时目录来编译 C++");
            struct Cleaner {
                const std::string& directory;
                ~Cleaner() {
                    std::error_code ignored;
                    std::filesystem::remove_all(directory, ignored);
                }
            } cleaner{directory};
            const std::string input = directory + "/code.cpp";
            const std::string output = directory + "/code.so";
            const std::string log = directory + "/log";
            std::ofstream(input, std::ios::binary) << key;

            std::vector<std::vector<std::string>> compilers = {{"c++"}, {"g++"}, {"clang++"}};
            const std::vector<std::string> chosenCommand = split(chosen);
            if (!chosenCommand.empty()) compilers = {chosenCommand};
            if (std::getenv("RP_CXX_WAIT") && !chosenCommand.empty()) {  // 安卓版第一次打开时在后台解压编译器，完成后才有这个文件
                for (int i = 0; i < 1200 && ::access(chosenCommand[0].c_str(), X_OK) != 0; ++i) ::usleep(100000);
            }
            int status = 127;
            for (std::vector<std::string>& command : compilers) {
                command.insert(command.end(), {"-std=c++20", "-O2", "-shared", "-fPIC", "-w", "-fvisibility=hidden"});
                if (!block.directory.empty()) command.insert(command.end(), {"-iquote", block.directory});
                command.insert(command.end(), {input, "-o", output});
                for (const std::string& option : {std::string(flags ? flags : ""), block.flags}) {
                    const std::vector<std::string> extra = split(option.c_str());
                    command.insert(command.end(), extra.begin(), extra.end());
                }
                status = execute(command, log);
                if (status != 127) break;
            }
            if (status == 127) {
                throw Error(location, chosenCommand.empty() ? "没有找到 C++ 编译器，extern \"cpp\" 需要 c++、g++ 或 clang++"
                                                            : "没有找到 RP_CXX 指定的 C++ 编译器 " + chosenCommand[0]);
            }
            if (status != 0) reportCompiler(readFile(log), block, name, location);
            void* library = load(output);
            if (!library) {
                const char* reason = ::dlerror();
                std::string message = reason ? reason : "原因不明";
                if (const size_t found = message.find("undefined symbol"); found != std::string::npos) message = message.substr(found);
                if (const size_t found = message.find("cannot locate symbol "); found != std::string::npos) {  // 安卓上的说法
                    message = "undefined symbol: " + message.substr(found + 21, message.find(" referenced") - found - 21);
                }
                throw Error(location, "不能加载编译出的 C++ 函数 '" + name + "': " + message);
            }
            if (!cache.empty()) {
                // 先写到别的名字再改名，其他程序不会读到一半；源码最后写，有它才算完整
                const std::string temporary = (cache / (base + "." + std::to_string(::getpid()))).string();
                std::filesystem::copy_file(output, temporary, std::filesystem::copy_options::overwrite_existing, error);
                if (!error) std::filesystem::rename(temporary, cache / (base + ".so"), error);
                if (!error) {
                    std::ofstream(temporary, std::ios::binary) << key;
                    std::filesystem::rename(temporary, cache / (base + ".cpp"), error);
                }
            }
            return loaded[key] = library;
        }

#endif

        // ---- 类型 ----

        void checkNesting(int depth, Location location) {
            if (depth > 1000) throw Error(location, "传给 C++ 的值嵌套过深，或循环引用了自己");
        }

        // 没有特化时，由实参的值得到 C++ 类型
        std::string deduce(const Value& value, Location location, int depth = 0) {
            checkNesting(depth, location);
            const auto common = [&](const auto& list, const auto& valueOf) {
                std::string result;
                for (const auto& item : list) {
                    const std::string type = deduce(valueOf(item), location, depth + 1);
                    if (result.empty() || (result == "long long" && type == "double")) {
                        result = type;
                    } else if (result != type && !(result == "double" && type == "long long")) {
                        return std::string("rp::value");  // 各项的类型不同
                    }
                }
                return result.empty() ? "long long" : result;
            };
            const auto cell = [](const Ref& item) -> const Value& { return item->value; };
            if (std::holds_alternative<long long>(value.data) || std::holds_alternative<Enum>(value.data)) return "long long";
            if (std::holds_alternative<double>(value.data)) return "double";
            if (std::holds_alternative<bool>(value.data)) return "bool";
            if (std::holds_alternative<std::string>(value.data)) return "std::string";
            if (std::holds_alternative<std::nullptr_t>(value.data)) return "std::nullptr_t";
            if (value.bytes()) return "std::vector<unsigned char>";
            if (Array* array = value.array()) return "std::vector<" + common(array->items, cell) + ">";
            if (Set* set = value.set()) return "std::set<" + common(set->items, [](const Value& item) -> const Value& { return item; }) + ">";
            if (Object* object = value.object()) {
                return "std::map<std::string," + common(object->members, [](const Member& m) -> const Value& { return m.value->value; }) + ">";
            }
            if (Tuple* tuple = value.tuple()) {
                std::string result = "std::tuple<";
                for (const Ref& item : tuple->items) {
                    if (&item != &tuple->items.front()) result += ',';
                    result += deduce(item->value, location, depth + 1);
                }
                return result + ">";
            }
            if (const Foreign* foreign = value.foreign(); foreign && foreign->object.type->name) return "::" + foreign->name();
            return "rp::value";  // 结构体、函数、none 等
        }

        Value makeNative(Native native) { return {std::shared_ptr<const Native>(std::make_shared<Native>(std::move(native)))}; }

    }  // namespace

    Value Native::create(std::shared_ptr<const CppBlock> block) {
        Native native;
        native.index = block->functions.size() == 1 ? 0 : whole;
        native.block = std::move(block);
        return makeNative(std::move(native));
    }

    std::string Native::text() const {
        std::string result = "cpp{";
        if (index == whole) {
            for (const CppFunction& item : block->functions) {
                if (&item != &block->functions.front()) result += ',';
                result += item.name;
            }
            return result + "}";
        }
        result += function().name;
        if (specialized) {
            bool complete = false;
            result += '<';
            result += function().argumentsOf(types, complete);
            result += '>';
        }
        return result += '}';
    }

    std::string Native::identity() const {
        const Location& location = block->location;
        return std::to_string(location.file) + ":" + std::to_string(location.line) + ":" + std::to_string(location.column) + ":" + text();
    }

    size_t Native::find(const std::string& name) const {
        for (size_t i = 0; i < block->functions.size(); ++i) {
            if (block->functions[i].name == name) return i;
        }
        return whole;
    }

    Value Native::name(Location location) const {
        if (index == whole) throw Error(location, text() + " 有多个函数，要先用 member(...) 取出一个");
        return {function().name};
    }

    Value Native::form() const {
        const auto add = [](Object& object, const std::string& key, Value value) { object.add({makeCell({key}), "", makeCell(std::move(value))}); };
        auto result = std::make_shared<Object>();
        if (index == whole) {
            auto members = std::make_shared<Object>();
            Native item;
            item.block = block;
            for (; item.index < block->functions.size(); ++item.index) add(*members, item.function().name, item.form());
            add(*result, "members", {std::move(members)});
            return {std::move(result)};
        }
        add(*result, "name", {function().name});
        if (function().isTemplate) {
            auto given = std::make_shared<Object>();
            for (size_t i = 0; i < function().parameters.size(); ++i) {
                const bool known = i < types.size() && !types[i].empty();
                add(*given, function().parameters[i].name, known ? Value{types[i]} : Value{nullptr});
            }
            add(*result, "types", {std::move(given)});
        }
        return {std::move(result)};
    }

    Value Native::member(const Value& name, Location location) const {
        auto* text = std::get_if<std::string>(&name.data);
        if (!text) throw Error(location, std::string("member() 的参数应为函数的名字，不能是") + name.typeName());
        Native native = *this;
        native.parts.clear();
        native.index = find(*text);
        if (native.index == whole) throw Error(location, this->text() + " 没有导出函数 '" + *text + "'");
        if (native.index != index) {
            native.specialized = false;
            native.types.clear();
            native.entries.clear();
        }
        return makeNative(std::move(native));
    }

    Ref& Native::part(const std::string& name, Location location) const {
        const auto found = parts.find(name);
        return found != parts.end() ? found->second : parts.emplace(name, makeCell(member({name}, location))).first->second;
    }

    Value Native::specialize(const std::vector<Value>& arguments, const std::vector<std::string>& names, Location location) const {
        if (index == whole) throw Error(location, text() + " 有多个函数，要先用 member(...) 取出一个再特化");
        const CppFunction& target = function();
        const std::vector<CppFunction::Parameter>& parameters = target.parameters;
        if (!target.isTemplate) throw Error(location, "C++ 函数 '" + target.name + "' 不是模板，不能特化");
        Native native;
        native.block = block;
        native.index = index;
        native.specialized = true;
        native.types = types;
        native.types.resize(parameters.size());
        size_t next = 0;
        for (size_t i = 0; i < arguments.size(); ++i) {
            size_t position = next;
            if (names[i].empty()) {
                while (position < parameters.size() && !native.types[position].empty() && !parameters[position].pack) ++position;
                next = position;
                if (position == parameters.size()) {
                    throw Error(location, "模板 '" + target.name + "' 只有 " + std::to_string(parameters.size()) + " 个参数");
                }
            } else {
                for (position = 0; position < parameters.size() && parameters[position].name != names[i];) ++position;
                if (position == parameters.size()) throw Error(location, "模板 '" + target.name + "' 没有参数 '" + names[i] + "'");
            }
            std::string type;
            if (auto* text = std::get_if<std::string>(&arguments[i].data)) {
                type = *text == "string" ? "std::string" : *text;
            } else if (!parameters[position].isType && (std::holds_alternative<long long>(arguments[i].data) || std::holds_alternative<bool>(arguments[i].data))) {
                type = toText(arguments[i], location);
            }
            const std::string& name = parameters[position].name;
            if (type.empty() || type.find_first_of("\n;{}#") != std::string::npos) {
                throw Error(location, "模板参数 '" + name + "' 应为" + (parameters[position].isType ? " C++ 的类型，如 int、\"std::vector<int>\"" : "整数，或写成字符串的 C++ 常量"));
            }
            std::string& slot = native.types[position];
            if (!slot.empty() && !parameters[position].pack) throw Error(location, "模板参数 '" + name + "' 已经指定");
            slot += (slot.empty() ? "" : ",") + type;
        }
        // C++ 的模板实参只能从左到右给出，中间省略的用缺省值
        size_t count = native.types.size();
        while (count > 0 && native.types[count - 1].empty()) --count;
        for (size_t i = 0; i < count; ++i) {
            if (!native.types[i].empty() || parameters[i].pack) continue;
            if (parameters[i].fallback.empty()) throw Error(location, "要先指定模板参数 '" + parameters[i].name + "'");
            native.types[i] = parameters[i].fallback;
        }
        bool complete = false;
        const std::string written = target.argumentsOf(native.types, complete);
        if (complete && !target.isDeduced) native.compile("", true, written, location);  // 类型不合适时在这里报告
        return makeNative(std::move(native));
    }

    Native::Entry Native::compile(const std::string& deduced, bool isFixed, const std::string& arguments, Location location) const {
        if (const auto found = entries.find(deduced); found != entries.end()) return found->second;
        std::string source = cppBridge + block->text + "\n#line 1 \"bridge\"\n";
        if (function().isTemplate || !isFixed) {
            source += cppEntry(function(), index, specialized ? "<" + arguments + ">" : "", isFixed, deduced);
        } else {
            // 不是模板的函数、类和变量一起编译，共用 C++ 中的变量
            for (size_t i = 0; i < block->functions.size(); ++i) {
                const CppFunction& item = block->functions[i];
                if (!item.isTemplate && !item.isDeduced) source += cppEntry(item, i, "", true, "");
            }
        }
#ifdef _WIN32
        throw Error(location, "extern \"cpp\" 还不支持 Windows");
#else
        void* symbol = ::dlsym(build(source, *block, function().name, location), ("rp_call_" + std::to_string(index)).c_str());
        if (!symbol) throw Error(location, "不能加载编译出的 C++ 函数 '" + function().name + "'");
        Entry entry = nullptr;
        std::memcpy(&entry, &symbol, sizeof(symbol));
        entries.emplace(deduced, entry);
        return entry;
#endif
    }

    Value Native::call(std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult, std::vector<Update>& updates,
                       Location location) const {
        if (index == whole) throw Error(location, text() + " 有多个函数，要写明调用哪一个，如 x." + block->functions[0].name + "(...)");
        const CppFunction& target = function();
        bool isFixed = false;
        const std::string written = target.argumentsOf(types, isFixed);
        isFixed = isFixed && !target.isDeduced && (!target.isTemplate || specialized);
        if (!isFixed && target.kind == CppFunction::Class) throw Error(location, "类模板 '" + target.name + "' 要先用 specialize 指定模板参数");
        std::string deduced;
        for (size_t i = 0; !isFixed && i < arguments.size(); ++i) {
            if (i > 0) deduced += ',';
            deduced += deduce(arguments[i], location);
        }
        return callEntry(compile(deduced, isFixed, written, location), nullptr, target.name, arguments, writable, needResult, &updates, location);
    }

    RpEntry Foreign::find(const std::string& name, void*& self) const {
        const auto search = [&](const auto& search, const RpClass& type, void* pointer) -> RpEntry {
            for (size_t i = 0; i < type.methodCount; ++i) {
                if (name != type.methods[i].name) continue;
                self = pointer;
                return type.methods[i].entry;
            }
            for (size_t i = 0; i < type.baseCount; ++i) {
                if (const RpEntry found = search(search, *type.bases[i].type, type.bases[i].cast(pointer))) return found;
            }
            return nullptr;
        };
        return search(search, *object.type, object.pointer);
    }

    Value Foreign::call(const std::string& method, std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult,
                        std::vector<Native::Update>& updates, Location location) const {
        void* self = nullptr;
        const RpEntry entry = find(method, self);
        if (!entry) throw Error(location, "C++ " + name() + " 没有公有的 '" + method + "'");
        return callEntry(entry, self, method, arguments, writable, needResult, &updates, location);
    }

}  // namespace rp
