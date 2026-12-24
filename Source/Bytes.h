#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace rp {

    // 字节串的内容，在内存中，或者是文件的映射。映射时每次修改都直接写在文件上，长度也就是文件的长度
    class Bytes {
      public:
        long long first = 0;  // 第一个字节的下标，与数组相同；映射时总是 0

        Bytes() = default;
        explicit Bytes(std::string content) : memory(std::move(content)) {}
        Bytes(const Bytes&) = delete;
        Bytes& operator=(const Bytes&) = delete;
        ~Bytes();

        // 映射文件，没有时新建。同一个文件只映射一次。失败时返回空，原因在 errno
        static std::shared_ptr<Bytes> map(const std::string& path);
        static std::shared_ptr<Bytes> mapped(const std::string& path);  // 本程序正在映射的文件，没有时为空

        bool isMapped() const { return file >= 0; }
        size_t size() const { return isMapped() ? length : memory.size(); }
        std::string_view view() const { return isMapped() ? std::string_view(base, length) : std::string_view(memory); }
        unsigned char at(size_t position) const { return static_cast<unsigned char>(view()[position]); }
        void set(size_t position, unsigned char value);
        char* data() { return isMapped() ? base : memory.data(); }

        // 把从 position 开始的 count 个字节换成 content，其后的字节随之移动。
        // content 可以是自己的一部分。文件无法变长时抛出 std::runtime_error
        void splice(size_t position, size_t count, std::string_view content);

      private:
        std::string memory;
        int file = -1;
        char* base = nullptr;
        size_t length = 0;
        size_t capacity = 0;  // 映射的长度，留有余地
        std::string identity;

        void reserve(size_t size);
    };

    // ZIP 所用的校验和与压缩格式（DEFLATE，没有外壳）
    std::uint32_t crc32(std::string_view content, std::uint32_t seed);
    std::string deflate(std::string_view content);
    std::optional<std::string> inflate(std::string_view content);  // 内容损坏时为空

    std::string fileIdentity(const std::string& path);  // 同一个文件得到相同的文本，不存在时为空

}  // namespace rp
