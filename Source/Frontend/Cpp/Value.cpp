#include "Value.h"

#include "Cpp.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <unordered_map>
#include <utility>

namespace rp {

    namespace {

        void writeString(std::string& out, const std::string& text) {
            static const char* hex = "0123456789abcdef";
            out += '"';
            for (char c : text) {
                switch (c) {
                    case '"':
                        out += "\\\"";
                        break;
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        out += "\\r";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    default:
                        if (static_cast<unsigned char>(c) < 0x20) {
                            out += "\\u00";
                            out += hex[c >> 4];
                            out += hex[c & 15];
                        } else {
                            out += c;
                        }
                }
            }
            out += '"';
        }

        void writeDouble(std::string& out, double number) {
            char buffer[32];
            auto end = std::to_chars(buffer, buffer + sizeof(buffer), number).ptr;
            std::string text(buffer, end);
            // 保留小数点，避免 1.0 打印成整数 1
            if (text.find_first_of(".e") == std::string::npos) {
                text += ".0";
            }
            out += text;
        }

        void checkDepth(int depth, Location location) {
            if (depth > maxDepth) throw Error(location, "JSON 嵌套过深");
        }

        struct VisitGuard {
            bool& visiting;

            explicit VisitGuard(bool& visiting) : visiting(visiting) { visiting = true; }
            ~VisitGuard() { visiting = false; }
        };

        void writeJson(std::string& out, const Value& value, int depth, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) {
                out += std::to_string(*integer);
            } else if (auto* number = std::get_if<double>(&value.data)) {
                writeDouble(out, *number);
            } else if (auto* boolean = std::get_if<bool>(&value.data)) {
                out += *boolean ? "true" : "false";
            } else if (auto* text = std::get_if<std::string>(&value.data)) {
                writeString(out, *text);
            } else if (Array* array = value.array()) {
                if (array->visiting) {
                    out += "[...]";
                    return;
                }
                checkDepth(depth + 1, location);
                VisitGuard guard(array->visiting);
                out += '[';
                for (const Ref& item : array->items) {
                    if (&item != &array->items.front()) out += ',';
                    writeJson(out, item->value, depth + 1, location);
                }
                out += ']';
            } else if (Object* object = value.object()) {
                if (object->visiting) {
                    out += "{...}";
                    return;
                }
                checkDepth(depth + 1, location);
                VisitGuard guard(object->visiting);
                out += '{';
                for (const Member& member : object->members) {
                    if (&member != &object->members.front()) out += ',';
                    writeString(out, toText(member.key->value));
                    out += ':';
                    writeJson(out, member.value->value, depth + 1, location);
                }
                out += '}';
            } else if (Struct* instance = value.instance()) {
                // 只写出公有的变量
                out += instance->type->name;
                if (instance->visiting) {
                    out += "{...}";
                    return;
                }
                checkDepth(depth + 1, location);
                VisitGuard guard(instance->visiting);
                out += '{';
                bool first = true;
                for (const StructType::Field& field : instance->type->fields) {
                    if (!field.isPublic) continue;
                    if (!first) out += ',';
                    first = false;
                    out += field.name;
                    out += ':';
                    writeJson(out, instance->fields.at(field.name)->value, depth + 1, location);
                }
                out += '}';
            } else if (Bytes* bytes = value.bytes()) {
                out += "bytes([";
                for (size_t i = 0; i < bytes->size(); ++i) {
                    if (i > 0) out += ',';
                    out += std::to_string(bytes->at(i));
                }
                out += "])";
            } else if (Set* set = value.set()) {
                checkDepth(depth + 1, location);
                out += '{';
                if (set->items.empty()) out += ',';  // {} 是空对象
                for (const Value& item : set->items) {
                    if (&item != &set->items.front()) out += ',';
                    writeJson(out, item, depth + 1, location);
                }
                out += '}';
            } else if (auto* item = std::get_if<Enum>(&value.data)) {
                out += item->text();
            } else if (auto* meta = std::get_if<Meta>(&value.data)) {
                out += meta->text();
            } else if (const Native* native = value.native()) {
                out += native->text();
            } else if (const Foreign* foreign = value.foreign()) {
                out += "cpp{" + foreign->name() + "}";
            } else if (const Pointer* pointer = value.pointer()) {
                if (pointer->bound == 0) {  // getaddress 得到的地址值，打印地址本身
                    out += "P" + std::to_string(reinterpret_cast<std::uintptr_t>(pointer->locked().get())) + ":0";
                    return;
                }
                if (pointer->isRaw) {
                    out += '*' + std::to_string(pointer->raw);
                    return;
                }
                Ref locked = pointer->locked();
                if (!locked || depth > 64) {
                    out += "*none";
                    return;
                }
                out += '*';
                writeJson(out, locked->value, depth + 1, location);
            } else if (Tuple* tuple = value.tuple()) {  // 在结构体中
                out += '@';
                for (const Ref& item : tuple->items) {
                    if (&item != &tuple->items.front()) out += ',';
                    writeJson(out, item->value, depth, location);
                }
                out += '@';
            } else if (value.isNone()) {
                out += "none";
            } else {
                out += "null";
            }
        }

