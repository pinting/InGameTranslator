#include "imgui_overlay.h"
#include "logger.h"

#include "imgui.h"
#include "backends/imgui_impl_vulkan.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace igt {

namespace {

std::mutex g_alloc_mutex;
std::unordered_map<VkDevice, PFN_vkAllocateCommandBuffers> g_real_alloc_cmds;

// Wrapper for vkAllocateCommandBuffers called internally by imgui_impl_vulkan
// (e.g., during ImGui_ImplVulkan_CreateFontsTexture). Propagates the loader
// dispatch pointer from VkDevice to each allocated VkCommandBuffer so downstream
// layers (like VK_LAYER_KHRONOS_validation) never crash on dispatch lookup.
VKAPI_ATTR VkResult VKAPI_CALL WrappedImGuiAllocateCommandBuffers(
    VkDevice device,
    const VkCommandBufferAllocateInfo* pAllocateInfo,
    VkCommandBuffer* pCommandBuffers) {
    PFN_vkAllocateCommandBuffers real_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        auto it = g_real_alloc_cmds.find(device);
        if (it != g_real_alloc_cmds.end()) real_fn = it->second;
    }
    if (!real_fn) return VK_ERROR_INITIALIZATION_FAILED;

    VkResult res = real_fn(device, pAllocateInfo, pCommandBuffers);
    if (res == VK_SUCCESS && pAllocateInfo && pCommandBuffers) {
        void* dispatch_ptr = *reinterpret_cast<void**>(device);
        for (uint32_t i = 0; i < pAllocateInfo->commandBufferCount; ++i) {
            *reinterpret_cast<void**>(pCommandBuffers[i]) = dispatch_ptr;
        }
    }
    return res;
}

bool IsInstanceLevelFunction(const char* name) {
    return std::strncmp(name, "vkGetPhysicalDevice", 19) == 0 ||
           std::strncmp(name, "vkEnumeratePhysicalDevice", 25) == 0 ||
           std::strcmp(name, "vkDestroySurfaceKHR") == 0 ||
           std::strcmp(name, "vkDestroyInstance") == 0 ||
           std::strcmp(name, "vkCreateDevice") == 0;
}

PFN_vkVoidFunction ImGuiVkLoader(const char* function_name, void* user_data) {
    auto* dev = static_cast<DeviceData*>(user_data);
    if (!dev || !function_name) return nullptr;

    if (std::strcmp(function_name, "vkAllocateCommandBuffers") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(WrappedImGuiAllocateCommandBuffers);
    }

    if (IsInstanceLevelFunction(function_name)) {
        if (dev->instance_data && dev->instance_data->dt.GetInstanceProcAddr) {
            return dev->instance_data->dt.GetInstanceProcAddr(
                dev->instance_data->instance, function_name);
        }
        return nullptr;
    }

    if (dev->dt.GetDeviceProcAddr) {
        PFN_vkVoidFunction fn = dev->dt.GetDeviceProcAddr(dev->device, function_name);
        if (fn) return fn;
    }
    if (dev->instance_data && dev->instance_data->dt.GetInstanceProcAddr) {
        return dev->instance_data->dt.GetInstanceProcAddr(
            dev->instance_data->instance, function_name);
    }
    return nullptr;
}

float SrgbChannelToLinear(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

ImVec4 MakeColor(float r, float g, float b, float a, bool is_srgb) {
    if (is_srgb) {
        return ImVec4(SrgbChannelToLinear(r), SrgbChannelToLinear(g), SrgbChannelToLinear(b), a);
    }
    return ImVec4(r, g, b, a);
}

bool FileExists(const std::string& p) {
    std::ifstream f(p);
    return f.good();
}

std::string FindSystemFontPath(const std::string& preferred) {
    if (!preferred.empty() && FileExists(preferred)) return preferred;
#ifdef _WIN32
    static const char* kCandidates[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\consola.ttf",
    };
#else
    static const char* kCandidates[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/truetype/inter/Inter-Regular.ttf",
    };
#endif
    for (const char* c : kCandidates) {
        if (FileExists(c)) return c;
    }
    return {};
}

} // namespace

ImGuiOverlay::ImGuiOverlay(DeviceData* device_data, const Config& cfg)
    : dev_(device_data), cfg_(cfg) {}

ImGuiOverlay::~ImGuiOverlay() {
    Shutdown();
}

