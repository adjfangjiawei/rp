#pragma once

// 接口二进制编解码原语（自 Interface.cpp 匿名命名空间拆出：纯函数与值结构游标，
// 多 TU 包含安全；声明与记录结构见 Interface.h）。
#include <cstdint>
#include <string>

namespace rp::modules {
    namespace interface_detail {

        // ---- v15 二进制编解码原语：LEB128 varint / zigzag / 长度前缀字符串 ----
        // 布局见 serializeInterface 头注释。读侧游标全程边界校验，任一越界/溢出即失败
        // （回落重解析），与 v13 文本版“损坏即拒绝”语义一致。
        inline void putUvarint(std::string& out, uint64_t v) {
            do {
                unsigned char b = (unsigned char)(v & 0x7fULL);
                v >>= 7;
                if (v) b = (unsigned char)(b | 0x80);
                out.push_back((char)b);
            } while (v);
        }
        inline void putZigzag(std::string& out, long long v) {
            putUvarint(out, (uint64_t)((v << 1) ^ (v >> 63)));
        }
        inline void putStr(std::string& out, const std::string& s) {
            putUvarint(out, (uint64_t)s.size());
            out.append(s);
        }
        inline void putByte(std::string& out, unsigned char b) { out.push_back((char)b); }
        inline uint64_t loadU64LE(const char* p) {
            uint64_t v = 0;
            for (int i = 7; i >= 0; --i) v = (v << 8) | (uint64_t)(unsigned char)p[i];
            return v;
        }
        inline void putU64LE(std::string& out, uint64_t v) {
            for (int i = 0; i < 8; ++i) out.push_back((char)((v >> (8 * i)) & 0xffULL));
        }

        struct BinCursor {
            const char* p;
            const char* end;
            bool ok = true;
            uint64_t uvarint() {
                uint64_t v = 0;
                for (int shift = 0; shift < 70; shift += 7) {
                    if (p >= end) { ok = false; return 0; }
                    const unsigned char b = (unsigned char)*p++;
                    if (shift == 63 && b > 1) { ok = false; return 0; }  // 溢出 64 位（含续位）
                    v |= (uint64_t)(b & 0x7f) << shift;
                    if (!(b & 0x80)) return v;
                }
                ok = false;
                return 0;
            }
            int uvarintInt() {
                const uint64_t v = uvarint();
                if (v > 2147483647ULL) { ok = false; return 0; }
                return (int)v;
            }
            int zigzagInt() {
                const uint64_t v = uvarint();
                const long long s = (long long)((v >> 1) ^ (uint64_t)(-(long long)(v & 1ULL)));
                if (s < -2147483648LL || s > 2147483647LL) { ok = false; return 0; }
                return (int)s;
            }
            unsigned char byte() {
                if (p >= end) { ok = false; return 0; }
                return (unsigned char)*p++;
            }
            bool boolean() {
                const unsigned char b = byte();
                if (b > 1) ok = false;
                return b != 0;
            }
            std::string str() {
                const uint64_t len = uvarint();
                if (!ok || len > (uint64_t)(end - p)) { ok = false; return {}; }
                std::string s(p, (size_t)len);
                p += len;
                return s;
            }
            // 记录计数护栏：每条记录至少占 1 字节，计数大于剩余字节必为损坏（先于校验和拦住巨额预留）
            bool countSane(uint64_t n) { return ok && n <= (uint64_t)(end - p); }
        };

    }  // namespace interface_detail
}  // namespace rp::modules
