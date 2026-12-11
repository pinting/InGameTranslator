// Minimal real Vulkan X11 application that renders a dark scene with clear white Spanish text
// ("HOLA MUNDO") into a VkSwapchainKHR and presents frames.
// Used to test VK_LAYER_INGAME_TRANSLATOR + VK_LAYER_KHRONOS_validation end-to-end!

#include "font_atlas.h"

#include <X11/Xlib.h>
#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void CheckVk(VkResult res, const char* what) {
    if (res != VK_SUCCESS) {
        std::fprintf(stderr, "[test_vk_app] Vulkan error %d at %s\n", static_cast<int>(res), what);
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

// Rasterizes crisp text into an RGBA/BGRA CPU framebuffer so EasyOCR can read it cleanly.
void DrawTextToBuffer(
    std::vector<uint8_t>& fb,
    uint32_t width,
    uint32_t height,
    bool is_bgra,
    igt::FontAtlas& atlas,
    const std::string& text,
    int x_start,
    int y_start,
    float scale) {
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
            int dst_w = static_cast<int>(gl.width * scale);
            int dst_h = static_cast<int>(gl.height * scale);

            for (int dy = 0; dy < dst_h; ++dy) {
                int py = dst_y0 + dy;
                if (py < 0 || py >= static_cast<int>(height)) continue;
                int sy = gy0 + (dy * gh) / std::max(1, dst_h);
                for (int dx = 0; dx < dst_w; ++dx) {
                    int px = dst_x0 + dx;
                    if (px < 0 || px >= static_cast<int>(width)) continue;
                    int sx = gx0 + (dx * gw) / std::max(1, dst_w);
                    uint8_t cov = apix[static_cast<size_t>(sy) * aw + static_cast<size_t>(sx)];
                    if (cov > 10) {
                        uint8_t* dst = &fb[(static_cast<size_t>(py) * width + static_cast<size_t>(px)) * 4];
                        float a = static_cast<float>(cov) / 255.0f;
                        // Blend bright white text onto background
                        dst[0] = static_cast<uint8_t>(dst[0] * (1.0f - a) + 255.0f * a);
                        dst[1] = static_cast<uint8_t>(dst[1] * (1.0f - a) + 255.0f * a);
                        dst[2] = static_cast<uint8_t>(dst[2] * (1.0f - a) + 255.0f * a);
                        dst[3] = 255;
                    }
                }
            }
        }
        cursor_x += gl.advance * scale;
    }
    (void)is_bgra;
}

} // namespace

