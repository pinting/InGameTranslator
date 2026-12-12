#include "overlay.h"

#include "logger.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

namespace igt {

namespace {

constexpr ImU32 kTextColor = IM_COL32(236, 244, 255, 255);
constexpr ImU32 kShadowColor = IM_COL32(0, 0, 0, 220);
constexpr ImU32 kBackdropColor = IM_COL32(8, 12, 20, 205);
const ImVec4 kSourceColor(0.62f, 0.88f, 0.66f, 0.92f);
const ImVec4 kTranslationColor(0.55f, 0.85f, 1.00f, 1.00f);
const ImVec4 kTimestampColor(0.50f, 0.58f, 0.68f, 0.85f);
const ImVec4 kErrorColor(1.00f, 0.42f, 0.35f, 1.00f);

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

void ApplyTheme(float window_alpha) {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 5.0f;
    st.FrameRounding = 4.0f;
    st.ScrollbarRounding = 6.0f;
    st.WindowPadding = ImVec2(10.0f, 8.0f);
    st.ItemSpacing = ImVec2(6.0f, 5.0f);
    st.ScrollbarSize = 10.0f;

    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.07f, 0.11f, window_alpha);
    c[ImGuiCol_ChildBg] = ImVec4(0.03f, 0.05f, 0.08f, 0.65f);
    c[ImGuiCol_Border] = ImVec4(0.28f, 0.46f, 0.68f, 0.65f);
    c[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.11f, 0.18f, 0.97f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.15f, 0.25f, 0.98f);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.96f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.63f, 0.72f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.25f, 0.38f, 0.85f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.38f, 0.58f, 0.95f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.18f, 0.48f, 0.72f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.25f, 0.36f, 0.50f, 0.45f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.04f, 0.05f, 0.08f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.25f, 0.42f, 0.62f, 0.75f);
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

const char* StatusLabel(const ClientSnapshot& snap, bool auto_scan, ImVec4& color) {
    switch (snap.status) {
        case ClientStatus::Error: color = kErrorColor; return "ERROR";
        case ClientStatus::Busy: color = ImVec4(1.00f, 0.90f, 0.42f, 1.0f); return "SCAN";
        default: break;
    }
    if (auto_scan) return color = ImVec4(0.40f, 0.94f, 0.58f, 1.0f), "AUTO";
    return color = ImVec4(0.95f, 0.72f, 0.35f, 1.0f), "PAUSED";
}

} // namespace

