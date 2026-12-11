#include "config.h"
#include "logger.h"
#include "overlay_renderer.h"
#include "vk_dispatch.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#define IGT_LAYER_EXPORT extern "C" __declspec(dllexport)
#else
#define IGT_LAYER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

std::mutex g_map_mutex;
std::unordered_map<void*, std::unique_ptr<igt::InstanceData>> g_instances;
std::unordered_map<void*, std::unique_ptr<igt::DeviceData>> g_devices;

igt::InstanceData* GetInstanceData(const void* handle) {
    std::lock_guard<std::mutex> lock(g_map_mutex);
    auto it = g_instances.find(igt::GetDispatchKey(handle));
    return (it != g_instances.end()) ? it->second.get() : nullptr;
}

igt::DeviceData* GetDeviceData(const void* handle) {
    std::lock_guard<std::mutex> lock(g_map_mutex);
    auto it = g_devices.find(igt::GetDispatchKey(handle));
    return (it != g_devices.end()) ? it->second.get() : nullptr;
}

VkLayerInstanceCreateInfo* GetChainInfo(const VkInstanceCreateInfo* pCreateInfo, VkLayerFunction func) {
    auto* chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(pCreateInfo->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == func)) {
        chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(chain->pNext));
    }
    return chain;
}

VkLayerDeviceCreateInfo* GetChainInfo(const VkDeviceCreateInfo* pCreateInfo, VkLayerFunction func) {
    auto* chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(pCreateInfo->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && chain->function == func)) {
        chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(chain->pNext));
    }
    return chain;
}

#define LOAD_INSTANCE_FN(dt, inst, get_proc, name) \
    (dt).name = reinterpret_cast<PFN_vk##name>((get_proc)((inst), "vk" #name))

#define LOAD_DEVICE_FN(dt, dev, get_proc, name) \
    (dt).name = reinterpret_cast<PFN_vk##name>((get_proc)((dev), "vk" #name))

