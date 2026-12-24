#include "Pixels.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace rp::pixels {

    namespace {

        unsigned char byteAt(std::string_view source, size_t position) { return static_cast<unsigned char>(source[position]); }

        unsigned char clampByte(double value) { return static_cast<unsigned char>(std::clamp(std::lround(value), 0L, 255L)); }

        // 把颜色以 alpha（0 到 255）画在 target 上
        void blend(char* target, const unsigned char* color, int alpha) {
            if (alpha == 0) return;
            const int below = static_cast<unsigned char>(target[3]);
            if (alpha == 255 || below == 0) {
                for (int i = 0; i < 3; ++i) target[i] = static_cast<char>(color[i]);
                target[3] = static_cast<char>(alpha);
                return;
            }
            const int rest = below * (255 - alpha);  // 原来的颜色露出的部分，以 255*255 为 1
            const int total = alpha * 255 + rest;
            for (int i = 0; i < 3; ++i) {
                const int old = static_cast<unsigned char>(target[i]);
                target[i] = static_cast<char>((color[i] * alpha * 255 + old * rest + total / 2) / total);
            }
            target[3] = static_cast<char>((total + 127) / 255);
        }

        // 按不透明度加权求和，使透明的像素不影响颜色
        struct Sum {
            double red = 0, green = 0, blue = 0, alpha = 0;

            void add(std::string_view source, size_t position, double weight) {
                const double opacity = weight * byteAt(source, position + 3);
                red += opacity * byteAt(source, position);
                green += opacity * byteAt(source, position + 1);
                blue += opacity * byteAt(source, position + 2);
                alpha += opacity;
            }
            void store(char* target) const {
                if (alpha <= 0) return;
                target[0] = static_cast<char>(clampByte(red / alpha));
                target[1] = static_cast<char>(clampByte(green / alpha));
                target[2] = static_cast<char>(clampByte(blue / alpha));
                target[3] = static_cast<char>(clampByte(alpha));
            }
        };

    }  // namespace

    void cover(char* mask, size_t size, double begin, double end, int weight) {
        begin = std::clamp(begin, 0.0, static_cast<double>(size));
        end = std::clamp(end, 0.0, static_cast<double>(size));
        if (!(begin < end)) return;
        for (auto i = static_cast<size_t>(begin); i < size && static_cast<double>(i) < end; ++i) {
            const auto cell = static_cast<double>(i);
            const double part = std::min(end, cell + 1) - std::max(begin, cell);
            const int value = static_cast<unsigned char>(mask[i]) + static_cast<int>(std::lround(part * weight));
            mask[i] = static_cast<char>(std::min(value, 255));
        }
    }

    void ink(char* target, std::string_view mask, const Color& color) {
        for (size_t i = 0; i < mask.size(); ++i) blend(target + 4 * i, color.data(), (byteAt(mask, i) * color[3] + 127) / 255);
    }

    void blit(char* target, long long width, long long height, std::string_view source, long long sourceWidth, long long sourceHeight,
              long long x, long long y) {
        // x、y 可以是任意整数，先求出范围再相加，避免溢出
        if (x >= width || y >= height || x <= -sourceWidth || y <= -sourceHeight) return;
        const long long left = std::max(0LL, -x);
        const long long right = std::min(sourceWidth, width - x);
        for (long long row = std::max(0LL, -y); row < std::min(sourceHeight, height - y); ++row) {
            for (long long column = left; column < right; ++column) {
                const auto* from = reinterpret_cast<const unsigned char*>(source.data()) + 4 * (row * sourceWidth + column);
                blend(target + 4 * ((y + row) * width + x + column), from, from[3]);
            }
        }
    }

    std::string warp(std::string_view source, long long width, long long height, long long newWidth, long long newHeight,
                     const std::array<double, 6>& map) {
        std::string result(static_cast<size_t>(4 * newWidth * newHeight), '\0');
        // 一个新像素对应原图中的多个像素时，在其中均匀地取多点
        const double span = std::max(std::hypot(map[0], map[3]), std::hypot(map[1], map[4]));
        const int count = static_cast<int>(std::clamp(std::ceil(span - 1e-9), 1.0, 16.0));
        const double weight = 1.0 / (count * count);
        for (long long y = 0; y < newHeight; ++y) {
            for (long long x = 0; x < newWidth; ++x) {
                Sum sum;
                for (int k = 0; k < count * count; ++k) {
                    const double u = static_cast<double>(x) + (k % count + 0.5) / count;
                    const double v = static_cast<double>(y) + (k / count + 0.5) / count;
                    const double sx = map[0] * u + map[1] * v + map[2];
                    const double sy = map[3] * u + map[4] * v + map[5];
                    if (!(sx >= 0 && sy >= 0 && sx < static_cast<double>(width) && sy < static_cast<double>(height))) continue;
                    // 双线性插值，像素的中心在 0.5 处
                    const double left = std::floor(sx - 0.5);
                    const double top = std::floor(sy - 0.5);
                    for (int corner = 0; corner < 4; ++corner) {
                        const double cx = left + corner % 2;
                        const double cy = top + corner / 2;
                        const double part = (1 - std::abs(sx - 0.5 - cx)) * (1 - std::abs(sy - 0.5 - cy));
                        if (part <= 0) continue;
                        const long long px = std::clamp(static_cast<long long>(cx), 0LL, width - 1);
                        const long long py = std::clamp(static_cast<long long>(cy), 0LL, height - 1);
                        sum.add(source, static_cast<size_t>(4 * (py * width + px)), part * weight);
                    }
                }
                sum.store(result.data() + 4 * (y * newWidth + x));
            }
        }
        return result;
    }

    std::string mix(std::string_view source, const std::array<double, 20>& matrix) {
        std::string result(source.size(), '\0');
        for (size_t i = 0; i + 3 < source.size(); i += 4) {
            for (size_t row = 0; row < 4; ++row) {
                double value = matrix[5 * row + 4] * 255;
                for (size_t k = 0; k < 4; ++k) value += matrix[5 * row + k] * byteAt(source, i + k);
                result[i + row] = static_cast<char>(clampByte(value));
            }
        }
        return result;
    }

    std::string convolve(std::string_view source, long long width, long long height, const std::vector<double>& kernel, long long size) {
        std::string result(source.size(), '\0');
        const long long half = size / 2;
        struct Entry {
            long long x, y;
            double weight;
        };
        std::vector<Entry> entries;  // 不为 0 的各项
        for (size_t i = 0; i < kernel.size(); ++i) {
            const auto k = static_cast<long long>(i);
            if (kernel[i] != 0) entries.push_back({k % size - half, k / size - half, kernel[i]});
        }
        for (long long y = 0; y < height; ++y) {
            for (long long x = 0; x < width; ++x) {
                Sum sum;
                for (const Entry& entry : entries) {
                    const long long row = std::clamp(y + entry.y, 0LL, height - 1);
                    sum.add(source, static_cast<size_t>(4 * (row * width + std::clamp(x + entry.x, 0LL, width - 1))), entry.weight);
                }
                sum.store(result.data() + 4 * (y * width + x));
            }
        }
        return result;
    }

    std::optional<std::string> decodePng(std::string_view data, size_t width, size_t height, int depth, int type, std::string_view palette,
                                         std::string_view transparency) {
        const size_t channels = type == 2 ? 3 : type == 4 ? 2 : type == 6 ? 4 : 1;
        const size_t bits = channels * static_cast<size_t>(depth);
        const size_t stride = (width * bits + 7) / 8;
        const size_t step = std::max<size_t>(1, bits / 8);  // 左边一个像素的距离
        if (data.size() < height * (stride + 1)) return std::nullopt;

        std::string result(width * height * 4, '\0');
        std::string above(stride, '\0');
        std::string line;
        auto short16 = [&](size_t position) { return position + 1 < transparency.size() ? byteAt(transparency, position) << 8 | byteAt(transparency, position + 1) : -1; };
        for (size_t y = 0; y < height; ++y) {
            const int filter = byteAt(data, y * (stride + 1));
            if (filter > 4) return std::nullopt;
            line = data.substr(y * (stride + 1) + 1, stride);
            for (size_t i = 0; i < stride; ++i) {
                const int a = i >= step ? byteAt(line, i - step) : 0;
                const int b = byteAt(above, i);
                const int c = i >= step ? byteAt(above, i - step) : 0;
                int guess = 0;
                if (filter == 1) guess = a;
                if (filter == 2) guess = b;
                if (filter == 3) guess = (a + b) / 2;
                if (filter == 4) {
                    const int pa = std::abs(b - c);
                    const int pb = std::abs(a - c);
                    const int pc = std::abs(a + b - 2 * c);
                    guess = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                }
                line[i] = static_cast<char>(byteAt(line, i) + guess);
            }
            // 第 i 个分量原来的值，16 位的取全部
            auto sample = [&](size_t i) {
                if (depth == 8) return static_cast<int>(byteAt(line, i));
                if (depth == 16) return byteAt(line, 2 * i) << 8 | byteAt(line, 2 * i + 1);
                const size_t offset = i * static_cast<size_t>(depth);
                return byteAt(line, offset / 8) >> (8 - depth - static_cast<int>(offset % 8)) & ((1 << depth) - 1);
            };
            auto scale = [&](int value) { return static_cast<char>(depth == 16 ? value >> 8 : value * 255 / ((1 << depth) - 1)); };
            for (size_t x = 0; x < width; ++x) {
                char* out = result.data() + 4 * (y * width + x);
                out[3] = static_cast<char>(255);
                if (type == 3) {
                    const auto entry = static_cast<size_t>(sample(x));
                    if (3 * entry + 2 >= palette.size()) return std::nullopt;
                    for (size_t i = 0; i < 3; ++i) out[i] = palette[3 * entry + i];
                    if (entry < transparency.size()) out[3] = transparency[entry];
                    continue;
                }
                const size_t first = x * channels;
                const bool colored = channels >= 3;
                bool hidden = !transparency.empty();
                for (size_t i = 0; i < 3; ++i) {
                    const int value = sample(first + (colored ? i : 0));
                    out[i] = scale(value);
                    hidden = hidden && value == short16(colored ? 2 * i : 0);
                }
                if (channels % 2 == 0) out[3] = scale(sample(first + channels - 1));
                if (hidden) out[3] = 0;
            }
            above.swap(line);
        }
        return result;
    }

    std::uint32_t adler32(std::string_view content) {
        std::uint32_t low = 1;
        std::uint32_t high = 0;
        for (size_t i = 0; i < content.size(); ++i) {
            low += byteAt(content, i);
            high += low;
            if (i % 2048 == 2047) {
                low %= 65521;
                high %= 65521;
            }
        }
        return (high % 65521) << 16 | low % 65521;
    }

}  // namespace rp::pixels
