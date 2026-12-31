#include "ParserInternal.h"

// Parser 方法定义：数值/字符串字面量与编码助手（类声明在 ParserInternal.h）。

namespace rp::modules {
    namespace detail {

        int Parser::digitValue(char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'z') return c - 'a' + 10;
            if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
            return -1;
        }

        std::vector<std::string> Parser::splitDash(std::string_view s) {
            std::vector<std::string> parts;
            size_t begin = 0;
            while (true) {
                const size_t dash = s.find('-', begin);
                if (dash == std::string_view::npos) { parts.emplace_back(s.substr(begin)); break; }
                parts.emplace_back(s.substr(begin, dash - begin));
                begin = dash + 1;
            }
            return parts;
        }

        bool Parser::parseDecimalInt(std::string_view s, int& out) {
            if (s.empty() || s.size() > 9) return false;
            long long v = 0;
            for (char c : s) {
                if (c < '0' || c > '9') return false;
                v = v * 10 + (c - '0');
            }
            out = (int)v;
            return true;
        }

        std::string Parser::i128ToString(__int128 v) {
            if (v == 0) return "0";
            const bool neg = v < 0;
            unsigned __int128 mag = neg ? (unsigned __int128)(-(v + 1)) + 1 : (unsigned __int128)v;
            std::string digits;
            while (mag > 0) {
                digits.push_back(char('0' + (int)(mag % 10)));
                mag /= 10;
            }
            if (neg) digits.push_back('-');
            std::reverse(digits.begin(), digits.end());
            return digits;
        }

        bool Parser::parseI128Text(const std::string& s, __int128& out) {
            if (s.empty()) return false;
            size_t i = 0;
            bool neg = false;
            if (s[i] == '-') { neg = true; ++i; if (i >= s.size()) return false; }
            const unsigned __int128 limit = neg ? ((unsigned __int128)1 << 127) : (((unsigned __int128)1 << 127) - 1);
            unsigned __int128 mag = 0;
            for (; i < s.size(); ++i) {
                const int d = digitValue(s[i]);
                if (d < 0 || d > 9) return false;
                if (mag > (limit - (unsigned __int128)d) / 10) return false;
                mag = mag * 10 + (unsigned __int128)d;
            }
            out = neg ? -(__int128)mag : (__int128)mag;
            if (neg && mag == ((unsigned __int128)1 << 127)) out = -(__int128)(((unsigned __int128)1 << 127) - 1) - 1;
            return true;
        }

        bool Parser::fitsIntWidth(__int128 v, const NumericType& ti) {
            if (ti.arbitrary || ti.width >= 128) return true;
            const unsigned __int128 magLimit = (unsigned __int128)1 << (ti.width - 1);
            if (v >= 0) return (unsigned __int128)v < magLimit;
            const unsigned __int128 mag = (unsigned __int128)(-(v + 1)) + 1;
            return mag <= magLimit;
        }

