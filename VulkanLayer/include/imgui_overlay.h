#pragma once

#include "config.h"
#include "input.h"
#include "translate_client.h"
#include "vk_dispatch.h"

#include <cstdint>

struct ImGuiContext;

namespace igt {

struct ImGuiUiActions {
    bool clicked_toggle_auto = false;
    bool clicked_scan_now = false;
    bool clicked_clear = false;
    bool clicked_toggle_source = false;
    bool clicked_cycle_mode = false;
};

struct ImGuiFeedViewState {
    GuiMode gui_mode = GuiMode::ImGuiFeed;
    bool auto_scan = true;
    bool show_source = true;
    bool interactive = false;
    bool is_srgb = false;
    uint32_t screen_w = 800;
    uint32_t screen_h = 600;
    float delta_time = 1.0f / 60.0f;
    uint64_t frames_skipped_diff = 0;
    const ClientSnapshot* snapshot = nullptr;
    const InputActions* input = nullptr;
};

// Encapsulates a private Dear ImGui Vulkan instance running inside the Vulkan Layer
// using IMGUI_IMPL_VULKAN_NO_PROTOTYPES and our layer's dispatch tables.
class ImGuiOverlay {
public:
    ImGuiOverlay(DeviceData* device_data, const Config& cfg);
    ~ImGuiOverlay();

    ImGuiOverlay(const ImGuiOverlay&) = delete;
    ImGuiOverlay& operator=(const ImGuiOverlay&) = delete;

    bool EnsureInitialized(
        VkQueue queue,
        uint32_t queue_family,
        VkRenderPass render_pass,
        uint32_t image_count,
        bool is_srgb);

    // Builds the Dear ImGui live translation feed window and records its draw commands
    // into the currently active VkRenderPass.
    ImGuiUiActions Render(VkCommandBuffer cmd, const ImGuiFeedViewState& state);

    void Shutdown();

private:
    void ApplyTheme(bool is_srgb);
    void LoadFonts();

    DeviceData* dev_ = nullptr;
    Config cfg_;
    ImGuiContext* ctx_ = nullptr;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkRenderPass bound_render_pass_ = VK_NULL_HANDLE;
    uint32_t bound_queue_family_ = UINT32_MAX;
    bool initialized_ = false;
    bool applied_srgb_theme_ = false;
    uint64_t last_seen_feed_rev_ = 0;
};

} // namespace igt