int main(int argc, char** argv) {
    int max_frames = 120;
    int frame_sleep_ms = 16;
    bool test_resize = false;
    std::string display_text = "HOLA MUNDO";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--sleep-ms") == 0 && i + 1 < argc) {
            frame_sleep_ms = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--test-resize") == 0) {
            test_resize = true;
        } else if (std::strcmp(argv[i], "--text") == 0 && i + 1 < argc) {
            display_text = argv[++i];
        }
    }

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        std::fprintf(stderr, "[test_vk_app] Failed to open X11 display\n");
        return 1;
    }

    uint32_t width = 800;
    uint32_t height = 400;
    int screen = DefaultScreen(dpy);
    Window win = XCreateSimpleWindow(
        dpy, RootWindow(dpy, screen),
        0, 0, width, height, 0,
        BlackPixel(dpy, screen), BlackPixel(dpy, screen));
    XSelectInput(dpy, win, StructureNotifyMask | KeyPressMask);
    XMapWindow(dpy, win);
    XFlush(dpy);

    // Instance
    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "InGameTranslatorTestApp";
    app_info.apiVersion = VK_API_VERSION_1_1;

    const char* inst_exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = inst_exts;

    VkInstance instance = VK_NULL_HANDLE;
    CheckVk(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");

    // Surface
    VkXlibSurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    sci.dpy = dpy;
    sci.window = win;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    CheckVk(vkCreateXlibSurfaceKHR(instance, &sci, nullptr, &surface), "vkCreateXlibSurfaceKHR");

    // Physical device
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
    if (gfx_family == UINT32_MAX) {
        std::fprintf(stderr, "[test_vk_app] No graphics+present queue family found\n");
        return 1;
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

    // Choose surface format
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

    // Create swapchain helper (intentionally omits TRANSFER_SRC_BIT to verify layer adds it!)
    auto create_swapchain = [&](uint32_t w, uint32_t h, VkSwapchainKHR old_sc,
                                std::vector<VkImage>& out_images, VkExtent2D& out_ext) -> VkSwapchainKHR {
        VkSurfaceCapabilitiesKHR caps{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps);
        out_ext = (caps.currentExtent.width != UINT32_MAX) ? caps.currentExtent : VkExtent2D{w, h};

        uint32_t img_count = std::max(2u, caps.minImageCount);
        if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
            img_count = caps.maxImageCount;
        }

        VkSwapchainCreateInfoKHR scci{};
        scci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        scci.surface = surface;
        scci.minImageCount = img_count;
        scci.imageFormat = chosen_fmt.format;
        scci.imageColorSpace = chosen_fmt.colorSpace;
        scci.imageExtent = out_ext;
        scci.imageArrayLayers = 1;
        // Deliberately only COLOR_ATTACHMENT | TRANSFER_DST (NOT TRANSFER_SRC!)
        scci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        scci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        scci.preTransform = caps.currentTransform;
        scci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        scci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        scci.clipped = VK_TRUE;
        scci.oldSwapchain = old_sc;

        VkSwapchainKHR sc = VK_NULL_HANDLE;
        CheckVk(vkCreateSwapchainKHR(device, &scci, nullptr, &sc), "vkCreateSwapchainKHR");
        uint32_t sc_cnt = 0;
        vkGetSwapchainImagesKHR(device, sc, &sc_cnt, nullptr);
        out_images.resize(sc_cnt);
        vkGetSwapchainImagesKHR(device, sc, &sc_cnt, out_images.data());
        return sc;
    };

    std::vector<VkImage> sc_images;
    VkExtent2D extent{};
    VkSwapchainKHR swapchain = create_swapchain(width, height, VK_NULL_HANDLE, sc_images, extent);

    // Prepare CPU frame image containing "HOLA MUNDO"
    igt::FontAtlas atlas;
    atlas.Init("", 48.0f);

    VkBuffer frame_buf = VK_NULL_HANDLE;
    VkDeviceMemory frame_mem = VK_NULL_HANDLE;
    void* frame_mapped = nullptr;
    size_t frame_bytes = 0;

    auto rebuild_frame_staging = [&](VkExtent2D ext) {
        if (frame_mapped) { vkUnmapMemory(device, frame_mem); frame_mapped = nullptr; }
        if (frame_buf) { vkDestroyBuffer(device, frame_buf, nullptr); frame_buf = VK_NULL_HANDLE; }
        if (frame_mem) { vkFreeMemory(device, frame_mem, nullptr); frame_mem = VK_NULL_HANDLE; }

        frame_bytes = static_cast<size_t>(ext.width) * ext.height * 4;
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

        std::vector<uint8_t> pixels(frame_bytes, 0);
        bool is_bgra = (chosen_fmt.format == VK_FORMAT_B8G8R8A8_UNORM || chosen_fmt.format == VK_FORMAT_B8G8R8A8_SRGB);
        for (size_t i = 0; i < frame_bytes; i += 4) {
            // Deep navy background so both white source text and overlay stand out clearly
            pixels[i + 0] = is_bgra ? 55 : 20;
            pixels[i + 1] = 28;
            pixels[i + 2] = is_bgra ? 20 : 55;
            pixels[i + 3] = 255;
        }
        DrawTextToBuffer(pixels, ext.width, ext.height, is_bgra, atlas, display_text, 120, 160, 2.0f);
        std::memcpy(frame_mapped, pixels.data(), frame_bytes);
    };

    rebuild_frame_staging(extent);

    // Command pool & sync objects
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

    std::printf("[test_vk_app] Running %d frames (%ux%u, fmt=%d)\n",
                max_frames, extent.width, extent.height, static_cast<int>(chosen_fmt.format));
    std::fflush(stdout);

    for (int frame = 0; frame < max_frames; ++frame) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
        }

        // Optional mid-run swapchain recreation test
        if (test_resize && frame == max_frames / 2) {
            vkDeviceWaitIdle(device);
            VkSwapchainKHR old_sc = swapchain;
            swapchain = create_swapchain(width, height, old_sc, sc_images, extent);
            vkDestroySwapchainKHR(device, old_sc, nullptr);
            rebuild_frame_staging(extent);
            std::printf("[test_vk_app] Recreated swapchain at frame %d\n", frame);
            std::fflush(stdout);
        }

        CheckVk(vkWaitForFences(device, 1, &frame_fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        CheckVk(vkResetFences(device, 1, &frame_fence), "vkResetFences");

        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, img_avail, VK_NULL_HANDLE, &img_idx);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            continue;
        }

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
        VkResult pres = vkQueuePresentKHR(queue, &pi);
        if (pres != VK_SUCCESS && pres != VK_SUBOPTIMAL_KHR) {
            std::fprintf(stderr, "[test_vk_app] vkQueuePresentKHR returned %d\n", static_cast<int>(pres));
        }

        if (frame_sleep_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(frame_sleep_ms));
        }
    }

    vkDeviceWaitIdle(device);
    vkDestroyFence(device, frame_fence, nullptr);
    vkDestroySemaphore(device, img_avail, nullptr);
    vkDestroySemaphore(device, render_done, nullptr);
    vkDestroyCommandPool(device, cmd_pool, nullptr);
    if (frame_mapped) vkUnmapMemory(device, frame_mem);
    vkDestroyBuffer(device, frame_buf, nullptr);
    vkFreeMemory(device, frame_mem, nullptr);
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);

    std::printf("[test_vk_app] Cleanly finished %d frames\n", max_frames);
    return 0;
}
