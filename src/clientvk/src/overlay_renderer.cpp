#include "overlay_renderer.h"
#include "image_encoder.h"
#include "logger.h"
#include "overlay_shaders.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace igt {

namespace {

bool IsSrgbFormat(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            return true;
        default:
            return false;
    }
}

bool TryMapDirectPixelFormat(VkFormat fmt, PixelFormat& out_pf, size_t& out_bpp) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
            out_pf = PixelFormat::BGRA8;
            out_bpp = 4;
            return true;
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            out_pf = PixelFormat::RGBA8;
            out_bpp = 4;
            return true;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            out_pf = PixelFormat::A2B10G10R10;
            out_bpp = 4;
            return true;
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            out_pf = PixelFormat::A2R10G10B10;
            out_bpp = 4;
            return true;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            out_pf = PixelFormat::RGBA16F;
            out_bpp = 8;
            return true;
        default:
            return false;
    }
}

void WriteFileBytes(const std::string& path, const std::vector<uint8_t>& data) {
    if (path.empty() || data.empty()) return;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (ofs.is_open()) {
        ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
}

} // namespace

OverlayRenderer::OverlayRenderer(DeviceData* device_data, const Config& cfg)
    : dev_(device_data),
      cfg_(cfg),
      gui_mode_(cfg.gui_mode),
      auto_scan_(cfg.auto_scan),
      show_source_in_feed_(cfg.show_source_in_feed) {
    font_atlas_.Init(cfg_.font_path, cfg_.font_size);
    input_.Init(cfg_);
    translate_client_ = std::make_unique<TranslateClient>(cfg_);
    translate_client_->Start();
    imgui_overlay_ = std::make_unique<ImGuiOverlay>(dev_, cfg_);

    auto now = std::chrono::steady_clock::now();
    last_frame_time_ = now;
    // Allow first auto-scan right after startup without waiting an entire interval
    last_auto_capture_time_ = now - std::chrono::milliseconds(cfg_.scan_interval_ms);
}

OverlayRenderer::~OverlayRenderer() {
    DestroyAll();
}

