#include "renderers/vulkan.h"

#include "logger.h"

#include "imgui.h"
#include "imgui_impl_vulkan.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>

namespace igt::vk {

namespace {

// imgui_impl_vulkan keeps its function pointers in globals, so only one device may own it.
std::atomic<DeviceOverlay*> g_owner{nullptr};
Device* g_imgui_device = nullptr; // device whose dispatch the ImGui loader resolves against

constexpr uint64_t kFenceTimeoutNs = 1'000'000'000ull;

bool IsSrgb(VkFormat f) {
    return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

// Formats that can be copied straight into a buffer and decoded on the CPU.
bool DirectPixelFormat(VkFormat f, PixelFormat& out) {
    switch (f) {
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB: out = PixelFormat::BGRA8; return true;
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32: out = PixelFormat::RGBA8; return true;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: out = PixelFormat::A2B10G10R10; return true;
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32: out = PixelFormat::A2R10G10B10; return true;
        case VK_FORMAT_R16G16B16A16_SFLOAT: out = PixelFormat::RGBA16F; return true;
        default: return false;
    }
}

VkImageMemoryBarrier ImageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                                  VkAccessFlags dst) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
}

// imgui_impl_vulkan allocates command buffers internally; they need the loader dispatch pointer.
VKAPI_ATTR VkResult VKAPI_CALL ImGuiAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info,
                                                           VkCommandBuffer* out) {
    const VkResult res = g_imgui_device->vk.AllocateCommandBuffers(device, info, out);
    if (res == VK_SUCCESS) {
        for (uint32_t i = 0; i < info->commandBufferCount; ++i) g_imgui_device->InitDispatchable(out[i]);
    }
    return res;
}

PFN_vkVoidFunction ImGuiLoader(const char* name, void* user_data) {
    auto* dev = static_cast<Device*>(user_data);
    if (std::strcmp(name, "vkAllocateCommandBuffers") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&ImGuiAllocateCommandBuffers);
    }
    if (PFN_vkVoidFunction fn = dev->vk.GetDeviceProcAddr(dev->handle, name)) return fn;
    return dev->instance->vk.GetInstanceProcAddr(dev->instance->handle, name);
}

void WriteFile(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
}

} // namespace

DeviceOverlay::DeviceOverlay(Device& device) : dev_(device) {}

DeviceOverlay::~DeviceOverlay() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (dev_.vk.DeviceWaitIdle) dev_.vk.DeviceWaitIdle(dev_.handle);
    for (auto& [handle, sc] : swapchains_) DestroySwapchain(*sc);
    swapchains_.clear();
    ShutdownImGui();
    for (auto& [format, rp] : render_passes_) dev_.vk.DestroyRenderPass(dev_.handle, rp, nullptr);
    overlay_.reset();
    DeviceOverlay* self = this;
    g_owner.compare_exchange_strong(self, nullptr);
}

// ------------------------------------------------------------------------------- swapchains

