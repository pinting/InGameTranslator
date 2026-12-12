#pragma once

#include "hooks/vulkan.h"
#include "image_encoder.h"
#include "overlay.h"

#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace igt::vk {

// Per-VkDevice overlay: captures presented images for OCR and draws the ImGui UI on top.
// Rendering is recorded into a layer-owned command buffer that waits on the application's
// present semaphores and signals a per-image semaphore the real present waits on.
class DeviceOverlay {
public:
    explicit DeviceOverlay(Device& device);
    ~DeviceOverlay();

    DeviceOverlay(const DeviceOverlay&) = delete;
    DeviceOverlay& operator=(const DeviceOverlay&) = delete;

    void OnCreateSwapchain(VkSwapchainKHR swapchain, const VkSwapchainCreateInfoKHR& info);
    void OnDestroySwapchain(VkSwapchainKHR swapchain);
    VkResult OnPresent(VkQueue queue, const VkPresentInfoKHR* info);

private:
    struct Frame {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;         // signaled when cmd finished
        VkSemaphore rendered = VK_NULL_HANDLE;  // waited on by the real present
    };

    enum class Readback { None, Ocr, OverlayDump };

    struct Swapchain {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        bool can_capture = false;
        bool can_render = false;
        bool srgb = false;
        bool needs_blit = false;     // format not directly readable: blit to RGBA8 first
        PixelFormat pixel_format = PixelFormat::RGBA8;

        uint32_t family = UINT32_MAX;
        VkCommandPool pool = VK_NULL_HANDLE;
        std::vector<Frame> frames;

        // Asynchronous readback (harvested once the frame's fence signals)
        Readback readback = Readback::None;
        bool readback_forced = false;
        uint32_t readback_frame = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory buffer_memory = VK_NULL_HANDLE;
        void* buffer_mapped = nullptr;
        bool buffer_coherent = true;
        VkImage blit_image = VK_NULL_HANDLE;
        VkDeviceMemory blit_memory = VK_NULL_HANDLE;
    };

    bool EnsureFrames(Swapchain& sc, uint32_t family);
    bool EnsureReadback(Swapchain& sc);
    bool EnsureImGui(VkQueue queue, uint32_t family, const Swapchain& sc);
    VkRenderPass RenderPassFor(VkFormat format);
    void DestroyFrames(Swapchain& sc);
    void DestroySwapchain(Swapchain& sc);
    void ShutdownImGui();

    void RecordReadback(VkCommandBuffer cmd, Swapchain& sc, VkImage image);
    void HarvestReadback(Swapchain& sc);
    uint32_t FindMemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkBuffer& buffer,
                      VkDeviceMemory& memory, bool* coherent) const;

    Device& dev_;
    std::mutex mutex_; // guards everything below (presents may come from several threads)
    std::unique_ptr<Overlay> overlay_;
    std::unordered_map<VkSwapchainKHR, std::unique_ptr<Swapchain>> swapchains_;
    std::unordered_map<VkFormat, VkRenderPass> render_passes_;
    bool dumped_overlay_ = false;

    // Dear ImGui Vulkan backend (bound to one render pass / queue family at a time)
    bool imgui_ready_ = false;
    VkRenderPass imgui_render_pass_ = VK_NULL_HANDLE;
    uint32_t imgui_family_ = UINT32_MAX;
};

} // namespace igt::vk
