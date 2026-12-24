#include "Bytes.h"

#include <stdexcept>

namespace rp {

    void Bytes::splice(size_t position, size_t count, std::string_view content) {
        if (isMapped()) {
            if (const char* problem = storage.splice(storage.self, position, count, content.data(), content.size())) throw std::runtime_error(problem);
        } else {
            memory.replace(position, count, std::string(content));
        }
    }

    bool isUtf8(std::string_view text) {
        auto byte = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
        for (size_t i = 0; i < text.size();) {
            const unsigned char lead = byte(i);
            const size_t size = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : lead >= 0xE0 && lead < 0xF0 ? 3 : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
            if (size == 0 || size > text.size() - i) return false;
            for (size_t k = 1; k < size; ++k) {
                if ((byte(i + k) & 0xC0) != 0x80) return false;
            }
            // 过长的写法、代理对、超出范围的编码
            if ((lead == 0xE0 && byte(i + 1) < 0xA0) || (lead == 0xED && byte(i + 1) > 0x9F) || (lead == 0xF0 && byte(i + 1) < 0x90) ||
                (lead == 0xF4 && byte(i + 1) > 0x8F)) {
                return false;
            }
            i += size;
        }
        return true;
    }

}  // namespace rp
