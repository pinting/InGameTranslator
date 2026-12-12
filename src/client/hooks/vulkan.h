#pragma once

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace igt::vk {

// Dispatch tables of the next layer in the chain, generated from X-macro lists.

#define IGT_INSTANCE_FUNCTIONS(X)                                                                           \
    X(DestroyInstance)                                                                                      \
    X(GetPhysicalDeviceMemoryProperties)                                                                    \
    X(GetPhysicalDeviceQueueFamilyProperties)                                                               \
    X(GetPhysicalDeviceFormatProperties)                                                                    \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR)

#define IGT_DEVICE_FUNCTIONS(X)                                                                             \
    X(DestroyDevice)                                                                                        \
    X(GetDeviceQueue)                                                                                       \
    X(GetDeviceQueue2)                                                                                      \
    X(DeviceWaitIdle)                                                                                       \
    X(QueueSubmit)                                                                                          \
    X(CreateSwapchainKHR)                                                                                   \
    X(DestroySwapchainKHR)                                                                                  \
    X(GetSwapchainImagesKHR)                                                                                \
    X(QueuePresentKHR)                                                                                      \
    X(CreateCommandPool)                                                                                    \
    X(DestroyCommandPool)                                                                                   \
    X(AllocateCommandBuffers)                                                                               \
    X(FreeCommandBuffers)                                                                                   \
    X(BeginCommandBuffer)                                                                                   \
    X(EndCommandBuffer)                                                                                     \
    X(ResetCommandBuffer)                                                                                   \
    X(CreateFence)                                                                                          \
    X(DestroyFence)                                                                                         \
    X(WaitForFences)                                                                                        \
    X(ResetFences)                                                                                          \
    X(GetFenceStatus)                                                                                       \
    X(CreateSemaphore)                                                                                      \
    X(DestroySemaphore)                                                                                     \
    X(CreateBuffer)                                                                                         \
    X(DestroyBuffer)                                                                                        \
    X(GetBufferMemoryRequirements)                                                                          \
    X(BindBufferMemory)                                                                                     \
    X(CreateImage)                                                                                          \
    X(DestroyImage)                                                                                         \
    X(GetImageMemoryRequirements)                                                                           \
    X(BindImageMemory)                                                                                      \
    X(AllocateMemory)                                                                                       \
    X(FreeMemory)                                                                                           \
    X(MapMemory)                                                                                            \
    X(UnmapMemory)                                                                                          \
    X(InvalidateMappedMemoryRanges)                                                                         \
    X(CreateImageView)                                                                                      \
    X(DestroyImageView)                                                                                     \
    X(CreateRenderPass)                                                                                     \
    X(DestroyRenderPass)                                                                                    \
    X(CreateFramebuffer)                                                                                    \
    X(DestroyFramebuffer)                                                                                   \
    X(CmdPipelineBarrier)                                                                                   \
    X(CmdCopyImageToBuffer)                                                                                 \
    X(CmdBlitImage)                                                                                         \
    X(CmdBeginRenderPass)                                                                                   \
    X(CmdEndRenderPass)

struct InstanceDispatch {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
#define IGT_DECLARE(name) PFN_vk##name name = nullptr;
    IGT_INSTANCE_FUNCTIONS(IGT_DECLARE)
#undef IGT_DECLARE

    void Load(VkInstance instance, PFN_vkGetInstanceProcAddr gipa) {
        GetInstanceProcAddr = gipa;
#define IGT_LOAD(name) name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name));
        IGT_INSTANCE_FUNCTIONS(IGT_LOAD)
#undef IGT_LOAD
    }
};

struct DeviceDispatch {
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
#define IGT_DECLARE(name) PFN_vk##name name = nullptr;
    IGT_DEVICE_FUNCTIONS(IGT_DECLARE)
#undef IGT_DECLARE

    void Load(VkDevice device, PFN_vkGetDeviceProcAddr gdpa) {
        GetDeviceProcAddr = gdpa;
#define IGT_LOAD(name) name = reinterpret_cast<PFN_vk##name>(gdpa(device, "vk" #name));
        IGT_DEVICE_FUNCTIONS(IGT_LOAD)
#undef IGT_LOAD
    }
};

// The loader stores its dispatch pointer in the first word of every dispatchable handle.
inline void* DispatchKey(const void* handle) {
    return *static_cast<void* const*>(handle);
}

struct Instance {
    VkInstance handle = VK_NULL_HANDLE;
    InstanceDispatch vk;
};

class DeviceOverlay;

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    Instance* instance = nullptr;
    DeviceDispatch vk;
    PFN_vkSetDeviceLoaderData set_loader_data = nullptr;

    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<VkQueueFamilyProperties> families;

    std::mutex queue_mutex;
    std::unordered_map<VkQueue, uint32_t> queue_family; // queue -> family index

    std::unique_ptr<DeviceOverlay> overlay;

    // Makes a dispatchable object created by this layer usable by the layers below.
    void InitDispatchable(void* object) const {
        if (set_loader_data) set_loader_data(handle, object);
        else *static_cast<void**>(object) = DispatchKey(handle);
    }

    bool FamilySupportsGraphics(uint32_t family) const {
        return family < families.size() && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);
    }
};

} // namespace igt::vk
