#include "image_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace igt {

namespace {

inline void WriteU16LE(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

inline void WriteU32LE(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

inline float HalfToFloat(uint16_t h) {
    uint32_t sign = (h >> 15) & 0x1;
    uint32_t exp = (h >> 10) & 0x1F;
    uint32_t mant = h & 0x3FF;
    uint32_t f_bits = 0;

    if (exp == 0) {
        if (mant == 0) {
            f_bits = sign << 31;
        } else {
            float val = static_cast<float>(mant) / 1024.0f * (1.0f / 16384.0f);
            return sign ? -val : val;
        }
    } else if (exp == 31) {
        f_bits = (sign << 31) | 0x7F800000u | (mant << 13);
    } else {
        f_bits = (sign << 31) | ((exp + 112) << 23) | (mant << 13);
    }

    float f = 0.0f;
    std::memcpy(&f, &f_bits, sizeof(f));
    return f;
}

inline uint8_t LinearHdrToSrgbByte(float v) {
    if (!std::isfinite(v) || v <= 0.0f) return 0;
    float mapped = v > 1.0f ? (v / (1.0f + v)) * 2.0f : v;
    mapped = std::clamp(mapped, 0.0f, 1.0f);
    float srgb = (mapped <= 0.0031308f)
        ? (mapped * 12.92f)
        : (1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f);
    int b = static_cast<int>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
    return static_cast<uint8_t>(std::clamp(b, 0, 255));
}

inline void ReadPixelBGR(const uint8_t* p, PixelFormat format, uint8_t& b, uint8_t& g, uint8_t& r) {
    switch (format) {
        case PixelFormat::BGRA8:
            b = p[0]; g = p[1]; r = p[2];
            break;
        case PixelFormat::RGBA8:
            r = p[0]; g = p[1]; b = p[2];
            break;
        case PixelFormat::A2B10G10R10: {
            uint32_t v = 0;
            std::memcpy(&v, p, 4);
            r = static_cast<uint8_t>(((v >> 0) & 0x3FFu) * 255u / 1023u);
            g = static_cast<uint8_t>(((v >> 10) & 0x3FFu) * 255u / 1023u);
            b = static_cast<uint8_t>(((v >> 20) & 0x3FFu) * 255u / 1023u);
            break;
        }
        case PixelFormat::A2R10G10B10: {
            uint32_t v = 0;
            std::memcpy(&v, p, 4);
            b = static_cast<uint8_t>(((v >> 0) & 0x3FFu) * 255u / 1023u);
            g = static_cast<uint8_t>(((v >> 10) & 0x3FFu) * 255u / 1023u);
            r = static_cast<uint8_t>(((v >> 20) & 0x3FFu) * 255u / 1023u);
            break;
        }
        case PixelFormat::RGBA16F: {
            uint16_t h[4];
            std::memcpy(h, p, 8);
            r = LinearHdrToSrgbByte(HalfToFloat(h[0]));
            g = LinearHdrToSrgbByte(HalfToFloat(h[1]));
            b = LinearHdrToSrgbByte(HalfToFloat(h[2]));
            break;
        }
    }
}

} // namespace

std::vector<uint8_t> EncodeBMP24(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format) {
    if (!pixels || width == 0 || height == 0) {
        return {};
    }

    const size_t min_bpp = (format == PixelFormat::RGBA16F) ? 8 : 4;
    if (row_pitch_bytes < static_cast<size_t>(width) * min_bpp) {
        row_pitch_bytes = static_cast<size_t>(width) * min_bpp;
    }

    const size_t bmp_row_stride = (static_cast<size_t>(width) * 3u + 3u) & ~static_cast<size_t>(3u);
    const size_t pixel_data_size = bmp_row_stride * static_cast<size_t>(height);
    constexpr size_t kHeaderTotal = 54;

    std::vector<uint8_t> out(kHeaderTotal + pixel_data_size, 0);

    out[0] = 'B';
    out[1] = 'M';
    WriteU32LE(&out[2], static_cast<uint32_t>(out.size()));
    WriteU32LE(&out[10], static_cast<uint32_t>(kHeaderTotal));

    WriteU32LE(&out[14], 40);
    WriteU32LE(&out[18], width);
    WriteU32LE(&out[22], height);
    WriteU16LE(&out[26], 1);
    WriteU16LE(&out[28], 24);
    WriteU32LE(&out[30], 0);
    WriteU32LE(&out[34], static_cast<uint32_t>(pixel_data_size));
    WriteU32LE(&out[38], 2835);
    WriteU32LE(&out[42], 2835);

    uint8_t* dst_base = out.data() + kHeaderTotal;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src_row = pixels + static_cast<size_t>(y) * row_pitch_bytes;
        uint8_t* dst_row = dst_base + static_cast<size_t>(height - 1u - y) * bmp_row_stride;
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t b = 0, g = 0, r = 0;
            ReadPixelBGR(src_row + static_cast<size_t>(x) * min_bpp, format, b, g, r);
            dst_row[x * 3 + 0] = b;
            dst_row[x * 3 + 1] = g;
            dst_row[x * 3 + 2] = r;
        }
    }

