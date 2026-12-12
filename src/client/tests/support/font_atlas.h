#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace igt {

struct GlyphInfo {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    float xoff = 0.0f;
    float yoff = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float advance = 0.0f;
};

struct TextMetrics {
    float width = 0.0f;
    float height = 0.0f;
};

// Decodes next UTF-8 codepoint from [ptr, end), advancing ptr.
uint32_t NextUtf8Codepoint(const char*& ptr, const char* end);

class FontAtlas {
public:
    static constexpr uint32_t kAtlasWidth = 1024;
    static constexpr uint32_t kAtlasHeight = 1024;

    FontAtlas();
    ~FontAtlas();

    // Loads a TTF/OTF font from path (or discovers a system font if path is empty).
    // Always succeeds by falling back to an embedded crisp bitmap font if no TTF is found.
    bool Init(const std::string& preferred_font_path, float bake_pixel_height = 36.0f);

    // Ensures all codepoints in the UTF-8 string are present in the atlas.
    void EnsureGlyphsForString(const std::string& utf8_text);

    // Looks up glyph info (rasterizes dynamically if needed).
    const GlyphInfo& GetGlyph(uint32_t codepoint);

    // Measures single-line UTF-8 text at the given pixel height.
    TextMetrics MeasureText(const std::string& utf8_text, float target_pixel_height);

    uint32_t Width() const { return kAtlasWidth; }
    uint32_t Height() const { return kAtlasHeight; }
    const std::vector<uint8_t>& Pixels() const { return pixels_; }
    uint64_t Version() const { return version_; }
    float BakePixelHeight() const { return bake_height_; }
    float Ascent() const { return ascent_; }
    float LineHeight() const { return line_height_; }
    bool UsingTtf() const { return using_ttf_; }

    // UV coordinate of the solid 4x4 white block in the top-left of the atlas.
    float SolidWhiteU() const { return 1.5f / static_cast<float>(kAtlasWidth); }
    float SolidWhiteV() const { return 1.5f / static_cast<float>(kAtlasHeight); }

private:
    bool LoadTtfFile(const std::string& path);
    void InitBitmapFallback();
    bool RasterizeGlyph(uint32_t codepoint);
    bool AllocateRect(int w, int h, int& out_x, int& out_y);

    std::vector<uint8_t> pixels_;
    std::unordered_map<uint32_t, GlyphInfo> glyphs_;
    std::vector<uint8_t> ttf_data_;
    void* stb_font_info_ = nullptr; // stbtt_fontinfo*

    bool using_ttf_ = false;
    float bake_height_ = 36.0f;
    float ttf_scale_ = 1.0f;
    float ascent_ = 28.0f;
    float descent_ = -8.0f;
    float line_height_ = 36.0f;

    int pack_x_ = 8;
    int pack_y_ = 1;
    int shelf_h_ = 0;
    uint64_t version_ = 0;
};

} // namespace igt
