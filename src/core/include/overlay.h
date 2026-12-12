#pragma once

#include "config.h"
#include "input.h"
#include "translate_client.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>

struct ImGuiContext;
struct ImDrawData;

namespace igt {

struct Surface {
    uint32_t width = 0;
    uint32_t height = 0;
    bool srgb = false;      // the render target encodes linear -> sRGB on write
    void* window = nullptr; // HWND on Windows: focus checks and mouse mapping
};

struct FrameDecision {
    bool capture = false; // copy this frame's back buffer to the CPU and SubmitFrame() it
    bool forced = false;  // pass through as CapturedFrame::forced
};

// API-agnostic overlay shared by every graphics backend (Vulkan layer, D3D9..D3D12 proxies).
// It owns the configuration, hotkeys, scan scheduling, the translation client and the
// Dear ImGui UI. Per presented frame a backend does:
//
//     std::lock_guard lock(overlay.mutex());
//     FrameDecision d = overlay.BeginFrame(surface);
//     if (d.capture) { ...copy back buffer...; overlay.SubmitFrame(frame); } // may complete later
//     overlay.MakeCurrent(); ImGui_ImplXxx_NewFrame();
//     if (ImDrawData* dd = overlay.Render()) ImGui_ImplXxx_RenderDrawData(dd, ...);
class Overlay {
public:
    explicit Overlay(const char* backend_name);
    ~Overlay();

    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    const Config& config() const { return cfg_; }
    const char* backend_name() const { return backend_name_; }
    std::mutex& mutex() { return mutex_; }

    // Makes this overlay's ImGui context current on the calling thread.
    void MakeCurrent() const;

    FrameDecision BeginFrame(const Surface& surface);
    void SubmitFrame(CapturedFrame frame);

    // Builds the UI. Call after the backend's ImGui_ImplXxx_NewFrame().
    // Returns nullptr when there is nothing to draw.
    ImDrawData* Render();

    // True once translations are on screen (used for the one-shot dump_overlay debug image).
    bool HasTranslations() const { return !snap_.feed.empty() || !snap_.entries.empty(); }

private:
    void HandleInput();
    void DrawFeedWindow();
    void DrawInPlaceOverlay();
    void DrawStatusBadge();
    void Cycle();
    void ClearAll();

    const char* backend_name_;
    Config cfg_;
    std::mutex mutex_;
    ImGuiContext* ctx_ = nullptr;
    std::unique_ptr<InputController> input_;
    std::unique_ptr<TranslateClient> client_;

    // UI state
    GuiMode mode_;
    bool auto_scan_;
    int corner_ = 0; // 0 bottom-right, 1 bottom-left, 2 top-left, 3 top-right
    bool force_next_scan_ = false;
    uint64_t seen_feed_revision_ = 0;

    // Per-frame data
    Surface surface_;
    InputActions actions_;
    ClientSnapshot snap_;
    float delta_time_ = 1.0f / 60.0f;
    std::chrono::steady_clock::time_point last_frame_;
    std::chrono::steady_clock::time_point last_capture_;
};

} // namespace igt
