#include <cstdint>
#include <iostream>
#include <unordered_map>

#include "Cpp.h"
#include "Library.h"
#include "Runtime.h"

// C++ 通过这里的函数使用 rp 的值。RpValue 就是 Value

namespace rp {

    namespace {

        Location where;            // 正在执行的 C++ 函数在哪里被调用
        std::string message;       // 返回给 C++ 的文字，在下一次调用之前有效
        bool hasNestedTuple = false;  // 可能有元组放进了数组等，那里要成为数组

        RpValue* wrap(Value* value) { return reinterpret_cast<RpValue*>(value); }
        Value& unwrap(RpValue* value) { return *reinterpret_cast<Value*>(value); }
        const Value& unwrap(const RpValue* value) { return *reinterpret_cast<const Value*>(value); }

        // 执行 body，把错误变成 C++ 得到的文字
        template <class Body>
        const char* guarded(Body body) {
            try {
                body();
                return nullptr;
            } catch (const std::exception& error) {
                message = error.what();
                return message.c_str();
            }
        }

        char kind(const RpValue* handle) {
            static const char kinds[] = {'i', 'd', 'b', 'n', 's', 'a', 'o', 't', 'u', 'e', 'x', 'i', 'f', 'y', 'f', 'c'};
            return kinds[unwrap(handle).data.index()];
        }
        std::int64_t integer(const RpValue* handle) {
            const Value& value = unwrap(handle);
            if (auto* number = std::get_if<long long>(&value.data)) return *number;
            if (auto* flag = std::get_if<bool>(&value.data)) return *flag;
            if (auto* item = std::get_if<Enum>(&value.data)) return item->value();
            return 0;
        }
        double real(const RpValue* handle) {
            auto* number = std::get_if<double>(&unwrap(handle).data);
            return number ? *number : static_cast<double>(integer(handle));
        }
        char* text(const RpValue* handle, size_t* size) {
            const Value& value = unwrap(handle);
            if (Bytes* bytes = value.bytes()) {
                *size = bytes->size();
                return bytes->data();
            }
            auto* content = std::get_if<std::string>(&value.data);
            *size = content ? content->size() : 0;
            return content ? const_cast<char*>(content->data()) : nullptr;
        }
        const char* typeName(const RpValue* handle, bool isExact) {
            const Value& value = unwrap(handle);
            auto* item = std::get_if<Enum>(&value.data);
            if (isExact && value.instance()) return value.instance()->type->name.c_str();
            if (isExact && item && !item->type->name.empty()) return item->type->name.c_str();
            if (isExact && value.foreign()) return (message = value.foreign()->name()).c_str();
            return value.typeName();
        }
        const char* print(const RpValue* handle, size_t* size) {
            if (const char* failure = guarded([&] { message = toText(unwrap(handle), where); })) {
                *size = 0;
                return failure == message.c_str() ? nullptr : failure;
            }
            *size = message.size();
            return message.c_str();
        }

        void setInteger(RpValue* handle, std::int64_t number) { unwrap(handle).data = static_cast<long long>(number); }
        void setReal(RpValue* handle, double number) { unwrap(handle).data = number; }
        void setSimple(RpValue* handle, char kind) {
            Value& value = unwrap(handle);
            switch (kind) {
                case 'n': value = {nullptr}; break;
                case '0': value = {false}; break;
                case '1': value = {true}; break;
                case 'a': value = {std::make_shared<Array>()}; break;
                case 'e': value = {std::make_shared<Set>()}; break;
                case 'o': value = {std::make_shared<Object>()}; break;
                case 't':
                    value = {std::make_shared<Tuple>()};
                    hasNestedTuple = true;
                    break;
                default: value = {None{}};
            }
        }
        const char* setText(RpValue* handle, const char* data, size_t size) {
            if (!isUtf8({data, size})) return "字符串不是 UTF-8 编码的文本，其他内容请用 std::vector<unsigned char>";
            unwrap(handle).data = std::string(data, size);
            return nullptr;
        }
        void setBytes(RpValue* handle, const char* data, size_t size) { unwrap(handle) = {std::make_shared<Bytes>(std::string(data, size))}; }
        void setStorage(RpValue* handle, const RpStorage* storage) { unwrap(handle) = {std::make_shared<Bytes>(*storage)}; }
        void* storageOf(const RpValue* handle) {
            Bytes* bytes = unwrap(handle).bytes();
            return bytes ? bytes->external() : nullptr;
        }
        void setObject(RpValue* handle, const RpObject* object) { unwrap(handle).data = std::make_shared<const Foreign>(*object); }
        const RpObject* objectOf(const RpValue* handle) {
            const Foreign* foreign = unwrap(handle).foreign();
            return foreign ? &foreign->object : nullptr;
        }