void ImGuiOverlay::Shutdown() {
    if (!dev_ || dev_->device == VK_NULL_HANDLE) return;

    if (initialized_) {
        if (dev_->dt.DeviceWaitIdle) {
            dev_->dt.DeviceWaitIdle(dev_->device);
        }
        ImGui::SetCurrentContext(ctx_);
        ImGui_ImplVulkan_Shutdown();
        initialized_ = false;
    }
    if (ctx_) {
        ImGui::DestroyContext(ctx_);
        ctx_ = nullptr;
    }
    if (desc_pool_ != VK_NULL_HANDLE && dev_->dt.DestroyDescriptorPool) {
        dev_->dt.DestroyDescriptorPool(dev_->device, desc_pool_, nullptr);
        desc_pool_ = VK_NULL_HANDLE;
    }
    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        g_real_alloc_cmds.erase(dev_->device);
    }
    bound_render_pass_ = VK_NULL_HANDLE;
    bound_queue_family_ = UINT32_MAX;
}

void ImGuiOverlay::LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Never pollute game working directory with imgui.ini
    io.LogFilename = nullptr;

    std::string font_path = FindSystemFontPath(cfg_.font_path);
    if (!font_path.empty()) {
        static const ImWchar kRanges[] = {
            0x0020, 0x00FF, // Basic Latin + Latin-1 Supplement (Spanish, French, German, Portuguese, etc.)
            0x0100, 0x017F, // Latin Extended-A (Polish, Czech, Hungarian, Turkish, etc.)
            0x0400, 0x052F, // Cyrillic
            0x2000, 0x206F, // General Punctuation (em-dash, curly quotes, ellipsis)
            0,
        };
        float px_size = std::clamp(cfg_.font_size * 0.72f, 14.0f, 32.0f);
        ImFont* font = io.Fonts->AddFontFromFileTTF(font_path.c_str(), px_size, nullptr, kRanges);
        if (font) {
            IGT_LOG_INFO("ImGui loaded TTF font: %s (%.1fpx)", font_path.c_str(), px_size);
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

void ImGuiOverlay::ApplyTheme(bool is_srgb) {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 5.0f;
    st.FrameRounding = 4.0f;
    st.ScrollbarRounding = 6.0f;
    st.WindowPadding = ImVec2(10.0f, 8.0f);
    st.ItemSpacing = ImVec2(6.0f, 5.0f);
    st.WindowBorderSize = 1.0f;
    st.ScrollbarSize = 10.0f;

    auto& cols = st.Colors;
    cols[ImGuiCol_WindowBg]        = MakeColor(0.05f, 0.07f, 0.11f, cfg_.window_alpha, is_srgb);
    cols[ImGuiCol_ChildBg]         = MakeColor(0.03f, 0.05f, 0.08f, 0.65f, is_srgb);
    cols[ImGuiCol_Border]          = MakeColor(0.28f, 0.46f, 0.68f, 0.65f, is_srgb);
    cols[ImGuiCol_TitleBg]         = MakeColor(0.07f, 0.11f, 0.18f, 0.97f, is_srgb);
    cols[ImGuiCol_TitleBgActive]   = MakeColor(0.09f, 0.15f, 0.25f, 0.98f, is_srgb);
    cols[ImGuiCol_Text]            = MakeColor(0.92f, 0.96f, 1.00f, 1.00f, is_srgb);
    cols[ImGuiCol_TextDisabled]    = MakeColor(0.55f, 0.63f, 0.72f, 1.00f, is_srgb);
    cols[ImGuiCol_Button]          = MakeColor(0.15f, 0.25f, 0.38f, 0.85f, is_srgb);
    cols[ImGuiCol_ButtonHovered]   = MakeColor(0.22f, 0.38f, 0.58f, 0.95f, is_srgb);
    cols[ImGuiCol_ButtonActive]    = MakeColor(0.18f, 0.48f, 0.72f, 1.00f, is_srgb);
    cols[ImGuiCol_Separator]       = MakeColor(0.25f, 0.36f, 0.50f, 0.45f, is_srgb);
    cols[ImGuiCol_ScrollbarBg]     = MakeColor(0.04f, 0.05f, 0.08f, 0.40f, is_srgb);
    cols[ImGuiCol_ScrollbarGrab]   = MakeColor(0.25f, 0.42f, 0.62f, 0.75f, is_srgb);
    applied_srgb_theme_ = is_srgb;
}

bool ImGuiOverlay::EnsureInitialized(
    VkQueue queue,
    uint32_t queue_family,
    VkRenderPass render_pass,
    uint32_t image_count,
    bool is_srgb) {
    if (initialized_ && bound_render_pass_ == render_pass && bound_queue_family_ == queue_family) {
        if (applied_srgb_theme_ != is_srgb) {
            ImGui::SetCurrentContext(ctx_);
            ApplyTheme(is_srgb);
        }
        return true;
    }

    if (initialized_) {
        Shutdown();
    }

    if (!dev_ || !dev_->instance_data || dev_->device == VK_NULL_HANDLE || render_pass == VK_NULL_HANDLE) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        g_real_alloc_cmds[dev_->device] = dev_->dt.AllocateCommandBuffers;
    }

    // Create dedicated descriptor pool for Dear ImGui
    VkDescriptorPoolSize pool_size{};
    pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    pool_size.descriptorCount = 8;

    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets = 8;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &pool_size;

    if (dev_->dt.CreateDescriptorPool(dev_->device, &dpci, nullptr, &desc_pool_) != VK_SUCCESS) {
        IGT_LOG_ERROR("ImGui: failed to create descriptor pool");
        return false;
    }

    ctx_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx_);
    LoadFonts();
    ApplyTheme(is_srgb);

    if (!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_0, ImGuiVkLoader, dev_)) {
        IGT_LOG_ERROR("ImGui: ImGui_ImplVulkan_LoadFunctions failed");
        Shutdown();
        return false;
    }

    ImGui_ImplVulkan_InitInfo init_info{};
    init_info.ApiVersion = VK_API_VERSION_1_0;
    init_info.Instance = dev_->instance_data->instance;
    init_info.PhysicalDevice = dev_->physical_device;
    init_info.Device = dev_->device;
    init_info.QueueFamily = queue_family;
    init_info.Queue = queue;
    init_info.DescriptorPool = desc_pool_;
    init_info.RenderPass = render_pass;
    init_info.MinImageCount = std::max(2u, image_count);
    init_info.ImageCount = std::max(2u, image_count);
    init_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        IGT_LOG_ERROR("ImGui: ImGui_ImplVulkan_Init failed");
        Shutdown();
        return false;
    }

    if (!ImGui_ImplVulkan_CreateFontsTexture()) {
        IGT_LOG_ERROR("ImGui: ImGui_ImplVulkan_CreateFontsTexture failed");
        Shutdown();
        return false;
    }

    bound_render_pass_ = render_pass;
    bound_queue_family_ = queue_family;
    initialized_ = true;
    IGT_LOG_INFO("Dear ImGui Vulkan overlay initialized (images=%u, srgb=%d)", image_count, is_srgb ? 1 : 0);
    return true;
}

