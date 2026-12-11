#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include "font_atlas.h"
#include "logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace igt {

namespace {

// Compact 8x8 monochrome bitmap font for ASCII 32..126 (public domain 8x8 font).
// Used only as a zero-dependency fallback when no system TTF font is installed.
const uint8_t kFallbackFont8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, // '!'
    {0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, // '#'
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, // '$'
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, // '%'
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, // '&'
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, // '''
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, // '('
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, // ')'
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, // '*'
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // ','
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // '.'
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, // '/'
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, // '0'
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, // '1'
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, // '2'
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, // '3'
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, // '4'
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, // '5'
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, // '6'
    {0x7E,0x66,0x0C,0x18,0x18,0x18,0x18,0x00}, // '7'
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, // '8'
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, // '9'
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, // ':'
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, // ';'
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, // '<'
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, // '='
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, // '>'
    {0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00}, // '?'
    {0x3C,0x66,0x6E,0x6E,0x60,0x62,0x3C,0x00}, // '@'
    {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, // 'A'
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, // 'B'
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, // 'C'
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, // 'D'
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}, // 'E'
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}, // 'F'
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, // 'G'
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, // 'H'
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'I'
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, // 'J'
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, // 'K'
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, // 'L'
    {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, // 'M'
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, // 'N'
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, // 'O'
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, // 'P'
    {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, // 'Q'
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, // 'R'
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, // 'S'
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, // 'T'
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, // 'U'
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, // 'V'
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, // 'W'
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, // 'X'
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, // 'Y'
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, // 'Z'
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, // '['
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, // '\'
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, // ']'
    {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}, // '_'
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, // 'a'
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, // 'b'
    {0x00,0x00,0x3C,0x60,0x60,0x60,0x3C,0x00}, // 'c'
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, // 'd'
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, // 'e'
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, // 'f'
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, // 'g'
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, // 'h'
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, // 'i'
    {0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0x6C,0x38}, // 'j'
    {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}, // 'k'
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'l'
    {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, // 'm'
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, // 'n'
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, // 'o'
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, // 'p'
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, // 'q'
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, // 'r'
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, // 's'
    {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}, // 't'
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, // 'u'
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, // 'v'
    {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, // 'w'
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, // 'x'
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, // 'y'
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, // 'z'
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, // '{'
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // '|'
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, // '}'
    {0x3B,0x6E,0x00,0x00,0x00,0x00,0x00,0x00}, // '~'
};

std::vector<std::string> DefaultFontCandidates() {
#ifdef _WIN32
    return {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\consola.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\tahoma.ttf",
    };
#else
    return {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/truetype/inter/Inter-SemiBold.ttf",
    };
#endif
}

} // namespace

uint32_t NextUtf8Codepoint(const char*& ptr, const char* end) {
    if (ptr >= end) return 0;
    uint8_t c0 = static_cast<uint8_t>(*ptr++);
    if (c0 < 0x80) {
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && ptr < end) {
        uint8_t c1 = static_cast<uint8_t>(*ptr++);
        return ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
    }
    if ((c0 & 0xF0) == 0xE0 && ptr + 1 < end) {
        uint8_t c1 = static_cast<uint8_t>(*ptr++);
        uint8_t c2 = static_cast<uint8_t>(*ptr++);
        return ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
    }
    if ((c0 & 0xF8) == 0xF0 && ptr + 2 < end) {
        uint8_t c1 = static_cast<uint8_t>(*ptr++);
        uint8_t c2 = static_cast<uint8_t>(*ptr++);
        uint8_t c3 = static_cast<uint8_t>(*ptr++);
        return ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
    }
    return '?';
}

FontAtlas::FontAtlas() = default;

FontAtlas::~FontAtlas() {
    if (stb_font_info_) {
        delete static_cast<stbtt_fontinfo*>(stb_font_info_);
        stb_font_info_ = nullptr;
    }
}

bool FontAtlas::Init(const std::string& preferred_font_path, float bake_pixel_height) {
    bake_height_ = std::clamp(bake_pixel_height, 14.0f, 96.0f);
    pixels_.assign(static_cast<size_t>(kAtlasWidth) * kAtlasHeight, 0);
    glyphs_.clear();
    pack_x_ = 8;
    pack_y_ = 1;
    shelf_h_ = 0;

    // Reserve a solid 4x4 white block in top-left for colored quads/backdrops.
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            pixels_[static_cast<size_t>(y) * kAtlasWidth + static_cast<size_t>(x)] = 255;
        }
    }

    bool loaded = false;
    if (!preferred_font_path.empty()) {
        loaded = LoadTtfFile(preferred_font_path);
        if (!loaded) {
            IGT_LOG_WARN("Failed to load configured font '%s', trying system defaults", preferred_font_path.c_str());
        }
    }

    if (!loaded) {
        for (const auto& candidate : DefaultFontCandidates()) {
            if (LoadTtfFile(candidate)) {
                loaded = true;
                IGT_LOG_INFO("Loaded system TTF font: %s", candidate.c_str());
                break;
            }
        }
    }

    if (!loaded) {
        IGT_LOG_INFO("No system TTF font found; using embedded bitmap fallback font");
        InitBitmapFallback();
    } else {
        // Pre-bake ASCII 32..126 and Latin-1 Supplement 160..255 (covers Spanish, French, German, etc.)
        for (uint32_t cp = 32; cp <= 126; ++cp) {
            RasterizeGlyph(cp);
        }
        for (uint32_t cp = 160; cp <= 255; ++cp) {
            RasterizeGlyph(cp);
        }
    }

    ++version_;
    return true;
}

bool FontAtlas::LoadTtfFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return false;
    std::streamsize size = file.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024) return false;
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) return false;

    auto* info = new stbtt_fontinfo();
    int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
    if (offset < 0 || !stbtt_InitFont(info, data.data(), offset)) {
        delete info;
        return false;
    }

    if (stb_font_info_) {
        delete static_cast<stbtt_fontinfo*>(stb_font_info_);
    }
    stb_font_info_ = info;
    ttf_data_ = std::move(data);
    using_ttf_ = true;

    ttf_scale_ = stbtt_ScaleForPixelHeight(info, bake_height_);
    int asc = 0, desc = 0, line_gap = 0;
    stbtt_GetFontVMetrics(info, &asc, &desc, &line_gap);
    ascent_ = static_cast<float>(asc) * ttf_scale_;
    descent_ = static_cast<float>(desc) * ttf_scale_;
    line_height_ = static_cast<float>(asc - desc + line_gap) * ttf_scale_;
    if (line_height_ <= 1.0f) line_height_ = bake_height_;
    return true;
}

