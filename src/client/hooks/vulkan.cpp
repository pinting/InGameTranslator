// VK_LAYER_INGAME_TRANSLATOR: implicit Vulkan layer that captures presented frames for OCR and
// draws the translation overlay. Works for native Vulkan, DXVK (D3D8-11) and VKD3D-Proton (D3D12).

#include "hooks/vulkan.h"
#include "renderers/vulkan.h"
#include "logger.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#define IGT_EXPORT extern "C" // exported through manifests/windows.def
#else
#define IGT_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace igt::vk {
namespace {

std::mutex g_mutex;
std::unordered_map<void*, std::unique_ptr<Instance>> g_instances;
std::unordered_map<void*, std::unique_ptr<Device>> g_devices;

template <typename Map>
auto Find(Map& map, const void* handle) -> decltype(map.begin()->second.get()) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = map.find(DispatchKey(handle));
    return it == map.end() ? nullptr : it->second.get();
}

template <typename Map>
auto Take(Map& map, const void* handle) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto owned = std::move(map[DispatchKey(handle)]);
    map.erase(DispatchKey(handle));
    return owned;
}

template <typename T, typename CreateInfo>
T* FindChainLink(const CreateInfo* info, VkStructureType type, VkLayerFunction function) {
    auto* link = static_cast<T*>(const_cast<void*>(info->pNext));
    while (link && !(link->sType == type && link->function == function)) {
        link = static_cast<T*>(const_cast<void*>(link->pNext));
    }
    return link;
}

void InitLoggingOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        const Config cfg = LoadConfig();
        InitLogger(cfg.debug_log, cfg.log_file);
    });
}

// ------------------------------------------------------------------------------------- instance

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                              VkInstance* out) {
    auto* link = FindChainLink<VkLayerInstanceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
                                                          VK_LAYER_LINK_INFO);
    if (!link || !link->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;

    const PFN_vkGetInstanceProcAddr next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext; // advance for the next layer
    const auto next_create = reinterpret_cast<PFN_vkCreateInstance>(next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = next_create(info, alloc, out);
    if (res != VK_SUCCESS) return res;

    InitLoggingOnce();
    auto instance = std::make_unique<Instance>();
    instance->handle = *out;
    instance->vk.Load(*out, next_gipa);
    IGT_LOG_INFO("Attached to VkInstance %p", static_cast<void*>(*out));

    std::lock_guard<std::mutex> lock(g_mutex);
    g_instances[DispatchKey(*out)] = std::move(instance);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks* alloc) {
    if (!instance) return;
    if (auto owned = Take(g_instances, instance)) owned->vk.DestroyInstance(instance, alloc);
}

// --------------------------------------------------------------------------------------- device

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* alloc, VkDevice* out) {
    auto* link = FindChainLink<VkLayerDeviceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                        VK_LAYER_LINK_INFO);
    auto* loader_cb = FindChainLink<VkLayerDeviceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                             VK_LOADER_DATA_CALLBACK);
    Instance* instance = Find(g_instances, physical);
    if (!link || !link->u.pLayerInfo || !instance) return VK_ERROR_INITIALIZATION_FAILED;

    const PFN_vkGetInstanceProcAddr next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const PFN_vkGetDeviceProcAddr next_gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    const auto next_create = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(instance->handle, "vkCreateDevice"));
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = next_create(physical, info, alloc, out);
    if (res != VK_SUCCESS) return res;

    auto device = std::make_unique<Device>();
    device->handle = *out;
    device->physical = physical;
    device->instance = instance;
    device->vk.Load(*out, next_gdpa);
    device->set_loader_data = loader_cb ? loader_cb->u.pfnSetDeviceLoaderData : nullptr;

    instance->vk.GetPhysicalDeviceMemoryProperties(physical, &device->memory);
    uint32_t count = 0;
    instance->vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    device->families.resize(count);
    instance->vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, device->families.data());

    device->overlay = std::make_unique<DeviceOverlay>(*device);

    std::lock_guard<std::mutex> lock(g_mutex);
    g_devices[DispatchKey(*out)] = std::move(device);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks* alloc) {
    if (!device) return;
    if (auto owned = Take(g_devices, device)) {
        owned->overlay.reset();
        owned->vk.DestroyDevice(device, alloc);
    }
}