        std::string Parser::formatDouble(double v) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            std::string out = buf;
            if (out.find_first_of(".eE") == std::string::npos && out != "inf" && out != "-inf" && out != "nan" && out != "-nan") out += ".0";
            return out;
        }

        bool Parser::decodeFirstCodepoint(std::string_view s, uint32_t& cp, size_t& len) {
            if (s.empty()) return false;
            const unsigned char c0 = (unsigned char)s[0];
            if (c0 < 0x80) { cp = c0; len = 1; return true; }
            int need = 0;
            uint32_t value = 0;
            uint32_t minValue = 0;
            if ((c0 & 0xE0) == 0xC0) { need = 1; value = c0 & 0x1F; minValue = 0x80; }
            else if ((c0 & 0xF0) == 0xE0) { need = 2; value = c0 & 0x0F; minValue = 0x800; }
            else if ((c0 & 0xF8) == 0xF0) { need = 3; value = c0 & 0x07; minValue = 0x10000; }
            else return false;
            if (s.size() < (size_t)need + 1) return false;
            for (int k = 1; k <= need; ++k) {
                const unsigned char c = (unsigned char)s[(size_t)k];
                if ((c & 0xC0) != 0x80) return false;
                value = (value << 6) | (c & 0x3F);
            }
            if (value < minValue || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return false;
            cp = value;
            len = (size_t)need + 1;
            return true;
        }

        bool Parser::validUtf8(std::string_view s, size_t* countOut) {
            size_t i = 0;
            size_t count = 0;
            while (i < s.size()) {
                uint32_t cp = 0;
                size_t len = 0;
                if (!decodeFirstCodepoint(s.substr(i), cp, len)) return false;
                i += len;
                ++count;
            }
            if (countOut) *countOut = count;
            return true;
        }

        std::string Parser::encodeUtf8(uint32_t cp) {
            std::string out;
            if (cp < 0x80) {
                out.push_back((char)cp);
            } else if (cp < 0x800) {
                out.push_back((char)(0xC0 | (cp >> 6)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                out.push_back((char)(0xE0 | (cp >> 12)));
                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            } else {
                out.push_back((char)(0xF0 | (cp >> 18)));
                out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            }
            return out;
        }

        Parser::BasicValue Parser::makeIntValue(__int128 v, const std::string& type) {
            BasicValue out;
            out.kind = BasicKind::Int;
            out.type = type;
            out.intText = i128ToString(v);
            return out;
        }

        Parser::BasicValue Parser::makeFloatValue(double v, const std::string& type) {
            BasicValue out;
            out.kind = BasicKind::Float;
            out.type = type;
            out.floatValue = v;
            return out;
        }

        Parser::BasicValue Parser::makeStringValue(const std::string& text) {
            BasicValue out;
            out.kind = BasicKind::String;
            out.type = "string";
            out.text = text;
            return out;
        }

        Parser::BasicValue Parser::makeBytesValue(const std::string& text) {
            BasicValue out;
            out.kind = BasicKind::Bytes;
            out.type = "bytes";
            out.text = text;
            return out;
        }

        std::optional<Parser::NumericType> Parser::parseNumericType(std::string_view name) const {
            const std::vector<std::string> parts = splitDash(name);
            if (parts.empty() || parts[0].empty()) return std::nullopt;
            if (parts.size() == 1 && parts[0] == "double") {
                return NumericType{true, 10, 64, false, "float-64"};
            }
            int base = 10;
            size_t idx = 0;
            std::string prefix;
            if (parts[0] == "hex" || parts[0] == "binary") {
                base = parts[0] == "hex" ? 16 : 2;
                prefix = parts[0] + "-";
                idx = 1;
            } else if (parts[0] == "base") {
                if (parts.size() < 4) return std::nullopt;
                int b = 0;
                if (!parseDecimalInt(parts[1], b) || b < 2 || b > 36) return std::nullopt;
                base = b;
                prefix = "base-" + std::to_string(b) + "-";
                idx = 2;
            }
            if (idx + 2 != parts.size()) return std::nullopt;
            int width = 0;
            if (!parseDecimalInt(parts[idx + 1], width) || width <= 0) return std::nullopt;
            if (parts[idx] == "int") {
                if (width != 32 && width != 64 && width != 128) return std::nullopt;
                return NumericType{false, base, width, false, prefix + "int-" + std::to_string(width)};
            }
            if (parts[idx] == "bigint") {
                return NumericType{false, base, width, true, prefix + "bigint-" + std::to_string(width)};
            }
            if (parts[idx] == "float") {
                if (width != 16 && width != 32 && width != 64) return std::nullopt;
                return NumericType{true, base, width, false, prefix + "float-" + std::to_string(width)};
            }
            if (parts[idx] == "bigfloat") {
                return NumericType{true, base, width, true, prefix + "bigfloat-" + std::to_string(width)};
            }
            return std::nullopt;
        }

        Parser::BasicValue Parser::parseBaseNumber(std::string_view digits, int base, const std::string& intPrefix, const std::string& floatType, const Location& loc, bool neg) {
            if (digits.empty()) fail(loc, "数字写得不对");
            const size_t dot = digits.find('.');
            if (dot != std::string_view::npos) {
                if (digits.find('.', dot + 1) != std::string_view::npos) fail(loc, "数字写得不对");
                const std::string_view intPart = digits.substr(0, dot);
                const std::string_view fracPart = digits.substr(dot + 1);
                if (intPart.empty() || fracPart.empty()) fail(loc, "浮点数的小数点两边都要有数字");
                double value = 0.0;
                for (char c : intPart) {
                    const int d = digitValue(c);
                    if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                    value = value * (double)base + (double)d;
                }
                double place = 1.0 / (double)base;
                for (char c : fracPart) {
                    const int d = digitValue(c);
                    if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                    value += (double)d * place;
                    place /= (double)base;
                }
                if (!std::isfinite(value)) fail(loc, "浮点数超出范围");
                return makeFloatValue(neg ? -value : value, floatType);
            }
            // 普通字面量上限 128 位: 累加超 i128 即在编译期拒绝, 不存在 int-64 范围的单选上限;
            // 字面量类型按数值长度在下方定: 装得下 i64 标 int-64, 超过标 int-128(前缀随进制形态保留)
            const unsigned __int128 limit = neg ? ((unsigned __int128)1 << 127) : (((unsigned __int128)1 << 127) - 1);
            unsigned __int128 mag = 0;
            for (char c : digits) {
                const int d = digitValue(c);
                if (d < 0 || d >= base) fail(loc, "数字超出这个进制的范围");
                if (mag > (limit - (unsigned __int128)d) / (unsigned __int128)base) {
                    fail(loc, "整数超出本阶段 128 位范围");
                }
                mag = mag * (unsigned __int128)base + (unsigned __int128)d;
            }
            __int128 value = neg ? -(__int128)mag : (__int128)mag;
            if (neg && mag == ((unsigned __int128)1 << 127)) value = -(__int128)(((unsigned __int128)1 << 127) - 1) - 1;
            const bool fits64 = neg ? mag <= (unsigned __int128)9223372036854775808ULL
                                    : mag <= (unsigned __int128)9223372036854775807ULL;
            return makeIntValue(value, intPrefix + (fits64 ? "int-64" : "int-128"));
        }

        Parser::BasicValue Parser::parseBasicNumberText(std::string_view raw, const Location& loc, bool neg) {
            if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X' || raw[1] == 'b' || raw[1] == 'B')) {
                const bool hex = raw[1] == 'x' || raw[1] == 'X';
                const std::string prefix = hex ? "hex-" : "binary-";
                return parseBaseNumber(raw.substr(2), hex ? 16 : 2, prefix, prefix + "float-64", loc, neg);
            }
            const size_t hash = raw.find('#');
            if (hash != std::string_view::npos) {
                int base = 0;
                if (!parseDecimalInt(raw.substr(0, hash), base) || base < 2 || base > 36) fail(loc, "任意进制的底数应为 2 到 36");
                const std::string prefix = "base-" + std::to_string(base) + "-";
                return parseBaseNumber(raw.substr(hash + 1), base, prefix, prefix + "float-64", loc, neg);
            }
            if (raw.find('.') != std::string_view::npos) {
                const size_t dot = raw.find('.');
                if (dot == 0 || dot + 1 >= raw.size() || raw.find('.', dot + 1) != std::string_view::npos) {
                    fail(loc, "浮点数的小数点两边都要有数字");
                }
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (i == dot) continue;
                    if (raw[i] < '0' || raw[i] > '9') fail(loc, "数字写得不对");
                }
                const std::string text(raw);
                char* end = nullptr;
                const double value = std::strtod(text.c_str(), &end);
                if (end != text.c_str() + text.size() || !std::isfinite(value)) fail(loc, "浮点数超出范围");
                return makeFloatValue(neg ? -value : value, "float-64");
            }
            if (raw.empty()) fail(loc, "数字写得不对");
            for (char c : raw) if (c < '0' || c > '9') fail(loc, "数字写得不对");
            return parseBaseNumber(raw, 10, "", "float-64", loc, neg);
        }

        std::string Parser::decodeStringToken(const Token& token) {
            if (token.unterminated) fail(locOf(token), "字符串没有结束（缺少结束的引号）");
            const std::string_view raw = token.text;
            std::string out;
            out.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] != '\\') { out.push_back(raw[i]); continue; }
                if (i + 1 >= raw.size()) fail(locOf(token), "字符串没有结束（缺少结束的引号）");
                const char e = raw[++i];
                switch (e) {
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case '0': out.push_back('\0'); break;
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 39: out.push_back(39); break;
                    default: fail(locOf(token), "字符串里不认识的转义");
                }
            }
            return out;
        }

        Parser::BasicValue Parser::negateBasicValue(const BasicValue& v, const Location& loc) {
            if (v.kind == BasicKind::Int) {
                __int128 x = 0;
                if (!parseI128Text(v.intText, x)) fail(loc, "整数超出范围");
                if (x == -(__int128)(((unsigned __int128)1 << 127) - 1) - 1) fail(loc, "整数超出范围");
                return makeIntValue(-x, v.type);
            }
            if (v.kind == BasicKind::Float) return makeFloatValue(-v.floatValue, v.type);
            fail(loc, "赋的值只能写字面量、变量名或字面量转换");
        }

        Parser::BasicValue Parser::parseNumericText(const std::string& text, const Location& loc) {
            if (text.empty()) fail(loc, "文字不是数字");
            if (text[0] == '-') return parseBasicNumberText(std::string_view(text).substr(1), loc, true);
            if (text[0] == '+') return parseBasicNumberText(std::string_view(text).substr(1), loc, false);
            return parseBasicNumberText(text, loc, false);
        }

        Parser::BasicValue Parser::convertToNumeric(const BasicValue& arg, const NumericType& ti, const Location& loc) {
            BasicValue cur = arg;
            if (cur.kind == BasicKind::String) cur = parseNumericText(cur.text, loc);
            if (ti.isFloat) {
                double v = 0.0;
                if (cur.kind == BasicKind::Int) {
                    __int128 x = 0;
                    if (!parseI128Text(cur.intText, x)) fail(loc, "超出 " + ti.canonical + " 范围");
                    v = (double)x;
                } else if (cur.kind == BasicKind::Float) {
                    v = cur.floatValue;
                } else if (cur.kind == BasicKind::Bool) {
                    v = cur.boolValue ? 1.0 : 0.0;
                } else if (cur.kind == BasicKind::None) {
                    v = 0.0;
                } else {
                    fail(loc, "这个值不能转成 " + ti.canonical);
                }
                if (ti.width == 16 && (v > 65504.0 || v < -65504.0)) fail(loc, "超出 " + ti.canonical + " 范围");
                if (ti.width == 32) v = (double)(float)v;
                if (!std::isfinite(v)) fail(loc, "超出 " + ti.canonical + " 范围");
                return makeFloatValue(v, ti.canonical);
            }
            __int128 v = 0;
            if (cur.kind == BasicKind::Int) {
                if (!parseI128Text(cur.intText, v)) fail(loc, "超出 " + ti.canonical + " 范围");
            } else if (cur.kind == BasicKind::Float) {
                const double d = cur.floatValue;
                const double hi = 170141183460469231731687303715884105728.0;
                if (!std::isfinite(d) || d >= hi || d < -hi) fail(loc, "超出 " + ti.canonical + " 范围");
                v = (__int128)d;
            } else if (cur.kind == BasicKind::Bool) {
                v = cur.boolValue ? 1 : 0;
            } else if (cur.kind == BasicKind::None) {
                v = 0;
            } else {
                fail(loc, "这个值不能转成 " + ti.canonical);
            }
            if (!fitsIntWidth(v, ti)) fail(loc, "超出 " + ti.canonical + " 范围");
            return makeIntValue(v, ti.canonical);
        }

    }  // namespace detail
}  // namespace rp::modules
