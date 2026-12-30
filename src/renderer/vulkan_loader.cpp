#include "renderer/vulkan_loader.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace chrome::renderer {

namespace {

template <typename FnPtr>
bool LoadInstanceSym(PFN_vkGetInstanceProcAddr getProc, VkInstance inst, const char* name, FnPtr& outPtr) {
    outPtr = reinterpret_cast<FnPtr>(getProc(inst, name));
    return outPtr != nullptr;
}

template <typename FnPtr>
bool LoadDeviceSym(PFN_vkGetDeviceProcAddr getProc, VkDevice dev, const char* name, FnPtr& outPtr) {
    outPtr = reinterpret_cast<FnPtr>(getProc(dev, name));
    return outPtr != nullptr;
}

} // namespace

VulkanLoader::~VulkanLoader() {
    Unload();
}

void VulkanLoader::Unload() {
    fn_ = VulkanFunctions{};
#ifdef _WIN32
    if (dllHandle_ != nullptr) {
        FreeLibrary(static_cast<HMODULE>(dllHandle_));
        dllHandle_ = nullptr;
    }
#endif
}

bool VulkanLoader::LoadGlobal(std::string& outError, PFN_vkGetInstanceProcAddr externalGetProc) {
    Unload();

    if (externalGetProc != nullptr) {
        fn_.vkGetInstanceProcAddr = externalGetProc;
    } else {
#ifdef _WIN32
        HMODULE mod = LoadLibraryA("vulkan-1.dll");
        if (!mod) {
            outError = "Failed to load vulkan-1.dll";
            return false;
        }
        dllHandle_ = mod;
        fn_.vkGetInstanceProcAddr =
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(mod, "vkGetInstanceProcAddr"));
#endif
    }

    if (!fn_.vkGetInstanceProcAddr) {
        outError = "Failed to resolve vkGetInstanceProcAddr";
        return false;
    }

    if (!LoadInstanceSym(fn_.vkGetInstanceProcAddr, nullptr, "vkCreateInstance", fn_.vkCreateInstance)) {
        outError = "Failed to resolve vkCreateInstance";
        return false;
    }
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, nullptr, "vkEnumerateInstanceExtensionProperties",
                    fn_.vkEnumerateInstanceExtensionProperties);
    return true;
}

bool VulkanLoader::LoadInstance(VkInstance instance, std::string& outError) {
    if (!fn_.vkGetInstanceProcAddr || !instance) {
        outError = "VulkanLoader::LoadInstance called without valid instance";
        return false;
    }

#define LOAD_INST(name)                                                                    \
    if (!LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, #name, fn_.name)) {          \
        outError = std::string("Failed to resolve Vulkan instance symbol: ") + #name;      \
        return false;                                                                      \
    }

    LOAD_INST(vkDestroyInstance);
    LOAD_INST(vkEnumeratePhysicalDevices);
    LOAD_INST(vkGetPhysicalDeviceProperties);
    LOAD_INST(vkGetPhysicalDeviceFeatures);
    LOAD_INST(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(vkGetPhysicalDeviceMemoryProperties);
    LOAD_INST(vkGetPhysicalDeviceFormatProperties);
    LOAD_INST(vkCreateDevice);
    LOAD_INST(vkGetDeviceProcAddr);
#undef LOAD_INST

    // Optional KHR surface symbols (may be null if VK_KHR_surface wasn't enabled)
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkDestroySurfaceKHR", fn_.vkDestroySurfaceKHR);
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkGetPhysicalDeviceSurfaceSupportKHR", fn_.vkGetPhysicalDeviceSurfaceSupportKHR);
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", fn_.vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkGetPhysicalDeviceSurfaceFormatsKHR", fn_.vkGetPhysicalDeviceSurfaceFormatsKHR);
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkGetPhysicalDeviceSurfacePresentModesKHR", fn_.vkGetPhysicalDeviceSurfacePresentModesKHR);

    // Optional VK_EXT_debug_utils labels (used by RenderDoc if extension is enabled)
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkCmdBeginDebugUtilsLabelEXT", fn_.vkCmdBeginDebugUtilsLabelEXT);
    LoadInstanceSym(fn_.vkGetInstanceProcAddr, instance, "vkCmdEndDebugUtilsLabelEXT", fn_.vkCmdEndDebugUtilsLabelEXT);
    return true;
}

