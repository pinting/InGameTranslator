#pragma once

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

// Encodes raw top-to-bottom pixel data into a standard 24-bit uncompressed BMP
// (compatible with EasyOCR / OpenCV cv2.imdecode / Pillow / Windows WIC).
std::vector<uint8_t> EncodeBMP24(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t row_pitch_bytes,
    PixelFormat format);

} // namespace igt
