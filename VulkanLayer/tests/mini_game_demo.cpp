// Small animated Vulkan RPG "mini-game" that renders a moving hero, NPC, HUD, and
// advancing Spanish dialogue scenes into a VkSwapchainKHR.
//
// Used both as a real zero-mock integration test for VK_LAYER_INGAME_TRANSLATOR +
// RapidOCR + CTranslate2, and as a standalone interactive demo:
//   ENABLE_INGAME_TRANSLATOR=1 ./mini_game_demo --interactive

#include "font_atlas.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

struct DialogueScene {
    const char* speaker;
    const char* line1;
    const char* line2;
    uint8_t sky_r, sky_g, sky_b;
};

static const DialogueScene kScenes[] = {
    {
        "Guardia del Refugio",
        "Bienvenido al Refugio!",
        "La puerta esta cerrada por tu seguridad.",
        18, 30, 54,
    },
    {
        "Comerciante",
        "Necesitas suministros o medicinas",
        "para continuar el viaje?",
        26, 38, 42,
    },
    {
        "Terminal de Seguridad",
        "Presiona el boton rojo para abrir",
        "la compuerta principal.",
        36, 22, 44,
    },
};

void CheckVk(VkResult res, const char* what) {
    if (res != VK_SUCCESS) {
        std::fprintf(stderr, "[mini_game_demo] Vulkan error %d at %s\n", static_cast<int>(res), what);
        std::exit(1);
    }
}

uint32_t FindMemType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags flags) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) {
            return i;
        }
    }
    return UINT32_MAX;
}

class Canvas {
public:
    Canvas(uint32_t w, uint32_t h, bool is_bgra)
        : w_(w), h_(h), is_bgra_(is_bgra), data_(static_cast<size_t>(w) * h * 4, 255) {}

    void FillRect(int x0, int y0, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        int x1 = std::min(static_cast<int>(w_), x0 + w);
        int y1 = std::min(static_cast<int>(h_), y0 + h);
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        float alpha = static_cast<float>(a) / 255.0f;
        float inv = 1.0f - alpha;
        for (int y = y0; y < y1; ++y) {
            uint8_t* row = &data_[static_cast<size_t>(y) * w_ * 4];
            for (int x = x0; x < x1; ++x) {
                uint8_t* p = row + static_cast<size_t>(x) * 4;
                uint8_t c0 = is_bgra_ ? b : r;
                uint8_t c1 = g;
                uint8_t c2 = is_bgra_ ? r : b;
                if (a == 255) {
                    p[0] = c0; p[1] = c1; p[2] = c2; p[3] = 255;
                } else {
                    p[0] = static_cast<uint8_t>(p[0] * inv + c0 * alpha);
                    p[1] = static_cast<uint8_t>(p[1] * inv + c1 * alpha);
                    p[2] = static_cast<uint8_t>(p[2] * inv + c2 * alpha);
                    p[3] = 255;
                }
            }
        }
    }

    void StrokeRect(int x, int y, int w, int h, int t, uint8_t r, uint8_t g, uint8_t b) {
        FillRect(x, y, w, t, r, g, b);
        FillRect(x, y + h - t, w, t, r, g, b);
        FillRect(x, y, t, h, r, g, b);
        FillRect(x + w - t, y, t, h, r, g, b);
    }

