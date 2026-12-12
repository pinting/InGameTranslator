#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace igt {

enum class PixelFormat {
    RGBA8,
    BGRA8,
    A2B10G10R10,
    A2R10G10B10,
    RGBA16F,
};

constexpr size_t BytesPerPixel(PixelFormat format) {
    return format == PixelFormat::RGBA16F ? 8 : 4;
}

struct RawBgrFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgr24;
};

constexpr uint32_t kDiffGridW = 64;
constexpr uint32_t kDiffGridH = 36;
using FrameDiffGrid = std::array<uint8_t, kDiffGridW * kDiffGridH>;

// Encodes top-to-bottom pixel data into an uncompressed 24-bit BMP (debug dumps).
std::vector<uint8_t> EncodeBMP24(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format);

// Converts top-to-bottom pixel data into tight BGR24 bytes, nearest-neighbour downscaled
// to max_width (0 = keep size). This is the wire format the server expects.
RawBgrFrame EncodeRawBGR24(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format,
    uint32_t max_width = 0);

// Samples a 64x36 luminance thumbnail used to detect unchanged frames.
FrameDiffGrid ComputeFrameDiffGrid(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format);

// Returns the mean absolute luminance difference (0..255) between two frame grids.
float ComputeFrameGridDiff(const FrameDiffGrid& a, const FrameDiffGrid& b);

} // namespace igt