    return out;
}

RawBgrFrame EncodeRawBGR24(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format,
    uint32_t max_width) {
    RawBgrFrame frame;
    if (!pixels || width == 0 || height == 0) return frame;

    const size_t bpp = (format == PixelFormat::RGBA16F) ? 8 : 4;
    if (row_pitch_bytes < static_cast<size_t>(width) * bpp) {
        row_pitch_bytes = static_cast<size_t>(width) * bpp;
    }

    uint32_t dst_w = width;
    uint32_t dst_h = height;
    if (max_width > 0 && width > max_width) {
        dst_w = max_width;
        dst_h = std::max(1u, static_cast<uint32_t>((static_cast<uint64_t>(height) * dst_w) / width));
    }

    frame.width = dst_w;
    frame.height = dst_h;
    frame.bgr24.resize(static_cast<size_t>(dst_w) * dst_h * 3u);

    for (uint32_t y = 0; y < dst_h; ++y) {
        uint32_t sy = (dst_h == height) ? y : static_cast<uint32_t>((static_cast<uint64_t>(y) * height) / dst_h);
        const uint8_t* src_row = pixels + static_cast<size_t>(sy) * row_pitch_bytes;
        uint8_t* dst_row = frame.bgr24.data() + static_cast<size_t>(y) * dst_w * 3u;

        if (dst_w == width && format == PixelFormat::BGRA8) {
            for (uint32_t x = 0; x < dst_w; ++x) {
                const uint8_t* p = src_row + static_cast<size_t>(x) * 4u;
                dst_row[x * 3 + 0] = p[0];
                dst_row[x * 3 + 1] = p[1];
                dst_row[x * 3 + 2] = p[2];
            }
        } else {
            for (uint32_t x = 0; x < dst_w; ++x) {
                uint32_t sx = (dst_w == width) ? x : static_cast<uint32_t>((static_cast<uint64_t>(x) * width) / dst_w);
                uint8_t b = 0, g = 0, r = 0;
                ReadPixelBGR(src_row + static_cast<size_t>(sx) * bpp, format, b, g, r);
                dst_row[x * 3 + 0] = b;
                dst_row[x * 3 + 1] = g;
                dst_row[x * 3 + 2] = r;
            }
        }
    }

    return frame;
}

FrameDiffGrid ComputeFrameDiffGrid(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format) {
    FrameDiffGrid grid{};
    if (!pixels || width == 0 || height == 0) return grid;

    const size_t bpp = (format == PixelFormat::RGBA16F) ? 8 : 4;
    if (row_pitch_bytes < static_cast<size_t>(width) * bpp) {
        row_pitch_bytes = static_cast<size_t>(width) * bpp;
    }

    for (uint32_t gy = 0; gy < kDiffGridH; ++gy) {
        uint32_t sy = static_cast<uint32_t>(((static_cast<uint64_t>(gy) * 2u + 1u) * height) / (kDiffGridH * 2u));
        sy = std::min(sy, height - 1u);
        const uint8_t* src_row = pixels + static_cast<size_t>(sy) * row_pitch_bytes;
        for (uint32_t gx = 0; gx < kDiffGridW; ++gx) {
            uint32_t sx = static_cast<uint32_t>(((static_cast<uint64_t>(gx) * 2u + 1u) * width) / (kDiffGridW * 2u));
            sx = std::min(sx, width - 1u);
            uint8_t b = 0, g = 0, r = 0;
            ReadPixelBGR(src_row + static_cast<size_t>(sx) * bpp, format, b, g, r);
            // Rec.601 luma approximation
            uint32_t luma = (77u * r + 150u * g + 29u * b) >> 8;
            grid[gy * kDiffGridW + gx] = static_cast<uint8_t>(luma);
        }
    }
    return grid;
}

float ComputeFrameGridDiff(const FrameDiffGrid& a, const FrameDiffGrid& b) {
    uint64_t sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        int d = static_cast<int>(a[i]) - static_cast<int>(b[i]);
        sum += static_cast<uint64_t>(d < 0 ? -d : d);
    }
    return static_cast<float>(sum) / static_cast<float>(a.size());
}

} // namespace igt
