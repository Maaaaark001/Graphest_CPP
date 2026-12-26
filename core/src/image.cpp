#include "image.hpp"
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace gp {

namespace {

void put_be32(std::vector<std::uint8_t> &v, std::uint32_t x) {
    v.push_back((std::uint8_t)(x >> 24));
    v.push_back((std::uint8_t)(x >> 16));
    v.push_back((std::uint8_t)(x >> 8));
    v.push_back((std::uint8_t)x);
}

void add_chunk(std::vector<std::uint8_t> &png, const char type[4],
               const std::uint8_t *data, std::size_t len) {
    put_be32(png, (std::uint32_t)len);
    std::size_t pos = png.size();
    png.insert(png.end(), type, type + 4);
    if (len) png.insert(png.end(), data, data + len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, png.data() + pos, (uInt)(len + 4));
    put_be32(png, (std::uint32_t)crc);
}

bool encode_png_raw(const std::vector<std::uint8_t> &scanlines, std::uint32_t w,
                    std::uint32_t h, int color_type, int bit_depth,
                    std::vector<std::uint8_t> &out) {
    if (w == 0 || h == 0) return false;
    const std::size_t stride = scanlines.size() / h;
    /* Each scanline is prefixed with a filter-type byte, so the filtered buffer
       is h * (stride + 1) bytes, not h * stride. */
    std::vector<std::uint8_t> filtered((stride + 1) * h);
    for (std::uint32_t y = 0; y < h; ++y) {
        filtered[(std::size_t)y * (stride + 1)] = 0;
        std::memcpy(&filtered[(std::size_t)y * (stride + 1) + 1],
                    &scanlines[(std::size_t)y * stride], stride);
    }
    uLongf zlen = compressBound((uLong)filtered.size());
    std::vector<std::uint8_t> zbuf(zlen);
    if (compress2(zbuf.data(), &zlen, filtered.data(), (uLong)filtered.size(),
                  Z_BEST_SPEED) != Z_OK) return false;
    zbuf.resize(zlen);
    out.clear();
    static const std::uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.insert(out.end(), sig, sig + 8);
    std::vector<std::uint8_t> ihdr;
    ihdr.reserve(13);
    put_be32(ihdr, w); put_be32(ihdr, h);
    ihdr.push_back((std::uint8_t)bit_depth);
    ihdr.push_back((std::uint8_t)color_type);
    ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    add_chunk(out, "IHDR", ihdr.data(), ihdr.size());
    add_chunk(out, "IDAT", zbuf.data(), zbuf.size());
    add_chunk(out, "IEND", nullptr, 0);
    return true;
}

/* Generic Triangle resize matching image-0.25.10 sample.rs. */
template <typename T, int CH>
std::vector<T> resize_triangle_impl(const std::vector<T> &src, std::uint32_t sw,
                                    std::uint32_t sh, std::uint32_t dw,
                                    std::uint32_t dh) {
    const float tmax = (float)std::numeric_limits<T>::max();
    const float tmin = 0.0f;
    std::vector<T> out((std::size_t)dw * dh * CH, T(0));
    if (sw == 0 || sh == 0) return out;
    if (sw == dw && sh == dh) return src;

    /* vertical_sample */
    std::vector<float> tmp((std::size_t)sw * dh * 4, 0.0f);
    {
        const float ratio = (float)sh / (float)dh;
        const float sratio = ratio < 1.0f ? 1.0f : ratio;
        const float src_support = 1.0f * sratio;
        std::vector<float> ws;
        for (std::uint32_t outy = 0; outy < dh; ++outy) {
            float inputy = ((float)outy + 0.5f) * ratio;
            long long left = (long long)std::floor(inputy - src_support);
            left = std::clamp<long long>(left, 0, (long long)sh - 1);
            long long right = (long long)std::ceil(inputy + src_support);
            right = std::clamp<long long>(right, left + 1, (long long)sh);
            inputy = inputy - 0.5f;
            ws.clear();
            float sum = 0.0f;
            for (long long i = left; i < right; ++i) {
                const float t = ((float)i - inputy) / sratio;
                const float w = std::fabs(t) < 1.0f ? 1.0f - std::fabs(t) : 0.0f;
                ws.push_back(w);
                sum += w;
            }
            for (float &w : ws) w /= sum;
            for (std::uint32_t x = 0; x < sw; ++x) {
                float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (std::size_t k = 0; k < ws.size(); ++k) {
                    const T *p = &src[((std::size_t)(left + (long long)k) * sw + x) * CH];
                    for (int c = 0; c < 4; ++c) {
                        const float v = c < CH ? (float)p[c] : tmax;
                        acc[c] += v * ws[k];
                    }
                }
                float *o = &tmp[((std::size_t)outy * sw + x) * 4];
                for (int c = 0; c < 4; ++c) o[c] = acc[c];
            }
        }
    }

    /* horizontal_sample */
    {
        const float ratio = (float)sw / (float)dw;
        const float sratio = ratio < 1.0f ? 1.0f : ratio;
        const float src_support = 1.0f * sratio;
        std::vector<float> ws;
        for (std::uint32_t outx = 0; outx < dw; ++outx) {
            float inputx = ((float)outx + 0.5f) * ratio;
            long long left = (long long)std::floor(inputx - src_support);
            left = std::clamp<long long>(left, 0, (long long)sw - 1);
            long long right = (long long)std::ceil(inputx + src_support);
            right = std::clamp<long long>(right, left + 1, (long long)sw);
            inputx = inputx - 0.5f;
            ws.clear();
            float sum = 0.0f;
            for (long long i = left; i < right; ++i) {
                const float t = ((float)i - inputx) / sratio;
                const float w = std::fabs(t) < 1.0f ? 1.0f - std::fabs(t) : 0.0f;
                ws.push_back(w);
                sum += w;
            }
            for (float &w : ws) w /= sum;
            for (std::uint32_t y = 0; y < dh; ++y) {
                float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (std::size_t k = 0; k < ws.size(); ++k) {
                    const float *p = &tmp[((std::size_t)y * sw + (left + (long long)k)) * 4];
                    for (int c = 0; c < 4; ++c) acc[c] += p[c] * ws[k];
                }
                T *o = &out[((std::size_t)y * dw + outx) * CH];
                for (int c = 0; c < CH; ++c) {
                    float v = std::clamp(acc[c], tmin, tmax);
                    float r = std::round(v);
                    o[c] = (T)r;
                }
            }
        }
    }
    return out;
}

} // namespace

BoolImage disk_matrix(double radius) {
    const double r = radius > 0.0 ? radius : 0.0;
    const std::uint32_t size = 2u * (std::uint32_t)std::floor(r + 0.5) + 1u;
    BoolImage im(size, size);
    const std::uint32_t mid = size / 2;
    const double max_d_sq = (r + 0.5) * (r + 0.5);
    for (std::uint32_t i = 0; i < size; ++i) {
        const double y = (double)i - (double)mid;
        for (std::uint32_t j = 0; j < size; ++j) {
            const double x = (double)j - (double)mid;
            const double d_sq = x * x + y * y;
            im.at(j, i) = d_sq <= max_d_sq ? 1 : 0;
        }
    }
    return im;
}

BoolImage minkowski_sum(const BoolImage &a, const BoolImage &b) {
    BoolImage kc(a.w + b.w - 1, a.h + b.h - 1);
    for (std::uint32_t ia = 0; ia < a.h; ++ia) {
        for (std::uint32_t ja = 0; ja < a.w; ++ja) {
            const bool av = a.at(ja, ia) != 0;
            for (std::uint32_t ib = 0; ib < b.h; ++ib) {
                for (std::uint32_t jb = 0; jb < b.w; ++jb) {
                    const bool bv = b.at(jb, ib) != 0;
                    const long long ic = ((long long)ia - (long long)(a.h / 2)) +
                                         ((long long)ib - (long long)(b.h / 2)) +
                                         (long long)(kc.h / 2);
                    const long long jc = ((long long)ja - (long long)(a.w / 2)) +
                                         ((long long)jb - (long long)(b.w / 2)) +
                                         (long long)(kc.w / 2);
                    if (ic >= 0 && ic < (long long)kc.h && jc >= 0 && jc < (long long)kc.w) {
                        kc.at((std::uint32_t)jc, (std::uint32_t)ic) = (av && bv) ? 1 : 0;
                    }
                }
            }
        }
    }
    return kc;
}

bool parse_binary_matrix(const std::string &text, BoolImage &out, std::string &err) {
    std::vector<std::vector<std::uint8_t>> rows;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(';', start);
        if (end == std::string::npos) end = text.size();
        const std::string row = text.substr(start, end - start);
        std::vector<std::uint8_t> cols;
        std::size_t cstart = 0;
        while (cstart <= row.size()) {
            std::size_t cend = row.find(',', cstart);
            if (cend == std::string::npos) cend = row.size();
            const std::string cell = row.substr(cstart, cend - cstart);
            if (cell == "0") cols.push_back(0);
            else if (cell == "1") cols.push_back(1);
            else {
                err = "elements of dilation kernel must be either 0 or 1";
                return false;
            }
            if (cend == row.size()) break;
            cstart = cend + 1;
        }
        rows.push_back(std::move(cols));
        if (end == text.size()) break;
        start = end + 1;
    }
    if (rows.empty() || rows[0].empty()) {
        err = "the matrix must not be empty";
        return false;
    }
    const std::size_t width = rows[0].size();
    for (const auto &r : rows) {
        if (r.size() != width) {
            err = "the matrix rows must have the same length";
            return false;
        }
    }
    out = BoolImage((std::uint32_t)width, (std::uint32_t)rows.size());
    for (std::uint32_t i = 0; i < out.h; ++i) {
        for (std::uint32_t j = 0; j < out.w; ++j) {
            out.at(j, i) = rows[i][j];
        }
    }
    return true;
}

