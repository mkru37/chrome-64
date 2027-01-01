#include "renderer/vulkan_renderer.h"

#include "core/diagnostics.h"
#include "renderer/vulkan_shaders_spv.h"

#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>

namespace chrome::renderer {

namespace {

float HalfToFloat(uint16_t h) {
    const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16u;
    const uint32_t exp = (h >> 10u) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;

    uint32_t bits = 0;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            // Subnormal
            float val = static_cast<float>(mant) * (1.0f / 16777216.0f);
            return (sign != 0u) ? -val : val;
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    }

    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(float));
    return out;
}

bool ComputeVerticesAabb(const std::vector<GpuVertex3D>& vertices,
                         float outMin[3],
                         float outMax[3]) {
    if (vertices.empty()) {
        return false;
    }
    float mnX = std::numeric_limits<float>::infinity();
    float mnY = std::numeric_limits<float>::infinity();
    float mnZ = std::numeric_limits<float>::infinity();
    float mxX = -std::numeric_limits<float>::infinity();
    float mxY = -std::numeric_limits<float>::infinity();
    float mxZ = -std::numeric_limits<float>::infinity();
    for (const auto& v : vertices) {
        if (!std::isfinite(v.pos[0]) || !std::isfinite(v.pos[1]) || !std::isfinite(v.pos[2])) {
            continue;
        }
        if (v.pos[0] < mnX) mnX = v.pos[0];
        if (v.pos[1] < mnY) mnY = v.pos[1];
        if (v.pos[2] < mnZ) mnZ = v.pos[2];
        if (v.pos[0] > mxX) mxX = v.pos[0];
        if (v.pos[1] > mxY) mxY = v.pos[1];
        if (v.pos[2] > mxZ) mxZ = v.pos[2];
    }
    if (!std::isfinite(mnX) || !std::isfinite(mxX)) {
        return false;
    }
    outMin[0] = mnX; outMin[1] = mnY; outMin[2] = mnZ;
    outMax[0] = mxX; outMax[1] = mxY; outMax[2] = mxZ;
    return true;
}

} // namespace

FrustumPlanes ExtractFrustumPlanesFromViewProj(const float viewProj[16]) {
    // Extracts 6 world-space frustum planes (nx, ny, nz, d) with outward-pointing normals
    // matching CCamera frustum plane convention (dot(n, p) + d > 0 => outside).
    // Works for both standard Vulkan [0..1] Z and Reversed-Z [1..0] since both satisfy 0 <= z <= w.
    // SRC: ChromeEngine2.c:285334 (FUN_10217a30 CCamera::BuildFrustumPlanes)
    FrustumPlanes f{};
    auto row = [&](int r, float out[4]) {
        out[0] = viewProj[0 * 4 + r];
        out[1] = viewProj[1 * 4 + r];
        out[2] = viewProj[2 * 4 + r];
        out[3] = viewProj[3 * 4 + r];
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);

    // Outward normals: negate inward half-space inequalities
    // Left:   -(r3 + r0), Right: -(r3 - r0)
    // Bottom: -(r3 + r1), Top:   -(r3 - r1)
    // Near/Far (0 <= z <= w): -(r3 - r2) and -r2
    const float raw[6][4] = {
        {-(r3[0] + r0[0]), -(r3[1] + r0[1]), -(r3[2] + r0[2]), -(r3[3] + r0[3])},
        {-(r3[0] - r0[0]), -(r3[1] - r0[1]), -(r3[2] - r0[2]), -(r3[3] - r0[3])},
        {-(r3[0] + r1[0]), -(r3[1] + r1[1]), -(r3[2] + r1[2]), -(r3[3] + r1[3])},
        {-(r3[0] - r1[0]), -(r3[1] - r1[1]), -(r3[2] - r1[2]), -(r3[3] - r1[3])},
        {-(r3[0] - r2[0]), -(r3[1] - r2[1]), -(r3[2] - r2[2]), -(r3[3] - r2[3])},
        {-r2[0],           -r2[1],           -r2[2],           -r2[3]},
    };

    for (int i = 0; i < 6; ++i) {
        const float lenSq = raw[i][0] * raw[i][0] + raw[i][1] * raw[i][1] + raw[i][2] * raw[i][2];
        if (!std::isfinite(lenSq) || lenSq <= 1e-12f) {
            // Infinite Reversed-Z projection (FUN_10217240: proj[10]=0, proj[14]=zNear) yields r2=(0,0,0,zNear),
            // so plane 5 (-r2) has zero normal and d=-zNear <= 0 (no far clip plane). Keep planes 0..4 active!
            // SRC: ChromeEngine2.c:285041-285075 (FUN_10217240 infinite-far projection), 285334 (FUN_10217a30)
            if (i == 5 && std::isfinite(lenSq) && std::isfinite(raw[5][3]) && raw[5][3] <= 0.0f) {
                f.planes[5][0] = 0.0f;
                f.planes[5][1] = 0.0f;
                f.planes[5][2] = 0.0f;
                f.planes[5][3] = -1.0f;
                continue;
            }
            f.valid = false;
            return f;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        f.planes[i][0] = raw[i][0] * invLen;
        f.planes[i][1] = raw[i][1] * invLen;
        f.planes[i][2] = raw[i][2] * invLen;
        f.planes[i][3] = raw[i][3] * invLen;
    }
    f.valid = true;
    return f;
}

bool TestWorldAabbInFrustum(const FrustumPlanes& frustum,
                            const float center[3],
                            const float halfExtents[3]) {
    // SRC: ChromeEngine2.c:272599 (FUN_10203020), 272638 (FUN_102030f0)
    if (!frustum.valid) {
        return true;
    }
    for (int i = 0; i < 6; ++i) {
        const float* p = frustum.planes[i];
        const float r = std::fabs(halfExtents[0] * p[0]) +
                        std::fabs(halfExtents[1] * p[1]) +
                        std::fabs(halfExtents[2] * p[2]);
        const float s = center[0] * p[0] + center[1] * p[1] + center[2] * p[2] + p[3];
        if (s > r) {
            return false; // outside plane (FUN_10203020 returns 1)
        }
    }
    return true;
}

bool ShouldDistanceCullAabb(const float camPos[3],
                            float proj00,
                            float meshCullSizePx,
                            const float center[3],
                            const float halfExtents[3],
                            float overrideMaxExtent) {
    // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0 r_dist_cull), 16438 (default 5.0f px @ 640px)
    if (meshCullSizePx <= 0.0f) {
        return false;
    }
    const float absP00 = std::fabs(proj00);
    if (absP00 <= 1e-6f) {
        return false;
    }
    const float dx = center[0] - camPos[0];
    const float dy = center[1] - camPos[1];
    const float dz = center[2] - camPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    // Minimum distance threshold: 3500.0 cm = 35.0 m (distSq >= 1.225e+07)
    // SRC: ChromeEngine2.c:20215 (FUN_1001a8e0)
    if (distSq < 1.225e+07f) {
        return false;
    }
    // SRC: ChromeEngine2.c:20222-20228 (FUN_1001a8e0 uses whole CMeshObject AABB max extent from FUN_10058e50)
    const float maxExtent = (overrideMaxExtent > 0.0f)
        ? overrideMaxExtent
        : (2.0f * std::max({halfExtents[0], halfExtents[1], halfExtents[2]}));
    const float dist = std::sqrt(distSq);
    // projWidth = (maxExtent * near) / dist < meshCullSizePx * (1/640) * (right - left)
    // Since proj[0] = 2 * near / (right - left), multiply both sides by 2 / (right - left):
    // (maxExtent * |proj00|) / dist < meshCullSizePx * (2.0 / 640.0) = meshCullSizePx * 0.003125f
    return (maxExtent * absP00) < (dist * meshCullSizePx * 0.003125f);
}

RuntimeVulkanRenderer::~RuntimeVulkanRenderer() {
    Shutdown();
}

bool RuntimeVulkanRenderer::InitializeHeadless(uint32_t width, uint32_t height, std::string& outError) {
    return InitCore(width, height, {}, nullptr, outError);
}

bool RuntimeVulkanRenderer::InitializeWithSdlWindow(SDL_Window* window,
                                                    uint32_t width,
                                                    uint32_t height,
                                                    std::string& outError) {
    if (!window) {
        outError = "InitializeWithSdlWindow called with null SDL_Window";
        return false;
    }
    uint32_t extCount = 0;
    const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&extCount);
    if (!sdlExts || extCount == 0) {
        outError = std::string("SDL_Vulkan_GetInstanceExtensions failed: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> exts(sdlExts, sdlExts + extCount);
    return InitCore(width, height, exts, window, outError);
}

bool RuntimeVulkanRenderer::InitCore(uint32_t width,
                                     uint32_t height,
                                     const std::vector<const char*>& instanceExtensions,
                                     SDL_Window* sdlWindow,
                                     std::string& outError) {
    Shutdown();
    width_ = width;
    height_ = height;

    PFN_vkGetInstanceProcAddr externalProc = nullptr;
    if (sdlWindow != nullptr) {
        externalProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    }
    if (!loader_.LoadGlobal(outError, externalProc)) {
        return false;
    }
    const auto& vk = loader_.Fn();

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "Chrome64";
    appInfo.applicationVersion = VK_MAKE_API_VERSION(0, 0, 6, 0);
    appInfo.pEngineName = "ChromeEngine64";
    appInfo.engineVersion = VK_MAKE_API_VERSION(0, 0, 6, 0);
    appInfo.apiVersion = VK_API_VERSION_1_1;

    std::vector<const char*> enabledInstExts = instanceExtensions;
    static constexpr const char* kExtDebugUtilsName = "VK_EXT_debug_utils";
    if (vk.vkEnumerateInstanceExtensionProperties != nullptr) {
        uint32_t extCount = 0;
        if (vk.vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
            std::vector<VkExtensionPropertiesCompat> availExts(extCount);
            if (vk.vkEnumerateInstanceExtensionProperties(nullptr, &extCount, availExts.data()) == VK_SUCCESS) {
                bool hasDebugUtils = false;
                for (const auto& ep : availExts) {
                    if (std::strcmp(ep.extensionName, kExtDebugUtilsName) == 0) {
                        hasDebugUtils = true;
                        break;
                    }
                }
                if (hasDebugUtils) {
                    bool already = false;
                    for (const char* e : enabledInstExts) {
                        if (std::strcmp(e, kExtDebugUtilsName) == 0) {
                            already = true;
                            break;
                        }
                    }
                    if (!already) {
                        enabledInstExts.push_back(kExtDebugUtilsName);
                    }
                }
            }
        }
    }

    VkInstanceCreateInfo instInfo{};
    instInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instInfo.pApplicationInfo = &appInfo;
    instInfo.enabledExtensionCount = static_cast<uint32_t>(enabledInstExts.size());
    instInfo.ppEnabledExtensionNames = enabledInstExts.empty() ? nullptr : enabledInstExts.data();

    VkResult res = vk.vkCreateInstance(&instInfo, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        outError = "vkCreateInstance failed (VkResult=" + std::to_string(res) + ")";
        Shutdown();
        return false;
    }

    if (!loader_.LoadInstance(instance_, outError)) {
        Shutdown();
        return false;
    }

    if (sdlWindow != nullptr) {
        if (!SDL_Vulkan_CreateSurface(sdlWindow, instance_, nullptr, &surface_)) {
            outError = std::string("SDL_Vulkan_CreateSurface failed: ") + SDL_GetError();
            Shutdown();
            return false;
        }
    }

    uint32_t physCount = 0;
    vk.vkEnumeratePhysicalDevices(instance_, &physCount, nullptr);
    if (physCount == 0) {
        outError = "No Vulkan physical devices found";
        Shutdown();
        return false;
    }
    std::vector<VkPhysicalDevice> physDevices(physCount);
    vk.vkEnumeratePhysicalDevices(instance_, &physCount, physDevices.data());

    // Prefer discrete GPU, then integrated, then any GPU with a graphics queue
    int bestScore = -1;
    float chosenMaxAnisotropy = 1.0f;
    for (VkPhysicalDevice pd : physDevices) {
        VkPhysicalDeviceProperties props{};
        vk.vkGetPhysicalDeviceProperties(pd, &props);

        uint32_t qCount = 0;
        vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, qProps.data());

        int chosenQ = -1;
        for (uint32_t qi = 0; qi < qCount; ++qi) {
            if ((qProps[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) continue;
            if (surface_ != nullptr && vk.vkGetPhysicalDeviceSurfaceSupportKHR != nullptr) {
                VkBool32 present = VK_FALSE;
                vk.vkGetPhysicalDeviceSurfaceSupportKHR(pd, qi, surface_, &present);
                if (!present) continue;
            }
            chosenQ = static_cast<int>(qi);
            break;
        }
        if (chosenQ < 0) continue;

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 50;

        if (score > bestScore) {
            bestScore = score;
            physicalDevice_ = pd;
            graphicsQueueFamily_ = static_cast<uint32_t>(chosenQ);
            deviceInfo_.device_name = props.deviceName;
            deviceInfo_.api_version = props.apiVersion;
            deviceInfo_.device_type = props.deviceType;
            chosenMaxAnisotropy = props.limits.maxSamplerAnisotropy;
        }
    }

    if (!physicalDevice_) {
        outError = "No Vulkan physical device with a suitable graphics queue found";
        Shutdown();
        return false;
    }

    vk.vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memProps_);

    // Query physical device features & RGBA8 linear blit support for mipmap chain + anisotropic filtering (RE-039C)
    // SRC: ChromeEngine2.c:321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture: trilinear mipmaps + MaxAnisotropy),
    //      docs/re/RE-039-dx8-vs-vulkan-render-loop.md §4 (Paczka 3: RE-039C)
    VkPhysicalDeviceFeatures supportedFeatures{};
    vk.vkGetPhysicalDeviceFeatures(physicalDevice_, &supportedFeatures);
    VkPhysicalDeviceFeatures enabledFeatures{};
    samplerAnisotropyEnabled_ = (supportedFeatures.samplerAnisotropy == VK_TRUE);
    if (samplerAnisotropyEnabled_) {
        enabledFeatures.samplerAnisotropy = VK_TRUE;
        maxSamplerAnisotropy_ = std::min(8.0f, std::max(1.0f, chosenMaxAnisotropy));
    } else {
        maxSamplerAnisotropy_ = 1.0f;
    }

    VkFormatProperties rgbaFmtProps{};
    vk.vkGetPhysicalDeviceFormatProperties(physicalDevice_, VK_FORMAT_R8G8B8A8_UNORM, &rgbaFmtProps);
    rgba8SupportsLinearBlit_ =
        ((rgbaFmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0u) &&
        ((rgbaFmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0u) &&
        ((rgbaFmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0u);

    // Select depth format (D32_SFLOAT preferred, fallback D24_UNORM_S8_UINT)
    VkFormatProperties fmtProps{};
    vk.vkGetPhysicalDeviceFormatProperties(physicalDevice_, VK_FORMAT_D32_SFLOAT, &fmtProps);
    if ((fmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
        (fmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        deviceInfo_.depth_format = VK_FORMAT_D32_SFLOAT;
    } else {
        deviceInfo_.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    }

    const float queuePrio = 1.0f;
    VkDeviceQueueCreateInfo qInfo{};
    qInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qInfo.queueFamilyIndex = graphicsQueueFamily_;
    qInfo.queueCount = 1;
    qInfo.pQueuePriorities = &queuePrio;

    std::vector<const char*> devExts;
    if (surface_ != nullptr) {
        devExts.push_back("VK_KHR_swapchain");
    }

    VkDeviceCreateInfo devInfo{};
    devInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    devInfo.queueCreateInfoCount = 1;
    devInfo.pQueueCreateInfos = &qInfo;
    devInfo.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    devInfo.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();
    devInfo.pEnabledFeatures = &enabledFeatures;

    res = vk.vkCreateDevice(physicalDevice_, &devInfo, nullptr, &device_);
    if (res != VK_SUCCESS) {
        outError = "vkCreateDevice failed (VkResult=" + std::to_string(res) + ")";
        Shutdown();
        return false;
    }

    if (!loader_.LoadDevice(device_, surface_ != nullptr, outError)) {
        Shutdown();
        return false;
    }

    vk.vkGetDeviceQueue(device_, graphicsQueueFamily_, 0, &graphicsQueue_);

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = graphicsQueueFamily_;
    res = vk.vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_);
    if (res != VK_SUCCESS) {
        outError = "vkCreateCommandPool failed";
        Shutdown();
        return false;
    }

    VkCommandBufferAllocateInfo cmdAlloc{};
    cmdAlloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdAlloc.commandPool = commandPool_;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = kMaxFramesInFlight;
    res = vk.vkAllocateCommandBuffers(device_, &cmdAlloc, renderCmds_);
    if (res != VK_SUCCESS) {
        outError = "vkAllocateCommandBuffers failed";
        Shutdown();
        return false;
    }

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        res = vk.vkCreateFence(device_, &fenceInfo, nullptr, &renderFences_[i]);
        if (res != VK_SUCCESS) {
            outError = "vkCreateFence failed";
            Shutdown();
            return false;
        }
        frameSlotInFlight_[i] = false;
    }
    currentFrame_ = 0u;
    frameCounter_ = 0u;

    // Create samplers (repeat for diffuse/detail, clamp for lightmap/shadow/clamp materials)
    // SRC: ChromeEngine2.c:321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture: trilinear + MaxAnisotropy),
    //      docs/re/RE-039-dx8-vs-vulkan-render-loop.md §4 (Paczka 3: RE-039C)
    VkSamplerCreateInfo sampInfo{};
    sampInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampInfo.magFilter = VK_FILTER_LINEAR;
    sampInfo.minFilter = VK_FILTER_LINEAR;
    sampInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampInfo.minLod = 0.0f;
    sampInfo.maxLod = VK_LOD_CLAMP_NONE;
    if (samplerAnisotropyEnabled_) {
        sampInfo.anisotropyEnable = VK_TRUE;
        sampInfo.maxAnisotropy = maxSamplerAnisotropy_;
    }
    if (vk.vkCreateSampler(device_, &sampInfo, nullptr, &samplerRepeat_) != VK_SUCCESS) {
        outError = "vkCreateSampler (repeat) failed";
        Shutdown();
        return false;
    }
    sampInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vk.vkCreateSampler(device_, &sampInfo, nullptr, &samplerClamp_) != VK_SUCCESS) {
        outError = "vkCreateSampler (clamp) failed";
        Shutdown();
        return false;
    }

    if (surface_ != nullptr && vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR != nullptr) {
        VkSurfaceCapabilitiesKHR caps{};
        if (vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &caps) == VK_SUCCESS) {
            if (caps.currentExtent.width != UINT32_MAX &&
                caps.currentExtent.width > 0 && caps.currentExtent.height > 0) {
                width_ = caps.currentExtent.width;
                height_ = caps.currentExtent.height;
            }
        }
    }
    width_ = std::max(width_, 1u);
    height_ = std::max(height_, 1u);

    if (!CreateOffscreenTargets(outError) ||
        !CreateOffscreenRenderPassAndFramebuffer(outError) ||
        !CreateShadowResources(outError) ||
        !CreateDescriptorsAndPipelines(outError) ||
        !CreatePostProcessResources(outError)) {
        Shutdown();
        return false;
    }

    if (surface_ != nullptr && !CreateSwapchainAndComposite(outError)) {
        Shutdown();
        return false;
    }

    // Upload built-in 1x1 white texture as handle 0 and create a default material binding for solid 2D quads
    const uint8_t whitePixel[4] = {255, 255, 255, 255};
    uint32_t whiteHandle = 0;
    if (!UploadTextureRgba8(1, 1, whitePixel, false, whiteHandle, outError)) {
        Shutdown();
        return false;
    }
    if (!CreateMaterialBinding(whiteHandle, whiteHandle, whiteHandle, whiteMaterialBinding_, outError)) {
        Shutdown();
        return false;
    }

    framesPresented_ = 0;
    return true;
}

void RuntimeVulkanRenderer::Shutdown() {
    const auto& vk = loader_.Fn();
    if (device_ != nullptr && vk.vkDeviceWaitIdle != nullptr) {
        vk.vkDeviceWaitIdle(device_);
    }

    if (device_ != nullptr) {
        for (auto& m : meshes_) {
            for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
                if (m.dynamic_vb_mapped[f] != nullptr && m.dynamic_vertex_buffers[f].memory != nullptr) {
                    vk.vkUnmapMemory(device_, m.dynamic_vertex_buffers[f].memory);
                    m.dynamic_vb_mapped[f] = nullptr;
                }
                DestroyBuffer(m.dynamic_vertex_buffers[f]);
            }
            DestroyBuffer(m.vertex_buffer);
            DestroyBuffer(m.index_buffer);
        }
        meshes_.clear();

        for (auto& t : textures_) {
            DestroyImage(t.image);
        }
        textures_.clear();
        materialSets_.clear();

        for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
            if (sceneUboMapped_[f] != nullptr && sceneUboBuffers_[f].memory != nullptr) {
                vk.vkUnmapMemory(device_, sceneUboBuffers_[f].memory);
                sceneUboMapped_[f] = nullptr;
            }
            DestroyBuffer(sceneUboBuffers_[f]);
            if (hudVertexMapped_[f] != nullptr && hudVertexBuffers_[f].memory != nullptr) {
                vk.vkUnmapMemory(device_, hudVertexBuffers_[f].memory);
                hudVertexMapped_[f] = nullptr;
            }
            DestroyBuffer(hudVertexBuffers_[f]);
            if (imageAvailableSems_[f]) vk.vkDestroySemaphore(device_, imageAvailableSems_[f], nullptr);
        }
        hudVertexCapacity_ = 0;
        if (hudMultiplyPipeline_) vk.vkDestroyPipeline(device_, hudMultiplyPipeline_, nullptr);
        if (hudAdditiveOneOnePipeline_) vk.vkDestroyPipeline(device_, hudAdditiveOneOnePipeline_, nullptr);
        if (hudAdditivePipeline_) vk.vkDestroyPipeline(device_, hudAdditivePipeline_, nullptr);
        if (hudPipeline_) vk.vkDestroyPipeline(device_, hudPipeline_, nullptr);
        if (hudPipelineLayout_) vk.vkDestroyPipelineLayout(device_, hudPipelineLayout_, nullptr);
        if (compositeOverlayPipeline_) vk.vkDestroyPipeline(device_, compositeOverlayPipeline_, nullptr);
        if (compositePipeline_) vk.vkDestroyPipeline(device_, compositePipeline_, nullptr);
        if (compositePipelineLayout_) vk.vkDestroyPipelineLayout(device_, compositePipelineLayout_, nullptr);
        if (compositeSetLayout_) vk.vkDestroyDescriptorSetLayout(device_, compositeSetLayout_, nullptr);
        DestroyPostProcessTargetsAndFramebuffers();
        if (bloomUpPipeline_) vk.vkDestroyPipeline(device_, bloomUpPipeline_, nullptr);
        if (bloomDownPipeline_) vk.vkDestroyPipeline(device_, bloomDownPipeline_, nullptr);
        if (bloomBrightPipeline_) vk.vkDestroyPipeline(device_, bloomBrightPipeline_, nullptr);
        if (gtaoSsgiBlurPipeline_) vk.vkDestroyPipeline(device_, gtaoSsgiBlurPipeline_, nullptr);
        if (gtaoSsgiPipeline_) vk.vkDestroyPipeline(device_, gtaoSsgiPipeline_, nullptr);
        if (postPipelineLayout_) vk.vkDestroyPipelineLayout(device_, postPipelineLayout_, nullptr);
        if (postAdditiveRenderPass_) vk.vkDestroyRenderPass(device_, postAdditiveRenderPass_, nullptr);
        if (postRenderPass_) vk.vkDestroyRenderPass(device_, postRenderPass_, nullptr);
        DestroySwapchainImagesAndViews();
        if (swapchainOverlayRenderPass_) vk.vkDestroyRenderPass(device_, swapchainOverlayRenderPass_, nullptr);
        if (swapchainRenderPass_) vk.vkDestroyRenderPass(device_, swapchainRenderPass_, nullptr);
        if (swapchain_ && vk.vkDestroySwapchainKHR) vk.vkDestroySwapchainKHR(device_, swapchain_, nullptr);

        for (size_t i = 0; i < kBlendModeCount; ++i) {
            if (pipelineNoDepthBlend_[i]) vk.vkDestroyPipeline(device_, pipelineNoDepthBlend_[i], nullptr);
            for (int c = 0; c < 3; ++c) {
                if (pipelineDecal_[i][c]) vk.vkDestroyPipeline(device_, pipelineDecal_[i][c], nullptr);
                if (pipelineBlendZWrite_[i][c]) vk.vkDestroyPipeline(device_, pipelineBlendZWrite_[i][c], nullptr);
            }
        }
        for (int i = 0; i < 3; ++i) {
            if (pipelineOpaqueNoZWrite_[i]) vk.vkDestroyPipeline(device_, pipelineOpaqueNoZWrite_[i], nullptr);
            if (pipelineInvMultiply_[i]) vk.vkDestroyPipeline(device_, pipelineInvMultiply_[i], nullptr);
            if (pipelineMultiply_[i]) vk.vkDestroyPipeline(device_, pipelineMultiply_[i], nullptr);
            if (pipelineSrcColorInvSrcAlpha_[i]) vk.vkDestroyPipeline(device_, pipelineSrcColorInvSrcAlpha_[i], nullptr);
            if (pipelineScreenGlass_[i]) vk.vkDestroyPipeline(device_, pipelineScreenGlass_[i], nullptr);
            if (pipelineAdditiveSrcColor_[i]) vk.vkDestroyPipeline(device_, pipelineAdditiveSrcColor_[i], nullptr);
            if (pipelineAdditiveOneOne_[i]) vk.vkDestroyPipeline(device_, pipelineAdditiveOneOne_[i], nullptr);
            if (pipelineAdditive_[i]) vk.vkDestroyPipeline(device_, pipelineAdditive_[i], nullptr);
            if (pipelineAlphaBlend_[i]) vk.vkDestroyPipeline(device_, pipelineAlphaBlend_[i], nullptr);
        }
        if (pipelineSky_) vk.vkDestroyPipeline(device_, pipelineSky_, nullptr);
        if (pipelineCullNone_) vk.vkDestroyPipeline(device_, pipelineCullNone_, nullptr);
        if (pipelineCullCcw_) vk.vkDestroyPipeline(device_, pipelineCullCcw_, nullptr);
        if (pipelineCullCw_) vk.vkDestroyPipeline(device_, pipelineCullCw_, nullptr);
        if (shadowAlphaTestPipeline_) vk.vkDestroyPipeline(device_, shadowAlphaTestPipeline_, nullptr);
        if (shadowOpaquePipeline_) vk.vkDestroyPipeline(device_, shadowOpaquePipeline_, nullptr);
        if (pipelineLayout_) vk.vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (descriptorPool_) vk.vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
        if (materialSetLayout_) vk.vkDestroyDescriptorSetLayout(device_, materialSetLayout_, nullptr);
        if (sceneSetLayout_) vk.vkDestroyDescriptorSetLayout(device_, sceneSetLayout_, nullptr);

        if (localShadowFramebuffer_) vk.vkDestroyFramebuffer(device_, localShadowFramebuffer_, nullptr);
        if (shadowFramebuffer_) vk.vkDestroyFramebuffer(device_, shadowFramebuffer_, nullptr);
        if (localShadowRenderPass_) vk.vkDestroyRenderPass(device_, localShadowRenderPass_, nullptr);
        if (shadowRenderPass_) vk.vkDestroyRenderPass(device_, shadowRenderPass_, nullptr);
        if (shadowSampler_) vk.vkDestroySampler(device_, shadowSampler_, nullptr);
        DestroyImage(localShadowDepth_);
        DestroyImage(shadowDepth_);

        if (offscreenFramebuffer_) vk.vkDestroyFramebuffer(device_, offscreenFramebuffer_, nullptr);
        if (offscreenRenderPass_) vk.vkDestroyRenderPass(device_, offscreenRenderPass_, nullptr);
        DestroyImage(offscreenDepth_);
        DestroyImage(offscreenNormals_);
        DestroyImage(offscreenColor_);

        if (samplerClamp_) vk.vkDestroySampler(device_, samplerClamp_, nullptr);
        if (samplerRepeat_) vk.vkDestroySampler(device_, samplerRepeat_, nullptr);
        for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
            if (renderFences_[f]) vk.vkDestroyFence(device_, renderFences_[f], nullptr);
        }
        if (commandPool_) vk.vkDestroyCommandPool(device_, commandPool_, nullptr);

        vk.vkDestroyDevice(device_, nullptr);
    }

    if (surface_ != nullptr && instance_ != nullptr && vk.vkDestroySurfaceKHR != nullptr) {
        vk.vkDestroySurfaceKHR(instance_, surface_, nullptr);
    }
    if (instance_ != nullptr && vk.vkDestroyInstance != nullptr) {
        vk.vkDestroyInstance(instance_, nullptr);
    }

    swapchainRenderFinishedSems_.clear();
    swapchainImagesInFlight_.clear();
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        imageAvailableSems_[f] = nullptr;
        sceneUboMapped_[f] = nullptr;
        hudVertexMapped_[f] = nullptr;
        sceneDescriptorSets_[f] = nullptr;
        renderFences_[f] = nullptr;
        renderCmds_[f] = nullptr;
        frameSlotInFlight_[f] = false;
    }
    currentFrame_ = 0u;
    frameCounter_ = 0u;
    hudMultiplyPipeline_ = nullptr;
    hudAdditiveOneOnePipeline_ = nullptr;
    hudAdditivePipeline_ = nullptr;
    hudPipeline_ = nullptr;
    hudPipelineLayout_ = nullptr;
    compositePipeline_ = nullptr;
    compositeOverlayPipeline_ = nullptr;
    compositePipelineLayout_ = nullptr;
    compositeSetLayout_ = nullptr;
    compositeDescriptorSet_ = nullptr;
    postRenderPass_ = nullptr;
    postAdditiveRenderPass_ = nullptr;
    postPipelineLayout_ = nullptr;
    gtaoSsgiPipeline_ = nullptr;
    gtaoSsgiBlurPipeline_ = nullptr;
    bloomBrightPipeline_ = nullptr;
    bloomDownPipeline_ = nullptr;
    bloomUpPipeline_ = nullptr;
    gtaoSsgiSet_ = nullptr;
    gtaoSsgiBlurSet_ = nullptr;
    gtaoSsgiBlurPingSet_ = nullptr;
    bloomBrightSet_ = nullptr;
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        bloomMipFbs_[i] = nullptr;
        bloomMipSets_[i] = nullptr;
    }
    gtaoSsgiRawFb_ = nullptr;
    gtaoSsgiBlurFb_ = nullptr;
    swapchainRenderPass_ = nullptr;
    swapchainOverlayRenderPass_ = nullptr;
    swapchain_ = nullptr;
    swapchainExtent_ = {};
    whiteMaterialBinding_ = 0;
    framesPresented_ = 0;
    for (size_t i = 0; i < kBlendModeCount; ++i) {
        pipelineNoDepthBlend_[i] = nullptr;
        for (int c = 0; c < 3; ++c) {
            pipelineDecal_[i][c] = nullptr;
            pipelineBlendZWrite_[i][c] = nullptr;
        }
    }
    for (int i = 0; i < 3; ++i) {
        pipelineOpaqueNoZWrite_[i] = nullptr;
        pipelineInvMultiply_[i] = nullptr;
        pipelineMultiply_[i] = nullptr;
        pipelineSrcColorInvSrcAlpha_[i] = nullptr;
        pipelineScreenGlass_[i] = nullptr;
        pipelineAdditiveSrcColor_[i] = nullptr;
        pipelineAdditiveOneOne_[i] = nullptr;
        pipelineAdditive_[i] = nullptr;
        pipelineAlphaBlend_[i] = nullptr;
    }
    pipelineSky_ = nullptr;
    pipelineCullNone_ = nullptr;
    pipelineCullCcw_ = nullptr;
    pipelineCullCw_ = nullptr;
    shadowOpaquePipeline_ = nullptr;
    shadowAlphaTestPipeline_ = nullptr;
    localShadowFramebuffer_ = nullptr;
    shadowFramebuffer_ = nullptr;
    localShadowRenderPass_ = nullptr;
    shadowRenderPass_ = nullptr;
    shadowSampler_ = nullptr;
    nextMeshRevision_ = 1u;
    InvalidateLocalShadowCache();
    shadowOpaqueCasters_.clear();
    shadowAlphaTestCasters_.clear();
    pipelineLayout_ = nullptr;
    descriptorPool_ = nullptr;
    materialSetLayout_ = nullptr;
    sceneSetLayout_ = nullptr;
    offscreenFramebuffer_ = nullptr;
    offscreenRenderPass_ = nullptr;
    samplerClamp_ = nullptr;
    samplerRepeat_ = nullptr;
    samplerAnisotropyEnabled_ = false;
    maxSamplerAnisotropy_ = 1.0f;
    rgba8SupportsLinearBlit_ = false;
    commandPool_ = nullptr;
    graphicsQueue_ = nullptr;
    device_ = nullptr;
    physicalDevice_ = nullptr;
    surface_ = nullptr;
    instance_ = nullptr;
    loader_.Unload();
}

