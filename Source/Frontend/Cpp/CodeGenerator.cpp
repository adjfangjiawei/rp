#include "CodeGenerator.h"

#include "Cpp.h"
#include "Library.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace rp {

    namespace {

        struct Signature {
            const char* name;
            const char* result;
            std::vector<const char*> parameters;
        };

        // 与 RuntimeApi.cpp 中的函数一一对应
        const std::vector<Signature>& signatures() {
            static const std::vector<Signature> table = {
                {"rp_run", "i32", {"ptr", "ptr", "ptr", "i64"}},
                {"rp_source", "void", {"ptr", "i64", "ptr", "i64"}},
                {"rp_operand", "ptr", {}},
                {"rp_path", "ptr", {"ptr", "i64", "i32", "i32"}},
                {"rp_segment", "void", {"ptr", "i32", "ptr", "i64"}},
                {"rp_scope", "ptr", {}},
                {"rp_scope_outer", "void", {"ptr", "ptr", "i64"}},
                {"rp_scope_static", "void", {"ptr", "ptr", "i64"}},
                {"rp_scope_library", "void", {"ptr"}},
                {"rp_scope_member", "void", {"ptr", "ptr", "i64"}},
                {"rp_scope_capture", "void", {"ptr", "ptr", "i64", "ptr"}},
                {"rp_scope_type", "void", {"ptr", "ptr"}},
                {"rp_scope_start", "i32", {"ptr"}},
                {"rp_type", "ptr", {"ptr", "i64", "ptr"}},
                {"rp_type_field", "void", {"ptr", "ptr", "i64", "i32"}},
                {"rp_type_init", "void", {"ptr", "ptr", "ptr"}},
                {"rp_type_method", "void", {"ptr", "ptr", "i64", "i32", "ptr", "ptr", "ptr"}},
                {"rp_type_parameter", "void", {"ptr", "ptr", "i64", "i32"}},
                {"rp_create", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_method_begin", "void", {"ptr", "ptr", "i64", "i64", "ptr", "i32", "i32", "i32"}},
                {"rp_method_argument", "void", {"ptr", "ptr", "i64", "i32", "i32"}},
                {"rp_meta", "void", {"ptr", "i32", "i32"}},
                {"rp_member_cell", "void", {"ptr"}},
                {"rp_bind_member", "void", {"ptr", "ptr"}},
                {"rp_method_call", "void", {"ptr", "i32"}},
                {"rp_enum_type", "ptr", {"ptr", "i64"}},
                {"rp_enum_member", "void", {"ptr", "ptr", "i64", "i64"}},
                {"rp_enum", "void", {"ptr", "ptr", "i64"}},
                {"rp_cpp", "void", {"ptr", "ptr", "i64", "ptr", "i64", "ptr", "i64", "i32", "i32"}},
                {"rp_check_struct", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_check_enum", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_library", "ptr", {"ptr", "i64"}},
                {"rp_library_begin", "void", {"ptr"}},
                {"rp_library_argument", "void", {"ptr"}},
                {"rp_library_call", "void", {"ptr", "i32", "i32"}},
                {"rp_integer", "void", {"ptr", "i64"}},
                {"rp_double", "void", {"ptr", "double"}},
                {"rp_boolean", "void", {"ptr", "i32"}},
                {"rp_null", "void", {"ptr"}},
                {"rp_none", "void", {"ptr"}},
                {"rp_string", "void", {"ptr", "ptr", "i64"}},
                {"rp_variable", "void", {"ptr", "ptr"}},
                {"rp_variable_copy", "void", {"ptr", "ptr"}},
                {"rp_index", "void", {"ptr", "i64", "ptr", "i32", "i32"}},
                {"rp_integer_cell", "ptr", {"ptr", "i32"}},
                {"rp_load", "void", {"ptr"}},
                {"rp_print", "void", {"ptr", "i32", "i32"}},
                {"rp_negate", "void", {"ptr", "i32", "i32"}},
                {"rp_arithmetic", "void", {"ptr", "i32", "ptr", "i32", "i32"}},
                {"rp_compare", "i32", {"ptr", "i32", "ptr", "i32", "i32"}},
                {"rp_truth", "i32", {"ptr", "i32", "i32"}},
                {"rp_range_bound", "i64", {"ptr", "i32", "i32"}},
                {"rp_call_begin", "void", {}},
                {"rp_view_input", "void", {"ptr", "ptr", "i64"}},
                {"rp_input", "void", {"ptr", "ptr", "i64"}},
                {"rp_output", "void", {"ptr", "ptr", "i64"}},
                {"rp_enter", "void", {"ptr", "i32", "i32", "i32"}},
                {"rp_leave", "void", {"ptr", "i32"}},
                {"rp_begin_locals", "i32", {"ptr"}},
                {"rp_end_locals", "void", {}},
                {"rp_restore_locals", "void", {}},
                {"rp_begin_loop", "void", {}},
                {"rp_add_fresh", "void", {"ptr"}},
                {"rp_next_turn", "void", {}},
                {"rp_end_loop", "void", {}},
                {"rp_append_slots", "void", {"ptr", "ptr"}},
                {"rp_append_swapped", "void", {"ptr", "ptr"}},
                {"rp_tuple", "void", {"ptr"}},
                {"rp_append_value", "void", {"ptr", "ptr"}},
                {"rp_set", "void", {"ptr"}},
                {"rp_set_add", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_arrow_begin", "void", {"ptr", "ptr", "i64", "i32", "i32"}},
                {"rp_arrow_end", "void", {"ptr", "ptr", "i32"}},
                {"rp_flow_clear", "void", {"ptr"}},
                {"rp_flow_alone", "void", {"ptr", "i32", "i32", "i32"}},
                {"rp_flow_assign", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_flow_take", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_access", "void", {"ptr", "ptr"}},
                {"rp_item", "void", {"ptr", "i32", "i32"}},
                {"rp_link", "void", {"ptr", "i32"}},
                {"rp_cell", "void", {"ptr"}},
                {"rp_array", "void", {"ptr", "i64"}},
                {"rp_object_begin", "void", {}},
                {"rp_object_key", "void", {"ptr", "i64", "i32", "i32", "i32", "i32"}},
                {"rp_object_value", "void", {}},
                {"rp_object_end", "void", {"ptr"}},
                {"rp_write_integer", "void", {"ptr", "i64"}},
                {"rp_reset", "void", {"ptr", "i32"}},
                {"rp_assign_path", "void", {"ptr", "ptr", "i32"}},
                {"rp_is_fresh", "i32", {"ptr"}},
                {"rp_assign", "void", {"ptr", "ptr", "i32", "i32"}},
                {"rp_bind", "void", {"ptr", "ptr"}},
                {"rp_unbind", "void", {"ptr"}},
                {"rp_bind_cell", "void", {"ptr"}},
            };
            return table;
        }

        // 调用次序与 Interpreter 相同，两处须一起修改。求值函数把结果放入临时值 out
        class CodeGenerator {
          public:
            std::string generate(const Program& program, const Sources& sources) {
                const auto& [filename, source] = sources[0];
                std::string file = constant(filename);
                std::string text = constant(source);
                prepare([&] {
                    for (size_t i = 1; i < sources.size(); ++i) {
                        call("rp_source", {constant(sources[i].name), size(sources[i].name), constant(sources[i].text), size(sources[i].text)});
                    }
                });
                std::string functions = generateDefinitions(program);
                functions += "\n" + generateFunction("@rp_main", program, "  call void @rp_prepare()\n");
                // 只生成用到的标准库函数，其中又会用到别的
                for (size_t i = 0; i < library.size(); ++i) {
                    functions += library[i].function ? generateFunction(*library[i].function) : generateStruct(*library[i].structure);
                }
                functions += "\ndefine internal void @rp_prepare() uwtable {\n" + preparation + "  ret void\n}\n";
                std::string status = call("rp_run", {"@rp_main", file, text, size(source)});
                emit("ret i32 " + status);

                std::string result = "; 由 rpc 生成，须与运行时库 rpruntime 链接\n\n" + globals + "\n";
                for (const Signature& signature : signatures()) {
                    if (!used.count(signature.name)) continue;
                    result += std::string("declare ") + signature.result + " @" + signature.name + "(";
                    for (size_t i = 0; i < signature.parameters.size(); ++i) {
                        if (i > 0) result += ", ";
                        result += signature.parameters[i];
                    }
                    result += ")\n";
                }
                for (const char* name : {"sadd", "ssub", "smul"}) {
                    if (!used.count(name)) continue;
                    result += std::string("declare {i64, i1} @llvm.") + name + ".with.overflow.i64(i64, i64)\n";
                }
                result += functions;
                result += "\ndefine i32 @main() uwtable {\n" + code + "}\n";
                return result;
            }

            // 生成中用到的 extern "cpp" 块（可能重复），原文相同的是同一个
            const std::vector<std::shared_ptr<const CppBlock>>& blocks() const { return cppBlocks; }

          private:
            std::string globals;
            std::string preparation;  // 建立路径和函数的作用域
            std::string entry;     // 当前函数的开头，建立临时值、取出路径
            std::string code;
            std::string block = "start";  // 当前的基本块
            int registers = 0;
            int labels = 0;
            int statements = 0;  // 有专有变量的 while、if 的个数
            std::set<std::string> used;
            std::map<std::string, std::string> constants;  // 内容相同的只写一次
            std::map<std::string, std::string> globalPaths;  // 存放路径的全局变量
            std::map<std::string, std::string> paths;        // 当前函数中取出的路径
            std::map<const Function*, std::string> names;
            struct Definition {
                const Function* function;
                const StructDef* structure;
            };
            std::vector<Definition> library;  // 用到的标准库的函数和结构体
            std::set<const void*> requested;
            std::map<const EnumType*, std::string> enumNames;
            std::vector<std::shared_ptr<const CppBlock>> cppBlocks;  // 生成中用到的 extern "cpp" 块，编入程序时一并编译，见 Backend.h
            std::vector<std::string> freeOperands;
            bool inlining = true;  // 正在生成回退的部分时为假，避免层层重复

            std::string generateFunction(const Function& function) {
                const std::string name = functionName(function);
                prepareScope(scopeName(function), function.statics, &function);
                std::string text = "\n; " + function.name + "\n" + generateFunction(name, function.body);
                text += generateDefinitions(function.body);
                if (function.init.empty()) return text;
                text += "\n" + generateFunction(name + ".init", function.init);
                return text + "\n" + generateFunction(name + ".declare", [&] { declare(function); });
            }

            // 各个定义，包括函数内的定义。语句块中不能有定义，因此不必查看
            std::string generateDefinitions(const Program& program) {
                std::string functions;
                for (const Stmt& stmt : program) {
                    if (auto* definition = std::get_if<FunctionStmt>(&stmt.node)) functions += generateFunction(*definition->function);
                    if (auto* definition = std::get_if<StructStmt>(&stmt.node)) functions += generateStruct(*definition->structure);
                }
                return functions;
            }

            // 标准库的结构体用到时才生成，基结构体须在前面
            void request(const StructDef& structure) {
                if (!structure.library || requested.count(&structure)) return;
                if (structure.base) request(*structure.base);
                requested.insert(&structure);
                library.push_back({nullptr, &structure});
            }

            std::string generateStruct(const StructDef& structure) {
                const std::string global = typeName(structure);
                globals += global + " = internal global ptr null\n";
                prepare([&] {
                    const std::string base = structure.base ? define("load ptr, ptr " + typeName(*structure.base)) : "null";
                    const std::string type = call("rp_type", {constant(structure.name), size(structure.name), base});
                    emit("store ptr " + type + ", ptr " + global);
                    for (const StructDef::Field& field : structure.fields) {
                        call("rp_type_field", {type, constant(field.name), size(field.name), field.isPublic ? "1" : "0"});
                    }
                });
                std::string functions;
                for (const auto& nested : structure.structs) functions += generateStruct(*nested);
                const bool initialized = !structure.init.body.empty();
                if (initialized) functions += generateFunction(structure.init);
                for (const auto& method : structure.methods) functions += generateFunction(*method);

                prepare([&] {
                    const std::string type = define("load ptr, ptr " + global);
                    if (initialized) {
                        const std::string scope = define("load ptr, ptr " + scopeName(structure.init));
                        call("rp_type_init", {type, scope, functionName(structure.init)});
                    }
                    for (const auto& method : structure.methods) {
                        const std::string scope = define("load ptr, ptr " + scopeName(*method));
                        call("rp_type_method", {type, constant(method->name), size(method->name), method->isPublic ? "1" : "0", scope,
                                                functionName(*method), method->init.empty() ? "null" : functionName(*method) + ".declare"});
                        for (const Function::Parameter& parameter : method->parameters) {
                            call("rp_type_parameter", {type, constant(parameter.name), size(parameter.name), parameter.output ? "1" : "0"});
                        }
                    }
                });
                return functions;
            }

            // 在 rp_prepare 中生成，不影响正在生成的函数
            void prepare(const std::function<void()>& generate) {
                std::string body = std::move(code);
                code.clear();
                generate();
                preparation += code;
                code = std::move(body);
            }

            // 程序开始时由 create 得到的指针，存放在全局变量中，返回当前函数中取出的寄存器
            std::string prepared(const std::string& global, const std::function<std::string()>& create) {
                if (used.insert(global).second) {
                    globals += global + " = internal global ptr null\n";
                    prepare([&] { emit("store ptr " + create() + ", ptr " + global); });
                }
                return define("load ptr, ptr " + global);
            }

            std::string enumeration(const EnumType& type) {
                std::string& name = enumNames[&type];
                if (name.empty()) {
                    name = "@.enum.";
                    name += std::to_string(enumNames.size() - 1);
                }
                return prepared(name, [&] {
                    const std::string created = call("rp_enum_type", {constant(type.name), size(type.name)});
                    for (const EnumType::Member& member : type.members) {
                        call("rp_enum_member", {created, constant(member.name), size(member.name), number(member.value)});
                    }
                    return created;
                });
            }

            std::string typeName(const StructDef& structure) { return "@.type." + functionName(structure.init).substr(1); }

            std::string generateFunction(const std::string& name, const Program& body, const std::string& prologue = "") {
                return generateFunction(name, [&] { run(body); }, prologue);
            }

            // 错误以异常的形式穿过生成的函数，因此需要 uwtable
            std::string generateFunction(const std::string& name, const std::function<void()>& body, const std::string& prologue = "") {
                entry = prologue;
                code.clear();
                block = "start";
                paths.clear();
                freeOperands.clear();
                body();
                emit("ret void");
                std::string text = "define internal void " + name + "() uwtable {\nentry:\n";
                text += entry + "  br label %start\nstart:\n" + code + "}\n";
                code.clear();
                return text;
            }

            // 首次声明或调用时执行函数中的 global 语句
            void declare(const Function& function) {
                const std::string scope = define("load ptr, ptr " + scopeName(function));
                const std::string first = newLabel("first");
                const std::string end = newLabel("end");
                branch(define("icmp ne i32 " + call("rp_scope_start", {scope}) + ", 0"), first, end);
                startBlock(first);
                Temporary ignored(*this);
                call("rp_call_begin", {});
                call("rp_enter", {scope, "0", line(function.location), column(function.location)});
                emit("call void " + functionName(function) + ".init()");
                call("rp_leave", {ignored, "0"});
                jump(end);
                startBlock(end);
            }

            std::string scopeName(const Function& function) { return "@.scope." + functionName(function).substr(1); }

            void prepareScope(const std::string& global, const std::set<std::string>& statics, const Function* function = nullptr) {
                globals += global + " = internal global ptr null\n";
                prepare([&] {
                    const std::string scope = call("rp_scope", {});
                    emit("store ptr " + scope + ", ptr " + global);
                    for (const std::string& name : statics) call("rp_scope_static", {scope, constant(name), size(name)});
                    if (!function) return;
                    if (function->library) call("rp_scope_library", {scope});
                    for (const std::string& name : function->outer) call("rp_scope_outer", {scope, constant(name), size(name)});
                    for (const std::string& name : function->members) call("rp_scope_member", {scope, constant(name), size(name)});
                    for (const auto& [name, owner] : function->captured) {
                        call("rp_scope_capture", {scope, constant(name), size(name), define("load ptr, ptr " + scopeName(*owner))});
                    }
                    if (function->owner) call("rp_scope_type", {scope, define("load ptr, ptr " + typeName(*function->owner))});
                });
            }

            std::string functionName(const Function& function) {
                std::string& name = names[&function];
                if (name.empty()) {
                    name = "@f";
                    name += std::to_string(names.size() - 1);
                }
                return name;
            }

            // 一个临时值，离开作用域后可再次使用。每次调用函数各有一份，因此可以递归
            class Temporary {
              public:
                explicit Temporary(CodeGenerator& owner) : owner(owner) {
                    if (owner.freeOperands.empty()) {
                        name = owner.newRegister();
                        owner.used.insert("rp_operand");
                        owner.entry += "  " + name + " = call ptr @rp_operand()\n";
                    } else {
                        name = std::move(owner.freeOperands.back());
                        owner.freeOperands.pop_back();
                    }
                }
                Temporary(const Temporary&) = delete;
                ~Temporary() { owner.freeOperands.push_back(std::move(name)); }

                operator const std::string&() const { return name; }

              private:
                CodeGenerator& owner;
                std::string name;
            };

            // ---- 输出 ----

            std::string newRegister() {
                std::string name = "%v";
                return name += std::to_string(registers++);
            }

            void emit(const std::string& instruction) {
                code += "  ";
                code += instruction;
                code += '\n';
            }

            std::string define(const std::string& instruction) {
                std::string name = newRegister();
                emit(name + " = " + instruction);
                return name;
            }

            std::string newLabel(const char* prefix) { return prefix + std::to_string(labels++); }

            void startBlock(const std::string& label) {
                code += label;
                code += ":\n";
                block = label;
            }

            void jump(const std::string& label) { emit("br label %" + label); }

            void branch(const std::string& condition, const std::string& yes, const std::string& no) {
                emit("br i1 " + condition + ", label %" + yes + ", label %" + no);
            }

            // 按签名补上参数类型；没有返回值时结果为空
            std::string call(const std::string& name, const std::vector<std::string>& arguments) {
                for (const Signature& signature : signatures()) {
                    if (name != signature.name) continue;
                    if (arguments.size() != signature.parameters.size()) break;
                    used.insert(name);
                    std::string text = std::string("call ") + signature.result + " @" + name + "(";
                    for (size_t i = 0; i < arguments.size(); ++i) {
                        if (i > 0) text += ", ";
                        text += signature.parameters[i];
                        text += ' ';
                        text += arguments[i];
                    }
                    text += ')';
                    if (std::string(signature.result) != "void") return define(text);
                    emit(text);
                    return "";
                }
                throw std::logic_error("运行时函数的参数不符: " + name);
            }

            static std::string number(long long value) { return std::to_string(value); }
            static std::string size(const std::string& text) { return std::to_string(text.size()); }
            // 行号的高位是文件的次序，与 RuntimeApi 的 at 对应
            static std::string line(Location location) { return std::to_string(location.line + (location.file << 20)); }
            static std::string column(Location location) { return std::to_string(location.column); }

            std::string global(const std::string& definition) {
                auto [it, inserted] = constants.emplace(definition, "");
                if (inserted) {
                    it->second = "@.c";
                    it->second += std::to_string(constants.size() - 1);
                    globals += it->second + " = private unnamed_addr constant " + definition + "\n";
                }
                return it->second;
            }

            // 以零字节结尾的字符串
            std::string constant(const std::string& text) {
                std::string definition = "[";
                definition += std::to_string(text.size() + 1);
                definition += " x i8] c\"";
                for (char c : text) {
                    if (c >= ' ' && c < 127 && c != '"' && c != '\\') {
                        definition += c;
                    } else {
                        const char* digits = "0123456789ABCDEF";
                        auto byte = static_cast<unsigned char>(c);
                        definition += '\\';
                        definition += digits[byte >> 4];
                        definition += digits[byte & 15];
                    }
                }
                return global(definition + "\\00\"");
            }

            // 路径在程序开始时建立一次。需要求值的下标先留空
            std::string pathOf(const Path& path) {
                std::string key = number(path.location.line) + ":" + number(path.location.column) + ":" + path.name;
                for (const Segment& segment : path.segments) {
                    key += '\n';
                    key += number(segment.kind) + (segment.index ? "*" : ":") + segment.text;
                }
                auto [it, inserted] = paths.emplace(key, "");
                if (!inserted) return it->second;

                std::string& global = globalPaths[key];
                if (global.empty()) {
                    global = "@.p";
                    global += std::to_string(globalPaths.size() - 1);
                    globals += global + " = internal global ptr null\n";
                    std::string body = std::move(code);
                    code.clear();
                    std::string created =
                        call("rp_path", {constant(path.name), size(path.name), line(path.location), column(path.location)});
                    for (const Segment& segment : path.segments) {
                        call("rp_segment", {created, number(segment.kind), constant(segment.text), size(segment.text)});
                    }
                    emit("store ptr " + created + ", ptr " + global);
                    preparation += code;
                    code = std::move(body);
                }
                it->second = newRegister();
                entry += "  " + it->second + " = load ptr, ptr " + global + "\n";
                return it->second;
            }

            // ---- 语句 ----

            void run(const Program& program) {
                for (const Stmt& stmt : program) {
                    std::visit([this](const auto& node) { execute(node); }, stmt.node);
                }
            }

            void execute(const PrintStmt& stmt) {
                Temporary value(*this);
                reference(*stmt.value, value);
                call("rp_print", {value, line(stmt.value->location), column(stmt.value->location)});
            }

            void execute(const AssignStmt& stmt) {
                Temporary target(*this);
                const std::string toValue = stmt.toValue ? "1" : "0";
                if (!stmt.value) {
                    resolve(stmt.target, target);
                    call("rp_reset", {target, toValue});
                    return;
                }
                Temporary value(*this);
                if (auto* path = std::get_if<Path>(&stmt.value->node)) {
                    resolve(*path, value);
                    resolve(stmt.target, target);
                    call("rp_assign_path", {target, value, toValue});
                    return;
                }
                std::string done;
                if (inlining && isInteger(*stmt.value) && stmt.target.segments.empty()) {
                    done = newLabel("done");
                    const std::string slow = newLabel("slow");
                    const std::string result = integer(*stmt.value, slow);
                    emit("store i64 " + result + ", ptr " + integerCell(stmt.target, true, slow));
                    jump(done);
                    startBlock(slow);
                    inlining = false;
                }
                std::string fresh = "0";
                if (stmt.target.segments.empty()) fresh = call("rp_is_fresh", {pathOf(stmt.target)});
                evaluate(*stmt.value, value);
                resolve(stmt.target, target);
                call("rp_assign", {target, value, toValue, fresh});
                if (!done.empty()) {
                    inlining = true;
                    jump(done);
                    startBlock(done);
                }
            }

            void execute(const BindStmt& stmt) {
                Temporary target(*this);
                resolve(stmt.target, target);
                if (!stmt.source) {
                    call("rp_unbind", {target});
                    return;
                }
                if (auto* path = std::get_if<Path>(&stmt.source->node)) {
                    Temporary source(*this);
                    resolve(*path, source);
                    call("rp_bind", {target, source});
                    return;
                }
                if (isMember(*stmt.source)) {
                    Temporary source(*this);
                    evaluate(*stmt.source, source);
                    call("rp_bind_member", {target, source});
                    return;
                }
                call("rp_link", {target, "0"});
                item(*stmt.source, true);
                call("rp_bind_cell", {target});
            }

            void execute(const ExprStmt& stmt) {
                Temporary ignored(*this);
                const Expr& expr = *stmt.value;
                if (auto* flow = std::get_if<FlowExpr>(&expr.node)) {
                    evaluateFlow(*flow, ignored, false);
                } else if (std::holds_alternative<PairExpr>(expr.node)) {
                    slotsOf(expr, ignored);
                } else if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
                    evaluateArrow(*chain, ignored, false);
                } else {
                    evaluate(expr, ignored);
                }
            }

            // 函数体已单独生成
            void execute(const FunctionStmt& stmt) {
                if (!stmt.function->init.empty()) emit("call void " + functionName(*stmt.function) + ".declare()");
            }

            void execute(const StructStmt& stmt) { declare(*stmt.structure); }

            void declare(const StructDef& structure) {
                for (const auto& nested : structure.structs) declare(*nested);
                for (const auto& method : structure.methods) {
                    if (!method->init.empty()) emit("call void " + functionName(*method) + ".declare()");
                }
            }

            void execute(const EnumStmt&) {}

            void execute(const WhileStmt& loop) {
                bool localized = initialize(loop.header);
                if (!loop.fresh.empty()) call("rp_begin_loop", {});
                for (const Path& path : loop.fresh) call("rp_add_fresh", {pathOf(path)});
                if (const ExprPtr& condition = loop.header.condition) {
                    const std::string head = newLabel("while");
                    const std::string body = newLabel("body");
                    const std::string end = newLabel("end");
                    jump(head);
                    startBlock(head);
                    branch(test(*condition), body, end);
                    startBlock(body);
                    run(loop.body);
                    if (!loop.fresh.empty()) call("rp_next_turn", {});
                    jump(head);
                    startBlock(end);
                } else {
                    runRange(loop);
                }
                if (!loop.fresh.empty()) call("rp_end_loop", {});
                if (localized) call("rp_restore_locals", {});
            }

            void execute(const IfStmt& stmt) {
                int localized = 0;
                auto restore = [&] {
                    for (int i = 0; i < localized; ++i) call("rp_restore_locals", {});
                };
                const std::string end = newLabel("end");
                for (const IfStmt::Branch& candidate : stmt.branches) {
                    localized += initialize(candidate.header);
                    if (!candidate.header.condition) {
                        run(candidate.body);
                        break;  // 不带条件的 else 在最后
                    }
                    const std::string body = newLabel("then");
                    const std::string next = newLabel("else");
                    branch(test(*candidate.header.condition), body, next);
                    startBlock(body);
                    run(candidate.body);
                    restore();
                    jump(end);
                    startBlock(next);
                }
                restore();
                jump(end);
                startBlock(end);
            }

            bool initialize(const Header& header) {
                if (header.init.empty() && header.statics.empty()) return false;
                std::string scope = "null";
                if (!header.statics.empty()) {
                    std::string global = "@.scope.s";
                    global += std::to_string(statements++);
                    prepareScope(global, header.statics);
                    scope = define("load ptr, ptr " + global);
                }
                const std::string started = call("rp_begin_locals", {scope});
                for (size_t i = 0; i < header.init.size(); ++i) {
                    auto generate = [&] { std::visit([this](const auto& node) { execute(node); }, header.init[i].node); };
                    if (!header.once[i]) {
                        generate();
                        continue;
                    }
                    const std::string first = newLabel("first");
                    const std::string next = newLabel("next");
                    branch(define("icmp ne i32 " + started + ", 0"), first, next);
                    startBlock(first);
                    generate();
                    jump(next);
                    startBlock(next);
                }
                call("rp_end_locals", {});
                return true;
            }

            // 循环计数保存在寄存器中。有多段时另有一层循环，依次取出各段的起点和终点，使循环体只生成一次
            void runRange(const WhileStmt& loop) {
                const Range& range = loop.header.range;
                std::vector<std::string> bounds;
                for (const ExprPtr& bound : range.bounds) {
                    Temporary value(*this);
                    evaluate(*bound, value);
                    bounds.push_back(call("rp_range_bound", {value, line(bound->location), column(bound->location)}));
                }
                Temporary name(*this);
                if (range.name) resolve(*range.name, name);

                const std::vector<Range::Segment> segments = range.segments();
                const std::string count = std::to_string(segments.size());
                const std::string end = newLabel("end");
                std::string from = bounds[segments[0].from];
                std::string stop = bounds[segments[0].to];
                std::string froms, stops, nextSegment, following;
                const std::string segmentHead = newLabel("segment");
                if (segments.size() > 1) {
                    froms = newRegister();
                    stops = newRegister();
                    entry += "  " + froms + " = alloca [" + count + " x i64]\n  " + stops + " = alloca [" + count + " x i64]\n";
                    auto element = [&](const std::string& array, const std::string& index) {
                        return define("getelementptr [" + count + " x i64], ptr " + array + ", i64 0, i64 " + index);
                    };
                    for (size_t i = 0; i < segments.size(); ++i) {
                        std::string index = std::to_string(i);
                        emit("store i64 " + bounds[segments[i].from] + ", ptr " + element(froms, index));
                        emit("store i64 " + bounds[segments[i].to] + ", ptr " + element(stops, index));
                    }
                    const std::string segmentBody = newLabel("range");
                    const std::string before = block;
                    following = newRegister();
                    nextSegment = newLabel("next");
                    jump(segmentHead);
                    startBlock(segmentHead);
                    std::string segment = define("phi i64 [0, %" + before + "], [" + following + ", %" + nextSegment + "]");
                    branch(define("icmp ult i64 " + segment + ", " + count), segmentBody, end);
                    startBlock(segmentBody);
                    from = define("load i64, ptr " + element(froms, segment));
                    stop = define("load i64, ptr " + element(stops, segment));
                    // 供 nextSegment 使用
                    following += " = add i64 " + segment + ", 1";
                }

                const std::string head = newLabel("for");
                const std::string body = newLabel("body");
                const std::string latch = newLabel("latch");
                const std::string before = block;
                const std::string next = newRegister();
                std::string step = define("select i1 " + define("icmp slt i64 " + from + ", " + stop) + ", i64 1, i64 -1");
                jump(head);
                startBlock(head);
                std::string i = define("phi i64 [" + from + ", %" + before + "], [" + next + ", %" + latch + "]");
                branch(define("icmp ne i64 " + i + ", " + stop), body, segments.size() > 1 ? nextSegment : end);
                startBlock(body);
                if (range.name) call("rp_write_integer", {name, i});
                run(loop.body);
                if (!loop.fresh.empty()) call("rp_next_turn", {});
                jump(latch);
                startBlock(latch);
                emit(next + " = add i64 " + i + ", " + step);
                jump(head);
                if (segments.size() > 1) {
                    startBlock(nextSegment);
                    emit(following);
                    jump(segmentHead);
                }
                startBlock(end);
            }

            // ---- 内联的整数运算 ----
            // 只由整数变量和字面量组成的运算直接用 IR 计算。变量不是整数、溢出或除数为0时转到 slow，
            // 由运行时重新计算并报告错误；这些运算没有副作用，可以重来

            static bool isInteger(const Expr& expr) {
                if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) return std::holds_alternative<long long>(literal->value.data);
                if (auto* path = std::get_if<Path>(&expr.node)) return path->segments.empty();
                if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
                    if (operation->op == BinaryOp::Div || operation->op == BinaryOp::Pow) return false;
                    return isInteger(*operation->lhs) && isInteger(*operation->rhs);
                }
                auto* compare = std::get_if<CompareExpr>(&expr.node);
                return compare && std::all_of(compare->operands.begin(), compare->operands.end(), [](const ExprPtr& operand) { return isInteger(*operand); });
            }

            static bool isOperation(const Expr& expr) {
                return std::holds_alternative<BinaryExpr>(expr.node) || std::holds_alternative<CompareExpr>(expr.node);
            }

            // 条件 failed 成立时转到 slow
            void guard(const std::string& failed, const std::string& slow) {
                const std::string next = newLabel("fast");
                branch(failed, slow, next);
                startBlock(next);
            }

            std::string integerCell(const Path& path, bool writable, const std::string& slow) {
                std::string cell = call("rp_integer_cell", {pathOf(path), writable ? "1" : "0"});
                guard(define("icmp eq ptr " + cell + ", null"), slow);
                return cell;
            }

            std::string checked(const std::string& operation, const std::string& lhs, const std::string& rhs, const std::string& slow) {
                used.insert(operation);
                std::string pair = define("call {i64, i1} @llvm." + operation + ".with.overflow.i64(i64 " + lhs + ", i64 " + rhs + ")");
                guard(define("extractvalue {i64, i1} " + pair + ", 1"), slow);
                return define("extractvalue {i64, i1} " + pair + ", 0");
            }

            std::string compareIntegers(BinaryOp op, const std::string& lhs, const std::string& rhs) {
                const char* predicate = op == BinaryOp::Equal       ? "eq"
                                        : op == BinaryOp::NotEqual  ? "ne"
                                        : op == BinaryOp::Less      ? "slt"
                                        : op == BinaryOp::LessEqual ? "sle"
                                        : op == BinaryOp::Greater   ? "sgt"
                                                                    : "sge";
                return define(std::string("icmp ") + predicate + " i64 " + lhs + ", " + rhs);
            }

            // 比较的结果，为 i1
            std::string integerTest(const Expr& expr, const std::string& slow) {
                if (auto* compare = std::get_if<CompareExpr>(&expr.node)) {
                    std::string lhs = integer(*compare->operands[0], slow);
                    std::string result;
                    for (size_t i = 0; i < compare->ops.size(); ++i) {
                        std::string rhs = integer(*compare->operands[i + 1], slow);
                        std::string current = compareIntegers(compare->ops[i], lhs, rhs);
                        result = i == 0 ? current : define("and i1 " + result + ", " + current);
                        lhs = rhs;
                    }
                    return result;
                }
                auto* operation = std::get_if<BinaryExpr>(&expr.node);
                if (operation && isComparison(operation->op)) {
                    std::string lhs = integer(*operation->lhs, slow);
                    return compareIntegers(operation->op, lhs, integer(*operation->rhs, slow));
                }
                return define("icmp ne i64 " + integer(expr, slow) + ", 0");
            }

            std::string integer(const Expr& expr, const std::string& slow) {
                if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) return number(std::get<long long>(literal->value.data));
                if (auto* path = std::get_if<Path>(&expr.node)) return define("load i64, ptr " + integerCell(*path, false, slow));
                auto* operation = std::get_if<BinaryExpr>(&expr.node);
                if (!operation || isComparison(operation->op)) return define("zext i1 " + integerTest(expr, slow) + " to i64");
                std::string lhs = integer(*operation->lhs, slow);
                std::string rhs = integer(*operation->rhs, slow);
                if (operation->op == BinaryOp::Add) return checked("sadd", lhs, rhs, slow);
                if (operation->op == BinaryOp::Sub) return checked("ssub", lhs, rhs, slow);
                if (operation->op == BinaryOp::Mul) return checked("smul", lhs, rhs, slow);
                // 除数为 0 会出错，为 -1 可能溢出
                guard(define("icmp ult i64 " + define("add i64 " + rhs + ", 1") + ", 2"), slow);
                return define((operation->op == BinaryOp::IntDiv ? "sdiv i64 " : "srem i64 ") + lhs + ", " + rhs);
            }

            // 整数变量的 a↑、a↑b、a↓、a↓b
            static bool isIntegerStep(const ArrowStep& step) {
                if (step.base || step.ops.size() != 1 || (step.ops[0] != 1 && step.ops[0] != arrow::down)) return false;
                return step.target.segments.empty() && (!step.amount || isInteger(*step.amount));
            }

            // ---- 表达式 ----

            static bool isComparison(BinaryOp op) { return op >= BinaryOp::Equal; }

            static std::string opcode(BinaryOp op) { return number(static_cast<int>(op)); }

            // 条件，结果为 i1
            std::string test(const Expr& expr) {
                if (!inlining || !isInteger(expr)) return testValue(expr);
                const std::string slow = newLabel("slow");
                const std::string done = newLabel("done");
                const std::string fastResult = integerTest(expr, slow);
                const std::string fastBlock = block;
                jump(done);
                startBlock(slow);
                inlining = false;
                const std::string slowResult = testValue(expr);
                inlining = true;
                const std::string slowBlock = block;
                jump(done);
                startBlock(done);
                return define("phi i1 [" + fastResult + ", %" + fastBlock + "], [" + slowResult + ", %" + slowBlock + "]");
            }

            std::string testValue(const Expr& expr) {
                if (auto* compare = std::get_if<CompareExpr>(&expr.node)) return evaluateCompare(*compare);
                Temporary value(*this);
                auto* operation = std::get_if<BinaryExpr>(&expr.node);
                if (operation && isComparison(operation->op)) {
                    Temporary rhs(*this);
                    operands(*operation, value, rhs);
                    return isTrue(call("rp_compare", {value, opcode(operation->op), rhs, line(expr.location), column(expr.location)}));
                }
                evaluate(expr, value);
                return isTrue(call("rp_truth", {value, line(expr.location), column(expr.location)}));
            }

            std::string isTrue(const std::string& value) { return define("icmp ne i32 " + value + ", 0"); }

            void operands(const BinaryExpr& operation, const std::string& lhs, const std::string& rhs) {
                if (operation.canViewLeft()) {
                    reference(*operation.lhs, lhs);
                } else {
                    evaluate(*operation.lhs, lhs);
                }
                reference(*operation.rhs, rhs);
            }

            // 已不成立时仍求值，使其中的箭头总会执行
            std::string evaluateCompare(const CompareExpr& compare) {
                Temporary lhs(*this);
                evaluate(*compare.operands[0], lhs);
                std::string result;
                for (size_t i = 0; i < compare.ops.size(); ++i) {
                    const Expr& operand = *compare.operands[i + 1];
                    Temporary rhs(*this);
                    evaluate(operand, rhs);
                    std::string current = isTrue(
                        call("rp_compare", {lhs, opcode(compare.ops[i]), rhs, line(operand.location), column(operand.location)}));
                    result = i == 0 ? current : define("and i1 " + result + ", " + current);
                }
                return result;
            }

            void evaluate(const Expr& expr, const std::string& out) {
                if (inlining && isOperation(expr) && isInteger(expr)) {
                    const std::string slow = newLabel("slow");
                    const std::string done = newLabel("done");
                    call("rp_integer", {out, integer(expr, slow)});
                    jump(done);
                    startBlock(slow);
                    inlining = false;
                    evaluate(expr, out);
                    inlining = true;
                    jump(done);
                    startBlock(done);
                    return;
                }
                const std::string row = line(expr.location);
                const std::string col = column(expr.location);
                if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
                    evaluateLiteral(literal->value, out);
                } else if (std::holds_alternative<Path>(expr.node)) {
                    reference(expr, out);
                    call("rp_load", {out});
                } else if (std::holds_alternative<PairExpr>(expr.node)) {
                    slotsOf(expr, out);
                    call("rp_load", {out});
                } else if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
                    evaluate(*negate->operand, out);
                    call("rp_negate", {out, row, col});
                } else if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
                    Temporary rhs(*this);
                    operands(*operation, out, rhs);
                    call("rp_arithmetic", {out, opcode(operation->op), rhs, row, col});
                } else if (auto* compare = std::get_if<CompareExpr>(&expr.node)) {
                    call("rp_integer", {out, define("zext i1 " + evaluateCompare(*compare) + " to i64")});
                } else if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
                    evaluateArrow(*chain, out, true);
                } else if (auto* flow = std::get_if<FlowExpr>(&expr.node)) {
                    evaluateFlow(*flow, out, true);
                } else if (auto* set = std::get_if<SetExpr>(&expr.node)) {
                    call("rp_set", {out});
                    for (const ExprPtr& element : set->items) {
                        Temporary value(*this);
                        evaluate(*element, value);
                        call("rp_set_add", {out, value, line(element->location), column(element->location)});
                    }
                } else if (auto* tuple = std::get_if<TupleExpr>(&expr.node)) {
                    call("rp_tuple", {out});
                    for (const ExprPtr& element : tuple->items) {
                        Temporary value(*this);
                        evaluate(*element, value);
                        call("rp_append_value", {out, value});
                    }
                } else if (auto* access = std::get_if<AccessExpr>(&expr.node)) {
                    evaluate(*access->base, out);
                    Temporary path(*this);
                    resolve(access->path, path);
                    call("rp_access", {out, path});
                } else if (auto* call = std::get_if<CallExpr>(&expr.node)) {
                    evaluateCall(*call->call, out);
                } else if (auto* meta = std::get_if<MetaExpr>(&expr.node)) {
                    reference(*meta->value, out);
                    this->call("rp_meta", {out, line(expr.location), column(expr.location)});
                } else if (auto* typed = std::get_if<TypedExpr>(&expr.node)) {
                    evaluate(*typed->value, out);
                    const std::string type = typed->structure ? define("load ptr, ptr " + typeName(*typed->structure))
                                                              : enumeration(*typed->enumeration);
                    this->call(typed->structure ? "rp_check_struct" : "rp_check_enum",
                               {out, type, line(expr.location), column(expr.location)});
                } else if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
                    evaluateArray(*array, out, false);
                } else {
                    evaluateObject(std::get<ObjectExpr>(expr.node), out, false);
                }
            }

            void evaluateLiteral(const Value& value, const std::string& out) {
                if (auto* integer = std::get_if<long long>(&value.data)) {
                    call("rp_integer", {out, number(*integer)});
                } else if (auto* real = std::get_if<double>(&value.data)) {
                    // 十六进制的位模式，不损失精度
                    auto bits = std::bit_cast<std::uint64_t>(*real);
                    std::string text = "0x";
                    for (int shift = 60; shift >= 0; shift -= 4) text += "0123456789ABCDEF"[bits >> shift & 15];
                    call("rp_double", {out, text});
                } else if (auto* item = std::get_if<Enum>(&value.data)) {
                    call("rp_enum", {out, enumeration(*item->type), std::to_string(item->index)});
                } else if (const Native* native = value.native()) {
                    const CppBlock& block = *native->block;
                    cppBlocks.push_back(native->block);
                    call("rp_cpp", {out, constant(block.source), size(block.source), constant(block.flags), size(block.flags), constant(block.directory), size(block.directory),
                                    line(block.location), column(block.location)});
                } else if (auto* boolean = std::get_if<bool>(&value.data)) {
                    call("rp_boolean", {out, *boolean ? "1" : "0"});
                } else if (auto* text = std::get_if<std::string>(&value.data)) {
                    call("rp_string", {out, constant(*text), size(*text)});
                } else {
                    call(value.isNone() ? "rp_none" : "rp_null", {out});
                }
            }

            void reference(const Expr& expr, const std::string& out) {
                if (auto* path = std::get_if<Path>(&expr.node)) {
                    resolve(*path, out);
                } else {
                    evaluate(expr, out);
                }
            }

            void resolve(const Path& path, const std::string& out) {
                const std::string source = pathOf(path);
                if (!path.hasComputedIndex()) {
                    call("rp_variable", {out, source});
                    return;
                }
                call("rp_variable_copy", {out, source});
                for (size_t i = 0; i < path.segments.size(); ++i) {
                    const auto& index = path.segments[i].index;
                    if (!index) continue;
                    Temporary value(*this);
                    reference(*index, value);
                    call("rp_index", {out, std::to_string(i), value, line(index->location), column(index->location)});
                }
            }

            // 变量、元组或配对的各项。临时值在使用后总是空的，可直接加入
            void slotsOf(const Expr& expr, const std::string& out) {
                auto append = [&](const Expr& operand, const char* function) {
                    Temporary value(*this);
                    slotsOf(operand, value);
                    call(function, {out, value});
                };
                if (auto* pair = std::get_if<PairExpr>(&expr.node)) {
                    call("rp_integer", {out, "0"});
                    append(*pair->first, "rp_append_slots");
                    for (const PairExpr::Step& step : pair->steps) {
                        append(*step.operand, step.swap ? "rp_append_swapped" : "rp_append_slots");
                    }
                } else if (auto* tuple = std::get_if<TupleExpr>(&expr.node)) {
                    call("rp_integer", {out, "0"});
                    for (const ExprPtr& element : tuple->items) append(*element, "rp_append_slots");
                } else {
                    reference(expr, out);
                }
            }

            void evaluateArrow(const ArrowExpr& chain, const std::string& out, bool needResult) {
                const bool multiple = needResult && chain.steps.size() > 1;
                if (multiple) call("rp_tuple", {out});
                for (const ArrowStep& step : chain.steps) {
                    Temporary operand(*this);
                    Temporary value(*this);
                    const std::string& result = multiple ? value : out;
                    std::string done;
                    if (inlining && isIntegerStep(step)) {
                        done = newLabel("done");
                        const std::string slow = newLabel("slow");
                        const std::string amount = step.amount ? integer(*step.amount, slow) : "1";
                        const std::string cell = integerCell(step.target, true, slow);
                        const std::string sum =
                            checked(step.ops[0] == arrow::down ? "ssub" : "sadd", define("load i64, ptr " + cell), amount, slow);
                        emit("store i64 " + sum + ", ptr " + cell);
                        if (needResult) call("rp_integer", {result, sum});
                        jump(done);
                        startBlock(slow);
                        inlining = false;
                    }
                    if (!step.base) {
                        resolve(step.target, operand);
                    } else if (std::holds_alternative<PairExpr>(step.base->node)) {
                        slotsOf(*step.base, operand);
                    } else {
                        evaluate(*step.base, operand);
                    }
                    std::string ops = "[";
                    ops += std::to_string(step.ops.size());
                    ops += " x i32] [";
                    for (size_t i = 0; i < step.ops.size(); ++i) {
                        if (i > 0) ops += ", ";
                        ops += "i32 ";
                        ops += number(step.ops[i]);
                    }
                    ops += "]";
                    call("rp_arrow_begin", {operand, global(ops), std::to_string(step.ops.size()), line(step.location), column(step.location)});
                    if (step.amount) slotsOf(*step.amount, operand);
                    call("rp_arrow_end", {result, step.amount ? static_cast<const std::string&>(operand) : "null", needResult ? "1" : "0"});
                    if (!done.empty()) {
                        inlining = true;
                        jump(done);
                        startBlock(done);
                    }
                    if (multiple) call("rp_append_value", {out, value});
                }
            }

            void evaluateFlow(const FlowExpr& flow, const std::string& out, bool needResult) {
                if (flow.startsWithTargets()) {
                    slotsOf(*flow.first, out);
                } else {
                    reference(*flow.first, out);
                }
                if (flow.clear) call("rp_flow_clear", {out});
                for (const FlowStep& step : flow.steps) {
                    if (!step.operand) {
                        if (step.location.line > 0) {
                            call("rp_flow_alone", {out, step.kind == FlowStep::Nothing ? "1" : "0", line(step.location), column(step.location)});
                        }
                        continue;
                    }
                    Temporary operand(*this);
                    const std::string row = line(step.operand->location);
                    const std::string col = column(step.operand->location);
                    if (step.kind == FlowStep::Assign) {
                        slotsOf(*step.operand, operand);
                        call("rp_flow_assign", {out, operand, row, col});
                    } else {
                        reference(*step.operand, operand);
                        call("rp_flow_take", {out, operand, row, col});
                    }
                }
                if (needResult) call("rp_load", {out});
            }

            void evaluateMethod(const Call& target, const std::string& out) {
                const std::string needResult = target.statement ? "0" : "1";
                {
                    Temporary base(*this);
                    if (target.base) reference(*target.base, base);
                    const std::string fixed = target.fixed ? define("load ptr, ptr " + typeName(*target.fixed)) : "null";
                    call("rp_method_begin", {target.base ? static_cast<const std::string&>(base) : "null", constant(target.name), size(target.name),
                                             target.names.empty() ? std::to_string(target.args.size()) : "-1", fixed, needResult, line(target.location), column(target.location)});
                }
                for (size_t i = 0; i < target.args.size(); ++i) {
                    const Expr& argument = *target.args[i];
                    const std::string name = target.names.empty() ? "" : target.names[i];
                    Temporary value(*this);
                    reference(argument, value);
                    call("rp_method_argument", {value, constant(name), size(name), line(argument.location), column(argument.location)});
                }
                call("rp_method_call", {out, needResult});
            }

            void evaluateCall(const Call& target, const std::string& out) {
                if (target.method) return evaluateMethod(target, out);
                if (target.structure) {
                    request(*target.structure);
                    const std::string type = define("load ptr, ptr " + typeName(*target.structure));
                    call("rp_create", {out, type, line(target.location), column(target.location)});
                    return;
                }
                if (target.library) {
                    const std::string name = target.library->name;
                    call("rp_library_begin", {prepared("@.library." + name, [&] { return call("rp_library", {constant(name), size(name)}); })});
                    for (const ExprPtr& argument : target.args) {
                        Temporary value(*this);
                        reference(*argument, value);
                        call("rp_library_argument", {value});
                    }
                    call("rp_library_call", {out, line(target.location), column(target.location)});
                    return;
                }
                const Function* function = target.function;
                if (function->library && !function->nested && requested.insert(function).second) library.push_back({function, nullptr});
                if (!target.function->init.empty()) emit("call void " + functionName(*target.function) + ".declare()");
                call("rp_call_begin", {});
                size_t next = 0;
                for (const Function::Parameter& parameter : target.function->parameters) {
                    const std::string name = constant(parameter.name);
                    if (parameter.output && target.omitsOutputs()) {
                        call("rp_output", {"null", name, size(parameter.name)});
                        continue;
                    }
                    Temporary value(*this);
                    const Expr& argument = *target.args[next++];
                    if (parameter.output || parameter.viewed) {
                        reference(argument, value);
                    } else {
                        evaluate(argument, value);
                    }
                    call(parameter.output ? "rp_output" : parameter.viewed ? "rp_view_input" : "rp_input", {value, name, size(parameter.name)});
                }
                const std::string scope = define("load ptr, ptr " + scopeName(*target.function));
                call("rp_enter", {scope, target.function->owner ? "1" : "0", line(target.location), column(target.location)});
                emit("call void " + functionName(*target.function) + "()");
                call("rp_leave", {out, target.statement ? "0" : "1"});
            }

            void evaluateArray(const ArrayExpr& array, const std::string& out, bool linking) {
                for (const ExprPtr& element : array.items) item(*element, linking);
                call("rp_array", {out, std::to_string(array.items.size())});
            }

            void evaluateObject(const ObjectExpr& object, const std::string& out, bool linking) {
                call("rp_object_begin", {});
                for (const ObjectExpr::Entry& member : object.entries) {
                    call("rp_object_key", {constant(member.key), size(member.key), member.quoted ? "1" : "0",
                                           member.bound ? "1" : "0", line(member.location), column(member.location)});
                    item(*member.value, linking);
                    call("rp_object_value", {});
                }
                call("rp_object_end", {out});
            }

            // 数组元素或对象的值，结果放入运行时的 cells
            void item(const Expr& expr, bool linking) {
                if (auto* binding = std::get_if<BindExpr>(&expr.node)) return item(*binding->source, true);
                Temporary value(*this);
                if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
                    evaluateArray(*array, value, linking);
                    call("rp_cell", {value});
                } else if (auto* object = std::get_if<ObjectExpr>(&expr.node)) {
                    evaluateObject(*object, value, linking);
                    call("rp_cell", {value});
                } else if (linking && isMember(expr)) {
                    evaluate(expr, value);
                    call("rp_member_cell", {value});
                } else {
                    reference(expr, value);
                    if (linking && std::holds_alternative<Path>(expr.node)) {
                        call("rp_link", {value, "1"});
                    } else {
                        call("rp_item", {value, line(expr.location), column(expr.location)});
                    }
                }
            }
        };

    }  // namespace

    std::string generateIR(const Program& program, const Sources& sources, std::vector<std::shared_ptr<const CppBlock>>* blocks) {
        CodeGenerator generator;
        std::string result = generator.generate(program, sources);
        if (blocks) {
            std::set<std::string> seen;
            for (const auto& block : generator.blocks()) {
                if (seen.insert(block->source).second) blocks->push_back(block);
            }
        }
        return result;
    }

}  // namespace rp