    void DrawText(
        igt::FontAtlas& atlas,
        const std::string& text,
        int x_start,
        int y_start,
        float scale,
        uint8_t r, uint8_t g, uint8_t b) {
        atlas.EnsureGlyphsForString(text);
        const auto& apix = atlas.Pixels();
        const uint32_t aw = atlas.Width();
        const uint32_t ah = atlas.Height();

        float cursor_x = static_cast<float>(x_start);
        float baseline_y = static_cast<float>(y_start) + atlas.Ascent() * scale;

        const char* p = text.data();
        const char* end = p + text.size();
        while (p < end) {
            uint32_t cp = igt::NextUtf8Codepoint(p, end);
            const auto& gl = atlas.GetGlyph(cp);
            if (gl.width > 0 && gl.height > 0) {
                int gx0 = static_cast<int>(gl.u0 * aw + 0.5f);
                int gy0 = static_cast<int>(gl.v0 * ah + 0.5f);
                int gw = static_cast<int>(gl.width + 0.5f);
                int gh = static_cast<int>(gl.height + 0.5f);

                int dst_x0 = static_cast<int>(cursor_x + gl.xoff * scale);
                int dst_y0 = static_cast<int>(baseline_y + gl.yoff * scale);
                int dst_w = std::max(1, static_cast<int>(gl.width * scale));
                int dst_h = std::max(1, static_cast<int>(gl.height * scale));

                for (int dy = 0; dy < dst_h; ++dy) {
                    int py = dst_y0 + dy;
                    if (py < 0 || py >= static_cast<int>(h_)) continue;
                    int sy = gy0 + (dy * gh) / dst_h;
                    for (int dx = 0; dx < dst_w; ++dx) {
                        int px = dst_x0 + dx;
                        if (px < 0 || px >= static_cast<int>(w_)) continue;
                        int sx = gx0 + (dx * gw) / dst_w;
                        uint8_t cov = apix[static_cast<size_t>(sy) * aw + static_cast<size_t>(sx)];
                        if (cov > 8) {
                            uint8_t* dst = &data_[(static_cast<size_t>(py) * w_ + static_cast<size_t>(px)) * 4];
                            float a = static_cast<float>(cov) / 255.0f;
                            uint8_t c0 = is_bgra_ ? b : r;
                            uint8_t c1 = g;
                            uint8_t c2 = is_bgra_ ? r : b;
                            dst[0] = static_cast<uint8_t>(dst[0] * (1.0f - a) + c0 * a);
                            dst[1] = static_cast<uint8_t>(dst[1] * (1.0f - a) + c1 * a);
                            dst[2] = static_cast<uint8_t>(dst[2] * (1.0f - a) + c2 * a);
                            dst[3] = 255;
                        }
                    }
                }
            }
            cursor_x += gl.advance * scale;
        }
    }

    const uint8_t* Data() const { return data_.data(); }
    size_t SizeBytes() const { return data_.size(); }

private:
    uint32_t w_;
    uint32_t h_;
    bool is_bgra_;
    std::vector<uint8_t> data_;
};