        RpValue* create() { return wrap(new Value{None{}}); }
        void destroy(RpValue* handle) { delete &unwrap(handle); }
        const char* assign(RpValue* target, const RpValue* source) {
            return guarded([&] {
                hasNestedTuple = hasNestedTuple || unwrap(source).tuple();
                unwrap(target) = Runtime::current->duplicate(unwrap(source), where);
            });
        }
        void take(RpValue* target, RpValue* source) {
            Value value = std::move(unwrap(source));
            unwrap(source) = {None{}};
            unwrap(target) = std::move(value);
        }
        bool isEqual(const RpValue* left, const RpValue* right) {
            bool result = false;
            guarded([&] { result = equal(unwrap(left), unwrap(right), where); });
            return result;
        }

        // ---- 容器 ----

        // 结构体的第 i 个公有的变量，没有时为空
        const StructType::Field* fieldAt(const Struct& instance, size_t i) {
            for (const StructType::Field& field : instance.type->fields) {
                if (field.isPublic && i-- == 0) return &field;
            }
            return nullptr;
        }
        size_t sizeOf(const RpValue* handle) {
            const Value& value = unwrap(handle);
            if (Array* array = value.array()) return array->items.size();
            if (Object* object = value.object()) return object->members.size();
            if (Tuple* tuple = value.tuple()) return tuple->items.size();
            if (Set* set = value.set()) return set->items.size();
            if (Struct* instance = value.instance()) {
                size_t count = 0;
                while (fieldAt(*instance, count)) ++count;
                return count;
            }
            size_t size = 0;
            text(handle, &size);
            return size;
        }
        std::int64_t firstOf(const RpValue* handle, const std::int64_t* change) {
            const Value& value = unwrap(handle);
            long long none = 0;
            long long& first = value.array() ? value.array()->first : value.bytes() ? value.bytes()->first : none;
            if (change) first = *change;
            return first;
        }
        RpValue* itemOf(const RpValue* handle, size_t i) {
            const Value& value = unwrap(handle);
            if (Array* array = value.array()) return wrap(&array->items[i]->value);
            if (Object* object = value.object()) return wrap(&object->members[i].value->value);
            if (Tuple* tuple = value.tuple()) return wrap(&tuple->items[i]->value);
            if (Set* set = value.set()) return wrap(&set->items[i]);
            return wrap(&value.instance()->fields.at(fieldAt(*value.instance(), i)->name)->value);
        }
        RpValue* keyOf(const RpValue* handle, size_t i) {
            const Value& value = unwrap(handle);
            if (Object* object = value.object()) return wrap(&object->members[i].key->value);
            static Value name;
            const auto* field = value.instance() ? fieldAt(*value.instance(), i) : nullptr;
            name = field ? Value{field->name} : Value{static_cast<long long>(i)};
            return wrap(&name);
        }
        RpValue* findKey(const RpValue* handle, const char* data, size_t size) {
            const Value& value = unwrap(handle);
            const std::string key(data, size);
            if (Object* object = value.object()) {
                Member* member = object->findKey(key);
                return member ? wrap(&member->value->value) : nullptr;
            }
            Struct* instance = value.instance();
            const StructType::Field* field = instance ? instance->type->findField(key) : nullptr;
            return field && field->isPublic ? wrap(&instance->fields.at(key)->value) : nullptr;
        }
        RpValue* memberOf(RpValue* handle, const char* data, size_t size) {
            if (RpValue* found = findKey(handle, data, size)) return found;
            Object* object = unwrap(handle).object();
            if (!object || !isUtf8({data, size})) return nullptr;
            return wrap(&object->add({makeCell({std::string(data, size)}), "", makeCell()}).value->value);
        }
        RpValue* push(RpValue* handle) {
            Value& value = unwrap(handle);
            if (Tuple* tuple = value.tuple()) return wrap(&tuple->items.emplace_back(makeCell())->value);
            if (!value.array()) value = {std::make_shared<Array>()};
            return wrap(&value.array()->items.emplace_back(makeCell())->value);
        }
        const char* insert(RpValue* handle, const RpValue* item) {
            return guarded([&] {
                if (Set* set = unwrap(handle).set()) set->add(Runtime::current->duplicate(unwrap(item), where), where);
            });
        }
        bool erase(RpValue* handle, const char* data, size_t size) {
            Object* object = unwrap(handle).object();
            Member* member = object ? object->findKey({data, size}) : nullptr;
            if (member) object->remove(*member);
            return member;
        }
        const char* splice(RpValue* handle, size_t position, size_t count, const char* data, size_t size) {
            return guarded([&] {
                if (Bytes* bytes = unwrap(handle).bytes()) bytes->splice(position, count, {data, size});
            });
        }

