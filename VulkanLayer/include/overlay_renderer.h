#pragma once

#include "config.h"
#include "font_atlas.h"
#include "image_encoder.h"
#include "imgui_overlay.h"
#include "input.h"
#include "translate_client.h"
#include "vk_dispatch.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace igt {

struct OverlayVertex {
    float x;
    float y;
    float u;
    float v;
    float r;
    float g;
    float b;
    float a;
};

struct OverlayPushConstants {
    float screen_w;
    float screen_h;
    uint32_t is_srgb;
    uint32_t pad;
};

struct FrameSyncSlot {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore render_complete = VK_NULL_HANDLE;
    VkBuffer vertex_buffer = VK_NULL_HANDLE;
    VkDeviceMemory vertex_memory = VK_NULL_HANDLE;
    void* vertex_mapped = nullptr;
    size_t vertex_capacity_bytes = 0;
};

struct SwapchainOverlayState {
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    VkImageUsageFlags image_usage = 0;
    bool can_transfer_src = false;
    bool can_color_attachment = false;
    bool is_srgb = false;

    uint32_t queue_family_index = UINT32_MAX;
    VkCommandPool command_pool = VK_NULL_HANDLE;

    std::vector<VkImage> images;
    std::vector<VkImageView> image_views;
    std::vector<VkFramebuffer> framebuffers;

    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

    static constexpr uint32_t kMaxFramesInFlight = 3;
    FrameSyncSlot slots[kMaxFramesInFlight];
    uint32_t current_slot = 0;

    // Async non-blocking screenshot capture staging resources
    VkBuffer capture_buffer = VK_NULL_HANDLE;
    VkDeviceMemory capture_memory = VK_NULL_HANDLE;
    void* capture_mapped = nullptr;
    size_t capture_size_bytes = 0;
    bool capture_coherent = true;
    bool async_capture_pending = false;
    bool async_capture_forced = false;
    uint32_t async_capture_slot = 0;

    // Optional blit target for exotic swapchain formats
    VkImage blit_image = VK_NULL_HANDLE;
    VkDeviceMemory blit_memory = VK_NULL_HANDLE;
    bool needs_blit_convert = false;
};

class OverlayRenderer {
public:
    OverlayRenderer(DeviceData* device_data, const Config& cfg);
    ~OverlayRenderer();

    OverlayRenderer(const OverlayRenderer&) = delete;
    OverlayRenderer& operator=(const OverlayRenderer&) = delete;

    void OnCreateSwapchain(
        VkSwapchainKHR swapchain,
        const VkSwapchainCreateInfoKHR& create_info);

    void OnDestroySwapchain(VkSwapchainKHR swapchain);

    VkResult OnQueuePresent(VkQueue queue, const VkPresentInfoKHR* pPresentInfo);

    void DestroyAll();

private:
    bool EnsureSharedResources();
    bool EnsureSwapchainResources(SwapchainOverlayState& sc, uint32_t queue_family);
    bool EnsureCaptureBuffer(SwapchainOverlayState& sc);
    bool EnsureVertexBuffer(FrameSyncSlot& slot, size_t needed_bytes);
    void DestroySwapchainState(SwapchainOverlayState& sc);

    uint32_t FindMemoryType(uint32_t type_filter, VkMemoryPropertyFlags properties) const;
    bool CreateBuffer(
        VkDeviceSize size,
        VkBufferUsageFlags usage,
        VkMemoryPropertyFlags properties,
        VkBuffer& out_buffer,
        VkDeviceMemory& out_memory,
        bool* out_coherent = nullptr) const;

    void BuildOverlayVertices(
        const SwapchainOverlayState& sc,
        const ClientSnapshot& snap,
        std::vector<OverlayVertex>& out_verts);

    void AppendQuad(
        std::vector<OverlayVertex>& verts,
        float x0, float y0, float x1, float y1,
        float u0, float v0, float u1, float v1,
        float r, float g, float b, float a) const;

    void AppendText(
        std::vector<OverlayVertex>& verts,
        const std::string& utf8_text,
        float x, float y,
        float scale_x, float scale_y,
        float r, float g, float b, float a);

    void AppendOutlinedText(
        std::vector<OverlayVertex>& verts,
        const std::string& utf8_text,
        float x, float y,
        float scale_x, float scale_y,
        float r, float g, float b, float a,
        float shadow_radius);

    void RecordAtlasUploadIfNeeded(VkCommandBuffer cmd, SwapchainOverlayState& sc);
    void RecordCaptureCommands(VkCommandBuffer cmd, SwapchainOverlayState& sc, VkImage swapchain_image);
    void ProcessCompletedCapture(SwapchainOverlayState& sc, bool is_debug_overlay_dump);

    DeviceData* dev_ = nullptr;
    Config cfg_;
    std::mutex mutex_;

    FontAtlas font_atlas_;
    InputController input_;
    std::unique_ptr<TranslateClient> translate_client_;
    std::unique_ptr<ImGuiOverlay> imgui_overlay_;

    GuiMode gui_mode_ = GuiMode::ImGuiFeed;
    bool auto_scan_ = true;
    bool show_translations_ = true;
    bool show_source_in_feed_ = true;
    bool interactive_mode_ = false;
    bool dumped_overlay_once_ = false;
    bool has_last_diff_grid_ = false;
    FrameDiffGrid last_diff_grid_{};
    uint64_t frames_skipped_diff_ = 0;

    std::chrono::steady_clock::time_point last_frame_time_;
    std::chrono::steady_clock::time_point last_auto_capture_time_;
    bool force_next_scan_ = false;

    // Shared device-level Vulkan resources (classic in-place overlay)
    bool shared_init_attempted_ = false;
    bool shared_ready_ = false;
    VkImage atlas_image_ = VK_NULL_HANDLE;
    VkDeviceMemory atlas_memory_ = VK_NULL_HANDLE;
    VkImageView atlas_view_ = VK_NULL_HANDLE;
    VkSampler atlas_sampler_ = VK_NULL_HANDLE;
    VkBuffer atlas_staging_buf_ = VK_NULL_HANDLE;
    VkDeviceMemory atlas_staging_mem_ = VK_NULL_HANDLE;
    void* atlas_staging_mapped_ = nullptr;
    bool atlas_staging_coherent_ = true;
    bool atlas_image_initialized_ = false;
    uint64_t uploaded_atlas_version_ = 0;

    VkDescriptorSetLayout desc_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet desc_set_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkShaderModule vert_shader_ = VK_NULL_HANDLE;
    VkShaderModule frag_shader_ = VK_NULL_HANDLE;

    std::unordered_map<VkSwapchainKHR, std::unique_ptr<SwapchainOverlayState>> swapchains_;
};

} // namespace igt