uint32_t RuntimeVulkanRenderer::FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const {
    for (uint32_t i = 0; i < memProps_.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) != 0u &&
            (memProps_.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool RuntimeVulkanRenderer::CreateBuffer(VkDeviceSize size,
                                         VkBufferUsageFlags usage,
                                         VkMemoryPropertyFlags memProps,
                                         GpuBuffer& outBuf,
                                         std::string& outError) {
    const auto& vk = loader_.Fn();
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (vk.vkCreateBuffer(device_, &info, nullptr, &outBuf.buffer) != VK_SUCCESS) {
        outError = "vkCreateBuffer failed";
        return false;
    }

    VkMemoryRequirements req{};
    vk.vkGetBufferMemoryRequirements(device_, outBuf.buffer, &req);
    const uint32_t memIdx = FindMemoryType(req.memoryTypeBits, memProps);
    if (memIdx == UINT32_MAX) {
        outError = "Failed to find suitable Vulkan memory type for buffer";
        DestroyBuffer(outBuf);
        return false;
    }

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memIdx;
    if (vk.vkAllocateMemory(device_, &alloc, nullptr, &outBuf.memory) != VK_SUCCESS) {
        outError = "vkAllocateMemory failed for buffer";
        DestroyBuffer(outBuf);
        return false;
    }

    if (vk.vkBindBufferMemory(device_, outBuf.buffer, outBuf.memory, 0) != VK_SUCCESS) {
        outError = "vkBindBufferMemory failed";
        DestroyBuffer(outBuf);
        return false;
    }

    outBuf.size = size;
    return true;
}

void RuntimeVulkanRenderer::DestroyBuffer(GpuBuffer& buf) {
    const auto& vk = loader_.Fn();
    if (buf.buffer) vk.vkDestroyBuffer(device_, buf.buffer, nullptr);
    if (buf.memory) vk.vkFreeMemory(device_, buf.memory, nullptr);
    buf = GpuBuffer{};
}

bool RuntimeVulkanRenderer::CreateImage2D(uint32_t width,
                                          uint32_t height,
                                          VkFormat format,
                                          VkImageUsageFlags usage,
                                          VkImageAspectFlags aspect,
                                          GpuImage& outImg,
                                          std::string& outError,
                                          uint32_t mipLevels) {
    const auto& vk = loader_.Fn();
    const uint32_t clampedMips = std::max(1u, mipLevels);
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = clampedMips;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vk.vkCreateImage(device_, &info, nullptr, &outImg.image) != VK_SUCCESS) {
        outError = "vkCreateImage failed";
        return false;
    }

    VkMemoryRequirements req{};
    vk.vkGetImageMemoryRequirements(device_, outImg.image, &req);
    const uint32_t memIdx = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memIdx == UINT32_MAX) {
        outError = "Failed to find device-local memory for image";
        DestroyImage(outImg);
        return false;
    }

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memIdx;
    if (vk.vkAllocateMemory(device_, &alloc, nullptr, &outImg.memory) != VK_SUCCESS) {
        outError = "vkAllocateMemory failed for image";
        DestroyImage(outImg);
        return false;
    }

    if (vk.vkBindImageMemory(device_, outImg.image, outImg.memory, 0) != VK_SUCCESS) {
        outError = "vkBindImageMemory failed";
        DestroyImage(outImg);
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = outImg.image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = aspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = clampedMips;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;

    if (vk.vkCreateImageView(device_, &viewInfo, nullptr, &outImg.view) != VK_SUCCESS) {
        outError = "vkCreateImageView failed";
        DestroyImage(outImg);
        return false;
    }

    outImg.format = format;
    outImg.width = width;
    outImg.height = height;
    outImg.mipLevels = clampedMips;
    return true;
}

void RuntimeVulkanRenderer::DestroyImage(GpuImage& img) {
    const auto& vk = loader_.Fn();
    if (img.view) vk.vkDestroyImageView(device_, img.view, nullptr);
    if (img.image) vk.vkDestroyImage(device_, img.image, nullptr);
    if (img.memory) vk.vkFreeMemory(device_, img.memory, nullptr);
    img = GpuImage{};
}

bool RuntimeVulkanRenderer::ExecuteImmediateCommands(const std::function<void(VkCommandBuffer)>& recordFn,
                                                     std::string& outError) {
    const auto& vk = loader_.Fn();
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = commandPool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = nullptr;
    if (vk.vkAllocateCommandBuffers(device_, &alloc, &cmd) != VK_SUCCESS) {
        outError = "vkAllocateCommandBuffers (immediate) failed";
        return false;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk.vkBeginCommandBuffer(cmd, &beginInfo);

    recordFn(cmd);

    vk.vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;

    const VkResult res = vk.vkQueueSubmit(graphicsQueue_, 1, &submit, nullptr);
    vk.vkQueueWaitIdle(graphicsQueue_);
    ++framePerf_.waitIdleCalls;
    vk.vkFreeCommandBuffers(device_, commandPool_, 1, &cmd);

    if (res != VK_SUCCESS) {
        outError = "vkQueueSubmit (immediate) failed";
        return false;
    }
    return true;
}

void RuntimeVulkanRenderer::TransitionImageLayout(VkCommandBuffer cmd,
                                                  VkImage image,
                                                  VkImageAspectFlags aspect,
                                                  VkImageLayout oldLayout,
                                                  VkImageLayout newLayout,
                                                  VkPipelineStageFlags srcStage,
                                                  VkPipelineStageFlags dstStage,
                                                  VkAccessFlags srcAccess,
                                                  VkAccessFlags dstAccess,
                                                  uint32_t baseMipLevel,
                                                  uint32_t levelCount) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = baseMipLevel;
    barrier.subresourceRange.levelCount = levelCount;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    loader_.Fn().vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void RuntimeVulkanRenderer::RecordGenerateMipmaps(VkCommandBuffer cmd,
                                                  VkImage image,
                                                  uint32_t width,
                                                  uint32_t height,
                                                  uint32_t mipLevels) {
    // Generates mipmap chain levels 1..mipLevels-1 from mip 0 via vkCmdBlitImage and transitions all levels to SHADER_READ_ONLY_OPTIMAL.
    // SRC: ChromeEngine2.c:321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture: full mipmap chain),
    //      docs/re/RE-039-dx8-vs-vulkan-render-loop.md §4 (Paczka 3: RE-039C)
    if (mipLevels <= 1u) {
        TransitionImageLayout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              0u, 1u);
        return;
    }

    const auto& vk = loader_.Fn();
    int32_t mipW = static_cast<int32_t>(width);
    int32_t mipH = static_cast<int32_t>(height);
    for (uint32_t i = 1u; i < mipLevels; ++i) {
        TransitionImageLayout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                              i - 1u, 1u);

        const int32_t nextW = std::max(1, mipW / 2);
        const int32_t nextH = std::max(1, mipH / 2);

        VkImageBlit blit{};
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {mipW, mipH, 1};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = i - 1u;
        blit.srcSubresource.baseArrayLayer = 0;
        blit.srcSubresource.layerCount = 1;
        blit.dstOffsets[0] = {0, 0, 0};
        blit.dstOffsets[1] = {nextW, nextH, 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.mipLevel = i;
        blit.dstSubresource.baseArrayLayer = 0;
        blit.dstSubresource.layerCount = 1;

        vk.vkCmdBlitImage(cmd,
                          image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          1, &blit, VK_FILTER_LINEAR);

        TransitionImageLayout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                              i - 1u, 1u);

        mipW = nextW;
        mipH = nextH;
    }

    TransitionImageLayout(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          mipLevels - 1u, 1u);
}

bool RuntimeVulkanRenderer::CreateOffscreenTargets(std::string& outError) {
    const VkImageUsageFlags colorUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkImageUsageFlags depthUsage =
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    if (!CreateImage2D(width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT, colorUsage,
                       VK_IMAGE_ASPECT_COLOR_BIT, offscreenColor_, outError)) {
        return false;
    }
    if (!CreateImage2D(width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT, colorUsage,
                       VK_IMAGE_ASPECT_COLOR_BIT, offscreenNormals_, outError)) {
        return false;
    }
    if (!CreateImage2D(width_, height_, deviceInfo_.depth_format, depthUsage,
                       VK_IMAGE_ASPECT_DEPTH_BIT, offscreenDepth_, outError)) {
        return false;
    }
    return true;
}

bool RuntimeVulkanRenderer::CreateOffscreenRenderPassAndFramebuffer(std::string& outError) {
    const auto& vk = loader_.Fn();

    VkAttachmentDescription attachments[3]{};
    // 0: offscreen_color (R16G16B16A16_SFLOAT)
    attachments[0].format = offscreenColor_.format;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // 1: offscreen_normals (R16G16B16A16_SFLOAT)
    attachments[1].format = offscreenNormals_.format;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // 2: offscreen_depth (D32_SFLOAT or D24_UNORM_S8_UINT)
    attachments[2].format = offscreenDepth_.format;
    attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[2].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorRefs[2] = {
        {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
    };
    VkAttachmentReference depthRef = {2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 2;
    subpass.pColorAttachments = colorRefs;
    subpass.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpInfo{};
    rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpInfo.attachmentCount = 3;
    rpInfo.pAttachments = attachments;
    rpInfo.subpassCount = 1;
    rpInfo.pSubpasses = &subpass;
    rpInfo.dependencyCount = 2;
    rpInfo.pDependencies = deps;

    if (vk.vkCreateRenderPass(device_, &rpInfo, nullptr, &offscreenRenderPass_) != VK_SUCCESS) {
        outError = "vkCreateRenderPass (offscreen MRT) failed";
        return false;
    }

    VkImageView fbViews[3] = {offscreenColor_.view, offscreenNormals_.view, offscreenDepth_.view};
    VkFramebufferCreateInfo fbInfo{};
    fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbInfo.renderPass = offscreenRenderPass_;
    fbInfo.attachmentCount = 3;
    fbInfo.pAttachments = fbViews;
    fbInfo.width = width_;
    fbInfo.height = height_;
    fbInfo.layers = 1;

    if (vk.vkCreateFramebuffer(device_, &fbInfo, nullptr, &offscreenFramebuffer_) != VK_SUCCESS) {
        outError = "vkCreateFramebuffer (offscreen MRT) failed";
        return false;
    }
    return true;
}

bool RuntimeVulkanRenderer::CreateShadowResources(std::string& outError) {
    // Etap 10.4: 4-Cascade Sun CSM Atlas (2048x2048) + Local Omni/Spot Shadow Atlas (3072x2048)
    // SRC: ChromeEngine2.c:311675-311775 (FUN_10238280 CShadowMapMgr), 320726-320890 (FUN_10242670 CLight frustum)
    const auto& vk = loader_.Fn();
    const VkImageUsageFlags shadowUsage =
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!CreateImage2D(kShadowMapSize, kShadowMapSize, deviceInfo_.depth_format, shadowUsage,
                       VK_IMAGE_ASPECT_DEPTH_BIT, shadowDepth_, outError)) {
        return false;
    }
    if (!CreateImage2D(kLocalShadowAtlasWidth, kLocalShadowAtlasHeight, deviceInfo_.depth_format, shadowUsage,
                       VK_IMAGE_ASPECT_DEPTH_BIT, localShadowDepth_, outError)) {
        return false;
    }

    VkSamplerCreateInfo sampInfo{};
    sampInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampInfo.magFilter = VK_FILTER_NEAREST;
    sampInfo.minFilter = VK_FILTER_NEAREST;
    sampInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampInfo.maxLod = 1.0f;
    if (vk.vkCreateSampler(device_, &sampInfo, nullptr, &shadowSampler_) != VK_SUCCESS) {
        outError = "vkCreateSampler (shadow) failed";
        return false;
    }

    VkAttachmentDescription depthAtt{};
    depthAtt.format = shadowDepth_.format;
    depthAtt.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkAttachmentReference depthRef = {0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 0;
    subpass.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo rpInfo{};
    rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpInfo.attachmentCount = 1;
    rpInfo.pAttachments = &depthAtt;
    rpInfo.subpassCount = 1;
    rpInfo.pSubpasses = &subpass;
    rpInfo.dependencyCount = 2;
    rpInfo.pDependencies = deps;

    if (vk.vkCreateRenderPass(device_, &rpInfo, nullptr, &shadowRenderPass_) != VK_SUCCESS) {
        outError = "vkCreateRenderPass (shadow) failed";
        return false;
    }

    // Etap 11.2: Compatible LOAD_OP_LOAD render pass for local Omni/Spot shadow atlas sticky LRU cache.
    // Preserves cached tiles across frames; dirty slots are selectively cleared via vkCmdClearAttachments.
    // SRC: ChromeEngine2.c:311675-311775 (FUN_10238280 CShadowMapMgr), docs/re/E11-02-shadow-pipeline-optimization.md §3.2
    VkAttachmentDescription localDepthAtt = depthAtt;
    localDepthAtt.format = localShadowDepth_.format;
    localDepthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    localDepthAtt.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    localDepthAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkRenderPassCreateInfo localRpInfo = rpInfo;
    localRpInfo.pAttachments = &localDepthAtt;
    if (vk.vkCreateRenderPass(device_, &localRpInfo, nullptr, &localShadowRenderPass_) != VK_SUCCESS) {
        outError = "vkCreateRenderPass (local shadow) failed";
        return false;
    }

    VkFramebufferCreateInfo fbInfo{};
    fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbInfo.renderPass = shadowRenderPass_;
    fbInfo.attachmentCount = 1;
    fbInfo.pAttachments = &shadowDepth_.view;
    fbInfo.width = kShadowMapSize;
    fbInfo.height = kShadowMapSize;
    fbInfo.layers = 1;

    if (vk.vkCreateFramebuffer(device_, &fbInfo, nullptr, &shadowFramebuffer_) != VK_SUCCESS) {
        outError = "vkCreateFramebuffer (shadow) failed";
        return false;
    }

    VkFramebufferCreateInfo localFbInfo{};
    localFbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    localFbInfo.renderPass = localShadowRenderPass_;
    localFbInfo.attachmentCount = 1;
    localFbInfo.pAttachments = &localShadowDepth_.view;
    localFbInfo.width = kLocalShadowAtlasWidth;
    localFbInfo.height = kLocalShadowAtlasHeight;
    localFbInfo.layers = 1;

    if (vk.vkCreateFramebuffer(device_, &localFbInfo, nullptr, &localShadowFramebuffer_) != VK_SUCCESS) {
        outError = "vkCreateFramebuffer (local shadow) failed";
        return false;
    }

    // Transition both shadow atlases once into DEPTH_STENCIL_READ_ONLY_OPTIMAL so bindings 1 & 2 are valid
    // even when Static lighting mode skips shadow passes or no local lights are active.
    if (!ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        TransitionImageLayout(cmd, shadowDepth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              0, VK_ACCESS_SHADER_READ_BIT);
        TransitionImageLayout(cmd, localShadowDepth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              0, VK_ACCESS_SHADER_READ_BIT);
    }, outError)) {
        return false;
    }
    return true;
}

bool RuntimeVulkanRenderer::CreateDescriptorsAndPipelines(std::string& outError) {
    const auto& vk = loader_.Fn();

    // Set 0: binding 0 = Scene UBO, binding 1 = Sun CSM Atlas, binding 2 = Local Omni/Spot Shadow Atlas
    VkDescriptorSetLayoutBinding sceneBindings[3]{};
    sceneBindings[0].binding = 0;
    sceneBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    sceneBindings[0].descriptorCount = 1;
    sceneBindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    sceneBindings[1].binding = 1;
    sceneBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sceneBindings[1].descriptorCount = 1;
    sceneBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    sceneBindings[2].binding = 2;
    sceneBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sceneBindings[2].descriptorCount = 1;
    sceneBindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo sceneLayoutInfo{};
    sceneLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sceneLayoutInfo.bindingCount = 3;
    sceneLayoutInfo.pBindings = sceneBindings;
    if (vk.vkCreateDescriptorSetLayout(device_, &sceneLayoutInfo, nullptr, &sceneSetLayout_) != VK_SUCCESS) {
        outError = "vkCreateDescriptorSetLayout (scene) failed";
        return false;
    }

    // Set 1: Albedo, Detail, Lightmap samplers
    VkDescriptorSetLayoutBinding matBindings[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        matBindings[i].binding = i;
        matBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        matBindings[i].descriptorCount = 1;
        matBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo matLayoutInfo{};
    matLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    matLayoutInfo.bindingCount = 3;
    matLayoutInfo.pBindings = matBindings;
    if (vk.vkCreateDescriptorSetLayout(device_, &matLayoutInfo, nullptr, &materialSetLayout_) != VK_SUCCESS) {
        outError = "vkCreateDescriptorSetLayout (material) failed";
        return false;
    }

    // Descriptor pool (kMaxFramesInFlight scene sets + 1 composite set + up to 16384 material sets, freeable on module unload)
    // SRC: ChromeEngine2.c:291560-291850 (CMaterialMgr::LoadMaterial resource pool & lifecycle across levels)
    VkDescriptorPoolSize poolSizes[2] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384 * 3},
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = 16392;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    if (vk.vkCreateDescriptorPool(device_, &poolInfo, nullptr, &descriptorPool_) != VK_SUCCESS) {
        outError = "vkCreateDescriptorPool failed";
        return false;
    }

    // Create per-frame host-visible scene UBO buffers (persistently mapped; TRANSFER_DST supports vkCmdUpdateBuffer for 3D overlays)
    // SRC: ChromeEngine2.c:238664-239050 (CGame::Render; Etap 11.1 2 Frames-in-Flight UBO ring)
    VkDescriptorSetLayout sceneLayouts[kMaxFramesInFlight]{};
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        sceneLayouts[f] = sceneSetLayout_;
        if (!CreateBuffer(sizeof(GpuSceneUniforms),
                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          sceneUboBuffers_[f],
                          outError)) {
            return false;
        }
        if (vk.vkMapMemory(device_, sceneUboBuffers_[f].memory, 0, sizeof(GpuSceneUniforms), 0, &sceneUboMapped_[f]) != VK_SUCCESS) {
            outError = "vkMapMemory (scene UBO persistent) failed";
            return false;
        }
    }

    // Allocate & bind per-frame scene descriptor sets
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = descriptorPool_;
    allocInfo.descriptorSetCount = kMaxFramesInFlight;
    allocInfo.pSetLayouts = sceneLayouts;
    if (vk.vkAllocateDescriptorSets(device_, &allocInfo, sceneDescriptorSets_) != VK_SUCCESS) {
        outError = "vkAllocateDescriptorSets (scene) failed";
        return false;
    }

    VkDescriptorImageInfo shadowImgInfo{};
    shadowImgInfo.sampler = shadowSampler_;
    shadowImgInfo.imageView = shadowDepth_.view;
    shadowImgInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkDescriptorImageInfo localShadowImgInfo{};
    localShadowImgInfo.sampler = shadowSampler_;
    localShadowImgInfo.imageView = localShadowDepth_.view;
    localShadowImgInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        VkDescriptorBufferInfo bufInfo{};
        bufInfo.buffer = sceneUboBuffers_[f].buffer;
        bufInfo.offset = 0;
        bufInfo.range = sizeof(GpuSceneUniforms);

        VkWriteDescriptorSet sceneWrites[3]{};
        sceneWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        sceneWrites[0].dstSet = sceneDescriptorSets_[f];
        sceneWrites[0].dstBinding = 0;
        sceneWrites[0].descriptorCount = 1;
        sceneWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        sceneWrites[0].pBufferInfo = &bufInfo;
        sceneWrites[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        sceneWrites[1].dstSet = sceneDescriptorSets_[f];
        sceneWrites[1].dstBinding = 1;
        sceneWrites[1].descriptorCount = 1;
        sceneWrites[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sceneWrites[1].pImageInfo = &shadowImgInfo;
        sceneWrites[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        sceneWrites[2].dstSet = sceneDescriptorSets_[f];
        sceneWrites[2].dstBinding = 2;
        sceneWrites[2].descriptorCount = 1;
        sceneWrites[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sceneWrites[2].pImageInfo = &localShadowImgInfo;
        vk.vkUpdateDescriptorSets(device_, 3, sceneWrites, 0, nullptr);
    }

    // Pipeline layout (2 sets + 80 B push constants)
    VkDescriptorSetLayout setLayouts[2] = {sceneSetLayout_, materialSetLayout_};
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(GpuDrawPushConstants);

    VkPipelineLayoutCreateInfo plInfo{};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.setLayoutCount = 2;
    plInfo.pSetLayouts = setLayouts;
    plInfo.pushConstantRangeCount = 1;
    plInfo.pPushConstantRanges = &pushRange;
    if (vk.vkCreatePipelineLayout(device_, &plInfo, nullptr, &pipelineLayout_) != VK_SUCCESS) {
        outError = "vkCreatePipelineLayout failed";
        return false;
    }

    // Shader modules
    VkShaderModule vertMod = nullptr;
    VkShaderModule fragMod = nullptr;
    VkShaderModuleCreateInfo smInfo{};
    smInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smInfo.codeSize = sizeof(shaders::kScene3dVertSpv);
    smInfo.pCode = shaders::kScene3dVertSpv;
    if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &vertMod) != VK_SUCCESS) {
        outError = "vkCreateShaderModule (scene3d.vert) failed";
        return false;
    }
    smInfo.codeSize = sizeof(shaders::kScene3dFragSpv);
    smInfo.pCode = shaders::kScene3dFragSpv;
    if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &fragMod) != VK_SUCCESS) {
        vk.vkDestroyShaderModule(device_, vertMod, nullptr);
        outError = "vkCreateShaderModule (scene3d.frag) failed";
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertMod;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragMod;
    stages[1].pName = "main";

    VkVertexInputBindingDescription vBinding{};
    vBinding.binding = 0;
    vBinding.stride = sizeof(GpuVertex3D);
    vBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription vAttrs[5]{};
    vAttrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex3D, pos)};
    vAttrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex3D, normal)};
    vAttrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex3D, uv0)};
    vAttrs[3] = {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex3D, uv1)};
    vAttrs[4] = {4, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex3D, uv_lmap)};

    VkPipelineVertexInputStateCreateInfo viState{};
    viState.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    viState.vertexBindingDescriptionCount = 1;
    viState.pVertexBindingDescriptions = &vBinding;
    viState.vertexAttributeDescriptionCount = 5;
    viState.pVertexAttributeDescriptions = vAttrs;

    VkPipelineInputAssemblyStateCreateInfo iaState{};
    iaState.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iaState.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vpState{};
    vpState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vpState.viewportCount = 1;
    vpState.scissorCount = 1;

    VkPipelineMultisampleStateCreateInfo msState{};
    msState.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msState.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynState{};
    dynState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynState.dynamicStateCount = 2;
    dynState.pDynamicStates = dynStates;

    auto makePipeline = [&](VkCullModeFlags cull,
                            VkBool32 depthTest,
                            VkBool32 depthWrite,
                            VkCompareOp depthOp,
                            BlendMode blendMode,
                            VkPipeline& outPipe,
                            VkBool32 depthBiasEnable = VK_FALSE,
                            float depthBiasConst = 0.0f,
                            float depthBiasSlope = 0.0f) -> bool {
        VkPipelineRasterizationStateCreateInfo rsState{};
        rsState.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rsState.polygonMode = VK_POLYGON_MODE_FILL;
        rsState.cullMode = cull;
        rsState.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rsState.lineWidth = 1.0f;
        rsState.depthBiasEnable = depthBiasEnable;
        rsState.depthBiasConstantFactor = depthBiasConst;
        rsState.depthBiasSlopeFactor = depthBiasSlope;

        VkPipelineDepthStencilStateCreateInfo dsState{};
        dsState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        dsState.depthTestEnable = depthTest;
        dsState.depthWriteEnable = depthWrite;
        dsState.depthCompareOp = depthOp;

        VkPipelineColorBlendAttachmentState localCb[2]{};
        localCb[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (blendMode == BlendMode::Opaque) {
            localCb[0].blendEnable = VK_FALSE;
            localCb[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            localCb[1].blendEnable = VK_FALSE;
        } else {
            localCb[0].blendEnable = VK_TRUE;
            localCb[0].colorBlendOp = VK_BLEND_OP_ADD;
            localCb[0].alphaBlendOp = VK_BLEND_OP_ADD;
            localCb[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            localCb[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            switch (blendMode) {
            case BlendMode::AlphaBlend:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            case BlendMode::Additive:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                break;
            case BlendMode::AdditiveOneOne:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                break;
            case BlendMode::AdditiveSrcColor:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                break;
            case BlendMode::ScreenGlass:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
                break;
            case BlendMode::SrcColorInvSrcAlpha:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            case BlendMode::Multiply:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
                break;
            case BlendMode::InvMultiply:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
                break;
            default:
                localCb[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                localCb[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            }
            // Translucent objects do not overwrite View-Space Normals behind them (RE-008 Section 3.1)
            localCb[1].colorWriteMask = 0;
            localCb[1].blendEnable = VK_FALSE;
        }

        VkPipelineColorBlendStateCreateInfo localCbState{};
        localCbState.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        localCbState.attachmentCount = 2;
        localCbState.pAttachments = localCb;

        VkGraphicsPipelineCreateInfo gpInfo{};
        gpInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpInfo.stageCount = 2;
        gpInfo.pStages = stages;
        gpInfo.pVertexInputState = &viState;
        gpInfo.pInputAssemblyState = &iaState;
        gpInfo.pViewportState = &vpState;
        gpInfo.pRasterizationState = &rsState;
        gpInfo.pMultisampleState = &msState;
        gpInfo.pDepthStencilState = &dsState;
        gpInfo.pColorBlendState = &localCbState;
        gpInfo.pDynamicState = &dynState;
        gpInfo.layout = pipelineLayout_;
        gpInfo.renderPass = offscreenRenderPass_;
        gpInfo.subpass = 0;

        const VkResult r = vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &gpInfo, nullptr, &outPipe);
        if (r != VK_SUCCESS) {
            outError = "vkCreateGraphicsPipelines failed (VkResult=" + std::to_string(r) + ")";
            return false;
        }
        return true;
    };

    // Reversed-Z depth compare (near -> 1.0, far -> 0.0): D3DCMP_LESSEQUAL maps to VK_COMPARE_OP_GREATER_OR_EQUAL
    // SRC: ChromeEngine2.c:294691 (DepthFunc lequal), 285050-285085 (FUN_10217240), QA-045
    bool ok =
        makePipeline(VK_CULL_MODE_BACK_BIT, VK_TRUE, VK_TRUE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Opaque, pipelineCullCw_) &&
        makePipeline(VK_CULL_MODE_FRONT_BIT, VK_TRUE, VK_TRUE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Opaque, pipelineCullCcw_) &&
        makePipeline(VK_CULL_MODE_NONE, VK_TRUE, VK_TRUE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Opaque, pipelineCullNone_) &&
        makePipeline(VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, BlendMode::Opaque, pipelineSky_);

    const VkCullModeFlags cullFlags[3] = {VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT};
    for (int i = 0; i < 3 && ok; ++i) {
        ok = ok &&
             // SRC: ChromeEngine2.c:322245 (FUN_10244b60: D3DRS_ZWRITEENABLE independent of BlendMode)
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Opaque, pipelineOpaqueNoZWrite_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::AlphaBlend, pipelineAlphaBlend_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Additive, pipelineAdditive_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::AdditiveOneOne, pipelineAdditiveOneOne_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::AdditiveSrcColor, pipelineAdditiveSrcColor_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::ScreenGlass, pipelineScreenGlass_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::SrcColorInvSrcAlpha, pipelineSrcColorInvSrcAlpha_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::Multiply, pipelineMultiply_[i]) &&
             makePipeline(cullFlags[i], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL, BlendMode::InvMultiply, pipelineInvMultiply_[i]);
    }
    // RE-039A #2: Translucent with DepthFunc("lequal", 1) (depthWrite=TRUE) and Decal with Reversed-Z depthBias (+2.0, +1.0)
    // SRC: ChromeEngine2.c:294312 (DepthBias), 322245-322255 (FUN_10244b60 ZWRITEENABLE / D3DRS_ZBIAS 0x2f)
    for (size_t bmIdx = 0; bmIdx < kBlendModeCount && ok; ++bmIdx) {
        const auto bm = static_cast<BlendMode>(bmIdx);
        for (int ci = 0; ci < 3 && ok; ++ci) {
            ok = ok && makePipeline(cullFlags[ci], VK_TRUE, VK_FALSE, VK_COMPARE_OP_GREATER_OR_EQUAL,
                                    bm, pipelineDecal_[bmIdx][ci], VK_TRUE, 2.0f, 1.0f);
            if (bm != BlendMode::Opaque) {
                ok = ok && makePipeline(cullFlags[ci], VK_TRUE, VK_TRUE, VK_COMPARE_OP_GREATER_OR_EQUAL,
                                        bm, pipelineBlendZWrite_[bmIdx][ci]);
            }
        }
    }
    // RE-031 / RE-039A #8: DepthTestDisable pipelines for all 8 non-opaque BlendMode variants
    // SRC: ChromeEngine2.c:173517-173680 (CFXManager::FlushQuads: DepthTestDisable),
    //      Data/materials/Movies/Systems.mat:18-20 (DepthFunc("always",0) + BlendFunc("one","one"))
    for (size_t bmIdx = 1; bmIdx < kBlendModeCount && ok; ++bmIdx) {
        ok = ok && makePipeline(VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS,
                                static_cast<BlendMode>(bmIdx), pipelineNoDepthBlend_[bmIdx]);
    }

    vk.vkDestroyShaderModule(device_, fragMod, nullptr);
    vk.vkDestroyShaderModule(device_, vertMod, nullptr);

    // Etap 11.2: Split shadow pipelines into fast FS-free depth-only opaque pipeline + alpha-test pipeline
    // SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/10238280 CShadowMapMgr),
    //      Original/Data/Materials/Templates/_DrzewoKorona.mtt:15,30, docs/re/E11-02-shadow-pipeline-optimization.md §3.2
    if (ok) {
        VkShaderModule shDepthVertMod = nullptr;
        VkShaderModule shVertMod = nullptr;
        VkShaderModule shFragMod = nullptr;
        VkShaderModuleCreateInfo shSmInfo{};
        shSmInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        shSmInfo.codeSize = sizeof(shaders::kShadowDepthVertSpv);
        shSmInfo.pCode = shaders::kShadowDepthVertSpv;
        if (vk.vkCreateShaderModule(device_, &shSmInfo, nullptr, &shDepthVertMod) != VK_SUCCESS) {
            outError = "vkCreateShaderModule (shadow_depth.vert) failed";
            return false;
        }
        shSmInfo.codeSize = sizeof(shaders::kShadowVertSpv);
        shSmInfo.pCode = shaders::kShadowVertSpv;
        if (vk.vkCreateShaderModule(device_, &shSmInfo, nullptr, &shVertMod) != VK_SUCCESS) {
            vk.vkDestroyShaderModule(device_, shDepthVertMod, nullptr);
            outError = "vkCreateShaderModule (shadow.vert) failed";
            return false;
        }
        shSmInfo.codeSize = sizeof(shaders::kShadowFragSpv);
        shSmInfo.pCode = shaders::kShadowFragSpv;
        if (vk.vkCreateShaderModule(device_, &shSmInfo, nullptr, &shFragMod) != VK_SUCCESS) {
            vk.vkDestroyShaderModule(device_, shVertMod, nullptr);
            vk.vkDestroyShaderModule(device_, shDepthVertMod, nullptr);
            outError = "vkCreateShaderModule (shadow.frag) failed";
            return false;
        }

        VkPipelineRasterizationStateCreateInfo shRsState{};
        shRsState.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        shRsState.polygonMode = VK_POLYGON_MODE_FILL;
        shRsState.cullMode = VK_CULL_MODE_NONE;
        shRsState.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        shRsState.depthBiasEnable = VK_TRUE;
        shRsState.depthBiasConstantFactor = 1.5f;
        shRsState.depthBiasSlopeFactor = 2.0f;
        shRsState.lineWidth = 1.0f;

        VkPipelineDepthStencilStateCreateInfo shDsState{};
        shDsState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        shDsState.depthTestEnable = VK_TRUE;
        shDsState.depthWriteEnable = VK_TRUE;
        shDsState.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

        VkPipelineColorBlendStateCreateInfo shCbState{};
        shCbState.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        shCbState.attachmentCount = 0;

        // 1. Opaque depth-only pipeline (stageCount=1, position-only vertex attr, no FS, Hi-Z double-rate)
        VkPipelineShaderStageCreateInfo shOpaqueStage{};
        shOpaqueStage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        shOpaqueStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
        shOpaqueStage.module = shDepthVertMod;
        shOpaqueStage.pName = "main";

        VkVertexInputAttributeDescription shOpaqueAttr = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex3D, pos)};
        VkPipelineVertexInputStateCreateInfo shOpaqueViState{};
        shOpaqueViState.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        shOpaqueViState.vertexBindingDescriptionCount = 1;
        shOpaqueViState.pVertexBindingDescriptions = &vBinding;
        shOpaqueViState.vertexAttributeDescriptionCount = 1;
        shOpaqueViState.pVertexAttributeDescriptions = &shOpaqueAttr;

        VkGraphicsPipelineCreateInfo shOpaqueGpInfo{};
        shOpaqueGpInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        shOpaqueGpInfo.stageCount = 1;
        shOpaqueGpInfo.pStages = &shOpaqueStage;
        shOpaqueGpInfo.pVertexInputState = &shOpaqueViState;
        shOpaqueGpInfo.pInputAssemblyState = &iaState;
        shOpaqueGpInfo.pViewportState = &vpState;
        shOpaqueGpInfo.pRasterizationState = &shRsState;
        shOpaqueGpInfo.pMultisampleState = &msState;
        shOpaqueGpInfo.pDepthStencilState = &shDsState;
        shOpaqueGpInfo.pColorBlendState = &shCbState;
        shOpaqueGpInfo.pDynamicState = &dynState;
        shOpaqueGpInfo.layout = pipelineLayout_;
        shOpaqueGpInfo.renderPass = shadowRenderPass_;
        shOpaqueGpInfo.subpass = 0;

        const VkResult rOp =
            vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &shOpaqueGpInfo, nullptr, &shadowOpaquePipeline_);

        // 2. Alpha-test pipeline (stageCount=2, pos + uv0, alpha-test discard FS for trees/fences)
        VkPipelineShaderStageCreateInfo shStages[2]{};
        shStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        shStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        shStages[0].module = shVertMod;
        shStages[0].pName = "main";
        shStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        shStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        shStages[1].module = shFragMod;
        shStages[1].pName = "main";

        VkVertexInputAttributeDescription shAttrs[2]{};
        shAttrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex3D, pos)};
        shAttrs[1] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex3D, uv0)};
        VkPipelineVertexInputStateCreateInfo shViState{};
        shViState.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        shViState.vertexBindingDescriptionCount = 1;
        shViState.pVertexBindingDescriptions = &vBinding;
        shViState.vertexAttributeDescriptionCount = 2;
        shViState.pVertexAttributeDescriptions = shAttrs;

        VkGraphicsPipelineCreateInfo shGpInfo = shOpaqueGpInfo;
        shGpInfo.stageCount = 2;
        shGpInfo.pStages = shStages;
        shGpInfo.pVertexInputState = &shViState;

        const VkResult rAt = (rOp == VK_SUCCESS)
                                 ? vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &shGpInfo, nullptr, &shadowAlphaTestPipeline_)
                                 : rOp;
        vk.vkDestroyShaderModule(device_, shFragMod, nullptr);
        vk.vkDestroyShaderModule(device_, shVertMod, nullptr);
        vk.vkDestroyShaderModule(device_, shDepthVertMod, nullptr);
        if (rOp != VK_SUCCESS) {
            outError = "vkCreateGraphicsPipelines (shadow opaque) failed (VkResult=" + std::to_string(rOp) + ")";
            return false;
        }
        if (rAt != VK_SUCCESS) {
            outError = "vkCreateGraphicsPipelines (shadow alpha-test) failed (VkResult=" + std::to_string(rAt) + ")";
            return false;
        }
    }
    return ok;
}