        // 相等的值得到相同的文本，用于判断集合的元素是否重复
        std::string identityOf(const Value& value, int depth, Location location) {
            checkDepth(depth, location);
            auto join = [](char open, std::vector<std::string> parts, char close, bool sorted) {
                if (sorted) std::sort(parts.begin(), parts.end());
                std::string text(1, open);
                for (const std::string& part : parts) {
                    text += part;
                    text += ',';
                }
                text += close;
                return text;
            };
            auto enter = [&](bool visiting) {
                if (visiting) throw Error(location, "集合的元素不能循环引用");
            };
            std::vector<std::string> parts;
            if (auto* item = std::get_if<Enum>(&value.data)) {
                const auto address = reinterpret_cast<std::uintptr_t>(item->type);
                std::string text = "e";
                text += std::to_string(address);
                text += ':';
                return text += std::to_string(item->value());
            }
            if (auto* meta = std::get_if<Meta>(&value.data)) {
                std::string text = "m";
                text += std::to_string(reinterpret_cast<std::uintptr_t>(meta->instance.get()));
                text += ':';
                return text += meta->method;
            }
            if (const Native* native = value.native()) return native->identity() += 'c';
            if (const Foreign* foreign = value.foreign()) return std::to_string(reinterpret_cast<std::uintptr_t>(foreign->object.pointer)) + 'p';
            if (const Pointer* pointer = value.pointer()) {
                if (pointer->isRaw) return "P" + std::to_string(pointer->raw) + ":" + std::to_string(pointer->bound);
                return "P" + std::to_string(reinterpret_cast<std::uintptr_t>(pointer->locked().get())) + ":" + std::to_string(pointer->bound);
            }
            if (Tuple* tuple = value.tuple()) {
                for (const Ref& item : tuple->items) parts.push_back(identityOf(item->value, depth, location));
                return join('@', std::move(parts), '@', false);
            }
            if (auto* number = std::get_if<double>(&value.data)) {
                // 1.0 与 1 相等
                if (*number >= -9e18 && *number <= 9e18 && *number == static_cast<double>(static_cast<long long>(*number))) {
                    return std::to_string(static_cast<long long>(*number));
                }
            } else if (Array* array = value.array()) {
                enter(array->visiting);
                VisitGuard guard(array->visiting);
                for (const Ref& item : array->items) parts.push_back(identityOf(item->value, depth + 1, location));
                return join('[', std::move(parts), ']', false);
            } else if (Struct* instance = value.instance()) {
                enter(instance->visiting);
                VisitGuard guard(instance->visiting);
                for (const StructType::Field& field : instance->type->fields) {
                    parts.push_back(identityOf(instance->fields.at(field.name)->value, depth + 1, location));
                }
                return instance->type->name + join('(', std::move(parts), ')', false);
            } else if (Object* object = value.object()) {
                enter(object->visiting);
                VisitGuard guard(object->visiting);
                for (const Member& member : object->members) {
                    std::string part;
                    writeString(part, toText(member.key->value));
                    part += ':';
                    part += identityOf(member.value->value, depth + 1, location);
                    parts.push_back(std::move(part));
                }
                return join('{', std::move(parts), '}', true);
            } else if (Set* set = value.set()) {
                for (const Value& item : set->items) parts.push_back(identityOf(item, depth + 1, location));
                return join('<', std::move(parts), '>', true);
            }
            std::string text;
            writeJson(text, value, depth, location);
            return text;
        }