void DeviceOverlay::OnCreateSwapchain(VkSwapchainKHR handle, const VkSwapchainCreateInfoKHR& info) {
    auto sc = std::make_unique<Swapchain>();
    sc->format = info.imageFormat;
    sc->extent = info.imageExtent;
    sc->srgb = IsSrgb(info.imageFormat);
    sc->can_capture = (info.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    sc->can_render = (info.imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
    sc->needs_blit = !DirectPixelFormat(info.imageFormat, sc->pixel_format);
    if (sc->needs_blit) sc->pixel_format = PixelFormat::RGBA8;

    uint32_t count = 0;
    dev_.vk.GetSwapchainImagesKHR(dev_.handle, handle, &count, nullptr);
    std::vector<VkImage> images(count);
    dev_.vk.GetSwapchainImagesKHR(dev_.handle, handle, &count, images.data());
    sc->frames.resize(count);
    for (uint32_t i = 0; i < count; ++i) sc->frames[i].image = images[i];

    IGT_LOG_INFO("Swapchain %ux%u format=%d images=%u capture=%d render=%d", sc->extent.width, sc->extent.height,
                 static_cast<int>(sc->format), count, sc->can_capture, sc->can_render);

    std::lock_guard<std::mutex> lock(mutex_);
    swapchains_[handle] = std::move(sc);
}

void DeviceOverlay::OnDestroySwapchain(VkSwapchainKHR handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = swapchains_.find(handle);
    if (it == swapchains_.end()) return;
    for (const Frame& f : it->second->frames) {
        if (f.fence) dev_.vk.WaitForFences(dev_.handle, 1, &f.fence, VK_TRUE, kFenceTimeoutNs);
    }
    DestroySwapchain(*it->second);
    swapchains_.erase(it);
}

void DeviceOverlay::DestroyFrames(Swapchain& sc) {
    const VkDevice d = dev_.handle;
    for (Frame& f : sc.frames) {
        if (f.framebuffer) dev_.vk.DestroyFramebuffer(d, f.framebuffer, nullptr);
        if (f.view) dev_.vk.DestroyImageView(d, f.view, nullptr);
        if (f.fence) dev_.vk.DestroyFence(d, f.fence, nullptr);
        if (f.rendered) dev_.vk.DestroySemaphore(d, f.rendered, nullptr);
        f = Frame{f.image};
    }
    if (sc.pool) dev_.vk.DestroyCommandPool(d, sc.pool, nullptr); // frees the command buffers
    sc.pool = VK_NULL_HANDLE;
    sc.family = UINT32_MAX;
    sc.readback = Readback::None;
}

void DeviceOverlay::DestroySwapchain(Swapchain& sc) {
    const VkDevice d = dev_.handle;
    DestroyFrames(sc);
    if (sc.buffer_mapped) dev_.vk.UnmapMemory(d, sc.buffer_memory);
    if (sc.buffer) dev_.vk.DestroyBuffer(d, sc.buffer, nullptr);
    if (sc.buffer_memory) dev_.vk.FreeMemory(d, sc.buffer_memory, nullptr);
    if (sc.blit_image) dev_.vk.DestroyImage(d, sc.blit_image, nullptr);
    if (sc.blit_memory) dev_.vk.FreeMemory(d, sc.blit_memory, nullptr);
    sc = Swapchain{};
}

VkRenderPass DeviceOverlay::RenderPassFor(VkFormat format) {
    if (const auto it = render_passes_.find(format); it != render_passes_.end()) return it->second;

    // Draw on top of the presented image: load it, keep it in PRESENT_SRC on both ends.
    VkAttachmentDescription color{};
    color.format = format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;

    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = 1;
    info.pAttachments = &color;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = deps;

    VkRenderPass rp = VK_NULL_HANDLE;
    if (dev_.vk.CreateRenderPass(dev_.handle, &info, nullptr, &rp) != VK_SUCCESS) return VK_NULL_HANDLE;
    render_passes_[format] = rp;
    return rp;
}

bool DeviceOverlay::EnsureFrames(Swapchain& sc, uint32_t family) {
    if (sc.pool && sc.family == family) return true;
    if (sc.pool) { // presented from a different queue family: rebuild the per-frame objects
        dev_.vk.DeviceWaitIdle(dev_.handle);
        DestroyFrames(sc);
    }

    const VkDevice d = dev_.handle;
    sc.family = family;
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    if (dev_.vk.CreateCommandPool(d, &pool_info, nullptr, &sc.pool) != VK_SUCCESS) return false;

    const VkRenderPass rp = sc.can_render ? RenderPassFor(sc.format) : VK_NULL_HANDLE;
    for (Frame& f : sc.frames) {
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = sc.pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (dev_.vk.AllocateCommandBuffers(d, &alloc, &f.cmd) != VK_SUCCESS ||
            dev_.vk.CreateFence(d, &fence_info, nullptr, &f.fence) != VK_SUCCESS ||
            dev_.vk.CreateSemaphore(d, &sem_info, nullptr, &f.rendered) != VK_SUCCESS) {
            return false;
        }
        dev_.InitDispatchable(f.cmd);

        if (!rp) continue;
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = f.image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = sc.format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (dev_.vk.CreateImageView(d, &view_info, nullptr, &f.view) != VK_SUCCESS) return false;

        VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb_info.renderPass = rp;
        fb_info.attachmentCount = 1;
        fb_info.pAttachments = &f.view;
        fb_info.width = sc.extent.width;
        fb_info.height = sc.extent.height;
        fb_info.layers = 1;
        if (dev_.vk.CreateFramebuffer(d, &fb_info, nullptr, &f.framebuffer) != VK_SUCCESS) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------- ImGui

bool DeviceOverlay::EnsureImGui(VkQueue queue, uint32_t family, const Swapchain& sc) {
    const VkRenderPass rp = RenderPassFor(sc.format);
    if (imgui_ready_ && imgui_render_pass_ == rp && imgui_family_ == family) return true;
    ShutdownImGui();
    if (!rp) return false;

    overlay_->MakeCurrent();
    g_imgui_device = &dev_;
    if (!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_0, &ImGuiLoader, &dev_)) {
        IGT_LOG_ERROR("ImGui_ImplVulkan_LoadFunctions failed");
        return false;
    }

    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_0;
    init.Instance = dev_.instance->handle;
    init.PhysicalDevice = dev_.physical;
    init.Device = dev_.handle;
    init.QueueFamily = family;
    init.Queue = queue;
    init.DescriptorPoolSize = 8; // let the backend own its descriptor pool
    init.RenderPass = rp;
    init.MinImageCount = 2;
    init.ImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(sc.frames.size()));
    init.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    if (!ImGui_ImplVulkan_Init(&init)) {
        IGT_LOG_ERROR("ImGui_ImplVulkan_Init failed");
        return false;
    }
    imgui_ready_ = true;
    imgui_render_pass_ = rp;
    imgui_family_ = family;
    IGT_LOG_INFO("Dear ImGui Vulkan overlay initialized (format=%d, srgb=%d)", static_cast<int>(sc.format), sc.srgb);
    return true;
}

void DeviceOverlay::ShutdownImGui() {
    if (!imgui_ready_) return;
    dev_.vk.DeviceWaitIdle(dev_.handle);
    overlay_->MakeCurrent();
    ImGui_ImplVulkan_Shutdown();
    imgui_ready_ = false;
    imgui_render_pass_ = VK_NULL_HANDLE;
    imgui_family_ = UINT32_MAX;
}

// ------------------------------------------------------------------------------- readback

uint32_t DeviceOverlay::FindMemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < dev_.memory.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (dev_.memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    return UINT32_MAX;
}

bool DeviceOverlay::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags,
                                 VkBuffer& buffer, VkDeviceMemory& memory, bool* coherent) const {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (dev_.vk.CreateBuffer(dev_.handle, &info, nullptr, &buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    dev_.vk.GetBufferMemoryRequirements(dev_.handle, buffer, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, flags);
    if (alloc.memoryTypeIndex == UINT32_MAX ||
        dev_.vk.AllocateMemory(dev_.handle, &alloc, nullptr, &memory) != VK_SUCCESS ||
        dev_.vk.BindBufferMemory(dev_.handle, buffer, memory, 0) != VK_SUCCESS) {
        dev_.vk.DestroyBuffer(dev_.handle, buffer, nullptr);
        if (memory) dev_.vk.FreeMemory(dev_.handle, memory, nullptr);
        buffer = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        return false;
    }
    if (coherent) {
        *coherent = (dev_.memory.memoryTypes[alloc.memoryTypeIndex].propertyFlags &
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    }
    return true;
}

bool DeviceOverlay::EnsureReadback(Swapchain& sc) {
    if (!sc.can_capture) return false;
    if (sc.buffer) return true;

    const VkDeviceSize size =
        VkDeviceSize(sc.extent.width) * sc.extent.height * BytesPerPixel(sc.pixel_format);
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, sc.buffer,
                      sc.buffer_memory, &sc.buffer_coherent) &&
        !CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      sc.buffer, sc.buffer_memory, &sc.buffer_coherent)) {
        return false;
    }
    if (dev_.vk.MapMemory(dev_.handle, sc.buffer_memory, 0, VK_WHOLE_SIZE, 0, &sc.buffer_mapped) != VK_SUCCESS) {
        return false;
    }

    if (sc.needs_blit) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {sc.extent.width, sc.extent.height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (dev_.vk.CreateImage(dev_.handle, &info, nullptr, &sc.blit_image) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        dev_.vk.GetImageMemoryRequirements(dev_.handle, sc.blit_image, &req);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (alloc.memoryTypeIndex == UINT32_MAX) alloc.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, 0);
        if (dev_.vk.AllocateMemory(dev_.handle, &alloc, nullptr, &sc.blit_memory) != VK_SUCCESS ||
            dev_.vk.BindImageMemory(dev_.handle, sc.blit_image, sc.blit_memory, 0) != VK_SUCCESS) {
            return false;
        }
    }
    return true;
}

// Expects `image` in TRANSFER_SRC_OPTIMAL.
void DeviceOverlay::RecordReadback(VkCommandBuffer cmd, Swapchain& sc, VkImage image) {
    VkImage source = image;
    if (sc.needs_blit) {
        const auto to_dst = ImageBarrier(sc.blit_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         0, VK_ACCESS_TRANSFER_WRITE_BIT);
        dev_.vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                   nullptr, 0, nullptr, 1, &to_dst);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = blit.dstOffsets[1] = {static_cast<int32_t>(sc.extent.width),
                                                   static_cast<int32_t>(sc.extent.height), 1};
        dev_.vk.CmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sc.blit_image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        const auto to_src =
            ImageBarrier(sc.blit_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        dev_.vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                   0, nullptr, 1, &to_src);
        source = sc.blit_image;
    }

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {sc.extent.width, sc.extent.height, 1};
    dev_.vk.CmdCopyImageToBuffer(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sc.buffer, 1, &region);

    VkBufferMemoryBarrier to_host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    to_host.srcQueueFamilyIndex = to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_host.buffer = sc.buffer;
    to_host.size = VK_WHOLE_SIZE;
    dev_.vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1,
                               &to_host, 0, nullptr);
}

