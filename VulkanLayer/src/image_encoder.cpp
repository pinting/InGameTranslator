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
            // Subnormal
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
    // Gentle Reinhard tonemap for HDR values > 1.0, preserve SDR values closely
    float mapped = v > 1.0f ? (v / (1.0f + v)) * 2.0f : v;
    mapped = std::clamp(mapped, 0.0f, 1.0f);
    float srgb = (mapped <= 0.0031308f)
        ? (mapped * 12.92f)
        : (1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f);
    int b = static_cast<int>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
    return static_cast<uint8_t>(std::clamp(b, 0, 255));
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
    constexpr size_t kFileHeaderSize = 14;
    constexpr size_t kInfoHeaderSize = 40;
    constexpr size_t kHeaderTotal = kFileHeaderSize + kInfoHeaderSize;

    std::vector<uint8_t> out(kHeaderTotal + pixel_data_size, 0);

    // BITMAPFILEHEADER
    out[0] = 'B';
    out[1] = 'M';
    WriteU32LE(&out[2], static_cast<uint32_t>(out.size()));
    WriteU32LE(&out[10], static_cast<uint32_t>(kHeaderTotal));

    // BITMAPINFOHEADER (bottom-up positive height for maximum compatibility)
    WriteU32LE(&out[14], static_cast<uint32_t>(kInfoHeaderSize));
    WriteU32LE(&out[18], width);
    WriteU32LE(&out[22], height);
    WriteU16LE(&out[26], 1);  // planes
    WriteU16LE(&out[28], 24); // 24-bit BGR
    WriteU32LE(&out[30], 0);  // BI_RGB
    WriteU32LE(&out[34], static_cast<uint32_t>(pixel_data_size));
    WriteU32LE(&out[38], 2835); // 72 DPI
    WriteU32LE(&out[42], 2835);

    uint8_t* dst_base = out.data() + kHeaderTotal;

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src_row = pixels + static_cast<size_t>(y) * row_pitch_bytes;
        uint8_t* dst_row = dst_base + static_cast<size_t>(height - 1u - y) * bmp_row_stride;

        switch (format) {
            case PixelFormat::BGRA8:
                for (uint32_t x = 0; x < width; ++x) {
                    const uint8_t* p = src_row + static_cast<size_t>(x) * 4u;
                    dst_row[x * 3 + 0] = p[0]; // B
                    dst_row[x * 3 + 1] = p[1]; // G
                    dst_row[x * 3 + 2] = p[2]; // R
                }
                break;

            case PixelFormat::RGBA8:
                for (uint32_t x = 0; x < width; ++x) {
                    const uint8_t* p = src_row + static_cast<size_t>(x) * 4u;
                    dst_row[x * 3 + 0] = p[2]; // B
                    dst_row[x * 3 + 1] = p[1]; // G
                    dst_row[x * 3 + 2] = p[0]; // R
                }
                break;

            case PixelFormat::A2B10G10R10:
                for (uint32_t x = 0; x < width; ++x) {
                    uint32_t v = 0;
                    std::memcpy(&v, src_row + static_cast<size_t>(x) * 4u, 4);
                    uint8_t r = static_cast<uint8_t>(((v >> 0) & 0x3FFu) * 255u / 1023u);
                    uint8_t g = static_cast<uint8_t>(((v >> 10) & 0x3FFu) * 255u / 1023u);
                    uint8_t b = static_cast<uint8_t>(((v >> 20) & 0x3FFu) * 255u / 1023u);
                    dst_row[x * 3 + 0] = b;
                    dst_row[x * 3 + 1] = g;
                    dst_row[x * 3 + 2] = r;
                }
                break;

            case PixelFormat::A2R10G10B10:
                for (uint32_t x = 0; x < width; ++x) {
                    uint32_t v = 0;
                    std::memcpy(&v, src_row + static_cast<size_t>(x) * 4u, 4);
                    uint8_t b = static_cast<uint8_t>(((v >> 0) & 0x3FFu) * 255u / 1023u);
                    uint8_t g = static_cast<uint8_t>(((v >> 10) & 0x3FFu) * 255u / 1023u);
                    uint8_t r = static_cast<uint8_t>(((v >> 20) & 0x3FFu) * 255u / 1023u);
                    dst_row[x * 3 + 0] = b;
                    dst_row[x * 3 + 1] = g;
                    dst_row[x * 3 + 2] = r;
                }
                break;

            case PixelFormat::RGBA16F:
                for (uint32_t x = 0; x < width; ++x) {
                    uint16_t h[4];
                    std::memcpy(h, src_row + static_cast<size_t>(x) * 8u, 8);
                    dst_row[x * 3 + 0] = LinearHdrToSrgbByte(HalfToFloat(h[2])); // B
                    dst_row[x * 3 + 1] = LinearHdrToSrgbByte(HalfToFloat(h[1])); // G
                    dst_row[x * 3 + 2] = LinearHdrToSrgbByte(HalfToFloat(h[0])); // R
                }
                break;
        }
    }

    return out;
}

} // namespace igt
