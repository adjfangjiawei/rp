#include "Value.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>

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

        void writeJson(std::string& out, const Value& value) {
            if (auto* integer = std::get_if<long long>(&value.data)) {
                out += std::to_string(*integer);
            } else if (auto* number = std::get_if<double>(&value.data)) {
                writeDouble(out, *number);
            } else if (auto* boolean = std::get_if<bool>(&value.data)) {
                out += *boolean ? "true" : "false";
            } else if (auto* text = std::get_if<std::string>(&value.data)) {
                writeString(out, *text);
            } else if (auto* array = std::get_if<Box<Array>>(&value.data)) {
                out += '[';
                for (const Value& item : (*array)->items) {
                    if (&item != &(*array)->items.front()) out += ',';
                    writeJson(out, item);
                }
                out += ']';
            } else if (auto* object = std::get_if<Box<Object>>(&value.data)) {
                out += '{';
                for (const auto& member : (*object)->members) {
                    if (&member != &(*object)->members.front()) out += ',';
                    writeString(out, member->key);
                    out += ':';
                    writeJson(out, member->value);
                }
                out += '}';
            } else {
                out += "null";
            }
        }

        bool equalItems(const std::vector<Value>& lhs, const std::vector<Value>& rhs) {
            return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), equal);
        }

        bool equalObjects(const Object& lhs, const Object& rhs) {
            if (lhs.members.size() != rhs.members.size()) {
                return false;
            }
            // 匿名键可能有多个，因此逐个配对
            std::unordered_multimap<std::string, const Value*> remaining;
            for (const Member& member : rhs.members) {
                remaining.emplace(member->key, &member->value);
            }
            for (const Member& member : lhs.members) {
                auto [it, end] = remaining.equal_range(member->key);
                while (it != end && !equal(member->value, *it->second)) ++it;
                if (it == end) return false;
                remaining.erase(it);
            }
            return true;
        }

    }  // namespace

    const Multi* Value::multi() const {
        auto* box = std::get_if<Box<Multi>>(&data);
        return box ? &**box : nullptr;
    }

    Array* Value::array() {
        auto* box = std::get_if<Box<Array>>(&data);
        return box ? &**box : nullptr;
    }

    Object* Value::object() {
        auto* box = std::get_if<Box<Object>>(&data);
        return box ? &**box : nullptr;
    }

    Member* Object::findVariable(const std::string& name) {
        auto it = std::find_if(members.begin(), members.end(), [&](const Member& m) { return m->variable == name; });
        return it == members.end() ? nullptr : &*it;
    }

    Member* Object::findKey(const std::string& text) {
        auto it = std::find_if(members.begin(), members.end(), [&](const Member& m) { return m->key == text; });
        return it == members.end() ? nullptr : &*it;
    }

    int Value::depth() const {
        int inner = 0;
        if (auto* array = std::get_if<Box<Array>>(&data)) {
            for (const Value& item : (*array)->items) inner = std::max(inner, item.depth());
            return inner + 1;
        }
        if (auto* object = std::get_if<Box<Object>>(&data)) {
            for (const Member& member : (*object)->members) inner = std::max(inner, member->value.depth());
            return inner + 1;
        }
        return 0;
    }

    const char* Value::typeName() const {
        static const char* names[] = {"整数", "浮点数", "布尔值", "null", "字符串", "数组", "对象", "多值"};
        return names[data.index()];
    }

    std::string toText(const Value& value) {
        if (auto* text = std::get_if<std::string>(&value.data)) {
            return *text;
        }
        std::string out;
        if (const Multi* multi = value.multi()) {
            for (const Value& item : multi->items) {
                if (&item != &multi->items.front()) out += ',';
                writeJson(out, item);
            }
        } else {
            writeJson(out, value);
        }
        return out;
    }

    bool equal(const Value& lhs, const Value& rhs) {
        if (lhs.data.index() != rhs.data.index()) {
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            auto* ld = std::get_if<double>(&lhs.data);
            auto* rd = std::get_if<double>(&rhs.data);
            return (li && rd && static_cast<double>(*li) == *rd) || (ld && ri && *ld == static_cast<double>(*ri));
        }
        if (auto* array = std::get_if<Box<Array>>(&lhs.data)) {
            return equalItems((*array)->items, std::get<Box<Array>>(rhs.data)->items);
        }
        if (auto* object = std::get_if<Box<Object>>(&lhs.data)) {
            return equalObjects(**object, *std::get<Box<Object>>(rhs.data));
        }
        if (const Multi* multi = lhs.multi()) {
            return equalItems(multi->items, rhs.multi()->items);
        }
        if (auto* text = std::get_if<std::string>(&lhs.data)) {
            return *text == std::get<std::string>(rhs.data);
        }
        if (auto* integer = std::get_if<long long>(&lhs.data)) {
            return *integer == std::get<long long>(rhs.data);
        }
        if (auto* number = std::get_if<double>(&lhs.data)) {
            return *number == std::get<double>(rhs.data);
        }
        if (auto* boolean = std::get_if<bool>(&lhs.data)) {
            return *boolean == std::get<bool>(rhs.data);
        }
        return true;  // null
    }

}  // namespace rp