bool RuntimeVulkanRenderer::UploadTextureRgba8(uint32_t width,
                                               uint32_t height,
                                               const uint8_t* rgbaPixels,
                                               bool repeatWrap,
                                               uint32_t& outHandle,
                                               std::string& outError) {
    if (width == 0 || height == 0 || !rgbaPixels) {
        outError = "Invalid texture upload parameters";
        return false;
    }

    const auto& vk = loader_.Fn();
    const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4u;

    GpuBuffer staging{};
    if (!CreateBuffer(byteSize,
                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging,
                      outError)) {
        return false;
    }

    void* mapped = nullptr;
    vk.vkMapMemory(device_, staging.memory, 0, byteSize, 0, &mapped);
    std::memcpy(mapped, rgbaPixels, static_cast<size_t>(byteSize));
    vk.vkUnmapMemory(device_, staging.memory);

    // Full mipmap chain: floor(log2(max(w, h))) + 1 when RGBA8 supports linear blit (RE-039C)
    // SRC: ChromeEngine2.c:321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture),
    //      docs/re/RE-039-dx8-vs-vulkan-render-loop.md §4 (Paczka 3: RE-039C)
    uint32_t mipLevels = 1u;
    if (rgba8SupportsLinearBlit_ && (width > 1u || height > 1u)) {
        uint32_t maxDim = std::max(width, height);
        while (maxDim > 1u) {
            maxDim >>= 1u;
            ++mipLevels;
        }
    }

    const VkImageUsageFlags texUsage =
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        (mipLevels > 1u ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);

    GpuTexture tex{};
    tex.repeat_wrap = repeatWrap;
    if (!CreateImage2D(width, height, VK_FORMAT_R8G8B8A8_UNORM,
                       texUsage,
                       VK_IMAGE_ASPECT_COLOR_BIT, tex.image, outError, mipLevels)) {
        DestroyBuffer(staging);
        return false;
    }

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        TransitionImageLayout(cmd, tex.image.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, VK_ACCESS_TRANSFER_WRITE_BIT,
                              0u, mipLevels);

        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {width, height, 1};
        vk.vkCmdCopyBufferToImage(cmd, staging.buffer, tex.image.image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        RecordGenerateMipmaps(cmd, tex.image.image, width, height, mipLevels);
    }, outError);

    DestroyBuffer(staging);
    if (!ok) {
        DestroyImage(tex.image);
        return false;
    }

    outHandle = static_cast<uint32_t>(textures_.size());
    textures_.push_back(tex);
    return true;
}

bool RuntimeVulkanRenderer::UpdateTextureRgba8(uint32_t texHandle,
                                               uint32_t width,
                                               uint32_t height,
                                               const uint8_t* rgbaPixels,
                                               std::string& outError) {
    if (texHandle == 0 || texHandle >= textures_.size() || !rgbaPixels || width == 0 || height == 0) {
        outError = "Invalid UpdateTextureRgba8 arguments";
        return false;
    }
    GpuTexture& tex = textures_[texHandle];
    if (tex.image.image == nullptr || tex.image.width != width || tex.image.height != height) {
        outError = "Target texture missing or dimensions mismatch in UpdateTextureRgba8";
        return false;
    }

    const auto& vk = loader_.Fn();
    const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4u;

    GpuBuffer staging{};
    if (!CreateBuffer(byteSize,
                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging,
                      outError)) {
        return false;
    }

    void* mapped = nullptr;
    vk.vkMapMemory(device_, staging.memory, 0, byteSize, 0, &mapped);
    std::memcpy(mapped, rgbaPixels, static_cast<size_t>(byteSize));
    vk.vkUnmapMemory(device_, staging.memory);

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        TransitionImageLayout(cmd, tex.image.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              0u, tex.image.mipLevels);

        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {width, height, 1};
        vk.vkCmdCopyBufferToImage(cmd, staging.buffer, tex.image.image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        RecordGenerateMipmaps(cmd, tex.image.image, width, height, tex.image.mipLevels);
    }, outError);

    DestroyBuffer(staging);
    if (ok) {
        // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §4.3 (alpha-test textures may have changed)
        InvalidateLocalShadowCache();
    }
    return ok;
}

bool RuntimeVulkanRenderer::UploadMesh(const std::vector<GpuVertex3D>& vertices,
                                       const std::vector<uint32_t>& indices,
                                       uint32_t& outHandle,
                                       std::string& outError) {
    if (vertices.empty() || indices.empty()) {
        outError = "Cannot upload empty mesh";
        return false;
    }

    const auto& vk = loader_.Fn();
    const VkDeviceSize vbSize = vertices.size() * sizeof(GpuVertex3D);
    const VkDeviceSize ibSize = indices.size() * sizeof(uint32_t);

    GpuBuffer vbStage{}, ibStage{};
    if (!CreateBuffer(vbSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, vbStage, outError) ||
        !CreateBuffer(ibSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ibStage, outError)) {
        DestroyBuffer(vbStage);
        DestroyBuffer(ibStage);
        return false;
    }

    void* mapped = nullptr;
    vk.vkMapMemory(device_, vbStage.memory, 0, vbSize, 0, &mapped);
    std::memcpy(mapped, vertices.data(), static_cast<size_t>(vbSize));
    vk.vkUnmapMemory(device_, vbStage.memory);

    vk.vkMapMemory(device_, ibStage.memory, 0, ibSize, 0, &mapped);
    std::memcpy(mapped, indices.data(), static_cast<size_t>(ibSize));
    vk.vkUnmapMemory(device_, ibStage.memory);

    GpuMesh mesh{};
    mesh.vertex_count = static_cast<uint32_t>(vertices.size());
    mesh.index_count = static_cast<uint32_t>(indices.size());
    mesh.vertex_revision = nextMeshRevision_++;
    mesh.has_aabb = ComputeVerticesAabb(vertices, mesh.aabb_min, mesh.aabb_max);

    if (!CreateBuffer(vbSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mesh.vertex_buffer, outError) ||
        !CreateBuffer(ibSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mesh.index_buffer, outError)) {
        DestroyBuffer(mesh.vertex_buffer);
        DestroyBuffer(mesh.index_buffer);
        DestroyBuffer(vbStage);
        DestroyBuffer(ibStage);
        return false;
    }

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        VkBufferCopy c1{0, 0, vbSize};
        vk.vkCmdCopyBuffer(cmd, vbStage.buffer, mesh.vertex_buffer.buffer, 1, &c1);
        VkBufferCopy c2{0, 0, ibSize};
        vk.vkCmdCopyBuffer(cmd, ibStage.buffer, mesh.index_buffer.buffer, 1, &c2);
    }, outError);

    DestroyBuffer(vbStage);
    DestroyBuffer(ibStage);
    if (!ok) {
        DestroyBuffer(mesh.vertex_buffer);
        DestroyBuffer(mesh.index_buffer);
        return false;
    }

    outHandle = static_cast<uint32_t>(meshes_.size());
    meshes_.push_back(mesh);
    return true;
}

bool RuntimeVulkanRenderer::UploadDynamicMesh(const std::vector<GpuVertex3D>& vertices,
                                              const std::vector<uint32_t>& indices,
                                              uint32_t& outHandle,
                                              std::string& outError) {
    if (vertices.empty() || indices.empty()) {
        outError = "Cannot upload empty dynamic mesh";
        return false;
    }

    const auto& vk = loader_.Fn();
    const VkDeviceSize vbSize = vertices.size() * sizeof(GpuVertex3D);
    const VkDeviceSize ibSize = indices.size() * sizeof(uint32_t);

    GpuBuffer ibStage{};
    if (!CreateBuffer(ibSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ibStage, outError)) {
        return false;
    }

    void* mapped = nullptr;
    vk.vkMapMemory(device_, ibStage.memory, 0, ibSize, 0, &mapped);
    std::memcpy(mapped, indices.data(), static_cast<size_t>(ibSize));
    vk.vkUnmapMemory(device_, ibStage.memory);

    GpuMesh mesh{};
    mesh.vertex_count = static_cast<uint32_t>(vertices.size());
    mesh.index_count = static_cast<uint32_t>(indices.size());
    mesh.is_dynamic = true;
    mesh.vertex_revision = nextMeshRevision_++;
    mesh.active_vb_slot = 0u;
    mesh.last_update_frame_id = UINT64_MAX;
    mesh.has_aabb = ComputeVerticesAabb(vertices, mesh.aabb_min, mesh.aabb_max);

    auto cleanupDynamicMesh = [&]() {
        for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
            if (mesh.dynamic_vb_mapped[f] != nullptr && mesh.dynamic_vertex_buffers[f].memory != nullptr) {
                vk.vkUnmapMemory(device_, mesh.dynamic_vertex_buffers[f].memory);
                mesh.dynamic_vb_mapped[f] = nullptr;
            }
            DestroyBuffer(mesh.dynamic_vertex_buffers[f]);
        }
        DestroyBuffer(mesh.index_buffer);
    };

    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        if (!CreateBuffer(vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          mesh.dynamic_vertex_buffers[f], outError)) {
            cleanupDynamicMesh();
            DestroyBuffer(ibStage);
            return false;
        }
        if (vk.vkMapMemory(device_, mesh.dynamic_vertex_buffers[f].memory, 0, vbSize, 0, &mesh.dynamic_vb_mapped[f]) != VK_SUCCESS) {
            outError = "vkMapMemory (dynamic mesh VB) failed";
            cleanupDynamicMesh();
            DestroyBuffer(ibStage);
            return false;
        }
        std::memcpy(mesh.dynamic_vb_mapped[f], vertices.data(), static_cast<size_t>(vbSize));
    }

    if (!CreateBuffer(ibSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mesh.index_buffer, outError)) {
        cleanupDynamicMesh();
        DestroyBuffer(ibStage);
        return false;
    }

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        VkBufferCopy c2{0, 0, ibSize};
        vk.vkCmdCopyBuffer(cmd, ibStage.buffer, mesh.index_buffer.buffer, 1, &c2);
    }, outError);

    DestroyBuffer(ibStage);
    if (!ok) {
        cleanupDynamicMesh();
        return false;
    }

    outHandle = static_cast<uint32_t>(meshes_.size());
    meshes_.push_back(mesh);
    ++framePerf_.meshUploads;
    return true;
}

bool RuntimeVulkanRenderer::UpdateMeshVertices(uint32_t meshHandle,
                                               const std::vector<GpuVertex3D>& vertices,
                                               bool computeAabb) {
    if (!device_ || meshHandle >= meshes_.size()) return false;
    auto& mesh = meshes_[meshHandle];
    // Allow partial prefix updates (1..mesh.vertex_count) for pre-allocated dynamic FX quad buffers
    // (1000-quad capacity filled with active quad count each frame).
    // SRC: ChromeEngine2.c:172750-172759 (CFXManager::Create), 173517-173680 (FUN_10168ab0 FlushQuads)
    if (!mesh.is_dynamic || vertices.empty() || vertices.size() > mesh.vertex_count) return false;

    // Etap 11.1: Wait for the N-2 frame slot before writing dynamic vertices so the previous in-flight
    // frame (N-1) continues reading the other slot undisturbed with zero CPU/GPU race.
    EnsureCurrentFrameSlotIdle();
    if (mesh.last_update_frame_id != frameCounter_) {
        mesh.active_vb_slot = 1u - mesh.active_vb_slot;
        mesh.last_update_frame_id = frameCounter_;
    }

    void* mapped = mesh.dynamic_vb_mapped[mesh.active_vb_slot];
    if (mapped == nullptr) return false;

    const VkDeviceSize vbSize = vertices.size() * sizeof(GpuVertex3D);
    std::memcpy(mapped, vertices.data(), static_cast<size_t>(vbSize));
    if (computeAabb) {
        mesh.has_aabb = ComputeVerticesAabb(vertices, mesh.aabb_min, mesh.aabb_max);
    } else {
        mesh.has_aabb = false;
    }
    // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §3.3 (invalidate local shadow cache for skinned/ragdoll meshes)
    mesh.vertex_revision = nextMeshRevision_++;
    ++framePerf_.vbUpdates;
    framePerf_.vbUpdateBytes += static_cast<uint64_t>(vbSize);
    return true;
}

bool RuntimeVulkanRenderer::BeginDynamicMeshVertexWrite(uint32_t meshHandle,
                                                        GpuVertex3D*& outMappedVerts,
                                                        uint32_t& outVertexCapacity) {
    // Zero-copy direct mapped VB access for single-pass CPU skinning (E11-03B)
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3 & §5.3
    outMappedVerts = nullptr;
    outVertexCapacity = 0u;
    if (!device_ || meshHandle >= meshes_.size()) return false;
    auto& mesh = meshes_[meshHandle];
    if (!mesh.is_dynamic || mesh.vertex_count == 0u) return false;

    EnsureCurrentFrameSlotIdle();
    if (mesh.last_update_frame_id != frameCounter_) {
        mesh.active_vb_slot = 1u - mesh.active_vb_slot;
        mesh.last_update_frame_id = frameCounter_;
    }

    void* mapped = mesh.dynamic_vb_mapped[mesh.active_vb_slot];
    if (mapped == nullptr) return false;

    outMappedVerts = static_cast<GpuVertex3D*>(mapped);
    outVertexCapacity = mesh.vertex_count;
    return true;
}

void RuntimeVulkanRenderer::EndDynamicMeshVertexWrite(uint32_t meshHandle,
                                                      size_t writtenVertexCount,
                                                      bool hasAabb,
                                                      const float aabbMin[3],
                                                      const float aabbMax[3]) {
    // Finalizes zero-copy dynamic VB write: updates cached AABB, vertex_revision & perf telemetry.
    // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §3.3, docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.3
    if (!device_ || meshHandle >= meshes_.size()) return;
    auto& mesh = meshes_[meshHandle];
    if (!mesh.is_dynamic) return;
    mesh.has_aabb = hasAabb;
    if (hasAabb && aabbMin != nullptr && aabbMax != nullptr) {
        mesh.aabb_min[0] = aabbMin[0];
        mesh.aabb_min[1] = aabbMin[1];
        mesh.aabb_min[2] = aabbMin[2];
        mesh.aabb_max[0] = aabbMax[0];
        mesh.aabb_max[1] = aabbMax[1];
        mesh.aabb_max[2] = aabbMax[2];
    }
    mesh.vertex_revision = nextMeshRevision_++;
    ++framePerf_.vbUpdates;
    framePerf_.vbUpdateBytes += static_cast<uint64_t>(writtenVertexCount) * sizeof(GpuVertex3D);
}

bool RuntimeVulkanRenderer::CreateMaterialBinding(uint32_t albedoTex,
                                                  uint32_t detailTex,
                                                  uint32_t lightmapTex,
                                                  uint32_t& outBindingHandle,
                                                  std::string& outError) {
    if (albedoTex >= textures_.size() || detailTex >= textures_.size() || lightmapTex >= textures_.size()) {
        outError = "Invalid texture handle passed to CreateMaterialBinding";
        return false;
    }
    const auto& vk = loader_.Fn();

    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = descriptorPool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &materialSetLayout_;

    VkDescriptorSet set = nullptr;
    if (vk.vkAllocateDescriptorSets(device_, &alloc, &set) != VK_SUCCESS) {
        outError = "vkAllocateDescriptorSets (material) failed";
        return false;
    }

    const uint32_t handles[3] = {albedoTex, detailTex, lightmapTex};
    VkDescriptorImageInfo imgInfos[3]{};
    VkWriteDescriptorSet writes[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        const auto& t = textures_[handles[i]];
        imgInfos[i].sampler = t.repeat_wrap ? samplerRepeat_ : samplerClamp_;
        imgInfos[i].imageView = t.image.view;
        imgInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &imgInfos[i];
    }
    vk.vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);

    outBindingHandle = static_cast<uint32_t>(materialSets_.size());
    materialSets_.push_back(set);
    return true;
}

namespace {

// Builds a Vulkan RH_ZO (Y-flipped, depth [0..1]) 90-degree perspective view-projection matrix
// matching CLight's unit frustum (left/right/bottom/top = +-near => tan(45 deg) = 1.0).
// SRC: ChromeEngine2.c:320726-320890 (FUN_10242670 / FUN_10242820 / FUN_102428f0 CLight frustum),
//      ChromeEngine2.c:272767-272826 (FUN_10203290 RH camera basis)
void BuildLocalShadowPerspectiveVP(const float eye[3],
                                   const float dir[3],
                                   const float upHint[3],
                                   float nearP,
                                   float farP,
                                   float outVP[16]) {
    const float dLen = std::max(1e-6f, std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]));
    const float fx = dir[0] / dLen;
    const float fy = dir[1] / dLen;
    const float fz = dir[2] / dLen;

    // RH camera basis: R = normalize(F x upHint), U = R x F, view -Z = F => +Z_view = -F
    float rx = fy * upHint[2] - fz * upHint[1];
    float ry = fz * upHint[0] - fx * upHint[2];
    float rz = fx * upHint[1] - fy * upHint[0];
    const float rLen = std::max(1e-6f, std::sqrt(rx * rx + ry * ry + rz * rz));
    rx /= rLen; ry /= rLen; rz /= rLen;

    const float ux = ry * fz - rz * fy;
    const float uy = rz * fx - rx * fz;
    const float uz = rx * fy - ry * fx;

    const float tx = -(rx * eye[0] + ry * eye[1] + rz * eye[2]);
    const float ty = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    const float tz =  (fx * eye[0] + fy * eye[1] + fz * eye[2]);

    // P: fov=90 deg (cot=1), aspect=1, Vulkan Y-flip (P[1][1]=-1), Z in [0..1]:
    // P[2][2] = -far/(far-near), P[2][3] = -1, P[3][2] = -near*far/(far-near)
    const float invRange = 1.0f / std::max(1e-3f, farP - nearP);
    const float p22 = -farP * invRange;
    const float p32 = -(nearP * farP) * invRange;

    outVP[0]  =  rx;
    outVP[1]  = -ux;
    outVP[2]  =  p22 * (-fx);
    outVP[3]  =  fx;

    outVP[4]  =  ry;
    outVP[5]  = -uy;
    outVP[6]  =  p22 * (-fy);
    outVP[7]  =  fy;

    outVP[8]  =  rz;
    outVP[9]  = -uz;
    outVP[10] =  p22 * (-fz);
    outVP[11] =  fz;

    outVP[12] =  tx;
    outVP[13] = -ty;
    outVP[14] =  p22 * tz + p32;
    outVP[15] = -tz;
}

struct alignas(16) ShadowDepthPushConstants {
    float model[16];
    float material_params[4];
};
static_assert(sizeof(ShadowDepthPushConstants) == 80);

inline uint64_t SplitMix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

inline uint64_t HashMix(uint64_t acc, uint64_t v) {
    return SplitMix64(acc ^ SplitMix64(v));
}

inline uint64_t QuantizeFloatToU64(float v, double scale) {
    if (!std::isfinite(v)) return 0x7FF8000000000000ull;
    const double scaled = static_cast<double>(v) * scale;
    const int64_t q = static_cast<int64_t>(std::llround(scaled));
    return static_cast<uint64_t>(q);
}

bool TestWorldAabbIntersectsSphere(const float center[3],
                                  const float halfExtents[3],
                                  const float spherePos[3],
                                  float radius) {
    float distSq = 0.0f;
    for (int a = 0; a < 3; ++a) {
        const float d = std::fabs(spherePos[a] - center[a]) - halfExtents[a];
        if (d > 0.0f) {
            distSq += d * d;
        }
    }
    return distSq <= radius * radius;
}

} // namespace

void RuntimeVulkanRenderer::InvalidateLocalShadowCache() {
    // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §4.3
    for (uint32_t s = 0; s < kMaxLocalShadowLights; ++s) {
        localShadowCache_[s] = LocalShadowCacheSlot{};
    }
}

void RuntimeVulkanRenderer::PrepareDynamicShadowUniforms(GpuSceneUniforms& ubo,
                                                         float outCascadeTexelWorld[kSunShadowCascadeCount],
                                                         std::vector<LocalShadowSlotInfo>& outLocalSlots) {
    outLocalSlots.clear();
    for (uint32_t c = 0; c < kSunShadowCascadeCount; ++c) {
        outCascadeTexelWorld[c] = 0.0f;
    }

    // 1. Directional Sun 4-Cascade CSM (texel-snapped minimal bounding spheres)
    // Choose a tilted sun direction pointing UP toward the sun in the sky.
    // Prefer level skySunDir, then active Directional light, else a dramatic default angle (~51 deg).
    // SRC: ChromeEngine2.c:272767-272826 (FUN_10203290 RH camera basis), 311579-311640 (FUN_10238020 CShadowMap)
    float sx = 0.45f, sy = 0.78f, sz = 0.42f;
    auto tryUseDir = [&](float dx, float dy, float dz) -> bool {
        const float len2 = dx * dx + dy * dy + dz * dz;
        if (!std::isfinite(len2) || len2 < 1e-6f) return false;
        const float invL = 1.0f / std::sqrt(len2);
        dx *= invL; dy *= invL; dz *= invL;
        if (dy < 0.0f) { dx = -dx; dy = -dy; dz = -dz; }
        // Avoid straight-vertical sun (0, 1, 0) where cast shadows collapse directly underneath objects
        if (dy > 0.992f || dy < 0.12f) return false;
        sx = dx; sy = dy; sz = dz;
        return true;
    };

    const uint32_t lightCount = std::min<uint32_t>(
        static_cast<uint32_t>(std::max(0.0f, ubo.dyn_light_meta[0])), kMaxSceneDynamicLights);
    if (!tryUseDir(ubo.sun_dir[0], ubo.sun_dir[1], ubo.sun_dir[2])) {
        for (uint32_t i = 0; i < lightCount; ++i) {
            if (ubo.dyn_light_color_type[i][3] < 0.5f) {
                if (tryUseDir(-ubo.dyn_light_pos_range[i][0],
                              -ubo.dyn_light_pos_range[i][1],
                              -ubo.dyn_light_pos_range[i][2])) {
                    break;
                }
            }
        }
    }
    const float sLen = std::sqrt(sx * sx + sy * sy + sz * sz);
    sx /= sLen; sy /= sLen; sz /= sLen;

    // Keep sun_dir synchronized with the shadow direction so N.L shading matches cast shadows
    ubo.sun_dir[0] = sx;
    ubo.sun_dir[1] = sy;
    ubo.sun_dir[2] = sz;

    // Build orthonormal sun light basis (right, up, sunDir)
    const float upRef[3] = {
        0.0f,
        (std::fabs(sy) > 0.98f) ? 0.0f : 1.0f,
        (std::fabs(sy) > 0.98f) ? 1.0f : 0.0f
    };
    float rx = upRef[1] * sz - upRef[2] * sy;
    float ry = upRef[2] * sx - upRef[0] * sz;
    float rz = upRef[0] * sy - upRef[1] * sx;
    const float rLen = std::max(1e-6f, std::sqrt(rx * rx + ry * ry + rz * rz));
    rx /= rLen; ry /= rLen; rz /= rLen;

    const float ux = sy * rz - sz * ry;
    const float uy = sz * rx - sx * rz;
    const float uz = sx * ry - sy * rx;

    const float fwdX = -ubo.view[2];
    const float fwdY = -ubo.view[6];
    const float fwdZ = -ubo.view[10];
    const float tanHalfX = std::clamp((std::fabs(ubo.proj[0]) > 1e-3f) ? (1.0f / std::fabs(ubo.proj[0])) : 1.0f, 0.25f, 2.5f);
    const float tanHalfY = std::clamp((std::fabs(ubo.proj[5]) > 1e-3f) ? (1.0f / std::fabs(ubo.proj[5])) : 0.75f, 0.25f, 2.5f);
    const float kDiagSq = tanHalfX * tanHalfX + tanHalfY * tanHalfY;
    const float kDiag = std::sqrt(kDiagSq);

    const float clipFar = (ubo.clip_params[1] > 100.0f) ? ubo.clip_params[1] : 36000.0f;
    const float maxShadowDist = std::clamp(clipFar, 1200.0f, 36000.0f);
    constexpr float kSplitFracs[kSunShadowCascadeCount] = {0.065f, 0.195f, 0.470f, 1.000f};

    for (uint32_t c = 0; c < kSunShadowCascadeCount; ++c) {
        const float zNear = (c == 0u) ? 0.0f : (maxShadowDist * kSplitFracs[c - 1u]);
        const float zFar = maxShadowDist * kSplitFracs[c];

        // Exact minimal enclosing sphere of symmetric perspective frustum slice [zNear, zFar]
        // Radius depends only on (zNear, zFar, FOV) -> completely invariant to camera rotation (zero shimmer)
        float zCenter = 0.5f * (zFar + zNear) * (1.0f + kDiagSq);
        float radius = 0.0f;
        if (zCenter > zFar) {
            zCenter = zFar;
            radius = zFar * kDiag;
        } else {
            const float dz = zFar - zCenter;
            radius = std::sqrt(dz * dz + zFar * zFar * kDiagSq);
        }
        radius = std::max(250.0f, radius * 1.06f);

        const float centerX = ubo.camera_pos[0] + fwdX * zCenter;
        const float centerY = ubo.camera_pos[1] + fwdY * zCenter;
        const float centerZ = ubo.camera_pos[2] + fwdZ * zCenter;
        const float zHalf = std::max(25000.0f, radius * 2.5f);
        const float texelWorld = (2.0f * radius) / static_cast<float>(kShadowCascadeTileSize);
        outCascadeTexelWorld[c] = texelWorld;

        // Snap frustum center in sun space to cascade texel grid to prevent edge shimmering
        const float cx = std::floor((centerX * rx + centerY * ry + centerZ * rz) / texelWorld) * texelWorld;
        const float cy = std::floor((centerX * ux + centerY * uy + centerZ * uz) / texelWorld) * texelWorld;
        const float cz = -(centerX * sx + centerY * sy + centerZ * sz);

        const float invR = 1.0f / radius;
        const float inv2Z = 1.0f / (2.0f * zHalf);

        float* m = ubo.shadow_vp[c];
        m[0]  = rx * invR;
        m[1]  = ux * invR;
        m[2]  = -sx * inv2Z;
        m[3]  = 0.0f;

        m[4]  = ry * invR;
        m[5]  = uy * invR;
        m[6]  = -sy * inv2Z;
        m[7]  = 0.0f;

        m[8]  = rz * invR;
        m[9]  = uz * invR;
        m[10] = -sz * inv2Z;
        m[11] = 0.0f;

        m[12] = -cx * invR;
        m[13] = -cy * invR;
        m[14] = 0.5f - cz * inv2Z;
        m[15] = 1.0f;

        ubo.sun_cascade_splits[c] = zFar;
        ubo.sun_cascade_bias[c] = std::clamp(texelWorld * 2.0f, 2.0f, 75.0f);
    }

    ubo.sun_shadow_params[0] = 0.65f; // shadow strength
    ubo.sun_shadow_params[1] = 1.0f / static_cast<float>(kShadowMapSize);
    ubo.sun_shadow_params[2] = ubo.sun_cascade_bias[0];
    ubo.sun_shadow_params[3] = 1.0f;  // shadows enabled

    // 2. Local Omni / Spot Shadow Map Selection with Camera Frustum Culling + Sticky LRU Slot Assignment (Etap 11.2)
    // SRC: ChromeEngine2.c:59291-59375 (ELightType: 1/2=Omni, 3/4/5=Spot), 311675-311775 (FUN_10238280 CShadowMapMgr),
    //      285334 (FUN_10217a30 frustum), 272599-272645 (FUN_10203020/102030f0 AABB cull),
    //      Original/JavaChromeEngine/LightObject.java:48-115, docs/re/E11-02-shadow-pipeline-optimization.md §4.3
    for (uint32_t i = 0; i < kMaxSceneDynamicLights; ++i) {
        ubo.dyn_light_extra[i][1] = 0.0f; // 0 => no local shadow map
        ubo.dyn_light_extra[i][2] = 0.0f;
        ubo.dyn_light_extra[i][3] = 0.0f;
    }
    if (!gfxParams_.enableLocalShadows) {
        return;
    }

    const FrustumPlanes camFrustum = ExtractFrustumPlanesFromViewProj(ubo.view_proj);

    struct LocalShadowCandidate {
        uint32_t lightIndex = 0;
        bool isSpot = false;
        float score = 0.0f;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float dir[3] = {0.0f, 0.0f, -1.0f};
        float nearP = 0.0f;
        float farP = 0.0f;
        float normalBias = 0.0f;
    };
    std::vector<LocalShadowCandidate> candidates;
    candidates.reserve(lightCount);

    for (uint32_t i = 0; i < lightCount; ++i) {
        const float lType = ubo.dyn_light_color_type[i][3];
        if (lType < 0.5f) continue; // Directional light is handled by CSM
        const float range = ubo.dyn_light_pos_range[i][3];
        if (range < 30.0f) continue;
        const float lum = ubo.dyn_light_color_type[i][0] * 0.299f +
                          ubo.dyn_light_color_type[i][1] * 0.587f +
                          ubo.dyn_light_color_type[i][2] * 0.114f;
        if (lum < 0.02f) continue;

        const float pos[3] = {
            ubo.dyn_light_pos_range[i][0],
            ubo.dyn_light_pos_range[i][1],
            ubo.dyn_light_pos_range[i][2],
        };
        const float dx = pos[0] - ubo.camera_pos[0];
        const float dy = pos[1] - ubo.camera_pos[1];
        const float dz = pos[2] - ubo.camera_pos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist > range + 2500.0f) continue;

        // Cull local lights whose bounding sphere AABB lies completely outside the camera frustum
        // SRC: ChromeEngine2.c:285334 (FUN_10217a30), 272599-272645 (FUN_10203020/102030f0)
        const float sphereHalf[3] = {range, range, range};
        if (camFrustum.valid && !TestWorldAabbInFrustum(camFrustum, pos, sphereHalf)) {
            continue;
        }

        const bool isSpot = (lType > 2.5f);
        const float score = (isSpot ? 3.5f : 1.0f) * lum * range / (dist + 150.0f);
        const float nearP = isSpot ? std::clamp(range * 0.015f, 10.0f, 25.0f)
                                   : std::clamp(range * 0.025f, 10.0f, 25.0f);
        const float farP = std::max(range, nearP + 20.0f);
        const float normalBias = std::clamp(range * 0.008f, 2.0f, 8.0f);

        LocalShadowCandidate cand{};
        cand.lightIndex = i;
        cand.isSpot = isSpot;
        cand.score = score;
        cand.pos[0] = pos[0];
        cand.pos[1] = pos[1];
        cand.pos[2] = pos[2];
        cand.nearP = nearP;
        cand.farP = farP;
        cand.normalBias = normalBias;
        if (isSpot) {
            float sxDir = ubo.dyn_light_dir_min[i][0];
            float syDir = ubo.dyn_light_dir_min[i][1];
            float szDir = ubo.dyn_light_dir_min[i][2];
            const float dLen2 = sxDir * sxDir + syDir * syDir + szDir * szDir;
            if (dLen2 < 1e-6f) {
                sxDir = 0.0f; syDir = 0.0f; szDir = -1.0f;
            } else {
                const float invD = 1.0f / std::sqrt(dLen2);
                sxDir *= invD; syDir *= invD; szDir *= invD;
            }
            cand.dir[0] = sxDir;
            cand.dir[1] = syDir;
            cand.dir[2] = szDir;
        }
        candidates.push_back(cand);
    }

    if (candidates.size() > kMaxLocalShadowLights) {
        std::partial_sort(candidates.begin(),
                          candidates.begin() + static_cast<std::ptrdiff_t>(kMaxLocalShadowLights),
                          candidates.end(),
                          [](const LocalShadowCandidate& a, const LocalShadowCandidate& b) {
                              return a.score > b.score;
                          });
        candidates.resize(kMaxLocalShadowLights);
    }

    // Sticky LRU Slot Assignment: keep lights pinned to their cached atlas row when their projection matches
    // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §4.3
    bool slotClaimed[kMaxLocalShadowLights] = {};
    int32_t assignedSlot[kMaxLocalShadowLights] = {-1, -1, -1, -1};
    bool matchedCachedProj[kMaxLocalShadowLights] = {};

    // Phase 1: Match candidates against valid existing cache slots
    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        const auto& cand = candidates[ci];
        for (uint32_t s = 0; s < kMaxLocalShadowLights; ++s) {
            const auto& cs = localShadowCache_[s];
            if (!cs.valid || slotClaimed[s] || cs.is_omni != !cand.isSpot) {
                continue;
            }
            if (std::fabs(cand.pos[0] - cs.pos[0]) >= 0.5f ||
                std::fabs(cand.pos[1] - cs.pos[1]) >= 0.5f ||
                std::fabs(cand.pos[2] - cs.pos[2]) >= 0.5f) {
                continue;
            }
            if (std::fabs(cand.farP - cs.range) >= 0.5f ||
                std::fabs(cand.nearP - cs.near_plane) >= 0.1f) {
                continue;
            }
            if (cand.isSpot) {
                const float dotDir = cand.dir[0] * cs.dir[0] +
                                     cand.dir[1] * cs.dir[1] +
                                     cand.dir[2] * cs.dir[2];
                if (dotDir <= 0.99995f) {
                    continue;
                }
            }
            slotClaimed[s] = true;
            assignedSlot[ci] = static_cast<int32_t>(s);
            matchedCachedProj[ci] = true;
            break;
        }
    }

    // Phase 2: Assign remaining candidates to invalid slots first, then least-recently-used unclaimed slot
    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        if (assignedSlot[ci] >= 0) continue;
        int32_t chosen = -1;
        for (uint32_t s = 0; s < kMaxLocalShadowLights; ++s) {
            if (!slotClaimed[s] && !localShadowCache_[s].valid) {
                chosen = static_cast<int32_t>(s);
                break;
            }
        }
        if (chosen < 0) {
            uint64_t oldestFrame = UINT64_MAX;
            for (uint32_t s = 0; s < kMaxLocalShadowLights; ++s) {
                if (slotClaimed[s]) continue;
                if (chosen < 0 || localShadowCache_[s].last_used_frame < oldestFrame) {
                    oldestFrame = localShadowCache_[s].last_used_frame;
                    chosen = static_cast<int32_t>(s);
                }
            }
        }
        if (chosen >= 0) {
            slotClaimed[chosen] = true;
            assignedSlot[ci] = chosen;
            matchedCachedProj[ci] = false;
        }
    }

    // 6 cube face (dir, upHint) pairs matching scene3d.frag analytical projection (+X,-X,+Y,-Y,+Z,-Z)
    static constexpr float kCubeDirs[6][3] = {
        { 1.0f,  0.0f,  0.0f},
        {-1.0f,  0.0f,  0.0f},
        { 0.0f,  1.0f,  0.0f},
        { 0.0f, -1.0f,  0.0f},
        { 0.0f,  0.0f,  1.0f},
        { 0.0f,  0.0f, -1.0f},
    };
    static constexpr float kCubeUps[6][3] = {
        {0.0f, 1.0f,  0.0f},
        {0.0f, 1.0f,  0.0f},
        {0.0f, 0.0f,  1.0f},
        {0.0f, 0.0f, -1.0f},
        {0.0f, 1.0f,  0.0f},
        {0.0f, 1.0f,  0.0f},
    };

    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        if (assignedSlot[ci] < 0) continue;
        const auto& cand = candidates[ci];
        const uint32_t slotIdx = static_cast<uint32_t>(assignedSlot[ci]);
        const bool isMatched = matchedCachedProj[ci];
        const auto& cs = localShadowCache_[slotIdx];

        // When reusing a cached projection, keep exact cached projection parameters so UBO matrices match stored depth
        const float projPos[3] = {
            isMatched ? cs.pos[0] : cand.pos[0],
            isMatched ? cs.pos[1] : cand.pos[1],
            isMatched ? cs.pos[2] : cand.pos[2],
        };
        const float projDir[3] = {
            isMatched ? cs.dir[0] : cand.dir[0],
            isMatched ? cs.dir[1] : cand.dir[1],
            isMatched ? cs.dir[2] : cand.dir[2],
        };
        const float projNear = isMatched ? cs.near_plane : cand.nearP;
        const float projFar = isMatched ? cs.range : cand.farP;

        ubo.dyn_light_extra[cand.lightIndex][1] = static_cast<float>(slotIdx + 1u); // 1..4 => slot 0..3
        ubo.dyn_light_extra[cand.lightIndex][2] = projNear;
        ubo.dyn_light_extra[cand.lightIndex][3] = cand.normalBias;

        const uint32_t baseMatIdx = kSunShadowCascadeCount + slotIdx * kLocalShadowFacesPerLight;
        if (cand.isSpot) {
            const float upH[3] = {
                0.0f,
                (std::fabs(projDir[1]) > 0.98f) ? 0.0f : 1.0f,
                (std::fabs(projDir[1]) > 0.98f) ? 1.0f : 0.0f,
            };
            BuildLocalShadowPerspectiveVP(projPos, projDir, upH, projNear, projFar, ubo.shadow_vp[baseMatIdx]);
        } else {
            for (uint32_t f = 0; f < kLocalShadowFacesPerLight; ++f) {
                BuildLocalShadowPerspectiveVP(projPos, kCubeDirs[f], kCubeUps[f], projNear, projFar,
                                              ubo.shadow_vp[baseMatIdx + f]);
            }
        }

        LocalShadowSlotInfo info{};
        info.light_index = cand.lightIndex;
        info.slot_index = slotIdx;
        info.is_omni = !cand.isSpot;
        info.matched_cached_projection = isMatched;
        info.pos[0] = projPos[0];
        info.pos[1] = projPos[1];
        info.pos[2] = projPos[2];
        info.dir[0] = projDir[0];
        info.dir[1] = projDir[1];
        info.dir[2] = projDir[2];
        info.range = projFar;
        info.near_plane = projNear;
        outLocalSlots.push_back(info);
    }
}