        // ---- rp 的函数与变量 ----

        bool call(const RpValue* handle, const char* method, RpValue* const* arguments, size_t count, RpValue* result, RpFailure* failure) {
            Value function = unwrap(handle);
            const Location location = where;
            const auto fail = [&](const Error& error) {
                message = error.what();
                *failure = {message.data(), message.size(), error.location.line, error.location.column, error.location.file};
                where = location;
                return false;
            };
            std::vector<Value> values;
            for (size_t i = 0; i < count; ++i) values.push_back(unwrap(arguments[i]));
            try {
                if (method) {
                    if (function.instance()) function = {Meta{std::get<std::shared_ptr<Struct>>(function.data), ""}};
                    if (auto* meta = std::get_if<Meta>(&function.data)) meta->method = method;
                    if (function.native()) function = function.native()->member({std::string(method)}, location);
                }
                if (const Foreign* foreign = function.foreign()) {
                    std::vector<Native::Update> updates;
                    unwrap(result) = foreign->call(method ? method : "call", values, std::vector<bool>(count), false, updates, location);
                } else {
                    Runtime::Outcome outcome = Runtime::current->attempt(function, values, Runtime::hasOutput(function), location);
                    if (outcome.failure) {
                        std::cout.flush();
                        return fail(*outcome.failure);
                    }
                    const bool isNone = !Runtime::hasOutput(function);
                    unwrap(result) = isNone ? Value{None{}} : std::move(outcome.value);
                }
            } catch (const Error& error) {
                return fail(error);
            }
            where = location;
            return true;
        }
        RpValue* global(const char* data, size_t size) { return wrap(Runtime::current->global({data, size})); }
        const char* watch(RpValue* handle, const RpValue* function, const RpValue* id) {
            Object* object = unwrap(handle).object();
            auto* meta = std::get_if<Meta>(&unwrap(function).data);
            if (!object || !meta) return object ? "参数应为函数的 meta" : "参数应为对象";
            object->watch = std::make_unique<Watch>(Watch{*meta, unwrap(id)});
            return nullptr;
        }
        bool watched(const RpValue* handle, RpValue* function, RpValue* id) {
            Object* object = unwrap(handle).object();
            if (!object || !object->watch) return false;
            unwrap(function) = {object->watch->function};
            unwrap(id) = object->watch->id;
            return true;
        }

