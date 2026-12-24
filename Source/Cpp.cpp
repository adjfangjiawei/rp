#include "Cpp.h"

#include <algorithm>
#include <cctype>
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
#include "Library.h"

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

        // ---- 查找导出的函数 ----

        struct CppToken {
            enum Kind { Word, String, Symbol } kind;
            std::string text;  // 字符串为空
            size_t begin;
            size_t end;
            int depth;  // 外面花括号的层数，extern "C"{} 不算；花括号本身算在外面

            bool is(const std::string& expected) const { return kind != String && text == expected; }
            bool isAny(const char* symbols) const { return kind == Symbol && std::strchr(symbols, text[0]); }
        };

        struct CppScan {
            std::vector<CppToken> tokens;
            size_t end = std::string::npos;  // 多余的 '}' 的位置
            bool includes = false;           // #include
            bool includesLocal = false;      // #include "…"
        };

        bool isCppWord(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80; }

        // 粗略地分成 token，数字也算单词，每个符号各成一个
        CppScan scanCpp(const std::string& source, size_t begin) {
            CppScan scan;
            std::vector<bool> open;  // 各层花括号是否计入 depth
            int depth = 0;
            bool lineStart = true;
            size_t i = begin;
            const auto peek = [&](size_t offset = 0) { return i + offset < source.size() ? source[i + offset] : '\0'; };
            const auto skipComment = [&] {
                if (peek() != '/') return false;
                if (peek(1) == '/') {
                    while (i < source.size() && !(source[i] == '\n' && source[i - 1] != '\\')) ++i;
                    return true;
                }
                if (peek(1) != '*') return false;
                const size_t end = source.find("*/", i + 2);
                i = end == std::string::npos ? source.size() : end + 2;
                return true;
            };
            const auto add = [&](CppToken::Kind kind, size_t start) {
                scan.tokens.push_back({kind, kind == CppToken::String ? "" : source.substr(start, i - start), start, i, depth});
            };
            while (i < source.size()) {
                const size_t start = i;
                const char c = source[i];
                if (c == '\n') {
                    lineStart = true;
                    ++i;
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(c))) {
                    ++i;
                    continue;
                }
                if (skipComment()) continue;
                if (c == '#' && lineStart) {
                    while (i < source.size() && source[i] != '\n') {
                        if (skipComment()) continue;
                        i += peek() == '\\' && peek(1) == '\r' ? 3 : peek() == '\\' ? 2 : 1;
                    }
                    i = std::min(i, source.size());
                    std::istringstream line(source.substr(start + 1, i - start - 1));
                    std::string directive;
                    char quote = 0;
                    line >> std::ws;
                    while (std::isalpha(line.peek())) directive += static_cast<char>(line.get());
                    line >> quote;
                    scan.includes = scan.includes || directive == "include";
                    scan.includesLocal = scan.includesLocal || (directive == "include" && quote != '<');
                    continue;
                }
                lineStart = false;
                if (c == '"' || c == '\'') {
                    const CppToken* last = scan.tokens.empty() ? nullptr : &scan.tokens.back();
                    const bool prefixed = last && last->end == start;
                    if (c == '"' && prefixed && (last->is("R") || last->is("LR") || last->is("uR") || last->is("UR") || last->is("u8R"))) {
                        const size_t bracket = source.find('(', i);
                        size_t end = std::string::npos;
                        if (bracket != std::string::npos) {
                            std::string closing = ")";
                            closing += source.substr(i + 1, bracket - i - 1);
                            closing += '"';
                            end = source.find(closing, bracket);
                            if (end != std::string::npos) end += closing.size();
                        }
                        i = std::min(end, source.size());
                    } else {
                        for (++i; i < source.size() && source[i] != c && source[i] != '\n'; ++i) i += source[i] == '\\';
                        i = std::min(i + 1, source.size());
                    }
                    add(CppToken::String, start);
                } else if (isCppWord(c)) {
                    const bool number = std::isdigit(static_cast<unsigned char>(c));
                    while (isCppWord(peek()) || (number && (peek() == '.' || (peek() == '\'' && isCppWord(peek(1)))))) ++i;
                    add(CppToken::Word, start);
                } else {
                    ++i;
                    if (c == '}') {
                        if (open.empty()) {
                            scan.end = start;
                            return scan;
                        }
                        depth -= open.back();
                        open.pop_back();
                    }
                    const size_t count = scan.tokens.size();
                    add(CppToken::Symbol, start);
                    if (c == '{') {
                        const bool linkage = count >= 2 && scan.tokens[count - 1].kind == CppToken::String && scan.tokens[count - 2].is("extern");
                        open.push_back(!linkage);
                        depth += !linkage;
                    }
                }
            }
            return scan;
        }

        // open 处的 '(' 或 '<' 与哪里配对，没有时为 tokens 的个数
        size_t findClosing(const std::vector<CppToken>& tokens, size_t open) {
            const bool angle = tokens[open].is("<");
            int depth = 0;
            int nested = 0;  // <> 中的其他括号，其中的 > 是大于号
            for (size_t i = open; i < tokens.size(); ++i) {
                if (angle) {
                    if (nested == 0 && tokens[i].is(">") && !tokens[i - 1].is("-")) --depth;
                    if (nested == 0 && tokens[i].is("<")) ++depth;
                    nested += tokens[i].isAny("([{");
                    nested -= tokens[i].isAny(")]}");
                } else {
                    depth += tokens[i].is("(");
                    depth -= tokens[i].is(")");
                }
                if (depth == 0) return i;
            }
            return tokens.size();
        }

        // template 后的 <…>，open 和 close 是两个尖括号
        std::vector<CppFunction::Parameter> parseTemplate(const std::string& source, const std::vector<CppToken>& tokens, size_t open, size_t close) {
            std::vector<CppFunction::Parameter> result;
            int depth = 0;
            for (size_t i = open + 1, begin = i; close > open + 1 && i <= close; ++i) {
                if (i < close) {
                    depth += tokens[i].isAny("([{<");
                    depth -= tokens[i].isAny(")]}>");
                    if (depth > 0 || !tokens[i].is(",")) continue;
                }
                CppFunction::Parameter parameter{"", tokens[begin].is("class") || tokens[begin].is("typename"), "", false};
                size_t end = begin;
                for (int inside = 0; end < i && (inside > 0 || !tokens[end].is("=")); ++end) {
                    inside += tokens[end].is("<");
                    inside -= tokens[end].is(">");
                    parameter.pack = parameter.pack || (inside == 0 && tokens[end].is("."));
                }
                if (end > begin + 1 && tokens[end - 1].kind == CppToken::Word) parameter.name = tokens[end - 1].text;
                if (end + 1 < i) parameter.fallback = source.substr(tokens[end + 1].begin, tokens[i - 1].end - tokens[end + 1].begin);
                result.push_back(std::move(parameter));
                begin = i + 1;
            }
            return result;
        }

        Location advance(Location location, const std::string& text, size_t end) {
            for (size_t i = 0; i < end; ++i) {
                if (text[i] == '\n') {
                    ++location.line;
                    location.column = 1;
                } else if ((text[i] & 0xC0) != 0x80) {
                    ++location.column;
                }
            }
            return location;
        }

        // 使编译器报告的位置是 rp 源文件中的位置
        std::string lineMark(Location location) {
            return "\n#line " + std::to_string(location.line) + " \"rp\"\n" + std::string(static_cast<size_t>(location.column - 1), ' ');
        }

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
                found = line.find("undefined ");  // 链接时的错误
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
            const std::string key = "// " + std::string(chosen ? chosen : "") + " | " + (flags ? flags : "") + " | " +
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
            int status = 127;
            for (std::vector<std::string>& command : compilers) {
                command.insert(command.end(), {"-std=c++20", "-O2", "-shared", "-fPIC", "-w", "-fvisibility=hidden"});
                if (!block.directory.empty()) command.insert(command.end(), {"-iquote", block.directory});
                command.insert(command.end(), {input, "-o", output});
                const std::vector<std::string> extra = split(flags);
                command.insert(command.end(), extra.begin(), extra.end());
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

        // ---- 值的传递，格式见 CppBridge.cpp ----

        template <typename T>
        void put(std::string& out, T value) {
            char bytes[sizeof value];
            std::memcpy(bytes, &value, sizeof value);
            out.append(bytes, sizeof value);
        }

        void putText(std::string& out, std::string_view text) {
            put<std::uint64_t>(out, text.size());
            out += text;
        }

        void checkNesting(int depth, Location location) {
            if (depth > 1000) throw Error(location, "传给 C++ 的值嵌套过深，或循环引用了自己");
        }

        [[noreturn]] void rejectValue(const Value& value, Location location) {
            throw Error(location, "不能把" + std::string(value.typeName()) + "传给 C++");
        }

        void encode(std::string& out, const Value& value, Location location, int depth = 0) {
            checkNesting(depth, location);
            const auto items = [&](char kind, const auto& list) {
                out += kind;
                put<std::uint64_t>(out, list.size());
                for (const Ref& item : list) encode(out, item->value, location, depth + 1);
            };
            if (auto* integer = std::get_if<long long>(&value.data)) {
                out += 'i';
                put<std::int64_t>(out, *integer);
            } else if (auto* item = std::get_if<Enum>(&value.data)) {
                out += 'i';
                put<std::int64_t>(out, item->value());
            } else if (auto* real = std::get_if<double>(&value.data)) {
                out += 'd';
                put(out, *real);
            } else if (auto* boolean = std::get_if<bool>(&value.data)) {
                out += 'b';
                out += static_cast<char>(*boolean);
            } else if (auto* text = std::get_if<std::string>(&value.data)) {
                out += 's';
                putText(out, *text);
            } else if (Bytes* bytes = value.bytes()) {
                out += 'y';
                putText(out, bytes->view());
            } else if (Array* array = value.array()) {
                items('a', array->items);
            } else if (Tuple* tuple = value.tuple()) {
                items('t', tuple->items);
            } else if (Set* set = value.set()) {
                out += 'e';
                put<std::uint64_t>(out, set->items.size());
                for (const Value& item : set->items) encode(out, item, location, depth + 1);
            } else if (Object* object = value.object()) {
                out += 'o';
                put<std::uint64_t>(out, object->members.size());
                for (const Member& member : object->members) {
                    putText(out, toText(member.key->value, location));
                    encode(out, member.value->value, location, depth + 1);
                }
            } else if (value.isNone()) {
                out += 'u';
            } else if (std::holds_alternative<std::nullptr_t>(value.data)) {
                out += 'n';
            } else {
                rejectValue(value, location);
            }
        }

        class Decoder {
          public:
            Decoder(const char* data, Location location) : at(data), location(location) {}

            template <typename T>
            T raw() {
                T value;
                std::memcpy(&value, at, sizeof value);
                at += sizeof value;
                return value;
            }

            char peek() const { return *at; }

            // inside 表示在数组、对象或集合中，那里不能有元组
            Value read(bool inside = false) {
                switch (const char kind = raw<char>()) {
                    case 'i': return {static_cast<long long>(raw<std::int64_t>())};
                    case 'd': return {raw<double>()};
                    case 'b': return {raw<char>() != 0};
                    case 'n': return {nullptr};
                    case 's': return {text()};
                    case 'y': return {std::make_shared<Bytes>(content())};
                    case 'a':
                    case 't': {
                        std::vector<Ref> items;
                        for (size_t count = size(); count > 0; --count) items.push_back(makeCell(read(true)));
                        if (kind == 't' && !inside) {
                            auto tuple = std::make_shared<Tuple>();
                            tuple->items = std::move(items);
                            return {std::move(tuple)};
                        }
                        auto array = std::make_shared<Array>();
                        array->items.assign(items.begin(), items.end());
                        return {std::move(array)};
                    }
                    case 'e': {
                        auto set = std::make_shared<Set>();
                        for (size_t count = size(); count > 0; --count) set->add(read(true), location);
                        return {std::move(set)};
                    }
                    case 'o': {
                        auto object = std::make_shared<Object>();
                        for (size_t count = size(); count > 0; --count) {
                            Ref key = makeCell({text()});
                            object->add({std::move(key), "", makeCell(read(true))});
                        }
                        return {std::move(object)};
                    }
                    default: return {None{}};
                }
            }

          private:
            const char* at;
            Location location;

            size_t size() { return static_cast<size_t>(raw<std::uint64_t>()); }

            std::string content() {
                const size_t length = size();
                std::string result(at, length);
                at += length;
                return result;
            }

            std::string text() {
                std::string result = content();
                if (!isUtf8(result)) throw Error(location, "C++ 给出的字符串不是 UTF-8 编码的文本，其他内容请用 std::vector<unsigned char>");
                return result;
            }
        };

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
                        throw Error(location, std::string(value.typeName()) + "中各项的类型不同，不能推断 C++ 类型，请先用 specialize 指定");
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
            rejectValue(value, location);
        }

        Value makeNative(Native native) { return {std::shared_ptr<const Native>(std::make_shared<Native>(std::move(native)))}; }

    }  // namespace

    size_t findCppEnd(const std::string& source, size_t begin) { return scanCpp(source, begin).end; }

    bool CppFunction::hasPack() const {
        return std::any_of(parameters.begin(), parameters.end(), [](const Parameter& parameter) { return parameter.pack; });
    }

    std::string CppFunction::argumentsOf(const std::vector<std::string>& types, bool& complete) const {
        std::string result;
        complete = true;
        for (size_t i = 0; i < parameters.size(); ++i) {
            const bool given = i < types.size() && !types[i].empty();
            complete = complete && !parameters[i].pack && (given || !parameters[i].fallback.empty());
            if (!given) continue;
            if (!result.empty()) result += ',';
            result += types[i];
        }
        return result;
    }

    std::shared_ptr<const CppBlock> parseCpp(const std::string& text, const std::string& directory, Location location) {
        auto block = std::make_shared<CppBlock>();
        block->source = text;
        block->directory = directory;
        block->location = location;
        const CppScan scan = scanCpp(text, 0);
        block->includes = scan.includesLocal;
        const std::vector<CppToken>& tokens = scan.tokens;
        const auto fail = [&](size_t i, const std::string& message) {
            throw Error(advance(location, text, i < tokens.size() ? tokens[i].begin : text.size()), message);
        };

        std::map<size_t, std::pair<size_t, std::string>> changes;  // 位置，去掉的长度，换成的内容
        std::vector<size_t> positions;                             // 各个名字所在的 token
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (!tokens[i].is("exportrp")) continue;
            if (tokens[i].depth > 0) fail(i, "exportrp 只能写在最外层");
            const size_t begin = tokens[i].begin;
            do {
                ++i;
                const bool isName = i < tokens.size() && tokens[i].kind == CppToken::Word && !std::isdigit(static_cast<unsigned char>(tokens[i].text[0]));
                if (!isName) fail(i, "exportrp 后应为函数名");
                for (const CppFunction& function : block->functions) {
                    if (function.name == tokens[i].text) fail(i, "重复导出函数 '" + function.name + "'");
                }
                CppFunction function;
                function.name = tokens[i].text;
                block->functions.push_back(std::move(function));
                positions.push_back(i++);
            } while (i < tokens.size() && tokens[i].is(","));
            if (i < tokens.size() && !tokens[i].is(";")) fail(i, "exportrp 的函数名后应为 ';'");
            const size_t end = i < tokens.size() ? tokens[i].end : text.size();
            changes[begin] = {end - begin, lineMark(advance(location, text, end))};
        }
        if (block->functions.empty()) throw Error(location, "extern \"cpp\" 中没有导出函数，请写 exportrp 函数名;");

        for (size_t k = 0; k < block->functions.size(); ++k) {
            CppFunction& function = block->functions[k];
            bool found = false;
            int parentheses = 0;
            for (size_t i = 0; i + 1 < tokens.size(); ++i) {
                if (tokens[i].depth > 0) continue;
                parentheses += tokens[i].is("(");
                parentheses -= tokens[i].is(")");
                if (parentheses > 0 || !tokens[i].is(function.name) || !tokens[i + 1].is("(")) continue;
                size_t begin = i;  // 声明的开头
                while (begin > 0 && !(tokens[begin - 1].depth == 0 && tokens[begin - 1].isAny(";{}"))) --begin;
                std::vector<CppFunction::Parameter> parameters;
                bool isTemplate = false;
                while (tokens[begin].is("template") && tokens[begin + 1].is("<")) {
                    const size_t close = findClosing(tokens, begin + 1);
                    if (close >= i) break;
                    parameters = parseTemplate(text, tokens, begin + 1, close);
                    isTemplate = true;
                    begin = close + 1;
                }
                bool hasResult = false;
                bool isCall = false;  // 如 int x = f(1);
                for (size_t p = begin; p < i; ++p) {
                    hasResult = hasResult || !(tokens[p].is("inline") || tokens[p].is("static") || tokens[p].is("constexpr"));
                    isCall = isCall || tokens[p].is("=");
                }
                if (isCall) continue;
                if (!hasResult) changes[tokens[i].begin] = {0, "auto" + lineMark(advance(location, text, tokens[i].begin))};
                const size_t close = findClosing(tokens, i + 1);
                for (size_t p = i + 1; p < close; ++p) function.isDeduced = function.isDeduced || tokens[p].is("auto");
                // 先声明后定义时，缺省的模板实参写在声明中
                if (!found) function.parameters = std::move(parameters);
                function.isTemplate = function.isTemplate || isTemplate;
                found = true;
            }
            if (found) continue;
            if (!scan.includes) fail(positions[k], "extern \"cpp\" 中没有定义函数 '" + function.name + "'");
            function.isDeduced = true;
        }

        block->text = lineMark(location);
        size_t copied = 0;
        for (const auto& [position, change] : changes) {
            block->text += text.substr(copied, position - copied) + change.second;
            copied = position + change.first;
        }
        block->text += text.substr(copied);
        return block;
    }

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
        native.index = find(*text);
        if (native.index == whole) throw Error(location, this->text() + " 没有导出函数 '" + *text + "'");
        if (native.index != index) {
            native.specialized = false;
            native.types.clear();
            native.entries.clear();
        }
        return makeNative(std::move(native));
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
        std::string source = std::string(cppBridge) + block->text + "\n#line 1 \"bridge\"\n";
        const auto add = [&](size_t position, const std::string& suffix) {
            const std::string number = std::to_string(position);
            const std::string name = "::" + block->functions[position].name + suffix;
            source += "namespace rp_bridge { struct F" + number + " { template <class... X> auto operator()(X&&... x) const -> decltype(" + name +
                      "(static_cast<X&&>(x)...)) { return " + name + "(static_cast<X&&>(x)...); } }; }\n" +  //
                      "RP_EXPORT const char* rp_call_" + number + "(const char* data, std::size_t, std::size_t* size) {\n" +
                      "static std::string out;\nreturn ::rp_bridge::guard(out, size, [&] { ::rp_bridge::" +
                      (isFixed ? "run<::rp_bridge::F" + number + ">(&" + name + ", {data}, out)"
                               : "runDeduced<::rp_bridge::F" + number + (deduced.empty() ? "" : "," + deduced) + ">({data}, out)") +
                      "; });\n}\n";
        };
        if (function().isTemplate || !isFixed) {
            add(index, specialized ? "<" + arguments + ">" : "");
        } else {
            // 不是模板的函数一起编译，共用 C++ 中的变量
            for (size_t i = 0; i < block->functions.size(); ++i) {
                if (!block->functions[i].isTemplate && !block->functions[i].isDeduced) add(i, "");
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

    Value Native::call(const std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult, std::vector<Update>& updates,
                       Location location) const {
        if (index == whole) throw Error(location, text() + " 有多个函数，要写明调用哪一个，如 x." + block->functions[0].name + "(...)");
        const CppFunction& target = function();
        bool isFixed = false;
        const std::string written = target.argumentsOf(types, isFixed);
        isFixed = isFixed && !target.isDeduced && (!target.isTemplate || specialized);
        std::string deduced;
        std::string data;
        put<std::uint64_t>(data, arguments.size());
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (!isFixed && i > 0) deduced += ',';
            if (!isFixed) deduced += deduce(arguments[i], location);
            data += static_cast<char>(writable[i]);
            encode(data, arguments[i], location);
        }
        const Entry entry = compile(deduced, isFixed, written, location);

        std::cout.flush();  // 使 C++ 的输出排在后面
        size_t size = 0;
        const char* output = entry(data.data(), data.size(), &size);
        const std::string result(output, size);
        if (result[0] != 0) {
            throw Error(location, "C++ 函数 '" + target.name + "'" + (result[0] == 1 ? ": " : " 抛出异常: ") + result.substr(1));
        }
        Decoder decoder(result.data() + 1, location);
        Value value{None{}};
        if (decoder.peek() == 'v') {
            if (needResult) throw Error(location, "C++ 函数 '" + target.name + "' 没有返回值，不能作为值");
            decoder.raw<char>();
        } else {
            value = decoder.read();
        }
        while (decoder.raw<char>() != 0) {
            const auto position = static_cast<size_t>(decoder.raw<std::uint64_t>());
            updates.push_back({position, decoder.read()});
        }
        return value;
    }

}  // namespace rp