PixelIndex dilate_and_crop(TernaryImage &im, const BoolImage &kernel) {
    const std::uint32_t kw = kernel.w, kh = kernel.h;
    if (kw == 1 && kh == 1) {
        return PixelIndex{0, 0};
    }
    const std::uint32_t ow = im.w - (kw - 1);
    const std::uint32_t oh = im.h - (kh - 1);
    /* For every output pixel, max over the true kernel entries of the flipped
       neighbourhood (upstream naive path). The result for output pixel (j, i)
       is written at (j, i), so the cropped image starts at (0, 0). Upstream's
       FFT path computes the same content but reports the corner (kw-1, kh-1)
       because it stores the full convolution. */
    for (std::uint32_t dy = 0; dy < oh; ++dy) {
        for (std::uint32_t dx = 0; dx < ow; ++dx) {
            std::uint8_t best = 0;
            for (std::uint32_t ky = 0; ky < kh; ++ky) {
                for (std::uint32_t kx = 0; kx < kw; ++kx) {
                    if (!kernel.at(kx, ky)) continue;
                    const std::uint32_t sx = dx + (kw - 1 - kx);
                    const std::uint32_t sy = dy + (kh - 1 - ky);
                    const std::uint8_t v = (std::uint8_t)im.at(sx, sy);
                    if (v > best) best = v;
                }
            }
            im.at(dx, dy) = (Ternary)best;
        }
    }
    return PixelIndex{0, 0};
}