void RuntimeVulkanRenderer::CollectShadowCasters(const GpuSceneUniforms& uniforms,
                                                 const std::vector<VulkanDrawItem>& drawItems) {
    // Etap 11.2: Collect and sort shadow casters once per frame, split into opaque vs alpha-test lists.
    // SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/10238280 CShadowMapMgr), 323909-324007 (FUN_102486a0 DrawMultiPass),
    //      20468 (EFlags._ALWAYS_ON_TOP), 46314 (FUN_10046250 CTrees), 321139-321155 (FUN_10242f80 anim frame),
    //      Original/Data/Materials/Templates/_DrzewoKorona.mtt:15,30, docs/re/E11-02-shadow-pipeline-optimization.md §4.1
    shadowOpaqueCasters_.clear();
    shadowAlphaTestCasters_.clear();

    for (const auto& item : drawItems) {
        if (item.mesh_handle >= meshes_.size() || item.material_binding >= materialSets_.size()) {
            continue;
        }
        // Multi-pass passes > 0 rasterize identical geometry a second time; pass 0 suffices for depth shadows
        // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass)
        if (item.pass_index > 0u) {
            continue;
        }
        const bool isSky = item.is_sky || (item.sort_bucket == SortBucket::Background);
        // Tree canopies (_DrzewoKorona.mtt / TreeInst.vsh) are unlit + AlphaTest Opaque and must still cast shadows.
        // SRC: Original/Data/Materials/Templates/_DrzewoKorona.mtt:15,30, ChromeEngine2.c:20468,46314
        const bool skipUnlit = item.unlit && !item.is_tree;
        if (isSky || item.follow_camera_translation || item.always_on_top || skipUnlit ||
            item.blend_mode != BlendMode::Opaque) {
            continue;
        }
        const auto& mesh = meshes_[item.mesh_handle];
        const uint32_t idxCount = (item.index_count > 0u) ? item.index_count : mesh.index_count;
        if (idxCount == 0u) {
            continue;
        }

        ShadowCasterEntry entry{};
        entry.item = &item;
        entry.idx_count = idxCount;
        entry.mesh_handle = item.mesh_handle;
        entry.is_terrain = item.is_terrain;

        const float* bMin = item.has_custom_bounds ? item.custom_aabb_min : (mesh.has_aabb ? mesh.aabb_min : nullptr);
        const float* bMax = item.has_custom_bounds ? item.custom_aabb_max : (mesh.has_aabb ? mesh.aabb_max : nullptr);
        if (bMin && bMax) {
            const float lcx = 0.5f * (bMin[0] + bMax[0]);
            const float lcy = 0.5f * (bMin[1] + bMax[1]);
            const float lcz = 0.5f * (bMin[2] + bMax[2]);
            const float lhx = 0.5f * (bMax[0] - bMin[0]);
            const float lhy = 0.5f * (bMax[1] - bMin[1]);
            const float lhz = 0.5f * (bMax[2] - bMin[2]);
            const float* m = item.model;
            entry.wc[0] = m[0] * lcx + m[4] * lcy + m[8]  * lcz + m[12];
            entry.wc[1] = m[1] * lcx + m[5] * lcy + m[9]  * lcz + m[13];
            entry.wc[2] = m[2] * lcx + m[6] * lcy + m[10] * lcz + m[14];
            entry.wh[0] = std::fabs(m[0]) * lhx + std::fabs(m[4]) * lhy + std::fabs(m[8])  * lhz;
            entry.wh[1] = std::fabs(m[1]) * lhx + std::fabs(m[5]) * lhy + std::fabs(m[9])  * lhz;
            entry.wh[2] = std::fabs(m[2]) * lhx + std::fabs(m[6]) * lhy + std::fabs(m[10]) * lhz;
            entry.world_max_extent = 2.0f * std::max({entry.wh[0], entry.wh[1], entry.wh[2]});
            entry.world_radius = std::sqrt(entry.wh[0] * entry.wh[0] +
                                           entry.wh[1] * entry.wh[1] +
                                           entry.wh[2] * entry.wh[2]);
            entry.has_aabb = true;
        }

        if (item.alpha_op == AlphaCompareOp::None) {
            entry.material_binding = item.material_binding;
            shadowOpaqueCasters_.push_back(entry);
        } else {
            uint32_t activeBinding = item.material_binding;
            if (item.anim_frame_count > 1u && item.anim_fps > 0.0f) {
                // SRC: ChromeEngine2.c:321139-321155 (FUN_10242f80 SetTexture)
                const uint32_t frameIdx = static_cast<uint32_t>(
                    std::max(0.0f, uniforms.camera_pos[3] * item.anim_fps)) % item.anim_frame_count;
                if (frameIdx < kMaxMaterialAnimFrames &&
                    item.anim_material_bindings[frameIdx] != 0u &&
                    item.anim_material_bindings[frameIdx] < materialSets_.size()) {
                    activeBinding = item.anim_material_bindings[frameIdx];
                }
            }
            entry.material_binding = activeBinding;
            shadowAlphaTestCasters_.push_back(entry);
        }
    }

    std::sort(shadowOpaqueCasters_.begin(), shadowOpaqueCasters_.end(),
              [](const ShadowCasterEntry& a, const ShadowCasterEntry& b) {
                  if (a.mesh_handle != b.mesh_handle) return a.mesh_handle < b.mesh_handle;
                  return a.item->first_index < b.item->first_index;
              });
    std::sort(shadowAlphaTestCasters_.begin(), shadowAlphaTestCasters_.end(),
              [](const ShadowCasterEntry& a, const ShadowCasterEntry& b) {
                  if (a.material_binding != b.material_binding) return a.material_binding < b.material_binding;
                  if (a.mesh_handle != b.mesh_handle) return a.mesh_handle < b.mesh_handle;
                  return a.item->first_index < b.item->first_index;
              });
}

void RuntimeVulkanRenderer::RecordShadowPass(VkCommandBuffer cmd,
                                             const GpuSceneUniforms& uniforms,
                                             const float cascadeTexelWorld[kSunShadowCascadeCount]) {
    if (shadowRenderPass_ == nullptr || shadowFramebuffer_ == nullptr ||
        shadowOpaquePipeline_ == nullptr || shadowAlphaTestPipeline_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();

    VkClearValue clearDepth{};
    clearDepth.depthStencil.depth = 1.0f;
    clearDepth.depthStencil.stencil = 0;

    VkRenderPassBeginInfo rpBegin{};
    rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpBegin.renderPass = shadowRenderPass_;
    rpBegin.framebuffer = shadowFramebuffer_;
    rpBegin.renderArea.offset = {0, 0};
    rpBegin.renderArea.extent = {kShadowMapSize, kShadowMapSize};
    rpBegin.clearValueCount = 1;
    rpBegin.pClearValues = &clearDepth;

    BeginDebugLabel(cmd, "SunCSMShadowAtlas", 0.95f, 0.75f, 0.15f);
    vk.vkCmdBeginRenderPass(cmd, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

    vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                               0, 1, &sceneDescriptorSets_[currentFrame_], 0, nullptr);

    // Minimum world-space object extent per CSM cascade in cascade texels (0.0 for cascade 0 preserves all near detail).
    // SRC: ChromeEngine2.c:20193-20246 (FUN_1001a8e0 r_dist_cull), 46314 (FUN_10046250 CTrees visFar),
    //      docs/re/E11-02-shadow-pipeline-optimization.md §4.2
    static constexpr float kCascadeMinTexels[kSunShadowCascadeCount] = {0.0f, 2.0f, 3.0f, 4.5f};

    FrustumPlanes cascadeFrustums[kSunShadowCascadeCount]{};
    float minExtents[kSunShadowCascadeCount]{};
    for (uint32_t casc = 0; casc < kSunShadowCascadeCount; ++casc) {
        cascadeFrustums[casc] = ExtractFrustumPlanesFromViewProj(uniforms.shadow_vp[casc]);
        minExtents[casc] = kCascadeMinTexels[casc] * std::max(0.0f, cascadeTexelWorld[casc]);
    }

    auto shouldCullInCascade = [&](const ShadowCasterEntry& c, uint32_t casc) -> bool {
        if (cascadeFrustums[casc].valid && c.has_aabb &&
            !TestWorldAabbInFrustum(cascadeFrustums[casc], c.wc, c.wh)) {
            return true;
        }
        if (!c.is_terrain && c.has_aabb) {
            const float minExtent = minExtents[casc];
            if (minExtent > 0.0f && c.world_max_extent < minExtent) {
                ++framePerf_.shadowCulledSmall;
                return true;
            }
            if (c.item->max_render_distance > 0.0f) {
                const float dx = c.wc[0] - uniforms.camera_pos[0];
                const float dy = c.wc[1] - uniforms.camera_pos[1];
                const float dz = c.wc[2] - uniforms.camera_pos[2];
                // SRC: ChromeEngine2.c:46314 (FUN_10046250 CTrees visFar) + 1500 cm (15 m) shadow-cast margin
                const float maxD = c.item->max_render_distance + c.world_radius + 1500.0f;
                if (dx * dx + dy * dy + dz * dz > maxD * maxD) {
                    ++framePerf_.shadowCulledSmall;
                    return true;
                }
            }
        }
        return false;
    };

    // Pass 1: Opaque depth-only (single pipeline bind across all 4 cascades, no FS, no set 1 texture binds, 80 B PC)
    if (!shadowOpaqueCasters_.empty()) {
        vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowOpaquePipeline_);
        uint32_t currentMeshHandle = UINT32_MAX;

        for (uint32_t casc = 0; casc < kSunShadowCascadeCount; ++casc) {
            const uint32_t tileX = (casc & 1u) * kShadowCascadeTileSize;
            const uint32_t tileY = (casc >> 1u) * kShadowCascadeTileSize;
            VkViewport vp{
                static_cast<float>(tileX), static_cast<float>(tileY),
                static_cast<float>(kShadowCascadeTileSize), static_cast<float>(kShadowCascadeTileSize),
                0.0f, 1.0f
            };
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            VkRect2D sc{{static_cast<int32_t>(tileX), static_cast<int32_t>(tileY)},
                        {kShadowCascadeTileSize, kShadowCascadeTileSize}};
            vk.vkCmdSetScissor(cmd, 0, 1, &sc);

            for (const auto& c : shadowOpaqueCasters_) {
                if (shouldCullInCascade(c, casc)) {
                    continue;
                }
                const auto& item = *c.item;
                const auto& mesh = meshes_[c.mesh_handle];

                ShadowDepthPushConstants pc{};
                std::memcpy(pc.model, item.model, sizeof(pc.model));
                pc.material_params[0] = static_cast<float>(casc);
                vk.vkCmdPushConstants(cmd, pipelineLayout_,
                                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                      0, sizeof(ShadowDepthPushConstants), &pc);

                if (c.mesh_handle != currentMeshHandle) {
                    const VkDeviceSize vbOffset = 0;
                    const VkBuffer vb = ActiveVertexBuffer(mesh);
                    vk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                    vk.vkCmdBindIndexBuffer(cmd, mesh.index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                    currentMeshHandle = c.mesh_handle;
                }
                // SRC: ChromeEngine2.c:35261-35470 (FUN_10031db0), 21104-21107 (DAT_104187d0 minLod per shadow cascade)
                const uint32_t drawFirstIdx = (item.shadow_cascade_index_count[casc] > 0u)
                                                  ? item.shadow_cascade_first_index[casc]
                                                  : item.first_index;
                const uint32_t drawIdxCount = (item.shadow_cascade_index_count[casc] > 0u)
                                                  ? item.shadow_cascade_index_count[casc]
                                                  : c.idx_count;
                vk.vkCmdDrawIndexed(cmd, drawIdxCount, 1, drawFirstIdx, item.vertex_offset, 0);
                ++framePerf_.shadowDrawsOpaque;
                framePerf_.shadowTris += static_cast<uint64_t>(drawIdxCount / 3u);
            }
        }
    }

    // Pass 2: Alpha-test (trees/fences drawn after opaque solids for Early-Z, cached material descriptor set)
    if (!shadowAlphaTestCasters_.empty()) {
        vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowAlphaTestPipeline_);
        VkDescriptorSet currentMatSet = nullptr;
        uint32_t currentMeshHandle = UINT32_MAX;

        for (uint32_t casc = 0; casc < kSunShadowCascadeCount; ++casc) {
            const uint32_t tileX = (casc & 1u) * kShadowCascadeTileSize;
            const uint32_t tileY = (casc >> 1u) * kShadowCascadeTileSize;
            VkViewport vp{
                static_cast<float>(tileX), static_cast<float>(tileY),
                static_cast<float>(kShadowCascadeTileSize), static_cast<float>(kShadowCascadeTileSize),
                0.0f, 1.0f
            };
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            VkRect2D sc{{static_cast<int32_t>(tileX), static_cast<int32_t>(tileY)},
                        {kShadowCascadeTileSize, kShadowCascadeTileSize}};
            vk.vkCmdSetScissor(cmd, 0, 1, &sc);

            for (const auto& c : shadowAlphaTestCasters_) {
                if (shouldCullInCascade(c, casc)) {
                    continue;
                }
                const auto& item = *c.item;
                const auto& mesh = meshes_[c.mesh_handle];

                VkDescriptorSet matSet = materialSets_[c.material_binding];
                if (matSet == nullptr) {
                    matSet = materialSets_[whiteMaterialBinding_];
                }
                if (matSet != currentMatSet) {
                    vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                               1, 1, &matSet, 0, nullptr);
                    currentMatSet = matSet;
                }

                GpuDrawPushConstants pc{};
                std::memcpy(pc.model, item.model, sizeof(pc.model));
                pc.material_params[0] = static_cast<float>(casc);
                pc.state_params[0] = static_cast<float>(static_cast<uint8_t>(item.alpha_op));
                pc.state_params[1] = item.alpha_ref;
                std::memcpy(pc.tint_rgba, item.tint_rgba, sizeof(pc.tint_rgba));
                std::memcpy(pc.uv_transform, item.uv_transform, sizeof(pc.uv_transform));
                vk.vkCmdPushConstants(cmd, pipelineLayout_,
                                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                      0, sizeof(GpuDrawPushConstants), &pc);

                if (c.mesh_handle != currentMeshHandle) {
                    const VkDeviceSize vbOffset = 0;
                    const VkBuffer vb = ActiveVertexBuffer(mesh);
                    vk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                    vk.vkCmdBindIndexBuffer(cmd, mesh.index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                    currentMeshHandle = c.mesh_handle;
                }
                const uint32_t drawFirstIdx = (item.shadow_cascade_index_count[casc] > 0u)
                                                  ? item.shadow_cascade_first_index[casc]
                                                  : item.first_index;
                const uint32_t drawIdxCount = (item.shadow_cascade_index_count[casc] > 0u)
                                                  ? item.shadow_cascade_index_count[casc]
                                                  : c.idx_count;
                vk.vkCmdDrawIndexed(cmd, drawIdxCount, 1, drawFirstIdx, item.vertex_offset, 0);
                ++framePerf_.shadowDrawsAlphaTest;
                framePerf_.shadowTris += static_cast<uint64_t>(drawIdxCount / 3u);
            }
        }
    }

    vk.vkCmdEndRenderPass(cmd);
    EndDebugLabel(cmd);
}

void RuntimeVulkanRenderer::RecordLocalShadowPass(VkCommandBuffer cmd,
                                                  const GpuSceneUniforms& uniforms,
                                                  const std::vector<LocalShadowSlotInfo>& localSlots) {
    if (localSlots.empty() || localShadowRenderPass_ == nullptr || localShadowFramebuffer_ == nullptr ||
        shadowOpaquePipeline_ == nullptr || shadowAlphaTestPipeline_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();

    // Etap 11.2: Per-slot order-independent 64-bit caster fingerprint (includes vertex_revision for skinned/ragdoll meshes)
    // SRC: ChromeEngine2.c:311675-311775 (FUN_10238280 CShadowMapMgr), docs/re/E11-02-shadow-pipeline-optimization.md §4.3
    auto hashCaster = [&](const ShadowCasterEntry& c, bool isAlphaTest) -> uint64_t {
        const auto& item = *c.item;
        const auto& mesh = meshes_[c.mesh_handle];
        uint64_t h = SplitMix64(static_cast<uint64_t>(c.mesh_handle) | (isAlphaTest ? (1ull << 63u) : 0ull));
        h = HashMix(h, mesh.vertex_revision);
        h = HashMix(h, (static_cast<uint64_t>(item.first_index) << 32u) | static_cast<uint64_t>(c.idx_count));
        for (int k = 0; k < 16; ++k) {
            const double scale = (k >= 12 && k <= 14) ? 100.0 : 10000.0; // 0.01 cm pos, 1e-4 rot/scale
            h = HashMix(h, QuantizeFloatToU64(item.model[k], scale));
        }
        if (isAlphaTest) {
            h = HashMix(h, static_cast<uint64_t>(c.material_binding));
            h = HashMix(h, static_cast<uint64_t>(static_cast<uint8_t>(item.alpha_op)));
            h = HashMix(h, QuantizeFloatToU64(item.alpha_ref, 10000.0));
            h = HashMix(h, QuantizeFloatToU64(item.tint_rgba[3], 10000.0));
        }
        return h;
    };

    struct PreparedSlotWork {
        const LocalShadowSlotInfo* slot = nullptr;
        std::vector<const ShadowCasterEntry*> opaqueCasters;
        std::vector<const ShadowCasterEntry*> alphaTestCasters;
        uint64_t castersHash = 0u;
        uint32_t totalCount = 0u;
        bool dirty = false;
    };

    std::vector<PreparedSlotWork> slotWork(localSlots.size());
    bool anyDirty = false;

    for (size_t si = 0; si < localSlots.size(); ++si) {
        const auto& slot = localSlots[si];
        auto& work = slotWork[si];
        work.slot = &slot;

        uint64_t sumHash = 0u;
        uint64_t xorHash = 0u;
        for (const auto& c : shadowOpaqueCasters_) {
            if (!c.has_aabb || TestWorldAabbIntersectsSphere(c.wc, c.wh, slot.pos, slot.range)) {
                work.opaqueCasters.push_back(&c);
                const uint64_t ch = hashCaster(c, false);
                sumHash += ch;
                xorHash ^= ch;
            }
        }
        for (const auto& c : shadowAlphaTestCasters_) {
            if (!c.has_aabb || TestWorldAabbIntersectsSphere(c.wc, c.wh, slot.pos, slot.range)) {
                work.alphaTestCasters.push_back(&c);
                const uint64_t ch = hashCaster(c, true);
                sumHash += ch;
                xorHash ^= ch;
            }
        }

        work.totalCount = static_cast<uint32_t>(work.opaqueCasters.size() + work.alphaTestCasters.size());
        work.castersHash = SplitMix64(sumHash ^ SplitMix64(xorHash) ^
                                      (static_cast<uint64_t>(work.totalCount) * 0x517CC1B727220A95ull));

        auto& cache = localShadowCache_[slot.slot_index];
        const bool isHit = cache.valid && slot.matched_cached_projection &&
                           cache.casters_hash == work.castersHash &&
                           cache.caster_count == work.totalCount;
        if (isHit) {
            ++framePerf_.localShadowCacheHits;
            cache.last_used_frame = frameCounter_;
            work.dirty = false;
        } else {
            ++framePerf_.localShadowCacheMisses;
            work.dirty = true;
            anyDirty = true;
        }
    }

    // Zero render pass overhead when every active local light slot is a cache hit!
    if (!anyDirty) {
        return;
    }

    VkRenderPassBeginInfo rpBegin{};
    rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpBegin.renderPass = localShadowRenderPass_;
    rpBegin.framebuffer = localShadowFramebuffer_;
    rpBegin.renderArea.offset = {0, 0};
    rpBegin.renderArea.extent = {kLocalShadowAtlasWidth, kLocalShadowAtlasHeight};
    rpBegin.clearValueCount = 0;
    rpBegin.pClearValues = nullptr;

    BeginDebugLabel(cmd, "LocalOmniSpotShadowAtlas", 0.95f, 0.50f, 0.15f);
    vk.vkCmdBeginRenderPass(cmd, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

    vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                               0, 1, &sceneDescriptorSets_[currentFrame_], 0, nullptr);

    VkPipeline currentPipe = nullptr;
    VkDescriptorSet currentMatSet = nullptr;
    uint32_t currentMeshHandle = UINT32_MAX;

    for (const auto& work : slotWork) {
        if (!work.dirty) {
            continue;
        }
        const auto& slot = *work.slot;
        const uint32_t faceCount = slot.is_omni ? kLocalShadowFacesPerLight : 1u;
        const uint32_t tileY = slot.slot_index * kLocalShadowTileSize;

        // Always clear dirty slot's tile strip (even when totalCount == 0 to avoid stale shadow ghosts)
        // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §4.3
        VkClearAttachment clearAtt{};
        clearAtt.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clearAtt.clearValue.depthStencil.depth = 1.0f;
        clearAtt.clearValue.depthStencil.stencil = 0;

        VkClearRect clearRect{};
        clearRect.rect.offset = {0, static_cast<int32_t>(tileY)};
        clearRect.rect.extent = {faceCount * kLocalShadowTileSize, kLocalShadowTileSize};
        clearRect.baseArrayLayer = 0;
        clearRect.layerCount = 1;
        vk.vkCmdClearAttachments(cmd, 1, &clearAtt, 1, &clearRect);

        if (work.totalCount > 0u) {
            FrustumPlanes faceFrustums[kLocalShadowFacesPerLight]{};
            for (uint32_t f = 0; f < faceCount; ++f) {
                const uint32_t matIdx = kSunShadowCascadeCount + slot.slot_index * kLocalShadowFacesPerLight + f;
                faceFrustums[f] = ExtractFrustumPlanesFromViewProj(uniforms.shadow_vp[matIdx]);
            }

            // Opaque depth-only pass for dirty slot
            if (!work.opaqueCasters.empty()) {
                if (currentPipe != shadowOpaquePipeline_) {
                    vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowOpaquePipeline_);
                    currentPipe = shadowOpaquePipeline_;
                    currentMeshHandle = UINT32_MAX;
                }
                for (uint32_t f = 0; f < faceCount; ++f) {
                    const uint32_t tileX = f * kLocalShadowTileSize;
                    VkViewport vp{
                        static_cast<float>(tileX), static_cast<float>(tileY),
                        static_cast<float>(kLocalShadowTileSize), static_cast<float>(kLocalShadowTileSize),
                        0.0f, 1.0f
                    };
                    vk.vkCmdSetViewport(cmd, 0, 1, &vp);
                    VkRect2D sc{{static_cast<int32_t>(tileX), static_cast<int32_t>(tileY)},
                                {kLocalShadowTileSize, kLocalShadowTileSize}};
                    vk.vkCmdSetScissor(cmd, 0, 1, &sc);

                    const uint32_t matIdx = kSunShadowCascadeCount + slot.slot_index * kLocalShadowFacesPerLight + f;
                    const FrustumPlanes& faceFrustum = faceFrustums[f];
                    for (const ShadowCasterEntry* cp : work.opaqueCasters) {
                        if (faceFrustum.valid && cp->has_aabb &&
                            !TestWorldAabbInFrustum(faceFrustum, cp->wc, cp->wh)) {
                            continue;
                        }
                        const auto& item = *cp->item;
                        const auto& mesh = meshes_[cp->mesh_handle];

                        ShadowDepthPushConstants pc{};
                        std::memcpy(pc.model, item.model, sizeof(pc.model));
                        pc.material_params[0] = static_cast<float>(matIdx);
                        vk.vkCmdPushConstants(cmd, pipelineLayout_,
                                              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                              0, sizeof(ShadowDepthPushConstants), &pc);

                        if (cp->mesh_handle != currentMeshHandle) {
                            const VkDeviceSize vbOffset = 0;
                            const VkBuffer vb = ActiveVertexBuffer(mesh);
                            vk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                            vk.vkCmdBindIndexBuffer(cmd, mesh.index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                            currentMeshHandle = cp->mesh_handle;
                        }
                        vk.vkCmdDrawIndexed(cmd, cp->idx_count, 1, item.first_index, item.vertex_offset, 0);
                        ++framePerf_.shadowDrawsOpaque;
                        framePerf_.shadowTris += static_cast<uint64_t>(cp->idx_count / 3u);
                    }
                }
            }

            // Alpha-test pass for dirty slot
            if (!work.alphaTestCasters.empty()) {
                if (currentPipe != shadowAlphaTestPipeline_) {
                    vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowAlphaTestPipeline_);
                    currentPipe = shadowAlphaTestPipeline_;
                    currentMatSet = nullptr;
                    currentMeshHandle = UINT32_MAX;
                }
                for (uint32_t f = 0; f < faceCount; ++f) {
                    const uint32_t tileX = f * kLocalShadowTileSize;
                    VkViewport vp{
                        static_cast<float>(tileX), static_cast<float>(tileY),
                        static_cast<float>(kLocalShadowTileSize), static_cast<float>(kLocalShadowTileSize),
                        0.0f, 1.0f
                    };
                    vk.vkCmdSetViewport(cmd, 0, 1, &vp);
                    VkRect2D sc{{static_cast<int32_t>(tileX), static_cast<int32_t>(tileY)},
                                {kLocalShadowTileSize, kLocalShadowTileSize}};
                    vk.vkCmdSetScissor(cmd, 0, 1, &sc);

                    const uint32_t matIdx = kSunShadowCascadeCount + slot.slot_index * kLocalShadowFacesPerLight + f;
                    const FrustumPlanes& faceFrustum = faceFrustums[f];
                    for (const ShadowCasterEntry* cp : work.alphaTestCasters) {
                        if (faceFrustum.valid && cp->has_aabb &&
                            !TestWorldAabbInFrustum(faceFrustum, cp->wc, cp->wh)) {
                            continue;
                        }
                        const auto& item = *cp->item;
                        const auto& mesh = meshes_[cp->mesh_handle];

                        VkDescriptorSet matSet = materialSets_[cp->material_binding];
                        if (matSet == nullptr) {
                            matSet = materialSets_[whiteMaterialBinding_];
                        }
                        if (matSet != currentMatSet) {
                            vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                                       1, 1, &matSet, 0, nullptr);
                            currentMatSet = matSet;
                        }

                        GpuDrawPushConstants pc{};
                        std::memcpy(pc.model, item.model, sizeof(pc.model));
                        pc.material_params[0] = static_cast<float>(matIdx);
                        pc.state_params[0] = static_cast<float>(static_cast<uint8_t>(item.alpha_op));
                        pc.state_params[1] = item.alpha_ref;
                        std::memcpy(pc.tint_rgba, item.tint_rgba, sizeof(pc.tint_rgba));
                        std::memcpy(pc.uv_transform, item.uv_transform, sizeof(pc.uv_transform));
                        vk.vkCmdPushConstants(cmd, pipelineLayout_,
                                              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                              0, sizeof(GpuDrawPushConstants), &pc);

                        if (cp->mesh_handle != currentMeshHandle) {
                            const VkDeviceSize vbOffset = 0;
                            const VkBuffer vb = ActiveVertexBuffer(mesh);
                            vk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                            vk.vkCmdBindIndexBuffer(cmd, mesh.index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                            currentMeshHandle = cp->mesh_handle;
                        }
                        vk.vkCmdDrawIndexed(cmd, cp->idx_count, 1, item.first_index, item.vertex_offset, 0);
                        ++framePerf_.shadowDrawsAlphaTest;
                        framePerf_.shadowTris += static_cast<uint64_t>(cp->idx_count / 3u);
                    }
                }
            }
        }

        // Update cache entry for this dirty slot
        auto& cache = localShadowCache_[slot.slot_index];
        cache.valid = true;
        cache.is_omni = slot.is_omni;
        cache.pos[0] = slot.pos[0];
        cache.pos[1] = slot.pos[1];
        cache.pos[2] = slot.pos[2];
        cache.dir[0] = slot.dir[0];
        cache.dir[1] = slot.dir[1];
        cache.dir[2] = slot.dir[2];
        cache.range = slot.range;
        cache.near_plane = slot.near_plane;
        cache.casters_hash = work.castersHash;
        cache.caster_count = work.totalCount;
        cache.last_used_frame = frameCounter_;
    }

    vk.vkCmdEndRenderPass(cmd);
    EndDebugLabel(cmd);
}