void OverlayRenderer::DestroyAll() {
    std::lock_guard<std::mutex> lock(mutex_);

    input_.Shutdown();
    if (translate_client_) {
        translate_client_->Stop();
        translate_client_.reset();
    }

    if (!dev_ || dev_->device == VK_NULL_HANDLE) return;
    auto& dt = dev_->dt;

    if (dt.DeviceWaitIdle) {
        dt.DeviceWaitIdle(dev_->device);
    }

    if (imgui_overlay_) {
        imgui_overlay_->Shutdown();
        imgui_overlay_.reset();
    }

    for (auto& kv : swapchains_) {
        if (kv.second) {
            DestroySwapchainState(*kv.second);
        }
    }
    swapchains_.clear();

    if (vert_shader_ != VK_NULL_HANDLE) {
        dt.DestroyShaderModule(dev_->device, vert_shader_, nullptr);
        vert_shader_ = VK_NULL_HANDLE;
    }
    if (frag_shader_ != VK_NULL_HANDLE) {
        dt.DestroyShaderModule(dev_->device, frag_shader_, nullptr);
        frag_shader_ = VK_NULL_HANDLE;
    }
    if (pipeline_layout_ != VK_NULL_HANDLE) {
        dt.DestroyPipelineLayout(dev_->device, pipeline_layout_, nullptr);
        pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (desc_pool_ != VK_NULL_HANDLE) {
        dt.DestroyDescriptorPool(dev_->device, desc_pool_, nullptr);
        desc_pool_ = VK_NULL_HANDLE;
        desc_set_ = VK_NULL_HANDLE;
    }
    if (desc_set_layout_ != VK_NULL_HANDLE) {
        dt.DestroyDescriptorSetLayout(dev_->device, desc_set_layout_, nullptr);
        desc_set_layout_ = VK_NULL_HANDLE;
    }
    if (atlas_sampler_ != VK_NULL_HANDLE) {
        dt.DestroySampler(dev_->device, atlas_sampler_, nullptr);
        atlas_sampler_ = VK_NULL_HANDLE;
    }
    if (atlas_view_ != VK_NULL_HANDLE) {
        dt.DestroyImageView(dev_->device, atlas_view_, nullptr);
        atlas_view_ = VK_NULL_HANDLE;
    }
    if (atlas_image_ != VK_NULL_HANDLE) {
        dt.DestroyImage(dev_->device, atlas_image_, nullptr);
        atlas_image_ = VK_NULL_HANDLE;
    }
    if (atlas_memory_ != VK_NULL_HANDLE) {
        dt.FreeMemory(dev_->device, atlas_memory_, nullptr);
        atlas_memory_ = VK_NULL_HANDLE;
    }
    if (atlas_staging_mapped_ && atlas_staging_mem_ != VK_NULL_HANDLE) {
        dt.UnmapMemory(dev_->device, atlas_staging_mem_);
        atlas_staging_mapped_ = nullptr;
    }
    if (atlas_staging_buf_ != VK_NULL_HANDLE) {
        dt.DestroyBuffer(dev_->device, atlas_staging_buf_, nullptr);
        atlas_staging_buf_ = VK_NULL_HANDLE;
    }
    if (atlas_staging_mem_ != VK_NULL_HANDLE) {
        dt.FreeMemory(dev_->device, atlas_staging_mem_, nullptr);
        atlas_staging_mem_ = VK_NULL_HANDLE;
    }

    shared_ready_ = false;
}

uint32_t OverlayRenderer::FindMemoryType(uint32_t type_filter, VkMemoryPropertyFlags properties) const {
    const auto& mp = dev_->mem_props;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool OverlayRenderer::CreateBuffer(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    VkMemoryPropertyFlags properties,
    VkBuffer& out_buffer,
    VkDeviceMemory& out_memory,
    bool* out_coherent) const {
    auto& dt = dev_->dt;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (dt.CreateBuffer(dev_->device, &bci, nullptr, &out_buffer) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements mem_req{};
    dt.GetBufferMemoryRequirements(dev_->device, out_buffer, &mem_req);

    uint32_t mem_type = FindMemoryType(mem_req.memoryTypeBits, properties);
    if (mem_type == UINT32_MAX && (properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        mem_type = FindMemoryType(mem_req.memoryTypeBits, properties & ~VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    if (mem_type == UINT32_MAX) {
        dt.DestroyBuffer(dev_->device, out_buffer, nullptr);
        out_buffer = VK_NULL_HANDLE;
        return false;
    }

    if (out_coherent) {
        *out_coherent = (dev_->mem_props.memoryTypes[mem_type].propertyFlags &
                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    }

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mem_req.size;
    mai.memoryTypeIndex = mem_type;

    if (dt.AllocateMemory(dev_->device, &mai, nullptr, &out_memory) != VK_SUCCESS) {
        dt.DestroyBuffer(dev_->device, out_buffer, nullptr);
        out_buffer = VK_NULL_HANDLE;
        return false;
    }

    if (dt.BindBufferMemory(dev_->device, out_buffer, out_memory, 0) != VK_SUCCESS) {
        dt.FreeMemory(dev_->device, out_memory, nullptr);
        dt.DestroyBuffer(dev_->device, out_buffer, nullptr);
        out_buffer = VK_NULL_HANDLE;
        out_memory = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool OverlayRenderer::EnsureSharedResources() {
    if (shared_ready_) return true;
    if (shared_init_attempted_) return false;
    shared_init_attempted_ = true;

    auto& dt = dev_->dt;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8_UNORM;
    ici.extent = {font_atlas_.Width(), font_atlas_.Height(), 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (dt.CreateImage(dev_->device, &ici, nullptr, &atlas_image_) != VK_SUCCESS) {
        IGT_LOG_ERROR("Failed to create font atlas VkImage");
        return false;
    }

    VkMemoryRequirements img_req{};
    dt.GetImageMemoryRequirements(dev_->device, atlas_image_, &img_req);
    uint32_t img_mem_type = FindMemoryType(img_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (img_mem_type == UINT32_MAX) {
        img_mem_type = FindMemoryType(img_req.memoryTypeBits, 0);
    }
    if (img_mem_type == UINT32_MAX) {
        IGT_LOG_ERROR("Failed to find memory type for font atlas image");
        return false;
    }

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = img_req.size;
    mai.memoryTypeIndex = img_mem_type;
    if (dt.AllocateMemory(dev_->device, &mai, nullptr, &atlas_memory_) != VK_SUCCESS ||
        dt.BindImageMemory(dev_->device, atlas_image_, atlas_memory_, 0) != VK_SUCCESS) {
        IGT_LOG_ERROR("Failed to allocate/bind font atlas memory");
        return false;
    }

    const VkDeviceSize atlas_bytes = static_cast<VkDeviceSize>(font_atlas_.Width()) * font_atlas_.Height();
    if (!CreateBuffer(
            atlas_bytes,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            atlas_staging_buf_,
            atlas_staging_mem_,
            &atlas_staging_coherent_)) {
        IGT_LOG_ERROR("Failed to create font atlas staging buffer");
        return false;
    }
    if (dt.MapMemory(dev_->device, atlas_staging_mem_, 0, atlas_bytes, 0, &atlas_staging_mapped_) != VK_SUCCESS) {
        IGT_LOG_ERROR("Failed to map font atlas staging buffer");
        return false;
    }

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = atlas_image_;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R8_UNORM;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (dt.CreateImageView(dev_->device, &ivci, nullptr, &atlas_view_) != VK_SUCCESS) {
        return false;
    }

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (dt.CreateSampler(dev_->device, &sci, nullptr, &atlas_sampler_) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    if (dt.CreateDescriptorSetLayout(dev_->device, &dslci, nullptr, &desc_set_layout_) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorPoolSize pool_size{};
    pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    pool_size.descriptorCount = 1;

    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &pool_size;
    if (dt.CreateDescriptorPool(dev_->device, &dpci, nullptr, &desc_pool_) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = desc_pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &desc_set_layout_;
    if (dt.AllocateDescriptorSets(dev_->device, &dsai, &desc_set_) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorImageInfo dii{};
    dii.sampler = atlas_sampler_;
    dii.imageView = atlas_view_;
    dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet wds{};
    wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds.dstSet = desc_set_;
    wds.dstBinding = 0;
    wds.descriptorCount = 1;
    wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wds.pImageInfo = &dii;
    dt.UpdateDescriptorSets(dev_->device, 1, &wds, 0, nullptr);

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(OverlayPushConstants);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &desc_set_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (dt.CreatePipelineLayout(dev_->device, &plci, nullptr, &pipeline_layout_) != VK_SUCCESS) {
        return false;
    }

    VkShaderModuleCreateInfo vsm{};
    vsm.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vsm.codeSize = sizeof(kOverlayVertSpv);
    vsm.pCode = kOverlayVertSpv;
    if (dt.CreateShaderModule(dev_->device, &vsm, nullptr, &vert_shader_) != VK_SUCCESS) {
        return false;
    }

    VkShaderModuleCreateInfo fsm{};
    fsm.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    fsm.codeSize = sizeof(kOverlayFragSpv);
    fsm.pCode = kOverlayFragSpv;
    if (dt.CreateShaderModule(dev_->device, &fsm, nullptr, &frag_shader_) != VK_SUCCESS) {
        return false;
    }

    shared_ready_ = true;
    IGT_LOG_INFO("Shared Vulkan overlay resources initialized (mode=%s, auto_scan=%d, raw=%d)",
                 GuiModeName(gui_mode_), auto_scan_ ? 1 : 0, cfg_.raw_transfer ? 1 : 0);
    return true;
}

void OverlayRenderer::OnCreateSwapchain(
    VkSwapchainKHR swapchain,
    const VkSwapchainCreateInfoKHR& create_info) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto sc = std::make_unique<SwapchainOverlayState>();
    sc->swapchain = swapchain;
    sc->format = create_info.imageFormat;
    sc->extent = create_info.imageExtent;
    sc->image_usage = create_info.imageUsage;
    sc->can_transfer_src = (create_info.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    sc->can_color_attachment = (create_info.imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
    sc->is_srgb = IsSrgbFormat(create_info.imageFormat);

    uint32_t img_count = 0;
    if (dev_->dt.GetSwapchainImagesKHR(dev_->device, swapchain, &img_count, nullptr) == VK_SUCCESS && img_count > 0) {
        sc->images.resize(img_count);
        dev_->dt.GetSwapchainImagesKHR(dev_->device, swapchain, &img_count, sc->images.data());
    }

    IGT_LOG_INFO("Registered swapchain %p (%ux%u, fmt=%d, images=%zu, transfer_src=%d, color_att=%d)",
                 reinterpret_cast<void*>(swapchain),
                 sc->extent.width, sc->extent.height, static_cast<int>(sc->format),
                 sc->images.size(), sc->can_transfer_src ? 1 : 0, sc->can_color_attachment ? 1 : 0);

    swapchains_[swapchain] = std::move(sc);
}

void OverlayRenderer::OnDestroySwapchain(VkSwapchainKHR swapchain) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = swapchains_.find(swapchain);
    if (it == swapchains_.end()) return;

    if (dev_ && dev_->dt.DeviceWaitIdle) {
        dev_->dt.DeviceWaitIdle(dev_->device);
    }
    if (imgui_overlay_) {
        imgui_overlay_->Shutdown();
    }
    if (it->second) {
        DestroySwapchainState(*it->second);
    }
    swapchains_.erase(it);
}

void OverlayRenderer::DestroySwapchainState(SwapchainOverlayState& sc) {
    auto& dt = dev_->dt;
    VkDevice device = dev_->device;

    sc.async_capture_pending = false;
    for (uint32_t i = 0; i < SwapchainOverlayState::kMaxFramesInFlight; ++i) {
        auto& slot = sc.slots[i];
        if (slot.vertex_mapped && slot.vertex_memory != VK_NULL_HANDLE) {
            dt.UnmapMemory(device, slot.vertex_memory);
            slot.vertex_mapped = nullptr;
        }
        if (slot.vertex_buffer != VK_NULL_HANDLE) {
            dt.DestroyBuffer(device, slot.vertex_buffer, nullptr);
            slot.vertex_buffer = VK_NULL_HANDLE;
        }
        if (slot.vertex_memory != VK_NULL_HANDLE) {
            dt.FreeMemory(device, slot.vertex_memory, nullptr);
            slot.vertex_memory = VK_NULL_HANDLE;
        }
        if (slot.render_complete != VK_NULL_HANDLE) {
            dt.DestroySemaphore(device, slot.render_complete, nullptr);
            slot.render_complete = VK_NULL_HANDLE;
        }
        if (slot.fence != VK_NULL_HANDLE) {
            dt.DestroyFence(device, slot.fence, nullptr);
            slot.fence = VK_NULL_HANDLE;
        }
        slot.cmd = VK_NULL_HANDLE;
    }

    if (sc.capture_mapped && sc.capture_memory != VK_NULL_HANDLE) {
        dt.UnmapMemory(device, sc.capture_memory);
        sc.capture_mapped = nullptr;
    }
    if (sc.capture_buffer != VK_NULL_HANDLE) {
        dt.DestroyBuffer(device, sc.capture_buffer, nullptr);
        sc.capture_buffer = VK_NULL_HANDLE;
    }
    if (sc.capture_memory != VK_NULL_HANDLE) {
        dt.FreeMemory(device, sc.capture_memory, nullptr);
        sc.capture_memory = VK_NULL_HANDLE;
    }
    if (sc.blit_image != VK_NULL_HANDLE) {
        dt.DestroyImage(device, sc.blit_image, nullptr);
        sc.blit_image = VK_NULL_HANDLE;
    }
    if (sc.blit_memory != VK_NULL_HANDLE) {
        dt.FreeMemory(device, sc.blit_memory, nullptr);
        sc.blit_memory = VK_NULL_HANDLE;
    }

    for (VkFramebuffer fb : sc.framebuffers) {
        if (fb != VK_NULL_HANDLE) dt.DestroyFramebuffer(device, fb, nullptr);
    }
    sc.framebuffers.clear();

    for (VkImageView iv : sc.image_views) {
        if (iv != VK_NULL_HANDLE) dt.DestroyImageView(device, iv, nullptr);
    }
    sc.image_views.clear();

    if (sc.pipeline != VK_NULL_HANDLE) {
        dt.DestroyPipeline(device, sc.pipeline, nullptr);
        sc.pipeline = VK_NULL_HANDLE;
    }
    if (sc.render_pass != VK_NULL_HANDLE) {
        dt.DestroyRenderPass(device, sc.render_pass, nullptr);
        sc.render_pass = VK_NULL_HANDLE;
    }
    if (sc.command_pool != VK_NULL_HANDLE) {
        dt.DestroyCommandPool(device, sc.command_pool, nullptr);
        sc.command_pool = VK_NULL_HANDLE;
    }
}

bool OverlayRenderer::EnsureSwapchainResources(SwapchainOverlayState& sc, uint32_t queue_family) {
    if (sc.render_pass != VK_NULL_HANDLE && sc.queue_family_index == queue_family) {
        return true;
    }
    if (!EnsureSharedResources()) return false;
    if (sc.images.empty() || !sc.can_color_attachment) return false;

    if (sc.render_pass != VK_NULL_HANDLE) {
        dev_->dt.DeviceWaitIdle(dev_->device);
        if (imgui_overlay_) imgui_overlay_->Shutdown();
        DestroySwapchainState(sc);
    }

    auto& dt = dev_->dt;
    VkDevice device = dev_->device;
    sc.queue_family_index = queue_family;

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = queue_family;
    if (dt.CreateCommandPool(device, &cpci, nullptr, &sc.command_pool) != VK_SUCCESS) {
        return false;
    }

    VkAttachmentDescription color_att{};
    color_att.format = sc.format;
    color_att.samples = VK_SAMPLE_COUNT_1_BIT;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_ref{};
    color_ref.attachment = 0;
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &color_att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 2;
    rpci.pDependencies = deps;

    if (dt.CreateRenderPass(device, &rpci, nullptr, &sc.render_pass) != VK_SUCCESS) {
        DestroySwapchainState(sc);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert_shader_;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag_shader_;
    stages[1].pName = "main";

    VkVertexInputBindingDescription vbind{};
    vbind.binding = 0;
    vbind.stride = sizeof(OverlayVertex);
    vbind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription vattrs[3]{};
    vattrs[0] = {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(OverlayVertex, x)};
    vattrs[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(OverlayVertex, u)};
    vattrs[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(OverlayVertex, r)};

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vbind;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = vattrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rast{};
    rast.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rast.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cb_att{};
    cb_att.blendEnable = VK_TRUE;
    cb_att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cb_att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cb_att.colorBlendOp = VK_BLEND_OP_ADD;
    cb_att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cb_att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cb_att.alphaBlendOp = VK_BLEND_OP_ADD;
    cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cb_att;

    VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    VkGraphicsPipelineCreateInfo gpci{};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rast;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &dyn;
    gpci.layout = pipeline_layout_;
    gpci.renderPass = sc.render_pass;
    gpci.subpass = 0;

    if (dt.CreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, nullptr, &sc.pipeline) != VK_SUCCESS) {
        DestroySwapchainState(sc);
        return false;
    }

    sc.image_views.resize(sc.images.size(), VK_NULL_HANDLE);
    sc.framebuffers.resize(sc.images.size(), VK_NULL_HANDLE);

    for (size_t i = 0; i < sc.images.size(); ++i) {
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = sc.images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = sc.format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        if (dt.CreateImageView(device, &ivci, nullptr, &sc.image_views[i]) != VK_SUCCESS) {
            DestroySwapchainState(sc);
            return false;
        }

        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = sc.render_pass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &sc.image_views[i];
        fbci.width = sc.extent.width;
        fbci.height = sc.extent.height;
        fbci.layers = 1;

        if (dt.CreateFramebuffer(device, &fbci, nullptr, &sc.framebuffers[i]) != VK_SUCCESS) {
            DestroySwapchainState(sc);
            return false;
        }
    }

    VkCommandBuffer cmd_bufs[SwapchainOverlayState::kMaxFramesInFlight]{};
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = sc.command_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = SwapchainOverlayState::kMaxFramesInFlight;

    if (dt.AllocateCommandBuffers(device, &cbai, cmd_bufs) != VK_SUCCESS) {
        DestroySwapchainState(sc);
        return false;
    }

    for (uint32_t i = 0; i < SwapchainOverlayState::kMaxFramesInFlight; ++i) {
        *reinterpret_cast<void**>(cmd_bufs[i]) = *reinterpret_cast<void**>(device);
        sc.slots[i].cmd = cmd_bufs[i];

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (dt.CreateFence(device, &fci, nullptr, &sc.slots[i].fence) != VK_SUCCESS) {
            DestroySwapchainState(sc);
            return false;
        }

        VkSemaphoreCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (dt.CreateSemaphore(device, &smci, nullptr, &sc.slots[i].render_complete) != VK_SUCCESS) {
            DestroySwapchainState(sc);
            return false;
        }
    }

    return true;
}

bool OverlayRenderer::EnsureCaptureBuffer(SwapchainOverlayState& sc) {
    PixelFormat pf = PixelFormat::RGBA8;
    size_t bpp = 4;
    bool direct = TryMapDirectPixelFormat(sc.format, pf, bpp);
    sc.needs_blit_convert = !direct;

    const size_t needed = static_cast<size_t>(sc.extent.width) * sc.extent.height * (direct ? bpp : 4);
    if (needed == 0) return false;

    if (sc.capture_buffer != VK_NULL_HANDLE && sc.capture_size_bytes >= needed) {
        return true;
    }

    auto& dt = dev_->dt;
    if (sc.capture_mapped && sc.capture_memory != VK_NULL_HANDLE) {
        dt.UnmapMemory(dev_->device, sc.capture_memory);
        sc.capture_mapped = nullptr;
    }
    if (sc.capture_buffer != VK_NULL_HANDLE) {
        dt.DestroyBuffer(dev_->device, sc.capture_buffer, nullptr);
        sc.capture_buffer = VK_NULL_HANDLE;
    }
    if (sc.capture_memory != VK_NULL_HANDLE) {
        dt.FreeMemory(dev_->device, sc.capture_memory, nullptr);
        sc.capture_memory = VK_NULL_HANDLE;
    }

    if (!CreateBuffer(
            needed,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
            sc.capture_buffer,
            sc.capture_memory,
            &sc.capture_coherent)) {
        if (!CreateBuffer(
                needed,
                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                sc.capture_buffer,
                sc.capture_memory,
                &sc.capture_coherent)) {
            return false;
        }
    }

    if (dt.MapMemory(dev_->device, sc.capture_memory, 0, needed, 0, &sc.capture_mapped) != VK_SUCCESS) {
        return false;
    }
    sc.capture_size_bytes = needed;

    if (sc.needs_blit_convert && sc.blit_image == VK_NULL_HANDLE) {
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {sc.extent.width, sc.extent.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        if (dt.CreateImage(dev_->device, &ici, nullptr, &sc.blit_image) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        dt.GetImageMemoryRequirements(dev_->device, sc.blit_image, &mr);
        uint32_t mt = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt == UINT32_MAX) mt = FindMemoryType(mr.memoryTypeBits, 0);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = mt;
        if (dt.AllocateMemory(dev_->device, &mai, nullptr, &sc.blit_memory) != VK_SUCCESS ||
            dt.BindImageMemory(dev_->device, sc.blit_image, sc.blit_memory, 0) != VK_SUCCESS) {
            return false;
        }
    }

    return true;
}

bool OverlayRenderer::EnsureVertexBuffer(FrameSyncSlot& slot, size_t needed_bytes) {
    if (needed_bytes == 0) return true;
    if (slot.vertex_buffer != VK_NULL_HANDLE && slot.vertex_capacity_bytes >= needed_bytes) {
        return true;
    }

    auto& dt = dev_->dt;
    if (slot.vertex_mapped && slot.vertex_memory != VK_NULL_HANDLE) {
        dt.UnmapMemory(dev_->device, slot.vertex_memory);
        slot.vertex_mapped = nullptr;
    }
    if (slot.vertex_buffer != VK_NULL_HANDLE) {
        dt.DestroyBuffer(dev_->device, slot.vertex_buffer, nullptr);
        slot.vertex_buffer = VK_NULL_HANDLE;
    }
    if (slot.vertex_memory != VK_NULL_HANDLE) {
        dt.FreeMemory(dev_->device, slot.vertex_memory, nullptr);
        slot.vertex_memory = VK_NULL_HANDLE;
    }

    size_t alloc_size = std::max<size_t>(needed_bytes * 2, 64 * 1024);
    if (!CreateBuffer(
            alloc_size,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            slot.vertex_buffer,
            slot.vertex_memory)) {
        return false;
    }
    if (dt.MapMemory(dev_->device, slot.vertex_memory, 0, alloc_size, 0, &slot.vertex_mapped) != VK_SUCCESS) {
        return false;
    }
    slot.vertex_capacity_bytes = alloc_size;
    return true;
}

void OverlayRenderer::AppendQuad(
    std::vector<OverlayVertex>& verts,
    float x0, float y0, float x1, float y1,
    float u0, float v0, float u1, float v1,
    float r, float g, float b, float a) const {
    verts.push_back({x0, y0, u0, v0, r, g, b, a});
    verts.push_back({x1, y0, u1, v0, r, g, b, a});
    verts.push_back({x1, y1, u1, v1, r, g, b, a});
    verts.push_back({x0, y0, u0, v0, r, g, b, a});
    verts.push_back({x1, y1, u1, v1, r, g, b, a});
    verts.push_back({x0, y1, u0, v1, r, g, b, a});
}

void OverlayRenderer::AppendText(
    std::vector<OverlayVertex>& verts,
    const std::string& utf8_text,
    float x, float y,
    float scale_x, float scale_y,
    float r, float g, float b, float a) {
    float cursor_x = x;
    float baseline_y = y + font_atlas_.Ascent() * scale_y;

    const char* p = utf8_text.data();
    const char* end = p + utf8_text.size();
    while (p < end) {
        uint32_t cp = NextUtf8Codepoint(p, end);
        if (cp == '\n' || cp == '\r') continue;
        const GlyphInfo& gl = font_atlas_.GetGlyph(cp);
        if (gl.width > 0.0f && gl.height > 0.0f) {
            float x0 = cursor_x + gl.xoff * scale_x;
            float y0 = baseline_y + gl.yoff * scale_y;
            float x1 = x0 + gl.width * scale_x;
            float y1 = y0 + gl.height * scale_y;
            AppendQuad(verts, x0, y0, x1, y1, gl.u0, gl.v0, gl.u1, gl.v1, r, g, b, a);
        }
        cursor_x += gl.advance * scale_x;
    }
}

void OverlayRenderer::AppendOutlinedText(
    std::vector<OverlayVertex>& verts,
    const std::string& utf8_text,
    float x, float y,
    float scale_x, float scale_y,
    float r, float g, float b, float a,
    float shadow_radius) {
    if (shadow_radius > 0.1f) {
        static constexpr float kDirs[8][2] = {
            {-1.0f,  0.0f}, { 1.0f,  0.0f}, { 0.0f, -1.0f}, { 0.0f,  1.0f},
            {-0.707f, -0.707f}, { 0.707f, -0.707f}, {-0.707f,  0.707f}, { 0.707f,  0.707f},
        };
        for (const auto& d : kDirs) {
            AppendText(verts, utf8_text,
                       x + d[0] * shadow_radius,
                       y + d[1] * shadow_radius,
                       scale_x, scale_y,
                       0.0f, 0.0f, 0.0f, a);
        }
    }
    AppendText(verts, utf8_text, x, y, scale_x, scale_y, r, g, b, a);
}

void OverlayRenderer::BuildOverlayVertices(
    const SwapchainOverlayState& sc,
    const ClientSnapshot& snap,
    std::vector<OverlayVertex>& out_verts) {
    out_verts.clear();
    if (gui_mode_ == GuiMode::ImGuiFeed) {
        return; // Pure ImGui feed mode draws everything via Dear ImGui
    }

    const float sw = static_cast<float>(sc.extent.width);
    const float sh = static_cast<float>(sc.extent.height);
    const float wu = font_atlas_.SolidWhiteU();
    const float wv = font_atlas_.SolidWhiteV();

    if (cfg_.show_status_badge && gui_mode_ == GuiMode::Overlay) {
        const char* status_text = "R";
        float sr = 0.56f, sg = 0.93f, sb = 0.56f;
        if (!snap.entries.empty()) {
            status_text = "D";
            sr = 0.80f; sg = 0.36f; sb = 0.36f;
        } else if (snap.status == ClientStatus::InProgress) {
            status_text = "...";
            sr = 1.00f; sg = 1.00f; sb = 0.65f;
        } else if (snap.status == ClientStatus::Error) {
            status_text = "E";
            sr = 1.00f; sg = 0.35f; sb = 0.20f;
        }

        font_atlas_.EnsureGlyphsForString(status_text);
        const float badge_h = 24.0f;
        const float badge_scale = badge_h / font_atlas_.BakePixelHeight();
        TextMetrics tm = font_atlas_.MeasureText(status_text, badge_h);

        if (cfg_.draw_backdrop) {
            AppendQuad(out_verts, 4.0f, 4.0f, 16.0f + tm.width, 12.0f + tm.height,
                       wu, wv, wu, wv, 0.0f, 0.0f, 0.0f, 0.65f);
        }
        AppendOutlinedText(out_verts, status_text, 10.0f, 8.0f, badge_scale, badge_scale,
                           sr, sg, sb, 1.0f, std::min(cfg_.shadow_radius, 2.0f));
    }

    for (const auto& entry : snap.entries) {
        const std::string& text = (show_translations_ && !entry.translation.empty())
                                      ? entry.translation
                                      : entry.message;
        if (text.empty()) continue;

        font_atlas_.EnsureGlyphsForString(text);
        const float bake_h = font_atlas_.BakePixelHeight();
        TextMetrics base_tm = font_atlas_.MeasureText(text, bake_h);
        if (base_tm.width <= 0.5f || base_tm.height <= 0.5f) continue;

        float scale_x = 1.0f;
        float scale_y = 1.0f;
        float draw_x = static_cast<float>(entry.x);
        float draw_y = static_cast<float>(entry.y);

        if (cfg_.stretch_to_box && entry.w > 4.0f && entry.h > 4.0f) {
            scale_x = entry.w / base_tm.width;
            scale_y = entry.h / base_tm.height;
        } else {
            float target_h = std::clamp(entry.h > 4.0f ? entry.h : cfg_.font_size, 18.0f, 64.0f);
            float uniform_scale = target_h / base_tm.height;
            float max_w = std::max(64.0f, sw - 16.0f);
            if (base_tm.width * uniform_scale > max_w) {
                uniform_scale = max_w / base_tm.width;
            }
            scale_x = uniform_scale;
            scale_y = uniform_scale;
        }

        float drawn_w = base_tm.width * scale_x;
        float drawn_h = base_tm.height * scale_y;

        draw_x = std::clamp(draw_x, 8.0f, std::max(8.0f, sw - drawn_w - 8.0f));
        if (!cfg_.stretch_to_box && entry.h > drawn_h) {
            draw_y += (entry.h - drawn_h) * 0.5f;
        }
        draw_y = std::clamp(draw_y, 8.0f, std::max(8.0f, sh - drawn_h - 8.0f));

        if (cfg_.draw_backdrop) {
            const float pad = 5.0f;
            float bx0 = std::max(0.0f, std::min(draw_x, static_cast<float>(entry.x)) - pad);
            float by0 = std::max(0.0f, std::min(draw_y, static_cast<float>(entry.y)) - pad);
            float bx1 = std::min(sw, std::max(draw_x + drawn_w, static_cast<float>(entry.x) + entry.w) + pad);
            float by1 = std::min(sh, std::max(draw_y + drawn_h, static_cast<float>(entry.y) + entry.h) + pad);
            AppendQuad(out_verts, bx0, by0, bx1, by1, wu, wv, wu, wv, 0.0f, 0.0f, 0.0f, 0.85f);
        }

        float tr = show_translations_ ? 0.53f : 0.56f;
        float tg = show_translations_ ? 0.81f : 0.93f;
        float tb = show_translations_ ? 0.98f : 0.56f;
        AppendOutlinedText(out_verts, text, draw_x, draw_y, scale_x, scale_y,
                           tr, tg, tb, 1.0f, cfg_.shadow_radius);
    }
}

void OverlayRenderer::RecordAtlasUploadIfNeeded(VkCommandBuffer cmd, SwapchainOverlayState& sc) {
    if (uploaded_atlas_version_ == font_atlas_.Version() && atlas_image_initialized_) {
        return;
    }

    auto& dt = dev_->dt;

    VkFence fences[SwapchainOverlayState::kMaxFramesInFlight];
    uint32_t fence_count = 0;
    for (uint32_t i = 0; i < SwapchainOverlayState::kMaxFramesInFlight; ++i) {
        if (i != sc.current_slot && sc.slots[i].fence != VK_NULL_HANDLE) {
            fences[fence_count++] = sc.slots[i].fence;
        }
    }
    if (fence_count > 0) {
        dt.WaitForFences(dev_->device, fence_count, fences, VK_TRUE, 2'000'000'000ULL);
    }

    const auto& pix = font_atlas_.Pixels();
    std::memcpy(atlas_staging_mapped_, pix.data(), pix.size());
    if (!atlas_staging_coherent_ && dt.FlushMappedMemoryRanges) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = atlas_staging_mem_;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        dt.FlushMappedMemoryRanges(dev_->device, 1, &range);
    }

    VkImageMemoryBarrier to_dst{};
    to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.srcAccessMask = atlas_image_initialized_ ? VK_ACCESS_SHADER_READ_BIT : 0;
    to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_dst.oldLayout = atlas_image_initialized_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image = atlas_image_;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    dt.CmdPipelineBarrier(
        cmd,
        atlas_image_initialized_ ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {font_atlas_.Width(), font_atlas_.Height(), 1};
    dt.CmdCopyBufferToImage(cmd, atlas_staging_buf_, atlas_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier to_shader{};
    to_shader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_shader.image = atlas_image_;
    to_shader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    dt.CmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_shader);

    atlas_image_initialized_ = true;
    uploaded_atlas_version_ = font_atlas_.Version();
}

void OverlayRenderer::RecordCaptureCommands(
    VkCommandBuffer cmd,
    SwapchainOverlayState& sc,
    VkImage swapchain_image) {
    auto& dt = dev_->dt;

    if (!sc.needs_blit_convert) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {sc.extent.width, sc.extent.height, 1};
        dt.CmdCopyImageToBuffer(
            cmd, swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            sc.capture_buffer, 1, &region);
    } else {
        VkImageMemoryBarrier blit_to_dst{};
        blit_to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        blit_to_dst.srcAccessMask = 0;
        blit_to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        blit_to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        blit_to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blit_to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        blit_to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        blit_to_dst.image = sc.blit_image;
        blit_to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        dt.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &blit_to_dst);

        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(sc.extent.width), static_cast<int32_t>(sc.extent.height), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(sc.extent.width), static_cast<int32_t>(sc.extent.height), 1};

        dt.CmdBlitImage(
            cmd,
            swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            sc.blit_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_NEAREST);

        VkImageMemoryBarrier blit_to_src{};
        blit_to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        blit_to_src.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        blit_to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        blit_to_src.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blit_to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blit_to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        blit_to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        blit_to_src.image = sc.blit_image;
        blit_to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        dt.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &blit_to_src);

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {sc.extent.width, sc.extent.height, 1};
        dt.CmdCopyImageToBuffer(
            cmd, sc.blit_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            sc.capture_buffer, 1, &region);
    }

    VkBufferMemoryBarrier buf_barrier{};
    buf_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    buf_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    buf_barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    buf_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buf_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buf_barrier.buffer = sc.capture_buffer;
    buf_barrier.offset = 0;
    buf_barrier.size = VK_WHOLE_SIZE;

    dt.CmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &buf_barrier, 0, nullptr);
}

void OverlayRenderer::ProcessCompletedCapture(SwapchainOverlayState& sc, bool is_debug_overlay_dump) {
    if (!sc.capture_mapped) return;

    if (!sc.capture_coherent && dev_->dt.InvalidateMappedMemoryRanges) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = sc.capture_memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        dev_->dt.InvalidateMappedMemoryRanges(dev_->device, 1, &range);
    }

    PixelFormat pf = PixelFormat::RGBA8;
    size_t bpp = 4;
    if (!sc.needs_blit_convert) {
        TryMapDirectPixelFormat(sc.format, pf, bpp);
    }

    const auto* raw_ptr = static_cast<const uint8_t*>(sc.capture_mapped);
    const size_t pitch = static_cast<size_t>(sc.extent.width) * bpp;

    if (is_debug_overlay_dump) {
        std::vector<uint8_t> bmp = EncodeBMP24(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf);
        WriteFileBytes(cfg_.dump_overlay_path, bmp);
        IGT_LOG_INFO("Wrote post-overlay debug frame to %s (%zu bytes)",
                     cfg_.dump_overlay_path.c_str(), bmp.size());
        return;
    }

    // Fast frame-diff check (<0.15ms): skip OCR if screen is unchanged on automatic scans
    if (!sc.async_capture_forced && cfg_.diff_threshold > 0.0f) {
        FrameDiffGrid grid = ComputeFrameDiffGrid(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf);
        if (has_last_diff_grid_) {
            float diff = ComputeFrameGridDiff(grid, last_diff_grid_);
            if (diff < cfg_.diff_threshold) {
                ++frames_skipped_diff_;
                IGT_LOG_DEBUG("Frame unchanged (diff=%.2f < %.2f), skipping OCR", diff, cfg_.diff_threshold);
                return;
            }
        }
        last_diff_grid_ = grid;
        has_last_diff_grid_ = true;
    } else if (cfg_.diff_threshold > 0.0f) {
        last_diff_grid_ = ComputeFrameDiffGrid(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf);
        has_last_diff_grid_ = true;
    }

    if (!cfg_.dump_screenshot_path.empty()) {
        std::vector<uint8_t> bmp = EncodeBMP24(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf);
        WriteFileBytes(cfg_.dump_screenshot_path, bmp);
        IGT_LOG_INFO("Wrote captured pre-overlay frame to %s (%zu bytes)",
                     cfg_.dump_screenshot_path.c_str(), bmp.size());
    }

    if (!translate_client_) return;

    if (cfg_.raw_transfer) {
        RawBgrFrame frame = EncodeRawBGR24(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf, cfg_.max_capture_width);
        if (!frame.bgr24.empty() && frame.width > 0 && frame.height > 0) {
            float sx = static_cast<float>(sc.extent.width) / static_cast<float>(frame.width);
            float sy = static_cast<float>(sc.extent.height) / static_cast<float>(frame.height);
            translate_client_->SubmitRawFrame(std::move(frame.bgr24), frame.width, frame.height, sx, sy);
        }
    } else {
        std::vector<uint8_t> bmp = EncodeBMP24(raw_ptr, sc.extent.width, sc.extent.height, pitch, pf);
        if (!bmp.empty()) {
            translate_client_->SubmitScreenshot(std::move(bmp));
        }
    }
}

VkResult OverlayRenderer::OnQueuePresent(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    auto& dt = dev_->dt;
    if (!pPresentInfo || pPresentInfo->swapchainCount == 0) {
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }

    uint32_t queue_family = dev_->default_graphics_family;
    bool queue_supports_graphics = false;
    {
        std::lock_guard<std::mutex> qlock(dev_->queue_mutex);
        auto qit = dev_->queues.find(queue);
        if (qit != dev_->queues.end()) {
            queue_family = qit->second.family_index;
            queue_supports_graphics = (qit->second.flags & VK_QUEUE_GRAPHICS_BIT) != 0;
        } else if (queue_family != UINT32_MAX && queue_family < dev_->queue_family_props.size()) {
            queue_supports_graphics = (dev_->queue_family_props[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
        }
    }

    if (!queue_supports_graphics || queue_family == UINT32_MAX) {
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }

    std::lock_guard<std::mutex> lock(mutex_);

    VkSwapchainKHR sc_handle = pPresentInfo->pSwapchains[0];
    uint32_t image_index = pPresentInfo->pImageIndices[0];
    auto it = swapchains_.find(sc_handle);
    if (it == swapchains_.end() || !it->second) {
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }
    SwapchainOverlayState& sc = *it->second;
    if (image_index >= sc.images.size()) {
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }
    if (!EnsureSwapchainResources(sc, queue_family)) {
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }

    const auto now = std::chrono::steady_clock::now();
    float dt_sec = std::chrono::duration<float>(now - last_frame_time_).count();
    last_frame_time_ = now;

    // 0. Non-blocking completion check for any previous async GPU capture (ZERO stall!)
    if (sc.async_capture_pending && dt.GetFenceStatus) {
        VkFence cap_fence = sc.slots[sc.async_capture_slot].fence;
        if (dt.GetFenceStatus(dev_->device, cap_fence) == VK_SUCCESS) {
            ProcessCompletedCapture(sc, false);
            sc.async_capture_pending = false;
        }
    }

    // 1. Poll hotkeys, control socket, and optional mouse state for Dear ImGui
    InputActions actions = input_.Poll(interactive_mode_);
    ClientSnapshot snap = translate_client_ ? translate_client_->GetSnapshot() : ClientSnapshot{};

    if (actions.trigger_interact) {
        interactive_mode_ = !interactive_mode_;
        IGT_LOG_INFO("ImGui mouse interaction: %s", interactive_mode_ ? "ON" : "OFF");
    }
    if (actions.trigger_mode) {
        gui_mode_ = static_cast<GuiMode>((static_cast<int>(gui_mode_) + 1) % 3);
        IGT_LOG_INFO("Switched GUI mode: %s", GuiModeName(gui_mode_));
    }
    if (actions.trigger_toggle) {
        if (gui_mode_ == GuiMode::Overlay) {
            show_translations_ = !show_translations_;
            IGT_LOG_INFO("Toggled overlay text mode: %s", show_translations_ ? "translations" : "source text");
        } else {
            show_source_in_feed_ = !show_source_in_feed_;
            IGT_LOG_INFO("Toggled ImGui feed source display: %s", show_source_in_feed_ ? "ON" : "OFF");
        }
    }
    if (actions.set_auto_on) {
        auto_scan_ = true;
        IGT_LOG_INFO("Auto-scan: ON");
    }
    if (actions.set_auto_off) {
        auto_scan_ = false;
        IGT_LOG_INFO("Auto-scan: PAUSED");
    }
    if (actions.trigger_clear) {
        if (translate_client_) translate_client_->ClearEntries();
        has_last_diff_grid_ = false;
        snap = translate_client_ ? translate_client_->GetSnapshot() : ClientSnapshot{};
        IGT_LOG_INFO("Cleared translation feed and overlay");
    }

    bool trigger_capture = false;
    bool capture_forced = false;

    if (actions.trigger_force_scan || force_next_scan_) {
        trigger_capture = true;
        capture_forced = true;
        force_next_scan_ = false;
    } else if (actions.trigger_translate) {
        if (gui_mode_ == GuiMode::Overlay && !auto_scan_) {
            // Classic manual overlay behavior: G scans, second G clears
            if (!snap.entries.empty()) {
                if (translate_client_) translate_client_->ClearEntries();
                snap = translate_client_ ? translate_client_->GetSnapshot() : ClientSnapshot{};
            } else {
                trigger_capture = true;
                capture_forced = true;
            }
        } else {
            // ImGui feed mode: G toggles auto-scan; turning ON also triggers immediate scan
            auto_scan_ = !auto_scan_;
            IGT_LOG_INFO("Auto-scan toggled via hotkey: %s", auto_scan_ ? "ON" : "PAUSED");
            if (auto_scan_) {
                trigger_capture = true;
                capture_forced = true;
            }
        }
    }

    // Automatic periodic non-blocking capture (with automatic recovery retry if backend was offline)
    if (!trigger_capture && auto_scan_ && !sc.async_capture_pending &&
        translate_client_ && !translate_client_->IsBusy()) {
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_auto_capture_time_).count();
        int effective_interval = (snap.status == ClientStatus::Error)
                                     ? std::max(cfg_.scan_interval_ms, 2000)
                                     : cfg_.scan_interval_ms;
        if (elapsed_ms >= effective_interval) {
            trigger_capture = true;
            capture_forced = (snap.status == ClientStatus::Error);
        }
    }

    // 2. Acquire per-frame sync slot
    FrameSyncSlot& slot = sc.slots[sc.current_slot];
    dt.WaitForFences(dev_->device, 1, &slot.fence, VK_TRUE, 2'000'000'000ULL);
    // If this very slot held an earlier async capture, harvest it right before resetting its fence!
    if (sc.async_capture_pending && sc.async_capture_slot == sc.current_slot) {
        ProcessCompletedCapture(sc, false);
        sc.async_capture_pending = false;
    }
    dt.ResetFences(dev_->device, 1, &slot.fence);

    // 3. Build classic in-place overlay vertices (if in Overlay or Both mode)
    std::vector<OverlayVertex> verts;
    BuildOverlayVertices(sc, snap, verts);
    const size_t vbytes = verts.size() * sizeof(OverlayVertex);
    if (vbytes > 0) {
        if (!EnsureVertexBuffer(slot, vbytes)) {
            verts.clear();
        } else {
            std::memcpy(slot.vertex_mapped, verts.data(), vbytes);
        }
    }

    // Initialize Dear ImGui lazily if needed
    bool draw_imgui = (gui_mode_ == GuiMode::ImGuiFeed || gui_mode_ == GuiMode::Both);
    if (draw_imgui && imgui_overlay_) {
        draw_imgui = imgui_overlay_->EnsureInitialized(
            queue, queue_family, sc.render_pass,
            static_cast<uint32_t>(sc.images.size()), sc.is_srgb);
    }

    bool do_capture = trigger_capture && !sc.async_capture_pending &&
                      sc.can_transfer_src && EnsureCaptureBuffer(sc);
    bool have_content_to_dump = !snap.feed.empty() || !snap.entries.empty();
    bool do_overlay_dump = !do_capture && !sc.async_capture_pending &&
                           !cfg_.dump_overlay_path.empty() && !dumped_overlay_once_ &&
                           have_content_to_dump && sc.can_transfer_src && EnsureCaptureBuffer(sc);

    // 4. Record command buffer
    dt.ResetCommandBuffer(slot.cmd, 0);
    VkCommandBufferBeginInfo cbbi{};
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    dt.BeginCommandBuffer(slot.cmd, &cbbi);

    if (!verts.empty()) {
        RecordAtlasUploadIfNeeded(slot.cmd, sc);
    }

    VkImage target_image = sc.images[image_index];

    if (do_capture) {
        VkImageMemoryBarrier to_src{};
        to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_src.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        to_src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.image = target_image;
        to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dt.CmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &to_src);

        RecordCaptureCommands(slot.cmd, sc, target_image);

        VkImageMemoryBarrier to_att{};
        to_att.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_att.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        to_att.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        to_att.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        to_att.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        to_att.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_att.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_att.image = target_image;
        to_att.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dt.CmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &to_att);
    } else {
        VkImageMemoryBarrier to_att{};
        to_att.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_att.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        to_att.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        to_att.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_att.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        to_att.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_att.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_att.image = target_image;
        to_att.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dt.CmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &to_att);
    }

    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = sc.render_pass;
    rpbi.framebuffer = sc.framebuffers[image_index];
    rpbi.renderArea.offset = {0, 0};
    rpbi.renderArea.extent = sc.extent;
    dt.CmdBeginRenderPass(slot.cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    // Draw classic in-place overlay (if active)
    if (!verts.empty()) {
        dt.CmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sc.pipeline);
        dt.CmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_,
                                 0, 1, &desc_set_, 0, nullptr);

        VkViewport viewport{0.0f, 0.0f, static_cast<float>(sc.extent.width), static_cast<float>(sc.extent.height), 0.0f, 1.0f};
        dt.CmdSetViewport(slot.cmd, 0, 1, &viewport);
        VkRect2D scissor{{0, 0}, sc.extent};
        dt.CmdSetScissor(slot.cmd, 0, 1, &scissor);

        OverlayPushConstants pc{static_cast<float>(sc.extent.width), static_cast<float>(sc.extent.height), sc.is_srgb ? 1u : 0u, 0u};
        dt.CmdPushConstants(slot.cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                            0, sizeof(pc), &pc);

        VkDeviceSize offset = 0;
        dt.CmdBindVertexBuffers(slot.cmd, 0, 1, &slot.vertex_buffer, &offset);
        dt.CmdDraw(slot.cmd, static_cast<uint32_t>(verts.size()), 1, 0, 0);
    }

    // Draw Dear ImGui live translation feed window (if active)
    if (draw_imgui && imgui_overlay_) {
        ImGuiFeedViewState view{};
        view.gui_mode = gui_mode_;
        view.auto_scan = auto_scan_;
        view.show_source = show_source_in_feed_;
        view.interactive = interactive_mode_;
        view.is_srgb = sc.is_srgb;
        view.screen_w = sc.extent.width;
        view.screen_h = sc.extent.height;
        view.delta_time = dt_sec;
        view.frames_skipped_diff = frames_skipped_diff_;
        view.snapshot = &snap;
        view.input = &actions;

        ImGuiUiActions ui_act = imgui_overlay_->Render(slot.cmd, view);
        if (ui_act.clicked_toggle_auto) auto_scan_ = !auto_scan_;
        if (ui_act.clicked_scan_now) force_next_scan_ = true;
        if (ui_act.clicked_toggle_source) show_source_in_feed_ = !show_source_in_feed_;
        if (ui_act.clicked_cycle_mode) {
            gui_mode_ = static_cast<GuiMode>((static_cast<int>(gui_mode_) + 1) % 3);
        }
        if (ui_act.clicked_clear) {
            if (translate_client_) translate_client_->ClearEntries();
            has_last_diff_grid_ = false;
        }
    }

    dt.CmdEndRenderPass(slot.cmd);

    if (do_overlay_dump) {
        VkImageMemoryBarrier to_src{};
        to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_src.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        to_src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_src.image = target_image;
        to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dt.CmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &to_src);

        RecordCaptureCommands(slot.cmd, sc, target_image);

        VkImageMemoryBarrier back_present{};
        back_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        back_present.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        back_present.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        back_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        back_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        back_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back_present.image = target_image;
        back_present.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dt.CmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &back_present);
    }

    dt.EndCommandBuffer(slot.cmd);

    // 5. Submit command buffer chaining game's wait semaphores -> slot.render_complete
    std::vector<VkPipelineStageFlags> wait_stages(
        pPresentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = pPresentInfo->waitSemaphoreCount;
    submit_info.pWaitSemaphores = pPresentInfo->pWaitSemaphores;
    submit_info.pWaitDstStageMask = wait_stages.empty() ? nullptr : wait_stages.data();
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &slot.cmd;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &slot.render_complete;

    VkResult submit_res = dt.QueueSubmit(queue, 1, &submit_info, slot.fence);
    if (submit_res != VK_SUCCESS) {
        IGT_LOG_ERROR("Overlay vkQueueSubmit failed (%d)", static_cast<int>(submit_res));
        return dt.QueuePresentKHR(queue, pPresentInfo);
    }

    if (do_capture) {
        // 100% Asynchronous! Do NOT wait on the fence here; harvest on the next frame with GetFenceStatus!
        sc.async_capture_pending = true;
        sc.async_capture_forced = capture_forced;
        sc.async_capture_slot = sc.current_slot;
        last_auto_capture_time_ = now;
    } else if (do_overlay_dump) {
        if (dt.WaitForFences(dev_->device, 1, &slot.fence, VK_TRUE, 2'000'000'000ULL) == VK_SUCCESS) {
            dumped_overlay_once_ = true;
            ProcessCompletedCapture(sc, true);
        }
    }

    VkPresentInfoKHR modified_present = *pPresentInfo;
    modified_present.waitSemaphoreCount = 1;
    modified_present.pWaitSemaphores = &slot.render_complete;

    sc.current_slot = (sc.current_slot + 1u) % SwapchainOverlayState::kMaxFramesInFlight;
    return dt.QueuePresentKHR(queue, &modified_present);
}

} // namespace igt