VKAPI_ATTR VkResult VKAPI_CALL InGameTranslator_CreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    VkLayerInstanceCreateInfo* chain_info = GetChainInfo(pCreateInfo, VK_LAYER_LINK_INFO);
    if (!chain_info || !chain_info->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr pfn_next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;

    auto pfn_create = reinterpret_cast<PFN_vkCreateInstance>(pfn_next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!pfn_create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult res = pfn_create(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS) {
        return res;
    }

    igt::Config cfg = igt::LoadConfig();
    igt::InitLogger(cfg.debug_log, cfg.log_file);
    IGT_LOG_INFO("VK_LAYER_INGAME_TRANSLATOR attached to VkInstance %p (server %s:%u)",
                 reinterpret_cast<void*>(*pInstance), cfg.server_host.c_str(), cfg.server_port);

    auto data = std::make_unique<igt::InstanceData>();
    data->instance = *pInstance;
    data->dt.GetInstanceProcAddr = pfn_next_gipa;
    LOAD_INSTANCE_FN(data->dt, *pInstance, pfn_next_gipa, DestroyInstance);
    LOAD_INSTANCE_FN(data->dt, *pInstance, pfn_next_gipa, GetPhysicalDeviceMemoryProperties);
    LOAD_INSTANCE_FN(data->dt, *pInstance, pfn_next_gipa, GetPhysicalDeviceQueueFamilyProperties);
    LOAD_INSTANCE_FN(data->dt, *pInstance, pfn_next_gipa, GetPhysicalDeviceFormatProperties);
    LOAD_INSTANCE_FN(data->dt, *pInstance, pfn_next_gipa, GetPhysicalDeviceSurfaceCapabilitiesKHR);

    std::lock_guard<std::mutex> lock(g_map_mutex);
    g_instances[igt::GetDispatchKey(*pInstance)] = std::move(data);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL InGameTranslator_DestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator) {
    if (instance == VK_NULL_HANDLE) return;

    std::unique_ptr<igt::InstanceData> owned;
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto it = g_instances.find(igt::GetDispatchKey(instance));
        if (it != g_instances.end()) {
            owned = std::move(it->second);
            g_instances.erase(it);
        }
    }
    if (owned && owned->dt.DestroyInstance) {
        owned->dt.DestroyInstance(instance, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL InGameTranslator_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    VkLayerDeviceCreateInfo* chain_info = GetChainInfo(pCreateInfo, VK_LAYER_LINK_INFO);
    if (!chain_info || !chain_info->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr pfn_next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr pfn_next_gdpa = chain_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;

    auto pfn_create = reinterpret_cast<PFN_vkCreateDevice>(pfn_next_gipa(VK_NULL_HANDLE, "vkCreateDevice"));
    if (!pfn_create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult res = pfn_create(physicalDevice, pCreateInfo, pAllocator, pDevice);
    if (res != VK_SUCCESS) {
        return res;
    }

    igt::InstanceData* inst_data = GetInstanceData(physicalDevice);
    auto dev_data = std::make_unique<igt::DeviceData>();
    dev_data->device = *pDevice;
    dev_data->physical_device = physicalDevice;
    dev_data->instance_data = inst_data;
    dev_data->dt.GetDeviceProcAddr = pfn_next_gdpa;

    auto& dt = dev_data->dt;
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyDevice);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetDeviceQueue);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetDeviceQueue2);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DeviceWaitIdle);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, QueueSubmit);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, QueueWaitIdle);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateSwapchainKHR);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroySwapchainKHR);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetSwapchainImagesKHR);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, QueuePresentKHR);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateCommandPool);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyCommandPool);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, AllocateCommandBuffers);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, FreeCommandBuffers);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, BeginCommandBuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, EndCommandBuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, ResetCommandBuffer);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateFence);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyFence);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, WaitForFences);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, ResetFences);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetFenceStatus);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateSemaphore);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroySemaphore);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateBuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyBuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetBufferMemoryRequirements);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, BindBufferMemory);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateImage);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyImage);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, GetImageMemoryRequirements);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, BindImageMemory);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, AllocateMemory);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, FreeMemory);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, MapMemory);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, UnmapMemory);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, FlushMappedMemoryRanges);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, InvalidateMappedMemoryRanges);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateImageView);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyImageView);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateSampler);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroySampler);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateDescriptorSetLayout);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyDescriptorSetLayout);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateDescriptorPool);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyDescriptorPool);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, AllocateDescriptorSets);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, UpdateDescriptorSets);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreatePipelineLayout);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyPipelineLayout);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateShaderModule);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyShaderModule);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateRenderPass);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyRenderPass);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateGraphicsPipelines);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyPipeline);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CreateFramebuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, DestroyFramebuffer);

    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdPipelineBarrier);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdCopyBufferToImage);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdCopyImageToBuffer);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdBlitImage);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdBeginRenderPass);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdEndRenderPass);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdBindPipeline);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdBindDescriptorSets);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdBindVertexBuffers);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdSetViewport);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdSetScissor);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdPushConstants);
    LOAD_DEVICE_FN(dt, *pDevice, pfn_next_gdpa, CmdDraw);

    if (inst_data) {
        if (inst_data->dt.GetPhysicalDeviceMemoryProperties) {
            inst_data->dt.GetPhysicalDeviceMemoryProperties(physicalDevice, &dev_data->mem_props);
        }
        if (inst_data->dt.GetPhysicalDeviceQueueFamilyProperties) {
            uint32_t qcount = 0;
            inst_data->dt.GetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qcount, nullptr);
            dev_data->queue_family_props.resize(qcount);
            if (qcount > 0) {
                inst_data->dt.GetPhysicalDeviceQueueFamilyProperties(
                    physicalDevice, &qcount, dev_data->queue_family_props.data());
            }
        }
    }

    // Identify default graphics queue family requested by the application
    for (uint32_t i = 0; i < pCreateInfo->queueCreateInfoCount; ++i) {
        uint32_t fam = pCreateInfo->pQueueCreateInfos[i].queueFamilyIndex;
        if (fam < dev_data->queue_family_props.size() &&
            (dev_data->queue_family_props[fam].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            dev_data->default_graphics_family = fam;
            break;
        }
    }

    igt::Config cfg = igt::LoadConfig();
    dev_data->renderer = std::make_unique<igt::OverlayRenderer>(dev_data.get(), cfg);

    std::lock_guard<std::mutex> lock(g_map_mutex);
    g_devices[igt::GetDispatchKey(*pDevice)] = std::move(dev_data);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL InGameTranslator_DestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks* pAllocator) {
    if (device == VK_NULL_HANDLE) return;

    std::unique_ptr<igt::DeviceData> owned;
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto it = g_devices.find(igt::GetDispatchKey(device));
        if (it != g_devices.end()) {
            owned = std::move(it->second);
            g_devices.erase(it);
        }
    }
    if (owned) {
        if (owned->renderer) {
            owned->renderer->DestroyAll();
            owned->renderer.reset();
        }
        if (owned->dt.DestroyDevice) {
            owned->dt.DestroyDevice(device, pAllocator);
        }
    }
}

VKAPI_ATTR void VKAPI_CALL InGameTranslator_GetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue) {
    igt::DeviceData* dev = GetDeviceData(device);
    if (!dev || !dev->dt.GetDeviceQueue) return;

    dev->dt.GetDeviceQueue(device, queueFamilyIndex, queueIndex, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE) {
        VkQueueFlags flags = (queueFamilyIndex < dev->queue_family_props.size())
                                 ? dev->queue_family_props[queueFamilyIndex].queueFlags
                                 : 0;
        std::lock_guard<std::mutex> qlock(dev->queue_mutex);
        dev->queues[*pQueue] = {queueFamilyIndex, flags};
    }
}

