#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gp {

/* Ternary pixel value. The ordering matches the upstream `Ternary` enum so that
   `max` over a set of pixels reproduces the dilation semantics. */
enum class Ternary : std::uint8_t { False = 0, Uncertain = 1, True = 2 };

struct BoolImage {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> px;
    BoolImage() = default;
    BoolImage(std::uint32_t width, std::uint32_t height)
        : w(width), h(height), px((std::size_t)width * height, 0) {}
    std::uint8_t &at(std::uint32_t x, std::uint32_t y) { return px[(std::size_t)y * w + x]; }
    std::uint8_t at(std::uint32_t x, std::uint32_t y) const { return px[(std::size_t)y * w + x]; }
};

struct TernaryImage {
    std::uint32_t w = 0, h = 0;
    std::vector<Ternary> px;
    TernaryImage() = default;
    TernaryImage(std::uint32_t width, std::uint32_t height)
        : w(width), h(height), px((std::size_t)width * height, Ternary::False) {}
    Ternary &at(std::uint32_t x, std::uint32_t y) { return px[(std::size_t)y * w + x]; }
    Ternary at(std::uint32_t x, std::uint32_t y) const { return px[(std::size_t)y * w + x]; }
};

struct PixelIndex { std::uint32_t x = 0, y = 0; };

/* Ports of the helpers in upstream rust/src/bin/graph.rs. */
BoolImage disk_matrix(double radius);
BoolImage minkowski_sum(const BoolImage &a, const BoolImage &b);
bool parse_binary_matrix(const std::string &text, BoolImage &out, std::string &err);

/* Dilates `im` (in place) by `kernel` and returns the index of the top-left
   corner of the dilated image after discarding the padding. The output for
   output pixel (j, i) is written at (j, i) and the returned corner is (0, 0);
   the content equals upstream's dilation cropped at (kw-1, kh-1). */
PixelIndex dilate_and_crop(TernaryImage &im, const BoolImage &kernel);

/* Dilation by the centered disk `disk_matrix(radius)` using an exact Euclidean
   distance transform (used when the disk is too large for the naive path).
   Same output convention as `dilate_and_crop`: output pixel (j, i) at (j, i). */
void dilate_and_crop_disk(TernaryImage &im, double radius);

/* image-0.25.10 `imageops::resize(.., FilterType::Triangle)` for packed pixels
   with CH channels, followed by `imageops::crop_imm`. Returns an image of
   dw x dh. Values are clamped and rounded exactly like the crate. */
std::vector<std::uint8_t> resize_triangle_rgb8(const std::vector<std::uint8_t> &src,
                                               std::uint32_t sw, std::uint32_t sh,
                                               std::uint32_t dw, std::uint32_t dh);
std::vector<std::uint16_t> resize_triangle_luma_a16(const std::vector<std::uint16_t> &src,
                                                    std::uint32_t sw, std::uint32_t sh,
                                                    std::uint32_t dw, std::uint32_t dh);
std::vector<std::uint8_t> crop_rgb8(const std::vector<std::uint8_t> &src,
                                    std::uint32_t sw, std::uint32_t sh,
                                    std::uint32_t x, std::uint32_t y,
                                    std::uint32_t w, std::uint32_t h);
std::vector<std::uint16_t> crop_luma_a16(const std::vector<std::uint16_t> &src,
                                         std::uint32_t sw, std::uint32_t sh,
                                         std::uint32_t x, std::uint32_t y,
                                         std::uint32_t w, std::uint32_t h);

bool encode_png_rgb8(const std::vector<std::uint8_t> &px, std::uint32_t w, std::uint32_t h,
                     std::vector<std::uint8_t> &out);
bool encode_png_luma_a16(const std::vector<std::uint16_t> &px, std::uint32_t w, std::uint32_t h,
                         std::vector<std::uint8_t> &out);

} // namespace gp