void RenderMiniGameFrame(Canvas& c, igt::FontAtlas& atlas, uint32_t w, uint32_t h, int scene_idx, int frame) {
    const DialogueScene& sc = kScenes[scene_idx % 3];

    // 1. Sky / Vault wall background
    c.FillRect(0, 0, static_cast<int>(w), static_cast<int>(h), sc.sky_r, sc.sky_g, sc.sky_b);

    // Subtle animated stars / wall lights
    for (int i = 0; i < 18; ++i) {
        int sx = ((i * 137 + frame) % static_cast<int>(w - 20)) + 10;
        int sy = 50 + (i * 53) % 180;
        uint8_t glow = static_cast<uint8_t>(160 + (i * 17 + frame * 3) % 90);
        c.FillRect(sx, sy, 4, 4, glow, glow, 220);
    }

    // 2. Floor / corridor
    int floor_y = static_cast<int>(h) - 210;
    c.FillRect(0, floor_y, static_cast<int>(w), static_cast<int>(h) - floor_y, 34, 42, 52);
    c.FillRect(0, floor_y, static_cast<int>(w), 4, 70, 92, 118);

    // Vault door silhouette in center-left
    c.FillRect(120, floor_y - 140, 110, 140, 58, 68, 82);
    c.StrokeRect(120, floor_y - 140, 110, 140, 4, 150, 165, 185);
    c.FillRect(160, floor_y - 95, 30, 30, 210, 170, 50); // Vault emblem

    // 3. Animated hero character (gently walking/bobbing)
    int hero_x = 280 + static_cast<int>(std::sin(frame * 0.08f) * 28.0f);
    int bob = static_cast<int>(std::abs(std::sin(frame * 0.16f)) * 5.0f);
    int hero_y = floor_y - 84 - bob;
    c.FillRect(hero_x + 8, hero_y, 24, 24, 235, 200, 170);        // head
    c.FillRect(hero_x + 4, hero_y + 24, 32, 36, 45, 110, 210);    // vault jumpsuit
    c.FillRect(hero_x + 14, hero_y + 28, 12, 20, 220, 185, 50);   // gold stripe
    c.FillRect(hero_x + 6, hero_y + 60, 10, 24, 30, 60, 110);     // left leg
    c.FillRect(hero_x + 24, hero_y + 60, 10, 24, 30, 60, 110);    // right leg

    // 4. NPC sprite standing on the right
    int npc_x = 460;
    int npc_y = floor_y - 84;
    c.FillRect(npc_x + 8, npc_y, 24, 24, 225, 190, 160);
    c.FillRect(npc_x + 4, npc_y + 24, 32, 36, 65, 145, 105);
    c.FillRect(npc_x + 6, npc_y + 60, 10, 24, 42, 55, 65);
    c.FillRect(npc_x + 24, npc_y + 60, 10, 24, 42, 55, 65);

    // 5. Minimal game HUD at top-left (tests HUD number filtering too)
    c.FillRect(16, 14, 150, 28, 12, 18, 28, 200);
    c.StrokeRect(16, 14, 150, 28, 2, 75, 180, 110);
    c.FillRect(24, 21, 95, 14, 70, 205, 105); // HP bar
    c.DrawText(atlas, "95", 128, 16, 0.65f, 200, 255, 210);

    // 6. RPG Dialogue Box (positioned in upper-left / mid-left so bottom-right ImGui window never covers it!)
    const int box_x = 28;
    const int box_y = 56;
    const int box_w = 660;
    const int box_h = 166;
    c.FillRect(box_x, box_y, box_w, box_h, 10, 14, 22, 236);
    c.StrokeRect(box_x, box_y, box_w, box_h, 2, 130, 175, 225);

    // Speaker header bar + separator line (just like a real RPG dialogue box)
    c.FillRect(box_x + 2, box_y + 2, box_w - 4, 42, 20, 28, 44, 240);
    c.FillRect(box_x + 2, box_y + 44, box_w - 4, 2, 85, 120, 165);
    c.DrawText(atlas, sc.speaker, box_x + 18, box_y + 10, 0.85f, 255, 218, 105);

    // Crisp white Spanish dialogue lines
    c.DrawText(atlas, sc.line1, box_x + 18, box_y + 68, 0.92f, 250, 252, 255);
    c.DrawText(atlas, sc.line2, box_x + 18, box_y + 108, 0.92f, 250, 252, 255);
}

} // namespace

