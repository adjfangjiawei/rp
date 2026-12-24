#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rp {

    // 逐像素的运算。像素是 RGBA，每个分量一个字节，按行排列；颜色没有预先乘以不透明度
    namespace pixels {
        using Color = std::array<unsigned char, 4>;

        // 使 mask 从 begin 到 end 的各项增加 weight，两端不足一格的按比例，最多 255
        void cover(char* mask, size_t size, double begin, double end, int weight);
        // 把 color 按 mask 的比例画在从 target 开始的各个像素上
        void ink(char* target, std::string_view mask, const Color& color);
        // 把宽为 sourceWidth 的图像画在 (x,y) 处，超出的部分忽略
        void blit(char* target, long long width, long long height, std::string_view source, long long sourceWidth, long long sourceHeight,
                  long long x, long long y);

        // 新图像中 (x,y) 的颜色取自原图的 (ax+by+c, dx+ey+f)，缩小时取平均，原图之外是透明的
        std::string warp(std::string_view source, long long width, long long height, long long newWidth, long long newHeight,
                         const std::array<double, 6>& map);
        // 每个新的分量是 r、g、b、a、255 的加权和，matrix 有 4 行 5 列
        std::string mix(std::string_view source, const std::array<double, 20>& matrix);
        // 每个像素是它和周围像素的加权和，kernel 有 size 行 size 列；边缘以外取最近的像素
        std::string convolve(std::string_view source, long long width, long long height, const std::vector<double>& kernel, long long size);

        // 还原 PNG 中已解压的各行并转为 RGBA。palette 每项 3 个字节；transparency 是 tRNS 的内容。数据不完整时为空
        std::optional<std::string> decodePng(std::string_view data, size_t width, size_t height, int depth, int type, std::string_view palette,
                                             std::string_view transparency);
        std::uint32_t adler32(std::string_view content);
    }  // namespace pixels

}  // namespace rp