        class Comparer {
          public:
            explicit Comparer(Location location) : location(location) {}

            bool equal(const Value& lhs, const Value& rhs) {
                if (lhs.pointer() || rhs.pointer()) {
                    if (lhs.pointer() && rhs.pointer()) {
                        const Pointer *l = lhs.pointer(), *r = rhs.pointer();
                        if (l->isRaw || r->isRaw) return l->isRaw && r->isRaw && l->raw == r->raw && l->bound == r->bound;
                        Ref sameL = l->locked(), sameR = r->locked();
                        if (sameL && sameL == sameR) return true;  // 同一单元的地址值与绑定
                        // 层级对齐（升等）：深的一方沿所指单元逐层向下，直到同层；途中不是指针、为空或步数太多则不相等
                        int steps = 0;
                        Ref holdL, holdR;  // 沿链取单元时持有它们，l/r 指向其中的指针值
                        while (l->bound > r->bound) {
                            holdL = l->locked();
                            if (!holdL || !holdL->value.pointer() || ++steps > 128) return false;
                            l = holdL->value.pointer();
                        }
                        while (r->bound > l->bound) {
                            holdR = r->locked();
                            if (!holdR || !holdR->value.pointer() || ++steps > 128) return false;
                            r = holdR->value.pointer();
                        }
                        return l->locked() == r->locked() && l->bound == r->bound;
                    }
                    const Pointer* pointer = lhs.pointer() ? lhs.pointer() : rhs.pointer();
                    const Value& other = lhs.pointer() ? rhs : lhs;
                    return other.isNone() && pointer->isNull();
                }
                if (lhs.data.index() != rhs.data.index()) {
                    auto* li = std::get_if<long long>(&lhs.data);
                    auto* ri = std::get_if<long long>(&rhs.data);
                    auto* ld = std::get_if<double>(&lhs.data);
                    auto* rd = std::get_if<double>(&rhs.data);
                    return (li && rd && static_cast<double>(*li) == *rd) ||
                           (ld && ri && *ld == static_cast<double>(*ri));
                }
                if (Tuple* tuple = lhs.tuple()) {
                    const std::vector<Ref>& other = rhs.tuple()->items;
                    return std::equal(tuple->items.begin(), tuple->items.end(), other.begin(), other.end(),
                                      [&](const Ref& l, const Ref& r) { return equal(l->value, r->value); });
                }
                if (Set* set = lhs.set()) {
                    return set->items.size() == rhs.set()->items.size() && set->contains(*rhs.set());
                }
                if (Bytes* bytes = lhs.bytes()) return bytes->view() == rhs.bytes()->view();
                if (const Native* native = lhs.native()) return native->identity() == rhs.native()->identity();
                if (const Foreign* foreign = lhs.foreign()) return foreign->object.pointer == rhs.foreign()->object.pointer;
                if (!lhs.isContainer()) return lhs.data == rhs.data;
                if (lhs.data == rhs.data) return true;  // 同一个容器

                // 循环引用：正在比较的一对再次出现时视为相等，由外层的其余部分决定结果
                std::pair<const void*, const void*> current{address(lhs), address(rhs)};
                if (std::find(comparing.begin(), comparing.end(), current) != comparing.end()) return true;
                checkDepth(static_cast<int>(comparing.size()) + 1, location);
                comparing.push_back(current);
                bool result = lhs.array()      ? equalArrays(*lhs.array(), *rhs.array())
                              : lhs.instance() ? equalStructs(*lhs.instance(), *rhs.instance())
                                               : equalObjects(*lhs.object(), *rhs.object());
                comparing.pop_back();
                return result;
            }