void RuntimeVulkanRenderer::RecordOffscreenPass(VkCommandBuffer cmd,
                                                const GpuSceneUniforms& uniforms,
                                                const std::vector<VulkanDrawItem>& drawItems,
                                                bool transparentClear) {
    const auto& vk = loader_.Fn();

    VkClearValue clears[3]{};
    if (transparentClear) {
        // Transparent background for post-HUD 3D overlays with CLevelView+0x78 clearColor==0
        // SRC: ChromeEngine2.c:23648 (FUN_1001f350), TalkingHeadModule.java:105
        clears[0].color.float32[0] = 0.0f;
        clears[0].color.float32[1] = 0.0f;
        clears[0].color.float32[2] = 0.0f;
        clears[0].color.float32[3] = 0.0f;
    } else {
        if (uniforms.fog_color[3] > 0.5f) {
            clears[0].color.float32[0] = uniforms.fog_color[0];
            clears[0].color.float32[1] = uniforms.fog_color[1];
            clears[0].color.float32[2] = uniforms.fog_color[2];
        } else {
            clears[0].color.float32[0] = 0.05f;
            clears[0].color.float32[1] = 0.08f;
            clears[0].color.float32[2] = 0.14f;
        }
        clears[0].color.float32[3] = 1.0f;
    }
    clears[1].color.float32[0] = 0.0f;
    clears[1].color.float32[1] = 0.0f;
    clears[1].color.float32[2] = 0.0f;
    clears[1].color.float32[3] = 0.0f;
    // Reversed-Z far plane clear (0.0f = far, 1.0f = near; QA-045)
    clears[2].depthStencil.depth = 0.0f;
    clears[2].depthStencil.stencil = 0;

    VkRenderPassBeginInfo rpBegin{};
    rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpBegin.renderPass = offscreenRenderPass_;
    rpBegin.framebuffer = offscreenFramebuffer_;
    rpBegin.renderArea.offset = {0, 0};
    rpBegin.renderArea.extent = {width_, height_};
    rpBegin.clearValueCount = 3;
    rpBegin.pClearValues = clears;

    BeginDebugLabel(cmd, "Offscreen3D", 0.2f, 0.6f, 1.0f);
    vk.vkCmdBeginRenderPass(cmd, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

    // Reversed-Z depth range partitioning: world geometry uses [0.00, 0.90], always_on_top (FPP hands/weapon) uses [0.90, 1.00].
    // Preserves the entire world depth buffer for GTAO, SSGI and Depth debug views without clearing Z before FPP weapon draws.
    // SRC: ChromeEngine2.c:20468 (FUN_1001abe0: EFlags._ALWAYS_ON_TOP 0x0200 deferred top Z-layer), QA-045 (Reversed-Z D32_SFLOAT)
    constexpr float kWorldDepthMax = 0.90f;
    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(width_);
    vp.height = static_cast<float>(height_);
    vp.minDepth = 0.0f;
    vp.maxDepth = kWorldDepthMax;
    vk.vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{{0, 0}, {width_, height_}};
    vk.vkCmdSetScissor(cmd, 0, 1, &scissor);

    vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                               0, 1, &sceneDescriptorSets_[currentFrame_], 0, nullptr);

    // Order draws: Background (Skybox) -> Opaque (sorted by pipeline/material/mesh) -> Decal -> Translucent (back-to-front) -> AlwaysOnTop
    // SRC: ChromeEngine2.c:285334 (FUN_10217a30 frustum), 272638 (FUN_102030f0 AABB cull),
    //      20209-20246 (FUN_1001a8e0 r_dist_cull), 46314 (FUN_10046250 CTrees visFar),
    //      293191 (FUN_10225c20 SortWeight<<14), 292123 (FUN_10225432 material sort key),
    //      323941 (FUN_102486a0 state cache)
    auto cullIdx = [](MaterialCullMode cm) -> int {
        if (cm == MaterialCullMode::None) return 1;
        if (cm == MaterialCullMode::CCW) return 2;
        return 0;
    };

    auto selectPipeline = [&](const VulkanDrawItem& item, bool isSky) -> VkPipeline {
        // SRC: ChromeEngine2.c:36910 (CSky::Render -> FUN_100242e0),
        //      322168-322326 (FUN_10244b60: ZEnable, ZWriteEnable, ZBias 0x2f),
        //      Data/Materials/Templates/_Planeta_Blending.mtt:27-34 (sky planets use BlendFunc("one","one") + DepthFunc("always",0))
        const size_t bi = std::min<size_t>(static_cast<size_t>(item.blend_mode), kBlendModeCount - 1u);
        const int ci = cullIdx(item.cull_mode);
        if (!item.depth_test || isSky) {
            if (item.blend_mode == BlendMode::Opaque) {
                return pipelineSky_;
            }
            return pipelineNoDepthBlend_[bi];
        }
        if (item.sort_bucket == SortBucket::Decal || item.depth_bias > 0) {
            return pipelineDecal_[bi][ci];
        }
        if (item.blend_mode != BlendMode::Opaque) {
            if (item.depth_write) {
                return pipelineBlendZWrite_[bi][ci];
            }
            switch (item.blend_mode) {
            case BlendMode::AlphaBlend: return pipelineAlphaBlend_[ci];
            case BlendMode::Additive: return pipelineAdditive_[ci];
            case BlendMode::AdditiveOneOne: return pipelineAdditiveOneOne_[ci];
            case BlendMode::AdditiveSrcColor: return pipelineAdditiveSrcColor_[ci];
            case BlendMode::ScreenGlass: return pipelineScreenGlass_[ci];
            case BlendMode::SrcColorInvSrcAlpha: return pipelineSrcColorInvSrcAlpha_[ci];
            case BlendMode::Multiply: return pipelineMultiply_[ci];
            case BlendMode::InvMultiply: return pipelineInvMultiply_[ci];
            default: return pipelineAlphaBlend_[ci];
            }
        }
        if (!item.depth_write) {
            return pipelineOpaqueNoZWrite_[ci];
        }
        if (item.cull_mode == MaterialCullMode::None) return pipelineCullNone_;
        if (item.cull_mode == MaterialCullMode::CCW) return pipelineCullCcw_;
        return pipelineCullCw_;
    };

    struct DrawOrderEntry {
        size_t index;
        VkPipeline pipe;
        uint32_t material_binding;
        uint32_t mesh_handle;
        uint8_t layer; // 0 = world, 1 = always_on_top (FPP hands/weapon)
        uint8_t bucket;
        uint8_t bg_sub_order; // 0 = CSky dome, 1 = non-sky Background (CTerrain::RenderHorizon)
        uint8_t pass_index; // 0..3 multi-pass order (FUN_102486a0)
        float dist_sq;
    };
    std::vector<DrawOrderEntry> order;
    order.reserve(drawItems.size());

    const FrustumPlanes frustum = ExtractFrustumPlanesFromViewProj(uniforms.view_proj);
    const float camX = uniforms.camera_pos[0];
    const float camY = uniforms.camera_pos[1];
    const float camZ = uniforms.camera_pos[2];

    for (size_t i = 0; i < drawItems.size(); ++i) {
        const auto& item = drawItems[i];
        if (item.mesh_handle >= meshes_.size() || item.material_binding >= materialSets_.size()) {
            continue;
        }
        const auto& mesh = meshes_[item.mesh_handle];
        const uint32_t idxCount = (item.index_count > 0) ? item.index_count : mesh.index_count;
        if (idxCount == 0) {
            continue;
        }

        const bool isSky = item.is_sky || (item.sort_bucket == SortBucket::Background);
        const bool skipCull = isSky || item.follow_camera_translation || item.always_on_top || item.disable_frustum_cull;
        // Compute world-space AABB center & half-extents for both culling and back-to-front Translucent sorting
        // SRC: ChromeEngine2.c:173815-173970 (FUN_10162620 sort by camera distance), docs/re/RE-039-dx8-vs-vulkan-render-loop.md #3
        float wc[3] = {item.model[12], item.model[13], item.model[14]};
        float wh[3] = {0.0f, 0.0f, 0.0f};
        bool hasWorldBounds = false;
        const float* bMin = item.has_custom_bounds ? item.custom_aabb_min : (mesh.has_aabb ? mesh.aabb_min : nullptr);
        const float* bMax = item.has_custom_bounds ? item.custom_aabb_max : (mesh.has_aabb ? mesh.aabb_max : nullptr);
        if (bMin && bMax) {
            const float lcx = 0.5f * (bMin[0] + bMax[0]);
            const float lcy = 0.5f * (bMin[1] + bMax[1]);
            const float lcz = 0.5f * (bMin[2] + bMax[2]);
            const float lhx = 0.5f * (bMax[0] - bMin[0]);
            const float lhy = 0.5f * (bMax[1] - bMin[1]);
            const float lhz = 0.5f * (bMax[2] - bMin[2]);
            const float* m = item.model;
            wc[0] = m[0] * lcx + m[4] * lcy + m[8]  * lcz + m[12];
            wc[1] = m[1] * lcx + m[5] * lcy + m[9]  * lcz + m[13];
            wc[2] = m[2] * lcx + m[6] * lcy + m[10] * lcz + m[14];
            wh[0] = std::fabs(m[0]) * lhx + std::fabs(m[4]) * lhy + std::fabs(m[8])  * lhz;
            wh[1] = std::fabs(m[1]) * lhx + std::fabs(m[5]) * lhy + std::fabs(m[9])  * lhz;
            wh[2] = std::fabs(m[2]) * lhx + std::fabs(m[6]) * lhy + std::fabs(m[10]) * lhz;
            hasWorldBounds = true;
        }
        if (!skipCull && hasWorldBounds) {
            if (frustum.valid && !TestWorldAabbInFrustum(frustum, wc, wh)) {
                continue;
            }
            if (item.max_render_distance > 0.0f) {
                const float dx = wc[0] - camX;
                const float dy = wc[1] - camY;
                const float dz = wc[2] - camZ;
                const float radius = std::sqrt(wh[0] * wh[0] + wh[1] * wh[1] + wh[2] * wh[2]);
                const float maxD = item.max_render_distance + radius;
                if (dx * dx + dy * dy + dz * dz > maxD * maxD) {
                    continue;
                }
            }
            if (item.allow_dist_cull &&
                ShouldDistanceCullAabb(uniforms.camera_pos, uniforms.proj[0], meshCullSizePx_, wc, wh,
                                       item.cull_object_max_extent)) {
                continue;
            }
        }

        uint8_t b = static_cast<uint8_t>(item.sort_bucket);
        if (item.is_sky) {
            // Preserve SortWeight("preopaque") on skybox layers (e.g. planets drawn over the Background sky dome)
            // SRC: ChromeEngine2.c:293191 (FUN_10225c20 SortWeight), Data/Materials/Templates/_Planeta_Blending.mtt:34
            if (b != static_cast<uint8_t>(SortBucket::PreOpaque)) {
                b = static_cast<uint8_t>(SortBucket::Background);
            }
        } else if (item.blend_mode != BlendMode::Opaque &&
                   b != static_cast<uint8_t>(SortBucket::PreOpaque) &&
                   b != static_cast<uint8_t>(SortBucket::Decal) &&
                   b != static_cast<uint8_t>(SortBucket::BlendedAlphaTest) &&
                   b < static_cast<uint8_t>(SortBucket::Translucent)) {
            b = static_cast<uint8_t>(SortBucket::Translucent);
        }
        float d2 = 0.0f;
        if (b == static_cast<uint8_t>(SortBucket::Translucent)) {
            const float dx = wc[0] - camX;
            const float dy = wc[1] - camY;
            const float dz = wc[2] - camZ;
            d2 = dx * dx + dy * dy + dz * dz;
        }
        order.push_back({
            i,
            selectPipeline(item, isSky),
            item.material_binding,
            item.mesh_handle,
            item.always_on_top ? uint8_t{1} : uint8_t{0},
            b,
            (b == static_cast<uint8_t>(SortBucket::Background) && !item.is_sky) ? uint8_t{1} : uint8_t{0},
            item.pass_index,
            d2
        });
    }

    std::stable_sort(order.begin(), order.end(), [](const DrawOrderEntry& a, const DrawOrderEntry& b) {
        if (a.layer != b.layer) return a.layer < b.layer;
        if (a.bucket != b.bucket) return a.bucket < b.bucket;
        // Inside Background, draw CSky dome (bg_sub_order=0) strictly before CTerrain::RenderHorizon (bg_sub_order=1)
        // SRC: ChromeEngine2.c:21149-21153 (FUN_10035b50 CSky::Render -> FUN_1002f160 CTerrain::RenderHorizon)
        if (a.bg_sub_order != b.bg_sub_order) return a.bg_sub_order < b.bg_sub_order;
        if (a.bucket == static_cast<uint8_t>(SortBucket::Translucent)) {
            if (a.dist_sq != b.dist_sq) return a.dist_sq > b.dist_sq; // back-to-front
            // Preserve Pass #1..#4 order for co-located multi-pass translucent geometry (FUN_102486a0)
            return a.pass_index < b.pass_index;
        }
        // Keep Pass #1..#4 sequential before batching by pipeline/material/mesh (FUN_102486a0 / FUN_10225c20)
        if (a.pass_index != b.pass_index) return a.pass_index < b.pass_index;
        if (a.pipe != b.pipe) return a.pipe < b.pipe;
        if (a.material_binding != b.material_binding) return a.material_binding < b.material_binding;
        return a.mesh_handle < b.mesh_handle;
    });

    bool switchedDepthForAlwaysOnTop = false;
    VkPipeline currentPipe = nullptr;
    VkDescriptorSet currentMatSet = nullptr;
    uint32_t currentMeshHandle = UINT32_MAX;
    for (const auto& entry : order) {
        const auto& item = drawItems[entry.index];
        const auto& mesh = meshes_[item.mesh_handle];
        const uint32_t idxCount = (item.index_count > 0) ? item.index_count : mesh.index_count;

        if (entry.layer == 1 && !switchedDepthForAlwaysOnTop) {
            switchedDepthForAlwaysOnTop = true;
            BeginDebugLabel(cmd, "AlwaysOnTop3D", 1.0f, 0.75f, 0.2f);
            // Map always_on_top (FPP weapon/hands) into top Reversed-Z sub-range [0.90, 1.00] so it always passes
            // GREATER_OR_EQUAL over world [0.00, 0.90] while keeping world depth intact for GTAO/SSGI/Depth visualization.
            VkViewport vpTop = vp;
            vpTop.minDepth = kWorldDepthMax;
            vpTop.maxDepth = 1.0f;
            vk.vkCmdSetViewport(cmd, 0, 1, &vpTop);
        }

        const bool isSky = item.is_sky || (item.sort_bucket == SortBucket::Background);
        VkPipeline targetPipe = entry.pipe;

        if (targetPipe != currentPipe) {
            vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, targetPipe);
            currentPipe = targetPipe;
            ++framePerf_.pipelineSwitches3D;
        }

        uint32_t activeBinding = item.material_binding;
        if (item.anim_frame_count > 1u && item.anim_fps > 0.0f) {
            // SRC: ChromeEngine2.c:321139-321155 (FUN_10242f80 SetTexture: frameIdx = (uint)(int)(timeSec * animFps) % frameCount)
            const uint32_t frameIdx = static_cast<uint32_t>(
                std::max(0.0f, uniforms.camera_pos[3] * item.anim_fps)) % item.anim_frame_count;
            if (frameIdx < kMaxMaterialAnimFrames &&
                item.anim_material_bindings[frameIdx] != 0u &&
                item.anim_material_bindings[frameIdx] < materialSets_.size()) {
                activeBinding = item.anim_material_bindings[frameIdx];
            }
        }
        VkDescriptorSet matSet = materialSets_[activeBinding];
        if (matSet == nullptr) {
            matSet = materialSets_[whiteMaterialBinding_];
        }
        if (matSet != currentMatSet) {
            vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                       1, 1, &matSet, 0, nullptr);
            currentMatSet = matSet;
        }

        GpuDrawPushConstants pc{};
        std::memcpy(pc.model, item.model, sizeof(pc.model));
        if (item.follow_camera_translation) {
            if (item.sky_bound_radius > 1e-3f) {
                // SRC: ChromeEngine2.dll:0x10035416-0x10035498 (CSky::SetData scales sky mesh by 1000000.0f / R; 0x49742400 at 0x102A09CC),
                //      ChromeEngine2.c:285041-285075 (FUN_10217240 infinite-far projection);
                //      Use exact 1000000.0f under Infinite Reversed-Z (proj[10]==0), clamping only for finite-far callers.
                constexpr float kOriginalSkyRadius = 1000000.0f;
                const bool infiniteFar = std::fabs(uniforms.proj[10]) <= 1e-6f;
                float targetR = kOriginalSkyRadius;
                if (!infiniteFar) {
                    const float zNear = std::max(0.5f, uniforms.clip_params[0]);
                    const float zFar = std::max(zNear + 10.0f, uniforms.clip_params[1]);
                    targetR = std::min(kOriginalSkyRadius, std::max(zFar * 0.85f, 0.5f * (zNear + zFar)));
                }
                const float skyScale = targetR / item.sky_bound_radius;
                for (int col = 0; col < 3; ++col) {
                    pc.model[col * 4 + 0] *= skyScale;
                    pc.model[col * 4 + 1] *= skyScale;
                    pc.model[col * 4 + 2] *= skyScale;
                }
            }
            pc.model[12] = camX;
            pc.model[13] = camY;
            pc.model[14] = camZ;
        }
        // Pack use_lightmap (bit 0) + 6-bit DX8 light-type mask ((mat+0x154) >> 16, bits 1..6) + tmu0_env_texgen (bit 7)
        // + tex_mod_on_detail (bit 8) + use_vertex_diffuse_uv1 (bit 9) + detail_mul_with_si (bit 10)
        // + has_specular_mask (bit 11) + spec_strength_q (bits 12..15) + spec_power_q (bits 16..22) = 23 bits (< 24-bit float32 exact)
        // SRC: ChromeEngine2.c:293306-293409, 294222-294241 (SpecularColor/SpecularPow), 294309, 294845, 295053-295092 (TexGen),
        //      39199-39201 (FUN_1003af90), 322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/Materials/Templates/_Grass.mtt:23-24,
        //      Data/materials/Templates/Tex2_Lightmap_AlphaEnv&SI.psh:11, Tex2_Lightmap_AlphaSI.psh:9, SpecularMask.psh:14
        const uint32_t lmBit = item.use_lightmap ? 1u : 0u;
        const uint32_t lmaskBits = static_cast<uint32_t>(item.light_type_mask & 0x3Fu);
        const uint32_t tmu0EnvBit = item.tmu0_env_texgen ? (1u << 7u) : 0u;
        const uint32_t detailTexModBit = (item.has_tex_mod && item.tex_mod_on_detail) ? (1u << 8u) : 0u;
        const uint32_t vdiffUv1Bit = item.use_vertex_diffuse_uv1 ? (1u << 9u) : 0u;
        const uint32_t detailMulSiBit = (item.use_detail && item.detail_mul_with_si) ? (1u << 10u) : 0u;
        const uint32_t specMaskBit = item.has_specular_mask ? (1u << 11u) : 0u;
        const uint32_t specStrQ = static_cast<uint32_t>(
            std::lround(std::clamp(item.specular_strength, 0.0f, 1.0f) * 15.0f)) & 0x0Fu;
        const uint32_t specPowQ = static_cast<uint32_t>(
            std::lround(std::clamp(item.specular_power, 2.0f, 254.0f) * 0.5f)) & 0x7Fu;
        pc.material_params[0] = static_cast<float>(
            lmBit | (lmaskBits << 1u) | tmu0EnvBit | detailTexModBit | vdiffUv1Bit | detailMulSiBit |
            specMaskBit | (specStrQ << 12u) | (specPowQ << 16u));
        // SRC: ChromeEngine2.c:295499-295545 (ColorOp D3DTOP_MODULATE/ADD/MODULATE2X/SUBTRACT/MULTIPLYADD), 294845 (PixelShader),
        //      322301-322305 (FUN_10244b60), Data/Materials/sky/Kosmos1024.mat:29,
        //      Data/materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:37, _Pulsowanie.mtt:43, Sterowka.psh:25-33,
        //      LightmapMask.psh:15-17, Tex_Lightmap_AlphaEnv&SI.psh:10-16, Tex_Lightmap_AlphaEnv&SISin.psh:9-15
        const bool isPostLmapMulAdd = (item.detail_op == DetailColorOp::PostLightmapMulAdd);
        const bool isAlphaSi = (item.detail_op == DetailColorOp::AlphaSi);
        const bool isAlphaSiNoise = (item.detail_op == DetailColorOp::AlphaSiNoise);
        const bool isAlphaSiBx2 = (item.detail_op == DetailColorOp::AlphaSiBx2);
        const bool isAlphaSiBx2Noise = (item.detail_op == DetailColorOp::AlphaSiBx2Noise);
        const bool isDetailSubTexCur = (item.detail_op == DetailColorOp::SubtractTexCurrent);
        const bool isDetailSubCurTex = (item.detail_op == DetailColorOp::SubtractCurrentTex);
        const bool isDetailMul2x = (item.detail_op == DetailColorOp::Multiply2x);
        const bool isDetailAdd = item.detail_additive || (item.detail_op == DetailColorOp::Add);
        if (isAlphaSiBx2) {
            pc.material_params[1] = 8.0f;
        } else if (isAlphaSiBx2Noise) {
            pc.material_params[1] = item.use_detail ? 7.0f : 8.0f;
        } else if (isPostLmapMulAdd && item.use_detail) {
            pc.material_params[1] = 6.0f;
        } else if (isAlphaSi) {
            pc.material_params[1] = 5.0f;
        } else if (isAlphaSiNoise) {
            pc.material_params[1] = item.use_detail ? 4.0f : 5.0f;
        } else if (item.use_detail) {
            if (isDetailSubCurTex) pc.material_params[1] = 10.0f;
            else if (isDetailSubTexCur) pc.material_params[1] = 9.0f;
            else pc.material_params[1] = isDetailMul2x ? 3.0f : (isDetailAdd ? 2.0f : 1.0f);
        } else {
            pc.material_params[1] = (item.env_reflect_strength > 0.0f) ? -item.env_reflect_strength : 0.0f;
        }
        // Pack is_terrain (bit 0) + tmu0_planar_texgen (bit 1) + detail_planar_texgen (bit 2)
        // + dual_uv_scale_mode (bit 3: TMU0 scale in uv_transform.zw, detail scale in uv_transform.xy)
        // + detail_uses_uv0 (bit 4: Stream() TexCoord maps detail TMU to SS_TEXCOORD0 instead of SS_TEXCOORD1)
        // + tmu0_uses_uv1 (bit 5: Stream() TexCoord maps TMU0 to SS_TEXCOORD1 instead of SS_TEXCOORD0)
        // + fog_mode (bits 6..7: 0=Normal, 1=NoFog, 2=BlackFog) + is_opaque_alpha (bit 8: blend_mode == Opaque)
        // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0), 295053-295092 (TexGen),
        //      322469-322745 (FUN_102454d0/FUN_102457c0 CalcTexMods), Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29,
        //      Data/Materials/Templates/_Pulsowanie.mtt:13, Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:11-52
        const bool useDualUvScale = item.has_tex_mod && !item.tex_mod_on_detail &&
                                    item.use_detail && item.has_detail_tex_mod &&
                                    !item.tex_mod.has_translate && !item.detail_tex_mod.has_translate &&
                                    !item.tex_mod.has_rotate && !item.detail_tex_mod.has_rotate;
        const uint32_t terrBit = item.is_terrain ? 1u : 0u;
        const uint32_t tmu0PlanarBit = item.tmu0_planar_texgen ? (1u << 1u) : 0u;
        const uint32_t detailPlanarBit = (item.use_detail && item.detail_planar_texgen) ? (1u << 2u) : 0u;
        const uint32_t dualUvScaleBit = useDualUvScale ? (1u << 3u) : 0u;
        const uint32_t detailUv0Bit = (item.use_detail && item.detail_uses_uv0) ? (1u << 4u) : 0u;
        const uint32_t tmu0Uv1Bit = item.tmu0_uses_uv1 ? (1u << 5u) : 0u;
        // Only true CSky domes force NoFog; non-sky Background (CTerrain::RenderHorizon / _Horizon.mtt) uses normal level fog
        // SRC: Original/Data/materials/Templates/_Horizon.mtt:1-37 (no NoFog directive), ChromeEngine2.c:33620-33740
        const uint32_t fogModeBits = static_cast<uint32_t>(static_cast<uint8_t>(item.is_sky ? FogMode::NoFog : item.fog_mode) & 0x03u) << 6u;
        const uint32_t opaqueAlphaBit = (item.blend_mode == BlendMode::Opaque) ? (1u << 8u) : 0u;
        pc.material_params[2] = static_cast<float>(
            terrBit | tmu0PlanarBit | detailPlanarBit | dualUvScaleBit | detailUv0Bit | tmu0Uv1Bit | fogModeBits | opaqueAlphaBit);
    // SRC: ChromeEngine2.c:294228 (EmissiveColor), 322330-322455 (FUN_10244ff0 SetColorGen)
    // Additive non-sky unlit FX (lasers, sparks, muzzle flashes, explosions) encode -2.0f for Etap 10.2 HDR boost in Dynamic mode
    const bool isAdditiveFx = !isSky && item.unlit && !item.disable_hdr_additive_boost &&
                              (item.blend_mode == BlendMode::Additive ||
                               item.blend_mode == BlendMode::AdditiveOneOne ||
                               item.blend_mode == BlendMode::AdditiveSrcColor);
    pc.material_params[3] = isAdditiveFx
                                ? -2.0f
                                : ((isSky || item.unlit) ? -1.0f : std::clamp(item.emissive_strength, 0.0f, 1.0f));
        pc.state_params[0] = static_cast<float>(static_cast<uint8_t>(item.alpha_op));
        pc.state_params[1] = item.alpha_ref;
        pc.state_params[2] = 0.0f; // uv_m10 (dU'/dV)
        pc.state_params[3] = 0.0f; // uv_m01 (dV'/dU)
        std::memcpy(pc.tint_rgba, item.tint_rgba, sizeof(pc.tint_rgba));
        // Apply dynamic ColorGen("tfactor", ...) RGB waveform when present
        // SRC: ChromeEngine2.c:294264-294303 (ColorGen), 322405-322460 (FUN_102452f0)
        if (item.tfactor_colorgen_rgb.func != TexModWaveFunc::None) {
            const float cg = EvaluateColorGenScalar(item.tfactor_colorgen_rgb, uniforms.camera_pos[3]);
            pc.tint_rgba[0] *= cg;
            pc.tint_rgba[1] *= cg;
            pc.tint_rgba[2] *= cg;
        }
        // SRC: ChromeEngine2.c:295429 (TexMod), 322460-322745 (FUN_102454d0/FUN_102457c0 CalcTexMods per TMU),
        //      Data/materials/Templates/_PowierzchniaPozioma.mtt:19,29 (separate TEX1SCALE and TEX2SCALE),
        //      Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:26-29,40-43 (2D affine translate+rotate+translate)
        if (useDualUvScale) {
            float tm0Eval[4] = {0.0f, 0.0f, 1.0f, 1.0f};
            float tmDetEval[4] = {0.0f, 0.0f, 1.0f, 1.0f};
            EvaluateMaterialUvTransform(item.tex_mod, uniforms.camera_pos[3], tm0Eval);
            EvaluateMaterialUvTransform(item.detail_tex_mod, uniforms.camera_pos[3], tmDetEval);
            pc.uv_transform[0] = tmDetEval[2];
            pc.uv_transform[1] = tmDetEval[3];
            pc.uv_transform[2] = tm0Eval[2];
            pc.uv_transform[3] = tm0Eval[3];
        } else if (item.has_tex_mod) {
            float uvCross[2] = {0.0f, 0.0f};
            EvaluateMaterialUvAffine(item.tex_mod, uniforms.camera_pos[3], pc.uv_transform, uvCross);
            pc.state_params[2] = uvCross[0];
            pc.state_params[3] = uvCross[1];
        } else {
            std::memcpy(pc.uv_transform, item.uv_transform, sizeof(pc.uv_transform));
        }
        vk.vkCmdPushConstants(cmd, pipelineLayout_,
                              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                              0, sizeof(GpuDrawPushConstants), &pc);

        if (item.mesh_handle != currentMeshHandle) {
            const VkDeviceSize vbOffset = 0;
            const VkBuffer vb = ActiveVertexBuffer(mesh);
            vk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
            vk.vkCmdBindIndexBuffer(cmd, mesh.index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
            currentMeshHandle = item.mesh_handle;
        }
        vk.vkCmdDrawIndexed(cmd, idxCount, 1, item.first_index, item.vertex_offset, 0);
        ++framePerf_.drawCalls3D;
        framePerf_.triangles3D += static_cast<uint64_t>(idxCount / 3u);
    }

    if (switchedDepthForAlwaysOnTop) {
        EndDebugLabel(cmd);
    }
    vk.vkCmdEndRenderPass(cmd);
    EndDebugLabel(cmd);
}

bool RuntimeVulkanRenderer::CreateSwapchainAndComposite(std::string& outError) {
    const auto& vk = loader_.Fn();

    VkSurfaceCapabilitiesKHR caps{};
    if (vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &caps) != VK_SUCCESS) {
        outError = "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed";
        return false;
    }

    uint32_t fmtCount = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmtCount);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, formats.data());
    if (formats.empty()) {
        outError = "No surface formats available";
        return false;
    }

    VkSurfaceFormatKHR chosenFmt = formats[0];
    for (const auto& f : formats) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosenFmt = f;
            break;
        }
    }
    swapchainFormat_ = chosenFmt.format;
    swapchainExtent_ = (caps.currentExtent.width != UINT32_MAX)
                           ? caps.currentExtent
                           : VkExtent2D{width_, height_};

    uint32_t imgCount = std::max(caps.minImageCount + 1u, 2u);
    if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) {
        imgCount = caps.maxImageCount;
    }

    VkSwapchainCreateInfoKHR scInfo{};
    scInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    scInfo.surface = surface_;
    scInfo.minImageCount = imgCount;
    scInfo.imageFormat = chosenFmt.format;
    scInfo.imageColorSpace = chosenFmt.colorSpace;
    scInfo.imageExtent = swapchainExtent_;
    scInfo.imageArrayLayers = 1;
    swapchainSupportsTransferSrc_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    scInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        (swapchainSupportsTransferSrc_ ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    scInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    scInfo.preTransform = caps.currentTransform;
    scInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    scInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    scInfo.clipped = VK_TRUE;

    if (vk.vkCreateSwapchainKHR(device_, &scInfo, nullptr, &swapchain_) != VK_SUCCESS) {
        outError = "vkCreateSwapchainKHR failed";
        return false;
    }

    uint32_t scImgCount = 0;
    vk.vkGetSwapchainImagesKHR(device_, swapchain_, &scImgCount, nullptr);
    swapchainImages_.resize(scImgCount);
    vk.vkGetSwapchainImagesKHR(device_, swapchain_, &scImgCount, swapchainImages_.data());

    // Swapchain render pass (1 color attachment -> PRESENT_SRC_KHR; CLEAR supports pure 2D frames too)
    VkAttachmentDescription colorAtt{};
    colorAtt.format = swapchainFormat_;
    colorAtt.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAtt.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpInfo{};
    rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpInfo.attachmentCount = 1;
    rpInfo.pAttachments = &colorAtt;
    rpInfo.subpassCount = 1;
    rpInfo.pSubpasses = &subpass;
    rpInfo.dependencyCount = 1;
    rpInfo.pDependencies = &dep;
    if (vk.vkCreateRenderPass(device_, &rpInfo, nullptr, &swapchainRenderPass_) != VK_SUCCESS) {
        outError = "vkCreateRenderPass (swapchain composite) failed";
        return false;
    }

    // Compatible LOAD_OP_LOAD render pass for post-HUD 3D sub-viewport overlays (e.g. TalkingHeadModule)
    // SRC: ChromeEngine2.c:238932-238970 (FUN_101cf1c0: renderAfterSprites pass after 2D sprites)
    VkAttachmentDescription overlayColorAtt = colorAtt;
    overlayColorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    overlayColorAtt.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    overlayColorAtt.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkRenderPassCreateInfo overlayRpInfo = rpInfo;
    overlayRpInfo.pAttachments = &overlayColorAtt;
    if (vk.vkCreateRenderPass(device_, &overlayRpInfo, nullptr, &swapchainOverlayRenderPass_) != VK_SUCCESS) {
        outError = "vkCreateRenderPass (swapchain overlay) failed";
        return false;
    }

    swapchainImageViews_.resize(scImgCount);
    swapchainFramebuffers_.resize(scImgCount);
    for (uint32_t i = 0; i < scImgCount; ++i) {
        VkImageViewCreateInfo ivInfo{};
        ivInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivInfo.image = swapchainImages_[i];
        ivInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivInfo.format = swapchainFormat_;
        ivInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivInfo.subresourceRange.levelCount = 1;
        ivInfo.subresourceRange.layerCount = 1;
        if (vk.vkCreateImageView(device_, &ivInfo, nullptr, &swapchainImageViews_[i]) != VK_SUCCESS) {
            outError = "vkCreateImageView (swapchain) failed";
            return false;
        }

        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = swapchainRenderPass_;
        fbInfo.attachmentCount = 1;
        fbInfo.pAttachments = &swapchainImageViews_[i];
        fbInfo.width = swapchainExtent_.width;
        fbInfo.height = swapchainExtent_.height;
        fbInfo.layers = 1;
        if (vk.vkCreateFramebuffer(device_, &fbInfo, nullptr, &swapchainFramebuffers_[i]) != VK_SUCCESS) {
            outError = "vkCreateFramebuffer (swapchain) failed";
            return false;
        }
    }

    // Allocate composite descriptor set (5 combined image samplers: Color, Normals, Depth, GtaoSsgi, Bloom)
    VkDescriptorSetLayoutBinding compBindings[5]{};
    for (uint32_t i = 0; i < 5u; ++i) {
        compBindings[i].binding = i;
        compBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        compBindings[i].descriptorCount = 1;
        compBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo compLayoutInfo{};
    compLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    compLayoutInfo.bindingCount = 5;
    compLayoutInfo.pBindings = compBindings;
    if (vk.vkCreateDescriptorSetLayout(device_, &compLayoutInfo, nullptr, &compositeSetLayout_) != VK_SUCCESS) {
        outError = "vkCreateDescriptorSetLayout (composite) failed";
        return false;
    }

    VkDescriptorSetAllocateInfo dsAlloc{};
    dsAlloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsAlloc.descriptorPool = descriptorPool_;
    dsAlloc.descriptorSetCount = 1;
    dsAlloc.pSetLayouts = &compositeSetLayout_;
    if (vk.vkAllocateDescriptorSets(device_, &dsAlloc, &compositeDescriptorSet_) != VK_SUCCESS) {
        outError = "vkAllocateDescriptorSets (composite) failed";
        return false;
    }
    UpdateCompositeDescriptorSet();

    // Composite pipeline layout & pipeline
    VkDescriptorSetLayout compLayouts[2] = {sceneSetLayout_, compositeSetLayout_};
    VkPipelineLayoutCreateInfo plInfo{};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.setLayoutCount = 2;
    plInfo.pSetLayouts = compLayouts;
    if (vk.vkCreatePipelineLayout(device_, &plInfo, nullptr, &compositePipelineLayout_) != VK_SUCCESS) {
        outError = "vkCreatePipelineLayout (composite) failed";
        return false;
    }

    VkShaderModule vertMod = nullptr;
    VkShaderModule fragMod = nullptr;
    VkShaderModuleCreateInfo smInfo{};
    smInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smInfo.codeSize = sizeof(shaders::kCompositeVertSpv);
    smInfo.pCode = shaders::kCompositeVertSpv;
    if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &vertMod) != VK_SUCCESS) {
        outError = "vkCreateShaderModule (composite.vert) failed";
        return false;
    }
    smInfo.codeSize = sizeof(shaders::kCompositeFragSpv);
    smInfo.pCode = shaders::kCompositeFragSpv;
    if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &fragMod) != VK_SUCCESS) {
        vk.vkDestroyShaderModule(device_, vertMod, nullptr);
        outError = "vkCreateShaderModule (composite.frag) failed";
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertMod;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragMod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo viState{};
    viState.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo iaState{};
    iaState.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iaState.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vpState{};
    vpState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vpState.viewportCount = 1;
    vpState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rsState{};
    rsState.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsState.polygonMode = VK_POLYGON_MODE_FILL;
    rsState.cullMode = VK_CULL_MODE_NONE;
    rsState.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rsState.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo msState{};
    msState.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msState.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cbAtt{};
    cbAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cbState{};
    cbState.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbState.attachmentCount = 1;
    cbState.pAttachments = &cbAtt;

    VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynState{};
    dynState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynState.dynamicStateCount = 2;
    dynState.pDynamicStates = dynStates;

    VkGraphicsPipelineCreateInfo gpInfo{};
    gpInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpInfo.stageCount = 2;
    gpInfo.pStages = stages;
    gpInfo.pVertexInputState = &viState;
    gpInfo.pInputAssemblyState = &iaState;
    gpInfo.pViewportState = &vpState;
    gpInfo.pRasterizationState = &rsState;
    gpInfo.pMultisampleState = &msState;
    gpInfo.pColorBlendState = &cbState;
    gpInfo.pDynamicState = &dynState;
    gpInfo.layout = compositePipelineLayout_;
    gpInfo.renderPass = swapchainRenderPass_;
    gpInfo.subpass = 0;

    const VkResult pipeRes = vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &gpInfo, nullptr, &compositePipeline_);
    VkResult ovPipeRes = VK_SUCCESS;
    if (pipeRes == VK_SUCCESS) {
        // Alpha-blended composite pipeline for transparent post-HUD 3D overlays (CLevelView+0x78 clearColor==0)
        // SRC: ChromeEngine2.c:23648 (FUN_1001f350), ChromeEngine2.c:238932-238970 (FUN_101cf1c0)
        cbAtt.blendEnable = VK_TRUE;
        cbAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cbAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cbAtt.colorBlendOp = VK_BLEND_OP_ADD;
        cbAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cbAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cbAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        ovPipeRes = vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &gpInfo, nullptr, &compositeOverlayPipeline_);
    }
    vk.vkDestroyShaderModule(device_, fragMod, nullptr);
    vk.vkDestroyShaderModule(device_, vertMod, nullptr);
    if (pipeRes != VK_SUCCESS || ovPipeRes != VK_SUCCESS) {
        outError = "vkCreateGraphicsPipelines (composite) failed";
        return false;
    }

    // 2D HUD Overlay Pipeline (RE-013: alpha-blended screen-space quads over swapchain)
    {
        VkPipelineLayoutCreateInfo hudPlInfo{};
        hudPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        hudPlInfo.setLayoutCount = 1;
        hudPlInfo.pSetLayouts = &materialSetLayout_;
        if (vk.vkCreatePipelineLayout(device_, &hudPlInfo, nullptr, &hudPipelineLayout_) != VK_SUCCESS) {
            outError = "vkCreatePipelineLayout (hud2d) failed";
            return false;
        }

        VkShaderModule hudVertMod = nullptr;
        VkShaderModule hudFragMod = nullptr;
        smInfo.codeSize = sizeof(shaders::kHud2dVertSpv);
        smInfo.pCode = shaders::kHud2dVertSpv;
        if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &hudVertMod) != VK_SUCCESS) {
            outError = "vkCreateShaderModule (hud2d.vert) failed";
            return false;
        }
        smInfo.codeSize = sizeof(shaders::kHud2dFragSpv);
        smInfo.pCode = shaders::kHud2dFragSpv;
        if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &hudFragMod) != VK_SUCCESS) {
            vk.vkDestroyShaderModule(device_, hudVertMod, nullptr);
            outError = "vkCreateShaderModule (hud2d.frag) failed";
            return false;
        }

        VkPipelineShaderStageCreateInfo hudStages[2]{};
        hudStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        hudStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        hudStages[0].module = hudVertMod;
        hudStages[0].pName = "main";
        hudStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        hudStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        hudStages[1].module = hudFragMod;
        hudStages[1].pName = "main";

        VkVertexInputBindingDescription hudBinding{};
        hudBinding.binding = 0;
        hudBinding.stride = sizeof(GpuVertex2D);
        hudBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

        // SRC: Data/materials/sprites/mask.mat:8-13 (position + texcoord0 + texcoord1)
        VkVertexInputAttributeDescription hudAttrs[4]{};
        hudAttrs[0].location = 0;
        hudAttrs[0].binding = 0;
        hudAttrs[0].format = VK_FORMAT_R32G32_SFLOAT;
        hudAttrs[0].offset = offsetof(GpuVertex2D, pos);
        hudAttrs[1].location = 1;
        hudAttrs[1].binding = 0;
        hudAttrs[1].format = VK_FORMAT_R32G32_SFLOAT;
        hudAttrs[1].offset = offsetof(GpuVertex2D, uv);
        hudAttrs[2].location = 2;
        hudAttrs[2].binding = 0;
        hudAttrs[2].format = VK_FORMAT_R32G32B32A32_SFLOAT;
        hudAttrs[2].offset = offsetof(GpuVertex2D, color);
        hudAttrs[3].location = 3;
        hudAttrs[3].binding = 0;
        hudAttrs[3].format = VK_FORMAT_R32G32_SFLOAT;
        hudAttrs[3].offset = offsetof(GpuVertex2D, mask_uv);

        VkPipelineVertexInputStateCreateInfo hudVi{};
        hudVi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        hudVi.vertexBindingDescriptionCount = 1;
        hudVi.pVertexBindingDescriptions = &hudBinding;
        hudVi.vertexAttributeDescriptionCount = 4;
        hudVi.pVertexAttributeDescriptions = hudAttrs;

        VkPipelineColorBlendAttachmentState hudBlendAtt{};
        hudBlendAtt.blendEnable = VK_TRUE;
        hudBlendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        hudBlendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        hudBlendAtt.colorBlendOp = VK_BLEND_OP_ADD;
        hudBlendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        hudBlendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        hudBlendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        hudBlendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

        VkPipelineColorBlendStateCreateInfo hudCb{};
        hudCb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        hudCb.attachmentCount = 1;
        hudCb.pAttachments = &hudBlendAtt;

        VkGraphicsPipelineCreateInfo hudGp = gpInfo;
        hudGp.pStages = hudStages;
        hudGp.pVertexInputState = &hudVi;
        hudGp.pColorBlendState = &hudCb;
        hudGp.layout = hudPipelineLayout_;

        const VkResult hudPipeRes = vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &hudGp, nullptr, &hudPipeline_);

        // Additive 2D pipeline (sprite_blend_add_walpha.mat: SRC_ALPHA, ONE)
        VkPipelineColorBlendAttachmentState hudAddAtt = hudBlendAtt;
        hudAddAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        hudAddAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        hudAddAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        hudAddAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo hudAddCb = hudCb;
        hudAddCb.pAttachments = &hudAddAtt;
        VkGraphicsPipelineCreateInfo hudAddGp = hudGp;
        hudAddGp.pColorBlendState = &hudAddCb;
        const VkResult hudAddPipeRes =
            (hudPipeRes == VK_SUCCESS)
                ? vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &hudAddGp, nullptr, &hudAdditivePipeline_)
                : hudPipeRes;

        // Pure additive 2D pipeline (sprite_blend_add.mat / sprite_blend_add_wrap.mat: ONE, ONE)
        VkPipelineColorBlendAttachmentState hudAddOneAtt = hudBlendAtt;
        hudAddOneAtt.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        hudAddOneAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        hudAddOneAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        hudAddOneAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo hudAddOneCb = hudCb;
        hudAddOneCb.pAttachments = &hudAddOneAtt;
        VkGraphicsPipelineCreateInfo hudAddOneGp = hudGp;
        hudAddOneGp.pColorBlendState = &hudAddOneCb;
        const VkResult hudAddOnePipeRes =
            (hudAddPipeRes == VK_SUCCESS)
                ? vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &hudAddOneGp, nullptr, &hudAdditiveOneOnePipeline_)
                : hudAddPipeRes;

        // Multiply 2D pipeline (sprite_blend_mul_wrap.mat / EBlendingModes.S_BLEND_MUL: DST_COLOR, ZERO)
        // SRC: Data/materials/sprites/sprite_blend_mul_wrap.mat:31, JavaChromeEngine/Enums/EBlendingModes.java:26
        VkPipelineColorBlendAttachmentState hudMulAtt = hudBlendAtt;
        hudMulAtt.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        hudMulAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        hudMulAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        hudMulAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo hudMulCb = hudCb;
        hudMulCb.pAttachments = &hudMulAtt;
        VkGraphicsPipelineCreateInfo hudMulGp = hudGp;
        hudMulGp.pColorBlendState = &hudMulCb;
        const VkResult hudMulPipeRes =
            (hudAddOnePipeRes == VK_SUCCESS)
                ? vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &hudMulGp, nullptr, &hudMultiplyPipeline_)
                : hudAddOnePipeRes;

        vk.vkDestroyShaderModule(device_, hudFragMod, nullptr);
        vk.vkDestroyShaderModule(device_, hudVertMod, nullptr);
        if (hudPipeRes != VK_SUCCESS || hudAddPipeRes != VK_SUCCESS ||
            hudAddOnePipeRes != VK_SUCCESS || hudMulPipeRes != VK_SUCCESS) {
            outError = "vkCreateGraphicsPipelines (hud2d) failed";
            return false;
        }

        // Pre-allocate per-frame dynamic host-visible HUD vertex buffers (persistently mapped)
        hudVertexCapacity_ = 8192u * 6u;
        const VkDeviceSize hudBufSize = static_cast<VkDeviceSize>(hudVertexCapacity_) * sizeof(GpuVertex2D);
        for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
            if (!CreateBuffer(hudBufSize,
                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                              hudVertexBuffers_[f],
                              outError)) {
                return false;
            }
            if (vk.vkMapMemory(device_, hudVertexBuffers_[f].memory, 0, hudBufSize, 0, &hudVertexMapped_[f]) != VK_SUCCESS) {
                outError = "vkMapMemory (hud VB persistent) failed";
                return false;
            }
        }
    }

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        if (vk.vkCreateSemaphore(device_, &semInfo, nullptr, &imageAvailableSems_[f]) != VK_SUCCESS) {
            outError = "vkCreateSemaphore (imageAvailable) failed";
            return false;
        }
    }
    swapchainRenderFinishedSems_.assign(swapchainImages_.size(), nullptr);
    swapchainImagesInFlight_.assign(swapchainImages_.size(), nullptr);
    for (size_t i = 0; i < swapchainImages_.size(); ++i) {
        if (vk.vkCreateSemaphore(device_, &semInfo, nullptr, &swapchainRenderFinishedSems_[i]) != VK_SUCCESS) {
            outError = "vkCreateSemaphore (renderFinished) failed";
            return false;
        }
    }

    return true;
}

