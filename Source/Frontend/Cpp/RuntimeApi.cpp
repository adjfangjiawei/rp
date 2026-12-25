// 供编译出的 LLVM IR 调用的 C 接口，与 CodeGenerator.cpp 中的 signatures 一一对应。
// 临时值 Operand 在程序或函数开始时分配，函数返回时释放，IR 只传递指针；每个函数取走参数中的值，另有说明的除外。
// 错误仍以 C++ 异常抛出，穿过生成的函数，由 rp_run 报告
#include <dlfcn.h>

#include <array>
#include <cstdint>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Compiled.h"
#include "Cpp.h"
#include "Library.h"
#include "Runtime.h"

using rp::Location;
using rp::Path;
using rp::Ref;
using rp::Runtime;
using rp::Segment;
using rp::Value;
using Operand = rp::Runtime::Operand;

namespace {

    struct Program {
        Runtime runtime{std::cout};
        rp::Sources sources;
        std::deque<Path> paths;  // 地址不变
        std::deque<Operand> operands;

        // 可以嵌套的求值过程，最内层在末尾。写入活动对象时会执行其他函数，用 deque 使外层的地址不变
        std::deque<Runtime::Arrow> arrows;
        std::deque<Runtime::ObjectBuilder> objects;
        std::vector<Ref> cells;  // 已求值、尚未放入数组或对象的元素
        std::vector<std::vector<Runtime::Argument>> calls;  // 正在求参数的调用
        std::deque<Runtime::Invocation> methods;            // 正在求参数的结构体函数
        std::deque<rp::EnumType> enums;                     // 地址不变
        std::map<std::pair<int, int>, Value> natives;       // extern "cpp"{…}
        struct LibraryCall {
            const rp::LibraryFunction* function;
            std::vector<Value> arguments;
            std::vector<Operand> targets;  // 各参数的路径（原生函数的输出参数要写回）
        };
        std::vector<LibraryCall> libraryCalls;  // 正在求参数的标准库函数
        std::vector<size_t> marks;  // 各层函数开始时 operands 的个数
    };

    std::unique_ptr<Program> program;

    // 行号的高位是文件的次序
    Location at(int line, int column) { return {line & ((1 << 20) - 1), column, line >> 20}; }

    void clear(Operand& operand) {
        operand.path = nullptr;
        operand.storage.reset();
        operand.slots.clear();
        operand.value.data = 0LL;
    }

    void set(Operand& operand, Value value) {
        clear(operand);
        operand.value = std::move(value);
    }

    Operand take(Operand& operand) {
        Operand result = std::move(operand);
        clear(operand);
        return result;
    }

    Value takeView(Operand& operand) {
        Value result = operand.isPath() ? program->runtime.read(operand.ref()) : std::move(operand.value);
        clear(operand);
        return result;
    }

    // 执行编译出的函数，runtime 已进入它
    Value execute(std::uintptr_t code, bool needResult) {
        program->marks.push_back(program->operands.size());
        reinterpret_cast<void (*)()>(code)();
        for (; program->operands.size() > program->marks.back();) program->operands.pop_back();
        program->marks.pop_back();
        return program->runtime.leave(needResult);
    }

    Ref takeCell() {
        Ref cell = std::move(program->cells.back());
        program->cells.pop_back();
        return cell;
    }

}  // namespace

namespace rp {

    int runCompiled(const std::string& path) {
        void* library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        void* main = library ? ::dlsym(library, "entry") : nullptr;
        if (!main) main = library ? ::dlsym(library, "main") : nullptr;  // 兼容旧的 .so
        if (!main) {
            const char* reason = ::dlerror();
            throw std::runtime_error("不能执行 " + path + "：" + (reason ? reason : "原因不明"));
        }
        // 用 rp 写的编译器自己也是 rp 程序，先放在一边
        std::unique_ptr<::Program> outer = std::move(::program);
        Runtime* const current = Runtime::current;
        const int status = reinterpret_cast<int (*)()>(main)();
        ::program = std::move(outer);
        Runtime::current = current;
        return status;
    }

}  // namespace rp

