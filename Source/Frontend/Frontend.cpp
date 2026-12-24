#include "Frontend.h"

#include <pthread.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "Interpreter.h"
#include "Library.h"
#include "Parser.h"
#include "Tree.h"

namespace rp {

    bool useRpFrontend = false;

    namespace {

        // 每层括号要经过前端的好几个函数，因此在栈更大的线程中执行，使嵌套的限制与 C++ 写的前端相同
        constexpr size_t frontendStack = size_t{sizeof(void*) > 4 ? 512u : 128u} << 20;
        constexpr size_t frontendDepth = 20 * size_t{maxDepth};

        void onLargeStack(const std::function<void()>& work) {
            struct Task {
                const std::function<void()>& work;
                std::exception_ptr failure;
            } task{work, nullptr};
            pthread_attr_t attributes;
            pthread_attr_init(&attributes);
            pthread_attr_setstacksize(&attributes, frontendStack);
            pthread_t thread;
            const auto entry = [](void* argument) -> void* {
                Task& task = *static_cast<Task*>(argument);
                try {
                    task.work();
                } catch (...) {
                    task.failure = std::current_exception();
                }
                return nullptr;
            };
            const int problem = pthread_create(&thread, &attributes, entry, &task);
            pthread_attr_destroy(&attributes);
            if (problem != 0) throw std::system_error(problem, std::generic_category(), "无法执行用 rp 写的前端");
            pthread_join(thread, nullptr);
            if (task.failure) std::rethrow_exception(task.failure);
        }

        Value makeArray(const std::vector<Value>& items) {
            auto array = std::make_shared<Array>();
            for (const Value& item : items) array->items.push_back(makeCell(item));
            return {std::move(array)};
        }

        Value makeObject(const std::vector<std::pair<std::string, Value>>& items) {
            auto object = std::make_shared<Object>();
            for (const auto& [key, value] : items) object->add({makeCell(Value{key}), "", makeCell(value)});
            return {std::move(object)};
        }

        // 每个名字对应 [用 rp 写的函数的参数个数…]，以及 C++ 函数最少、最多几个参数，没有时为 -1
        Value describeLibrary() {
            struct Form {
                std::vector<Value> counts;
                long long least = -1, most = -1;
            };
            std::map<std::string, Form> forms;
            for (const FunctionForm& form : libraryFunctions()) forms[form.name].counts.push_back({static_cast<long long>(form.inputs.size())});
            for (const LibraryFunction& function : libraryEntries) {
                Form& form = forms[function.name];
                form.least = static_cast<long long>(function.least);
                form.most = static_cast<long long>(function.inputs.size());
            }
            std::vector<std::pair<std::string, Value>> items;
            for (const auto& [name, form] : forms) items.push_back({name, makeArray({makeArray(form.counts), Value{form.least}, Value{form.most}})});
            return makeObject(items);
        }

        // 用 rp 写的前端，只建立一次
        class RpFrontend {
          public:
            static RpFrontend& instance() {
                static auto* frontend = new RpFrontend;
                return *frontend;
            }

            // 执行 函数(input)
            Value call(bool isParsing, const Value& input) {
                Runtime* const outer = std::exchange(Runtime::current, &interpreter.machine());
                Value result;
                Program& program = isParsing ? parsing : lexing;
                std::get<LiteralExpr>(std::get<AssignStmt>(program[0].node).value->node).value = input;
                try {
                    onLargeStack([&] {
                        interpreter.machine().useStack(frontendDepth, frontendStack - (16 << 20));
                        interpreter.run(program);
                    });
                } catch (const Error& error) {
                    Runtime::current = outer;
                    throw std::logic_error("用 rp 写的前端出错：第 " + std::to_string(error.location.file) + " 个文件第 " + std::to_string(error.location.line) + " 行 " + error.what());
                }
                result = interpreter.valueOf("result");
                Runtime::current = outer;
                return result;
            }

          private:
            RpFrontend() {
                Runtime* const outer = Runtime::current;
                all = parseEmbedded(frontendSources, "import 词法 import 语法 input=0 result=词法.tokens(input) input=0 result=语法.run(input)");
                std::vector<Stmt> statements[2];
                for (int i = 1; i >= 0; --i) {
                    for (int k = 0; k < 2; ++k) {
                        statements[i].insert(statements[i].begin(), std::move(all.back()));
                        all.pop_back();
                    }
                }
                lexing = std::move(statements[0]);
                parsing = std::move(statements[1]);
                interpreter.run(all);
                Runtime::current = outer;
            }

            Interpreter interpreter{std::cout};
            Program all, lexing, parsing;
        };

    }  // namespace

    std::vector<Token> tokenizeWithRp(const std::string& source, int file) {
        if (!isUtf8(source)) return tokenize(source, file);  // rp 的字符串总是 UTF-8，由它报告出错的位置
        const Value result = RpFrontend::instance().call(false, Value{source});
        std::vector<Token> tokens;
        for (const Ref& item : result.array()->items) {
            const auto& parts = item->value.array()->items;
            const auto text = [&](size_t i) -> const std::string& { return std::get<std::string>(parts[i]->value.data); };
            const auto number = [&](size_t i) { return static_cast<int>(std::get<long long>(parts[i]->value.data)); };
            const std::string& kind = text(0);
            const Location location{number(2), number(3), file};
            if (kind == "错") throw Error(location, text(1));
            const TokenKind type = kind == "词" ? TokenKind::Word : kind == "数" ? TokenKind::Number : kind == "串" ? TokenKind::String : kind == "符" ? TokenKind::Symbol : TokenKind::End;
            tokens.push_back({type, text(1), location, number(4) != 0, number(5)});
        }
        return tokens;
    }

    Program parseWithRp(Sources& sources, const std::vector<std::string>& files) {
        if (!isUtf8(sources[0].text)) tokenize(sources[0].text);
        std::error_code error;
        const std::filesystem::path main = std::filesystem::canonical(sources[0].name, error);
        std::vector<Value> project;
        for (const std::string& file : files) {
            if (!std::filesystem::equivalent(file, main, error)) project.push_back({file});
        }
        static Value library = describeLibrary();  // 只交给它一次，它会保留
        const Value result = RpFrontend::instance().call(true, makeObject({{"text", {sources[0].text}}, {"name", {sources[0].name}}, {"main", {main.string()}}, {"project", makeArray(project)}, {"known", library}}));
        library = makeObject({});
        return makeTree(result, sources);
    }

}  // namespace rp
