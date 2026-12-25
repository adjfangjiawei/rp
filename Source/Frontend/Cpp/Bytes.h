#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "Bridge.h"

namespace rp {

    // 字节串的内容，在内存中，或由 C++ 保管，如标准库中文件的映射
    class Bytes {
      public:
        long long first = 0;  // 第一个字节的下标，与数组相同；由 C++ 保管时总是 0

        Bytes() = default;
        explicit Bytes(std::string content) : memory(std::move(content)) {}
        explicit Bytes(const RpStorage& storage) : storage(storage) {}
        Bytes(const Bytes&) = delete;
        Bytes& operator=(const Bytes&) = delete;
        ~Bytes() {
            if (storage.self) storage.destroy(storage.self);
        }

        void* external() const { return storage.self; }  // 不由 C++ 保管时为空
        bool isMapped() const { return storage.self; }
        std::string_view view() const {
            if (!isMapped()) return memory;
            size_t size = 0;
            const char* data = storage.data(storage.self, &size);
            return {data, size};
        }
        size_t size() const { return view().size(); }
        char* data() { return const_cast<char*>(view().data()); }
        unsigned char at(size_t position) const { return static_cast<unsigned char>(view()[position]); }
        void set(size_t position, unsigned char value) { data()[position] = static_cast<char>(value); }

        // 把从 position 开始的 count 个字节换成 content，其后的字节随之移动。
        // content 可以是自己的一部分。文件无法变长时抛出 std::runtime_error
        void splice(size_t position, size_t count, std::string_view content);

      private:
        std::string memory;
        RpStorage storage{};
    };

    bool isUtf8(std::string_view text);

}  // namespace rp