VKAPI_ATTR void VKAPI_CALL InGameTranslator_GetDeviceQueue2(
    VkDevice device,
    const VkDeviceQueueInfo2* pQueueInfo,
    VkQueue* pQueue) {
    igt::DeviceData* dev = GetDeviceData(device);
    if (!dev || !dev->dt.GetDeviceQueue2) return;

    dev->dt.GetDeviceQueue2(device, pQueueInfo, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE && pQueueInfo) {
        uint32_t fam = pQueueInfo->queueFamilyIndex;
        VkQueueFlags flags = (fam < dev->queue_family_props.size())
                                 ? dev->queue_family_props[fam].queueFlags
                                 : 0;
        std::lock_guard<std::mutex> qlock(dev->queue_mutex);
        dev->queues[*pQueue] = {fam, flags};
    }
}

VKAPI_ATTR VkResult VKAPI_CALL InGameTranslator_CreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    igt::DeviceData* dev = GetDeviceData(device);
    if (!dev || !dev->dt.CreateSwapchainKHR) return VK_ERROR_INITIALIZATION_FAILED;

    VkSwapchainCreateInfoKHR modified = *pCreateInfo;

    // Add TRANSFER_SRC (for screenshot readback) and COLOR_ATTACHMENT (for overlay rendering)
    // whenever the surface reports support for them.
    if (dev->instance_data && dev->instance_data->dt.GetPhysicalDeviceSurfaceCapabilitiesKHR) {
        VkSurfaceCapabilitiesKHR caps{};
        if (dev->instance_data->dt.GetPhysicalDeviceSurfaceCapabilitiesKHR(
                dev->physical_device, modified.surface, &caps) == VK_SUCCESS) {
            if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) {
                modified.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            }
            if (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
                modified.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            }
        }
    }

    VkResult res = dev->dt.CreateSwapchainKHR(device, &modified, pAllocator, pSwapchain);
    if (res == VK_SUCCESS && dev->renderer) {
        dev->renderer->OnCreateSwapchain(*pSwapchain, modified);
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL InGameTranslator_DestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    igt::DeviceData* dev = GetDeviceData(device);
    if (!dev || !dev->dt.DestroySwapchainKHR) return;

    if (swapchain != VK_NULL_HANDLE && dev->renderer) {
        dev->renderer->OnDestroySwapchain(swapchain);
    }
    dev->dt.DestroySwapchainKHR(device, swapchain, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL InGameTranslator_QueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR* pPresentInfo) {
    igt::DeviceData* dev = GetDeviceData(queue);
    if (!dev || !dev->dt.QueuePresentKHR) return VK_ERROR_DEVICE_LOST;

    if (dev->renderer) {
        return dev->renderer->OnQueuePresent(queue, pPresentInfo);
    }
    return dev->dt.QueuePresentKHR(queue, pPresentInfo);
}

} // namespace

IGT_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
InGameTranslator_GetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!pName) return nullptr;

    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceProcAddr);
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_DestroyDevice);
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceQueue);
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceQueue2);
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_CreateSwapchainKHR);
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_DestroySwapchainKHR);
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_QueuePresentKHR);

    if (device == VK_NULL_HANDLE) return nullptr;
    igt::DeviceData* dev = GetDeviceData(device);
    if (!dev || !dev->dt.GetDeviceProcAddr) return nullptr;
    return dev->dt.GetDeviceProcAddr(device, pName);
}

IGT_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
InGameTranslator_GetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) return nullptr;

    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetInstanceProcAddr);
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_CreateInstance);
    if (std::strcmp(pName, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_DestroyInstance);
    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_CreateDevice);
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceProcAddr);
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_DestroyDevice);
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceQueue);
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_GetDeviceQueue2);
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_CreateSwapchainKHR);
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_DestroySwapchainKHR);
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InGameTranslator_QueuePresentKHR);

    if (instance == VK_NULL_HANDLE) return nullptr;
    igt::InstanceData* inst = GetInstanceData(instance);
    if (!inst || !inst->dt.GetInstanceProcAddr) return nullptr;
    return inst->dt.GetInstanceProcAddr(instance, pName);
}

// Standard entry points expected by Vulkan loaders
IGT_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return InGameTranslator_GetInstanceProcAddr(instance, pName);
}

IGT_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    return InGameTranslator_GetDeviceProcAddr(device, pName);
}

IGT_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    if (pVersionStruct->loaderLayerInterfaceVersion >= 2) {
        pVersionStruct->pfnGetInstanceProcAddr = InGameTranslator_GetInstanceProcAddr;
        pVersionStruct->pfnGetDeviceProcAddr = InGameTranslator_GetDeviceProcAddr;
        pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
        pVersionStruct->loaderLayerInterfaceVersion = 2;
    }
    return VK_SUCCESS;
}