void RememberQueue(Device* dev, VkQueue queue, uint32_t family) {
    if (!queue) return;
    std::lock_guard<std::mutex> lock(dev->queue_mutex);
    dev->queue_family[queue] = family;
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* queue) {
    Device* dev = Find(g_devices, device);
    dev->vk.GetDeviceQueue(device, family, index, queue);
    RememberQueue(dev, *queue, family);
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* queue) {
    Device* dev = Find(g_devices, device);
    dev->vk.GetDeviceQueue2(device, info, queue);
    RememberQueue(dev, *queue, info->queueFamilyIndex);
}

// ------------------------------------------------------------------------------------ swapchain

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                                  const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
    Device* dev = Find(g_devices, device);
    VkSwapchainCreateInfoKHR patched = *info;

    // Request TRANSFER_SRC (frame capture) and COLOR_ATTACHMENT (overlay) where the surface allows it.
    VkSurfaceCapabilitiesKHR caps{};
    if (dev->instance->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR &&
        dev->instance->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(dev->physical, info->surface, &caps) ==
            VK_SUCCESS) {
        patched.imageUsage |= caps.supportedUsageFlags &
                              (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    }

    VkResult res = dev->vk.CreateSwapchainKHR(device, &patched, alloc, out);
    if (res != VK_SUCCESS && patched.imageUsage != info->imageUsage) {
        res = dev->vk.CreateSwapchainKHR(device, info, alloc, out); // be conservative on failure
        patched = *info;
    }
    if (res == VK_SUCCESS) dev->overlay->OnCreateSwapchain(*out, patched);
    return res;
}

VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                                               const VkAllocationCallbacks* alloc) {
    Device* dev = Find(g_devices, device);
    if (swapchain) dev->overlay->OnDestroySwapchain(swapchain);
    dev->vk.DestroySwapchainKHR(device, swapchain, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    Device* dev = Find(g_devices, queue);
    return dev->overlay->OnPresent(queue, info);
}

// ------------------------------------------------------------------------------------ dispatch

struct Intercept {
    const char* name;
    PFN_vkVoidFunction fn;
};

#define IGT_INTERCEPT(name) {"vk" #name, reinterpret_cast<PFN_vkVoidFunction>(&name)}
const Intercept kDeviceIntercepts[] = {
    IGT_INTERCEPT(DestroyDevice),       IGT_INTERCEPT(GetDeviceQueue),      IGT_INTERCEPT(GetDeviceQueue2),
    IGT_INTERCEPT(CreateSwapchainKHR), IGT_INTERCEPT(DestroySwapchainKHR), IGT_INTERCEPT(QueuePresentKHR),
};
const Intercept kInstanceIntercepts[] = {
    IGT_INTERCEPT(CreateInstance),
    IGT_INTERCEPT(DestroyInstance),
    IGT_INTERCEPT(CreateDevice),
};
#undef IGT_INTERCEPT

template <size_t N>
PFN_vkVoidFunction Lookup(const Intercept (&table)[N], const char* name) {
    for (const Intercept& i : table) {
        if (std::strcmp(i.name, name) == 0) return i.fn;
    }
    return nullptr;
}

} // namespace
} // namespace igt::vk

using namespace igt::vk;

IGT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL InGameTranslator_GetDeviceProcAddr(VkDevice device,
                                                                                       const char* name);

IGT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL InGameTranslator_GetInstanceProcAddr(VkInstance instance,
                                                                                         const char* name) {
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&InGameTranslator_GetInstanceProcAddr);
    }
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&InGameTranslator_GetDeviceProcAddr);
    }
    if (PFN_vkVoidFunction fn = Lookup(kInstanceIntercepts, name)) return fn;
    if (PFN_vkVoidFunction fn = Lookup(kDeviceIntercepts, name)) return fn;
    if (!instance) return nullptr;
    Instance* inst = Find(g_instances, instance);
    return inst ? inst->vk.GetInstanceProcAddr(instance, name) : nullptr;
}

IGT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL InGameTranslator_GetDeviceProcAddr(VkDevice device,
                                                                                       const char* name) {
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&InGameTranslator_GetDeviceProcAddr);
    }
    Device* dev = device ? Find(g_devices, device) : nullptr;
    if (!dev) return nullptr;
    PFN_vkVoidFunction next = dev->vk.GetDeviceProcAddr(device, name);
    // Only intercept what the device actually exposes (e.g. swapchain functions need the extension).
    if (!next) return nullptr;
    PFN_vkVoidFunction ours = Lookup(kDeviceIntercepts, name);
    return ours ? ours : next;
}

IGT_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
    if (!v || v->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT || v->loaderLayerInterfaceVersion < 2) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = &InGameTranslator_GetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = &InGameTranslator_GetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
