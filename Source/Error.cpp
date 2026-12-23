#include "Error.h"

namespace rp {

    void report(std::ostream& output, std::string_view filename, std::string_view source, const Error& error) {
        output << filename << ':' << error.location.line << ':' << error.location.column << ": 错误: " << error.what() << '\n';
        for (int line = 1; line < error.location.line; ++line) {
            size_t end = source.find('\n');
            source.remove_prefix(end == std::string_view::npos ? source.size() : end + 1);
        }
        output << "  " << source.substr(0, source.find('\n')) << '\n';
    }

}  // namespace rp