void DeviceOverlay::HarvestReadback(Swapchain& sc) {
    const Readback kind = sc.readback;
    sc.readback = Readback::None;
    if (!sc.buffer_coherent) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = sc.buffer_memory;
        range.size = VK_WHOLE_SIZE;
        dev_.vk.InvalidateMappedMemoryRanges(dev_.handle, 1, &range);
    }

    CapturedFrame frame;
    frame.width = sc.extent.width;
    frame.height = sc.extent.height;
    frame.format = sc.pixel_format;
    frame.row_pitch = size_t(frame.width) * BytesPerPixel(frame.format);
    frame.forced = sc.readback_forced;
    const auto* bytes = static_cast<const uint8_t*>(sc.buffer_mapped);
    frame.pixels.assign(bytes, bytes + frame.row_pitch * frame.height);

    if (kind == Readback::OverlayDump) {
        const std::string& path = overlay_->config().dump_overlay_path;
        WriteFile(path, EncodeBMP24(frame.pixels.data(), frame.width, frame.height, frame.row_pitch, frame.format));
        IGT_LOG_INFO("Dumped frame with overlay to %s", path.c_str());
    } else {
        overlay_->SubmitFrame(std::move(frame));
    }
}

// --------------------------------------------------------------------------------- present

VkResult DeviceOverlay::OnPresent(VkQueue queue, const VkPresentInfoKHR* info) {
    const auto passthrough = [&] { return dev_.vk.QueuePresentKHR(queue, info); };
    if (info->swapchainCount == 0) return passthrough();

    // The first device that presents owns the overlay (imgui_impl_vulkan is single-instance).
    DeviceOverlay* expected = nullptr;
    if (g_owner.load() != this && !g_owner.compare_exchange_strong(expected, this)) return passthrough();
    if (!overlay_) overlay_ = std::make_unique<Overlay>("Vulkan");

    uint32_t family = UINT32_MAX;
    {
        std::lock_guard<std::mutex> lock(dev_.queue_mutex);
        if (const auto it = dev_.queue_family.find(queue); it != dev_.queue_family.end()) family = it->second;
    }
    if (!dev_.FamilySupportsGraphics(family)) return passthrough();

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = swapchains_.find(info->pSwapchains[0]);
    if (it == swapchains_.end()) return passthrough();
    Swapchain& sc = *it->second;
    const uint32_t index = info->pImageIndices[0];
    if (index >= sc.frames.size() || !EnsureFrames(sc, family)) return passthrough();
    Frame& frame = sc.frames[index];

    // Harvest a finished readback without stalling.
    if (sc.readback != Readback::None &&
        dev_.vk.GetFenceStatus(dev_.handle, sc.frames[sc.readback_frame].fence) == VK_SUCCESS) {
        HarvestReadback(sc);
    }

    // This image's previous overlay submission must be finished before its command buffer is reused.
    if (dev_.vk.WaitForFences(dev_.handle, 1, &frame.fence, VK_TRUE, kFenceTimeoutNs) != VK_SUCCESS) {
        return passthrough();
    }
    if (sc.readback != Readback::None && sc.readback_frame == index) HarvestReadback(sc);

    const FrameDecision decision =
        overlay_->BeginFrame({sc.extent.width, sc.extent.height, sc.srgb, nullptr});
    const bool capture = decision.capture && sc.readback == Readback::None && EnsureReadback(sc);

    ImDrawData* draw_data = nullptr;
    if (sc.can_render && EnsureImGui(queue, family, sc)) {
        overlay_->MakeCurrent();
        ImGui_ImplVulkan_NewFrame();
        draw_data = overlay_->Render();
    }
    const bool dump = draw_data && overlay_->HasTranslations() && !capture && sc.readback == Readback::None && !dumped_overlay_ &&
                      !overlay_->config().dump_overlay_path.empty() && EnsureReadback(sc);
    if (!capture && !draw_data) return passthrough();

    // Record: [capture] -> [overlay render pass] -> [overlay dump]
    const VkCommandBuffer cmd = frame.cmd;
    dev_.vk.ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    dev_.vk.BeginCommandBuffer(cmd, &begin);

    auto readback_into_buffer = [&](VkPipelineStageFlags src_stage, VkAccessFlags src_access) {
        const auto to_src = ImageBarrier(frame.image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src_access, VK_ACCESS_TRANSFER_READ_BIT);
        dev_.vk.CmdPipelineBarrier(cmd, src_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                   &to_src);
        RecordReadback(cmd, sc, frame.image);
        const auto back = ImageBarrier(frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0);
        dev_.vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                                   nullptr, 0, nullptr, 1, &back);
    };

    if (capture) readback_into_buffer(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);

    if (draw_data) {
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rp.renderPass = imgui_render_pass_;
        rp.framebuffer = frame.framebuffer;
        rp.renderArea.extent = sc.extent;
        dev_.vk.CmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(draw_data, cmd);
        dev_.vk.CmdEndRenderPass(cmd);
    }

    if (dump) readback_into_buffer(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    dev_.vk.EndCommandBuffer(cmd);

    // Submit after the application's rendering; the real present waits for our semaphore.
    const std::vector<VkPipelineStageFlags> wait_stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = info->waitSemaphoreCount;
    submit.pWaitSemaphores = info->pWaitSemaphores;
    submit.pWaitDstStageMask = wait_stages.data();
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &frame.rendered;

    dev_.vk.ResetFences(dev_.handle, 1, &frame.fence);
    if (const VkResult res = dev_.vk.QueueSubmit(queue, 1, &submit, frame.fence); res != VK_SUCCESS) {
        IGT_LOG_ERROR("Overlay vkQueueSubmit failed (%d)", static_cast<int>(res));
        return passthrough();
    }

    if (capture || dump) {
        sc.readback = capture ? Readback::Ocr : Readback::OverlayDump;
        sc.readback_forced = decision.forced;
        sc.readback_frame = index;
        dumped_overlay_ |= dump;
    }

    VkPresentInfoKHR patched = *info;
    patched.waitSemaphoreCount = 1;
    patched.pWaitSemaphores = &frame.rendered;
    return dev_.vk.QueuePresentKHR(queue, &patched);
}

} // namespace igt::vk