          private:
            Location location;
            std::vector<std::pair<const void*, const void*>> comparing;

            static const void* address(const Value& value) {
                if (value.instance()) return value.instance();
                return value.array() ? static_cast<const void*>(value.array()) : value.object();
            }

            bool equalStructs(const Struct& lhs, const Struct& rhs) {
                return lhs.type == rhs.type && std::all_of(lhs.fields.begin(), lhs.fields.end(), [&](const auto& field) {
                           return equal(field.second->value, rhs.fields.at(field.first)->value);
                       });
            }

            bool equalArrays(const Array& lhs, const Array& rhs) {
                return std::equal(lhs.items.begin(), lhs.items.end(), rhs.items.begin(), rhs.items.end(),
                                  [&](const Ref& l, const Ref& r) { return equal(l->value, r->value); });
            }

            bool equalObjects(const Object& lhs, const Object& rhs) {
                if (lhs.members.size() != rhs.members.size()) return false;
                // 匿名键可能有多个，因此逐个配对
                std::unordered_multimap<std::string, const Value*> remaining;
                for (const Member& member : rhs.members) {
                    remaining.emplace(toText(member.key->value), &member.value->value);
                }
                for (const Member& member : lhs.members) {
                    auto [it, end] = remaining.equal_range(toText(member.key->value));
                    while (it != end && !equal(member.value->value, *it->second)) ++it;
                    if (it == end) return false;
                    remaining.erase(it);
                }
                return true;
            }
        };

        class Copier {
          public:
            Copier(CellTracker& tracker, Location location) : tracker(tracker), location(location) {}

            void copyContent(const Ref& target, const Ref& source, int depth) {
                copies.emplace(source.get(), target);
                target->value = copyValue(source->value, depth);
            }

          private:
            CellTracker& tracker;
            Location location;
            std::unordered_map<const Cell*, Ref> copies;  // 只记录可能被多处共用的单元

            Value copyValue(const Value& value, int depth) {
                if (Tuple* tuple = value.tuple()) {
                    auto result = std::make_shared<Tuple>();
                    result->items.reserve(tuple->items.size());
                    for (const Ref& item : tuple->items) result->items.push_back(copyCell(item, depth));
                    return {std::move(result)};
                }
                if (Array* array = value.array()) {
                    checkDepth(depth + 1, location);
                    auto result = std::make_shared<Array>();
                    result->first = array->first;
                    for (const Ref& item : array->items) result->items.push_back(copyCell(item, depth + 1));
                    return {std::move(result)};
                }
                if (value.object() && value.object()->watch) return value;
                if (Object* object = value.object()) {
                    checkDepth(depth + 1, location);
                    auto result = std::make_shared<Object>();
                    result->members.reserve(object->members.size());
                    for (const Member& member : object->members) {
                        Ref key = copyCell(member.key, depth + 1);
                        result->add({std::move(key), member.variable, copyCell(member.value, depth + 1),
                                     member.linked});
                    }
                    return {std::move(result)};
                }
                if (Struct* instance = value.instance()) {
                    checkDepth(depth + 1, location);
                    auto result = std::make_shared<Struct>(instance->type);
                    result->fields.reserve(instance->fields.size());
                    for (const auto& [name, cell] : instance->fields) result->fields.emplace(name, copyCell(cell, depth + 1));
                    return {std::move(result)};
                }
                if (Set* set = value.set()) return {std::make_shared<Set>(*set)};
                if (Bytes* bytes = value.bytes(); bytes && !bytes->isMapped()) {  // 映射同一个文件的总是同一个
                    auto result = std::make_shared<Bytes>(std::string(bytes->view()));
                    result->first = bytes->first;
                    return {std::move(result)};
                }
                if (value.pointer()) return value;  // 指针与C++的shared_ptr相同：复制共享所指单元，不深拷贝
                return value;
            }