        const RpHost host = {1,          kind,       integer,  real,       text,    typeName,  print,    setInteger, setReal,  setSimple,
                             setText,    setBytes,   setStorage, storageOf, setObject, objectOf, create,   destroy,    assign,   take,
                             isEqual,    sizeOf,     firstOf,  itemOf,     keyOf,   findKey,   memberOf, push,       insert,   erase,
                             splice,     call,       global,   watch,      watched};

        // 数组、对象和集合中的元组成为数组。只看 C++ 可能放入的地方，因此不会循环
        void flatten(Value& value, bool isInside, int depth) {
            if (depth > maxDepth) throw Error(where, "C++ 给出的值嵌套过深");
            if (Tuple* tuple = value.tuple()) {
                if (isInside || tuple->items.size() < 2) {
                    auto array = std::make_shared<Array>();
                    array->items.assign(tuple->items.begin(), tuple->items.end());
                    value = {std::move(array)};
                } else {
                    for (const Ref& item : tuple->items) flatten(item->value, true, depth + 1);
                }
            }
            if (Array* array = value.array()) {
                for (const Ref& item : array->items) flatten(item->value, true, depth + 1);
            } else if (Object* object = value.object()) {
                for (const Member& member : object->members) flatten(member.value->value, true, depth + 1);
            } else if (Set* set = value.set()) {
                Set fresh;
                for (Value& item : set->items) {
                    flatten(item, true, depth + 1);
                    fresh.add(item, where);
                }
                *set = std::move(fresh);
            }
        }

    }  // namespace

    Value callEntry(RpEntry entry, void* self, const std::string& title, std::vector<Value>& arguments, const std::vector<bool>& writable, bool needResult,
                    std::vector<Native::Update>* updates, Location location) {
        constexpr size_t few = 8;
        RpValue* handles[few];
        char flags[few];
        std::vector<RpValue*> manyHandles;
        std::string manyFlags;
        const size_t count = arguments.size();
        RpValue** values = handles;
        char* marks = flags;
        if (count > few) {
            manyHandles.resize(count);
            manyFlags.resize(count);
            values = manyHandles.data();
            marks = manyFlags.data();
        }
        for (size_t i = 0; i < count; ++i) {
            values[i] = wrap(&arguments[i]);
            marks[i] = static_cast<char>(i < writable.size() && writable[i]);
        }

        if (!title.empty()) std::cout.flush();  // 使 C++ 的输出排在后面
        const Location outer = std::exchange(where, location);
        const bool outerNested = std::exchange(hasNestedTuple, false);
        Value result{None{}};
        RpFailure failure{};
        const int status = entry(&host, self, values, marks, count, wrap(&result), &failure);
        where = outer;
        const bool isNested = std::exchange(hasNestedTuple, outerNested);
        if (status > 1) {
            const std::string text(failure.text, failure.size);
            if (status == 4) throw Error(failure.line > 0 ? Location{failure.line, failure.column, failure.file} : location, text);
            const std::string position = failure.column > 0 ? "第 " + std::to_string(failure.column) + " 个参数" : "";
            if (title.empty()) throw Error(location, (failure.column > 0 ? "参数" : "") + text);
            throw Error(location, "C++ 函数 '" + title + "'" + (status == 2 ? ": " : " 抛出异常: ") + (status == 2 ? position : "") + text);
        }
        if (status == 1 && needResult) throw Error(location, "C++ 函数 '" + title + "' 没有返回值，不能作为值");
        if (isNested) flatten(result, false, 0);
        for (size_t i = 0; updates && i < count; ++i) {
            if (!(marks[i] & 2)) continue;
            if (isNested) flatten(arguments[i], false, 0);
            updates->push_back({i, arguments[i]});
        }
        return result;
    }

    const LibraryFunction* findLibrary(const std::string& name) {
        static const auto functions = [] {
            std::unordered_map<std::string, const LibraryFunction*> result;
            for (const LibraryFunction& function : libraryEntries) result.emplace(function.name, &function);
            return result;
        }();
        const auto found = functions.find(name);
        return found == functions.end() ? nullptr : found->second;
    }

}  // namespace rp
