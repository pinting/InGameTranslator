#include "overlay.h"

#include "logger.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace igt {

namespace {

constexpr ImU32 kShadowColor = IM_COL32(0, 0, 0, 220);
const ImVec4 kErrorColor(1.00f, 0.42f, 0.35f, 1.00f);

// A variation of the panel colour: same hue, with saturation scaled and brightness replaced.
ImVec4 Shade(uint32_t rgb, float saturation, float value, float alpha = 1.0f) {
    float h = 0.0f, s = 0.0f, v = 0.0f;
    ImGui::ColorConvertRGBtoHSV(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f,
                                h, s, v);
    ImVec4 out(0.0f, 0.0f, 0.0f, alpha);
    ImGui::ColorConvertHSVtoRGB(h, std::min(1.0f, s * saturation), value, out.x, out.y, out.z);
    return out;
}

ImU32 Backdrop(uint32_t rgb) { return ImGui::ColorConvertFloat4ToU32(Shade(rgb, 0.9f, 0.09f, 0.80f)); }

bool FileExists(const std::string& path) {
    return !path.empty() && std::ifstream(path).good();
}

std::string FindFont(const std::string& preferred) {
    if (FileExists(preferred)) return preferred;
    static const char* const kCandidates[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf", "C:\\Windows\\Fonts\\tahoma.ttf",
        "C:\\Windows\\Fonts\\msyh.ttc",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
#endif
    };
    for (const char* c : kCandidates) {
        if (FileExists(c)) return c;
    }
    return {};
}

const ImWchar* GlyphRanges(ImFontAtlas* atlas, const std::string& set) {
    static const ImWchar kLatin[] = {
        0x0020, 0x024F, // Basic Latin, Latin-1, Latin Extended-A/B
        0x0370, 0x03FF, // Greek
        0x0400, 0x052F, // Cyrillic
        0x1E00, 0x1EFF, // Latin Extended Additional (Vietnamese)
        0x2000, 0x206F, // General Punctuation
        0x20A0, 0x20CF, // Currency
        0,
    };
    if (set == "chinese") return atlas->GetGlyphRangesChineseSimplifiedCommon();
    if (set == "japanese") return atlas->GetGlyphRangesJapanese();
    if (set == "korean") return atlas->GetGlyphRangesKorean();
    if (set == "all") return atlas->GetGlyphRangesChineseFull();
    return kLatin;
}

void ApplyTheme(uint32_t rgb, float window_alpha) {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildRounding = 5.0f;
    st.FrameRounding = 4.0f;
    st.ScrollbarRounding = 6.0f;
    st.WindowPadding = ImVec2(10.0f, 8.0f);
    st.ItemSpacing = ImVec2(6.0f, 5.0f);
    st.ScrollbarSize = 10.0f;

    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg] = Shade(rgb, 0.8f, 0.12f, window_alpha);
    c[ImGuiCol_ChildBg] = Shade(rgb, 0.8f, 0.08f, 0.65f);
    c[ImGuiCol_Border] = Shade(rgb, 1.0f, 0.68f, 0.85f);
    c[ImGuiCol_Text] = Shade(rgb, 0.12f, 0.97f);
    c[ImGuiCol_TextDisabled] = Shade(rgb, 0.35f, 0.66f);
    c[ImGuiCol_Separator] = Shade(rgb, 1.0f, 0.50f, 0.55f);
    c[ImGuiCol_ScrollbarBg] = Shade(rgb, 0.8f, 0.07f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = Shade(rgb, 1.0f, 0.55f, 0.75f);
}

// ImGui colors are authored in sRGB. On sRGB render targets the GPU encodes again on write,
// which washes the UI out, so vertex colors are decoded to linear once per frame instead.
void LinearizeVertexColors(ImDrawData* dd) {
    static const std::array<uint8_t, 256> lut = [] {
        std::array<uint8_t, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const float c = static_cast<float>(i) / 255.0f;
            const float lin = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
            t[i] = static_cast<uint8_t>(std::lround(lin * 255.0f));
        }
        return t;
    }();
    for (ImDrawList* list : dd->CmdLists) {
        for (ImDrawVert& v : list->VtxBuffer) {
            const ImU32 c = v.col;
            v.col = (c & IM_COL32_A_MASK) | (ImU32(lut[(c >> IM_COL32_R_SHIFT) & 0xFF]) << IM_COL32_R_SHIFT) |
                    (ImU32(lut[(c >> IM_COL32_G_SHIFT) & 0xFF]) << IM_COL32_G_SHIFT) |
                    (ImU32(lut[(c >> IM_COL32_B_SHIFT) & 0xFF]) << IM_COL32_B_SHIFT);
        }
    }
}