namespace {
const std::int32_t kEdtInf = 1000000000;

/* 1-D squared Euclidean distance transform (Felzenszwalb & Huttenlocher). */
void edt_1d(const std::int32_t *f, int n, std::int32_t *d,
            std::vector<int> &v, std::vector<double> &z) {
    int k = 0;
    v[0] = 0;
    z[0] = -1e300;
    z[1] = 1e300;
    for (int q = 1; q < n; ++q) {
        int p = v[k];
        double s = ((double)(f[q] + (double)q * q) - (double)(f[p] + (double)p * p)) / (2.0 * (q - p));
        while (k > 0 && s <= z[k]) {
            --k;
            p = v[k];
            s = ((double)(f[q] + (double)q * q) - (double)(f[p] + (double)p * p)) / (2.0 * (q - p));
        }
        ++k;
        v[k] = q;
        z[k] = s;
        z[k + 1] = 1e300;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[k + 1] < (double)q) ++k;
        const int p = v[k];
        const double val = (double)(q - p) * (q - p) + (double)f[p];
        d[q] = val >= (double)kEdtInf ? kEdtInf : (std::int32_t)val;
    }
}

std::vector<std::int32_t> edt2(const std::vector<std::uint8_t> &mask, int W, int H) {
    std::vector<std::int32_t> hdist((std::size_t)W * H, kEdtInf);
    std::vector<std::int32_t> f((std::size_t)std::max(W, H)), d((std::size_t)std::max(W, H));
    std::vector<int> v((std::size_t)std::max(W, H) + 1);
    std::vector<double> z((std::size_t)std::max(W, H) + 2);
    for (int y = 0; y < H; ++y) {
        const std::uint8_t *row = mask.data() + (std::size_t)y * W;
        for (int x = 0; x < W; ++x) f[x] = row[x] ? 0 : kEdtInf;
        edt_1d(f.data(), W, d.data(), v, z);
        std::memcpy(hdist.data() + (std::size_t)y * W, d.data(), (std::size_t)W * sizeof(std::int32_t));
    }
    std::vector<std::int32_t> out((std::size_t)W * H, kEdtInf);
    for (int x = 0; x < W; ++x) {
        for (int y = 0; y < H; ++y) f[y] = hdist[(std::size_t)y * W + x];
        edt_1d(f.data(), H, d.data(), v, z);
        for (int y = 0; y < H; ++y) out[(std::size_t)y * W + x] = d[y];
    }
    return out;
}
} // namespace