void FontAtlas::InitBitmapFallback() {
    using_ttf_ = false;
    constexpr int kScale = 3; // 8x8 -> 24x24 crisp glyphs
    constexpr int kGlyphW = 8 * kScale;
    constexpr int kGlyphH = 8 * kScale;
    bake_height_ = static_cast<float>(kGlyphH);
    ascent_ = static_cast<float>(kGlyphH) * 0.85f;
    descent_ = -static_cast<float>(kGlyphH) * 0.15f;
    line_height_ = static_cast<float>(kGlyphH);

    for (uint32_t cp = 32; cp <= 126; ++cp) {
        int gx = 0, gy = 0;
        if (!AllocateRect(kGlyphW, kGlyphH, gx, gy)) break;
        const uint8_t* rows = kFallbackFont8x8[cp - 32];
        for (int r = 0; r < 8; ++r) {
            uint8_t bits = rows[r];
            for (int c = 0; c < 8; ++c) {
                uint8_t val = (bits & (0x80u >> c)) ? 255 : 0;
                for (int sy = 0; sy < kScale; ++sy) {
                    for (int sx = 0; sx < kScale; ++sx) {
                        int px = gx + c * kScale + sx;
                        int py = gy + r * kScale + sy;
                        pixels_[static_cast<size_t>(py) * kAtlasWidth + static_cast<size_t>(px)] = val;
                    }
                }
            }
        }

        GlyphInfo g{};
        g.u0 = static_cast<float>(gx) / static_cast<float>(kAtlasWidth);
        g.v0 = static_cast<float>(gy) / static_cast<float>(kAtlasHeight);
        g.u1 = static_cast<float>(gx + kGlyphW) / static_cast<float>(kAtlasWidth);
        g.v1 = static_cast<float>(gy + kGlyphH) / static_cast<float>(kAtlasHeight);
        g.xoff = 0.0f;
        g.yoff = -ascent_;
        g.width = static_cast<float>(kGlyphW);
        g.height = static_cast<float>(kGlyphH);
        g.advance = static_cast<float>(kGlyphW);
        glyphs_[cp] = g;
    }
}