void RuntimeVulkanRenderer::DestroySwapchainImagesAndViews() {
    const auto& vk = loader_.Fn();
    if (device_ == nullptr) {
        return;
    }
    for (VkSemaphore sem : swapchainRenderFinishedSems_) {
        if (sem) vk.vkDestroySemaphore(device_, sem, nullptr);
    }
    swapchainRenderFinishedSems_.clear();
    swapchainImagesInFlight_.clear();
    for (VkFramebuffer fb : swapchainFramebuffers_) {
        if (fb) vk.vkDestroyFramebuffer(device_, fb, nullptr);
    }
    swapchainFramebuffers_.clear();
    for (VkImageView iv : swapchainImageViews_) {
        if (iv) vk.vkDestroyImageView(device_, iv, nullptr);
    }
    swapchainImageViews_.clear();
    swapchainImages_.clear();
}

void RuntimeVulkanRenderer::UpdateCompositeDescriptorSet() {
    if (device_ == nullptr || compositeDescriptorSet_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    VkImageView gtaoView = (gtaoSsgiBlur_.view != nullptr) ? gtaoSsgiBlur_.view : offscreenColor_.view;
    VkImageView bloomView = (bloomMips_[0].view != nullptr) ? bloomMips_[0].view : offscreenColor_.view;
    VkDescriptorImageInfo compImgs[5]{};
    compImgs[0] = {samplerClamp_, offscreenColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    compImgs[1] = {samplerClamp_, offscreenNormals_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    compImgs[2] = {samplerClamp_, offscreenDepth_.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    compImgs[3] = {samplerClamp_, gtaoView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    compImgs[4] = {samplerClamp_, bloomView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};

    VkWriteDescriptorSet compWrites[5]{};
    for (uint32_t i = 0; i < 5u; ++i) {
        compWrites[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        compWrites[i].dstSet = compositeDescriptorSet_;
        compWrites[i].dstBinding = i;
        compWrites[i].descriptorCount = 1;
        compWrites[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        compWrites[i].pImageInfo = &compImgs[i];
    }
    vk.vkUpdateDescriptorSets(device_, 5, compWrites, 0, nullptr);
}

bool RuntimeVulkanRenderer::Resize(uint32_t width, uint32_t height, std::string& outError) {
    if (device_ == nullptr) {
        outError = "RuntimeVulkanRenderer::Resize called before initialization";
        return false;
    }
    if (surface_ == nullptr) {
        return true;
    }
    if (width == 0 || height == 0) {
        // Window is minimized; defer swapchain recreation until restored.
        return true;
    }
    return RecreateSwapchainAndOffscreen(width, height, outError);
}

bool RuntimeVulkanRenderer::RecreateSwapchainAndOffscreen(uint32_t requestedWidth,
                                                          uint32_t requestedHeight,
                                                          std::string& outError) {
    if (device_ == nullptr || surface_ == nullptr) {
        return false;
    }
    const auto& vk = loader_.Fn();

    VkSurfaceCapabilitiesKHR caps{};
    if (vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &caps) != VK_SUCCESS) {
        outError = "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed during resize";
        return false;
    }

    VkExtent2D newExtent{};
    if (caps.currentExtent.width != UINT32_MAX) {
        newExtent = caps.currentExtent;
    } else {
        newExtent.width = std::clamp(requestedWidth, caps.minImageExtent.width, caps.maxImageExtent.width);
        newExtent.height = std::clamp(requestedHeight, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (newExtent.width == 0 || newExtent.height == 0) {
        return true;
    }

    vk.vkDeviceWaitIdle(device_);
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        frameSlotInFlight_[f] = false;
    }

    DestroySwapchainImagesAndViews();
    if (swapchain_ != nullptr) {
        vk.vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = nullptr;
    }

    if (offscreenFramebuffer_ != nullptr) {
        vk.vkDestroyFramebuffer(device_, offscreenFramebuffer_, nullptr);
        offscreenFramebuffer_ = nullptr;
    }
    DestroyImage(offscreenDepth_);
    DestroyImage(offscreenNormals_);
    DestroyImage(offscreenColor_);
    DestroyPostProcessTargetsAndFramebuffers();

    width_ = newExtent.width;
    height_ = newExtent.height;
    swapchainExtent_ = newExtent;

    if (!CreateOffscreenTargets(outError)) {
        return false;
    }

    VkImageView fbViews[3] = {offscreenColor_.view, offscreenNormals_.view, offscreenDepth_.view};
    VkFramebufferCreateInfo offFbInfo{};
    offFbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    offFbInfo.renderPass = offscreenRenderPass_;
    offFbInfo.attachmentCount = 3;
    offFbInfo.pAttachments = fbViews;
    offFbInfo.width = width_;
    offFbInfo.height = height_;
    offFbInfo.layers = 1;
    if (vk.vkCreateFramebuffer(device_, &offFbInfo, nullptr, &offscreenFramebuffer_) != VK_SUCCESS) {
        outError = "vkCreateFramebuffer (offscreen MRT resize) failed";
        return false;
    }
    if (!CreatePostProcessTargetsAndFramebuffers(outError)) {
        return false;
    }
    UpdatePostProcessDescriptorSets();
    UpdateCompositeDescriptorSet();

    uint32_t fmtCount = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmtCount);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, formats.data());
    if (formats.empty()) {
        outError = "No surface formats available during resize";
        return false;
    }
    VkSurfaceFormatKHR chosenFmt = formats[0];
    for (const auto& f : formats) {
        if (f.format == swapchainFormat_) {
            chosenFmt = f;
            break;
        }
    }

    uint32_t imgCount = std::max(caps.minImageCount + 1u, 2u);
    if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) {
        imgCount = caps.maxImageCount;
    }

    VkSwapchainCreateInfoKHR scInfo{};
    scInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    scInfo.surface = surface_;
    scInfo.minImageCount = imgCount;
    scInfo.imageFormat = chosenFmt.format;
    scInfo.imageColorSpace = chosenFmt.colorSpace;
    scInfo.imageExtent = swapchainExtent_;
    scInfo.imageArrayLayers = 1;
    swapchainSupportsTransferSrc_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    scInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        (swapchainSupportsTransferSrc_ ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    scInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    scInfo.preTransform = caps.currentTransform;
    scInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    scInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    scInfo.clipped = VK_TRUE;

    if (vk.vkCreateSwapchainKHR(device_, &scInfo, nullptr, &swapchain_) != VK_SUCCESS) {
        outError = "vkCreateSwapchainKHR (resize) failed";
        return false;
    }

    uint32_t scImgCount = 0;
    vk.vkGetSwapchainImagesKHR(device_, swapchain_, &scImgCount, nullptr);
    swapchainImages_.resize(scImgCount);
    vk.vkGetSwapchainImagesKHR(device_, swapchain_, &scImgCount, swapchainImages_.data());

    swapchainImageViews_.resize(scImgCount);
    swapchainFramebuffers_.resize(scImgCount);
    for (uint32_t i = 0; i < scImgCount; ++i) {
        VkImageViewCreateInfo ivInfo{};
        ivInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivInfo.image = swapchainImages_[i];
        ivInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivInfo.format = swapchainFormat_;
        ivInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivInfo.subresourceRange.levelCount = 1;
        ivInfo.subresourceRange.layerCount = 1;
        if (vk.vkCreateImageView(device_, &ivInfo, nullptr, &swapchainImageViews_[i]) != VK_SUCCESS) {
            outError = "vkCreateImageView (swapchain resize) failed";
            return false;
        }

        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = swapchainRenderPass_;
        fbInfo.attachmentCount = 1;
        fbInfo.pAttachments = &swapchainImageViews_[i];
        fbInfo.width = swapchainExtent_.width;
        fbInfo.height = swapchainExtent_.height;
        fbInfo.layers = 1;
        if (vk.vkCreateFramebuffer(device_, &fbInfo, nullptr, &swapchainFramebuffers_[i]) != VK_SUCCESS) {
            outError = "vkCreateFramebuffer (swapchain resize) failed";
            return false;
        }
    }

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        if (imageAvailableSems_[f]) {
            vk.vkDestroySemaphore(device_, imageAvailableSems_[f], nullptr);
            imageAvailableSems_[f] = nullptr;
        }
        if (vk.vkCreateSemaphore(device_, &semInfo, nullptr, &imageAvailableSems_[f]) != VK_SUCCESS) {
            outError = "vkCreateSemaphore (imageAvailable resize) failed";
            return false;
        }
    }
    swapchainRenderFinishedSems_.assign(scImgCount, nullptr);
    swapchainImagesInFlight_.assign(scImgCount, nullptr);
    for (uint32_t i = 0; i < scImgCount; ++i) {
        if (vk.vkCreateSemaphore(device_, &semInfo, nullptr, &swapchainRenderFinishedSems_[i]) != VK_SUCCESS) {
            outError = "vkCreateSemaphore (renderFinished resize) failed";
            return false;
        }
    }

    return true;
}

void RuntimeVulkanRenderer::BuildHud2DBatches(const std::vector<VulkanHudQuad>& quads,
                                              float coordWidth,
                                              float coordHeight,
                                              bool extendFullscreenEdges,
                                              std::vector<HudBatch>& outBatches,
                                              uint32_t baseVertex,
                                              uint32_t* outNextVertex) {
    outBatches.clear();
    if (outNextVertex) *outNextVertex = baseVertex;
    void* hudMapped = hudVertexMapped_[currentFrame_];
    if (quads.empty() || hudPipeline_ == nullptr || hudMapped == nullptr || baseVertex >= hudVertexCapacity_) {
        return;
    }
    const float swapW = static_cast<float>(std::max<uint32_t>(1u, swapchainExtent_.width));
    const float swapH = static_cast<float>(std::max<uint32_t>(1u, swapchainExtent_.height));
    const float refW = (coordWidth > 0.0f) ? coordWidth : swapW;
    const float refH = (coordHeight > 0.0f) ? coordHeight : swapH;
    // Aspect-preserving 4:3 UI/HUD projection into swapchain pixels (matches 3D Hor+ 4:3 FOV FUN_102a3220)
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:322-358 (CalculatePos/CalculateSize),
    //      ChromeEngine2.c:117980-118290 (CSprite::SetupRendering), 476956-476969 (FUN_102a3220)
    const HudAspectRect uiRect = ComputeAspectPreservingHudRect(swapW, swapH);
    const float scaleX = (refW > 0.0f) ? (uiRect.w / refW) : 0.0f;
    const float scaleY = (refH > 0.0f) ? (uiRect.h / refH) : 0.0f;
    const float invSwapW = 2.0f / swapW;
    const float invSwapH = 2.0f / swapH;

    const uint32_t remainingVerts = hudVertexCapacity_ - baseVertex;
    const size_t maxQuads = static_cast<size_t>(remainingVerts) / 6u;
    const size_t mapQuads = std::min(quads.size() * 3u, maxQuads);
    if (mapQuads == 0) {
        return;
    }

    const uint32_t maxVerts = baseVertex + static_cast<uint32_t>(mapQuads * 6u);
    auto* dst = static_cast<GpuVertex2D*>(hudMapped);
    uint32_t vertCursor = baseVertex;

    auto emitScreenQuad = [&](float sx0, float sy0, float sx1, float sy1,
                              float u0, float v0, float u1, float v1,
                              bool rotated, float pivotSx, float pivotSy, float cosA, float sinA,
                              const VulkanHudQuad& q) {
        if (vertCursor + 6u > maxVerts) {
            return;
        }
        const float corners[4][2] = {
            {sx0, sy0},
            {sx1, sy0},
            {sx1, sy1},
            {sx0, sy1},
        };
        const float uvs[4][2] = {
            {u0, v0},
            {u1, v0},
            {u1, v1},
            {u0, v1},
        };

        GpuVertex2D v[4]{};
        for (int c = 0; c < 4; ++c) {
            float px = corners[c][0];
            float py = corners[c][1];
            if (rotated) {
                const float dx = px - pivotSx;
                const float dy = py - pivotSy;
                px = pivotSx + dx * cosA - dy * sinA;
                py = pivotSy + dx * sinA + dy * cosA;
            }
            v[c].pos[0] = px * invSwapW - 1.0f;
            v[c].pos[1] = py * invSwapH - 1.0f;
            v[c].uv[0] = uvs[c][0];
            v[c].uv[1] = uvs[c][1];
            v[c].color[0] = q.r;
            v[c].color[1] = q.g;
            v[c].color[2] = q.b;
            v[c].color[3] = q.a;
            if (q.has_mask) {
                v[c].mask_uv[0] = q.mask_uv[c][0];
                v[c].mask_uv[1] = q.mask_uv[c][1];
            } else {
                v[c].mask_uv[0] = 0.0f;
                v[c].mask_uv[1] = 0.0f;
            }
        }

        dst[vertCursor + 0] = v[0];
        dst[vertCursor + 1] = v[1];
        dst[vertCursor + 2] = v[2];
        dst[vertCursor + 3] = v[0];
        dst[vertCursor + 4] = v[2];
        dst[vertCursor + 5] = v[3];

        if (!outBatches.empty() &&
            outBatches.back().material_binding == q.material_binding &&
            outBatches.back().additive_blend == q.additive_blend &&
            outBatches.back().additive_one_one == q.additive_one_one &&
            outBatches.back().multiply_blend == q.multiply_blend) {
            outBatches.back().vertex_count += 6u;
        } else {
            outBatches.push_back({q.material_binding, vertCursor, 6u, q.additive_blend, q.additive_one_one, q.multiply_blend});
        }
        vertCursor += 6u;
    };

    for (size_t i = 0; i < quads.size(); ++i) {
        if (vertCursor + 6u > maxVerts) {
            break;
        }
        const auto& q = quads[i];
        // Skip out-of-range or released material descriptor sets so vkCmdBindDescriptorSets never receives VK_NULL_HANDLE.
        // SRC: ChromeEngine2.c:117810-117845 (FUN_100fea00 CSprite::Render skips unbound textures/fonts)
        if (!IsMaterialBindingValid(q.material_binding)) continue;

        const bool rotated = (std::fabs(q.angle_rad) > 1e-6f);
        const float cosA = rotated ? std::cos(q.angle_rad) : 1.0f;
        const float sinA = rotated ? std::sin(q.angle_rad) : 0.0f;

        // Fullscreen 4:3 background artwork (e.g. menu/loading backgrounds): aspect-preserving cover fill
        // spanning 0..swapW edge-to-edge, top-aligned cropping bottom on widescreen (or center-cropping sides on <4:3).
        // Ensures zero pillarbox black bars and full occlusion of Pass 0 sub-viewports (TalkingHeadModule).
        // SRC: ChromeEngine2.c:238867-238930 (FUN_101cf1c0), Data/Menu/ChromeMenuBackground.scr:380-393,
        //      Data/Menu/ChromeLoadingScreen.scr:21-34, JavaChromeGame/HUD/HUDCompNiunia.java:400-423
        if (!rotated && !q.has_mask && q.anchor_x == HudAnchorX::Center &&
            q.fullscreen_mode == HudFullscreenMode::CoverTopCropBottom &&
            q.x0 <= 1.0f && q.x1 >= refW - 1.0f && q.y0 <= 1.0f && q.y1 >= refH - 1.0f) {
            const HudCoverQuad cover = ComputeFullscreenTopCoverQuad(swapW, swapH, q.u0, q.v0, q.u1, q.v1);
            emitScreenQuad(cover.sx0, cover.sy0, cover.sx1, cover.sy1,
                           cover.u0, cover.v0, cover.u1, cover.v1,
                           false, 0.0f, 0.0f, 1.0f, 0.0f, q);
            continue;
        }

        // Full-width horizontal progress bar (e.g. ChromeMenuModule.cProgressBar at bottom edge):
        // map virtual X [0..refW] directly across [0..swapW] so progress sweeps edge-to-edge on widescreen.
        // SRC: JavaChromeGame/ChromeMenuModule.java:227-235,420-428,
        //      ChromeEngine2.c:242603-242628 (FUN_101d4660: CLoadingProgress OnLoadingProgress)
        if (!rotated && !q.has_mask && q.fullscreen_mode == HudFullscreenMode::StretchFullWidth) {
            const float sx0 = MapFullWidthSpanX(q.x0, refW, swapW);
            const float sx1 = MapFullWidthSpanX(q.x1, refW, swapW);
            const float sy0 = uiRect.y + q.y0 * scaleY;
            const float sy1 = uiRect.y + q.y1 * scaleY;
            emitScreenQuad(sx0, sy0, sx1, sy1, q.u0, q.v0, q.u1, q.v1,
                           false, 0.0f, 0.0f, 1.0f, 0.0f, q);
            continue;
        }

        const float baseX = HudAnchorOffsetX(q.anchor_x, uiRect);
        const float sx0 = baseX + q.x0 * scaleX;
        const float sy0 = uiRect.y + q.y0 * scaleY;
        const float sx1 = baseX + q.x1 * scaleX;
        const float sy1 = uiRect.y + q.y1 * scaleY;
        const float pivotSx = baseX + q.pivot_x * scaleX;
        const float pivotSy = uiRect.y + q.pivot_y * scaleY;

        emitScreenQuad(sx0, sy0, sx1, sy1, q.u0, q.v0, q.u1, q.v1,
                       rotated, pivotSx, pivotSy, cosA, sinA, q);

        // Extend full-width horizontal strips (cutscene letterbox bars, fade-to-black, sniper scope, binoculars,
        // uniform menu dims, 2:1 splash logos with solid borders) across widescreen pillarbox edges, and
        // full-height vertical strips across 5:4 letterbox edges. Never extend AVI videos (Fit4x3NoExtend).
        const bool wantExtendEdges =
            (q.fullscreen_mode == HudFullscreenMode::ExtendEdges) ||
            (extendFullscreenEdges && q.fullscreen_mode != HudFullscreenMode::Fit4x3NoExtend);
        if (wantExtendEdges && !rotated && !q.has_mask && q.anchor_x == HudAnchorX::Center) {
            const bool fullWidth = (q.x0 <= 1.0f && q.x1 >= refW - 1.0f);
            const bool fullHeight = (q.y0 <= 1.0f && q.y1 >= refH - 1.0f);
            if (fullWidth && uiRect.x > 0.5f) {
                emitScreenQuad(0.0f, sy0, uiRect.x, sy1,
                               q.u0, q.v0, q.u0, q.v1, false, 0.0f, 0.0f, 1.0f, 0.0f, q);
                emitScreenQuad(uiRect.x + uiRect.w, sy0, swapW, sy1,
                               q.u1, q.v0, q.u1, q.v1, false, 0.0f, 0.0f, 1.0f, 0.0f, q);
            }
            if (fullHeight && uiRect.y > 0.5f) {
                emitScreenQuad(sx0, 0.0f, sx1, uiRect.y,
                               q.u0, q.v0, q.u1, q.v0, false, 0.0f, 0.0f, 1.0f, 0.0f, q);
                emitScreenQuad(sx0, uiRect.y + uiRect.h, sx1, swapH,
                               q.u0, q.v1, q.u1, q.v1, false, 0.0f, 0.0f, 1.0f, 0.0f, q);
            }
        }
    }
    if (outNextVertex) *outNextVertex = vertCursor;
}

void RuntimeVulkanRenderer::RecordHud2DBatches(VkCommandBuffer cmd, const std::vector<HudBatch>& batches) {
    if (batches.empty() || hudPipeline_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    const VkDeviceSize vbOffset = 0;
    vk.vkCmdBindVertexBuffers(cmd, 0, 1, &hudVertexBuffers_[currentFrame_].buffer, &vbOffset);

    VkPipeline boundPipeline = nullptr;
    for (const auto& batch : batches) {
        VkPipeline targetPipe = hudPipeline_;
        if (batch.multiply_blend && hudMultiplyPipeline_ != nullptr) {
            targetPipe = hudMultiplyPipeline_;
        } else if (batch.additive_one_one && hudAdditiveOneOnePipeline_ != nullptr) {
            targetPipe = hudAdditiveOneOnePipeline_;
        } else if (batch.additive_blend && hudAdditivePipeline_ != nullptr) {
            targetPipe = hudAdditivePipeline_;
        }
        if (targetPipe != boundPipeline) {
            vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, targetPipe);
            boundPipeline = targetPipe;
        }
        VkDescriptorSet ds = (batch.material_binding < materialSets_.size())
                                 ? materialSets_[batch.material_binding]
                                 : nullptr;
        if (ds == nullptr) {
            continue;
        }
        vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hudPipelineLayout_,
                                   0, 1, &ds, 0, nullptr);
        vk.vkCmdDraw(cmd, batch.vertex_count, 1, batch.first_vertex, 0);
        ++framePerf_.hudDrawCalls;
    }
}

void RuntimeVulkanRenderer::FillGraphicsParamsUbo(GpuSceneUniforms& ubo, bool dynamicMode) const {
    const auto& p = gfxParams_;
    // fx_params[0]: (gtaoScale, gtaoMinFloor, ssgiEmissiveGain, ssgiIntensity)
    ubo.fx_params[0][0] = p.enableGtao ? (std::clamp(p.gtaoStrength, 0.0f, 3.0f) * (2.0f / 8.0f)) : 0.0f;
    ubo.fx_params[0][1] = p.enableGtao ? std::clamp(p.gtaoMinFloor, 0.05f, 1.0f) : 1.0f;
    ubo.fx_params[0][2] = p.enableSsgi ? std::clamp(p.ssgiEmissiveGain, 0.0f, 4.0f) : 0.0f;
    ubo.fx_params[0][3] = p.enableSsgi ? std::clamp(p.ssgiIntensity, 0.0f, 3.0f) : 0.0f;
    // fx_params[1]: (bloomIntensity, emissiveHdrBoost, specularIntensity, localShadowFloor)
    ubo.fx_params[1][0] = p.enableBloom ? std::clamp(p.bloomIntensity, 0.0f, 1.5f) : 0.0f;
    ubo.fx_params[1][1] = std::clamp(p.emissiveHdrBoost, 1.0f, 4.0f);
    ubo.fx_params[1][2] = p.enableSpecular ? std::clamp(p.specularIntensity, 0.0f, 3.0f) : 0.0f;
    ubo.fx_params[1][3] = std::clamp(p.localShadowFloor, 0.0f, 0.60f);
    // fx_params[2]: (bldgShadowFloor, exposure, toneMapMode, depthVisMaxCm)
    ubo.fx_params[2][0] = std::clamp(p.bldgShadowFloor, 0.40f, 1.0f);
    ubo.fx_params[2][1] = std::clamp(p.exposure, 0.50f, 2.0f);
    ubo.fx_params[2][2] = static_cast<float>(static_cast<uint8_t>(p.toneMapMode));
    ubo.fx_params[2][3] = std::clamp(p.depthVisMaxCm, 400.0f, 20000.0f);
    // fx_params[3]: (debugView, splitScreenEnabled, splitPosition, csmEnabled)
    ubo.fx_params[3][0] = static_cast<float>(static_cast<uint8_t>(p.debugView));
    ubo.fx_params[3][1] = p.splitScreen ? 1.0f : 0.0f;
    ubo.fx_params[3][2] = std::clamp(p.splitPosition, 0.05f, 0.95f);
    ubo.fx_params[3][3] = (dynamicMode && p.enableSunCsm) ? 1.0f : 0.0f;
    // Combine game gamma ramp with live studio gamma multiplier (Dynamic mode only; Static DX8 keeps exact FUN_101d6a10 ramp)
    // SRC: ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp)
    const float effectiveGamma =
        dynamicMode ? std::clamp(gammaExponent_ * std::clamp(p.userGamma, 0.50f, 2.20f), 0.10f, 8.0f)
                    : gammaExponent_;
    ubo.dyn_light_meta[2] = effectiveGamma;
    ubo.dyn_light_meta[3] = dynamicMode ? 1.0f : 0.0f;
    if (dynamicMode) {
        ubo.sun_shadow_params[0] = std::clamp(p.sunShadowStrength, 0.0f, 1.0f);
    }
}

void RuntimeVulkanRenderer::BuildScreenSpaceQuads(const std::vector<VulkanHudQuad>& quads,
                                                  std::vector<HudBatch>& outBatches,
                                                  uint32_t baseVertex,
                                                  uint32_t* outNextVertex) {
    outBatches.clear();
    if (outNextVertex) *outNextVertex = baseVertex;
    void* hudMapped = hudVertexMapped_[currentFrame_];
    if (quads.empty() || hudPipeline_ == nullptr || hudMapped == nullptr || baseVertex >= hudVertexCapacity_) {
        return;
    }
    const float swapW = static_cast<float>(std::max<uint32_t>(1u, swapchainExtent_.width));
    const float swapH = static_cast<float>(std::max<uint32_t>(1u, swapchainExtent_.height));
    const float invSwapW = 2.0f / swapW;
    const float invSwapH = 2.0f / swapH;

    const uint32_t remainingVerts = hudVertexCapacity_ - baseVertex;
    const size_t maxQuads = static_cast<size_t>(remainingVerts) / 6u;
    const size_t count = std::min(quads.size(), maxQuads);
    if (count == 0) return;

    auto* dst = static_cast<GpuVertex2D*>(hudMapped);
    uint32_t vertCursor = baseVertex;

    for (size_t i = 0; i < count; ++i) {
        const auto& q = quads[i];
        const float corners[4][2] = {{q.x0, q.y0}, {q.x1, q.y0}, {q.x1, q.y1}, {q.x0, q.y1}};
        const float uvs[4][2] = {{q.u0, q.v0}, {q.u1, q.v0}, {q.u1, q.v1}, {q.u0, q.v1}};
        GpuVertex2D v[4]{};
        for (int c = 0; c < 4; ++c) {
            v[c].pos[0] = corners[c][0] * invSwapW - 1.0f;
            v[c].pos[1] = corners[c][1] * invSwapH - 1.0f;
            v[c].uv[0] = uvs[c][0];
            v[c].uv[1] = uvs[c][1];
            v[c].color[0] = q.r;
            v[c].color[1] = q.g;
            v[c].color[2] = q.b;
            v[c].color[3] = q.a;
        }
        const uint32_t firstV = vertCursor;
        dst[vertCursor++] = v[0];
        dst[vertCursor++] = v[1];
        dst[vertCursor++] = v[2];
        dst[vertCursor++] = v[0];
        dst[vertCursor++] = v[2];
        dst[vertCursor++] = v[3];

        const uint32_t binding = (q.material_binding < materialSets_.size()) ? q.material_binding : whiteMaterialBinding_;
        if (!outBatches.empty() &&
            outBatches.back().material_binding == binding &&
            !outBatches.back().additive_blend &&
            !outBatches.back().additive_one_one &&
            !outBatches.back().multiply_blend) {
            outBatches.back().vertex_count += 6u;
        } else {
            outBatches.push_back({binding, firstV, 6u, false, false, false});
        }
    }
    if (outNextVertex) *outNextVertex = vertCursor;
}

void RuntimeVulkanRenderer::EnsureCurrentFrameSlotIdle() {
    if (!device_ || !frameSlotInFlight_[currentFrame_]) {
        return;
    }
    const auto& vk = loader_.Fn();
    const auto t0 = std::chrono::steady_clock::now();
    vk.vkWaitForFences(device_, 1, &renderFences_[currentFrame_], VK_TRUE, UINT64_MAX);
    const auto t1 = std::chrono::steady_clock::now();
    framePerf_.waitFenceMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
    frameSlotInFlight_[currentFrame_] = false;
    for (VkFence& f : swapchainImagesInFlight_) {
        if (f == renderFences_[currentFrame_]) {
            f = nullptr;
        }
    }
}

void RuntimeVulkanRenderer::WaitForSwapchainImageInFlight(uint32_t imageIndex) {
    if (!device_ || imageIndex >= swapchainImagesInFlight_.size()) {
        return;
    }
    VkFence inFlightFence = swapchainImagesInFlight_[imageIndex];
    if (inFlightFence == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    const auto t0 = std::chrono::steady_clock::now();
    vk.vkWaitForFences(device_, 1, &inFlightFence, VK_TRUE, UINT64_MAX);
    const auto t1 = std::chrono::steady_clock::now();
    framePerf_.waitFenceMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        if (renderFences_[f] == inFlightFence) {
            frameSlotInFlight_[f] = false;
        }
    }
    for (VkFence& f : swapchainImagesInFlight_) {
        if (f == inFlightFence) {
            f = nullptr;
        }
    }
}

bool RuntimeVulkanRenderer::RenderOffscreenFrame(const GpuSceneUniforms& uniforms,
                                                 const std::vector<VulkanDrawItem>& drawItems,
                                                 std::string& outError) {
    const auto& vk = loader_.Fn();

    GpuSceneUniforms frameUbo = uniforms;
    const bool dynamicSun = (lightingMode_ == LightingMode::Dynamic);
    float cascadeTexelWorld[kSunShadowCascadeCount]{};
    std::vector<LocalShadowSlotInfo> localShadowSlots;
    if (dynamicSun) {
        PrepareDynamicShadowUniforms(frameUbo, cascadeTexelWorld, localShadowSlots);
        if (!gfxParams_.enableLocalShadows) {
            InvalidateLocalShadowCache();
        }
    } else {
        InvalidateLocalShadowCache();
        frameUbo.sun_shadow_params[3] = 0.0f;
        for (uint32_t i = 0; i < kMaxSceneDynamicLights; ++i) {
            frameUbo.dyn_light_extra[i][1] = 0.0f;
        }
    }
    FillGraphicsParamsUbo(frameUbo, dynamicSun);

    // Update scene UBO for active frame slot
    EnsureCurrentFrameSlotIdle();
    const uint32_t slot = currentFrame_;
    VkCommandBuffer cmd = renderCmds_[slot];
    VkFence fence = renderFences_[slot];
    if (sceneUboMapped_[slot] == nullptr) {
        outError = "Scene UBO persistent mapping is null";
        return false;
    }
    std::memcpy(sceneUboMapped_[slot], &frameUbo, sizeof(GpuSceneUniforms));

    vk.vkResetFences(device_, 1, &fence);
    vk.vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk.vkBeginCommandBuffer(cmd, &beginInfo) != VK_SUCCESS) {
        outError = "vkBeginCommandBuffer failed";
        return false;
    }

    const bool runSunShadows = dynamicSun && gfxParams_.enableSunCsm && frameUbo.dyn_light_meta[1] <= 0.5f;
    const bool runLocalShadows = dynamicSun && gfxParams_.enableLocalShadows && !localShadowSlots.empty();
    if (runSunShadows || runLocalShadows) {
        CollectShadowCasters(frameUbo, drawItems);
    }
    if (runSunShadows) {
        RecordShadowPass(cmd, frameUbo, cascadeTexelWorld);
    }
    if (runLocalShadows) {
        RecordLocalShadowPass(cmd, frameUbo, localShadowSlots);
    }
    RecordOffscreenPass(cmd, frameUbo, drawItems);
    const bool needsPostForDebug = (gfxParams_.debugView == GraphicsDebugView::Gtao ||
                                    gfxParams_.debugView == GraphicsDebugView::Ssgi ||
                                    gfxParams_.debugView == GraphicsDebugView::Bloom ||
                                    gfxParams_.debugView == GraphicsDebugView::DepthPlusFx);
    if (dynamicSun || needsPostForDebug) {
        RecordPostProcessPasses(cmd);
    }

    if (vk.vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        outError = "vkEndCommandBuffer failed";
        return false;
    }

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;

    if (vk.vkQueueSubmit(graphicsQueue_, 1, &submit, fence) != VK_SUCCESS) {
        outError = "vkQueueSubmit (offscreen frame) failed";
        return false;
    }
    if (vk.vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        outError = "vkWaitForFences failed";
        return false;
    }
    frameSlotInFlight_[slot] = false;
    currentFrame_ = (currentFrame_ + 1u) % kMaxFramesInFlight;
    ++frameCounter_;

    return true;
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  std::string& outError) {
    static const std::vector<VulkanHudQuad> kEmptyHud;
    return RenderAndPresentFrame(uniforms, drawItems, kEmptyHud, outError);
}

void RuntimeVulkanRenderer::RecordOverlay3DViews(VkCommandBuffer cmd,
                                                 uint32_t imageIndex,
                                                 const std::vector<VulkanOverlay3DView>& overlayViews) {
    // SRC: ChromeEngine2.c:20146-20165 (FUN_1001a5f0 CLevel::Render), 24332-24340 (FUN_1001fdd0 CLevelView viewport),
    //      238879-238970 (FUN_101cf1c0 CGame::Render pass 0 & pass 1 renderAfterSprites)
    if (overlayViews.empty() || swapchainOverlayRenderPass_ == nullptr || loader_.Fn().vkCmdUpdateBuffer == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    VkDescriptorSet compSets[2] = {sceneDescriptorSets_[currentFrame_], compositeDescriptorSet_};
    for (const auto& ov : overlayViews) {
        if (ov.drawItems.empty() || ov.vpW < 1.0f || ov.vpH < 1.0f) {
            continue;
        }
        const float clampedX0 = std::clamp(ov.vpX, 0.0f, static_cast<float>(swapchainExtent_.width));
        const float clampedY0 = std::clamp(ov.vpY, 0.0f, static_cast<float>(swapchainExtent_.height));
        const float clampedX1 = std::clamp(ov.vpX + ov.vpW, 0.0f, static_cast<float>(swapchainExtent_.width));
        const float clampedY1 = std::clamp(ov.vpY + ov.vpH, 0.0f, static_cast<float>(swapchainExtent_.height));
        const uint32_t scW = static_cast<uint32_t>(std::max(0.0f, clampedX1 - clampedX0));
        const uint32_t scH = static_cast<uint32_t>(std::max(0.0f, clampedY1 - clampedY0));
        if (scW == 0 || scH == 0) {
            continue;
        }

        GpuSceneUniforms ovUbo = ov.uniforms;
        ovUbo.dyn_light_meta[2] = gammaExponent_;
        ovUbo.dyn_light_meta[3] = 0.0f; // Disable full-screen GTAO/SSGI/Bloom on 3D sub-viewport overlays
        ovUbo.sun_shadow_params[3] = 0.0f; // Disable main-scene CSM shadows on 3D sub-viewport overlays
        for (uint32_t i = 0; i < kMaxSceneDynamicLights; ++i) {
            ovUbo.dyn_light_extra[i][1] = 0.0f; // Disable main-scene local Omni/Spot shadow slots
        }
        ovUbo.fx_params[3][0] = 0.0f; // Force Final view (no debug view / split screen on sub-viewports)
        ovUbo.fx_params[3][1] = 0.0f;
        vk.vkCmdUpdateBuffer(cmd, sceneUboBuffers_[currentFrame_].buffer, 0, sizeof(GpuSceneUniforms), &ovUbo);
        struct VkMemoryBarrierCompat {
            uint32_t sType;
            const void* pNext;
            VkAccessFlags srcAccessMask;
            VkAccessFlags dstAccessMask;
        };
        // Vulkan 1.0 spec: VK_STRUCTURE_TYPE_MEMORY_BARRIER = 46, VK_ACCESS_UNIFORM_READ_BIT = 0x00000008
        VkMemoryBarrierCompat memBarrier{46u, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, 0x00000008u};
        vk.vkCmdPipelineBarrier(cmd,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                0, 1, &memBarrier, 0, nullptr, 0, nullptr);

        BeginDebugLabel(cmd, "Overlay3D", 0.8f, 0.4f, 0.9f);
        RecordOffscreenPass(cmd, ov.uniforms, ov.drawItems, ov.transparentBackground);

        VkRenderPassBeginInfo ovRp{};
        ovRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        ovRp.renderPass = swapchainOverlayRenderPass_;
        ovRp.framebuffer = swapchainFramebuffers_[imageIndex];
        ovRp.renderArea.offset = {static_cast<int32_t>(clampedX0), static_cast<int32_t>(clampedY0)};
        ovRp.renderArea.extent = {scW, scH};
        vk.vkCmdBeginRenderPass(cmd, &ovRp, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport ovVp{ov.vpX, ov.vpY, ov.vpW, ov.vpH, 0.0f, 1.0f};
        vk.vkCmdSetViewport(cmd, 0, 1, &ovVp);
        VkRect2D ovSc{{static_cast<int32_t>(clampedX0), static_cast<int32_t>(clampedY0)}, {scW, scH}};
        vk.vkCmdSetScissor(cmd, 0, 1, &ovSc);

        VkPipeline ovPipe = (ov.transparentBackground && compositeOverlayPipeline_ != nullptr)
                                ? compositeOverlayPipeline_
                                : compositePipeline_;
        vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ovPipe);
        vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipelineLayout_,
                                   0, 2, compSets, 0, nullptr);
        vk.vkCmdDraw(cmd, 3, 1, 0, 0);

        vk.vkCmdEndRenderPass(cmd);
        EndDebugLabel(cmd);
    }
}

bool RuntimeVulkanRenderer::Render2DFrame(const float clearColorRgba[4],
                                          const std::vector<VulkanHudQuad>& quads,
                                          float coordWidth,
                                          float coordHeight,
                                          std::string& outError) {
    static const std::vector<VulkanOverlay3DView> kEmptyOverlays;
    static const std::vector<VulkanHudQuad> kEmptyPostHud;
    return Render2DFrame(clearColorRgba, quads, coordWidth, coordHeight,
                         kEmptyOverlays, kEmptyOverlays, kEmptyPostHud, outError);
}

bool RuntimeVulkanRenderer::Render2DFrame(const float clearColorRgba[4],
                                          const std::vector<VulkanHudQuad>& quads,
                                          float coordWidth,
                                          float coordHeight,
                                          const std::vector<VulkanOverlay3DView>& preHudOverlayViews,
                                          const std::vector<VulkanOverlay3DView>& postHudOverlayViews,
                                          const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                                          std::string& outError) {
    if (!swapchain_) {
        if (surface_ != nullptr) {
            if (!RecreateSwapchainAndOffscreen(width_, height_, outError)) {
                return false;
            }
            if (!swapchain_) {
                return true; // minimized
            }
        } else {
            outError = "Render2DFrame called without an active swapchain";
            return false;
        }
    }
    const auto& vk = loader_.Fn();

    // Etap 11.1: Wait only for N-2 slot so CPU and GPU execute consecutive frames in parallel
    EnsureCurrentFrameSlotIdle();
    const uint32_t slot = currentFrame_;
    VkCommandBuffer cmd = renderCmds_[slot];
    VkFence fence = renderFences_[slot];
    VkSemaphore imgAvailSem = imageAvailableSems_[slot];

    uint32_t imageIndex = 0;
    const VkResult acqRes =
        vk.vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, imgAvailSem, nullptr, &imageIndex);
    if (acqRes == VK_ERROR_OUT_OF_DATE_KHR) {
        return RecreateSwapchainAndOffscreen(width_, height_, outError);
    }
    if (acqRes != VK_SUCCESS && acqRes != VK_SUBOPTIMAL_KHR) {
        outError = "vkAcquireNextImageKHR (2D) failed (VkResult=" + std::to_string(acqRes) + ")";
        return false;
    }
    WaitForSwapchainImageInFlight(imageIndex);
    VkSemaphore renderDoneSem = swapchainRenderFinishedSems_[imageIndex];

    std::vector<HudBatch> hudBatches;
    uint32_t postOverlayBaseVert = 0u;
    BuildHud2DBatches(quads, coordWidth, coordHeight, false, hudBatches, 0u, &postOverlayBaseVert);
    std::vector<HudBatch> postOverlayHudBatches;
    uint32_t debugBaseVert = postOverlayBaseVert;
    BuildHud2DBatches(postOverlayHudQuads, coordWidth, coordHeight, false, postOverlayHudBatches, postOverlayBaseVert, &debugBaseVert);
    std::vector<HudBatch> debugOverlayBatches;
    BuildScreenSpaceQuads(debugOverlayQuads_, debugOverlayBatches, debugBaseVert, nullptr);

    vk.vkResetFences(device_, 1, &fence);
    vk.vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk.vkBeginCommandBuffer(cmd, &beginInfo) != VK_SUCCESS) {
        outError = "vkBeginCommandBuffer (2D) failed";
        return false;
    }

    VkClearValue clearVal{};
    clearVal.color.float32[0] = clearColorRgba ? clearColorRgba[0] : 0.0f;
    clearVal.color.float32[1] = clearColorRgba ? clearColorRgba[1] : 0.0f;
    clearVal.color.float32[2] = clearColorRgba ? clearColorRgba[2] : 0.0f;
    clearVal.color.float32[3] = clearColorRgba ? clearColorRgba[3] : 1.0f;

    VkRenderPassBeginInfo rpBegin{};
    rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpBegin.renderPass = swapchainRenderPass_;
    rpBegin.framebuffer = swapchainFramebuffers_[imageIndex];
    rpBegin.renderArea.offset = {0, 0};
    rpBegin.renderArea.extent = swapchainExtent_;
    rpBegin.clearValueCount = 1;
    rpBegin.pClearValues = &clearVal;

    const bool hasPreHud3D = !preHudOverlayViews.empty() && swapchainOverlayRenderPass_ != nullptr;
    const bool hasPostPasses = !postHudOverlayViews.empty() || !postOverlayHudBatches.empty();

    vk.vkCmdBeginRenderPass(cmd, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{0.0f, 0.0f, static_cast<float>(swapchainExtent_.width),
                  static_cast<float>(swapchainExtent_.height), 0.0f, 1.0f};
    vk.vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{{0, 0}, swapchainExtent_};
    vk.vkCmdSetScissor(cmd, 0, 1, &sc);

    if (!hasPreHud3D) {
        RecordHud2DBatches(cmd, hudBatches);
        if (!hasPostPasses && !debugOverlayBatches.empty()) {
            RecordHud2DBatches(cmd, debugOverlayBatches);
        }
    }

    vk.vkCmdEndRenderPass(cmd);

    // Pass 0 sub-viewport 3D views (renderAfterSprites == false) followed by Pass 0 2D sprites on top
    // SRC: ChromeEngine2.c:238879-238928 (FUN_101cf1c0 CGame::Render: CModule+0xd90 == 0 3D before 2D sprites)
    if (hasPreHud3D) {
        RecordOverlay3DViews(cmd, imageIndex, preHudOverlayViews);
        if (!hudBatches.empty() || (!hasPostPasses && !debugOverlayBatches.empty())) {
            VkRenderPassBeginInfo hudRp{};
            hudRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            hudRp.renderPass = swapchainOverlayRenderPass_;
            hudRp.framebuffer = swapchainFramebuffers_[imageIndex];
            hudRp.renderArea.offset = {0, 0};
            hudRp.renderArea.extent = swapchainExtent_;
            vk.vkCmdBeginRenderPass(cmd, &hudRp, VK_SUBPASS_CONTENTS_INLINE);
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            vk.vkCmdSetScissor(cmd, 0, 1, &sc);
            RecordHud2DBatches(cmd, hudBatches);
            if (!hasPostPasses && !debugOverlayBatches.empty()) {
                RecordHud2DBatches(cmd, debugOverlayBatches);
            }
            vk.vkCmdEndRenderPass(cmd);
        }
    }

    // Pass 1 sub-viewport 3D views (renderAfterSprites == true) + Pass 1 2D sprites
    // SRC: ChromeEngine2.c:238932-238975 (FUN_101cf1c0 CGame::Render: CModule+0xd90 != 0 after pass 0 sprites)
    if (hasPostPasses && swapchainOverlayRenderPass_ != nullptr) {
        RecordOverlay3DViews(cmd, imageIndex, postHudOverlayViews);
        if (!postOverlayHudBatches.empty() || !debugOverlayBatches.empty()) {
            VkRenderPassBeginInfo postHudRp{};
            postHudRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            postHudRp.renderPass = swapchainOverlayRenderPass_;
            postHudRp.framebuffer = swapchainFramebuffers_[imageIndex];
            postHudRp.renderArea.offset = {0, 0};
            postHudRp.renderArea.extent = swapchainExtent_;
            vk.vkCmdBeginRenderPass(cmd, &postHudRp, VK_SUBPASS_CONTENTS_INLINE);
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            vk.vkCmdSetScissor(cmd, 0, 1, &sc);
            RecordHud2DBatches(cmd, postOverlayHudBatches);
            if (!debugOverlayBatches.empty()) {
                RecordHud2DBatches(cmd, debugOverlayBatches);
            }
            vk.vkCmdEndRenderPass(cmd);
        }
    }
    GpuBuffer captureBuf{};
    const bool didCapture = RecordSwapchainCapture(cmd, imageIndex, captureBuf);
    if (vk.vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        if (didCapture) DestroyBuffer(captureBuf);
        outError = "vkEndCommandBuffer (2D) failed";
        return false;
    }

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &imgAvailSem;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &renderDoneSem;

    if (vk.vkQueueSubmit(graphicsQueue_, 1, &submit, fence) != VK_SUCCESS) {
        if (didCapture) DestroyBuffer(captureBuf);
        outError = "vkQueueSubmit (2D present frame) failed";
        return false;
    }
    frameSlotInFlight_[slot] = true;
    if (imageIndex < swapchainImagesInFlight_.size()) {
        swapchainImagesInFlight_[imageIndex] = fence;
    }

    VkPresentInfoKHR pres{};
    pres.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pres.waitSemaphoreCount = 1;
    pres.pWaitSemaphores = &renderDoneSem;
    pres.swapchainCount = 1;
    pres.pSwapchains = &swapchain_;
    pres.pImageIndices = &imageIndex;
    const VkResult presRes = vk.vkQueuePresentKHR(graphicsQueue_, &pres);

    if (didCapture) {
        vk.vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX);
        frameSlotInFlight_[slot] = false;
        if (imageIndex < swapchainImagesInFlight_.size() && swapchainImagesInFlight_[imageIndex] == fence) {
            swapchainImagesInFlight_[imageIndex] = nullptr;
        }
        FinalizeSwapchainCapture(captureBuf);
    }
    currentFrame_ = (currentFrame_ + 1u) % kMaxFramesInFlight;
    ++frameCounter_;
    ++framesPresented_;

    if (presRes == VK_ERROR_OUT_OF_DATE_KHR || presRes == VK_SUBOPTIMAL_KHR || acqRes == VK_SUBOPTIMAL_KHR) {
        std::string resizeErr;
        RecreateSwapchainAndOffscreen(width_, height_, resizeErr);
    }
    return true;
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  const std::vector<VulkanHudQuad>& hudQuads,
                                                  std::string& outError) {
    return RenderAndPresentFrame(uniforms, drawItems, hudQuads, 0.0f, 0.0f, outError);
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  const std::vector<VulkanHudQuad>& hudQuads,
                                                  float hudCoordWidth,
                                                  float hudCoordHeight,
                                                  std::string& outError) {
    static const std::vector<VulkanOverlay3DView> kEmptyOverlays;
    return RenderAndPresentFrame(uniforms, drawItems, hudQuads, hudCoordWidth, hudCoordHeight, kEmptyOverlays, outError);
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  const std::vector<VulkanHudQuad>& hudQuads,
                                                  float hudCoordWidth,
                                                  float hudCoordHeight,
                                                  const std::vector<VulkanOverlay3DView>& overlayViews,
                                                  std::string& outError) {
    static const std::vector<VulkanHudQuad> kEmptyPostHud;
    return RenderAndPresentFrame(uniforms, drawItems, hudQuads, hudCoordWidth, hudCoordHeight,
                                 overlayViews, kEmptyPostHud, outError);
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  const std::vector<VulkanHudQuad>& hudQuads,
                                                  float hudCoordWidth,
                                                  float hudCoordHeight,
                                                  const std::vector<VulkanOverlay3DView>& overlayViews,
                                                  const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                                                  std::string& outError) {
    static const std::vector<VulkanOverlay3DView> kEmptyPreHudOverlays;
    return RenderAndPresentFrame(uniforms, drawItems, hudQuads, hudCoordWidth, hudCoordHeight,
                                 kEmptyPreHudOverlays, overlayViews, postOverlayHudQuads, outError);
}