const char* StatusLabel(const ClientSnapshot& snap, bool auto_scan, uint32_t rgb, ImVec4& color) {
    switch (snap.status) {
        case ClientStatus::Error: color = kErrorColor; return "ERROR";
        case ClientStatus::Busy: color = Shade(rgb, 0.45f, 1.00f); return "SCAN";
        default: break;
    }
    if (auto_scan) return color = Shade(rgb, 0.80f, 0.95f), "AUTO";
    return color = Shade(rgb, 0.30f, 0.70f), "PAUSED";
}

} // namespace

Overlay::Overlay(const char* backend_name)
    : backend_name_(backend_name),
      cfg_(LoadConfig()),
      mode_(cfg_.gui_mode),
      auto_scan_(cfg_.auto_scan) {
    IMGUI_CHECKVERSION();
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ctx_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx_);

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // never write imgui.ini into the game directory
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.BackendPlatformName = "igt";

    const std::string font = FindFont(cfg_.font_path);
    ImFontConfig font_cfg;
    font_cfg.OversampleH = 2;
    if (font.empty() || !io.Fonts->AddFontFromFileTTF(font.c_str(), cfg_.font_size, &font_cfg,
                                                      GlyphRanges(io.Fonts, cfg_.font_glyphs))) {
        font_cfg.SizePixels = std::max(13.0f, cfg_.font_size);
        io.Fonts->AddFontDefault(&font_cfg);
        IGT_LOG_WARN("No TrueType font found; using the built-in ImGui font");
    }
    ApplyTheme(cfg_.PanelColor(), cfg_.window_alpha);
    ImGui::SetCurrentContext(previous);

    input_ = std::make_unique<InputController>(cfg_);
    client_ = std::make_unique<TranslateClient>(cfg_);

    last_frame_ = std::chrono::steady_clock::now();
    last_capture_ = last_frame_ - std::chrono::milliseconds(cfg_.scan_interval_ms);
    IGT_LOG_INFO("%s overlay ready (server %s:%u, mode=%s, auto_scan=%d, font=%s)", backend_name_,
                 cfg_.server_host.c_str(), cfg_.server_port, GuiModeName(mode_), auto_scan_ ? 1 : 0,
                 font.empty() ? "built-in" : font.c_str());
}

Overlay::~Overlay() {
    client_.reset();
    input_.reset();
    if (ctx_) ImGui::DestroyContext(ctx_);
}

void Overlay::MakeCurrent() const {
    ImGui::SetCurrentContext(ctx_);
}

void Overlay::ClearAll() {
    client_->Clear();
    snap_ = client_->GetSnapshot();
    IGT_LOG_INFO("Cleared translation feed and overlay");
}

// Walks the window through the four screen corners, then moves on to the next GUI mode.
void Overlay::Cycle() {
    if (mode_ != GuiMode::Overlay && corner_ < 3) {
        ++corner_;
    } else {
        corner_ = 0;
        mode_ = NextGuiMode(mode_);
    }
    IGT_LOG_INFO("GUI mode: %s, corner %d", GuiModeName(mode_), corner_);
}