bool FontAtlas::AllocateRect(int w, int h, int& out_x, int& out_y) {
    const int pad = 2;
    if (pack_x_ + w + pad >= static_cast<int>(kAtlasWidth)) {
        pack_x_ = 1;
        pack_y_ += shelf_h_ + pad;
        shelf_h_ = 0;
    }
    if (pack_y_ + h + pad >= static_cast<int>(kAtlasHeight)) {
        return false;
    }
    out_x = pack_x_;
    out_y = pack_y_;
    pack_x_ += w + pad;
    shelf_h_ = std::max(shelf_h_, h);
    return true;
}

bool FontAtlas::RasterizeGlyph(uint32_t codepoint) {
    if (!using_ttf_ || !stb_font_info_) return false;
    if (glyphs_.find(codepoint) != glyphs_.end()) return true;

    auto* info = static_cast<stbtt_fontinfo*>(stb_font_info_);
    int glyph_idx = stbtt_FindGlyphIndex(info, static_cast<int>(codepoint));
    if (glyph_idx == 0 && codepoint != '?') {
        glyph_idx = stbtt_FindGlyphIndex(info, '?');
    }

    int adv_width = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(info, glyph_idx, &adv_width, &lsb);

    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(info, glyph_idx, ttf_scale_, ttf_scale_, &x0, &y0, &x1, &y1);
    int w = x1 - x0;
    int h = y1 - y0;

    GlyphInfo g{};
    g.advance = static_cast<float>(adv_width) * ttf_scale_;
    g.xoff = static_cast<float>(x0);
    g.yoff = static_cast<float>(y0);
    g.width = static_cast<float>(w);
    g.height = static_cast<float>(h);

    if (w > 0 && h > 0) {
        int gx = 0, gy = 0;
        if (!AllocateRect(w, h, gx, gy)) {
            return false;
        }
        stbtt_MakeGlyphBitmap(
            info,
            pixels_.data() + static_cast<size_t>(gy) * kAtlasWidth + static_cast<size_t>(gx),
            w,
            h,
            static_cast<int>(kAtlasWidth),
            ttf_scale_,
            ttf_scale_,
            glyph_idx);

        g.u0 = static_cast<float>(gx) / static_cast<float>(kAtlasWidth);
        g.v0 = static_cast<float>(gy) / static_cast<float>(kAtlasHeight);
        g.u1 = static_cast<float>(gx + w) / static_cast<float>(kAtlasWidth);
        g.v1 = static_cast<float>(gy + h) / static_cast<float>(kAtlasHeight);
        ++version_;
    }

    glyphs_[codepoint] = g;
    return true;
}

void FontAtlas::EnsureGlyphsForString(const std::string& utf8_text) {
    const char* p = utf8_text.data();
    const char* end = p + utf8_text.size();
    while (p < end) {
        uint32_t cp = NextUtf8Codepoint(p, end);
        if (cp >= 32 && glyphs_.find(cp) == glyphs_.end()) {
            if (using_ttf_) {
                RasterizeGlyph(cp);
            }
        }
    }
}

const GlyphInfo& FontAtlas::GetGlyph(uint32_t codepoint) {
    auto it = glyphs_.find(codepoint);
    if (it != glyphs_.end()) return it->second;

    if (using_ttf_ && RasterizeGlyph(codepoint)) {
        return glyphs_[codepoint];
    }

    // Fallback to ASCII '?' or space
    auto q = glyphs_.find('?');
    if (q != glyphs_.end()) return q->second;
    static GlyphInfo empty{};
    return empty;
}

TextMetrics FontAtlas::MeasureText(const std::string& utf8_text, float target_pixel_height) {
    EnsureGlyphsForString(utf8_text);
    const float scale = (bake_height_ > 0.0f) ? (target_pixel_height / bake_height_) : 1.0f;
    float width = 0.0f;
    const char* p = utf8_text.data();
    const char* end = p + utf8_text.size();
    while (p < end) {
        uint32_t cp = NextUtf8Codepoint(p, end);
        if (cp == '\n' || cp == '\r') continue;
        const GlyphInfo& g = GetGlyph(cp);
        width += g.advance * scale;
    }
    return {width, line_height_ * scale};
}

} // namespace igt