void dilate_and_crop_disk(TernaryImage &im, double radius) {
    if (radius <= 0.0) return;
    const int W = (int)im.w, H = (int)im.h;
    const int mid = (int)std::floor(radius + 0.5);
    const int ow = W - 2 * mid, oh = H - 2 * mid;
    if (ow < 1 || oh < 1) return;
    const double lim2 = (radius + 0.5) * (radius + 0.5);
    std::vector<std::uint8_t> mt((std::size_t)W * H, 0), mu((std::size_t)W * H, 0);
    for (std::size_t p = 0; p < im.px.size(); ++p) {
        if (im.px[p] == Ternary::True) mt[p] = 1;
        else if (im.px[p] == Ternary::Uncertain) mu[p] = 1;
    }
    const std::vector<std::int32_t> dt = edt2(mt, W, H);
    const std::vector<std::int32_t> du = edt2(mu, W, H);
    for (int y = 0; y < oh; ++y) {
        for (int x = 0; x < ow; ++x) {
            const std::size_t q = (std::size_t)(y + mid) * W + (std::size_t)(x + mid);
            Ternary t;
            if ((double)dt[q] <= lim2) t = Ternary::True;
            else if ((double)du[q] <= lim2) t = Ternary::Uncertain;
            else t = Ternary::False;
            im.at((std::uint32_t)x, (std::uint32_t)y) = t;
        }
    }
}

std::vector<std::uint8_t> resize_triangle_rgb8(const std::vector<std::uint8_t> &src,
                                               std::uint32_t sw, std::uint32_t sh,
                                               std::uint32_t dw, std::uint32_t dh) {
    return resize_triangle_impl<std::uint8_t, 3>(src, sw, sh, dw, dh);
}
std::vector<std::uint16_t> resize_triangle_luma_a16(const std::vector<std::uint16_t> &src,
                                                    std::uint32_t sw, std::uint32_t sh,
                                                    std::uint32_t dw, std::uint32_t dh) {
    return resize_triangle_impl<std::uint16_t, 2>(src, sw, sh, dw, dh);
}

std::vector<std::uint8_t> crop_rgb8(const std::vector<std::uint8_t> &src,
                                    std::uint32_t sw, std::uint32_t sh,
                                    std::uint32_t x, std::uint32_t y,
                                    std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint8_t> out((std::size_t)w * h * 3, 0);
    for (std::uint32_t j = 0; j < h; ++j) {
        for (std::uint32_t i = 0; i < w; ++i) {
            const std::size_t s = ((std::size_t)(y + j) * sw + (x + i)) * 3;
            const std::size_t d = ((std::size_t)j * w + i) * 3;
            out[d] = src[s]; out[d + 1] = src[s + 1]; out[d + 2] = src[s + 2];
        }
    }
    return out;
}
std::vector<std::uint16_t> crop_luma_a16(const std::vector<std::uint16_t> &src,
                                         std::uint32_t sw, std::uint32_t sh,
                                         std::uint32_t x, std::uint32_t y,
                                         std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint16_t> out((std::size_t)w * h * 2, 0);
    for (std::uint32_t j = 0; j < h; ++j) {
        for (std::uint32_t i = 0; i < w; ++i) {
            const std::size_t s = ((std::size_t)(y + j) * sw + (x + i)) * 2;
            const std::size_t d = ((std::size_t)j * w + i) * 2;
            out[d] = src[s]; out[d + 1] = src[s + 1];
        }
    }
    return out;
}

bool encode_png_rgb8(const std::vector<std::uint8_t> &px, std::uint32_t w, std::uint32_t h,
                     std::vector<std::uint8_t> &out) {
    if (px.size() != (std::size_t)w * h * 3) return false;
    return encode_png_raw(px, w, h, 2, 8, out);
}

bool encode_png_luma_a16(const std::vector<std::uint16_t> &px, std::uint32_t w, std::uint32_t h,
                         std::vector<std::uint8_t> &out) {
    if (px.size() != (std::size_t)w * h * 2) return false;
    std::vector<std::uint8_t> raw((std::size_t)w * h * 4);
    for (std::size_t i = 0; i < px.size(); ++i) {
        raw[2 * i] = (std::uint8_t)(px[i] >> 8);
        raw[2 * i + 1] = (std::uint8_t)px[i];
    }
    return encode_png_raw(raw, w, h, 4, 16, out);
}

} // namespace gp