bool VulkanLoader::LoadDevice(VkDevice device, bool requireSwapchain, std::string& outError) {
    if (!fn_.vkGetDeviceProcAddr || !device) {
        outError = "VulkanLoader::LoadDevice called without valid device";
        return false;
    }

#define LOAD_DEV(name)                                                                     \
    if (!LoadDeviceSym(fn_.vkGetDeviceProcAddr, device, #name, fn_.name)) {                \
        outError = std::string("Failed to resolve Vulkan device symbol: ") + #name;        \
        return false;                                                                      \
    }

    LOAD_DEV(vkDestroyDevice);
    LOAD_DEV(vkGetDeviceQueue);
    LOAD_DEV(vkDeviceWaitIdle);
    LOAD_DEV(vkQueueSubmit);
    LOAD_DEV(vkQueueWaitIdle);
    LOAD_DEV(vkAllocateMemory);
    LOAD_DEV(vkFreeMemory);
    LOAD_DEV(vkMapMemory);
    LOAD_DEV(vkUnmapMemory);
    LOAD_DEV(vkCreateBuffer);
    LOAD_DEV(vkDestroyBuffer);
    LOAD_DEV(vkGetBufferMemoryRequirements);
    LOAD_DEV(vkBindBufferMemory);
    LOAD_DEV(vkCreateImage);
    LOAD_DEV(vkDestroyImage);
    LOAD_DEV(vkGetImageMemoryRequirements);
    LOAD_DEV(vkBindImageMemory);
    LOAD_DEV(vkCreateImageView);
    LOAD_DEV(vkDestroyImageView);
    LOAD_DEV(vkCreateSampler);
    LOAD_DEV(vkDestroySampler);
    LOAD_DEV(vkCreateShaderModule);
    LOAD_DEV(vkDestroyShaderModule);
    LOAD_DEV(vkCreateDescriptorSetLayout);
    LOAD_DEV(vkDestroyDescriptorSetLayout);
    LOAD_DEV(vkCreateDescriptorPool);
    LOAD_DEV(vkDestroyDescriptorPool);
    LOAD_DEV(vkAllocateDescriptorSets);
    LOAD_DEV(vkFreeDescriptorSets);
    LOAD_DEV(vkUpdateDescriptorSets);
    LOAD_DEV(vkCreatePipelineLayout);
    LOAD_DEV(vkDestroyPipelineLayout);
    LOAD_DEV(vkCreateRenderPass);
    LOAD_DEV(vkDestroyRenderPass);
    LOAD_DEV(vkCreateFramebuffer);
    LOAD_DEV(vkDestroyFramebuffer);
    LOAD_DEV(vkCreateGraphicsPipelines);
    LOAD_DEV(vkDestroyPipeline);
    LOAD_DEV(vkCreateCommandPool);
    LOAD_DEV(vkDestroyCommandPool);
    LOAD_DEV(vkAllocateCommandBuffers);
    LOAD_DEV(vkFreeCommandBuffers);
    LOAD_DEV(vkBeginCommandBuffer);
    LOAD_DEV(vkEndCommandBuffer);
    LOAD_DEV(vkResetCommandBuffer);
    LOAD_DEV(vkCreateFence);
    LOAD_DEV(vkDestroyFence);
    LOAD_DEV(vkWaitForFences);
    LOAD_DEV(vkResetFences);
    LOAD_DEV(vkCreateSemaphore);
    LOAD_DEV(vkDestroySemaphore);
    LOAD_DEV(vkCmdBeginRenderPass);
    LOAD_DEV(vkCmdEndRenderPass);
    LOAD_DEV(vkCmdBindPipeline);
    LOAD_DEV(vkCmdSetViewport);
    LOAD_DEV(vkCmdSetScissor);
    LOAD_DEV(vkCmdBindVertexBuffers);
    LOAD_DEV(vkCmdBindIndexBuffer);
    LOAD_DEV(vkCmdBindDescriptorSets);
    LOAD_DEV(vkCmdPushConstants);
    LOAD_DEV(vkCmdDraw);
    LOAD_DEV(vkCmdDrawIndexed);
    LOAD_DEV(vkCmdCopyBuffer);
    LOAD_DEV(vkCmdUpdateBuffer);
    LOAD_DEV(vkCmdCopyBufferToImage);
    LOAD_DEV(vkCmdCopyImageToBuffer);
    LOAD_DEV(vkCmdBlitImage);
    LOAD_DEV(vkCmdPipelineBarrier);
    LOAD_DEV(vkCmdClearAttachments);

    if (requireSwapchain) {
        LOAD_DEV(vkCreateSwapchainKHR);
        LOAD_DEV(vkDestroySwapchainKHR);
        LOAD_DEV(vkGetSwapchainImagesKHR);
        LOAD_DEV(vkAcquireNextImageKHR);
        LOAD_DEV(vkQueuePresentKHR);
    }
#undef LOAD_DEV

    return true;
}

} // namespace chrome::renderer
