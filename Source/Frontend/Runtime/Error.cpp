#include "Error.h"

#include <string_view>

namespace rp {

    void report(std::ostream& output, const Sources& sources, const Error& error) {
        const Source& file = sources[static_cast<size_t>(error.location.file)];
        std::string_view source = file.text;
        output << file.name << ':' << error.location.line << ':' << error.location.column << ": 错误: " << error.what() << '\n';
        for (int line = 1; line < error.location.line; ++line) {
            size_t end = source.find('\n');
            source.remove_prefix(end == std::string_view::npos ? source.size() : end + 1);
        }
        output << "  " << source.substr(0, source.find('\n')) << '\n';
    }

}  // namespace rp