int main(int argc, char** argv) {
    bool interactive = false;
    int scene_duration_ms = 2200;
    int total_scenes = 3;
    int frame_sleep_ms = 25;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--interactive") == 0) {
            interactive = true;
        } else if (std::strcmp(argv[i], "--scene-ms") == 0 && i + 1 < argc) {
            scene_duration_ms = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--scenes") == 0 && i + 1 < argc) {
            total_scenes = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--sleep-ms") == 0 && i + 1 < argc) {
            frame_sleep_ms = std::atoi(argv[++i]);
        }
    }

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        std::fprintf(stderr, "[mini_game_demo] Failed to open X11 display\n");
        return 1;
    }

    const uint32_t width = 1024;
    const uint32_t height = 576;
    int screen = DefaultScreen(dpy);
    Window win = XCreateSimpleWindow(
        dpy, RootWindow(dpy, screen),
        40, 40, width, height, 0,
        BlackPixel(dpy, screen), BlackPixel(dpy, screen));
    XStoreName(dpy, win, "InGameTranslator Mini-Game Demo (Vulkan)");
    XSelectInput(dpy, win, StructureNotifyMask | KeyPressMask);
    XMapWindow(dpy, win);
    XFlush(dpy);

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "InGameTranslatorMiniGame";
    app_info.apiVersion = VK_API_VERSION_1_1;

    const char* inst_exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = inst_exts;

    VkInstance instance = VK_NULL_HANDLE;
    CheckVk(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");

    VkXlibSurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    sci.dpy = dpy;
    sci.window = win;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    CheckVk(vkCreateXlibSurfaceKHR(instance, &sci, nullptr, &surface), "vkCreateXlibSurfaceKHR");

    uint32_t pd_count = 0;
    CheckVk(vkEnumeratePhysicalDevices(instance, &pd_count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> pds(pd_count);
    CheckVk(vkEnumeratePhysicalDevices(instance, &pd_count, pds.data()), "vkEnumeratePhysicalDevices2");
    VkPhysicalDevice phys = pds[0];

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qf_count);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, qfs.data());

    uint32_t gfx_family = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; ++i) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(phys, i, surface, &present);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
            gfx_family = i;
            break;
        }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci{};
    dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    dqci.queueFamilyIndex = gfx_family;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &prio;

    const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;

    VkDevice device = VK_NULL_HANDLE;
    CheckVk(vkCreateDevice(phys, &dci, nullptr, &device), "vkCreateDevice");

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, gfx_family, 0, &queue);

    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &fmt_count, fmts.data());
    VkSurfaceFormatKHR chosen_fmt = fmts[0];
    for (const auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_SRGB) {
            chosen_fmt = f;
            break;
        }
    }

    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps);
    VkExtent2D extent = (caps.currentExtent.width != UINT32_MAX) ? caps.currentExtent : VkExtent2D{width, height};
    uint32_t img_count = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

    VkSwapchainCreateInfoKHR scci{};
    scci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    scci.surface = surface;
    scci.minImageCount = img_count;
    scci.imageFormat = chosen_fmt.format;
    scci.imageColorSpace = chosen_fmt.colorSpace;
    scci.imageExtent = extent;
    scci.imageArrayLayers = 1;
    scci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    scci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    scci.preTransform = caps.currentTransform;
    scci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    scci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    scci.clipped = VK_TRUE;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    CheckVk(vkCreateSwapchainKHR(device, &scci, nullptr, &swapchain), "vkCreateSwapchainKHR");

    uint32_t sc_cnt = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &sc_cnt, nullptr);
    std::vector<VkImage> sc_images(sc_cnt);
    vkGetSwapchainImagesKHR(device, swapchain, &sc_cnt, sc_images.data());

    // Host-visible upload staging buffer
    const size_t frame_bytes = static_cast<size_t>(extent.width) * extent.height * 4;
    VkBuffer frame_buf = VK_NULL_HANDLE;
    VkDeviceMemory frame_mem = VK_NULL_HANDLE;
    void* frame_mapped = nullptr;
    {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = frame_bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CheckVk(vkCreateBuffer(device, &bci, nullptr, &frame_buf), "vkCreateBuffer");

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, frame_buf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(mem_props, mr.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        CheckVk(vkAllocateMemory(device, &mai, nullptr, &frame_mem), "vkAllocateMemory");
        CheckVk(vkBindBufferMemory(device, frame_buf, frame_mem, 0), "vkBindBufferMemory");
        CheckVk(vkMapMemory(device, frame_mem, 0, frame_bytes, 0, &frame_mapped), "vkMapMemory");
    }

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfx_family;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    CheckVk(vkCreateCommandPool(device, &cpci, nullptr, &cmd_pool), "vkCreateCommandPool");

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    CheckVk(vkAllocateCommandBuffers(device, &cbai, &cmd), "vkAllocateCommandBuffers");

    VkSemaphore img_avail = VK_NULL_HANDLE, render_done = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    CheckVk(vkCreateSemaphore(device, &smci, nullptr, &img_avail), "vkCreateSemaphore1");
    CheckVk(vkCreateSemaphore(device, &smci, nullptr, &render_done), "vkCreateSemaphore2");

    VkFence frame_fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    CheckVk(vkCreateFence(device, &fci, nullptr, &frame_fence), "vkCreateFence");

    igt::FontAtlas atlas;
    atlas.Init("", 32.0f);
    bool is_bgra = (chosen_fmt.format == VK_FORMAT_B8G8R8A8_UNORM || chosen_fmt.format == VK_FORMAT_B8G8R8A8_SRGB);
    Canvas canvas(extent.width, extent.height, is_bgra);

    std::printf("[mini_game_demo] Started %ux%u (%d scenes, %dms/scene, interactive=%d)\n",
                extent.width, extent.height, total_scenes, scene_duration_ms, interactive ? 1 : 0);
    std::fflush(stdout);

    int current_scene = 0;
    int frame = 0;
    bool quit = false;
    auto scene_start = std::chrono::steady_clock::now();

    while (!quit) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress) {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (ks == XK_Escape || ks == XK_q) quit = true;
                if (ks == XK_space || ks == XK_Return) {
                    current_scene = (current_scene + 1) % 3;
                    scene_start = std::chrono::steady_clock::now();
                }
            }
        }

        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - scene_start).count();
        if (elapsed >= scene_duration_ms) {
            ++current_scene;
            scene_start = std::chrono::steady_clock::now();
            if (!interactive && current_scene >= total_scenes) {
                break;
            }
            if (interactive) {
                current_scene %= 3;
            }
            std::printf("[mini_game_demo] Advanced to scene %d (%s)\n",
                        current_scene, kScenes[current_scene % 3].speaker);
            std::fflush(stdout);
        }

        RenderMiniGameFrame(canvas, atlas, extent.width, extent.height, current_scene, frame++);
        std::memcpy(frame_mapped, canvas.Data(), frame_bytes);

        CheckVk(vkWaitForFences(device, 1, &frame_fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        CheckVk(vkResetFences(device, 1, &frame_fence), "vkResetFences");

        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, img_avail, VK_NULL_HANDLE, &img_idx);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) continue;

        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo cbbi{};
        cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CheckVk(vkBeginCommandBuffer(cmd, &cbbi), "vkBeginCommandBuffer");

        VkImageMemoryBarrier to_dst{};
        to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_dst.srcAccessMask = 0;
        to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_dst.image = sc_images[img_idx];
        to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &to_dst);

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyBufferToImage(cmd, frame_buf, sc_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier to_present{};
        to_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_present.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.image = sc_images[img_idx];
        to_present.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &to_present);

        CheckVk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &img_avail;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &render_done;
        CheckVk(vkQueueSubmit(queue, 1, &si, frame_fence), "vkQueueSubmit");

        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &render_done;
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain;
        pi.pImageIndices = &img_idx;
        vkQueuePresentKHR(queue, &pi);

        if (frame_sleep_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(frame_sleep_ms));
        }
    }

    vkDeviceWaitIdle(device);
    vkDestroyFence(device, frame_fence, nullptr);
    vkDestroySemaphore(device, img_avail, nullptr);
    vkDestroySemaphore(device, render_done, nullptr);
    vkDestroyCommandPool(device, cmd_pool, nullptr);
    vkUnmapMemory(device, frame_mem);
    vkDestroyBuffer(device, frame_buf, nullptr);
    vkFreeMemory(device, frame_mem, nullptr);
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);

    std::printf("[mini_game_demo] Cleanly exited after %d frames\n", frame);
    return 0;
}