void Overlay::HandleInput() {
    const InputActions& a = actions_;
    if (a.cycle) Cycle();
    if (a.auto_on || a.auto_off) {
        auto_scan_ = a.auto_on;
        IGT_LOG_INFO("Auto-scan: %s", auto_scan_ ? "ON" : "PAUSED");
    }
    if (a.clear) ClearAll();
    if (a.force_scan) force_next_scan_ = true;
}

FrameDecision Overlay::BeginFrame(const Surface& surface) {
    const auto now = std::chrono::steady_clock::now();
    delta_time_ = std::clamp(std::chrono::duration<float>(now - last_frame_).count(), 1.0f / 1000.0f, 0.25f);
    last_frame_ = now;
    surface_ = surface;

    actions_ = input_->Poll();
    snap_ = client_->GetSnapshot();
    HandleInput();

    FrameDecision d;
    if (force_next_scan_) {
        d = {true, true};
        force_next_scan_ = false;
    } else if (auto_scan_ && !client_->IsBusy()) {
        // Back off (and bypass the diff check) while the server is unreachable.
        const bool failing = snap_.status == ClientStatus::Error;
        const int interval = failing ? std::max(cfg_.scan_interval_ms, 2000) : cfg_.scan_interval_ms;
        if (now - last_capture_ >= std::chrono::milliseconds(interval)) d = {true, failing};
    }
    if (d.capture) last_capture_ = now;
    return d;
}

void Overlay::SubmitFrame(CapturedFrame frame) {
    if (!frame.pixels.empty() && frame.width && frame.height) client_->SubmitFrame(std::move(frame));
}

ImDrawData* Overlay::Render() {
    ImGui::SetCurrentContext(ctx_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(surface_.width), static_cast<float>(surface_.height));
    io.DeltaTime = delta_time_;

    ImGui::NewFrame();
    if (mode_ != GuiMode::Feed) DrawInPlaceOverlay();
    if (mode_ != GuiMode::Overlay) DrawFeedWindow();
    else DrawStatusBadge();
    ImGui::Render();

    ImDrawData* dd = ImGui::GetDrawData();
    if (!dd || dd->TotalVtxCount == 0) return nullptr;
    if (surface_.srgb) LinearizeVertexColors(dd);
    return dd;
}