bool RuntimeVulkanRenderer::RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                                                  const std::vector<VulkanDrawItem>& drawItems,
                                                  const std::vector<VulkanHudQuad>& hudQuads,
                                                  float hudCoordWidth,
                                                  float hudCoordHeight,
                                                  const std::vector<VulkanOverlay3DView>& preHudOverlayViews,
                                                  const std::vector<VulkanOverlay3DView>& postHudOverlayViews,
                                                  const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                                                  std::string& outError) {
    if (!swapchain_) {
        if (surface_ != nullptr) {
            if (!RecreateSwapchainAndOffscreen(width_, height_, outError)) {
                return false;
            }
            if (!swapchain_) {
                return true; // minimized
            }
        } else {
            outError = "RenderAndPresentFrame called without an active swapchain";
            return false;
        }
    }
    const auto& vk = loader_.Fn();

    // Etap 11.1: Wait only for N-2 frame slot so CPU simulation/recording overlaps with GPU execution of frame N-1
    EnsureCurrentFrameSlotIdle();
    const uint32_t slot = currentFrame_;
    VkCommandBuffer cmd = renderCmds_[slot];
    VkFence fence = renderFences_[slot];
    VkSemaphore imgAvailSem = imageAvailableSems_[slot];

    const auto tAcq0 = std::chrono::steady_clock::now();
    uint32_t imageIndex = 0;
    const VkResult acqRes = vk.vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, imgAvailSem, nullptr, &imageIndex);
    const auto tAcq1 = std::chrono::steady_clock::now();
    framePerf_.acquireMs = std::chrono::duration<double, std::milli>(tAcq1 - tAcq0).count();
    if (acqRes == VK_ERROR_OUT_OF_DATE_KHR) {
        return RecreateSwapchainAndOffscreen(width_, height_, outError);
    }
    if (acqRes != VK_SUCCESS && acqRes != VK_SUBOPTIMAL_KHR) {
        outError = "vkAcquireNextImageKHR failed (VkResult=" + std::to_string(acqRes) + ")";
        return false;
    }
    WaitForSwapchainImageInFlight(imageIndex);
    VkSemaphore renderDoneSem = swapchainRenderFinishedSems_[imageIndex];

    const auto tRec0 = std::chrono::steady_clock::now();
    GpuSceneUniforms frameUbo = uniforms;
    const bool dynamicSun = (lightingMode_ == LightingMode::Dynamic);
    float cascadeTexelWorld[kSunShadowCascadeCount]{};
    std::vector<LocalShadowSlotInfo> localShadowSlots;
    if (dynamicSun) {
        PrepareDynamicShadowUniforms(frameUbo, cascadeTexelWorld, localShadowSlots);
        if (!gfxParams_.enableLocalShadows) {
            InvalidateLocalShadowCache();
        }
    } else {
        InvalidateLocalShadowCache();
        frameUbo.sun_shadow_params[3] = 0.0f;
        for (uint32_t i = 0; i < kMaxSceneDynamicLights; ++i) {
            frameUbo.dyn_light_extra[i][1] = 0.0f;
        }
    }
    FillGraphicsParamsUbo(frameUbo, dynamicSun);

    if (sceneUboMapped_[slot] == nullptr) {
        outError = "Scene UBO persistent mapping is null";
        return false;
    }
    std::memcpy(sceneUboMapped_[slot], &frameUbo, sizeof(GpuSceneUniforms));

    // Prepare 2D HUD vertices for pass 0 (before 3D overlays), pass 1 (after 3D overlays), and native-pixel debug overlay
    // SRC: ChromeEngine2.c:238890-238975 (FUN_101cf1c0 CGame::Render: split 2D sprites by renderAfterSprites)
    std::vector<HudBatch> hudBatches;
    uint32_t postOverlayBaseVert = 0u;
    BuildHud2DBatches(hudQuads, hudCoordWidth, hudCoordHeight, true, hudBatches, 0u, &postOverlayBaseVert);
    std::vector<HudBatch> postOverlayHudBatches;
    uint32_t debugOverlayBaseVert = postOverlayBaseVert;
    BuildHud2DBatches(postOverlayHudQuads, hudCoordWidth, hudCoordHeight, true, postOverlayHudBatches, postOverlayBaseVert, &debugOverlayBaseVert);
    std::vector<HudBatch> debugOverlayBatches;
    BuildScreenSpaceQuads(debugOverlayQuads_, debugOverlayBatches, debugOverlayBaseVert, nullptr);

    vk.vkResetFences(device_, 1, &fence);
    vk.vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk.vkBeginCommandBuffer(cmd, &beginInfo) != VK_SUCCESS) {
        outError = "vkBeginCommandBuffer failed";
        return false;
    }

    const bool runSunShadows = dynamicSun && gfxParams_.enableSunCsm && frameUbo.dyn_light_meta[1] <= 0.5f;
    const bool runLocalShadows = dynamicSun && gfxParams_.enableLocalShadows && !localShadowSlots.empty();
    if (runSunShadows || runLocalShadows) {
        CollectShadowCasters(frameUbo, drawItems);
    }
    // Pass 0a: 4-Cascade Sun CSM Atlas (2048x2048 depth-only + alpha-test split, Dynamic lighting mode only)
    if (runSunShadows) {
        RecordShadowPass(cmd, frameUbo, cascadeTexelWorld);
    }
    // Pass 0b: Local Omni/Spot Shadow Atlas (3072x2048 = 6x4 tiles, sticky LRU cache, Dynamic lighting mode only)
    if (runLocalShadows) {
        RecordLocalShadowPass(cmd, frameUbo, localShadowSlots);
    }

    // Pass 1: Offscreen MRT (Color + View-Space Normals + Depth)
    RecordOffscreenPass(cmd, frameUbo, drawItems);

    // Pass 1.5: Etap 10.2 & 10.3 Post-Processing (Half-Res GTAO+SSGI + Multi-Mip HDR Bloom)
    const bool needsPostForDebug = (gfxParams_.debugView == GraphicsDebugView::Gtao ||
                                    gfxParams_.debugView == GraphicsDebugView::Ssgi ||
                                    gfxParams_.debugView == GraphicsDebugView::Bloom ||
                                    gfxParams_.debugView == GraphicsDebugView::DepthPlusFx);
    if (dynamicSun || needsPostForDebug) {
        RecordPostProcessPasses(cmd);
    }

    // Pass 2: Fullscreen Composite + 2D HUD Overlay to Swapchain
    VkClearValue clearVal{};
    clearVal.color.float32[0] = 0.0f;
    clearVal.color.float32[1] = 0.0f;
    clearVal.color.float32[2] = 0.0f;
    clearVal.color.float32[3] = 1.0f;

    VkRenderPassBeginInfo compRp{};
    compRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    compRp.renderPass = swapchainRenderPass_;
    compRp.framebuffer = swapchainFramebuffers_[imageIndex];
    compRp.renderArea.offset = {0, 0};
    compRp.renderArea.extent = swapchainExtent_;
    compRp.clearValueCount = 1;
    compRp.pClearValues = &clearVal;

    const bool hasPreHud3D = !preHudOverlayViews.empty() && swapchainOverlayRenderPass_ != nullptr;

    BeginDebugLabel(cmd, "CompositeAndHUD", 0.3f, 0.9f, 0.4f);
    vk.vkCmdBeginRenderPass(cmd, &compRp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{0.0f, 0.0f, static_cast<float>(swapchainExtent_.width), static_cast<float>(swapchainExtent_.height), 0.0f, 1.0f};
    vk.vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{{0, 0}, swapchainExtent_};
    vk.vkCmdSetScissor(cmd, 0, 1, &sc);

    vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipeline_);
    VkDescriptorSet compSets[2] = {sceneDescriptorSets_[slot], compositeDescriptorSet_};
    vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipelineLayout_,
                               0, 2, compSets, 0, nullptr);
    vk.vkCmdDraw(cmd, 3, 1, 0, 0);

    if (!hasPreHud3D) {
        BeginDebugLabel(cmd, "Hud2D", 0.9f, 0.8f, 0.2f);
        RecordHud2DBatches(cmd, hudBatches);
        if (swapchainOverlayRenderPass_ == nullptr && !debugOverlayBatches.empty()) {
            RecordHud2DBatches(cmd, debugOverlayBatches);
        }
        EndDebugLabel(cmd);
    }

    vk.vkCmdEndRenderPass(cmd);
    EndDebugLabel(cmd);

    // Pass 2b/2c (optional): Pre-HUD 3D sub-viewport views (renderAfterSprites == false) followed by Pass 0 2D HUD
    // SRC: ChromeEngine2.c:238879-238928 (FUN_101cf1c0 CGame::Render: CModule+0xd90 == 0 3D before 2D sprites)
    if (hasPreHud3D) {
        RecordOverlay3DViews(cmd, imageIndex, preHudOverlayViews);
        if (!hudBatches.empty()) {
            VkRenderPassBeginInfo hudRp{};
            hudRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            hudRp.renderPass = swapchainOverlayRenderPass_;
            hudRp.framebuffer = swapchainFramebuffers_[imageIndex];
            hudRp.renderArea.offset = {0, 0};
            hudRp.renderArea.extent = swapchainExtent_;

            BeginDebugLabel(cmd, "Hud2D", 0.9f, 0.8f, 0.2f);
            vk.vkCmdBeginRenderPass(cmd, &hudRp, VK_SUBPASS_CONTENTS_INLINE);
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            vk.vkCmdSetScissor(cmd, 0, 1, &sc);
            RecordHud2DBatches(cmd, hudBatches);
            vk.vkCmdEndRenderPass(cmd);
            EndDebugLabel(cmd);
        }
    }

    // Pass 3 (optional): Post-HUD 3D sub-viewport overlays (renderAfterSprites == true, e.g. TalkingHeadModule)
    // SRC: ChromeEngine2.c:238932-238970 (FUN_101cf1c0), JavaChromeGame/HUD/TalkingHeads/TalkingHeadModule.java:91-126
    RecordOverlay3DViews(cmd, imageIndex, postHudOverlayViews);

    // Pass 4 (optional): Post-overlay 2D HUD sprites + native-pixel ReShade-style Graphics Studio Overlay
    // SRC: ChromeEngine2.c:238932-238975 (FUN_101cf1c0 CGame::Render: pass 1 2D CSpriteManager after pass 1 3D modules)
    if (swapchainOverlayRenderPass_ != nullptr && (!postOverlayHudBatches.empty() || !debugOverlayBatches.empty())) {
        VkRenderPassBeginInfo postHudRp{};
        postHudRp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        postHudRp.renderPass = swapchainOverlayRenderPass_;
        postHudRp.framebuffer = swapchainFramebuffers_[imageIndex];
        postHudRp.renderArea.offset = {0, 0};
        postHudRp.renderArea.extent = swapchainExtent_;

        BeginDebugLabel(cmd, "PostOverlayHud2D", 0.95f, 0.65f, 0.15f);
        vk.vkCmdBeginRenderPass(cmd, &postHudRp, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport postVp{0.0f, 0.0f, static_cast<float>(swapchainExtent_.width), static_cast<float>(swapchainExtent_.height), 0.0f, 1.0f};
        vk.vkCmdSetViewport(cmd, 0, 1, &postVp);
        VkRect2D postSc{{0, 0}, swapchainExtent_};
        vk.vkCmdSetScissor(cmd, 0, 1, &postSc);

        if (!postOverlayHudBatches.empty()) {
            RecordHud2DBatches(cmd, postOverlayHudBatches);
        }
        if (!debugOverlayBatches.empty()) {
            RecordHud2DBatches(cmd, debugOverlayBatches);
        }

        vk.vkCmdEndRenderPass(cmd);
        EndDebugLabel(cmd);
    }
    GpuBuffer captureBuf{};
    const bool didCapture = RecordSwapchainCapture(cmd, imageIndex, captureBuf);
    if (vk.vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        if (didCapture) DestroyBuffer(captureBuf);
        outError = "vkEndCommandBuffer failed";
        return false;
    }

    const auto tRec1 = std::chrono::steady_clock::now();
    framePerf_.recordMs = std::chrono::duration<double, std::milli>(tRec1 - tRec0).count();

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &imgAvailSem;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &renderDoneSem;

    if (vk.vkQueueSubmit(graphicsQueue_, 1, &submit, fence) != VK_SUCCESS) {
        if (didCapture) DestroyBuffer(captureBuf);
        outError = "vkQueueSubmit (present frame) failed";
        return false;
    }
    frameSlotInFlight_[slot] = true;
    if (imageIndex < swapchainImagesInFlight_.size()) {
        swapchainImagesInFlight_[imageIndex] = fence;
    }

    VkPresentInfoKHR pres{};
    pres.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pres.waitSemaphoreCount = 1;
    pres.pWaitSemaphores = &renderDoneSem;
    pres.swapchainCount = 1;
    pres.pSwapchains = &swapchain_;
    pres.pImageIndices = &imageIndex;
    const VkResult presRes = vk.vkQueuePresentKHR(graphicsQueue_, &pres);
    const auto tSub1 = std::chrono::steady_clock::now();
    framePerf_.submitMs = std::chrono::duration<double, std::milli>(tSub1 - tRec1).count();

    if (didCapture) {
        vk.vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX);
        const auto tWait1 = std::chrono::steady_clock::now();
        framePerf_.waitFenceMs += std::chrono::duration<double, std::milli>(tWait1 - tSub1).count();
        frameSlotInFlight_[slot] = false;
        if (imageIndex < swapchainImagesInFlight_.size() && swapchainImagesInFlight_[imageIndex] == fence) {
            swapchainImagesInFlight_[imageIndex] = nullptr;
        }
        FinalizeSwapchainCapture(captureBuf);
    }
    currentFrame_ = (currentFrame_ + 1u) % kMaxFramesInFlight;
    ++frameCounter_;
    ++framesPresented_;

    if (presRes == VK_ERROR_OUT_OF_DATE_KHR || presRes == VK_SUBOPTIMAL_KHR || acqRes == VK_SUBOPTIMAL_KHR) {
        std::string resizeErr;
        RecreateSwapchainAndOffscreen(width_, height_, resizeErr);
    }
    return true;
}