Overlay::Overlay(const char* backend_name)
    : backend_name_(backend_name),
      cfg_(LoadConfig()),
      mode_(cfg_.gui_mode),
      auto_scan_(cfg_.auto_scan),
      show_source_(cfg_.show_source_in_feed) {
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
    ApplyTheme(cfg_.window_alpha);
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

void Overlay::HandleInput() {
    const InputActions& a = actions_;
    if (a[Hotkey::Interact]) {
        interactive_ = !interactive_;
        IGT_LOG_INFO("ImGui mouse interaction: %s", interactive_ ? "ON" : "OFF");
    }
    if (a[Hotkey::Mode]) {
        mode_ = NextGuiMode(mode_);
        IGT_LOG_INFO("GUI mode: %s", GuiModeName(mode_));
    }
    if (a[Hotkey::Toggle]) {
        bool& flag = (mode_ == GuiMode::Overlay) ? show_translations_ : show_source_;
        flag = !flag;
        IGT_LOG_INFO("Toggled %s: %s", mode_ == GuiMode::Overlay ? "overlay translations" : "feed source text",
                     flag ? "ON" : "OFF");
    }
    if (a.auto_on || a.auto_off) {
        auto_scan_ = a.auto_on;
        IGT_LOG_INFO("Auto-scan: %s", auto_scan_ ? "ON" : "PAUSED");
    }
    if (a[Hotkey::Clear]) ClearAll();
    if (a.force_scan) force_next_scan_ = true;

    if (a[Hotkey::Translate]) {
        if (mode_ == GuiMode::Overlay && !auto_scan_) {
            // Classic overlay: first press scans, second press clears.
            if (snap_.entries.empty()) force_next_scan_ = true;
            else ClearAll();
        } else {
            auto_scan_ = !auto_scan_;
            force_next_scan_ |= auto_scan_;
            IGT_LOG_INFO("Auto-scan: %s", auto_scan_ ? "ON" : "PAUSED");
        }
    }
}

FrameDecision Overlay::BeginFrame(const Surface& surface) {
    const auto now = std::chrono::steady_clock::now();
    delta_time_ = std::clamp(std::chrono::duration<float>(now - last_frame_).count(), 1.0f / 1000.0f, 0.25f);
    last_frame_ = now;
    surface_ = surface;

    actions_ = input_->Poll({interactive_, surface.window, surface.width, surface.height});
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
    io.MouseDrawCursor = interactive_;
    if (interactive_ && actions_.mouse_valid) {
        io.AddMousePosEvent(actions_.mouse_x, actions_.mouse_y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, actions_.mouse_left);
    } else {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    }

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
    const float win_w = std::min(cfg_.window_w, std::max(200.0f, sw - 24.0f));
    const float win_h = std::min(cfg_.window_h, std::max(120.0f, sh - 24.0f));
    const float x = cfg_.window_x >= 0.0f ? cfg_.window_x : std::max(12.0f, sw - win_w - 16.0f);
    const float y = cfg_.window_y >= 0.0f ? cfg_.window_y : std::max(12.0f, sh - win_h - 16.0f);
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoCollapse;
    if (!interactive_) flags |= ImGuiWindowFlags_NoInputs;

    char title[160];
    if (snap_.last_total_ms > 0.0f) {
        std::snprintf(title, sizeof(title), "InGameTranslator  |  %.0f ms  %s###igt_feed", snap_.last_total_ms,
                      snap_.engine_name.c_str());
    } else {
        std::snprintf(title, sizeof(title), "InGameTranslator###igt_feed");
    }

    if (ImGui::Begin(title, nullptr, flags)) {
        ImVec4 status_color;
        const char* status = StatusLabel(snap_, auto_scan_, status_color);
        ImGui::TextColored(status_color, "[%s]", status);
        if (snap_.last_ocr_ms > 0.0f) {
            ImGui::SameLine();
            ImGui::TextDisabled("OCR %.0f ms  TR %.0f ms", snap_.last_ocr_ms, snap_.last_translate_ms);
        }
        if (interactive_) {
            ImGui::SameLine();
            if (ImGui::SmallButton(auto_scan_ ? "Pause" : "Auto")) auto_scan_ = !auto_scan_;
            ImGui::SameLine();
            if (ImGui::SmallButton("Scan")) force_next_scan_ = true;
            ImGui::SameLine();
            if (ImGui::SmallButton(show_source_ ? "Src:On" : "Src:Off")) show_source_ = !show_source_;
            ImGui::SameLine();
            if (ImGui::SmallButton("Mode")) mode_ = NextGuiMode(mode_);
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear")) ClearAll();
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
                if (auto_scan_) {
                    ImGui::TextDisabled("Watching the screen for new text... (%s: pause, %s: clear)",
                                        cfg_.translate_key.c_str(), cfg_.clear_key.c_str());
                } else {
                    ImGui::TextDisabled("Paused. Press %s to resume auto-scan.", cfg_.translate_key.c_str());
                }
            }
            for (size_t i = 0; i < snap_.feed.size(); ++i) {
                const FeedItem& item = snap_.feed[i];
                if (show_source_ && !item.message.empty()) {
                    ImGui::TextColored(kTimestampColor, "%s", item.timestamp.c_str());
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, kSourceColor);
                    ImGui::TextWrapped("%s", item.message.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::PushStyleColor(ImGuiCol_Text, kTranslationColor);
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

        ImGui::TextDisabled("%s:%s  %s:Src  %s:%s  %s:Mouse%s  %s:Clear", cfg_.translate_key.c_str(),
                            auto_scan_ ? "Pause" : "Auto", cfg_.toggle_key.c_str(), cfg_.mode_key.c_str(),
                            GuiModeName(mode_), cfg_.interact_key.c_str(), interactive_ ? "*" : "",
                            cfg_.clear_key.c_str());
    }
    ImGui::End();
}

void Overlay::DrawInPlaceOverlay() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float max_w = std::max(64.0f, static_cast<float>(surface_.width) - 16.0f);

    for (const TranslationEntry& e : snap_.entries) {
        const std::string& text = (show_translations_ && !e.translation.empty()) ? e.translation : e.message;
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
                              kBackdropColor, 4.0f);
        }
        dl->AddText(font, size, ImVec2(pos.x + 1.0f, pos.y + 1.0f), kShadowColor, text.c_str(), nullptr, wrap);
        dl->AddText(font, size, pos, kTextColor, text.c_str(), nullptr, wrap);
    }
}

void Overlay::DrawStatusBadge() {
    if (!cfg_.show_status_badge) return;
    ImVec4 color;
    const char* status = StatusLabel(snap_, auto_scan_, color);
    char label[48];
    std::snprintf(label, sizeof(label), "IGT %s", status);

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 size = ImGui::CalcTextSize(label);
    dl->AddRectFilled(ImVec2(6.0f, 6.0f), ImVec2(18.0f + size.x, 12.0f + size.y), kBackdropColor, 6.0f);
    dl->AddText(ImVec2(12.0f, 9.0f), ImGui::ColorConvertFloat4ToU32(color), label);
}

} // namespace igt