void Overlay::DrawFeedWindow() {
    const float sw = static_cast<float>(surface_.width);
    const float sh = static_cast<float>(surface_.height);
    const float win_w = std::min(cfg_.window_w, sw);
    const float win_h = std::min(cfg_.window_h, sh);
    // Docked flush against the screen edges.
    const ImVec2 pivot(corner_ == 0 || corner_ == 3 ? 1.0f : 0.0f, corner_ <= 1 ? 1.0f : 0.0f);
    ImGui::SetNextWindowPos(ImVec2(sw * pivot.x, sh * pivot.y), ImGuiCond_Always, pivot);
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing;

    char title[160];
    if (snap_.last_total_ms > 0.0f) {
        std::snprintf(title, sizeof(title), "InGameTranslator  |  %.0f ms  %s###igt_feed", snap_.last_total_ms,
                      snap_.engine_name.c_str());
    } else {
        std::snprintf(title, sizeof(title), "InGameTranslator###igt_feed");
    }

    if (ImGui::Begin(title, nullptr, flags)) {
        ImGui::PushStyleColor(ImGuiCol_Text, Shade(cfg_.PanelColor(), 0.7f, 1.0f));
        ImGui::TextUnformatted(title, std::strstr(title, "###"));
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImVec4 status_color;
        const char* status = StatusLabel(snap_, auto_scan_, cfg_.PanelColor(), status_color);
        ImGui::TextColored(status_color, "[%s]", status);
        if (snap_.last_ocr_ms > 0.0f) {
            ImGui::SameLine();
            ImGui::TextDisabled("OCR %.0f ms  TR %.0f ms", snap_.last_ocr_ms, snap_.last_translate_ms);
        }
        ImGui::Separator();

        const float footer_h = ImGui::GetFrameHeightWithSpacing() * 0.85f;
        if (ImGui::BeginChild("igt_feed_scroll", ImVec2(0.0f, -footer_h))) {
            if (snap_.status == ClientStatus::Error && !snap_.last_error.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
                ImGui::TextWrapped("Server error: %s", snap_.last_error.c_str());
                ImGui::PopStyleColor();
                ImGui::Separator();
            }
            if (snap_.feed.empty()) {
                ImGui::TextDisabled(auto_scan_ ? "Watching the screen for new text..." : "Auto-scan paused.");
            }
            for (size_t i = 0; i < snap_.feed.size(); ++i) {
                const FeedItem& item = snap_.feed[i];
                if (cfg_.show_source_in_feed && !item.message.empty()) {
                    ImGui::TextColored(Shade(cfg_.PanelColor(), 0.5f, 0.60f), "%s", item.timestamp.c_str());
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, Shade(cfg_.PanelColor(), 0.30f, 0.80f));
                    ImGui::TextWrapped("%s", item.message.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::PushStyleColor(ImGuiCol_Text, Shade(cfg_.PanelColor(), 0.60f, 1.00f));
                ImGui::TextWrapped("%s", item.translation.c_str());
                ImGui::PopStyleColor();
                if (i + 1 < snap_.feed.size()) ImGui::Separator();
            }
            if (snap_.feed_revision != seen_feed_revision_) {
                ImGui::SetScrollHereY(1.0f);
                seen_feed_revision_ = snap_.feed_revision;
            }
        }
        ImGui::EndChild();

        ImGui::TextDisabled("%s: move / mode (%s)", cfg_.mode_key.c_str(), GuiModeName(mode_));
    }
    ImGui::End();
}

void Overlay::DrawInPlaceOverlay() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float max_w = std::max(64.0f, static_cast<float>(surface_.width) - 16.0f);

    for (const TranslationEntry& e : snap_.entries) {
        const std::string& text = !e.translation.empty() ? e.translation : e.message;
        if (text.empty()) continue;

        // Start near the OCR box height and shrink until the wrapped text roughly fits the box.
        const float wrap = std::clamp(std::max(e.w, 160.0f), 64.0f, max_w);
        float size = std::clamp(e.h, 14.0f, cfg_.font_size * 1.6f);
        ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
        while (size > 14.0f && extent.y > std::max(e.h, size) * 1.3f) {
            size = std::max(14.0f, size * 0.85f);
            extent = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
        }

        const ImVec2 pos(static_cast<float>(e.x), static_cast<float>(e.y));
        if (cfg_.draw_backdrop) {
            dl->AddRectFilled(ImVec2(pos.x - 4.0f, pos.y - 2.0f), ImVec2(pos.x + extent.x + 4.0f, pos.y + extent.y + 2.0f),
                              Backdrop(cfg_.PanelColor()), 4.0f);
        }
        dl->AddText(font, size, ImVec2(pos.x + 1.0f, pos.y + 1.0f), kShadowColor, text.c_str(), nullptr, wrap);
        dl->AddText(font, size, pos, ImGui::ColorConvertFloat4ToU32(Shade(cfg_.PanelColor(), 0.12f, 0.97f)), text.c_str(), nullptr, wrap);
    }
}

void Overlay::DrawStatusBadge() {
    if (!cfg_.show_status_badge) return;
    ImVec4 color;
    const char* status = StatusLabel(snap_, auto_scan_, cfg_.PanelColor(), color);
    char label[48];
    std::snprintf(label, sizeof(label), "IGT %s", status);

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 size = ImGui::CalcTextSize(label);
    dl->AddRectFilled(ImVec2(6.0f, 6.0f), ImVec2(18.0f + size.x, 12.0f + size.y), Backdrop(cfg_.PanelColor()), 6.0f);
    dl->AddText(ImVec2(12.0f, 9.0f), ImGui::ColorConvertFloat4ToU32(color), label);
}

} // namespace igt