extern "C" {

// 执行 main 函数，返回进程的退出码
int rp_run(void (*main)(), const char* filename, const char* source, long long size) {
    int status = 0;
    program = std::make_unique<Program>();
    program->sources.push_back({filename, {source, static_cast<size_t>(size)}});
    program->runtime.invoke = [](Runtime::Invocation& invocation, bool needResult) {
        if (!invocation.method) return program->runtime.reflect(invocation);
        const Runtime::Method& method = *invocation.method;
        if (method.declare) reinterpret_cast<void (*)()>(method.declare)();
        program->runtime.enterMethod(invocation);
        return execute(method.code, needResult);
    };
    program->runtime.mark = []() -> std::function<void()> {
        const std::array<size_t, 8> sizes{program->operands.size(), program->arrows.size(), program->objects.size(), program->cells.size(),
                                          program->calls.size(), program->methods.size(), program->libraryCalls.size(), program->marks.size()};
        return [sizes] {
            const auto shrink = [](auto& stack, size_t size) {
                while (stack.size() > size) stack.pop_back();
            };
            shrink(program->operands, sizes[0]);
            shrink(program->arrows, sizes[1]);
            shrink(program->objects, sizes[2]);
            shrink(program->cells, sizes[3]);
            shrink(program->calls, sizes[4]);
            shrink(program->methods, sizes[5]);
            shrink(program->libraryCalls, sizes[6]);
            shrink(program->marks, sizes[7]);
        };
    };
    try {
        main();
        std::cout.flush();
    } catch (const rp::Error& error) {
        std::cout.flush();
        const rp::Error located(program->runtime.locate(error.location), error.what());
        rp::report(std::cerr, program->sources, located);
        status = 1;
    }
    program.reset();
    return status;
}

// 模块的源码，报告错误时使用
void rp_source(const char* name, long long nameSize, const char* text, long long size) {
    program->sources.push_back({{name, static_cast<size_t>(nameSize)}, {text, static_cast<size_t>(size)}});
}

// 临时值在函数开始时建立，路径在程序开始时建立
Operand* rp_operand() { return &program->operands.emplace_back(); }

Path* rp_path(const char* name, long long size, int line, int column, int stars, int unsafe, int unique, int weak) {
    Path& path = program->paths.emplace_back(Path{{name, static_cast<size_t>(size)}, {}, at(line, column)});
    path.stars = stars;
    path.unsafe = unsafe != 0;
    path.unique = unique != 0;
    path.weak = weak != 0;
    return &path;
}

void rp_segment(Path* path, int kind, const char* text, long long size) {
    path->segments.push_back({static_cast<Segment::Kind>(kind), {text, static_cast<size_t>(size)}});
}

// 路径描述表（必须是下面的布局，与生成器输出的 %rp.pathdesc / %rp.segdesc 一致）：
// 程序里成千上万条路径若逐条生成构造代码会让一个函数膨胀到难以编译，
// 改为数据表，程序开始时一次建好，依次存入各自的全局变量槽。
struct RpPathSegmentDesc {
    const char* text;
    long long size;
    int kind;
    int reserved;
};
struct RpPathDesc {
    const char* name;
    long long size;
    int line;
    int column;
    int stars;
    int unsafe;
    int unique;
    int weak;
    const RpPathSegmentDesc* segments;
    long long segmentCount;
};
void rp_init_paths(const RpPathDesc* paths, Path*** slots, long long count) {
    for (long long i = 0; i < count; ++i) {
        const RpPathDesc& desc = paths[i];
        Path* path = rp_path(desc.name, desc.size, desc.line, desc.column, desc.stars, desc.unsafe, desc.unique, desc.weak);
        for (long long j = 0; j < desc.segmentCount; ++j)
            rp_segment(path, desc.segments[j].kind, desc.segments[j].text, desc.segments[j].size);
        *slots[i] = path;
    }
}

// 函数和语句的作用域，也在程序开始时建立
Runtime::Scope* rp_scope() { return program->runtime.newScope(); }
void rp_scope_outer(Runtime::Scope* scope, const char* name, long long size) {
    scope->outer.insert({name, static_cast<size_t>(size)});
}
void rp_scope_static(Runtime::Scope* scope, const char* name, long long size) {
    scope->statics.emplace(std::string(name, static_cast<size_t>(size)), nullptr);
}
void rp_scope_library(Runtime::Scope* scope) { scope->library = true; }
void rp_scope_member(Runtime::Scope* scope, const char* name, long long size) {
    scope->members.insert({name, static_cast<size_t>(size)});
}
void rp_scope_capture(Runtime::Scope* scope, const char* name, long long size, Runtime::Scope* owner) {
    scope->captured.emplace(std::string(name, static_cast<size_t>(size)), owner);
}
void rp_scope_type(Runtime::Scope* scope, const Runtime::Type* type) { scope->type = type; }
int rp_scope_start(Runtime::Scope* scope) { return scope->start(); }

// 操作数
void rp_integer(Operand* out, long long value) { set(*out, {value}); }
void rp_double(Operand* out, double value) { set(*out, {value}); }
void rp_boolean(Operand* out, int value) { set(*out, {value != 0}); }
void rp_null(Operand* out) { set(*out, {nullptr}); }
void rp_none(Operand* out) { set(*out, {rp::None{}}); }
void rp_string(Operand* out, const char* text, long long size) {
    set(*out, {std::string(text, static_cast<size_t>(size))});
}

void rp_variable(Operand* out, const Path* path) {
    clear(*out);
    out->path = path;
}

// 含有 [表达式] 的路径：先复制，再逐个填入求出的下标
void rp_variable_copy(Operand* out, const Path* path) {
    clear(*out);
    out->storage = *path;
    out->storage->cacheOrigin = path->cacheOrigin ? path->cacheOrigin : const_cast<Path*>(path);
}

void rp_index(Operand* variable, long long position, Operand* index, int line, int column) {
    program->runtime.setIndex(variable->storage->segments[static_cast<size_t>(position)], takeView(*index), at(line, column));
}

// 整数变量的地址，不是整数时为空；writable 见 Runtime::integerCell
long long* rp_integer_cell(const Path* path, int writable) { return program->runtime.integerCell(*path, writable != 0); }

void rp_load(Operand* operand) { set(*operand, program->runtime.load(*operand)); }

// 运算
void rp_print(Operand* value, int line, int column) { program->runtime.print(takeView(*value), at(line, column)); }

void rp_new(Operand* out, int line, int column) {
    set(*out, program->runtime.makeNew(std::move(out->value), at(line, column)));
}

void rp_address_path(Operand* out, int line, int column) {
    set(*out, program->runtime.addressOf(out->ref()));
}

void rp_address_value(Operand* out, int line, int column) {
    set(*out, program->runtime.addressOfValue(std::move(out->value), at(line, column)));
}

void rp_address_cast(Operand* out, int line, int column) {
    if (out->isPath()) {
        set(*out, program->runtime.castAddressPath(out->ref()));
    } else {
        set(*out, program->runtime.castAddress(takeView(*out), at(line, column)));
    }
}

void rp_negate(Operand* value, int line, int column) {
    set(*value, program->runtime.negate(takeView(*value), at(line, column)));
}

void rp_arithmetic(Operand* lhs, int op, Operand* rhs, int line, int column) {
    Value left = takeView(*lhs);
    lhs->value = program->runtime.arithmetic(static_cast<rp::BinaryOp>(op), left, takeView(*rhs), at(line, column));
}

// 结果不写入操作数；rhs 移到 lhs，用于连续比较
int rp_compare(Operand* lhs, int op, Operand* rhs, int line, int column) {
    Value left = takeView(*lhs);
    lhs->value = takeView(*rhs);
    return Runtime::truth(program->runtime.arithmetic(static_cast<rp::BinaryOp>(op), left, lhs->value, at(line, column)), at(line, column));
}

int rp_truth(Operand* value, int line, int column) { return Runtime::truth(takeView(*value), at(line, column)); }

// 不清除操作数的读法（takeView 会把操作数清掉）
Value peekView(const Operand& operand) {
    return operand.isPath() ? program->runtime.read(operand.ref()) : operand.value;
}

// switch 的一个 case 是否匹配：case 是比较（布尔）表达式时真值匹配，否则与操作数相等才匹配。不改动两个操作数
int rp_switch_matches(Operand* operand, Operand* candidate, int conditional, int line, int column) {
    Value value = peekView(*candidate);
    if (conditional) {
        return Runtime::truth(value, at(line, column)) ? 1 : 0;
    }
    return program->runtime.switchEqual(peekView(*operand), value, at(line, column)) ? 1 : 0;
}

long long rp_range_bound(Operand* value, int line, int column) {
    return Runtime::rangeBound(takeView(*value), at(line, column));
}

// 函数调用：begin，依次求出参数，enter，调用函数，leave
void rp_call_begin() { program->calls.emplace_back(); }

// 标准库的函数只读取这个参数，不必复制
void rp_view_input(Operand* value, const char* name, long long size) {
    program->calls.back().push_back(Runtime::inputArgument({name, static_cast<size_t>(size)}, takeView(*value)));
}

void rp_input(Operand* value, const char* name, long long size) {
    program->calls.back().push_back(Runtime::inputArgument({name, static_cast<size_t>(size)}, std::move(value->value)));
    clear(*value);
}

// 省略输出参数时 variable 为空
void rp_output(Operand* variable, const char* name, long long size) {
    program->calls.back().push_back(
        program->runtime.outputArgument({name, static_cast<size_t>(size)}, variable ? &variable->ref() : nullptr));
    if (variable) clear(*variable);
}

// member 不为零时，函数定义在结构体的函数中，当前实例不变
void rp_enter(Runtime::Scope* scope, int member, int line, int column) {
    std::vector<Runtime::Argument> arguments = std::move(program->calls.back());
    program->calls.pop_back();
    program->runtime.enter(scope, std::move(arguments), at(line, column), member ? program->runtime.self() : nullptr);
    program->marks.push_back(program->operands.size());
}

void rp_leave(Operand* out, int needResult) {
    for (; program->operands.size() > program->marks.back();) program->operands.pop_back();
    program->marks.pop_back();
    set(*out, program->runtime.leave(needResult != 0));
}

// 结构体，也在程序开始时建立。rp_type_parameter 属于最近加入的函数
Runtime::Type* rp_type(const char* name, long long size, const Runtime::Type* base) {
    return program->runtime.newType({name, static_cast<size_t>(size)}, base);
}
void rp_type_field(Runtime::Type* type, const char* name, long long size, int isPublic) {
    Runtime::addField(type, {name, static_cast<size_t>(size)}, isPublic != 0);
}
void rp_type_init(Runtime::Type* type, Runtime::Scope* scope, void (*code)()) {
    type->scope = scope;
    type->code = reinterpret_cast<std::uintptr_t>(code);
}
void rp_type_method(Runtime::Type* type, const char* name, long long size, int isPublic, Runtime::Scope* scope, void (*code)(), void (*declare)()) {
    type->methods.push_back({{name, static_cast<size_t>(size)}, isPublic != 0, scope, reinterpret_cast<std::uintptr_t>(code),
                             reinterpret_cast<std::uintptr_t>(declare), {}});
}
void rp_type_parameter(Runtime::Type* type, const char* name, long long size, int output) {
    type->methods.back().parameters.push_back({{name, static_cast<size_t>(size)}, output != 0});
}

void rp_create(Operand* out, const Runtime::Type* type, int line, int column) {
    std::shared_ptr<rp::Struct> instance = Runtime::create(type);
    for (const Runtime::Type* part : Runtime::initializers(type)) {
        program->runtime.enter(part->scope, {}, at(line, column), instance);
        execute(part->code, false);
    }
    set(*out, {std::move(instance)});
}

// 结构体的函数：begin，依次求出参数，call。base 为空表示当前实例
void rp_method_begin(Operand* base, const char* name, long long size, long long count, const Runtime::Type* fixed, int needResult, int line, int column) {
    program->methods.push_back(program->runtime.beginMethod(base, {name, static_cast<size_t>(size)}, static_cast<size_t>(count), fixed,
                                                            needResult != 0, at(line, column)));
    if (base) clear(*base);
    const Runtime::Method* method = program->methods.back().method;
    if (const std::uintptr_t declare = method ? method->declare : 0) reinterpret_cast<void (*)()>(declare)();
}

void rp_method_argument(Operand* value, const char* name, long long size, int line, int column) {
    program->runtime.addArgument(program->methods.back(), *value, at(line, column), {name, static_cast<size_t>(size)});
    clear(*value);
}

void rp_method_call(Operand* out, int needResult) {
    Runtime::Invocation invocation = std::move(program->methods.back());
    program->methods.pop_back();
    if (!invocation.method) return set(*out, program->runtime.reflect(invocation));
    program->runtime.enterMethod(invocation);
    set(*out, execute(invocation.method->code, needResult != 0));
}

void rp_meta(Operand* value, int line, int column) {
    Value result = program->runtime.meta(*value, at(line, column));
    clear(*value);
    set(*value, std::move(result));
}

// extern "cpp"{…}，与所在的位置对应
void rp_cpp(Operand* out, const char* text, long long size, const char* flags, long long flagsSize, const char* directory, long long directorySize, int line, int column) {
    Value& value = program->natives[{line, column}];
    if (!value.native()) {
        value = rp::Native::create(rp::parseCpp({text, static_cast<size_t>(size)}, {flags, static_cast<size_t>(flagsSize)}, {directory, static_cast<size_t>(directorySize)}, at(line, column)));
    }
    set(*out, value);
}

// 枚举
rp::EnumType* rp_enum_type(const char* name, long long size) {
    return &program->enums.emplace_back(rp::EnumType{{name, static_cast<size_t>(size)}, {}});
}
void rp_enum_member(rp::EnumType* type, const char* name, long long size, long long value) {
    type->members.push_back({{name, static_cast<size_t>(size)}, value});
}
void rp_enum(Operand* out, const rp::EnumType* type, long long index) { set(*out, {rp::Enum{type, static_cast<size_t>(index)}}); }

void rp_check_struct(const Operand* value, const Runtime::Type* type, int line, int column) {
    Runtime::checkType(value->value, type, at(line, column));
}
void rp_check_enum(const Operand* value, const rp::EnumType* type, int line, int column) {
    Runtime::checkType(value->value, type, at(line, column));
}

// 标准库中不用 rp 写成的函数：begin，依次求出参数，call
const rp::LibraryFunction* rp_library(const char* name, long long size) { return rp::findLibrary({name, static_cast<size_t>(size)}); }
void rp_library_begin(const rp::LibraryFunction* function) { program->libraryCalls.push_back({function, {}, {}}); }
void rp_library_argument(Operand* value) {
    auto& call = program->libraryCalls.back();
    call.targets.push_back(*value);
    call.arguments.push_back(program->runtime.view(*value));
    clear(*value);
}
void rp_library_call(Operand* out, int line, int column) {
    auto call = std::move(program->libraryCalls.back());
    program->libraryCalls.pop_back();
    std::vector<bool> writable;
    for (const Operand& target : call.targets) writable.push_back(target.isPath());
    rp::Runtime::shareNativeArguments(call.arguments, call.targets);
    std::vector<rp::Native::Update> updates;
    Value result = rp::callEntry(call.function->entry, nullptr, "", call.arguments, writable, false, &updates, at(line, column));
    for (rp::Native::Update& update : updates) {
        const Path& target = call.targets[update.index].ref();
        program->runtime.writeNative(target, std::move(update.value));
    }
    set(*out, std::move(result));
}

// 初始化中的局部变量
int rp_begin_locals(Runtime::Scope* scope) { return program->runtime.beginLocals(scope); }
void rp_end_locals() { program->runtime.endLocals(); }
void rp_restore_locals() { program->runtime.restoreLocals(); }

// 循环体中的变量
void rp_begin_loop() { program->runtime.beginLoop(); }
void rp_add_fresh(const Path* path) { program->runtime.addFresh(*path); }
void rp_next_turn() { program->runtime.nextTurn(); }
void rp_end_loop() { program->runtime.endLoop(); }

// 元组、集合与配对
void rp_append_slots(Operand* out, Operand* operand) { program->runtime.appendSlots(out->slots, take(*operand)); }
void rp_append_swapped(Operand* out, Operand* operand) { program->runtime.appendSwapped(out->slots, take(*operand)); }
void rp_tuple(Operand* out) { set(*out, {std::make_shared<rp::Tuple>()}); }
void rp_append_value(Operand* tuple, Operand* value) { Runtime::appendValue(tuple->value, takeView(*value)); }
void rp_set(Operand* out) { set(*out, {std::make_shared<rp::Set>()}); }
void rp_set_add(Operand* set, Operand* value, int line, int column) {
    program->runtime.insert(set->value, takeView(*value), at(line, column));
}

// 箭头串：在 begin 与 end 之间求右侧的值，没有右侧时 amount 为空
void rp_arrow_begin(Operand* left, const int* ops, long long count, int line, int column) {
    program->arrows.push_back(program->runtime.beginArrow(take(*left), ops, static_cast<size_t>(count), at(line, column)));
}

void rp_arrow_end(Operand* out, Operand* amount, int needResult) {
    Value result = program->runtime.finishArrow(program->arrows.back(), amount, needResult != 0);
    program->arrows.pop_back();
    if (amount) clear(*amount);
    set(*out, std::move(result));
}

// 单独的 → ←，state 保留
void rp_flow_clear(Operand* state) { program->runtime.flowClear(*state); }
// 没有右侧的 a→、a←
void rp_flow_alone(Operand* state, int right, int line, int column) { program->runtime.flowAlone(*state, right != 0, at(line, column)); }
void rp_flow_assign(Operand* state, Operand* target, int line, int column) {
    program->runtime.flowAssign(*state, take(*target), at(line, column));
}
void rp_flow_take(Operand* state, Operand* source, int line, int column) {
    program->runtime.flowTake(*state, take(*source), at(line, column));
}

void rp_access(Operand* base, Operand* path) {
    Value value = program->runtime.access(std::move(base->value), path->ref());
    clear(*path);
    set(*base, std::move(value));
}

// JSON：每个元素先放入 cells，再组成数组或对象
void rp_item(Operand* operand, int line, int column) {
    program->cells.push_back(program->runtime.itemOf(*operand, at(line, column)));
    clear(*operand);
}

void rp_link(Operand* variable, int json) { program->cells.push_back(program->runtime.link(variable->ref(), json != 0)); }  // variable 保留

void rp_member_cell(Operand* value) {
    program->cells.push_back(program->runtime.memberCell(std::move(value->value), true));
    clear(*value);
}

void rp_bind_member(Operand* target, Operand* value) {
    program->runtime.bindMember(target->ref(), std::move(value->value));
    clear(*value);
    clear(*target);
}

void rp_cell(Operand* value) {
    program->cells.push_back(rp::makeCell(std::move(value->value)));
    clear(*value);
}

void rp_array(Operand* out, long long count) {
    auto array = std::make_shared<rp::Array>();
    auto begin = program->cells.end() - static_cast<std::ptrdiff_t>(count);
    array->items.assign(begin, program->cells.end());
    program->cells.erase(begin, program->cells.end());
    set(*out, {std::move(array)});
}

void rp_object_begin() { program->objects.emplace_back(); }

void rp_object_key(const char* name, long long size, int quoted, int bound, int line, int column) {
    program->runtime.objectKey(program->objects.back(), {name, static_cast<size_t>(size)}, quoted != 0, bound != 0, at(line, column));
}

void rp_object_value() { program->runtime.objectValue(program->objects.back(), takeCell()); }

void rp_object_end(Operand* out) {
    set(*out, {std::move(program->objects.back().object)});
    program->objects.pop_back();
}

// 赋值与绑定
void rp_write_integer(Operand* target, long long value) {  // target 保留
    program->runtime.write(target->ref(), {value}, false);
}

void rp_reset(Operand* target, int toValue) {
    program->runtime.reset(target->ref(), toValue != 0);
    clear(*target);
}

void rp_assign_path(Operand* target, Operand* source, int toValue) {
    program->runtime.assignPath(target->ref(), source->ref(), toValue != 0);
    clear(*source);
    clear(*target);
}

int rp_is_fresh(const Path* target) { return program->runtime.isFresh(*target); }

void rp_assign(Operand* target, Operand* value, int toValue, int fresh) {
    program->runtime.assign(target->ref(), std::move(value->value), toValue != 0, fresh != 0);
    clear(*value);
    clear(*target);
}

void rp_bind(Operand* left, Operand* right) {
    program->runtime.bind(left->ref(), right->ref());
    clear(*right);
    clear(*left);
}

void rp_declare(Operand* target) {
    program->runtime.declare(target->ref());
    clear(*target);
}

void rp_delete(Operand* target) {
    program->runtime.release(target->ref());
    clear(*target);
}

void rp_unbind(Operand* target) {
    program->runtime.unbind(target->ref());
    clear(*target);
}

// 把 cells 末尾的值写入它前面由 rp_link 取得的单元
void rp_bind_cell(Operand* target) {
    Ref value = takeCell();
    program->runtime.bindCell(target->ref(), takeCell(), value->value);
    clear(*target);
}

}  // extern "C"