            Ref copyCell(const Ref& source, int depth) {
                // 只被引用一次的单元不可能在图里出现第二次（出现第二次就至少有两处引用），免去在记录表里查找；
                // 循环引用的单元可能只被引用一次，但那样的单元是 tracked 的，仍走下面的记录表
                if (source.use_count() == 1 && !source->tracked) {
                    Ref target = makeCell();
                    target->value = copyValue(source->value, depth);
                    return target;
                }
                auto it = copies.find(source.get());
                if (it != copies.end()) {
                    tracker.track(it->second);
                    return it->second;
                }
                Ref target = makeCell();
                copyContent(target, source, depth);
                return target;
            }
        };

        // 逐个释放容器单元而不是递归析构：bind 能构造出任意长的嵌套
        void release(const Ref& cell, std::vector<Ref>& pending) {
            if (cell.use_count() == 1 && cell->value.isContainer()) pending.push_back(cell);
        }

        std::vector<Ref> pendingCells;
        bool releasing = false;

        void releasePending() {
            if (releasing) return;
            releasing = true;
            while (!pendingCells.empty()) {
                Ref cell = std::move(pendingCells.back());
                pendingCells.pop_back();
            }
            releasing = false;
        }

        void removeOwner(Cell& key, Object* owner) {
            key.owners.erase(std::find(key.owners.begin(), key.owners.end(), owner));
        }

    }  // namespace

    Ref makeCell(Value value) {
        Ref cell = std::make_shared<Cell>();
        cell->value = std::move(value);
        return cell;
    }

    Array::~Array() {
        for (const Ref& item : items) release(item, pendingCells);
        items.clear();
        releasePending();
    }

    Object::~Object() {
        for (const Member& member : members) {
            removeOwner(*member.key, this);
            release(member.value, pendingCells);
        }
        members.clear();
        releasePending();
    }

    Struct::~Struct() {
        for (const auto& field : fields) release(field.second, pendingCells);
        fields.clear();
        releasePending();
    }

    const StructType::Field* StructType::findField(const std::string& name) const {
        if (fieldIndexSize != fields.size()) {
            fieldIndex.clear();
            for (const Field& field : fields) fieldIndex.emplace(field.name, &field);
            fieldIndexSize = fields.size();
        }
        auto it = fieldIndex.find(name);
        return it == fieldIndex.end() ? nullptr : it->second;
    }

    Member& Object::add(Member member) {
        member.key->owners.push_back(this);
        variables += !member.variable.empty();
        if (index) index->emplace(toText(member.key->value), members.size());
        members.push_back(std::move(member));
        return members.back();
    }

    void Object::replace(Member& old, Member member) {
        removeOwner(*old.key, this);
        member.key->owners.push_back(this);
        variables += !member.variable.empty();
        variables -= !old.variable.empty();
        forget();
        old = std::move(member);
    }

    void Object::remove(Member& member) {
        removeOwner(*member.key, this);
        variables -= !member.variable.empty();
        if (&member == &members.back() && index && !toText(member.key->value).empty()) {
            index->erase(toText(member.key->value));
        } else {
            forget();
        }
        members.erase(members.begin() + (&member - members.data()));
    }

    bool Set::add(Value value, Location location) {
        if (!identities.insert(identityOf(value, 0, location)).second) return false;
        items.push_back(std::move(value));
        return true;
    }

    bool Set::remove(const Value& value, Location location) {
        if (identities.erase(identityOf(value, 0, location)) == 0) return false;
        items.erase(std::find_if(items.begin(), items.end(), [&](const Value& item) { return equal(item, value, location); }));
        return true;
    }

    void Set::removeLast(Location location) {
        if (items.empty()) return;
        identities.erase(identityOf(items.back(), 0, location));
        items.pop_back();
    }

    bool Set::has(const Value& value, Location location) const { return identities.count(identityOf(value, 0, location)) > 0; }

    bool Set::contains(const Set& other) const {
        return std::all_of(other.identities.begin(), other.identities.end(),
                           [&](const std::string& identity) { return identities.count(identity) > 0; });
    }

    CellTracker::~CellTracker() {
        for (const std::weak_ptr<Cell>& weak : cells) {
            if (Ref cell = weak.lock()) cell->value = Value{};
        }
    }

    void CellTracker::track(const Ref& cell) {
        if (cell->tracked) return;
        cell->tracked = true;
        if (cells.size() >= limit) {
            cells.erase(std::remove_if(cells.begin(), cells.end(), [](const auto& weak) { return weak.expired(); }),
                        cells.end());
            limit = std::max<size_t>(1024, cells.size() * 2);
        }
        cells.push_back(cell);
    }

    Array* Value::array() const {
        auto* pointer = std::get_if<std::shared_ptr<Array>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Object* Value::object() const {
        auto* pointer = std::get_if<std::shared_ptr<Object>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Tuple* Value::tuple() const {
        auto* pointer = std::get_if<std::shared_ptr<Tuple>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Set* Value::set() const {
        auto* pointer = std::get_if<std::shared_ptr<Set>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Struct* Value::instance() const {
        auto* pointer = std::get_if<std::shared_ptr<Struct>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Bytes* Value::bytes() const {
        auto* pointer = std::get_if<std::shared_ptr<Bytes>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    Member* Object::findVariable(const std::string& name) {
        if (variables == 0) return nullptr;
        auto it = std::find_if(members.begin(), members.end(), [&](const Member& m) { return m.variable == name; });
        return it == members.end() ? nullptr : &*it;
    }

    Member* Object::findKey(const std::string& text) {
        constexpr size_t few = 16;  // 逐个比较就足够快
        if (members.size() > few) {
            if (!index) {
                index = std::make_unique<std::unordered_map<std::string, size_t>>();
                index->reserve(members.size());
                for (size_t i = 0; i < members.size(); ++i) index->emplace(toText(members[i].key->value), i);
            }
            auto it = index->find(text);
            return it == index->end() ? nullptr : &members[it->second];
        }
        auto it = std::find_if(members.begin(), members.end(), [&](const Member& m) {
            auto* key = std::get_if<std::string>(&m.key->value.data);
            return key ? *key == text : toText(m.key->value) == text;
        });
        return it == members.end() ? nullptr : &*it;
    }

    const Native* Value::native() const {
        auto* pointer = std::get_if<std::shared_ptr<const Native>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    const Foreign* Value::foreign() const {
        auto* pointer = std::get_if<std::shared_ptr<const Foreign>>(&data);
        return pointer ? pointer->get() : nullptr;
    }

    const char* Value::typeName() const {
        static const char* names[] = {"整数", "浮点数", "布尔值", "null", "字符串", "数组", "对象", "元组", "none", "集合", "结构体", "枚举", "meta", "字节", "C++ 函数", "C++ 对象", "指针"};
        return names[data.index()];
    }

    std::string Meta::text() const { return "meta{" + instance->type->name + (method.empty() ? "" : "." + method) + "}"; }

    void copyInto(const Ref& target, const Ref& source, CellTracker& tracker, Location location) {
        if (!source->value.isContainer()) {
            target->value = source->value;
        } else {
            Copier(tracker, location).copyContent(target, source, 0);
        }
    }

    std::string toText(const Value& value, Location location) {
        if (auto* text = std::get_if<std::string>(&value.data)) {
            return *text;
        }
        std::string out;
        if (Tuple* tuple = value.tuple()) {
            for (const Ref& item : tuple->items) {
                if (&item != &tuple->items.front()) out += ',';
                writeJson(out, item->value, 0, location);
            }
        } else {
            writeJson(out, value, 0, location);
        }
        return out;
    }

    bool equal(const Value& lhs, const Value& rhs, Location location) { return Comparer(location).equal(lhs, rhs); }

}  // namespace rp