ImGuiUiActions ImGuiOverlay::Render(VkCommandBuffer cmd, const ImGuiFeedViewState& state) {
    ImGuiUiActions ui_actions{};
    if (!initialized_ || !ctx_) return ui_actions;

    ImGui::SetCurrentContext(ctx_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(state.screen_w), static_cast<float>(state.screen_h));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    io.DeltaTime = std::clamp(state.delta_time, 1.0f / 240.0f, 0.25f);

    if (state.interactive && state.input && state.input->mouse_valid) {
        io.AddMousePosEvent(state.input->mouse_x, state.input->mouse_y);
        io.AddMouseButtonEvent(0, state.input->mouse_left);
    } else {
        io.AddMouseButtonEvent(0, false);
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();

    const float sw = static_cast<float>(state.screen_w);
    const float sh = static_cast<float>(state.screen_h);
    const float win_w = std::min(cfg_.window_w, std::max(200.0f, sw - 24.0f));
    const float win_h = std::min(cfg_.window_h, std::max(120.0f, sh - 24.0f));
    const float def_x = (cfg_.window_x >= 0.0f) ? cfg_.window_x : std::max(12.0f, sw - win_w - 16.0f);
    const float def_y = (cfg_.window_y >= 0.0f) ? cfg_.window_y : std::max(12.0f, sh - win_h - 16.0f);

    ImGui::SetNextWindowPos(ImVec2(def_x, def_y), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoCollapse;
    if (!state.interactive) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    const ClientSnapshot* snap = state.snapshot;
    const bool is_srgb = state.is_srgb;

    char title_buf[160];
    if (snap && snap->last_total_ms > 0.0f && !snap->engine_name.empty()) {
        std::snprintf(title_buf, sizeof(title_buf),
                      "InGameTranslator  |  %.0fms  %s###IGTFeedWindow",
                      snap->last_total_ms, snap->engine_name.c_str());
    } else if (snap && snap->last_total_ms > 0.0f) {
        std::snprintf(title_buf, sizeof(title_buf),
                      "InGameTranslator  |  %.0fms###IGTFeedWindow",
                      snap->last_total_ms);
    } else {
        std::snprintf(title_buf, sizeof(title_buf), "InGameTranslator###IGTFeedWindow");
    }

    if (ImGui::Begin(title_buf, nullptr, flags)) {
        // 1. Compact status + controls bar
        const char* badge = "READY";
        ImVec4 badge_col = MakeColor(0.45f, 0.92f, 0.55f, 1.0f, is_srgb);
        if (snap && snap->status == ClientStatus::Error) {
            badge = "ERROR";
            badge_col = MakeColor(1.00f, 0.38f, 0.30f, 1.0f, is_srgb);
        } else if (snap && snap->status == ClientStatus::InProgress) {
            badge = "SCAN...";
            badge_col = MakeColor(1.00f, 0.90f, 0.42f, 1.0f, is_srgb);
        } else if (state.auto_scan) {
            badge = "AUTO";
            badge_col = MakeColor(0.40f, 0.94f, 0.58f, 1.0f, is_srgb);
        } else {
            badge = "PAUSED";
            badge_col = MakeColor(0.95f, 0.72f, 0.35f, 1.0f, is_srgb);
        }

        ImGui::TextColored(badge_col, "[%s]", badge);
        if (snap && snap->last_ocr_ms > 0.0f) {
            ImGui::SameLine();
            ImGui::TextDisabled("OCR %.0fms  TR %.0fms", snap->last_ocr_ms, snap->last_translate_ms);
        }

        if (state.interactive) {
            ImGui::SameLine();
            if (ImGui::SmallButton(state.auto_scan ? "Pause" : "Auto")) {
                ui_actions.clicked_toggle_auto = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Scan")) {
                ui_actions.clicked_scan_now = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(state.show_source ? "Src:On" : "Src:Off")) {
                ui_actions.clicked_toggle_source = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Mode")) {
                ui_actions.clicked_cycle_mode = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear")) {
                ui_actions.clicked_clear = true;
            }
        }

        ImGui::Separator();

        // 2. Auto-scrolling live feed of NEW text pieces + translations
        const float footer_h = ImGui::GetFrameHeightWithSpacing() * 0.85f;
        if (ImGui::BeginChild("IGTFeedScroll", ImVec2(0.0f, -footer_h), false, ImGuiWindowFlags_None)) {
            if (snap && snap->status == ClientStatus::Error && !snap->last_error.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, MakeColor(1.00f, 0.45f, 0.38f, 1.0f, is_srgb));
                ImGui::TextWrapped("Backend error: %s", snap->last_error.c_str());
                ImGui::PopStyleColor();
                ImGui::Separator();
            }

            if (!snap || snap->feed.empty()) {
                ImGui::TextDisabled(
                    state.auto_scan
                        ? "Watching screen for new text... (%s: pause, %s: clear)"
                        : "Paused. Press %s to resume auto-scan.",
                    cfg_.translate_key.c_str(), cfg_.clear_key.c_str());
            } else {
                const ImVec4 src_col = MakeColor(0.62f, 0.88f, 0.66f, 0.92f, is_srgb);
                const ImVec4 tr_col = MakeColor(0.55f, 0.85f, 1.00f, 1.00f, is_srgb);
                const ImVec4 ts_col = MakeColor(0.50f, 0.58f, 0.68f, 0.85f, is_srgb);

                for (size_t i = 0; i < snap->feed.size(); ++i) {
                    const auto& item = snap->feed[i];
                    if (state.show_source && !item.message.empty()) {
                        ImGui::TextColored(ts_col, "%s", item.timestamp.c_str());
                        ImGui::SameLine();
                        ImGui::PushStyleColor(ImGuiCol_Text, src_col);
                        ImGui::TextWrapped("%s", item.message.c_str());
                        ImGui::PopStyleColor();
                    }
                    if (!item.translation.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, tr_col);
                        ImGui::TextWrapped("%s", item.translation.c_str());
                        ImGui::PopStyleColor();
                    }
                    if (i + 1 < snap->feed.size()) {
                        ImGui::Separator();
                    }
                }

                if (snap->feed_revision != last_seen_feed_rev_) {
                    ImGui::SetScrollHereY(1.0f);
                    last_seen_feed_rev_ = snap->feed_revision;
                }
            }
        }
        ImGui::EndChild();

        // 3. Compact 1-line hotkey footer
        ImGui::TextDisabled("%s:%s  %s:Src  %s:%s  %s:Mouse%s  %s:Clear",
                            cfg_.translate_key.c_str(),
                            state.auto_scan ? "Pause" : "Auto",
                            cfg_.toggle_key.c_str(),
                            cfg_.mode_key.c_str(),
                            GuiModeName(state.gui_mode),
                            cfg_.interact_key.c_str(),
                            state.interactive ? "*" : "",
                            cfg_.clear_key.c_str());
    }
    ImGui::End();

    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
    return ui_actions;
}

} // namespace igt