bool RuntimeVulkanRenderer::RecordSwapchainCapture(VkCommandBuffer cmd,
                                                   uint32_t imageIndex,
                                                   GpuBuffer& outStagingBuf) {
    // SRC: ChromeEngine2.c:209627-209867 (ScreenShotGL / TakeScreenShot framebuffer readback)
    if (!captureNextFrame_) {
        return false;
    }
    if (!swapchainSupportsTransferSrc_ ||
        imageIndex >= swapchainImages_.size() ||
        swapchainExtent_.width == 0 || swapchainExtent_.height == 0) {
        captureNextFrame_ = false;
        return false;
    }

    const VkDeviceSize byteSize =
        static_cast<VkDeviceSize>(swapchainExtent_.width) * swapchainExtent_.height * 4u;
    std::string bufErr;
    // Prefer HOST_CACHED + HOST_COHERENT staging memory for GPU->CPU screenshot readback to avoid
    // ~1.3s uncached write-combined read stalls on 2560x1600 swapchains.
    const VkMemoryPropertyFlags cachedHostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const VkMemoryPropertyFlags fallbackHostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!CreateBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, cachedHostFlags, outStagingBuf, bufErr) &&
        !CreateBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, fallbackHostFlags, outStagingBuf, bufErr)) {
        captureNextFrame_ = false;
        return false;
    }

    const auto& vk = loader_.Fn();
    TransitionImageLayout(cmd, swapchainImages_[imageIndex], VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);

    VkBufferImageCopy copyRegion{};
    copyRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copyRegion.imageSubresource.layerCount = 1;
    copyRegion.imageExtent = {swapchainExtent_.width, swapchainExtent_.height, 1};
    vk.vkCmdCopyImageToBuffer(cmd, swapchainImages_[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              outStagingBuf.buffer, 1, &copyRegion);

    TransitionImageLayout(cmd, swapchainImages_[imageIndex], VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT, 0);
    return true;
}

void RuntimeVulkanRenderer::FinalizeSwapchainCapture(GpuBuffer& stagingBuf) {
    const auto& vk = loader_.Fn();
    const uint32_t w = swapchainExtent_.width;
    const uint32_t h = swapchainExtent_.height;
    const size_t pixelCount = static_cast<size_t>(w) * h;

    void* mapped = nullptr;
    if (vk.vkMapMemory(device_, stagingBuf.memory, 0, stagingBuf.size, 0, &mapped) == VK_SUCCESS && mapped) {
        const auto* src = static_cast<const uint8_t*>(mapped);
        capturedRgba8_.resize(pixelCount * 4u);
        const bool isBgra = (swapchainFormat_ == VK_FORMAT_B8G8R8A8_UNORM ||
                             swapchainFormat_ == VK_FORMAT_B8G8R8A8_SRGB);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint8_t c0 = src[i * 4 + 0];
            const uint8_t c1 = src[i * 4 + 1];
            const uint8_t c2 = src[i * 4 + 2];
            capturedRgba8_[i * 4 + 0] = isBgra ? c2 : c0;
            capturedRgba8_[i * 4 + 1] = c1;
            capturedRgba8_[i * 4 + 2] = isBgra ? c0 : c2;
            capturedRgba8_[i * 4 + 3] = 255;
        }
        vk.vkUnmapMemory(device_, stagingBuf.memory);
        capturedWidth_ = w;
        capturedHeight_ = h;
        hasCapturedFrame_ = true;
    }
    DestroyBuffer(stagingBuf);
    captureNextFrame_ = false;
}

bool RuntimeVulkanRenderer::ConsumeCapturedFrame(uint32_t& outWidth,
                                                 uint32_t& outHeight,
                                                 std::vector<uint8_t>& outRgba8) {
    if (!hasCapturedFrame_ || capturedRgba8_.empty()) {
        return false;
    }
    outWidth = capturedWidth_;
    outHeight = capturedHeight_;
    outRgba8 = std::move(capturedRgba8_);
    capturedRgba8_.clear();
    capturedWidth_ = 0;
    capturedHeight_ = 0;
    hasCapturedFrame_ = false;
    return true;
}

bool RuntimeVulkanRenderer::ReadbackOffscreenTargets(std::vector<float>& outColorRgba,
                                                     std::vector<float>& outNormalsRgba,
                                                     std::vector<float>& outDepth,
                                                     std::string& outError) {
    const auto& vk = loader_.Fn();
    const size_t pixelCount = static_cast<size_t>(width_) * height_;
    const VkDeviceSize colorBytes = pixelCount * 4u * sizeof(uint16_t); // R16G16B16A16_SFLOAT
    const VkDeviceSize depthBytes = pixelCount * sizeof(uint32_t);      // D32_SFLOAT or D24_UNORM_S8_UINT

    GpuBuffer colBuf{}, nrmBuf{}, depBuf{};
    const VkMemoryPropertyFlags hostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    if (!CreateBuffer(colorBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostFlags, colBuf, outError) ||
        !CreateBuffer(colorBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostFlags, nrmBuf, outError) ||
        !CreateBuffer(depthBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostFlags, depBuf, outError)) {
        DestroyBuffer(colBuf);
        DestroyBuffer(nrmBuf);
        DestroyBuffer(depBuf);
        return false;
    }

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        TransitionImageLayout(cmd, offscreenColor_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        TransitionImageLayout(cmd, offscreenNormals_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        TransitionImageLayout(cmd, offscreenDepth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                              VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);

        VkBufferImageCopy colorCopy{};
        colorCopy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        colorCopy.imageSubresource.layerCount = 1;
        colorCopy.imageExtent = {width_, height_, 1};
        vk.vkCmdCopyImageToBuffer(cmd, offscreenColor_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, colBuf.buffer, 1, &colorCopy);
        vk.vkCmdCopyImageToBuffer(cmd, offscreenNormals_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, nrmBuf.buffer, 1, &colorCopy);

        VkBufferImageCopy depthCopy{};
        depthCopy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        depthCopy.imageSubresource.layerCount = 1;
        depthCopy.imageExtent = {width_, height_, 1};
        vk.vkCmdCopyImageToBuffer(cmd, offscreenDepth_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, depBuf.buffer, 1, &depthCopy);

        TransitionImageLayout(cmd, offscreenColor_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
        TransitionImageLayout(cmd, offscreenNormals_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
        TransitionImageLayout(cmd, offscreenDepth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
    }, outError);

    if (ok) {
        outColorRgba.resize(pixelCount * 4u);
        outNormalsRgba.resize(pixelCount * 4u);
        outDepth.resize(pixelCount);

        void* ptr = nullptr;
        vk.vkMapMemory(device_, colBuf.memory, 0, colorBytes, 0, &ptr);
        const auto* col16 = static_cast<const uint16_t*>(ptr);
        for (size_t i = 0; i < pixelCount * 4u; ++i) {
            outColorRgba[i] = HalfToFloat(col16[i]);
        }
        vk.vkUnmapMemory(device_, colBuf.memory);

        vk.vkMapMemory(device_, nrmBuf.memory, 0, colorBytes, 0, &ptr);
        const auto* nrm16 = static_cast<const uint16_t*>(ptr);
        for (size_t i = 0; i < pixelCount * 4u; ++i) {
            outNormalsRgba[i] = HalfToFloat(nrm16[i]);
        }
        vk.vkUnmapMemory(device_, nrmBuf.memory);

        vk.vkMapMemory(device_, depBuf.memory, 0, depthBytes, 0, &ptr);
        if (offscreenDepth_.format == VK_FORMAT_D32_SFLOAT) {
            std::memcpy(outDepth.data(), ptr, static_cast<size_t>(depthBytes));
        } else {
            const auto* d24 = static_cast<const uint32_t*>(ptr);
            for (size_t i = 0; i < pixelCount; ++i) {
                outDepth[i] = static_cast<float>(d24[i] & 0x00FFFFFFu) / 16777215.0f;
            }
        }
        vk.vkUnmapMemory(device_, depBuf.memory);
    }

    DestroyBuffer(colBuf);
    DestroyBuffer(nrmBuf);
    DestroyBuffer(depBuf);
    return ok;
}

void RuntimeVulkanRenderer::BeginFramePerfCounters() {
    framePerf_ = VulkanFramePerfStats{};
}

void RuntimeVulkanRenderer::BeginDebugLabel(VkCommandBuffer cmd, const char* name, float r, float g, float b) const {
    const auto& vk = loader_.Fn();
    if (vk.vkCmdBeginDebugUtilsLabelEXT == nullptr || cmd == nullptr || name == nullptr) {
        return;
    }
    // Vulkan VK_EXT_debug_utils spec: VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT = 1000128002
    VkDebugUtilsLabelEXTCompat label{};
    label.sType = 1000128002u;
    label.pLabelName = name;
    label.color[0] = r;
    label.color[1] = g;
    label.color[2] = b;
    label.color[3] = 1.0f;
    vk.vkCmdBeginDebugUtilsLabelEXT(cmd, &label);
}

void RuntimeVulkanRenderer::EndDebugLabel(VkCommandBuffer cmd) const {
    const auto& vk = loader_.Fn();
    if (vk.vkCmdEndDebugUtilsLabelEXT == nullptr || cmd == nullptr) {
        return;
    }
    vk.vkCmdEndDebugUtilsLabelEXT(cmd);
}

void RuntimeVulkanRenderer::ReleaseMesh(uint32_t meshHandle) {
    if (!device_ || meshHandle >= meshes_.size()) {
        return;
    }
    auto& m = meshes_[meshHandle];
    bool hasAnyBuffer = (m.vertex_buffer.buffer != nullptr || m.index_buffer.buffer != nullptr);
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        hasAnyBuffer = hasAnyBuffer || (m.dynamic_vertex_buffers[f].buffer != nullptr);
    }
    if (!hasAnyBuffer) {
        return;
    }
    const auto& vk = loader_.Fn();
    vk.vkDeviceWaitIdle(device_);
    ++framePerf_.waitIdleCalls;
    for (uint32_t f = 0; f < kMaxFramesInFlight; ++f) {
        frameSlotInFlight_[f] = false;
        if (m.dynamic_vb_mapped[f] != nullptr && m.dynamic_vertex_buffers[f].memory != nullptr) {
            vk.vkUnmapMemory(device_, m.dynamic_vertex_buffers[f].memory);
            m.dynamic_vb_mapped[f] = nullptr;
        }
        DestroyBuffer(m.dynamic_vertex_buffers[f]);
    }
    for (VkFence& f : swapchainImagesInFlight_) {
        f = nullptr;
    }
    DestroyBuffer(m.vertex_buffer);
    DestroyBuffer(m.index_buffer);
    m.vertex_count = 0;
    m.index_count = 0;
    m.is_dynamic = false;
    m.vertex_revision = 0u;
    m.active_vb_slot = 0u;
    m.last_update_frame_id = UINT64_MAX;
    InvalidateLocalShadowCache();
}

void RuntimeVulkanRenderer::ReleaseTexture(uint32_t texHandle) {
    if (!device_ || texHandle == 0 || texHandle >= textures_.size()) {
        return;
    }
    auto& t = textures_[texHandle];
    if (t.image.image == nullptr && t.image.view == nullptr) {
        return;
    }
    loader_.Fn().vkDeviceWaitIdle(device_);
    ++framePerf_.waitIdleCalls;
    DestroyImage(t.image);
    InvalidateLocalShadowCache();
}

void RuntimeVulkanRenderer::ReleaseMaterialBinding(uint32_t bindingHandle) {
    // SRC: ChromeEngine2.c:291560-291850 (CMaterialMgr releases per-level material bindings on module unload)
    if (!device_ || !descriptorPool_ || bindingHandle == 0 || bindingHandle >= materialSets_.size()) {
        return;
    }
    VkDescriptorSet& set = materialSets_[bindingHandle];
    if (set == nullptr) {
        return;
    }
    loader_.Fn().vkDeviceWaitIdle(device_);
    ++framePerf_.waitIdleCalls;
    if (loader_.Fn().vkFreeDescriptorSets) {
        loader_.Fn().vkFreeDescriptorSets(device_, descriptorPool_, 1, &set);
    }
    set = nullptr;
    InvalidateLocalShadowCache();
}

bool RuntimeVulkanRenderer::IsMaterialBindingValid(uint32_t bindingHandle) const {
    return bindingHandle < materialSets_.size() && materialSets_[bindingHandle] != nullptr;
}

void RuntimeVulkanRenderer::DestroyPostProcessTargetsAndFramebuffers() {
    if (device_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    if (gtaoSsgiBlurFb_ != nullptr) {
        vk.vkDestroyFramebuffer(device_, gtaoSsgiBlurFb_, nullptr);
        gtaoSsgiBlurFb_ = nullptr;
    }
    if (gtaoSsgiRawFb_ != nullptr) {
        vk.vkDestroyFramebuffer(device_, gtaoSsgiRawFb_, nullptr);
        gtaoSsgiRawFb_ = nullptr;
    }
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        if (bloomMipFbs_[i] != nullptr) {
            vk.vkDestroyFramebuffer(device_, bloomMipFbs_[i], nullptr);
            bloomMipFbs_[i] = nullptr;
        }
        DestroyImage(bloomMips_[i]);
    }
    DestroyImage(gtaoSsgiBlur_);
    DestroyImage(gtaoSsgiRaw_);
}

bool RuntimeVulkanRenderer::CreatePostProcessTargetsAndFramebuffers(std::string& outError) {
    const auto& vk = loader_.Fn();
    const VkImageUsageFlags postUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    const uint32_t halfW = std::max(1u, width_ / 2u);
    const uint32_t halfH = std::max(1u, height_ / 2u);
    // Run GTAO+SSGI at quarter-res on high-DPI viewports (>1280px wide, e.g. 2560x1600 -> 640x400) for ~4x higher GPU FPS
    // while keeping standard/headless test viewports at half-res.
    const uint32_t gtaoDiv = (width_ > 1280u) ? 4u : 2u;
    const uint32_t gtaoW = std::max(1u, width_ / gtaoDiv);
    const uint32_t gtaoH = std::max(1u, height_ / gtaoDiv);

    if (!CreateImage2D(gtaoW, gtaoH, VK_FORMAT_R16G16B16A16_SFLOAT, postUsage,
                       VK_IMAGE_ASPECT_COLOR_BIT, gtaoSsgiRaw_, outError) ||
        !CreateImage2D(gtaoW, gtaoH, VK_FORMAT_R16G16B16A16_SFLOAT, postUsage,
                       VK_IMAGE_ASPECT_COLOR_BIT, gtaoSsgiBlur_, outError)) {
        return false;
    }

    uint32_t mipW = halfW;
    uint32_t mipH = halfH;
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        if (!CreateImage2D(mipW, mipH, VK_FORMAT_R16G16B16A16_SFLOAT, postUsage,
                           VK_IMAGE_ASPECT_COLOR_BIT, bloomMips_[i], outError)) {
            return false;
        }
        mipW = std::max(1u, mipW / 2u);
        mipH = std::max(1u, mipH / 2u);
    }

    auto makeFb = [&](const GpuImage& img, VkFramebuffer& outFb, const char* label) -> bool {
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = postRenderPass_;
        fbInfo.attachmentCount = 1;
        fbInfo.pAttachments = &img.view;
        fbInfo.width = img.width;
        fbInfo.height = img.height;
        fbInfo.layers = 1;
        if (vk.vkCreateFramebuffer(device_, &fbInfo, nullptr, &outFb) != VK_SUCCESS) {
            outError = std::string("vkCreateFramebuffer (") + label + ") failed";
            return false;
        }
        return true;
    };

    if (!makeFb(gtaoSsgiRaw_, gtaoSsgiRawFb_, "gtaoSsgiRaw") ||
        !makeFb(gtaoSsgiBlur_, gtaoSsgiBlurFb_, "gtaoSsgiBlur")) {
        return false;
    }
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        if (!makeFb(bloomMips_[i], bloomMipFbs_[i], "bloomMip")) {
            return false;
        }
    }

    // Transition all post-process images once to SHADER_READ_ONLY_OPTIMAL so Static mode composite reads valid layout
    return ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        auto initLayout = [&](VkImage img) {
            TransitionImageLayout(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT,
                                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  0, VK_ACCESS_SHADER_READ_BIT);
        };
        initLayout(gtaoSsgiRaw_.image);
        initLayout(gtaoSsgiBlur_.image);
        for (uint32_t i = 0; i < kBloomMipCount; ++i) {
            initLayout(bloomMips_[i].image);
        }
    }, outError);
}

void RuntimeVulkanRenderer::UpdatePostProcessDescriptorSets() {
    if (device_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();
    auto write3 = [&](VkDescriptorSet set, VkImageView v0, VkImageLayout l0,
                      VkImageView v1, VkImageLayout l1, VkImageView v2, VkImageLayout l2) {
        if (set == nullptr) return;
        VkDescriptorImageInfo imgs[3]{
            {samplerClamp_, v0, l0},
            {samplerClamp_, v1, l1},
            {samplerClamp_, v2, l2},
        };
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < 3u; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &imgs[i];
        }
        vk.vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);
    };

    write3(gtaoSsgiSet_,
           offscreenColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenNormals_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenDepth_.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    write3(gtaoSsgiBlurSet_,
           gtaoSsgiRaw_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenNormals_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenDepth_.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    write3(gtaoSsgiBlurPingSet_,
           gtaoSsgiBlur_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenNormals_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenDepth_.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    write3(bloomBrightSet_,
           offscreenColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           offscreenColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        write3(bloomMipSets_[i],
               bloomMips_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               bloomMips_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               bloomMips_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

bool RuntimeVulkanRenderer::CreatePostProcessResources(std::string& outError) {
    const auto& vk = loader_.Fn();

    // 1. Render passes for HDR R16G16B16A16_SFLOAT post-process passes (overwrite & additive upsample)
    auto createPostRp = [&](VkAttachmentLoadOp loadOp, VkImageLayout initLayout, VkRenderPass& outRp) -> bool {
        VkAttachmentDescription att{};
        att.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = loadOp;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = initLayout;
        att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkAttachmentReference colorRef = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;

        VkSubpassDependency deps[2]{};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

        VkRenderPassCreateInfo rpInfo{};
        rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpInfo.attachmentCount = 1;
        rpInfo.pAttachments = &att;
        rpInfo.subpassCount = 1;
        rpInfo.pSubpasses = &sub;
        rpInfo.dependencyCount = 2;
        rpInfo.pDependencies = deps;
        if (vk.vkCreateRenderPass(device_, &rpInfo, nullptr, &outRp) != VK_SUCCESS) {
            outError = "vkCreateRenderPass (post-process) failed";
            return false;
        }
        return true;
    };

    if (!createPostRp(VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, postRenderPass_) ||
        !createPostRp(VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, postAdditiveRenderPass_)) {
        return false;
    }

    // 2. Targets & framebuffers
    if (!CreatePostProcessTargetsAndFramebuffers(outError)) {
        return false;
    }

    // 3. Allocate 7 descriptor sets reusing materialSetLayout_ (3 combined image samplers each)
    auto allocSet = [&](VkDescriptorSet& outSet) -> bool {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = descriptorPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &materialSetLayout_;
        if (vk.vkAllocateDescriptorSets(device_, &ai, &outSet) != VK_SUCCESS) {
            outError = "vkAllocateDescriptorSets (post-process) failed";
            return false;
        }
        return true;
    };
    if (!allocSet(gtaoSsgiSet_) || !allocSet(gtaoSsgiBlurSet_) || !allocSet(gtaoSsgiBlurPingSet_) || !allocSet(bloomBrightSet_)) {
        return false;
    }
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        if (!allocSet(bloomMipSets_[i])) {
            return false;
        }
    }
    UpdatePostProcessDescriptorSets();

    // 4. Shared post-process pipeline layout (set 0 = scene UBO, set 1 = 3 samplers, 16 B push constants)
    VkDescriptorSetLayout layouts[2] = {sceneSetLayout_, materialSetLayout_};
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = 16;

    VkPipelineLayoutCreateInfo plInfo{};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.setLayoutCount = 2;
    plInfo.pSetLayouts = layouts;
    plInfo.pushConstantRangeCount = 1;
    plInfo.pPushConstantRanges = &pushRange;
    if (vk.vkCreatePipelineLayout(device_, &plInfo, nullptr, &postPipelineLayout_) != VK_SUCCESS) {
        outError = "vkCreatePipelineLayout (post-process) failed";
        return false;
    }

    // 5. Fullscreen pipelines (reusing kCompositeVertSpv)
    VkShaderModule vertMod = nullptr;
    VkShaderModuleCreateInfo smInfo{};
    smInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smInfo.codeSize = sizeof(shaders::kCompositeVertSpv);
    smInfo.pCode = shaders::kCompositeVertSpv;
    if (vk.vkCreateShaderModule(device_, &smInfo, nullptr, &vertMod) != VK_SUCCESS) {
        outError = "vkCreateShaderModule (post vert) failed";
        return false;
    }

    auto makePostPipe = [&](const uint32_t* fragWords, size_t fragBytes,
                            VkRenderPass rp, bool additive, VkPipeline& outPipe, const char* label) -> bool {
        VkShaderModule fragMod = nullptr;
        VkShaderModuleCreateInfo fsm{};
        fsm.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        fsm.codeSize = fragBytes;
        fsm.pCode = fragWords;
        if (vk.vkCreateShaderModule(device_, &fsm, nullptr, &fragMod) != VK_SUCCESS) {
            outError = std::string("vkCreateShaderModule (") + label + ") failed";
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertMod;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragMod;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState cbAtt{};
        cbAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (additive) {
            cbAtt.blendEnable = VK_TRUE;
            cbAtt.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cbAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cbAtt.colorBlendOp = VK_BLEND_OP_ADD;
            cbAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cbAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            cbAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &cbAtt;
        VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dynStates;

        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = 2;
        gp.pStages = stages;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dyn;
        gp.layout = postPipelineLayout_;
        gp.renderPass = rp;
        gp.subpass = 0;

        const VkResult r = vk.vkCreateGraphicsPipelines(device_, nullptr, 1, &gp, nullptr, &outPipe);
        vk.vkDestroyShaderModule(device_, fragMod, nullptr);
        if (r != VK_SUCCESS) {
            outError = std::string("vkCreateGraphicsPipelines (") + label + ") failed";
            return false;
        }
        return true;
    };

    const bool ok =
        makePostPipe(shaders::kGtaoSsgiFragSpv, sizeof(shaders::kGtaoSsgiFragSpv),
                     postRenderPass_, false, gtaoSsgiPipeline_, "gtaoSsgi") &&
        makePostPipe(shaders::kGtaoSsgiBlurFragSpv, sizeof(shaders::kGtaoSsgiBlurFragSpv),
                     postRenderPass_, false, gtaoSsgiBlurPipeline_, "gtaoSsgiBlur") &&
        makePostPipe(shaders::kBloomBrightFragSpv, sizeof(shaders::kBloomBrightFragSpv),
                     postRenderPass_, false, bloomBrightPipeline_, "bloomBright") &&
        makePostPipe(shaders::kBloomDownFragSpv, sizeof(shaders::kBloomDownFragSpv),
                     postRenderPass_, false, bloomDownPipeline_, "bloomDown") &&
        makePostPipe(shaders::kBloomUpFragSpv, sizeof(shaders::kBloomUpFragSpv),
                     postAdditiveRenderPass_, true, bloomUpPipeline_, "bloomUp");

    vk.vkDestroyShaderModule(device_, vertMod, nullptr);
    return ok;
}

void RuntimeVulkanRenderer::RecordPostProcessPasses(VkCommandBuffer cmd) {
    if (postRenderPass_ == nullptr || gtaoSsgiPipeline_ == nullptr || bloomBrightPipeline_ == nullptr) {
        return;
    }
    const auto& vk = loader_.Fn();

    auto runPass = [&](VkRenderPass rp, VkFramebuffer fb, uint32_t w, uint32_t h,
                       VkPipeline pipe, VkDescriptorSet set1, const float pc[4]) {
        VkRenderPassBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        bi.renderPass = rp;
        bi.framebuffer = fb;
        bi.renderArea.offset = {0, 0};
        bi.renderArea.extent = {w, h};
        vk.vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
        vk.vkCmdSetViewport(cmd, 0, 1, &vp);
        VkRect2D sc{{0, 0}, {w, h}};
        vk.vkCmdSetScissor(cmd, 0, 1, &sc);

        vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VkDescriptorSet sets[2] = {sceneDescriptorSets_[currentFrame_], set1};
        vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, postPipelineLayout_, 0, 2, sets, 0, nullptr);
        vk.vkCmdPushConstants(cmd, postPipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
        vk.vkCmdDraw(cmd, 3, 1, 0, 0);
        vk.vkCmdEndRenderPass(cmd);
    };

    BeginDebugLabel(cmd, "PostProcess_GTAO_SSGI_Bloom", 0.25f, 0.75f, 0.95f);

    // 1. Half-res GTAO + SSGI (Etap 10.3)
    const float invHalfW = 1.0f / static_cast<float>(std::max(1u, gtaoSsgiRaw_.width));
    const float invHalfH = 1.0f / static_cast<float>(std::max(1u, gtaoSsgiRaw_.height));
    const float gtaoPc[4] = {
        invHalfW,
        invHalfH,
        std::clamp(gfxParams_.gtaoRadiusCm, 20.0f, 300.0f),
        std::clamp(gfxParams_.ssgiFalloffCm, 80.0f, 900.0f),
    };
    runPass(postRenderPass_, gtaoSsgiRawFb_, gtaoSsgiRaw_.width, gtaoSsgiRaw_.height,
            gtaoSsgiPipeline_, gtaoSsgiSet_, gtaoPc);

    // 2. 5-Pass A-Trous Depth/Normal/Layer Bilateral Denoiser (ping-pong gtaoSsgiRaw_ <-> gtaoSsgiBlur_)
    // Passes 1-2 (stride 1, 2) denoise both GTAO & SSGI; Passes 3-5 (stride 4, 8, 2, pc.w=1) smoothly integrate
    // wide SSGI radiance (~120 screen px kernel with sharp geometry edges) while keeping GTAO crisp in crevices.
    const float blurPc1[4] = {invHalfW, invHalfH, 1.0f, 0.0f};
    runPass(postRenderPass_, gtaoSsgiBlurFb_, gtaoSsgiBlur_.width, gtaoSsgiBlur_.height,
            gtaoSsgiBlurPipeline_, gtaoSsgiBlurSet_, blurPc1);
    const float blurPc2[4] = {invHalfW, invHalfH, 2.0f, 0.0f};
    runPass(postRenderPass_, gtaoSsgiRawFb_, gtaoSsgiRaw_.width, gtaoSsgiRaw_.height,
            gtaoSsgiBlurPipeline_, gtaoSsgiBlurPingSet_, blurPc2);
    const float blurPc3[4] = {invHalfW, invHalfH, 4.0f, 1.0f};
    runPass(postRenderPass_, gtaoSsgiBlurFb_, gtaoSsgiBlur_.width, gtaoSsgiBlur_.height,
            gtaoSsgiBlurPipeline_, gtaoSsgiBlurSet_, blurPc3);
    const float blurPc4[4] = {invHalfW, invHalfH, 8.0f, 1.0f};
    runPass(postRenderPass_, gtaoSsgiRawFb_, gtaoSsgiRaw_.width, gtaoSsgiRaw_.height,
            gtaoSsgiBlurPipeline_, gtaoSsgiBlurPingSet_, blurPc4);
    const float blurPc5[4] = {invHalfW, invHalfH, 2.0f, 1.0f};
    runPass(postRenderPass_, gtaoSsgiBlurFb_, gtaoSsgiBlur_.width, gtaoSsgiBlur_.height,
            gtaoSsgiBlurPipeline_, gtaoSsgiBlurSet_, blurPc5);

    // 3. HDR Bloom Bright-Pass -> bloomMips_[0] (Etap 10.2)
    const float brightPc[4] = {
        1.0f / static_cast<float>(std::max(1u, width_)),
        1.0f / static_cast<float>(std::max(1u, height_)),
        std::clamp(gfxParams_.bloomThreshold, 0.35f, 2.0f),
        0.35f,
    };
    runPass(postRenderPass_, bloomMipFbs_[0], bloomMips_[0].width, bloomMips_[0].height,
            bloomBrightPipeline_, bloomBrightSet_, brightPc);

    // 4. HDR Bloom Downsample Chain (0 -> 1 -> 2 -> 3)
    for (uint32_t m = 1u; m < kBloomMipCount; ++m) {
        const float downPc[4] = {
            1.0f / static_cast<float>(std::max(1u, bloomMips_[m - 1u].width)),
            1.0f / static_cast<float>(std::max(1u, bloomMips_[m - 1u].height)),
            0.0f,
            0.0f,
        };
        runPass(postRenderPass_, bloomMipFbs_[m], bloomMips_[m].width, bloomMips_[m].height,
                bloomDownPipeline_, bloomMipSets_[m - 1u], downPc);
    }

    // 5. HDR Bloom Additive Tent Upsample Chain (3 -> 2 -> 1 -> 0)
    for (uint32_t m = kBloomMipCount - 1u; m >= 1u; --m) {
        const float upPc[4] = {
            1.0f / static_cast<float>(std::max(1u, bloomMips_[m].width)),
            1.0f / static_cast<float>(std::max(1u, bloomMips_[m].height)),
            0.0f,
            0.0f,
        };
        runPass(postAdditiveRenderPass_, bloomMipFbs_[m - 1u],
                bloomMips_[m - 1u].width, bloomMips_[m - 1u].height,
                bloomUpPipeline_, bloomMipSets_[m], upPc);
    }

    EndDebugLabel(cmd);
}

bool RuntimeVulkanRenderer::ReadbackPostProcessTargets(std::vector<float>& outGtaoSsgiRgba,
                                                       uint32_t& outGtaoW,
                                                       uint32_t& outGtaoH,
                                                       std::vector<float>& outBloomRgba,
                                                       uint32_t& outBloomW,
                                                       uint32_t& outBloomH,
                                                       std::string& outError) {
    if (gtaoSsgiBlur_.image == nullptr || bloomMips_[0].image == nullptr) {
        outError = "Post-process targets not initialized";
        return false;
    }
    const auto& vk = loader_.Fn();
    outGtaoW = gtaoSsgiBlur_.width;
    outGtaoH = gtaoSsgiBlur_.height;
    outBloomW = bloomMips_[0].width;
    outBloomH = bloomMips_[0].height;

    const size_t gtaoPixels = static_cast<size_t>(outGtaoW) * outGtaoH;
    const size_t bloomPixels = static_cast<size_t>(outBloomW) * outBloomH;
    const VkDeviceSize gtaoBytes = gtaoPixels * 4u * sizeof(uint16_t);
    const VkDeviceSize bloomBytes = bloomPixels * 4u * sizeof(uint16_t);

    GpuBuffer gtaoBuf{}, bloomBuf{};
    const VkMemoryPropertyFlags hostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!CreateBuffer(gtaoBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostFlags, gtaoBuf, outError) ||
        !CreateBuffer(bloomBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hostFlags, bloomBuf, outError)) {
        DestroyBuffer(gtaoBuf);
        DestroyBuffer(bloomBuf);
        return false;
    }

    const bool ok = ExecuteImmediateCommands([&](VkCommandBuffer cmd) {
        TransitionImageLayout(cmd, gtaoSsgiBlur_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        TransitionImageLayout(cmd, bloomMips_[0].image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);

        VkBufferImageCopy gCopy{};
        gCopy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        gCopy.imageSubresource.layerCount = 1;
        gCopy.imageExtent = {outGtaoW, outGtaoH, 1};
        vk.vkCmdCopyImageToBuffer(cmd, gtaoSsgiBlur_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gtaoBuf.buffer, 1, &gCopy);

        VkBufferImageCopy bCopy{};
        bCopy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bCopy.imageSubresource.layerCount = 1;
        bCopy.imageExtent = {outBloomW, outBloomH, 1};
        vk.vkCmdCopyImageToBuffer(cmd, bloomMips_[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bloomBuf.buffer, 1, &bCopy);

        TransitionImageLayout(cmd, gtaoSsgiBlur_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
        TransitionImageLayout(cmd, bloomMips_[0].image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
    }, outError);

    if (ok) {
        outGtaoSsgiRgba.resize(gtaoPixels * 4u);
        outBloomRgba.resize(bloomPixels * 4u);
        void* ptr = nullptr;
        vk.vkMapMemory(device_, gtaoBuf.memory, 0, gtaoBytes, 0, &ptr);
        const auto* g16 = static_cast<const uint16_t*>(ptr);
        for (size_t i = 0; i < gtaoPixels * 4u; ++i) outGtaoSsgiRgba[i] = HalfToFloat(g16[i]);
        vk.vkUnmapMemory(device_, gtaoBuf.memory);

        vk.vkMapMemory(device_, bloomBuf.memory, 0, bloomBytes, 0, &ptr);
        const auto* b16 = static_cast<const uint16_t*>(ptr);
        for (size_t i = 0; i < bloomPixels * 4u; ++i) outBloomRgba[i] = HalfToFloat(b16[i]);
        vk.vkUnmapMemory(device_, bloomBuf.memory);
    }

    DestroyBuffer(gtaoBuf);
    DestroyBuffer(bloomBuf);
    return ok;
}

} // namespace chrome::renderer
