#include "engine/jvm_vulkan_scene.h"

#include "assets/font_decoder.h"
#include "assets/texture_decoder.h"
#include "core/diagnostics.h"
#include "level/lightmap_loader.h"
#include "level/zip_reader.h"
#include "renderer/lightmap_atlas.h"
#include "renderer/material_loader.h"
#include "renderer/scene_geometry.h"
#include "script/video_settings.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>

namespace chrome::engine {

namespace {

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool IsEditorOnlyObjectPath(const std::string& meshName) {
    // SRC: RE-008 (Data/Interface/* helpers are editor-only)
    std::string lower = ToLowerAscii(meshName);
    std::replace(lower.begin(), lower.end(), '\\', '/');
    return lower.find("data/interface/") != std::string::npos ||
           lower.find("interface/") == 0;
}

void BuildColumnMajorModelMatrix(const chrome::jvm::RuntimeControlObject& co, float outModel[16]) {
    // SRC: JavaChromeEngine/ControlObject.java:97-336 (RH Y-up basis + scale + worldPos)
    outModel[0]  = co.basisRight[0]   * co.scale[0];
    outModel[1]  = co.basisRight[1]   * co.scale[0];
    outModel[2]  = co.basisRight[2]   * co.scale[0];
    outModel[3]  = 0.0f;
    outModel[4]  = co.basisUp[0]      * co.scale[1];
    outModel[5]  = co.basisUp[1]      * co.scale[1];
    outModel[6]  = co.basisUp[2]      * co.scale[1];
    outModel[7]  = 0.0f;
    outModel[8]  = co.basisForward[0] * co.scale[2];
    outModel[9]  = co.basisForward[1] * co.scale[2];
    outModel[10] = co.basisForward[2] * co.scale[2];
    outModel[11] = 0.0f;
    outModel[12] = co.worldPos[0];
    outModel[13] = co.worldPos[1];
    outModel[14] = co.worldPos[2];
    outModel[15] = 1.0f;
}

void MulMat4ColMajor(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    std::memcpy(out, r, sizeof(r));
}

void BuildSceneUniformsFromCamera(const chrome::jvm::RuntimeCamera& cam,
                                  const chrome::jvm::RuntimeModule& mod,
                                  uint32_t viewportW,
                                  uint32_t viewportH,
                                  float timeSec,
                                  chrome::renderer::GpuSceneUniforms& outUbo) {
    // SRC: ChromeEngine2.c:250590 (FUN_10203290 RH Y-up looking along -Forward), RE-007
    std::memset(&outUbo, 0, sizeof(outUbo));

    const float rx = cam.right[0],   ry = cam.right[1],   rz = cam.right[2];
    const float ux = cam.up[0],      uy = cam.up[1],      uz = cam.up[2];
    const float fx = cam.forward[0], fy = cam.forward[1], fz = cam.forward[2];
    const float px = cam.pos[0],     py = cam.pos[1],     pz = cam.pos[2];

    // View matrix (column-major): rows are right, up, forward; translation is -dot(axis, pos)
    outUbo.view[0]  = rx; outUbo.view[4]  = ry; outUbo.view[8]  = rz; outUbo.view[12] = -(rx * px + ry * py + rz * pz);
    outUbo.view[1]  = ux; outUbo.view[5]  = uy; outUbo.view[9]  = uz; outUbo.view[13] = -(ux * px + uy * py + uz * pz);
    outUbo.view[2]  = fx; outUbo.view[6]  = fy; outUbo.view[10] = fz; outUbo.view[14] = -(fx * px + fy * py + fz * pz);
    outUbo.view[3]  = 0.0f; outUbo.view[7] = 0.0f; outUbo.view[11] = 0.0f; outUbo.view[15] = 1.0f;

    // Vulkan RH_ZO Infinite Reversed-Z projection (near -> 1.0, infinity -> 0.0) with Y-flip (RE-007 / QA-045 / QA-120)
    // Original DX8 CCamera::ComputeProjectionMatrix (FUN_10217240) builds an infinite-far projection
    // (P[2][2]=-1, P[2][3]=-1, P[3][2]=-zNear, P[3][3]=0) so GPU never slices meshes crossing clip_far.
    // Preserves float32 D32_SFLOAT depth precision across large distances and lets CSky::SetData (R=1000000) render unclipped.
    // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), 65317-65339 (FUN_1009056a -> FUN_102a3280 -> FUN_1009068f),
    //      285041-285075 (FUN_10217240), Data/materials/Templates/@PlanetGlow.mtt:26 (depthfunc("lequal", 0))
    // Camera.SetFOV(deg) specifies 4:3 horizontal FOV; Hor+ scaling keeps tan(vFov/2) = 0.75 * tan(hFov4x3/2).
    const float aspect = static_cast<float>(std::max<uint32_t>(1u, viewportW)) /
                         static_cast<float>(std::max<uint32_t>(1u, viewportH));
    const float fovDeg = std::clamp(cam.fovDeg, 10.0f, 160.0f);
    const float fovRad = fovDeg * (3.14159265f / 180.0f);
    const float f = 1.0f / (0.75f * std::tan(fovRad * 0.5f));
    const float zNear = std::max(0.5f, cam.clipNear);
    const float zFar = std::max(zNear + 10.0f, cam.clipFar);

    outUbo.proj[0]  = f / aspect;
    outUbo.proj[5]  = -f;
    outUbo.proj[10] = 0.0f;
    outUbo.proj[11] = -1.0f;
    outUbo.proj[14] = zNear;

    MulMat4ColMajor(outUbo.proj, outUbo.view, outUbo.view_proj);

    outUbo.camera_pos[0] = px;
    outUbo.camera_pos[1] = py;
    outUbo.camera_pos[2] = pz;
    outUbo.camera_pos[3] = timeSec;

    outUbo.clip_params[0] = zNear;
    outUbo.clip_params[1] = zFar;
    outUbo.clip_params[2] = fovDeg;
    outUbo.clip_params[3] = 0.0f;

    outUbo.sun_dir[0] = mod.skySunDir[0];
    outUbo.sun_dir[1] = mod.skySunDir[1];
    outUbo.sun_dir[2] = mod.skySunDir[2];
    outUbo.sun_dir[3] = 0.35f;

    // SRC: JavaChromeEngine/Module.java:477-480 (FogSetType: 0 = none, 1 = linear, 2 = exp, 3 = exp2),
    //      ChromeEngine2.c:284094-284152 (FUN_10214980 / FUN_10214a40 SetFog scales range by cam->farZoom), RE-039A #7
    const float fogZoom = (cam.farZoom > 0.01f) ? cam.farZoom : 1.0f;
    const bool fogActive = (mod.fogType == 1 && mod.fogFar > mod.fogNear) ||
                           ((mod.fogType == 2 || mod.fogType == 3) && mod.fogDensity > 0.0f);
    outUbo.fog_color[0] = mod.fogColor[0];
    outUbo.fog_color[1] = mod.fogColor[1];
    outUbo.fog_color[2] = mod.fogColor[2];
    outUbo.fog_color[3] = fogActive ? 1.0f : 0.0f;

    outUbo.fog_params[0] = mod.fogNear * fogZoom;
    outUbo.fog_params[1] = mod.fogFar * fogZoom;
    outUbo.fog_params[2] = static_cast<float>(mod.fogType);
    outUbo.fog_params[3] = mod.fogDensity / fogZoom;
}

} // namespace

RuntimeModuleGpuScene& JvmVulkanSceneManager::GetOrCreateScene(uint32_t moduleHandle) {
    auto& scene = scenes_[moduleHandle];
    scene.moduleHandle = moduleHandle;
    return scene;
}

void JvmVulkanSceneManager::DestroyModuleScene(uint32_t moduleHandle,
                                               chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    // SRC: RE-028 Section 3 (onModuleDestroyed -> free GPU resources)
    auto it = scenes_.find(moduleHandle);
    if (it == scenes_.end()) {
        return;
    }
    auto& scene = it->second;
    for (uint32_t h : scene.ownedGpuMeshes) {
        vkRenderer.ReleaseMesh(h);
    }
    if (scene.fxQuadMeshHandle != 0) {
        vkRenderer.ReleaseMesh(scene.fxQuadMeshHandle);
        scene.fxQuadMeshHandle = 0;
        scene.fxQuadCapacity = 0;
    }
    if (scene.staticFxTraceMeshHandle != 0) {
        vkRenderer.ReleaseMesh(scene.staticFxTraceMeshHandle);
        scene.staticFxTraceMeshHandle = 0;
        scene.staticFxTraceTriCapacity = 0;
        scene.cachedStaticFxTraceRevision = 0;
        scene.cachedStaticFxTraceDrawItems.clear();
        scene.cachedStaticFxTraceTriCount = 0;
    }
    for (uint32_t h : scene.grassMeshHandles) {
        if (h != 0) vkRenderer.ReleaseMesh(h);
    }
    if (scene.waterMeshHandle != 0) {
        vkRenderer.ReleaseMesh(scene.waterMeshHandle);
    }
    for (auto& [objH, entry] : scene.dynamicMeshes) {
        for (uint32_t h : entry.ownedDynamicMeshHandles) {
            vkRenderer.ReleaseMesh(h);
        }
    }
    for (uint32_t b : scene.ownedMaterialBindings) {
        vkRenderer.ReleaseMaterialBinding(b);
    }
    for (uint32_t h : scene.ownedGpuTextures) {
        vkRenderer.ReleaseTexture(h);
    }
    for (auto& [sprH, avi] : scene.spriteAviTextures) {
        if (avi.vkMatBinding != 0) {
            vkRenderer.ReleaseMaterialBinding(avi.vkMatBinding);
        }
        if (avi.vkTexHandle != 0) {
            vkRenderer.ReleaseTexture(avi.vkTexHandle);
        }
    }
    scenes_.erase(it);
}

size_t JvmVulkanSceneManager::SceneOwnedMeshCount(uint32_t moduleHandle) const {
    auto it = scenes_.find(moduleHandle);
    if (it == scenes_.end()) {
        return 0;
    }
    size_t total = it->second.ownedGpuMeshes.size();
    for (const auto& [objH, entry] : it->second.dynamicMeshes) {
        total += entry.ownedDynamicMeshHandles.size();
    }
    return total;
}

size_t JvmVulkanSceneManager::SceneMaterialBindingCount(uint32_t moduleHandle) const {
    auto it = scenes_.find(moduleHandle);
    if (it == scenes_.end()) {
        return 0;
    }
    return it->second.ownedMaterialBindings.size();
}

void JvmVulkanSceneManager::DestroyAll(chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    std::vector<uint32_t> handles;
    handles.reserve(scenes_.size());
    for (const auto& [h, _] : scenes_) {
        handles.push_back(h);
    }
    for (uint32_t h : handles) {
        DestroyModuleScene(h, vkRenderer);
    }
    // Release process-global bitmap font GPU resources on full shutdown.
    // SRC: ChromeEngine2.c:120052-120063 (FUN_10108050 ReleaseFontsTextures)
    for (const auto& [fontId, res] : globalFontGpuResources_) {
        if (res.vkMatBinding != 0u) {
            vkRenderer.ReleaseMaterialBinding(res.vkMatBinding);
        }
        if (res.vkTexHandle != 0u) {
            vkRenderer.ReleaseTexture(res.vkTexHandle);
        }
    }
    globalFontGpuResources_.clear();
    materialCache_.clear();
}

void JvmVulkanSceneManager::SyncGlobalFontGpuResources(const chrome::jvm::RuntimeJniBridge& bridge,
                                                       chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    // Reconcile process-global font GPU textures with RuntimeJniBridge::loadedFonts_.
    // Frees Vulkan bindings/textures when ReleaseFont (refCount < 1), ReleaseFontTexture, or
    // ReleaseFontsTextures cleared a font entry or its gpuMaterialBinding, while preserving all
    // live font textures across DestroyModuleScene() transitions.
    // SRC: ChromeEngine2.c:119943-120063 (FUN_10107f10/FUN_10107fd0/FUN_10108050),
    //      120114-120118 (FUN_10108110 global CFontMgr DAT_10431a30 -> global CTextureMgr DAT_104bb0a0)
    for (auto it = globalFontGpuResources_.begin(); it != globalFontGpuResources_.end();) {
        const auto* font = bridge.FindLoadedFont(it->first);
        const bool keep =
            font != nullptr &&
            font->loaded &&
            font->gpuMaterialBinding != 0u &&
            font->gpuMaterialBinding == it->second.vkMatBinding &&
            font->resolvedDatPath == it->second.resolvedDatPath &&
            vkRenderer.IsMaterialBindingValid(it->second.vkMatBinding);
        if (!keep) {
            if (it->second.vkMatBinding != 0u) {
                vkRenderer.ReleaseMaterialBinding(it->second.vkMatBinding);
            }
            if (it->second.vkTexHandle != 0u) {
                vkRenderer.ReleaseTexture(it->second.vkTexHandle);
            }
            it = globalFontGpuResources_.erase(it);
        } else {
            ++it;
        }
    }
}

uint32_t JvmVulkanSceneManager::UploadImageFileToVulkan(RuntimeModuleGpuScene& scene,
                                                        const std::filesystem::path& path,
                                                        bool repeat,
                                                        chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    if (path.empty()) {
        return 0;
    }
    // Per-module texture cache so DestroyModuleScene() never leaves dangling GPU texture handles
    // for shared textures across module transitions (e.g. Sterowka.map -> F00-01.map -> Level00.map).
    // SRC: RE-028 Section 3 (per-module GPU resource lifecycle)
    const std::string key = ToLowerAscii(path.string()) + (repeat ? "|R" : "|C");
    auto it = scene.sceneTexPathToHandle.find(key);
    if (it != scene.sceneTexPathToHandle.end()) {
        return it->second;
    }
    if (pumpEventsCallback_) {
        pumpEventsCallback_();
    }

    chrome::assets::RuntimeTexture tex{};
    std::string err;
    if (!chrome::assets::LoadImageFile(path, tex, err) || tex.mips.empty()) {
        return 0;
    }
    std::vector<uint8_t> rgba;
    const auto& mip0 = tex.mips[0];
    if (tex.format == chrome::assets::TextureFormat::DXT1 ||
        tex.format == chrome::assets::TextureFormat::DXT3 ||
        tex.format == chrome::assets::TextureFormat::DXT5) {
        if (!chrome::assets::DecodeDxtMipToRgba8(mip0, tex.format, rgba, err)) {
            return 0;
        }
    } else if (tex.format == chrome::assets::TextureFormat::RGBA8) {
        rgba = mip0.data;
    } else if (tex.format == chrome::assets::TextureFormat::RGB8) {
        const size_t pxCount = static_cast<size_t>(mip0.width) * mip0.height;
        rgba.resize(pxCount * 4u);
        for (size_t i = 0; i < pxCount; ++i) {
            rgba[i * 4 + 0] = mip0.data[i * 3 + 0];
            rgba[i * 4 + 1] = mip0.data[i * 3 + 1];
            rgba[i * 4 + 2] = mip0.data[i * 3 + 2];
            rgba[i * 4 + 3] = 255u;
        }
    } else if (tex.format == chrome::assets::TextureFormat::Gray8) {
        const size_t pxCount = static_cast<size_t>(mip0.width) * mip0.height;
        rgba.resize(pxCount * 4u);
        for (size_t i = 0; i < pxCount; ++i) {
            const uint8_t g = mip0.data[i];
            rgba[i * 4 + 0] = g;
            rgba[i * 4 + 1] = g;
            rgba[i * 4 + 2] = g;
            rgba[i * 4 + 3] = 255u;
        }
    } else {
        return 0;
    }
    uint32_t vkTex = 0;
    if (!vkRenderer.UploadTextureRgba8(mip0.width, mip0.height, rgba.data(), repeat, vkTex, err)) {
        return 0;
    }
    scene.ownedGpuTextures.push_back(vkTex);
    scene.sceneTexPathToHandle[key] = vkTex;
    return vkTex;
}

uint32_t JvmVulkanSceneManager::ResolveOrUploadMaterialBinding(RuntimeModuleGpuScene& scene,
                                                               const std::string& matName,
                                                               uint32_t lightmapTexHandle,
                                                               const std::filesystem::path& dataDir,
                                                               const std::string& levelName,
                                                               chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                                               chrome::renderer::RuntimeMaterialDesc& outDesc) {
    outDesc = {};
    if (matName.empty()) {
        return 0;
    }
    const std::string key = ToLowerAscii(matName);
    auto cached = materialCache_.find(key);
    if (cached != materialCache_.end()) {
        outDesc = cached->second;
    } else {
        const std::filesystem::path matPath = chrome::renderer::ResolveChromeMaterialPath(matName, dataDir);
        if (!matPath.empty()) {
            std::string err;
            chrome::renderer::LoadMaterialFile(matPath, dataDir / "materials", outDesc, err);
        }
        materialCache_[key] = outDesc;
    }

    // SRC: ChromeEngine2.c:296287 (AddressFunc), 321220 (FUN_10242f80 SetTexture)
    uint32_t diffuseHandle = 0;
    if (!outDesc.diffuse_tex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(outDesc.diffuse_tex, dataDir, levelName);
        diffuseHandle = UploadImageFileToVulkan(scene, p, outDesc.diffuse_repeat_wrap, vkRenderer);
    }
    uint32_t detailHandle = 0;
    if (!outDesc.detail_tex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(outDesc.detail_tex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, outDesc.detail_repeat_wrap, vkRenderer);
    } else if (!outDesc.env_tex.empty()) {
        // Bind reflection environment texture into TMU1 slot (binding 1) when detail_tex is unused
        // SRC: ChromeEngine2.c:295053 (TexGen), 296120 (CubeMap), Data/materials/Templates/@Glass1_CUBEENV.mtt:30-35
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(outDesc.env_tex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, true, vkRenderer);
    }

    // Respect material NoLightmaps() directive; otherwise CMaterialMgr::LoadMaterial auto-appends a lightmap pass on lightmapped meshes
    // SRC: ChromeEngine2.c:293427-293544 (FUN_10225c20 s_NoLightmaps), 291864-292045 (CMaterialMgr::LoadMaterial),
    //      291560-291850 (CMaterialMgr::LoadMaterial cache)
    const uint32_t effectiveLmap = (!outDesc.no_lightmaps) ? lightmapTexHandle : 0u;
    const uint64_t matKey = (static_cast<uint64_t>(diffuseHandle & 0x1FFFFFu) << 42) |
                            (static_cast<uint64_t>(detailHandle & 0x1FFFFFu) << 21) |
                            static_cast<uint64_t>(effectiveLmap & 0x1FFFFFu);
    auto mit = scene.materialBindingCache.find(matKey);
    if (mit != scene.materialBindingCache.end()) {
        return mit->second;
    }

    uint32_t binding = 0;
    std::string err;
    if (vkRenderer.CreateMaterialBinding(diffuseHandle, detailHandle, effectiveLmap, binding, err)) {
        scene.materialBindingCache[matKey] = binding;
        scene.ownedMaterialBindings.push_back(binding);
        return binding;
    }
    return 0;
}

void JvmVulkanSceneManager::PopulateAnimatedMaterialBindings(RuntimeModuleGpuScene& scene,
                                                             const std::vector<std::string>& diffuseAnimFrames,
                                                             float diffuseAnimFps,
                                                             bool diffuseRepeatWrap,
                                                             const std::string& detailTex,
                                                             bool detailRepeatWrap,
                                                             const std::string& envTex,
                                                             uint32_t effectiveLmapHandle,
                                                             const std::filesystem::path& dataDir,
                                                             const std::string& levelName,
                                                             chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                                             chrome::renderer::VulkanDrawItem& outItem) {
    // SRC: ChromeEngine2.c:296018-296065 (s_Image up to 8 frames), 296247-296265 (s_AnimFPS), 321139-321155 (FUN_10242f80)
    outItem.anim_frame_count = 0;
    outItem.anim_fps = 0.0f;
    std::memset(outItem.anim_material_bindings, 0, sizeof(outItem.anim_material_bindings));
    if (diffuseAnimFrames.size() <= 1u || diffuseAnimFps <= 0.0f) {
        return;
    }

    uint32_t detailHandle = 0;
    if (!detailTex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(detailTex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, detailRepeatWrap, vkRenderer);
    } else if (!envTex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(envTex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, true, vkRenderer);
    }

    const size_t count = std::min(diffuseAnimFrames.size(), chrome::renderer::kMaxMaterialAnimFrames);
    for (size_t i = 0; i < count; ++i) {
        uint32_t diffuseHandle = 0;
        if (!diffuseAnimFrames[i].empty()) {
            const std::filesystem::path p =
                chrome::renderer::ResolveChromeTexturePath(diffuseAnimFrames[i], dataDir, levelName);
            diffuseHandle = UploadImageFileToVulkan(scene, p, diffuseRepeatWrap, vkRenderer);
        }
        const uint64_t matKey = (static_cast<uint64_t>(diffuseHandle & 0x1FFFFFu) << 42) |
                                (static_cast<uint64_t>(detailHandle & 0x1FFFFFu) << 21) |
                                static_cast<uint64_t>(effectiveLmapHandle & 0x1FFFFFu);
        uint32_t binding = 0;
        if (auto mit = scene.materialBindingCache.find(matKey); mit != scene.materialBindingCache.end()) {
            binding = mit->second;
        } else {
            std::string err;
            if (vkRenderer.CreateMaterialBinding(diffuseHandle, detailHandle, effectiveLmapHandle, binding, err)) {
                scene.materialBindingCache[matKey] = binding;
                scene.ownedMaterialBindings.push_back(binding);
            }
        }
        outItem.anim_material_bindings[i] = (binding != 0u) ? binding : outItem.material_binding;
    }
    outItem.anim_frame_count = static_cast<uint8_t>(count);
    outItem.anim_fps = diffuseAnimFps;
}

uint32_t JvmVulkanSceneManager::UploadMaterialPassBinding(RuntimeModuleGpuScene& scene,
                                                          const chrome::renderer::RuntimeMaterialPass& pass,
                                                          uint32_t lightmapTexHandle,
                                                          const std::filesystem::path& dataDir,
                                                          const std::string& levelName,
                                                          chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass),
    //      321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture)
    uint32_t diffuseHandle = 0;
    if (!pass.diffuse_tex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(pass.diffuse_tex, dataDir, levelName);
        diffuseHandle = UploadImageFileToVulkan(scene, p, pass.diffuse_repeat_wrap, vkRenderer);
    }
    uint32_t detailHandle = 0;
    if (!pass.detail_tex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(pass.detail_tex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, pass.detail_repeat_wrap, vkRenderer);
    } else if (!pass.env_tex.empty()) {
        const std::filesystem::path p = chrome::renderer::ResolveChromeTexturePath(pass.env_tex, dataDir, levelName);
        detailHandle = UploadImageFileToVulkan(scene, p, true, vkRenderer);
    }

    const uint32_t effectiveLmap = pass.uses_lightmap ? lightmapTexHandle : 0u;
    const uint64_t matKey = (static_cast<uint64_t>(diffuseHandle & 0x1FFFFFu) << 42) |
                            (static_cast<uint64_t>(detailHandle & 0x1FFFFFu) << 21) |
                            static_cast<uint64_t>(effectiveLmap & 0x1FFFFFu);
    if (auto mit = scene.materialBindingCache.find(matKey); mit != scene.materialBindingCache.end()) {
        return mit->second;
    }

    uint32_t binding = 0;
    std::string err;
    if (vkRenderer.CreateMaterialBinding(diffuseHandle, detailHandle, effectiveLmap, binding, err)) {
        scene.materialBindingCache[matKey] = binding;
        scene.ownedMaterialBindings.push_back(binding);
        return binding;
    }
    return 0;
}

namespace {
void ApplyExtraMaterialPassToDrawItem(const chrome::renderer::RuntimeMaterialPass& pass,
                                      uint32_t binding,
                                      bool hasLightmap,
                                      uint32_t lmapTex,
                                      uint8_t passIndex,
                                      chrome::renderer::VulkanDrawItem& item) {
    // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass: mat+0x10c[0..3]),
    //      322168-322326 (FUN_10244b60 RD3DMaterial::SetPass)
    item.material_binding = binding;
    item.pass_index = passIndex;
    item.use_lightmap = hasLightmap && pass.uses_lightmap && (lmapTex != 0u);
    item.light_type_mask = pass.light_type_mask;
    item.use_detail = !pass.detail_tex.empty();
    item.detail_additive = !pass.detail_tex.empty() && pass.detail_additive;
    item.detail_op = pass.detail_op;
    item.detail_mul_with_si = pass.detail_mul_with_si;
    item.tmu0_uses_uv1 = pass.tmu0_uses_uv1;
    item.detail_uses_uv0 = pass.detail_uses_uv0;
    item.disable_hdr_additive_boost = pass.disable_hdr_additive_boost;
    item.anim_frame_count = 0;
    item.anim_fps = 0.0f;
    std::memset(item.anim_material_bindings, 0, sizeof(item.anim_material_bindings));
    item.has_tex_mod = pass.tex_mod.AnyActive();
    item.tex_mod_on_detail = pass.tex_mod_on_detail;
    item.tex_mod = pass.tex_mod;
    item.has_detail_tex_mod = pass.detail_tex_mod.AnyActive();
    item.detail_tex_mod = pass.detail_tex_mod;
    item.tfactor_colorgen_rgb = pass.tfactor_colorgen_rgb;
    // SRC: ChromeEngine2.c:322255-322265 (D3DRS_LIGHTING), 322368-322372 (SetMaterial only when Lighting() is set)
    item.emissive_strength = (pass.has_emissive && pass.has_lighting)
                                 ? std::max({pass.emissive_color[0], pass.emissive_color[1], pass.emissive_color[2]})
                                 : 0.0f;
    // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
    item.specular_strength = (pass.has_specular && pass.has_lighting)
                                 ? std::max({pass.specular_color[0], pass.specular_color[1], pass.specular_color[2]})
                                 : 0.0f;
    item.specular_power = pass.specular_power;
    item.has_specular_mask = pass.has_specular_mask;
    item.env_reflect_strength = (pass.detail_tex.empty() && !pass.env_tex.empty()) ? pass.ref_strength : 0.0f;
    item.tmu0_env_texgen = pass.tmu0_env_texgen;
    item.tmu0_planar_texgen = pass.tmu0_planar_texgen;
    item.detail_planar_texgen = pass.detail_planar_texgen;
    // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
    const bool usePassTfRgb = pass.uses_tfactor_color || (pass.detail_op == chrome::renderer::DetailColorOp::PostLightmapMulAdd);
    item.tint_rgba[0] = usePassTfRgb ? pass.tfactor[0] : 1.0f;
    item.tint_rgba[1] = usePassTfRgb ? pass.tfactor[1] : 1.0f;
    item.tint_rgba[2] = usePassTfRgb ? pass.tfactor[2] : 1.0f;
    item.tint_rgba[3] = pass.uses_tfactor_alpha ? pass.tfactor[3] : 1.0f;
    item.unlit = pass.unlit;
    item.cull_mode = pass.cull_mode;
    item.alpha_op = pass.state.alpha_op;
    item.alpha_ref = pass.state.alpha_ref;
    item.blend_mode = pass.state.blend;
    item.has_blend_func_fade = pass.state.has_blend_func_fade;
    item.blend_func_fade = pass.state.blend_func_fade;
    item.fog_mode = pass.state.fog;
    item.sort_bucket = pass.state.bucket;
    item.depth_test = pass.state.depth_test;
    item.depth_write = pass.state.depth_write;
    item.depth_bias = pass.state.depth_bias;
}
} // namespace

void JvmVulkanSceneManager::EnsureStaticSceneUploaded(RuntimeModuleGpuScene& scene,
                                                      const chrome::jvm::RuntimeJniBridge& bridge,
                                                      const chrome::jvm::RuntimeModule& mod,
                                                      chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                                      const std::filesystem::path& gameDir) {
    // SRC: RE-007 / RE-008 / RE-027 / RE-028 (static terrain, skybox CSky, static .map meshes + lightmaps)
    if (scene.staticSceneUploaded || !mod.levelMap) {
        return;
    }
    scene.staticSceneUploaded = true;

    const std::filesystem::path dataDir = gameDir / "Data";
    const std::string levelName = mod.resolvedMapPath.stem().string();

    // 1. Terrain geometry (.height)
    if (mod.heightMap.width > 0 && mod.heightMap.height > 0 && mod.levelMap->terrain.present) {
        chrome::renderer::BuiltTerrainGeometry terrainGeo;
        std::string err;
        if (chrome::renderer::BuildTerrainGeometry(mod.heightMap, mod.levelMap->terrain, terrainGeo, err)) {
            uint32_t meshH = 0;
            if (vkRenderer.UploadMesh(terrainGeo.vertices, terrainGeo.indices, meshH, err)) {
                scene.ownedGpuMeshes.push_back(meshH);
                uint32_t colorTex = 0;
                if (!mod.levelMap->terrain.color_tex.empty()) {
                    const auto p = chrome::renderer::ResolveChromeTexturePath(mod.levelMap->terrain.color_tex, dataDir, levelName);
                    colorTex = UploadImageFileToVulkan(scene, p, false, vkRenderer);
                }
                uint32_t detailTex = 0;
                if (!mod.levelMap->terrain.detail_tex.empty()) {
                    const auto p = chrome::renderer::ResolveChromeTexturePath(mod.levelMap->terrain.detail_tex, dataDir, levelName);
                    detailTex = UploadImageFileToVulkan(scene, p, true, vkRenderer);
                }
                uint32_t shadowTex = 0;
                if (!mod.levelMap->terrain.shadow_tex.empty()) {
                    const auto p = chrome::renderer::ResolveChromeTexturePath(mod.levelMap->terrain.shadow_tex, dataDir, levelName);
                    shadowTex = UploadImageFileToVulkan(scene, p, false, vkRenderer);
                }
                uint32_t binding = 0;
                if (vkRenderer.CreateMaterialBinding(colorTex, detailTex, shadowTex, binding, err)) {
                    scene.ownedMaterialBindings.push_back(binding);
                }
                // Emit 16x16 terrain sectors with GeoMipMap LOD metadata & per-sector AABBs (RE-007 / QA-052 / E11-03)
                // SRC: ChromeEngine2.c:32042-32870 (CMipMapTerrainBlock), 35261-35470 (FUN_10031db0), 187262-187272 (FUN_102030a0)
                scene.terrainSectors = terrainGeo.sectors;
                std::memcpy(scene.terrainLodPatterns, terrainGeo.lod_patterns, sizeof(scene.terrainLodPatterns));
                scene.terrainSectorsX = terrainGeo.sectors_x;
                scene.terrainSectorsZ = terrainGeo.sectors_z;
                scene.terrainStaticDrawIndices.clear();
                if (!terrainGeo.sectors.empty()) {
                    scene.terrainStaticDrawIndices.reserve(terrainGeo.sectors.size());
                    for (const auto& sec : terrainGeo.sectors) {
                        if (sec.index_count == 0) {
                            scene.terrainStaticDrawIndices.push_back(SIZE_MAX);
                            continue;
                        }
                        chrome::renderer::VulkanDrawItem item{};
                        item.mesh_handle = meshH;
                        item.material_binding = binding;
                        item.is_terrain = true;
                        item.use_detail = (detailTex != 0);
                        item.use_lightmap = (shadowTex != 0);
                        item.first_index = sec.first_index;
                        item.index_count = sec.index_count;
                        item.vertex_offset = sec.base_vertex;
                        item.has_custom_bounds = true;
                        std::memcpy(item.custom_aabb_min, sec.aabb_min, sizeof(item.custom_aabb_min));
                        std::memcpy(item.custom_aabb_max, sec.aabb_max, sizeof(item.custom_aabb_max));
                        scene.terrainStaticDrawIndices.push_back(scene.staticDrawItems.size());
                        scene.staticDrawItems.push_back(item);
                    }
                } else {
                    chrome::renderer::VulkanDrawItem item{};
                    item.mesh_handle = meshH;
                    item.material_binding = binding;
                    item.is_terrain = true;
                    item.use_detail = (detailTex != 0);
                    item.use_lightmap = (shadowTex != 0);
                    scene.staticDrawItems.push_back(item);
                }

                // 1b. Terrain horizon plane (CTerrain::RenderHorizon: chunk 0x0001 -> 0x07D2 horizon_mat or "horizon.mat" fallback)
                // SRC: ChromeEngine2.c:33620-34470 (FUN_1002f160, FUN_1002f1a0), 35025 (FUN_10031490 +0x4180=1),
                //      ChromeEngine2.dll:0x10030090-0x100300CF (fallback "horizon.mat" when horizon_mat empty),
                //      Original/Data/materials/Templates/_Horizon.mtt & __T1_Horizon.mtt
                std::vector<chrome::renderer::GpuVertex3D> horizonVerts;
                std::vector<uint32_t> horizonIndices;
                if (chrome::renderer::BuildTerrainHorizonGeometry(mod.levelMap->terrain, horizonVerts, horizonIndices)) {
                    uint32_t horizonMeshH = 0;
                    if (vkRenderer.UploadMesh(horizonVerts, horizonIndices, horizonMeshH, err)) {
                        scene.ownedGpuMeshes.push_back(horizonMeshH);
                        const std::string horizonMatName = !mod.levelMap->terrain.horizon_mat.empty()
                                                               ? mod.levelMap->terrain.horizon_mat
                                                               : std::string("horizon.mat");
                        chrome::renderer::RuntimeMaterialDesc hMatDesc{};
                        uint32_t hBinding = ResolveOrUploadMaterialBinding(
                            scene, horizonMatName, 0u, dataDir, levelName, vkRenderer, hMatDesc);
                        bool hUseDetail = !hMatDesc.detail_tex.empty();
                        // Default horizon.mat uses usermap() for TMU0 (terrain colorTex clamped) and TMU1 (detailTex)
                        // SRC: ChromeEngine2.c:33735-33736, Original/Data/materials/terrain/horizon.mat:15-36
                        if (hMatDesc.diffuse_tex.empty()) {
                            uint32_t userBinding = 0;
                            if (vkRenderer.CreateMaterialBinding(colorTex, detailTex, 0u, userBinding, err)) {
                                scene.ownedMaterialBindings.push_back(userBinding);
                                hBinding = userBinding;
                                hUseDetail = (detailTex != 0u);
                            }
                        }
                        if (hBinding != 0u) {
                            chrome::renderer::VulkanDrawItem hItem{};
                            hItem.mesh_handle = horizonMeshH;
                            hItem.material_binding = hBinding;
                            hItem.is_terrain = false;
                            hItem.is_sky = false;
                            hItem.unlit = true;
                            hItem.use_detail = hUseDetail;
                            hItem.use_lightmap = false;
                            hItem.cull_mode = chrome::renderer::MaterialCullMode::None;
                            hItem.sort_bucket = chrome::renderer::SortBucket::Background;
                            hItem.blend_mode = chrome::renderer::BlendMode::Opaque;
                            hItem.depth_test = false;
                            hItem.depth_write = false;
                            hItem.fog_mode = chrome::renderer::FogMode::Normal;
                            hItem.disable_frustum_cull = true;
                            scene.horizonDrawItem = hItem;
                            scene.hasHorizonDrawItem = true;
                        }
                    }
                }
            }
        }
    }

    // 2. Lightmaps from lmaps.zip (retained on scene so dynamic .map MeshObjects such as doors/actors also receive baked lightmaps)
    // SRC: ChromeEngine2.c:286240-286360 (FUN_10218bc0)
    chrome::renderer::RuntimeLightmapAtlas lmapAtlas;
    auto& parsedLmaps = scene.parsedLmaps;
    parsedLmaps.clear();
    if (mod.hasLmapsZip) {
        chrome::level::RuntimeZipArchive zip;
        std::string err;
        if (zip.Open(mod.lmapsZipPath, err)) {
            for (const auto& entry : zip.Entries()) {
                std::vector<uint8_t> bytes;
                if (zip.ExtractEntry(entry, bytes, err)) {
                    chrome::level::RuntimeLightmapFile lf;
                    if (chrome::level::LoadLightmapMemory(bytes.data(), bytes.size(), lf, err)) {
                        const std::string stem = ToLowerAscii(std::filesystem::path(entry.name).stem().string());
                        parsedLmaps[stem] = std::move(lf);
                    }
                }
            }
        }
    }

    // 3. Skybox (0x0009 -> 0x000B DiskSkyData)
    if (mod.levelMap->sky.valid && !mod.levelMap->sky.mesh_path.empty()) {
        std::filesystem::path skyPath = gameDir / mod.levelMap->sky.mesh_path;
        if (!std::filesystem::exists(skyPath)) {
            skyPath = dataDir / mod.levelMap->sky.mesh_path;
        }
        chrome::level::Runtime3daMesh skyMesh;
        std::string err;
        if (std::filesystem::exists(skyPath) && chrome::level::Load3daFile(skyPath, skyMesh, err)) {
            std::vector<chrome::renderer::BuiltSubmesh> subs;
            if (chrome::renderer::Build3daSubmeshes(skyMesh, nullptr, nullptr, subs, err, true)) {
                // SRC: ChromeEngine2.dll:0x10035416-0x10035498 (CSky::SetData computes sky mesh radius and scales root uniformly)
                float skyBoundRadius = 0.0f;
                for (const auto& sub : subs) {
                    for (const auto& v : sub.vertices) {
                        const float r = std::sqrt(v.pos[0] * v.pos[0] + v.pos[1] * v.pos[1] + v.pos[2] * v.pos[2]);
                        if (r > skyBoundRadius) skyBoundRadius = r;
                    }
                }
                for (const auto& sub : subs) {
                    uint32_t meshH = 0;
                    if (!vkRenderer.UploadMesh(sub.vertices, sub.indices, meshH, err)) continue;
                    scene.ownedGpuMeshes.push_back(meshH);
                    chrome::renderer::RuntimeMaterialDesc matDesc{};
                    const uint32_t binding = ResolveOrUploadMaterialBinding(
                        scene, sub.material_name, 0, dataDir, levelName, vkRenderer, matDesc);
                    chrome::renderer::VulkanDrawItem item{};
                    item.mesh_handle = meshH;
                    item.material_binding = binding;
                    // SRC: ChromeEngine2.c:36910 (CSky::Render -> FUN_100242e0), 293191 (FUN_10225c20 SortWeight),
                    //      ChromeEngine2.dll:0x10035416-0x10035498 (CSky::SetData uniform scale to 1000000.0f / R),
                    //      Data/Materials/Templates/_Planeta_Blending.mtt:27-34 (BlendFunc("one","one"), DepthFunc("always",0), SortWeight("preopaque"))
                    item.is_sky = true;
                    item.follow_camera_translation = true;
                    item.sky_bound_radius = skyBoundRadius;
                    item.use_detail = !matDesc.detail_tex.empty();
                    item.detail_additive = !matDesc.detail_tex.empty() && matDesc.detail_additive;
                    item.detail_op = matDesc.detail_op;
                    item.detail_mul_with_si = matDesc.detail_mul_with_si;
                    item.tmu0_uses_uv1 = matDesc.tmu0_uses_uv1;
                    item.detail_uses_uv0 = matDesc.detail_uses_uv0;
                    item.disable_hdr_additive_boost = matDesc.disable_hdr_additive_boost;
                    PopulateAnimatedMaterialBindings(
                        scene, matDesc.diffuse_anim_frames, matDesc.diffuse_anim_fps, matDesc.diffuse_repeat_wrap,
                        matDesc.detail_tex, matDesc.detail_repeat_wrap, matDesc.env_tex, 0u,
                        dataDir, levelName, vkRenderer, item);
                    item.has_tex_mod = matDesc.tex_mod.AnyActive();
                    item.tex_mod_on_detail = matDesc.tex_mod_on_detail;
                    item.tex_mod = matDesc.tex_mod;
                    item.has_detail_tex_mod = matDesc.detail_tex_mod.AnyActive();
                    item.detail_tex_mod = matDesc.detail_tex_mod;
                    item.tmu0_planar_texgen = matDesc.tmu0_planar_texgen;
                    item.detail_planar_texgen = matDesc.detail_planar_texgen;
                    item.tfactor_colorgen_rgb = matDesc.tfactor_colorgen_rgb;
                    item.cull_mode = matDesc.cull_mode;
                    item.alpha_op = matDesc.state.alpha_op;
                    item.alpha_ref = matDesc.state.alpha_ref;
                    item.blend_mode = matDesc.state.blend;
                    item.depth_test = false;
                    item.depth_write = false;
                    item.fog_mode = chrome::renderer::FogMode::NoFog;
                    item.sort_bucket = (matDesc.state.bucket == chrome::renderer::SortBucket::PreOpaque)
                                           ? chrome::renderer::SortBucket::PreOpaque
                                           : chrome::renderer::SortBucket::Background;
                    scene.staticDrawItems.push_back(item);
                    for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
                        const auto& ep = matDesc.extra_passes[pi];
                        if (!ep.has_visible_output) continue;
                        const uint32_t epBind = UploadMaterialPassBinding(
                            scene, ep, 0u, dataDir, levelName, vkRenderer);
                        if (epBind == 0u) continue;
                        chrome::renderer::VulkanDrawItem epItem = item;
                        ApplyExtraMaterialPassToDrawItem(
                            ep, epBind, false, 0u, static_cast<uint8_t>(pi + 1u), epItem);
                        epItem.is_sky = true;
                        epItem.follow_camera_translation = true;
                        epItem.depth_test = false;
                        epItem.depth_write = false;
                        epItem.fog_mode = chrome::renderer::FogMode::NoFog;
                        epItem.sort_bucket = (ep.state.bucket == chrome::renderer::SortBucket::PreOpaque)
                                                 ? chrome::renderer::SortBucket::PreOpaque
                                                 : chrome::renderer::SortBucket::Background;
                        scene.staticDrawItems.push_back(epItem);
                    }
                }
            }
        }
    }

    // 4. Static .map objects without JVM instances (FUN_1009f420)
    // E11-03: Large non-lightmapped static meshes (>= 600 cm, non-animated materials) are spatially batched
    // into 60x60 m cells; small/lightmapped/animated meshes keep individual/shared GPU draws.
    // SRC: ChromeEngine2.c:289222-289310 (FUN_1021c730), 20209-20246 (FUN_1001a8e0 r_dist_cull),
    //      docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.2
    struct StagedStaticDraw {
        chrome::renderer::VulkanDrawItem item;
        std::string materialName;
        bool hasLightmap = false;
        uint32_t lightmapBank = 0;
    };
    struct SharedStaticNoLmapSub {
        uint32_t meshHandle = 0;
        std::string materialName;
        float objectLocalMaxExtent = 0.0f; // SRC: ChromeEngine2.c:20222-20228 (FUN_1001a8e0 whole-object extent)
    };
    struct CachedCpuNoLmap3da {
        std::vector<chrome::renderer::BuiltSubmesh> subs;
        float objectLocalMaxExtent = 0.0f;
    };
    struct SpatialBatchChunk {
        std::vector<chrome::renderer::GpuVertex3D> verts;
        std::vector<uint32_t> indices;
        float aabbMin[3] = {1e30f, 1e30f, 1e30f};
        float aabbMax[3] = {-1e30f, -1e30f, -1e30f};
        float maxObjExtent = 0.0f;
    };
    struct SpatialCellKey {
        int32_t cx = 0;
        int32_t cz = 0;
        bool operator==(const SpatialCellKey& o) const { return cx == o.cx && cz == o.cz; }
    };
    struct SpatialCellKeyHash {
        size_t operator()(const SpatialCellKey& k) const {
            return (static_cast<size_t>(static_cast<uint32_t>(k.cx)) * 73856093u) ^
                   (static_cast<size_t>(static_cast<uint32_t>(k.cz)) * 19349663u);
        }
    };
    struct ResolvedMatEntry {
        uint32_t binding = 0;
        chrome::renderer::RuntimeMaterialDesc desc{};
    };

    std::vector<StagedStaticDraw> stagedDraws;
    std::unordered_map<std::string, chrome::level::Runtime3daMesh> local3daCache;
    std::unordered_map<std::string, std::vector<SharedStaticNoLmapSub>> staticNoLmapGpuCache;
    std::unordered_map<std::string, CachedCpuNoLmap3da> staticNoLmapCpuCache;
    std::unordered_map<std::string, ResolvedMatEntry> noLmapMatResolveCache;

    auto resolveNoLmapMat = [&](const std::string& matName) -> const ResolvedMatEntry& {
        const std::string k = ToLowerAscii(matName);
        if (auto it = noLmapMatResolveCache.find(k); it != noLmapMatResolveCache.end()) {
            return it->second;
        }
        ResolvedMatEntry entry{};
        entry.binding = ResolveOrUploadMaterialBinding(
            scene, matName, 0u, dataDir, levelName, vkRenderer, entry.desc);
        return noLmapMatResolveCache.emplace(k, std::move(entry)).first->second;
    };

    auto configureItemFromMatDesc = [&](chrome::renderer::VulkanDrawItem& item,
                                        const chrome::renderer::RuntimeMaterialDesc& matDesc,
                                        bool hasLmap,
                                        uint32_t lmapTex,
                                        bool skipTfactorRgbMul = false) {
        // SRC: ChromeEngine2.c:293427-293544 (FUN_10225c20 s_NoLightmaps), 291864-292045 (auto-lightmap pass)
        const bool useLmap = hasLmap && !matDesc.no_lightmaps && (lmapTex != 0u);
        item.use_lightmap = useLmap;
        item.light_type_mask = matDesc.light_type_mask;
        item.use_detail = !matDesc.detail_tex.empty();
        item.detail_additive = !matDesc.detail_tex.empty() && matDesc.detail_additive;
        item.detail_op = matDesc.detail_op;
        item.detail_mul_with_si = matDesc.detail_mul_with_si;
        item.tmu0_uses_uv1 = matDesc.tmu0_uses_uv1;
        item.detail_uses_uv0 = matDesc.detail_uses_uv0;
        item.disable_hdr_additive_boost = matDesc.disable_hdr_additive_boost;
        PopulateAnimatedMaterialBindings(
            scene, matDesc.diffuse_anim_frames, matDesc.diffuse_anim_fps, matDesc.diffuse_repeat_wrap,
            matDesc.detail_tex, matDesc.detail_repeat_wrap, matDesc.env_tex,
            (!matDesc.no_lightmaps) ? lmapTex : 0u,
            dataDir, levelName, vkRenderer, item);
        item.has_tex_mod = matDesc.tex_mod.AnyActive();
        item.tex_mod_on_detail = matDesc.tex_mod_on_detail;
        item.tex_mod = matDesc.tex_mod;
        item.has_detail_tex_mod = matDesc.detail_tex_mod.AnyActive();
        item.detail_tex_mod = matDesc.detail_tex_mod;
        item.tfactor_colorgen_rgb = matDesc.tfactor_colorgen_rgb;
        // SRC: ChromeEngine2.c:322255-322265 (D3DRS_LIGHTING), 322368-322372 (SetMaterial only when Lighting() is set)
        item.emissive_strength = (matDesc.has_emissive && matDesc.has_lighting)
                                     ? std::max({matDesc.emissive_color[0], matDesc.emissive_color[1], matDesc.emissive_color[2]})
                                     : 0.0f;
        // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
        item.specular_strength = (matDesc.has_specular && matDesc.has_lighting)
                                     ? std::max({matDesc.specular_color[0], matDesc.specular_color[1], matDesc.specular_color[2]})
                                     : 0.0f;
        item.specular_power = matDesc.specular_power;
        item.has_specular_mask = matDesc.has_specular_mask;
        item.env_reflect_strength = (matDesc.detail_tex.empty() && !matDesc.env_tex.empty()) ? matDesc.ref_strength : 0.0f;
        item.tmu0_env_texgen = matDesc.tmu0_env_texgen;
        item.tmu0_planar_texgen = matDesc.tmu0_planar_texgen;
        item.detail_planar_texgen = matDesc.detail_planar_texgen;
        // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
        if (!skipTfactorRgbMul && (matDesc.uses_tfactor_color || matDesc.detail_op == chrome::renderer::DetailColorOp::PostLightmapMulAdd)) {
            item.tint_rgba[0] *= matDesc.tfactor[0];
            item.tint_rgba[1] *= matDesc.tfactor[1];
            item.tint_rgba[2] *= matDesc.tfactor[2];
        }
        if (matDesc.uses_tfactor_alpha) {
            item.tint_rgba[3] *= matDesc.tfactor[3];
        }
        item.unlit = matDesc.unlit && !useLmap;
        item.cull_mode = matDesc.cull_mode;
        item.alpha_op = matDesc.state.alpha_op;
        item.alpha_ref = matDesc.state.alpha_ref;
        item.blend_mode = matDesc.state.blend;
        item.fog_mode = matDesc.state.fog;
        item.sort_bucket = matDesc.state.bucket;
        item.depth_test = matDesc.state.depth_test;
        item.depth_write = matDesc.state.depth_write;
        item.depth_bias = matDesc.state.depth_bias;
    };

    static constexpr float kSpatialBatchCellCm = 6000.0f; // 60 m x 60 m cells (E11-03 §4.3.2)
    static constexpr size_t kMaxBatchVertsPerChunk = 65000u;
    std::unordered_map<SpatialCellKey,
                       std::unordered_map<std::string, std::vector<SpatialBatchChunk>>,
                       SpatialCellKeyHash> largeStaticCellBatches;

    size_t uploadedStaticObjects = 0;
    for (const auto& mapObj : mod.levelMap->objects) {
        if (mapObj.mesh_name.empty() || IsEditorOnlyObjectPath(mapObj.mesh_name)) {
            continue;
        }
        // Skip objects that have a live dynamic JVM instance (rendered in SyncDynamicMeshes);
        // keep static .map MeshObjects (isStaticMapMesh) here so they preserve lightmaps and static batching.
        // SRC: ChromeEngine2.c:22706 (ChunkLoadGameObject), 289222-289310 (FUN_1021c730)
        if (auto it = mod.mapObjectIdToHandle.find(mapObj.object_id); it != mod.mapObjectIdToHandle.end()) {
            const auto* mo = bridge.FindMeshObject(it->second);
            if (!mo || !mo->isStaticMapMesh) {
                continue;
            }
        }
        if (pumpEventsCallback_ && (++uploadedStaticObjects % 16u) == 0u) {
            pumpEventsCallback_();
        }
        std::string meshKey = ToLowerAscii(mapObj.mesh_name);
        // Lookup baked lightmap by "<mesh_stem>_<object_id>" (matching CLightmapMgr::GetFileName FUN_10218bc0)
        // SRC: ChromeEngine2.c:286240-286360 (FUN_10218bc0: FUN_101ffbe0(mesh_name) + sprintf("_%d.lmap", object_id))
        const chrome::level::RuntimeLightmapFile* lmapPtr = nullptr;
        {
            const std::string meshStem = ToLowerAscii(std::filesystem::path(mapObj.mesh_name).stem().string());
            const std::string lmapKey = meshStem + "_" + std::to_string(mapObj.object_id);
            if (auto lit = parsedLmaps.find(lmapKey); lit != parsedLmaps.end()) {
                lmapPtr = &lit->second;
            } else if (!mapObj.instance_name.empty()) {
                if (auto lit2 = parsedLmaps.find(ToLowerAscii(mapObj.instance_name)); lit2 != parsedLmaps.end()) {
                    lmapPtr = &lit2->second;
                }
            }
        }

        auto computeMatrixMaxScale = [](const float m[16]) -> float {
            const float sx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            const float sy = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
            const float sz = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
            return std::max({sx, sy, sz, 1.0f});
        };

        const float worldScale = computeMatrixMaxScale(mapObj.world_matrix);

        if (lmapPtr == nullptr) {
            auto cpuIt = staticNoLmapCpuCache.find(meshKey);
            if (cpuIt == staticNoLmapCpuCache.end()) {
                auto meshIt = local3daCache.find(meshKey);
                if (meshIt == local3daCache.end()) {
                    std::filesystem::path p = gameDir / mapObj.mesh_name;
                    if (!std::filesystem::exists(p)) p = dataDir / mapObj.mesh_name;
                    if (!std::filesystem::exists(p)) continue;
                    chrome::level::Runtime3daMesh m;
                    std::string err;
                    if (!chrome::level::Load3daFile(p, m, err)) continue;
                    meshIt = local3daCache.emplace(meshKey, std::move(m)).first;
                }
                CachedCpuNoLmap3da cachedCpu{};
                std::string err;
                if (!chrome::renderer::Build3daSubmeshes(meshIt->second, nullptr, nullptr, cachedCpu.subs, err, true)) {
                    continue;
                }
                float objMin[3] = {1e30f, 1e30f, 1e30f};
                float objMax[3] = {-1e30f, -1e30f, -1e30f};
                bool hasObjVerts = false;
                for (const auto& sub : cachedCpu.subs) {
                    for (const auto& v : sub.vertices) {
                        objMin[0] = std::min(objMin[0], v.pos[0]);
                        objMin[1] = std::min(objMin[1], v.pos[1]);
                        objMin[2] = std::min(objMin[2], v.pos[2]);
                        objMax[0] = std::max(objMax[0], v.pos[0]);
                        objMax[1] = std::max(objMax[1], v.pos[1]);
                        objMax[2] = std::max(objMax[2], v.pos[2]);
                        hasObjVerts = true;
                    }
                }
                cachedCpu.objectLocalMaxExtent = hasObjVerts
                    ? std::max({objMax[0] - objMin[0], objMax[1] - objMin[1], objMax[2] - objMin[2]})
                    : 0.0f;
                cpuIt = staticNoLmapCpuCache.emplace(meshKey, std::move(cachedCpu)).first;
            }

            const float objWorldMaxExtent = cpuIt->second.objectLocalMaxExtent * worldScale;
            // Batch large (>= 600 cm) non-lightmapped static meshes with static materials into 60x60 m cells
            // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.2
            bool canBatchWholeObj = (objWorldMaxExtent >= 600.0f && !cpuIt->second.subs.empty());
            if (canBatchWholeObj) {
                for (const auto& sub : cpuIt->second.subs) {
                    const auto& rm = resolveNoLmapMat(sub.material_name);
                    if (rm.desc.tex_mod.AnyActive() || rm.desc.detail_tex_mod.AnyActive() ||
                        rm.desc.diffuse_anim_frames.size() > 1u ||
                        rm.desc.tfactor_colorgen_rgb.func != chrome::renderer::TexModWaveFunc::None ||
                        sub.vertices.size() >= kMaxBatchVertsPerChunk) {
                        canBatchWholeObj = false;
                        break;
                    }
                }
            }
            if (canBatchWholeObj) {
                const SpatialCellKey ck{
                    static_cast<int32_t>(std::floor(mapObj.world_matrix[12] / kSpatialBatchCellCm)),
                    static_cast<int32_t>(std::floor(mapObj.world_matrix[14] / kSpatialBatchCellCm))
                };
                auto& matMap = largeStaticCellBatches[ck];
                for (const auto& sub : cpuIt->second.subs) {
                    auto& chunks = matMap[ToLowerAscii(sub.material_name)];
                    if (chunks.empty() || chunks.back().verts.size() + sub.vertices.size() > kMaxBatchVertsPerChunk) {
                        chunks.emplace_back();
                    }
                    auto& ch = chunks.back();
                    ch.maxObjExtent = std::max(ch.maxObjExtent, objWorldMaxExtent);
                    chrome::renderer::AppendTransformedVerticesForBatch(
                        sub.vertices, sub.indices, mapObj.world_matrix,
                        false, 1.0f, ch.verts, ch.indices, ch.aabbMin, ch.aabbMax);
                }
                continue;
            }

            // Small (< 600 cm) or animated-material non-lightmapped static object: shared GPU mesh per .3da
            auto gpuIt = staticNoLmapGpuCache.find(meshKey);
            if (gpuIt == staticNoLmapGpuCache.end()) {
                std::vector<SharedStaticNoLmapSub> newCachedSubs;
                std::string err;
                for (const auto& sub : cpuIt->second.subs) {
                    uint32_t meshH = 0;
                    if (!vkRenderer.UploadMesh(sub.vertices, sub.indices, meshH, err)) continue;
                    scene.ownedGpuMeshes.push_back(meshH);
                    newCachedSubs.push_back({meshH, sub.material_name, cpuIt->second.objectLocalMaxExtent});
                }
                gpuIt = staticNoLmapGpuCache.emplace(meshKey, std::move(newCachedSubs)).first;
            }
            for (const auto& cachedSub : gpuIt->second) {
                StagedStaticDraw sd{};
                sd.item.mesh_handle = cachedSub.meshHandle;
                std::memcpy(sd.item.model, mapObj.world_matrix, sizeof(sd.item.model));
                sd.item.allow_dist_cull = true; // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0)
                sd.item.cull_object_max_extent = objWorldMaxExtent;
                sd.materialName = cachedSub.materialName;
                sd.hasLightmap = false;
                sd.lightmapBank = 0;
                stagedDraws.push_back(std::move(sd));
            }
            continue;
        }

        // Lightmapped static object (unique UV_lmap per object_id)
        auto meshIt = local3daCache.find(meshKey);
        if (meshIt == local3daCache.end()) {
            std::filesystem::path p = gameDir / mapObj.mesh_name;
            if (!std::filesystem::exists(p)) p = dataDir / mapObj.mesh_name;
            if (!std::filesystem::exists(p)) continue;
            chrome::level::Runtime3daMesh m;
            std::string err;
            if (!chrome::level::Load3daFile(p, m, err)) continue;
            meshIt = local3daCache.emplace(meshKey, std::move(m)).first;
        }

        std::vector<chrome::renderer::BuiltSubmesh> subs;
        std::string err;
        if (!chrome::renderer::Build3daSubmeshes(meshIt->second, lmapPtr, &lmapAtlas, subs, err, true)) {
            continue;
        }

        float objMin[3] = {1e30f, 1e30f, 1e30f};
        float objMax[3] = {-1e30f, -1e30f, -1e30f};
        bool hasObjVerts = false;
        for (const auto& sub : subs) {
            for (const auto& v : sub.vertices) {
                objMin[0] = std::min(objMin[0], v.pos[0]);
                objMin[1] = std::min(objMin[1], v.pos[1]);
                objMin[2] = std::min(objMin[2], v.pos[2]);
                objMax[0] = std::max(objMax[0], v.pos[0]);
                objMax[1] = std::max(objMax[1], v.pos[1]);
                objMax[2] = std::max(objMax[2], v.pos[2]);
                hasObjVerts = true;
            }
        }
        const float objLocalMaxExtent = hasObjVerts
            ? std::max({objMax[0] - objMin[0], objMax[1] - objMin[1], objMax[2] - objMin[2]})
            : 0.0f;

        for (const auto& sub : subs) {
            uint32_t meshH = 0;
            if (!vkRenderer.UploadMesh(sub.vertices, sub.indices, meshH, err)) continue;
            scene.ownedGpuMeshes.push_back(meshH);

            StagedStaticDraw sd{};
            sd.item.mesh_handle = meshH;
            std::memcpy(sd.item.model, mapObj.world_matrix, sizeof(sd.item.model));
            sd.item.allow_dist_cull = true; // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0)
            sd.item.cull_object_max_extent = objLocalMaxExtent * worldScale;
            sd.materialName = sub.material_name;
            sd.hasLightmap = sub.has_lightmap;
            sd.lightmapBank = sub.lightmap_bank_index;
            stagedDraws.push_back(std::move(sd));
        }
    }

    // Flush spatially batched large static meshes (60x60 m cells) into scene.staticDrawItems
    for (auto& [cellKey, matMap] : largeStaticCellBatches) {
        (void)cellKey;
        for (auto& [matLower, chunks] : matMap) {
            const auto& rm = resolveNoLmapMat(matLower);
            for (const auto& ch : chunks) {
                if (ch.verts.empty() || ch.indices.empty()) continue;
                uint32_t meshH = 0;
                std::string err;
                if (!vkRenderer.UploadMesh(ch.verts, ch.indices, meshH, err)) continue;
                scene.ownedGpuMeshes.push_back(meshH);

                chrome::renderer::VulkanDrawItem di{};
                di.mesh_handle = meshH;
                di.material_binding = rm.binding;
                di.allow_dist_cull = true;
                di.cull_object_max_extent = ch.maxObjExtent;
                di.has_custom_bounds = true;
                std::memcpy(di.custom_aabb_min, ch.aabbMin, sizeof(di.custom_aabb_min));
                std::memcpy(di.custom_aabb_max, ch.aabbMax, sizeof(di.custom_aabb_max));
                configureItemFromMatDesc(di, rm.desc, false, 0u, false);
                scene.staticDrawItems.push_back(di);
                for (size_t pi = 0; pi < rm.desc.extra_passes.size(); ++pi) {
                    const auto& ep = rm.desc.extra_passes[pi];
                    if (!ep.has_visible_output) continue;
                    const uint32_t epBind = UploadMaterialPassBinding(
                        scene, ep, 0u, dataDir, levelName, vkRenderer);
                    if (epBind == 0u) continue;
                    chrome::renderer::VulkanDrawItem epItem = di;
                    ApplyExtraMaterialPassToDrawItem(
                        ep, epBind, false, 0u, static_cast<uint8_t>(pi + 1u), epItem);
                    scene.staticDrawItems.push_back(epItem);
                }
            }
        }
    }

    // 4b. Static vegetation trees from 0x0008->0x000C (CTrees::LoadChunk / CTrees::LoadTreeType)
    // E11-03: Spatial Cell Batching (60x60 m cells) + .3da LOD1/LOD2 + exact per-tree param_64 via uv1.x bit-9 diffuse!
    // SRC: ChromeEngine2.c:49315-49405 (CTrees::LoadChunk), 45178-45180 (visFar/lodFactor), 46450-46767 (CTrees spatial grid/LOD),
    //      26340-26380 (CMesh::CreateTree _0.._2), 49495 (param_64), Data/Materials/Templates/_Grass.mtt:23-24,
    //      scripts/build_shaders_spv.py:717-725
    struct TreeTypeLodCpu {
        uint32_t lodCount = 1u;
        float radius = 500.0f;
        std::vector<chrome::renderer::BuiltSubmesh> lodSubs[3];
    };
    std::unordered_map<std::string, TreeTypeLodCpu> treeTypeCpuCache;
    std::unordered_map<SpatialCellKey, std::vector<size_t>, SpatialCellKeyHash> treeIndicesByCell;

    for (size_t ti = 0; ti < mod.levelMap->trees.size(); ++ti) {
        const auto& treeInst = mod.levelMap->trees[ti];
        if (treeInst.tree_type_index >= mod.levelMap->tree_types.size()) continue;
        const auto& tt = mod.levelMap->tree_types[treeInst.tree_type_index];
        if (tt.kind == 2 || tt.path.empty()) continue;

        const std::string treeKey = ToLowerAscii(tt.path);
        if (treeTypeCpuCache.find(treeKey) == treeTypeCpuCache.end()) {
            auto meshIt = local3daCache.find(treeKey);
            if (meshIt == local3daCache.end()) {
                std::filesystem::path p = gameDir / tt.path;
                if (!std::filesystem::exists(p)) p = dataDir / tt.path;
                if (!std::filesystem::exists(p)) continue;
                chrome::level::Runtime3daMesh m;
                std::string err;
                if (!chrome::level::Load3daFile(p, m, err)) continue;
                meshIt = local3daCache.emplace(treeKey, std::move(m)).first;
            }
            TreeTypeLodCpu cpu{};
            cpu.lodCount = std::min<uint32_t>(3u, chrome::renderer::Count3daLodLevels(meshIt->second));
            std::string err;
            for (uint32_t l = 0u; l < cpu.lodCount; ++l) {
                chrome::renderer::Build3daSubmeshes(
                    meshIt->second, nullptr, nullptr, cpu.lodSubs[l], err, true, static_cast<int32_t>(l));
            }
            float bMin[3] = {1e30f, 1e30f, 1e30f};
            float bMax[3] = {-1e30f, -1e30f, -1e30f};
            bool anyV = false;
            for (const auto& sub : cpu.lodSubs[0]) {
                for (const auto& v : sub.vertices) {
                    for (int ax = 0; ax < 3; ++ax) {
                        bMin[ax] = std::min(bMin[ax], v.pos[ax]);
                        bMax[ax] = std::max(bMax[ax], v.pos[ax]);
                    }
                    anyV = true;
                }
            }
            if (anyV) {
                const float hx = 0.5f * (bMax[0] - bMin[0]);
                const float hy = 0.5f * (bMax[1] - bMin[1]);
                const float hz = 0.5f * (bMax[2] - bMin[2]);
                cpu.radius = std::max(100.0f, std::sqrt(hx * hx + hy * hy + hz * hz));
            }
            treeTypeCpuCache.emplace(treeKey, std::move(cpu));
        }

        const SpatialCellKey ck{
            static_cast<int32_t>(std::floor(treeInst.world_matrix[12] / kSpatialBatchCellCm)),
            static_cast<int32_t>(std::floor(treeInst.world_matrix[14] / kSpatialBatchCellCm))
        };
        treeIndicesByCell[ck].push_back(ti);
    }

    scene.batchedTreeCells.clear();
    scene.batchedTreeCells.reserve(treeIndicesByCell.size());
    size_t processedTreeCells = 0;
    for (const auto& [ck, treeIdxList] : treeIndicesByCell) {
        (void)ck;
        if (pumpEventsCallback_ && (++processedTreeCells % 8u) == 0u) {
            pumpEventsCallback_();
        }
        RuntimeModuleGpuScene::StaticTreeBatchCell cell{};
        cell.aabbMin[0] = cell.aabbMin[1] = cell.aabbMin[2] = 1e30f;
        cell.aabbMax[0] = cell.aabbMax[1] = cell.aabbMax[2] = -1e30f;
        cell.lodFactor = 0.3f; // SRC: ChromeEngine2.c:45180 (CTrees+0x20e0)
        float sumRadius = 0.0f;
        uint32_t countRadius = 0u;
        uint32_t cellMaxLod = 1u;

        for (size_t ti : treeIdxList) {
            const auto& treeInst = mod.levelMap->trees[ti];
            const auto& tt = mod.levelMap->tree_types[treeInst.tree_type_index];
            auto it = treeTypeCpuCache.find(ToLowerAscii(tt.path));
            if (it == treeTypeCpuCache.end()) continue;
            cellMaxLod = std::max(cellMaxLod, it->second.lodCount);
            sumRadius += it->second.radius;
            ++countRadius;
        }
        cell.lodCount = std::clamp(cellMaxLod, 1u, 3u);
        cell.avgTreeRadius = (countRadius > 0u) ? (sumRadius / static_cast<float>(countRadius)) : 500.0f;

        for (uint32_t lod = 0u; lod < cell.lodCount; ++lod) {
            struct TreeBucket {
                std::string matLower;
                bool useVertexDiffuseUv1 = true;
                float quantizedShade = 1.0f;
                std::vector<SpatialBatchChunk> chunks;
            };
            std::unordered_map<std::string, TreeBucket> buckets;

            for (size_t ti : treeIdxList) {
                const auto& treeInst = mod.levelMap->trees[ti];
                const auto& tt = mod.levelMap->tree_types[treeInst.tree_type_index];
                auto it = treeTypeCpuCache.find(ToLowerAscii(tt.path));
                if (it == treeTypeCpuCache.end()) continue;
                const uint32_t useLod = std::min(lod, it->second.lodCount - 1u);
                const auto& subs = it->second.lodSubs[useLod];
                // Per-tree baked terrain shadow/light brightness (DiskTreeInstance::param_64 at +0x48 / CTreeInstance+0x64)
                // SRC: ChromeEngine2.c:49495, 49510 (FUN_1004bc50), Data/Materials/Templates/TreeInst.vsh:28
                const float treeShade = (treeInst.param_64 > 0.0f && treeInst.param_64 <= 1.0f) ? treeInst.param_64 : 1.0f;

                for (const auto& sub : subs) {
                    if (sub.vertices.empty() || sub.indices.empty()) continue;
                    const std::string matLower = ToLowerAscii(sub.material_name);
                    const auto& rm = resolveNoLmapMat(matLower);
                    // Bit-9 per-vertex diffuse uv1.x preserves exact per-tree param_64 whenever uv1 is unused by material
                    // SRC: Data/Materials/Templates/_Grass.mtt:23-24, scripts/build_shaders_spv.py:717-725
                    const bool canUseUv1Diffuse =
                        rm.desc.detail_tex.empty() && !rm.desc.tmu0_uses_uv1 &&
                        !rm.desc.tex_mod_on_detail && !rm.desc.detail_tex_mod.AnyActive();
                    const int shadeBin = canUseUv1Diffuse ? -1 : std::clamp(static_cast<int>(std::lround(treeShade * 16.0f)), 1, 16);
                    const std::string bucketKey = canUseUv1Diffuse
                        ? matLower
                        : (matLower + "#" + std::to_string(shadeBin));

                    auto& bucket = buckets[bucketKey];
                    if (bucket.matLower.empty()) {
                        bucket.matLower = matLower;
                        bucket.useVertexDiffuseUv1 = canUseUv1Diffuse;
                        bucket.quantizedShade = canUseUv1Diffuse ? 1.0f : (static_cast<float>(shadeBin) / 16.0f);
                    }
                    if (bucket.chunks.empty() ||
                        bucket.chunks.back().verts.size() + sub.vertices.size() > kMaxBatchVertsPerChunk) {
                        bucket.chunks.emplace_back();
                    }
                    auto& ch = bucket.chunks.back();
                    chrome::renderer::AppendTransformedVerticesForBatch(
                        sub.vertices, sub.indices, treeInst.world_matrix,
                        canUseUv1Diffuse, treeShade, ch.verts, ch.indices, ch.aabbMin, ch.aabbMax);
                }
            }

            for (auto& [bk, bucket] : buckets) {
                (void)bk;
                const auto& rm = resolveNoLmapMat(bucket.matLower);
                for (const auto& ch : bucket.chunks) {
                    if (ch.verts.empty() || ch.indices.empty()) continue;
                    uint32_t meshH = 0;
                    std::string err;
                    if (!vkRenderer.UploadMesh(ch.verts, ch.indices, meshH, err)) continue;
                    scene.ownedGpuMeshes.push_back(meshH);

                    if (lod == 0u) {
                        for (int ax = 0; ax < 3; ++ax) {
                            cell.aabbMin[ax] = std::min(cell.aabbMin[ax], ch.aabbMin[ax]);
                            cell.aabbMax[ax] = std::max(cell.aabbMax[ax], ch.aabbMax[ax]);
                        }
                    }

                    chrome::renderer::VulkanDrawItem di{};
                    di.mesh_handle = meshH;
                    di.material_binding = rm.binding;
                    di.is_tree = true; // SRC: ChromeEngine2.c:46314 (FUN_10046250 CTrees visFar clip)
                    di.use_vertex_diffuse_uv1 = bucket.useVertexDiffuseUv1;
                    di.has_custom_bounds = true;
                    std::memcpy(di.custom_aabb_min, ch.aabbMin, sizeof(di.custom_aabb_min));
                    std::memcpy(di.custom_aabb_max, ch.aabbMax, sizeof(di.custom_aabb_max));
                    if (!bucket.useVertexDiffuseUv1) {
                        di.tint_rgba[0] = bucket.quantizedShade;
                        di.tint_rgba[1] = bucket.quantizedShade;
                        di.tint_rgba[2] = bucket.quantizedShade;
                    }
                    configureItemFromMatDesc(di, rm.desc, false, 0u, false);
                    cell.lodItems[lod].push_back(di);
                    for (size_t pi = 0; pi < rm.desc.extra_passes.size(); ++pi) {
                        const auto& ep = rm.desc.extra_passes[pi];
                        if (!ep.has_visible_output) continue;
                        const uint32_t epBind = UploadMaterialPassBinding(
                            scene, ep, 0u, dataDir, levelName, vkRenderer);
                        if (epBind == 0u) continue;
                        chrome::renderer::VulkanDrawItem epItem = di;
                        ApplyExtraMaterialPassToDrawItem(
                            ep, epBind, false, 0u, static_cast<uint8_t>(pi + 1u), epItem);
                        cell.lodItems[lod].push_back(epItem);
                    }
                }
            }
        }

        if (!cell.lodItems[0].empty()) {
            for (int ax = 0; ax < 3; ++ax) {
                cell.center[ax] = 0.5f * (cell.aabbMin[ax] + cell.aabbMax[ax]);
            }
            scene.batchedTreeCells.push_back(std::move(cell));
        }
    }
    scene.uploadedTreeCount = mod.levelMap->trees.size();

    // Upload packed lightmap atlas banks
    std::vector<uint32_t> lmapBankTexHandles;
    for (const auto& bank : lmapAtlas.Banks()) {
        uint32_t h = 0;
        std::string err;
        if (vkRenderer.UploadTextureRgba8(bank.width, bank.height, bank.rgba_pixels.data(), false, h, err)) {
            scene.ownedGpuTextures.push_back(h);
            lmapBankTexHandles.push_back(h);
        } else {
            lmapBankTexHandles.push_back(0);
        }
    }

    // Finalize material bindings for staged static draws (lightmapped, small <600 cm, or animated materials)
    for (auto& sd : stagedDraws) {
        uint32_t lmapTex = (sd.hasLightmap && sd.lightmapBank < lmapBankTexHandles.size())
                               ? lmapBankTexHandles[sd.lightmapBank]
                               : 0u;
        chrome::renderer::RuntimeMaterialDesc matDesc{};
        sd.item.material_binding = ResolveOrUploadMaterialBinding(
            scene, sd.materialName, lmapTex, dataDir, levelName, vkRenderer, matDesc);
        configureItemFromMatDesc(sd.item, matDesc, sd.hasLightmap, lmapTex, false);
        scene.staticDrawItems.push_back(sd.item);
        for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
            const auto& ep = matDesc.extra_passes[pi];
            if (!ep.has_visible_output) continue;
            const uint32_t epBind = UploadMaterialPassBinding(
                scene, ep, lmapTex, dataDir, levelName, vkRenderer);
            if (epBind == 0u) continue;
            chrome::renderer::VulkanDrawItem epItem = sd.item;
            ApplyExtraMaterialPassToDrawItem(
                ep, epBind, sd.hasLightmap, lmapTex, static_cast<uint8_t>(pi + 1u), epItem);
            scene.staticDrawItems.push_back(epItem);
        }
    }
}

void JvmVulkanSceneManager::SyncDynamicMeshes(RuntimeModuleGpuScene& scene,
                                              chrome::jvm::RuntimeJniBridge& bridge,
                                              const chrome::jvm::RuntimeModule& mod,
                                              chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                              const std::filesystem::path& gameDir,
                                              std::vector<chrome::renderer::VulkanDrawItem>& outDrawItems,
                                              const chrome::jvm::RuntimeCamera* cam,
                                              uint32_t viewportW,
                                              uint32_t viewportH,
                                              bool dynamicShadowsActive,
                                              bool stampVisibilityFrame) {
    // SRC: RE-027 / RE-028 (dynamic RuntimeMeshObject instances from JVM)
    // Non-skinned submeshes share GPU buffers per meshAssetId (CFile3DAMgr::LoadFile)
    // SRC: ChromeEngine2.c:289222-289310 (FUN_1021c730)
    const std::filesystem::path dataDir = gameDir / "Data";
    const std::string levelName = mod.resolvedMapPath.stem().string();
    size_t newlyBuiltEntries = 0;

    // Precompute camera frustum & r_dist_cull parameters once per module so off-screen/distant
    // skinned & rigid meshes skip CPU skinning + VB uploads just like FUN_1001a8e0.
    // SRC: ChromeEngine2.c:20193-20246 (FUN_1001a8e0 -> FUN_10039af0 frustum + r_dist_cull),
    //      16438 (default meshCullSize 5.0f px @ 640px), 63326-63335 (FUN_100807c0 objectsVisRangeFade)
    float camLook[3] = {0.0f, 0.0f, -1.0f};
    float camRight[3] = {1.0f, 0.0f, 0.0f};
    float camUp[3] = {0.0f, 1.0f, 0.0f};
    float camProj00 = 1.0f;
    float camF = 1.0f;
    float camInvProj00 = 1.0f;
    float camInvF = 1.0f;
    float camHorizRadiusScale = 1.41421356f;
    float camVertRadiusScale = 1.41421356f;
    const float meshCullSizePx = (mod.meshCullSize > 0.0f) ? mod.meshCullSize : 5.0f;
    const bool hasCamCull = (cam != nullptr && viewportW > 0u && viewportH > 0u);
    if (hasCamCull) {
        const float aspect = static_cast<float>(viewportW) / static_cast<float>(viewportH);
        const float fovDeg = std::clamp(cam->fovDeg, 10.0f, 160.0f);
        const float fovRad = fovDeg * (3.14159265f / 180.0f);
        camF = 1.0f / (0.75f * std::tan(fovRad * 0.5f));
        camProj00 = camF / aspect;
        camInvProj00 = 1.0f / std::max(1e-4f, std::fabs(camProj00));
        camInvF = 1.0f / std::max(1e-4f, std::fabs(camF));
        camHorizRadiusScale = std::sqrt(1.0f + camInvProj00 * camInvProj00);
        camVertRadiusScale = std::sqrt(1.0f + camInvF * camInvF);
        // Camera looks along -forward (FUN_10203290)
        const float fl = std::sqrt(cam->forward[0] * cam->forward[0] +
                                   cam->forward[1] * cam->forward[1] +
                                   cam->forward[2] * cam->forward[2]);
        if (fl > 1e-6f) {
            camLook[0] = -cam->forward[0] / fl;
            camLook[1] = -cam->forward[1] / fl;
            camLook[2] = -cam->forward[2] / fl;
        }
        const float rl = std::sqrt(cam->right[0] * cam->right[0] +
                                   cam->right[1] * cam->right[1] +
                                   cam->right[2] * cam->right[2]);
        if (rl > 1e-6f) {
            camRight[0] = cam->right[0] / rl;
            camRight[1] = cam->right[1] / rl;
            camRight[2] = cam->right[2] / rl;
        }
        const float ul = std::sqrt(cam->up[0] * cam->up[0] +
                                   cam->up[1] * cam->up[1] +
                                   cam->up[2] * cam->up[2]);
        if (ul > 1e-6f) {
            camUp[0] = cam->up[0] / ul;
            camUp[1] = cam->up[1] / ul;
            camUp[2] = cam->up[2] / ul;
        }
    }

    // E11-03B: Iterate compact dynamicMeshObjectIds instead of scanning ~1990 controlObjectIds per frame
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.3
    for (uint32_t objH : mod.dynamicMeshObjectIds) {
        auto* mo = bridge.FindMeshObject(objH);
        // SRC: ChromeEngine2.c:20452-20469 (FUN_1001abe0), 55321-55333 (FUN_10058c70), 81415-81436 (FUN_100a4db0)
        if (!mo || mo->deletedInEngine || !mo->renderingEnabled ||
            !bridge.IsControlObjectActiveForRender(*mo) ||
            mo->isStaticMapMesh || mo->meshPath.empty()) {
            continue;
        }
        if (IsEditorOnlyObjectPath(mo->meshPath)) {
            continue;
        }
        if (mo->meshAssetId == 0) {
            std::string err;
            mo->meshAssetId = bridge.LoadOrGetCached3da(mo->meshPath, err);
            if (mo->meshAssetId == 0) continue;
        }

        auto& entry = scene.dynamicMeshes[objH];
        // RE-037: Static .3da meshes with procedural rotation or per-element overrides must use element-local geometry
        // SRC: ChromeEngine2.c:62263-62407 (FUN_1007f300, FUN_1007f4e0)
        const bool needsPerElement =
            !mo->anim.elementLocalOverrides.empty() ||
            !mo->elementWorldOverrides.empty() ||
            mo->anim.HasAnyProceduralRotation();
        const bool needRebuild =
            (entry.meshAssetId != mo->meshAssetId) ||
            (needsPerElement && !entry.hasRigidAnim && !entry.builtPerElement);
        if (needRebuild) {
            if (pumpEventsCallback_ && (++newlyBuiltEntries % 16u) == 0u) {
                pumpEventsCallback_();
            }
            for (uint32_t h : entry.ownedDynamicMeshHandles) {
                vkRenderer.ReleaseMesh(h);
            }
            entry.ownedDynamicMeshHandles.clear();
            entry.gpuMeshHandles.clear();
            entry.submeshElementIndices.clear();
            entry.submeshSurfaceIndices.clear();
            entry.submeshSharedIndices.clear();
            entry.submeshIsSkinned.clear();
            entry.submeshLightmapTexHandles.clear();
            entry.submeshOriginalMaterials.clear();
            entry.drawItems.clear();
            entry.submeshExtraPasses.clear();
            entry.objectHandle = objH;
            entry.meshAssetId = mo->meshAssetId;
            entry.isSkinned = false;
            entry.hasRigidAnim = false;
            entry.builtPerElement = needsPerElement;
            entry.objectLocalMaxExtent = 0.0f;
            entry.objectLocalCenter[0] = entry.objectLocalCenter[1] = entry.objectLocalCenter[2] = 0.0f;
            entry.objectLocalHalf[0] = entry.objectLocalHalf[1] = entry.objectLocalHalf[2] = 0.0f;
            entry.hasObjectLocalAabb = false;
            entry.lastMaterialOverrideRevision = mo->materialOverrideRevision;
            entry.lastSkinnedFrame = -1.0f;
            entry.lastSkinnedSeqId = -2;
            entry.lastSkinnedMorphAlpha = -1.0f;
            entry.lastSkinnedAnimRevision = 0xFFFFFFFFu;
            entry.lastSkinnedMoviePoseRevision = 0xFFFFFFFFu;
            entry.lastRigidFrame = -1.0f;
            entry.lastRigidSeqId = -2;
            entry.lastRigidMorphAlpha = -1.0f;
            entry.lastRigidAnimRevision = 0xFFFFFFFFu;
            entry.lastRigidMoviePoseRevision = 0xFFFFFFFFu;
            entry.rigidElementMats.clear();

            // Check if this dynamic .map MeshObject (e.g. animated door, movie actor, destroyable) has a baked .lmap in lmaps.zip
            // SRC: ChromeEngine2.c:286240-286360 (FUN_10218bc0: FUN_101ffbe0(mesh_name) + sprintf("_%d.lmap", object_id))
            const chrome::level::RuntimeLightmapFile* dynLmapPtr = nullptr;
            if (mo->uniqueId >= 0 && !scene.parsedLmaps.empty()) {
                const std::string meshStem = ToLowerAscii(std::filesystem::path(mo->meshPath).stem().string());
                const std::string lmapKey = meshStem + "_" + std::to_string(mo->uniqueId);
                if (auto lit = scene.parsedLmaps.find(lmapKey); lit != scene.parsedLmaps.end()) {
                    dynLmapPtr = &lit->second;
                }
            }

            if (dynLmapPtr != nullptr) {
                if (const auto* mesh3da = bridge.GetCached3da(mo->meshAssetId)) {
                    const bool meshHasRigidAnim = needsPerElement || chrome::level::MeshHasKeyframedAnimation(*mesh3da);
                    chrome::renderer::RuntimeLightmapAtlas dynAtlas;
                    std::vector<chrome::renderer::BuiltSubmesh> subs;
                    std::string err;
                    if (chrome::renderer::Build3daSubmeshes(*mesh3da, dynLmapPtr, &dynAtlas, subs, err, !meshHasRigidAnim)) {
                        // SRC: ChromeEngine2.c:55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB)
                        entry.hasObjectLocalAabb = chrome::renderer::ComputeSubmeshesLocalAabb(
                            *mesh3da, subs, !meshHasRigidAnim,
                            entry.objectLocalCenter, entry.objectLocalHalf, entry.objectLocalMaxExtent);

                        std::vector<uint32_t> dynBankTexHandles;
                        for (const auto& bank : dynAtlas.Banks()) {
                            uint32_t bh = 0;
                            if (vkRenderer.UploadTextureRgba8(bank.width, bank.height, bank.rgba_pixels.data(), false, bh, err)) {
                                scene.ownedGpuTextures.push_back(bh);
                                dynBankTexHandles.push_back(bh);
                            } else {
                                dynBankTexHandles.push_back(0);
                            }
                        }

                        for (size_t sIdx = 0; sIdx < subs.size(); ++sIdx) {
                            const auto& sub = subs[sIdx];
                            uint32_t meshH = 0;
                            if (sub.is_skinned) {
                                if (!vkRenderer.UploadDynamicMesh(sub.vertices, sub.indices, meshH, err)) continue;
                                entry.isSkinned = true;
                            } else {
                                if (!vkRenderer.UploadMesh(sub.vertices, sub.indices, meshH, err)) continue;
                            }
                            entry.ownedDynamicMeshHandles.push_back(meshH);
                            if (meshHasRigidAnim && !sub.is_skinned) {
                                entry.hasRigidAnim = true;
                            }

                            const uint32_t lmapTex = (sub.has_lightmap && sub.lightmap_bank_index < dynBankTexHandles.size())
                                                         ? dynBankTexHandles[sub.lightmap_bank_index]
                                                         : 0u;

                            entry.gpuMeshHandles.push_back(meshH);
                            entry.submeshElementIndices.push_back(sub.element_index);
                            entry.submeshSurfaceIndices.push_back(sub.surface_index);
                            entry.submeshSharedIndices.push_back(sIdx);
                            entry.submeshIsSkinned.push_back(sub.is_skinned);
                            entry.submeshLightmapTexHandles.push_back(lmapTex);
                            entry.submeshOriginalMaterials.push_back(sub.material_name);

                            std::string matName = sub.material_name;
                            const std::string lowerOrig = ToLowerAscii(matName);
                            bool overridden = false;
                            if (auto eov = mo->elementMaterialOverrides.find(static_cast<int32_t>(sub.element_index));
                                eov != mo->elementMaterialOverrides.end()) {
                                if (auto mit = eov->second.find(lowerOrig); mit != eov->second.end()) {
                                    matName = mit->second;
                                    overridden = true;
                                }
                            }
                            if (!overridden) {
                                if (auto ov = mo->materialOverrides.find(lowerOrig); ov != mo->materialOverrides.end()) {
                                    matName = ov->second;
                                }
                            }
                            chrome::renderer::RuntimeMaterialDesc matDesc{};
                            const uint32_t binding = ResolveOrUploadMaterialBinding(
                                scene, matName, lmapTex, dataDir, levelName, vkRenderer, matDesc);

                            chrome::renderer::VulkanDrawItem item{};
                            item.mesh_handle = meshH;
                            item.material_binding = binding;
                            // SRC: ChromeEngine2.c:293427-293544 (FUN_10225c20 s_NoLightmaps), 291864-292045 (CMaterialMgr::LoadMaterial auto-lightmap pass)
                            const bool useLmap = sub.has_lightmap && !matDesc.no_lightmaps && (lmapTex != 0u);
                            item.use_lightmap = useLmap;
                            item.light_type_mask = matDesc.light_type_mask;
                            item.use_detail = !matDesc.detail_tex.empty();
                            item.detail_additive = !matDesc.detail_tex.empty() && matDesc.detail_additive;
                            item.detail_op = matDesc.detail_op;
                            item.detail_mul_with_si = matDesc.detail_mul_with_si;
                            item.tmu0_uses_uv1 = matDesc.tmu0_uses_uv1;
                            item.detail_uses_uv0 = matDesc.detail_uses_uv0;
                            item.disable_hdr_additive_boost = matDesc.disable_hdr_additive_boost;
                            PopulateAnimatedMaterialBindings(
                                scene, matDesc.diffuse_anim_frames, matDesc.diffuse_anim_fps, matDesc.diffuse_repeat_wrap,
                                matDesc.detail_tex, matDesc.detail_repeat_wrap, matDesc.env_tex,
                                (!matDesc.no_lightmaps) ? lmapTex : 0u,
                                dataDir, levelName, vkRenderer, item);
                            item.has_tex_mod = matDesc.tex_mod.AnyActive();
                            item.tex_mod_on_detail = matDesc.tex_mod_on_detail;
                            item.tex_mod = matDesc.tex_mod;
                            item.has_detail_tex_mod = matDesc.detail_tex_mod.AnyActive();
                            item.detail_tex_mod = matDesc.detail_tex_mod;
                            item.tfactor_colorgen_rgb = matDesc.tfactor_colorgen_rgb;
                            item.emissive_strength = (matDesc.has_emissive && matDesc.has_lighting)
                                                         ? std::max({matDesc.emissive_color[0], matDesc.emissive_color[1], matDesc.emissive_color[2]})
                                                         : 0.0f;
                            // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
                            item.specular_strength = (matDesc.has_specular && matDesc.has_lighting)
                                                         ? std::max({matDesc.specular_color[0], matDesc.specular_color[1], matDesc.specular_color[2]})
                                                         : 0.0f;
                            item.specular_power = matDesc.specular_power;
                            item.has_specular_mask = matDesc.has_specular_mask;
                            item.env_reflect_strength = (matDesc.detail_tex.empty() && !matDesc.env_tex.empty()) ? matDesc.ref_strength : 0.0f;
                            item.tmu0_env_texgen = matDesc.tmu0_env_texgen;
                            item.tmu0_planar_texgen = matDesc.tmu0_planar_texgen;
                            item.detail_planar_texgen = matDesc.detail_planar_texgen;
                            // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
                            if (matDesc.uses_tfactor_color || matDesc.detail_op == chrome::renderer::DetailColorOp::PostLightmapMulAdd) {
                                item.tint_rgba[0] = matDesc.tfactor[0];
                                item.tint_rgba[1] = matDesc.tfactor[1];
                                item.tint_rgba[2] = matDesc.tfactor[2];
                            }
                            if (matDesc.uses_tfactor_alpha) {
                                item.tint_rgba[3] = matDesc.tfactor[3];
                            }
                            // Auto-lightmap pass (CMaterialMgr::LoadMaterial:291864-292045) modulates texture by lightmap instead of rendering unlit
                            item.unlit = matDesc.unlit && !useLmap;
                            item.cull_mode = matDesc.cull_mode;
                            item.alpha_op = matDesc.state.alpha_op;
                            item.alpha_ref = matDesc.state.alpha_ref;
                            item.blend_mode = matDesc.state.blend;
                            item.has_blend_func_fade = matDesc.state.has_blend_func_fade;
                            item.blend_func_fade = matDesc.state.blend_func_fade;
                            item.fog_mode = matDesc.state.fog;
                            item.sort_bucket = matDesc.state.bucket;
                            item.depth_test = matDesc.state.depth_test;
                            item.depth_write = matDesc.state.depth_write;
                            item.depth_bias = matDesc.state.depth_bias;
                            entry.drawItems.push_back(item);

                            std::vector<chrome::renderer::VulkanDrawItem> extraItems;
                            for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
                                const auto& ep = matDesc.extra_passes[pi];
                                if (!ep.has_visible_output) continue;
                                const uint32_t epBind = UploadMaterialPassBinding(
                                    scene, ep, lmapTex, dataDir, levelName, vkRenderer);
                                if (epBind == 0u) continue;
                                chrome::renderer::VulkanDrawItem epItem = item;
                                ApplyExtraMaterialPassToDrawItem(
                                    ep, epBind, sub.has_lightmap, lmapTex, static_cast<uint8_t>(pi + 1u), epItem);
                                extraItems.push_back(epItem);
                            }
                            entry.submeshExtraPasses.push_back(std::move(extraItems));
                        }
                    }
                }
            } else {
            // Populate per-module shared submesh cache for this meshAssetId once
            auto& targetCache = needsPerElement ? scene.sharedAssetMeshesPerElement : scene.sharedAssetMeshes;
            auto sharedIt = targetCache.find(mo->meshAssetId);
            if (sharedIt == targetCache.end()) {
                std::vector<RuntimeModuleGpuScene::SharedAssetSubmesh> sharedSubs;
                if (const auto* mesh3da = bridge.GetCached3da(mo->meshAssetId)) {
                    // SRC: ChromeEngine2.c:287993-288010, FUN_1020a5e0 — keep element-local vertices for keyframed or procedural rigid 3DA meshes
                    const bool meshHasRigidAnim = needsPerElement || chrome::level::MeshHasKeyframedAnimation(*mesh3da);
                    std::vector<chrome::renderer::BuiltSubmesh> subs;
                    std::string err;
                    if (chrome::renderer::Build3daSubmeshes(*mesh3da, nullptr, nullptr, subs, err, !meshHasRigidAnim)) {
                        // Compute whole-object local AABB (center, half-extents, max extent) across all submeshes
                        // SRC: ChromeEngine2.c:20222-20228 (FUN_1001a8e0), 55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB)
                        float objLocalCenter[3] = {0.0f, 0.0f, 0.0f};
                        float objLocalHalf[3] = {0.0f, 0.0f, 0.0f};
                        float objLocalMaxExtent = 0.0f;
                        const bool hasLocalAabb = chrome::renderer::ComputeSubmeshesLocalAabb(
                            *mesh3da, subs, !meshHasRigidAnim,
                            objLocalCenter, objLocalHalf, objLocalMaxExtent);
                        sharedSubs.reserve(subs.size());
                        for (auto& sub : subs) {
                            RuntimeModuleGpuScene::SharedAssetSubmesh ssub{};
                            ssub.elementIndex = sub.element_index;
                            ssub.surfaceIndex = sub.surface_index;
                            ssub.isSkinned = sub.is_skinned;
                            ssub.hasRigidAnim = meshHasRigidAnim && !sub.is_skinned;
                            ssub.materialName = std::move(sub.material_name);
                            ssub.objectLocalMaxExtent = objLocalMaxExtent;
                            ssub.objectLocalCenter[0] = objLocalCenter[0];
                            ssub.objectLocalCenter[1] = objLocalCenter[1];
                            ssub.objectLocalCenter[2] = objLocalCenter[2];
                            ssub.objectLocalHalf[0] = objLocalHalf[0];
                            ssub.objectLocalHalf[1] = objLocalHalf[1];
                            ssub.objectLocalHalf[2] = objLocalHalf[2];
                            ssub.hasObjectLocalAabb = hasLocalAabb;
                            if (sub.is_skinned) {
                                ssub.baseVertices = std::move(sub.vertices);
                                ssub.indices = std::move(sub.indices);
                                sharedSubs.push_back(std::move(ssub));
                            } else {
                                uint32_t sharedH = 0;
                                if (vkRenderer.UploadMesh(sub.vertices, sub.indices, sharedH, err)) {
                                    scene.ownedGpuMeshes.push_back(sharedH);
                                    ssub.gpuMeshHandle = sharedH;
                                    sharedSubs.push_back(std::move(ssub));
                                }
                            }
                        }
                    }
                }
                sharedIt = targetCache.emplace(mo->meshAssetId, std::move(sharedSubs)).first;
            }

            const auto& sharedSubs = sharedIt->second;
            if (!sharedSubs.empty()) {
                entry.objectLocalMaxExtent = sharedSubs[0].objectLocalMaxExtent;
                entry.objectLocalCenter[0] = sharedSubs[0].objectLocalCenter[0];
                entry.objectLocalCenter[1] = sharedSubs[0].objectLocalCenter[1];
                entry.objectLocalCenter[2] = sharedSubs[0].objectLocalCenter[2];
                entry.objectLocalHalf[0] = sharedSubs[0].objectLocalHalf[0];
                entry.objectLocalHalf[1] = sharedSubs[0].objectLocalHalf[1];
                entry.objectLocalHalf[2] = sharedSubs[0].objectLocalHalf[2];
                entry.hasObjectLocalAabb = sharedSubs[0].hasObjectLocalAabb;
            }
            for (size_t sIdx = 0; sIdx < sharedSubs.size(); ++sIdx) {
                const auto& ssub = sharedSubs[sIdx];
                uint32_t meshH = ssub.gpuMeshHandle;
                if (ssub.isSkinned) {
                    std::string err;
                    if (!vkRenderer.UploadDynamicMesh(ssub.baseVertices, ssub.indices, meshH, err)) {
                        continue;
                    }
                    entry.ownedDynamicMeshHandles.push_back(meshH);
                    entry.isSkinned = true;
                } else if (meshH == 0) {
                    continue;
                }
                if (ssub.hasRigidAnim) {
                    entry.hasRigidAnim = true;
                }

                entry.gpuMeshHandles.push_back(meshH);
                entry.submeshElementIndices.push_back(ssub.elementIndex);
                entry.submeshSurfaceIndices.push_back(ssub.surfaceIndex);
                entry.submeshSharedIndices.push_back(sIdx);
                entry.submeshIsSkinned.push_back(ssub.isSkinned);

                std::string matName = ssub.materialName;
                const std::string lowerOrig = ToLowerAscii(matName);
                // RE-037: Check per-element material overrides first, then global materialOverrides (FUN_1002b4b0)
                bool overridden = false;
                if (auto eov = mo->elementMaterialOverrides.find(static_cast<int32_t>(ssub.elementIndex));
                    eov != mo->elementMaterialOverrides.end()) {
                    if (auto mit = eov->second.find(lowerOrig); mit != eov->second.end()) {
                        matName = mit->second;
                        overridden = true;
                    }
                }
                if (!overridden) {
                    if (auto ov = mo->materialOverrides.find(lowerOrig); ov != mo->materialOverrides.end()) {
                        matName = ov->second;
                    }
                }
                chrome::renderer::RuntimeMaterialDesc matDesc{};
                const uint32_t binding = ResolveOrUploadMaterialBinding(
                    scene, matName, 0, dataDir, levelName, vkRenderer, matDesc);

                chrome::renderer::VulkanDrawItem item{};
                item.mesh_handle = meshH;
                item.material_binding = binding;
                item.light_type_mask = matDesc.light_type_mask;
                item.use_detail = !matDesc.detail_tex.empty();
                item.detail_additive = !matDesc.detail_tex.empty() && matDesc.detail_additive;
                item.detail_op = matDesc.detail_op;
                item.detail_mul_with_si = matDesc.detail_mul_with_si;
                item.tmu0_uses_uv1 = matDesc.tmu0_uses_uv1;
                item.detail_uses_uv0 = matDesc.detail_uses_uv0;
                item.disable_hdr_additive_boost = matDesc.disable_hdr_additive_boost;
                PopulateAnimatedMaterialBindings(
                    scene, matDesc.diffuse_anim_frames, matDesc.diffuse_anim_fps, matDesc.diffuse_repeat_wrap,
                    matDesc.detail_tex, matDesc.detail_repeat_wrap, matDesc.env_tex, 0u,
                    dataDir, levelName, vkRenderer, item);
                item.has_tex_mod = matDesc.tex_mod.AnyActive();
                item.tex_mod_on_detail = matDesc.tex_mod_on_detail;
                item.tex_mod = matDesc.tex_mod;
                item.has_detail_tex_mod = matDesc.detail_tex_mod.AnyActive();
                item.detail_tex_mod = matDesc.detail_tex_mod;
                item.tfactor_colorgen_rgb = matDesc.tfactor_colorgen_rgb;
                // SRC: ChromeEngine2.c:322255-322265 (D3DRS_LIGHTING), 322368-322372 (SetMaterial only when Lighting() is set)
                item.emissive_strength = (matDesc.has_emissive && matDesc.has_lighting)
                                             ? std::max({matDesc.emissive_color[0], matDesc.emissive_color[1], matDesc.emissive_color[2]})
                                             : 0.0f;
                // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
                item.specular_strength = (matDesc.has_specular && matDesc.has_lighting)
                                             ? std::max({matDesc.specular_color[0], matDesc.specular_color[1], matDesc.specular_color[2]})
                                             : 0.0f;
                item.specular_power = matDesc.specular_power;
                item.has_specular_mask = matDesc.has_specular_mask;
                item.env_reflect_strength = (matDesc.detail_tex.empty() && !matDesc.env_tex.empty()) ? matDesc.ref_strength : 0.0f;
                item.tmu0_env_texgen = matDesc.tmu0_env_texgen;
                item.tmu0_planar_texgen = matDesc.tmu0_planar_texgen;
                item.detail_planar_texgen = matDesc.detail_planar_texgen;
                // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
                if (matDesc.uses_tfactor_color || matDesc.detail_op == chrome::renderer::DetailColorOp::PostLightmapMulAdd) {
                    item.tint_rgba[0] = matDesc.tfactor[0];
                    item.tint_rgba[1] = matDesc.tfactor[1];
                    item.tint_rgba[2] = matDesc.tfactor[2];
                }
                if (matDesc.uses_tfactor_alpha) {
                    item.tint_rgba[3] = matDesc.tfactor[3];
                }
                item.unlit = matDesc.unlit;
                item.cull_mode = matDesc.cull_mode;
                item.alpha_op = matDesc.state.alpha_op;
                item.alpha_ref = matDesc.state.alpha_ref;
                item.blend_mode = matDesc.state.blend;
                item.has_blend_func_fade = matDesc.state.has_blend_func_fade;
                item.blend_func_fade = matDesc.state.blend_func_fade;
                item.fog_mode = matDesc.state.fog;
                item.sort_bucket = matDesc.state.bucket;
                item.depth_test = matDesc.state.depth_test;
                item.depth_write = matDesc.state.depth_write;
                item.depth_bias = matDesc.state.depth_bias;
                entry.drawItems.push_back(item);

                std::vector<chrome::renderer::VulkanDrawItem> extraItems;
                for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
                    const auto& ep = matDesc.extra_passes[pi];
                    if (!ep.has_visible_output) continue;
                    const uint32_t epBind = UploadMaterialPassBinding(
                        scene, ep, 0u, dataDir, levelName, vkRenderer);
                    if (epBind == 0u) continue;
                    chrome::renderer::VulkanDrawItem epItem = item;
                    ApplyExtraMaterialPassToDrawItem(
                        ep, epBind, false, 0u, static_cast<uint8_t>(pi + 1u), epItem);
                    extraItems.push_back(epItem);
                }
                entry.submeshExtraPasses.push_back(std::move(extraItems));
            }
            }
        } else if (entry.lastMaterialOverrideRevision != mo->materialOverrideRevision) {
            // RE-037: Hot-refresh material bindings when ReplaceOriginalMaterial* / SetSkin modifies overrides
            // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0), 293427-293544 (FUN_10225c20 s_NoLightmaps),
            //      291864-292045 (CMaterialMgr::LoadMaterial auto-lightmap pass)
            auto& targetCache = entry.builtPerElement ? scene.sharedAssetMeshesPerElement : scene.sharedAssetMeshes;
            auto sharedIt = targetCache.find(mo->meshAssetId);
            const bool hasOwnOrigMats = (entry.submeshOriginalMaterials.size() == entry.drawItems.size());
            if (hasOwnOrigMats || sharedIt != targetCache.end()) {
                if (entry.submeshExtraPasses.size() < entry.drawItems.size()) {
                    entry.submeshExtraPasses.resize(entry.drawItems.size());
                }
                for (size_t i = 0; i < entry.drawItems.size(); ++i) {
                    std::string matName;
                    if (hasOwnOrigMats) {
                        matName = entry.submeshOriginalMaterials[i];
                    } else {
                        const auto& sharedSubs = sharedIt->second;
                        const size_t sIdx = entry.submeshSharedIndices[i];
                        if (sIdx >= sharedSubs.size()) continue;
                        matName = sharedSubs[sIdx].materialName;
                    }
                    const uint32_t subLmap = (i < entry.submeshLightmapTexHandles.size())
                                                 ? entry.submeshLightmapTexHandles[i]
                                                 : 0u;
                    const std::string lowerOrig = ToLowerAscii(matName);
                    bool overridden = false;
                    if (auto eov = mo->elementMaterialOverrides.find(static_cast<int32_t>(entry.submeshElementIndices[i]));
                        eov != mo->elementMaterialOverrides.end()) {
                        if (auto mit = eov->second.find(lowerOrig); mit != eov->second.end()) {
                            matName = mit->second;
                            overridden = true;
                        }
                    }
                    if (!overridden) {
                        if (auto ov = mo->materialOverrides.find(lowerOrig); ov != mo->materialOverrides.end()) {
                            matName = ov->second;
                        }
                    }
                    chrome::renderer::RuntimeMaterialDesc matDesc{};
                    const uint32_t binding = ResolveOrUploadMaterialBinding(
                        scene, matName, subLmap, dataDir, levelName, vkRenderer, matDesc);
                    const bool useLmap = (subLmap != 0u) && !matDesc.no_lightmaps;
                    entry.drawItems[i].material_binding = binding;
                    entry.drawItems[i].use_lightmap = useLmap;
                    entry.drawItems[i].light_type_mask = matDesc.light_type_mask;
                    entry.drawItems[i].use_detail = !matDesc.detail_tex.empty();
                    entry.drawItems[i].detail_additive = !matDesc.detail_tex.empty() && matDesc.detail_additive;
                    entry.drawItems[i].detail_op = matDesc.detail_op;
                    entry.drawItems[i].detail_mul_with_si = matDesc.detail_mul_with_si;
                    entry.drawItems[i].tmu0_uses_uv1 = matDesc.tmu0_uses_uv1;
                    entry.drawItems[i].detail_uses_uv0 = matDesc.detail_uses_uv0;
                    entry.drawItems[i].disable_hdr_additive_boost = matDesc.disable_hdr_additive_boost;
                    PopulateAnimatedMaterialBindings(
                        scene, matDesc.diffuse_anim_frames, matDesc.diffuse_anim_fps, matDesc.diffuse_repeat_wrap,
                        matDesc.detail_tex, matDesc.detail_repeat_wrap, matDesc.env_tex,
                        (!matDesc.no_lightmaps) ? subLmap : 0u,
                        dataDir, levelName, vkRenderer, entry.drawItems[i]);
                    entry.drawItems[i].has_tex_mod = matDesc.tex_mod.AnyActive();
                    entry.drawItems[i].tex_mod_on_detail = matDesc.tex_mod_on_detail;
                    entry.drawItems[i].tex_mod = matDesc.tex_mod;
                    entry.drawItems[i].has_detail_tex_mod = matDesc.detail_tex_mod.AnyActive();
                    entry.drawItems[i].detail_tex_mod = matDesc.detail_tex_mod;
                    entry.drawItems[i].tfactor_colorgen_rgb = matDesc.tfactor_colorgen_rgb;
                    // SRC: ChromeEngine2.c:322255-322265 (D3DRS_LIGHTING), 322368-322372 (SetMaterial only when Lighting() is set)
                    entry.drawItems[i].emissive_strength =
                        (matDesc.has_emissive && matDesc.has_lighting)
                            ? std::max({matDesc.emissive_color[0], matDesc.emissive_color[1], matDesc.emissive_color[2]})
                            : 0.0f;
                    // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
                    entry.drawItems[i].specular_strength =
                        (matDesc.has_specular && matDesc.has_lighting)
                            ? std::max({matDesc.specular_color[0], matDesc.specular_color[1], matDesc.specular_color[2]})
                            : 0.0f;
                    entry.drawItems[i].specular_power = matDesc.specular_power;
                    entry.drawItems[i].has_specular_mask = matDesc.has_specular_mask;
                    entry.drawItems[i].env_reflect_strength =
                        (matDesc.detail_tex.empty() && !matDesc.env_tex.empty()) ? matDesc.ref_strength : 0.0f;
                    entry.drawItems[i].tmu0_env_texgen = matDesc.tmu0_env_texgen;
                    entry.drawItems[i].tmu0_planar_texgen = matDesc.tmu0_planar_texgen;
                    entry.drawItems[i].detail_planar_texgen = matDesc.detail_planar_texgen;
                    // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
                    const bool useTfRgb = matDesc.uses_tfactor_color ||
                                          (matDesc.detail_op == chrome::renderer::DetailColorOp::PostLightmapMulAdd);
                    entry.drawItems[i].tint_rgba[0] = useTfRgb ? matDesc.tfactor[0] : 1.0f;
                    entry.drawItems[i].tint_rgba[1] = useTfRgb ? matDesc.tfactor[1] : 1.0f;
                    entry.drawItems[i].tint_rgba[2] = useTfRgb ? matDesc.tfactor[2] : 1.0f;
                    entry.drawItems[i].tint_rgba[3] = matDesc.uses_tfactor_alpha ? matDesc.tfactor[3] : 1.0f;
                    // Auto-lightmap pass (CMaterialMgr::LoadMaterial:291864-292045) modulates texture by lightmap instead of rendering unlit
                    entry.drawItems[i].unlit = matDesc.unlit && !useLmap;
                    entry.drawItems[i].cull_mode = matDesc.cull_mode;
                    entry.drawItems[i].alpha_op = matDesc.state.alpha_op;
                    entry.drawItems[i].alpha_ref = matDesc.state.alpha_ref;
                    entry.drawItems[i].blend_mode = matDesc.state.blend;
                    entry.drawItems[i].has_blend_func_fade = matDesc.state.has_blend_func_fade;
                    entry.drawItems[i].blend_func_fade = matDesc.state.blend_func_fade;
                    entry.drawItems[i].fog_mode = matDesc.state.fog;
                    entry.drawItems[i].sort_bucket = matDesc.state.bucket;
                    entry.drawItems[i].depth_test = matDesc.state.depth_test;
                    entry.drawItems[i].depth_write = matDesc.state.depth_write;
                    entry.drawItems[i].depth_bias = matDesc.state.depth_bias;

                    entry.submeshExtraPasses[i].clear();
                    for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
                        const auto& ep = matDesc.extra_passes[pi];
                        if (!ep.has_visible_output) continue;
                        const uint32_t epBind = UploadMaterialPassBinding(
                            scene, ep, subLmap, dataDir, levelName, vkRenderer);
                        if (epBind == 0u) continue;
                        chrome::renderer::VulkanDrawItem epItem = entry.drawItems[i];
                        ApplyExtraMaterialPassToDrawItem(
                            ep, epBind, subLmap != 0u, subLmap, static_cast<uint8_t>(pi + 1u), epItem);
                        entry.submeshExtraPasses[i].push_back(epItem);
                    }
                }
            }
            entry.lastMaterialOverrideRevision = mo->materialOverrideRevision;
        }

        // SRC: JavaChromeEngine/Enums/EFlags.java:59 (_ALWAYS_ON_TOP = 0x0200; 0x2000 is _FXPARTICLE_COLLISION),
        //      ChromeEngine2.c:20468 (FUN_1001abe0: (obj[0x9f] & 0x200U) != 0 defers to clean Z-buffer pass)
        const bool alwaysOnTop = chrome::jvm::RuntimeControlObject::HasAlwaysOnTopFlag(mo->flags);
        const float maxScale = std::max({std::fabs(mo->scale[0]), std::fabs(mo->scale[1]), std::fabs(mo->scale[2]), 1.0f});
        const float objWorldMaxExtent = entry.objectLocalMaxExtent * maxScale;

        // Whole-object visibility culling BEFORE CPU skinning, rigid anim eval & VB upload
        // Uses world-space AABB center & half-extents (FUN_10058e50) instead of raw pivot so meshes
        // whose geometry is offset from their origin (e.g. head-only dialog meshes at Y~170 cm) are never
        // falsely frustum-culled around pivot (0,0,0).
        // Original DX8 projection is infinite-far (FUN_10217240) and CGrid overflow/unbounded lists (FUN_1000a940)
        // never far-cull by cam->clipFar; only explicit short-range objectsVisRangeFade (<10000) applies a far limit,
        // and flag bit 0x400000 skips r_dist_cull (FUN_1001a8e0).
        // SRC: ChromeEngine2.c:55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB),
        //      15205-15224, 15275-15295 (FUN_1000a940 CGrid::GetVisibleObjects overflow/unbounded bypass),
        //      20193-20246 (FUN_1001a8e0 -> FUN_10039af0 frustum + r_dist_cull, bit 0x400000 skip),
        //      63326-63335 (FUN_100807c0 objectsVisRangeFade), 285041-285075 (FUN_10217240)
        const bool allowDistCull = mo->meshCullSizeEnable && ((mo->flags & 0x00400000u) == 0u);
        bool culledByCameraFrustum = false;
        if (hasCamCull && !alwaysOnTop) {
            float worldCenter[3] = {mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]};
            float worldHalf[3] = {0.0f, 0.0f, 0.0f};
            if (entry.hasObjectLocalAabb) {
                chrome::renderer::ComputeWorldAabbCenterHalf(
                    entry.objectLocalCenter, entry.objectLocalHalf,
                    mo->basisRight, mo->basisUp, mo->basisForward, mo->scale, mo->worldPos,
                    worldCenter, worldHalf);
            }
            const float aabbRadius = std::sqrt(
                worldHalf[0] * worldHalf[0] +
                worldHalf[1] * worldHalf[1] +
                worldHalf[2] * worldHalf[2]);
            // Conservative bounding sphere around world AABB center (handles animation / ragdoll motion)
            const float objRadius = std::max({150.0f, aabbRadius, objWorldMaxExtent});

            float effectiveFar = 0.0f;
            if (mo->visRangeFar <= 0.0f && mod.objectsVisRangeFade > 0.0f && mod.objectsVisRangeFade < 10000.0f) {
                effectiveFar = mod.objectsVisRangeFade;
            }
            const bool culled = chrome::renderer::ShouldCullObjectByCameraFrustum(
                worldCenter, objRadius, objWorldMaxExtent,
                cam->pos, camLook, camRight, camUp,
                effectiveFar, camProj00, camInvProj00, camInvF,
                camHorizRadiusScale, camVertRadiusScale,
                allowDistCull, meshCullSizePx, dynamicShadowsActive,
                &culledByCameraFrustum);
            if (culled) {
                continue;
            }
        }
        // Stamp CControlObject+0x280 (lastVisibleFrameId) ONLY when visible in main camera frustum
        // (shadow-only casters behind camera stay unstamped so FUN_10058c50 skips their FX traces).
        // SRC: ChromeEngine2.c:55199, 55313-55317 (FUN_10058c50), 190101, 192500
        if (stampVisibilityFrame && !culledByCameraFrustum) {
            mo->lastVisibleFrameId = mod.currentRenderFrameId;
        }

        // Unified per-frame element world matrix evaluation for skinned & rigid submeshes (reused scratch buffers, E11-03 §4.3.3)
        // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 31245-31268 (FUN_1002a6b0), 225442 (FUN_101b9cf0),
        //      Original/ChromeEngine2.dll:0x1007E4CC (EFlags._NO_ANIMATION_REFRESH 0x0002), RE-015 / RE-017
        auto& evaluatedWorldMats = scratchEvaluatedWorldMats_;
        evaluatedWorldMats.clear();
        bool evaluatedWorldMatsValid = false;
        const bool useDirectMoviePose =
            mo->hasMovieElementWorldMats && (mo->flags & 0x0002u) != 0u;
        const bool skinnedNeedsUpdate = useDirectMoviePose
            ? (entry.lastSkinnedMoviePoseRevision != mo->moviePoseRevision)
            : (entry.lastSkinnedAnimRevision != mo->anim.animRevision ||
               entry.lastSkinnedSeqId != mo->anim.activeSeqId ||
               std::fabs(entry.lastSkinnedFrame - mo->anim.currentFrame) > 1e-3f ||
               std::fabs(entry.lastSkinnedMorphAlpha - mo->anim.morphAlpha) > 1e-3f);

        if (entry.isSkinned && skinnedNeedsUpdate) {
            if (const auto* baseMesh = bridge.GetCached3da(mo->meshAssetId)) {
                const auto resolveSeqMesh = [&](int32_t seqIdx) -> const chrome::level::Runtime3daMesh* {
                    if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
                        const auto& seq = mo->anim.sequences[static_cast<size_t>(seqIdx)];
                        if (!seq.external3daPath.empty()) {
                            std::string animErr;
                            const uint32_t animId = bridge.LoadOrGetCached3da(seq.external3daPath, animErr);
                            if (animId != 0) {
                                if (const auto* ext = bridge.GetCached3da(animId)) {
                                    return ext;
                                }
                            }
                        }
                    }
                    return baseMesh;
                };

                if (useDirectMoviePose && mo->movieElementWorldMats.size() == baseMesh->elements.size()) {
                    evaluatedWorldMats = mo->movieElementWorldMats;
                } else {
                    chrome::jvm::EvaluateMeshAnimElementWorldMatrices(
                        *baseMesh, mo->anim, resolveSeqMesh, evaluatedWorldMats);
                }
                evaluatedWorldMatsValid = (evaluatedWorldMats.size() == baseMesh->elements.size());

                auto& skinPalette = scratchSkinPalette_;
                skinPalette.resize(baseMesh->elements.size());
                for (size_t bi = 0; bi < baseMesh->elements.size(); ++bi) {
                    const auto& baseEl = baseMesh->elements[bi];
                    if (bi < evaluatedWorldMats.size()) {
                        if (baseEl.type == 4u) {
                            // M_skin[b] = M_world_anim[b] * M_inv_bind[b] (RE-015)
                            MulMat4ColMajor(evaluatedWorldMats[bi].data(), baseEl.local_matrix, skinPalette[bi].data());
                        } else {
                            skinPalette[bi] = evaluatedWorldMats[bi];
                        }
                    } else {
                        skinPalette[bi] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
                    }
                }

                // Apply ODE / Ragdoll per-element world matrix overrides (overrideFlag == 9)
                // SRC: ChromeEngine2.c:101398-101465 (FUN_100d98a0), 200854-201020 (FUN_1018f730 CODEBiped pose sync)
                if (!mo->elementWorldOverrides.empty()) {
                    auto invertAffineColMajor = [](const float m[16], float outInv[16]) -> bool {
                        const float a00 = m[0], a01 = m[4], a02 = m[8];
                        const float a10 = m[1], a11 = m[5], a12 = m[9];
                        const float a20 = m[2], a21 = m[6], a22 = m[10];
                        const float c00 = a11 * a22 - a12 * a21;
                        const float c01 = -(a10 * a22 - a12 * a20);
                        const float c02 = a10 * a21 - a11 * a20;
                        const float det = a00 * c00 + a01 * c01 + a02 * c02;
                        if (!std::isfinite(det) || std::fabs(det) < 1e-8f) return false;
                        const float invDet = 1.0f / det;
                        outInv[0] = c00 * invDet;
                        outInv[4] = -(a01 * a22 - a02 * a21) * invDet;
                        outInv[8] =  (a01 * a12 - a02 * a11) * invDet;
                        outInv[1] = c01 * invDet;
                        outInv[5] =  (a00 * a22 - a02 * a20) * invDet;
                        outInv[9] = -(a00 * a12 - a02 * a10) * invDet;
                        outInv[2] = c02 * invDet;
                        outInv[6] = -(a00 * a21 - a01 * a20) * invDet;
                        outInv[10] = (a00 * a11 - a01 * a10) * invDet;
                        outInv[3] = outInv[7] = outInv[11] = 0.0f;
                        outInv[12] = -(outInv[0] * m[12] + outInv[4] * m[13] + outInv[8]  * m[14]);
                        outInv[13] = -(outInv[1] * m[12] + outInv[5] * m[13] + outInv[9]  * m[14]);
                        outInv[14] = -(outInv[2] * m[12] + outInv[6] * m[13] + outInv[10] * m[14]);
                        outInv[15] = 1.0f;
                        return true;
                    };

                    const float sx = (mo->scale[0] != 0.0f) ? mo->scale[0] : 1.0f;
                    const float sy = (mo->scale[1] != 0.0f) ? mo->scale[1] : 1.0f;
                    const float sz = (mo->scale[2] != 0.0f) ? mo->scale[2] : 1.0f;
                    const float objWorldMat[16] = {
                        mo->basisRight[0] * sx,   mo->basisRight[1] * sx,   mo->basisRight[2] * sx,   0.0f,
                        mo->basisUp[0] * sy,      mo->basisUp[1] * sy,      mo->basisUp[2] * sy,      0.0f,
                        mo->basisForward[0] * sz, mo->basisForward[1] * sz, mo->basisForward[2] * sz, 0.0f,
                        mo->worldPos[0],          mo->worldPos[1],          mo->worldPos[2],          1.0f
                    };
                    float invObjWorld[16]{};
                    if (invertAffineColMajor(objWorldMat, invObjWorld)) {
                        const chrome::level::Runtime3daMesh* refMesh = resolveSeqMesh(mo->anim.activeSeqId);
                        auto& refObjMats = scratchRefObjMats_;
                        refObjMats.clear();
                        chrome::level::EvaluateElementMatrices(*refMesh, mo->anim.currentFrame, refObjMats);
                        std::unordered_map<std::string, size_t> refByName;
                        if (refMesh != baseMesh) {
                            for (size_t ri = 0; ri < refMesh->elements.size(); ++ri) {
                                refByName[ToLowerAscii(refMesh->elements[ri].name)] = ri;
                            }
                        }
                        auto getRefObjMat = [&](size_t bi) -> std::array<float, 16> {
                            if (refMesh == baseMesh && bi < refObjMats.size()) return refObjMats[bi];
                            if (auto it = refByName.find(ToLowerAscii(baseMesh->elements[bi].name));
                                it != refByName.end() && it->second < refObjMats.size()) {
                                return refObjMats[it->second];
                            }
                            return {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
                        };

                        auto& finalObjMats = scratchFinalObjMats_;
                        finalObjMats.resize(baseMesh->elements.size());
                        auto& driven = scratchDrivenBones_;
                        driven.assign(baseMesh->elements.size(), 0u);
                        for (size_t bi = 0; bi < baseMesh->elements.size(); ++bi) {
                            const auto& baseEl = baseMesh->elements[bi];
                            const auto ovIt = mo->elementWorldOverrides.find(static_cast<int32_t>(bi));
                            if (ovIt != mo->elementWorldOverrides.end() && ovIt->second.overrideFlag == 9u) {
                                MulMat4ColMajor(invObjWorld, ovIt->second.worldMat, finalObjMats[bi].data());
                                driven[bi] = 1u;
                            } else if (baseEl.parent_index >= 0 &&
                                       static_cast<size_t>(baseEl.parent_index) < bi &&
                                       driven[static_cast<size_t>(baseEl.parent_index)] != 0u) {
                                const size_t pi = static_cast<size_t>(baseEl.parent_index);
                                const auto refP = getRefObjMat(pi);
                                const auto refC = getRefObjMat(bi);
                                float invRefP[16]{};
                                if (invertAffineColMajor(refP.data(), invRefP)) {
                                    float relLocal[16]{};
                                    MulMat4ColMajor(invRefP, refC.data(), relLocal);
                                    MulMat4ColMajor(finalObjMats[pi].data(), relLocal, finalObjMats[bi].data());
                                } else {
                                    finalObjMats[bi] = finalObjMats[pi];
                                }
                                driven[bi] = 1u;
                            } else {
                                finalObjMats[bi] = getRefObjMat(bi);
                            }

                            if (driven[bi] != 0u) {
                                if (baseEl.type == 4u) {
                                    MulMat4ColMajor(finalObjMats[bi].data(), baseEl.local_matrix, skinPalette[bi].data());
                                } else {
                                    std::memcpy(skinPalette[bi].data(), finalObjMats[bi].data(), sizeof(float) * 16u);
                                }
                            }
                        }
                    }
                }

                // Single-pass zero-copy CPU skinning directly into mapped GPU VB + simultaneous AABB (E11-03B)
                // SRC: ChromeEngine2.c:29554, 29605, 287993-288010 (RE-015 Q15 LBS),
                //      docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3 & §5.3
                const auto& skinSourceCache =
                    entry.builtPerElement ? scene.sharedAssetMeshesPerElement : scene.sharedAssetMeshes;
                const auto sharedMeshIt = skinSourceCache.find(mo->meshAssetId);
                for (size_t si = 0; si < entry.gpuMeshHandles.size(); ++si) {
                    if (!entry.submeshIsSkinned[si]) continue;
                    if (sharedMeshIt == skinSourceCache.end()) continue;
                    const size_t sIdx = entry.submeshSharedIndices[si];
                    if (sIdx >= sharedMeshIt->second.size()) continue;
                    const uint32_t elemIdx = entry.submeshElementIndices[si];
                    const uint32_t surfIdx = entry.submeshSurfaceIndices[si];
                    if (elemIdx >= baseMesh->elements.size()) continue;
                    const auto& elem = baseMesh->elements[elemIdx];
                    if (surfIdx >= elem.surfaces.size()) continue;
                    const auto& surf = elem.surfaces[surfIdx];

                    const auto& baseVerts = sharedMeshIt->second[sIdx].baseVertices;
                    const size_t vCount = std::min(baseVerts.size(), static_cast<size_t>(surf.vertex_count));
                    chrome::renderer::GpuVertex3D* mappedVerts = nullptr;
                    uint32_t mappedCap = 0u;
                    if (vCount > 0u &&
                        vkRenderer.BeginDynamicMeshVertexWrite(entry.gpuMeshHandles[si], mappedVerts, mappedCap) &&
                        mappedVerts != nullptr && vCount <= mappedCap) {
                        float aabbMin[3]{}, aabbMax[3]{};
                        chrome::renderer::SkinSurfaceToGpuVerticesDirect(
                            surf, baseVerts, skinPalette, mappedVerts, aabbMin, aabbMax);
                        vkRenderer.EndDynamicMeshVertexWrite(entry.gpuMeshHandles[si], vCount, true, aabbMin, aabbMax);
                    }
                }

                entry.lastSkinnedSeqId = mo->anim.activeSeqId;
                entry.lastSkinnedFrame = mo->anim.currentFrame;
                entry.lastSkinnedMorphAlpha = mo->anim.morphAlpha;
                entry.lastSkinnedAnimRevision = mo->anim.animRevision;
                entry.lastSkinnedMoviePoseRevision = mo->moviePoseRevision;
                ++lastFramePerf_.skinnedUpdates;
            }
        }

        // Per-frame rigid-body hierarchical element animation (doors, containers, rotors, FPP weapon parts, helmets)
        // Honors layered secondary channels (FUN_1002a420 / FUN_1002a6b0) identically to CPU skinning.
        // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 31245-31268 (FUN_1002a6b0), 225442 (FUN_101b9cf0),
        //      Original/ChromeEngine2.dll:0x1007E4CC, JavaChromeGame/Player/BaseAnimations.java:219-233
        const bool rigidNeedsUpdate = useDirectMoviePose
            ? (entry.rigidElementMats.empty() || entry.lastRigidMoviePoseRevision != mo->moviePoseRevision)
            : (entry.rigidElementMats.empty() ||
               entry.lastRigidAnimRevision != mo->anim.animRevision ||
               entry.lastRigidSeqId != mo->anim.activeSeqId ||
               std::fabs(entry.lastRigidFrame - mo->anim.currentFrame) > 1e-3f ||
               std::fabs(entry.lastRigidMorphAlpha - mo->anim.morphAlpha) > 1e-3f);
        if (entry.hasRigidAnim && rigidNeedsUpdate) {
            if (const auto* baseMesh = bridge.GetCached3da(mo->meshAssetId)) {
                if (evaluatedWorldMatsValid) {
                    entry.rigidElementMats = evaluatedWorldMats;
                } else if (useDirectMoviePose && mo->movieElementWorldMats.size() == baseMesh->elements.size()) {
                    entry.rigidElementMats = mo->movieElementWorldMats;
                } else {
                    const auto resolveSeqMesh = [&](int32_t seqIdx) -> const chrome::level::Runtime3daMesh* {
                        if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
                            const auto& seq = mo->anim.sequences[static_cast<size_t>(seqIdx)];
                            if (!seq.external3daPath.empty()) {
                                std::string animErr;
                                const uint32_t animId = bridge.LoadOrGetCached3da(seq.external3daPath, animErr);
                                if (animId != 0) {
                                    if (const auto* ext = bridge.GetCached3da(animId)) {
                                        return ext;
                                    }
                                }
                            }
                        }
                        return baseMesh;
                    };
                    chrome::jvm::EvaluateMeshAnimElementWorldMatrices(
                        *baseMesh, mo->anim, resolveSeqMesh, entry.rigidElementMats);
                }

                // Apply ODE / Ragdoll world overrides to rigid submeshes (e.g. Helm parented to Bip01 Head)
                // SRC: ChromeEngine2.c:101398-101465 (FUN_100d98a0), 200854-201020 (FUN_1018f730)
                if (!mo->elementWorldOverrides.empty() && entry.rigidElementMats.size() == baseMesh->elements.size()) {
                    auto invertAffineColMajor = [](const float m[16], float outInv[16]) -> bool {
                        const float a00 = m[0], a01 = m[4], a02 = m[8];
                        const float a10 = m[1], a11 = m[5], a12 = m[9];
                        const float a20 = m[2], a21 = m[6], a22 = m[10];
                        const float c00 = a11 * a22 - a12 * a21;
                        const float c01 = -(a10 * a22 - a12 * a20);
                        const float c02 = a10 * a21 - a11 * a20;
                        const float det = a00 * c00 + a01 * c01 + a02 * c02;
                        if (!std::isfinite(det) || std::fabs(det) < 1e-8f) return false;
                        const float invDet = 1.0f / det;
                        outInv[0] = c00 * invDet;
                        outInv[4] = -(a01 * a22 - a02 * a21) * invDet;
                        outInv[8] =  (a01 * a12 - a02 * a11) * invDet;
                        outInv[1] = c01 * invDet;
                        outInv[5] =  (a00 * a22 - a02 * a20) * invDet;
                        outInv[9] = -(a00 * a12 - a02 * a10) * invDet;
                        outInv[2] = c02 * invDet;
                        outInv[6] = -(a00 * a21 - a01 * a20) * invDet;
                        outInv[10] = (a00 * a11 - a01 * a10) * invDet;
                        outInv[3] = outInv[7] = outInv[11] = 0.0f;
                        outInv[12] = -(outInv[0] * m[12] + outInv[4] * m[13] + outInv[8]  * m[14]);
                        outInv[13] = -(outInv[1] * m[12] + outInv[5] * m[13] + outInv[9]  * m[14]);
                        outInv[14] = -(outInv[2] * m[12] + outInv[6] * m[13] + outInv[10] * m[14]);
                        outInv[15] = 1.0f;
                        return true;
                    };
                    float objWorldMat[16]{};
                    BuildColumnMajorModelMatrix(*mo, objWorldMat);
                    float invObjWorld[16]{};
                    if (invertAffineColMajor(objWorldMat, invObjWorld)) {
                        auto& refMats = scratchRefObjMats_;
                        refMats.assign(entry.rigidElementMats.begin(), entry.rigidElementMats.end());
                        auto& driven = scratchDrivenBones_;
                        driven.assign(baseMesh->elements.size(), 0u);
                        for (size_t bi = 0; bi < baseMesh->elements.size(); ++bi) {
                            const auto& baseEl = baseMesh->elements[bi];
                            const auto ovIt = mo->elementWorldOverrides.find(static_cast<int32_t>(bi));
                            if (ovIt != mo->elementWorldOverrides.end() && ovIt->second.overrideFlag == 9u) {
                                MulMat4ColMajor(invObjWorld, ovIt->second.worldMat, entry.rigidElementMats[bi].data());
                                driven[bi] = 1u;
                            } else if (baseEl.parent_index >= 0 &&
                                       static_cast<size_t>(baseEl.parent_index) < bi &&
                                       driven[static_cast<size_t>(baseEl.parent_index)] != 0u) {
                                const size_t pi = static_cast<size_t>(baseEl.parent_index);
                                float invRefP[16]{};
                                if (invertAffineColMajor(refMats[pi].data(), invRefP)) {
                                    float relLocal[16]{};
                                    MulMat4ColMajor(invRefP, refMats[bi].data(), relLocal);
                                    MulMat4ColMajor(entry.rigidElementMats[pi].data(), relLocal, entry.rigidElementMats[bi].data());
                                } else {
                                    entry.rigidElementMats[bi] = entry.rigidElementMats[pi];
                                }
                                driven[bi] = 1u;
                            }
                        }
                    }
                }

                entry.lastRigidSeqId = mo->anim.activeSeqId;
                entry.lastRigidFrame = mo->anim.currentFrame;
                entry.lastRigidMorphAlpha = mo->anim.morphAlpha;
                entry.lastRigidAnimRevision = mo->anim.animRevision;
                entry.lastRigidMoviePoseRevision = mo->moviePoseRevision;
            }
        }

        float modelMat[16];
        BuildColumnMajorModelMatrix(*mo, modelMat);

        for (size_t i = 0; i < entry.drawItems.size(); ++i) {
            const uint32_t elemIdx = entry.submeshElementIndices[i];
            if (elemIdx < mo->hiddenElements.size() && mo->hiddenElements[elemIdx]) {
                continue;
            }
            auto item = entry.drawItems[i];
            if (entry.hasRigidAnim && !entry.submeshIsSkinned[i] && elemIdx < entry.rigidElementMats.size()) {
                MulMat4ColMajor(modelMat, entry.rigidElementMats[elemIdx].data(), item.model);
            } else {
                std::memcpy(item.model, modelMat, sizeof(item.model));
            }
            item.always_on_top = alwaysOnTop;
            // RE-039A #1: Propagate CMeshObject::meshColor[4] and BlendFuncFade to GPU push constants
            // SRC: ChromeEngine2.c:63426-63427 (FUN_10080d80), 322330-322455 (FUN_10244ff0 SetColorGen + FUN_102452f0 tfactor * user)
            if (mo->colorEnabled) {
                item.tint_rgba[0] *= mo->meshColor[0];
                item.tint_rgba[1] *= mo->meshColor[1];
                item.tint_rgba[2] *= mo->meshColor[2];
            }
            if (mo->alphaEnabled) {
                item.tint_rgba[3] = std::clamp(item.tint_rgba[3] * std::clamp(mo->meshColor[3], 0.0f, 1.0f), 0.0f, 1.0f);
                if (item.blend_mode == chrome::renderer::BlendMode::Opaque &&
                    item.tint_rgba[3] < 0.999f &&
                    item.has_blend_func_fade) {
                    item.blend_mode = item.blend_func_fade;
                    item.depth_write = false;
                    if (item.sort_bucket < chrome::renderer::SortBucket::Translucent) {
                        item.sort_bucket = chrome::renderer::SortBucket::Translucent;
                    }
                }
            }
            // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0 r_dist_cull, bit 0x400000 skip), 63326-63335 (FUN_100807c0 objectsVisRangeFade)
            item.allow_dist_cull = allowDistCull && !alwaysOnTop;
            item.cull_object_max_extent = objWorldMaxExtent;
            if (!alwaysOnTop && mo->visRangeFar <= 0.0f && mod.objectsVisRangeFade > 0.0f && mod.objectsVisRangeFade < 10000.0f) {
                item.max_render_distance = mod.objectsVisRangeFade;
            }
            outDrawItems.push_back(item);

            // RE-039D: Emit secondary passes (#2..#4, FUN_102486a0) with the same transform, tint & culling
            if (i < entry.submeshExtraPasses.size() && !entry.submeshExtraPasses[i].empty()) {
                for (auto epItem : entry.submeshExtraPasses[i]) {
                    std::memcpy(epItem.model, item.model, sizeof(epItem.model));
                    epItem.always_on_top = alwaysOnTop;
                    if (mo->colorEnabled) {
                        epItem.tint_rgba[0] *= mo->meshColor[0];
                        epItem.tint_rgba[1] *= mo->meshColor[1];
                        epItem.tint_rgba[2] *= mo->meshColor[2];
                    }
                    if (mo->alphaEnabled) {
                        epItem.tint_rgba[3] = std::clamp(epItem.tint_rgba[3] * std::clamp(mo->meshColor[3], 0.0f, 1.0f), 0.0f, 1.0f);
                        if (epItem.blend_mode == chrome::renderer::BlendMode::Opaque &&
                            epItem.tint_rgba[3] < 0.999f &&
                            epItem.has_blend_func_fade) {
                            epItem.blend_mode = epItem.blend_func_fade;
                            epItem.depth_write = false;
                            if (epItem.sort_bucket < chrome::renderer::SortBucket::Translucent) {
                                epItem.sort_bucket = chrome::renderer::SortBucket::Translucent;
                            }
                        }
                    }
                    epItem.allow_dist_cull = item.allow_dist_cull;
                    epItem.cull_object_max_extent = item.cull_object_max_extent;
                    epItem.max_render_distance = item.max_render_distance;
                    outDrawItems.push_back(epItem);
                }
            }
        }
    }
}

void JvmVulkanSceneManager::EnsureModuleUiTexturesUploaded(RuntimeModuleGpuScene& scene,
                                                           chrome::jvm::RuntimeJniBridge& bridge,
                                                           chrome::jvm::RuntimeModule& mod,
                                                           chrome::renderer::RuntimeVulkanRenderer& vkRenderer) {
    // Recursively upload textures, backgrounds, fonts, and live AVI frames for the entire CSprite tree
    // SRC: ChromeEngine2.c:117780-118290 (FUN_100fea00), 121138 (FUN_10109260) (RE-026 / RE-028)
    std::function<void(uint32_t)> processSprite = [&](uint32_t sprH) {
        auto* spr = bridge.FindSprite(sprH);
        if (!spr || spr->deletedInEngine) return;

        // 1. Sprite textures (AddTexture / AddMask)
        // Materials with "_wrap" (sprite_wrap.mat, sprite_blend_mul_wrap.mat, sprite_blend_add_wrap.mat)
        // declare addressfunc("wrap", "wrap", "wrap") in TMU0, overriding default AddTexture clamp=true.
        // SRC: Data/materials/sprites/sprite_blend_mul_wrap.mat:20, sprite_wrap.mat:20, sprite_blend_add_wrap.mat:20,
        //      ChromeEngine2.c:118733-118748 (FUN_100fff00 CSprite::SetSpriteMaterial)
        const std::string sprMatLower = ToLowerAscii(spr->spriteMaterial);
        const bool matForcesWrap = (sprMatLower.find("_wrap") != std::string::npos);
        auto uploadSpriteTexEntry = [&](chrome::jvm::RuntimeSpriteTextureEntry& texEntry) {
            // Re-validate existing binding in case a global sprite texture handle (FUN_10100540)
            // outlived the module scene that previously uploaded it.
            // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 global CTextureMgr &DAT_104bb0a0)
            if ((texEntry.gpuMaterialBinding != 0u && vkRenderer.IsMaterialBindingValid(texEntry.gpuMaterialBinding)) ||
                texEntry.resolvedPath.empty()) {
                return;
            }
            texEntry.gpuTexHandle = 0u;
            texEntry.gpuMaterialBinding = 0u;
            const bool repeatWrap = matForcesWrap || !texEntry.clamp;
            const std::string key = ToLowerAscii(texEntry.resolvedPath) + (repeatWrap ? "|R" : "|C");
            auto it = scene.uiTexPathToVkBinding.find(key);
            if (it != scene.uiTexPathToVkBinding.end()) {
                texEntry.gpuMaterialBinding = it->second;
                auto tit = scene.uiTexPathToVkTex.find(key);
                if (tit != scene.uiTexPathToVkTex.end()) {
                    texEntry.gpuTexHandle = tit->second;
                }
                return;
            }
            const uint32_t vkTex = UploadImageFileToVulkan(scene, texEntry.resolvedPath, repeatWrap, vkRenderer);
            if (vkTex != 0) {
                uint32_t binding = 0;
                std::string err;
                if (vkRenderer.CreateMaterialBinding(vkTex, 0, 0, binding, err)) {
                    texEntry.gpuTexHandle = vkTex;
                    texEntry.gpuMaterialBinding = binding;
                    scene.uiTexPathToVkBinding[key] = binding;
                    scene.uiTexPathToVkTex[key] = vkTex;
                    scene.ownedMaterialBindings.push_back(binding);
                }
            }
        };
        for (auto& texEntry : spr->textures) {
            uploadSpriteTexEntry(texEntry);
        }
        // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 global texture handles),
        //      JavaChromeEngine/MenuNew/UICursor.java:141,162 (m_cCursorPoint uses texId added on UICursor)
        if (auto* activeTex = bridge.ResolveSpriteTextureMutable(*spr, spr->activeTextureId)) {
            uploadSpriteTexEntry(*activeTex);
        }
        if (auto* activeMask = bridge.ResolveSpriteTextureMutable(*spr, spr->activeMaskId)) {
            uploadSpriteTexEntry(*activeMask);
        }

        // 1b. Combined (TMU0=albedo, TMU1=mask) binding for masked sprites (Mask.mat)
        // SRC: ChromeEngine2.c:118024-118029 (CSprite::SetupRendering), Data/materials/sprites/mask.mat:15-38
        if (spr->activeTextureId > 0 && spr->activeMaskId > 0 &&
            (spr->maskedMaterialBinding == 0u || !vkRenderer.IsMaterialBindingValid(spr->maskedMaterialBinding))) {
            spr->maskedMaterialBinding = 0u;
            const chrome::jvm::RuntimeSpriteTextureEntry* mainTex =
                bridge.ResolveSpriteTexture(*spr, spr->activeTextureId);
            const chrome::jvm::RuntimeSpriteTextureEntry* maskTex =
                bridge.ResolveSpriteTexture(*spr, spr->activeMaskId);
            if (mainTex && maskTex && mainTex->gpuTexHandle != 0 && maskTex->gpuTexHandle != 0) {
                const uint64_t pairKey =
                    (static_cast<uint64_t>(mainTex->gpuTexHandle) << 32) |
                    static_cast<uint64_t>(maskTex->gpuTexHandle);
                auto pit = scene.uiMaskedPairToVkBinding.find(pairKey);
                if (pit != scene.uiMaskedPairToVkBinding.end() && vkRenderer.IsMaterialBindingValid(pit->second)) {
                    spr->maskedMaterialBinding = pit->second;
                } else {
                    uint32_t binding = 0;
                    std::string err;
                    if (vkRenderer.CreateMaterialBinding(mainTex->gpuTexHandle, maskTex->gpuTexHandle, 0, binding, err)) {
                        spr->maskedMaterialBinding = binding;
                        scene.uiMaskedPairToVkBinding[pairKey] = binding;
                        scene.ownedMaterialBindings.push_back(binding);
                    }
                }
            }
        }

        // 2. Sprite background texture (SetBackground)
        if (!spr->backgroundPath.empty() &&
            (spr->backgroundMaterialBinding == 0u || !vkRenderer.IsMaterialBindingValid(spr->backgroundMaterialBinding))) {
            spr->backgroundMaterialBinding = 0u;
            const std::filesystem::path resolvedBg = bridge.ResolveTexturePath(spr->backgroundPath);
            if (!resolvedBg.empty()) {
                const std::string key = ToLowerAscii(resolvedBg.string());
                auto it = scene.uiTexPathToVkBinding.find(key);
                if (it != scene.uiTexPathToVkBinding.end() && vkRenderer.IsMaterialBindingValid(it->second)) {
                    spr->backgroundMaterialBinding = it->second;
                } else {
                    const uint32_t vkTex = UploadImageFileToVulkan(scene, resolvedBg, false, vkRenderer);
                    if (vkTex != 0) {
                        uint32_t binding = 0;
                        std::string err;
                        if (vkRenderer.CreateMaterialBinding(vkTex, 0, 0, binding, err)) {
                            spr->backgroundMaterialBinding = binding;
                            scene.uiTexPathToVkBinding[key] = binding;
                            scene.ownedMaterialBindings.push_back(binding);
                        }
                    }
                }
            }
        }

        // 3. Bitmap font texture (process-global CFontMgr DAT_10431a30 -> global CTextureMgr DAT_104bb0a0)
        // Owned by globalFontGpuResources_ rather than per-module scene.ownedGpuTextures/ownedMaterialBindings
        // so DestroyModuleScene() on level transitions never frees a font binding still referenced by another module.
        // SRC: ChromeEngine2.c:119339-119349 (FUN_10107690), 119943-120063 (FUN_10107f10/7fd0/8050),
        //      120114-120118 (FUN_10108110 global CFontMgr singleton)
        if (!spr->fontId.empty()) {
            if (auto* font = bridge.FindLoadedFontMutable(spr->fontId)) {
                const bool hasValidBinding =
                    font->gpuMaterialBinding != 0u &&
                    vkRenderer.IsMaterialBindingValid(font->gpuMaterialBinding);
                if (font->loaded && !hasValidBinding && !font->resolvedDatPath.empty()) {
                    font->gpuTexHandle = 0u;
                    font->gpuMaterialBinding = 0u;
                    auto git = globalFontGpuResources_.find(spr->fontId);
                    if (git != globalFontGpuResources_.end() &&
                        git->second.resolvedDatPath == font->resolvedDatPath &&
                        vkRenderer.IsMaterialBindingValid(git->second.vkMatBinding)) {
                        font->gpuTexHandle = git->second.vkTexHandle;
                        font->gpuMaterialBinding = git->second.vkMatBinding;
                    } else {
                        if (git != globalFontGpuResources_.end()) {
                            if (git->second.vkMatBinding != 0u) {
                                vkRenderer.ReleaseMaterialBinding(git->second.vkMatBinding);
                            }
                            if (git->second.vkTexHandle != 0u) {
                                vkRenderer.ReleaseTexture(git->second.vkTexHandle);
                            }
                            globalFontGpuResources_.erase(git);
                        }
                        chrome::assets::RuntimeBitmapFont decoded{};
                        std::string err;
                        if (chrome::assets::LoadFntFile(font->resolvedDatPath, decoded, err) && !decoded.rgbaPixels.empty()) {
                            uint32_t vkTex = 0;
                            if (vkRenderer.UploadTextureRgba8(decoded.textureWidth, decoded.textureHeight,
                                                              decoded.rgbaPixels.data(), false, vkTex, err)) {
                                uint32_t binding = 0;
                                if (vkRenderer.CreateMaterialBinding(vkTex, 0, 0, binding, err)) {
                                    font->gpuTexHandle = vkTex;
                                    font->gpuMaterialBinding = binding;
                                    globalFontGpuResources_[spr->fontId] = {vkTex, binding, font->resolvedDatPath};
                                } else {
                                    vkRenderer.ReleaseTexture(vkTex);
                                }
                            }
                        }
                    }
                }
            }
        }

        // 4. Live Sprite AVI frame if playing
        if (const auto* aviState = bridge.FindSpriteAviState(sprH)) {
            if (aviState->playing && aviState->width > 0 && aviState->height > 0 && !aviState->rgbaFrame.empty()) {
                auto& gpuAvi = scene.spriteAviTextures[sprH];
                std::string err;
                if (gpuAvi.vkTexHandle == 0 || gpuAvi.width != aviState->width || gpuAvi.height != aviState->height) {
                    if (gpuAvi.vkMatBinding != 0) {
                        vkRenderer.ReleaseMaterialBinding(gpuAvi.vkMatBinding);
                        gpuAvi.vkMatBinding = 0;
                    }
                    if (gpuAvi.vkTexHandle != 0) {
                        vkRenderer.ReleaseTexture(gpuAvi.vkTexHandle);
                        gpuAvi.vkTexHandle = 0;
                    }
                    if (vkRenderer.UploadTextureRgba8(aviState->width, aviState->height,
                                                      aviState->rgbaFrame.data(), false, gpuAvi.vkTexHandle, err)) {
                        gpuAvi.width = aviState->width;
                        gpuAvi.height = aviState->height;
                        vkRenderer.CreateMaterialBinding(gpuAvi.vkTexHandle, 0, 0, gpuAvi.vkMatBinding, err);
                    }
                    gpuAvi.uploadedGen = aviState->frameGen;
                } else if (gpuAvi.uploadedGen != aviState->frameGen) {
                    vkRenderer.UpdateTextureRgba8(gpuAvi.vkTexHandle, aviState->width, aviState->height,
                                                  aviState->rgbaFrame.data(), err);
                    gpuAvi.uploadedGen = aviState->frameGen;
                }

                if (gpuAvi.vkMatBinding != 0) {
                    if (spr->textures.empty()) {
                        chrome::jvm::RuntimeSpriteTextureEntry e{};
                        e.texId = 1;
                        e.width = aviState->width;
                        e.height = aviState->height;
                        e.gpuTexHandle = gpuAvi.vkTexHandle;
                        e.gpuMaterialBinding = gpuAvi.vkMatBinding;
                        spr->textures.push_back(e);
                        spr->activeTextureId = 1;
                    } else {
                        spr->textures[0].gpuTexHandle = gpuAvi.vkTexHandle;
                        spr->textures[0].gpuMaterialBinding = gpuAvi.vkMatBinding;
                        spr->activeTextureId = spr->textures[0].texId;
                    }
                }
            }
        }

        // Recurse into child sprites (UI buttons, frames, labels)
        const std::vector<uint32_t> childrenCopy = spr->children;
        for (uint32_t childH : childrenCopy) {
            processSprite(childH);
        }
    };

    for (uint32_t rootH : mod.spriteMgr.rootSprites) {
        processSprite(rootH);
    }
    for (uint32_t sprH : mod.spriteIds) {
        processSprite(sprH);
    }
}

bool JvmVulkanSceneManager::RenderActiveModules(chrome::jvm::RuntimeJniBridge& bridge,
                                                chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                                const std::filesystem::path& gameDir,
                                                std::string& outError) {
    // SRC: ChromeEngine2.c:238664-239050 (FUN_101cf1c0: CGame::Render)
    if (!vkRenderer.IsInitialized() || !bridge.gameRenderingEnabled_) {
        return true;
    }

    frameDrawItems_.clear();
    frameHudQuads_.clear();
    framePostOverlayHudQuads_.clear();
    framePreHudOverlayViews_.clear();
    frameOverlayViews_.clear();
    lastFramePerf_ = RuntimeScenePerfStats{};

    const float virtualW = static_cast<float>(std::max(1, bridge.GameState().screenWidth));
    const float virtualH = static_cast<float>(std::max(1, bridge.GameState().screenHeight));
    const float swapW = static_cast<float>(std::max<uint32_t>(1u, vkRenderer.SwapchainWidth()));
    const float swapH = static_cast<float>(std::max<uint32_t>(1u, vkRenderer.SwapchainHeight()));

    // Classify whether a CLevelView covers the main 3D viewport (fullscreen 0,0,W,H or letterbox movie 0,stripe,W,H-2*stripe)
    // vs a sub-viewport (e.g. TalkingHeadModule portrait box or ImplantModule 3D window).
    // SRC: ChromeEngine2.c:20146-20165 (FUN_1001a5f0 CLevel::Render), 24332-24340 (FUN_1001fdd0 CLevelView viewport),
    //      JavaChromeGame/ChromeModule.java:764,800 (SetViewFullscreen / SetViewMovie),
    //      JavaChromeGame/HUD/TalkingHeads/TalkingHeadModule.java:91-95, JavaChromeGame/HUD/HUDCompNiunia.java:400-423
    auto isMainFullscreenView = [&](const chrome::jvm::RuntimeView& view) -> bool {
        return view.x >= -1.0f && view.x <= 1.0f && view.w >= virtualW - 1.0f && view.h >= virtualH * 0.5f;
    };

    auto uploadDirtyRuntimeTrees = [&](RuntimeModuleGpuScene& scene, chrome::jvm::RuntimeModule& mod) {
        // RE-037: Incremental GPU upload for runtime trees added via Module::AddTree (FUN_10042de0 / FUN_10042fa0)
        if (!mod.treesDirty || !mod.levelMap || scene.uploadedTreeCount >= mod.levelMap->trees.size()) {
            return;
        }
        const std::filesystem::path dataDir = gameDir / "Data";
        const std::string levelName = mod.levelMap->level_name;
        for (size_t ti = scene.uploadedTreeCount; ti < mod.levelMap->trees.size(); ++ti) {
            const auto& treeInst = mod.levelMap->trees[ti];
            if (treeInst.tree_type_index >= mod.levelMap->tree_types.size()) continue;
            const auto& tt = mod.levelMap->tree_types[treeInst.tree_type_index];
            if (tt.kind == 2 || tt.path.empty()) continue;
            std::string err;
            const uint32_t assetId = bridge.LoadOrGetCached3da(tt.path, err);
            const auto* mesh3da = (assetId != 0) ? bridge.GetCached3da(assetId) : nullptr;
            if (!mesh3da) continue;
            std::vector<chrome::renderer::BuiltSubmesh> subs;
            if (!chrome::renderer::Build3daSubmeshes(*mesh3da, nullptr, nullptr, subs, err, true)) continue;
            for (const auto& sub : subs) {
                uint32_t meshH = 0;
                if (!vkRenderer.UploadMesh(sub.vertices, sub.indices, meshH, err)) continue;
                scene.ownedGpuMeshes.push_back(meshH);
                chrome::renderer::RuntimeMaterialDesc matDesc{};
                const uint32_t binding = ResolveOrUploadMaterialBinding(
                    scene, sub.material_name, 0, dataDir, levelName, vkRenderer, matDesc);
                chrome::renderer::VulkanDrawItem item{};
                item.mesh_handle = meshH;
                item.material_binding = binding;
                std::memcpy(item.model, treeInst.world_matrix, sizeof(item.model));
                item.is_tree = true;
                // SRC: ChromeEngine2.c:49495, 49510 (FUN_1004bc50), TreeInst.vsh:28, TreeInstLit.vsh:35
                const float treeShade = (treeInst.param_64 > 0.0f && treeInst.param_64 <= 1.0f) ? treeInst.param_64 : 1.0f;
                item.tint_rgba[0] = treeShade;
                item.tint_rgba[1] = treeShade;
                item.tint_rgba[2] = treeShade;
                item.unlit = matDesc.unlit;
                item.cull_mode = matDesc.cull_mode;
                item.alpha_op = matDesc.state.alpha_op;
                item.alpha_ref = matDesc.state.alpha_ref;
                item.blend_mode = matDesc.state.blend;
                item.fog_mode = matDesc.state.fog;
                item.sort_bucket = matDesc.state.bucket;
                item.depth_test = matDesc.state.depth_test;
                item.depth_write = matDesc.state.depth_write;
                scene.staticDrawItems.push_back(item);
                for (size_t pi = 0; pi < matDesc.extra_passes.size(); ++pi) {
                    const auto& ep = matDesc.extra_passes[pi];
                    if (!ep.has_visible_output) continue;
                    const uint32_t epBind = UploadMaterialPassBinding(
                        scene, ep, 0u, dataDir, levelName, vkRenderer);
                    if (epBind == 0u) continue;
                    chrome::renderer::VulkanDrawItem epItem = item;
                    ApplyExtraMaterialPassToDrawItem(
                        ep, epBind, false, 0u, static_cast<uint8_t>(pi + 1u), epItem);
                    scene.staticDrawItems.push_back(epItem);
                }
            }
        }
        scene.uploadedTreeCount = mod.levelMap->trees.size();
        mod.treesDirty = false;
    };

    auto appendSubViewportOverlay = [&](RuntimeModuleGpuScene& scene,
                                        chrome::jvm::RuntimeModule& mod,
                                        const chrome::jvm::RuntimeView& view,
                                        std::vector<chrome::renderer::VulkanOverlay3DView>& outOverlays) {
        if (!view.active || view.cameraId == 0 || view.w <= 0.0f || view.h <= 0.0f) {
            return;
        }
        const auto* ovCam = bridge.FindCamera(view.cameraId);
        if (!ovCam) return;
        chrome::renderer::VulkanOverlay3DView ov{};
        EnsureStaticSceneUploaded(scene, bridge, mod, vkRenderer, gameDir);
        uploadDirtyRuntimeTrees(scene, mod);
        for (const auto& item : scene.staticDrawItems) {
            ov.drawItems.push_back(item);
        }
        for (const auto& cell : scene.batchedTreeCells) {
            for (const auto& item : cell.lodItems[0]) {
                ov.drawItems.push_back(item);
            }
        }
        SyncDynamicMeshes(scene, bridge, mod, vkRenderer, gameDir, ov.drawItems,
                          ovCam,
                          static_cast<uint32_t>(std::max(1.0f, view.w)),
                          static_cast<uint32_t>(std::max(1.0f, view.h)),
                          false);
        if (ov.drawItems.empty()) return;

        const auto uiRect = chrome::renderer::ComputeAspectPreservingHudRect(swapW, swapH);
        const auto ovAnchor = chrome::renderer::ClassifyHudHorizontalAnchor(
            view.x / virtualW, (view.x + view.w) / virtualW);
        const float baseX = chrome::renderer::HudAnchorOffsetX(ovAnchor, uiRect);
        const float scaleX = uiRect.w / virtualW;
        const float scaleY = uiRect.h / virtualH;
        // SRC: ChromeEngine2.c:24336-24337 (FUN_1001fdd0: topY = screenH - view.y - view.h),
        //      JavaChromeGame/HUD/TalkingHeads/TalkingHeadModule.java:168-181 (bottom-left Y origin)
        const float topY = virtualH - (view.y + view.h);
        ov.vpX = baseX + view.x * scaleX;
        ov.vpY = uiRect.y + topY * scaleY;
        ov.vpW = view.w * scaleX;
        ov.vpH = view.h * scaleY;
        // SRC: ChromeEngine2.c:23649-23650 (FUN_1001f350 CLevelView+0x78 clearColor==0 -> transparent overlay)
        ov.transparentBackground = !view.clearColor;
        BuildSceneUniformsFromCamera(*ovCam, mod,
                                     static_cast<uint32_t>(std::max(1.0f, ov.vpW)),
                                     static_cast<uint32_t>(std::max(1.0f, ov.vpH)),
                                     bridge.GetElapsedTime(), ov.uniforms);
        outOverlays.push_back(std::move(ov));
    };

    const chrome::jvm::RuntimeCamera* activeCamera = nullptr;
    chrome::jvm::RuntimeModule* active3DModule = nullptr;
    const char* activeCameraSource = "None";

    // Two passes: renderAfterSprites == false first, then true (FUN_101cf1c0)
    SyncGlobalFontGpuResources(bridge, vkRenderer);
    chrome::jvm::RuntimeCamera movieCameraStorage{};
    const std::vector<uint32_t> activeMods = bridge.ActiveModuleHandles();
    for (int pass = 0; pass < 2; ++pass) {
        const bool wantAfterSprites = (pass == 1);
        for (uint32_t modH : activeMods) {
            auto* mod = bridge.FindModule(modH);
            if (!mod || !mod->active || mod->deletedInEngine || !mod->renderFlag) {
                continue;
            }
            if (mod->renderAfterSprites != wantAfterSprites) {
                continue;
            }

            RuntimeModuleGpuScene& scene = GetOrCreateScene(modH);
            const auto tUi0 = std::chrono::steady_clock::now();
            EnsureModuleUiTexturesUploaded(scene, bridge, *mod, vkRenderer);
            lastFramePerf_.uiTexMs +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tUi0).count();

            // Check if this module has an active CMovieManager camera (takes priority over level views)
            // or an active 3D view / level camera.
            // SRC: ChromeEngine2.c:227625-227637 (FUN_101be410: CMovieManager disables level views and binds movie camera),
            //      ChromeEngine2.c:238800 (CGame::Render), JavaChromeGame/Chrome3DSceneModule.java:196 (SetMovieView)
            if (!bridge.IsRenderSpritesOnly()) {
                const chrome::jvm::RuntimeCamera* modCam = nullptr;
                const char* modCamSource = "None";
                if (mod->movieState.playing || mod->movieState.noStop) {
                    // Per-key world-space resolver for CMovieKeyVectorLinked (+0x6c obj, +0x70 meshElem, +0x74 obj_ref_id, +0x78 obj_ref_name)
                    // SRC: ChromeEngine2.c:216728-216766 (FUN_101aabe0: resolves +0x6c object and +0x70 mesh element via FUN_1002af70),
                    //      ChromeEngine2.c:31601-31620 (FUN_1002af70: CMeshHierarchy::FindElement matches base name without _0/_1 LOD suffix),
                    //      ChromeEngine2.c:225799-225850 (FUN_101bab50) & ChromeEngine2.dll:0x101a6a50 (CMovieKeyVectorLinked::GetWorldPos vtable+0x38:
                    //      unconditionally transforms inPt by full 4x4 matrix of +0x70 mesh element or +0x6c object, ignoring +0x88)
                    auto resolveKeyPoint = [&](const float inPt[3],
                                               int32_t objRefId,
                                               const std::string& objRefName,
                                               bool useObjRef,
                                               float outPt[3]) {
                        (void)useObjRef;
                        outPt[0] = inPt[0];
                        outPt[1] = inPt[1];
                        outPt[2] = inPt[2];
                        if (objRefId <= 0) return;
                        auto it = mod->mapObjectIdToHandle.find(objRefId);
                        if (it == mod->mapObjectIdToHandle.end()) return;
                        const auto* refCo = bridge.FindControlObject(it->second);
                        if (!refCo || refCo->deletedInEngine) return;

                        float m[16];
                        BuildColumnMajorModelMatrix(*refCo, m);

                        // Prefer mesh element/bone matrix when obj_ref_name (+0x78) is specified (FUN_101aabe0 / FUN_1002af70).
                        // Match exact name first, then LOD 0 "<name>_0", then any "<name>_<digit>" (CMeshHierarchy strips LOD suffixes).
                        if (!objRefName.empty()) {
                            if (const auto* refMo = bridge.FindMeshObject(it->second); refMo && refMo->meshAssetId != 0) {
                                if (const auto* mesh = bridge.GetCached3da(refMo->meshAssetId)) {
                                    const std::string wantLower = ToLowerAscii(objRefName);
                                    const std::string wantLod0 = wantLower + "_0";
                                    size_t matchedIdx = mesh->elements.size();
                                    size_t lod0Idx = mesh->elements.size();
                                    size_t lodAnyIdx = mesh->elements.size();
                                    for (size_t ei = 0; ei < mesh->elements.size(); ++ei) {
                                        const std::string en = ToLowerAscii(mesh->elements[ei].name);
                                        if (en == wantLower) {
                                            matchedIdx = ei;
                                            break;
                                        }
                                        if (lod0Idx == mesh->elements.size() && en == wantLod0) {
                                            lod0Idx = ei;
                                        } else if (lodAnyIdx == mesh->elements.size() &&
                                                   en.size() == wantLower.size() + 2 &&
                                                   en[wantLower.size()] == '_' &&
                                                   std::isdigit(static_cast<unsigned char>(en.back())) &&
                                                   en.compare(0, wantLower.size(), wantLower) == 0) {
                                            lodAnyIdx = ei;
                                        }
                                    }
                                    if (matchedIdx == mesh->elements.size()) {
                                        matchedIdx = (lod0Idx < mesh->elements.size()) ? lod0Idx : lodAnyIdx;
                                    }
                                    if (matchedIdx < mesh->elements.size()) {
                                        std::vector<std::array<float, 16>> elemMats;
                                        chrome::level::EvaluateElementMatrices(*mesh, refMo->anim.currentFrame, elemMats);
                                        if (matchedIdx < elemMats.size()) {
                                            const float* e = elemMats[matchedIdx].data();
                                            float combined[16]{};
                                            for (int col = 0; col < 4; ++col) {
                                                for (int row = 0; row < 4; ++row) {
                                                    combined[col * 4 + row] =
                                                        m[0 * 4 + row] * e[col * 4 + 0] +
                                                        m[1 * 4 + row] * e[col * 4 + 1] +
                                                        m[2 * 4 + row] * e[col * 4 + 2] +
                                                        m[3 * 4 + row] * e[col * 4 + 3];
                                                }
                                            }
                                            std::memcpy(m, combined, sizeof(m));
                                        }
                                    }
                                }
                            }
                        }

                        // Always apply full 4x4 world matrix transform (FUN_101bab50 / ChromeEngine2.dll:0x101a6a50)
                        outPt[0] = m[0] * inPt[0] + m[4] * inPt[1] + m[8]  * inPt[2] + m[12];
                        outPt[1] = m[1] * inPt[0] + m[5] * inPt[1] + m[9]  * inPt[2] + m[13];
                        outPt[2] = m[2] * inPt[0] + m[6] * inPt[1] + m[10] * inPt[2] + m[14];
                    };

                    const auto sample = mod->moviePlayer.SampleCurrent(resolveKeyPoint);
                    if (sample.valid) {
                        const float* camPos = sample.pos;
                        const float* camTarget = sample.target;

                        movieCameraStorage = {};
                        movieCameraStorage.pos[0] = camPos[0];
                        movieCameraStorage.pos[1] = camPos[1];
                        movieCameraStorage.pos[2] = camPos[2];
                        // RH Y-up looking along -Forward (FUN_10203290): forward = normalize(pos - target)
                        float fx = camPos[0] - camTarget[0];
                        float fy = camPos[1] - camTarget[1];
                        float fz = camPos[2] - camTarget[2];
                        const float fLen = std::sqrt(fx * fx + fy * fy + fz * fz);
                        if (fLen > 1e-5f) {
                            fx /= fLen; fy /= fLen; fz /= fLen;
                        } else {
                            fx = 0.0f; fy = 0.0f; fz = 1.0f;
                        }
                        float worldUp[3] = {0.0f, 1.0f, 0.0f};
                        if (std::fabs(fy) > 0.99f) {
                            worldUp[0] = 0.0f; worldUp[1] = 0.0f; worldUp[2] = 1.0f;
                        }
                        // right = normalize(worldUp x forward)
                        float rx = worldUp[1] * fz - worldUp[2] * fy;
                        float ry = worldUp[2] * fx - worldUp[0] * fz;
                        float rz = worldUp[0] * fy - worldUp[1] * fx;
                        const float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
                        if (rLen > 1e-5f) {
                            rx /= rLen; ry /= rLen; rz /= rLen;
                        } else {
                            rx = 1.0f; ry = 0.0f; rz = 0.0f;
                        }
                        // up = forward x right
                        float ux = fy * rz - fz * ry;
                        float uy = fz * rx - fx * rz;
                        float uz = fx * ry - fy * rx;

                        // Apply camera roll around forward axis (FUN_10203290 / CMovieTrackCamera 0x004A)
                        if (std::fabs(sample.roll_deg) > 1e-4f) {
                            const float rollRad = sample.roll_deg * (3.14159265358979323846f / 180.0f);
                            const float cr = std::cos(rollRad);
                            const float sr = std::sin(rollRad);
                            const float nrx = rx * cr + ux * sr;
                            const float nry = ry * cr + uy * sr;
                            const float nrz = rz * cr + uz * sr;
                            const float nux = -rx * sr + ux * cr;
                            const float nuy = -ry * sr + uy * cr;
                            const float nuz = -rz * sr + uz * cr;
                            rx = nrx; ry = nry; rz = nrz;
                            ux = nux; uy = nuy; uz = nuz;
                        }

                        movieCameraStorage.right[0] = rx; movieCameraStorage.right[1] = ry; movieCameraStorage.right[2] = rz;
                        movieCameraStorage.up[0] = ux; movieCameraStorage.up[1] = uy; movieCameraStorage.up[2] = uz;
                        movieCameraStorage.forward[0] = fx; movieCameraStorage.forward[1] = fy; movieCameraStorage.forward[2] = fz;
                        movieCameraStorage.fovDeg = sample.fov_deg;
                        movieCameraStorage.clipNear = sample.near_clip;
                        movieCameraStorage.clipFar = sample.far_clip;
                        modCam = &movieCameraStorage;
                        modCamSource = "Movie";
                    }
                }
                if (!wantAfterSprites && !modCam) {
                    for (const auto& view : mod->views) {
                        if (view.active && view.cameraId != 0 && isMainFullscreenView(view)) {
                            modCam = bridge.FindCamera(view.cameraId);
                            if (modCam) {
                                modCamSource = "View";
                                break;
                            }
                        }
                    }
                }
                if (!wantAfterSprites && !modCam && mod->views.empty() && mod->activeCameraHandle != 0) {
                    modCam = bridge.FindCamera(mod->activeCameraHandle);
                    if (modCam) {
                        modCamSource = "ModuleActive";
                    }
                }

                if (wantAfterSprites) {
                    // Post-HUD 3D sub-viewport overlays (e.g. TalkingHeadModule with SetRenderAfterSprites(true))
                    // SRC: ChromeEngine2.c:238932-238970 (FUN_101cf1c0: CModule+0xd90 renderAfterSprites),
                    //      JavaChromeGame/HUD/TalkingHeads/TalkingHeadModule.java:91-185 (bottom-left Y origin)
                    for (const auto& view : mod->views) {
                        appendSubViewportOverlay(scene, *mod, view, frameOverlayViews_);
                    }
                } else {
                    if (modCam) {
                        EnsureStaticSceneUploaded(scene, bridge, *mod, vkRenderer, gameDir);
                        uploadDirtyRuntimeTrees(scene, *mod);
                        const float treeVisFar = (mod->treesVisibilityRange > 0.0f) ? mod->treesVisibilityRange : 22000.0f;
                        const bool dynamicShadowsActive =
                            (vkRenderer.GetLightingMode() == chrome::renderer::LightingMode::Dynamic);

                        // E11-03: GeoMipMap Terrain LOD selection & 4-way neighbor stitching (+ per-CSM-cascade LOD)
                        // SRC: ChromeEngine2.c:35261-35470 (FUN_10031db0), 21062 (FOV error scale), 21104-21107 (minLod), 34957 (RecalcErrors)
                        if (!scene.terrainSectors.empty() &&
                            scene.terrainStaticDrawIndices.size() == scene.terrainSectors.size()) {
                            if (mod->terrainErrorsDirty && mod->levelMap && mod->levelMap->terrain.present) {
                                chrome::renderer::RecalcTerrainSectorErrors(
                                    mod->heightMap, mod->levelMap->terrain,
                                    mod->terrainHeightErrorParam, scene.terrainSectors);
                                mod->terrainErrorsDirty = false;
                            }
                            // Use aspect-independent 4:3 Hor+ horizontal zoom scale * terrainZoomFactor (no LOD drop in 16:9)
                            // SRC: ChromeEngine2.c:21062 (CTerrain LOD FOV & terrainZoomFactor scale)
                            const float fovRad = std::clamp(modCam->fovDeg, 10.0f, 160.0f) * (3.14159265f / 180.0f);
                            const float zoomScale = (1.0f / std::tan(fovRad * 0.5f)) *
                                                    std::max(0.01f, mod->terrainZoomFactor);

                            chrome::renderer::SelectTerrainSectorLods(
                                scene.terrainSectors, scene.terrainSectorsX, scene.terrainSectorsZ,
                                modCam->pos, zoomScale, 0u, scratchTerrainLods_, scratchTerrainMasks_);

                            double sumLod = 0.0;
                            uint32_t lodSecCount = 0u;
                            for (size_t si = 0; si < scene.terrainSectors.size(); ++si) {
                                const size_t drawIdx = scene.terrainStaticDrawIndices[si];
                                if (drawIdx >= scene.staticDrawItems.size()) continue;
                                const auto& sec = scene.terrainSectors[si];
                                auto& di = scene.staticDrawItems[drawIdx];
                                if (sec.supports_lod) {
                                    const uint8_t lod = scratchTerrainLods_[si];
                                    const uint8_t mask = scratchTerrainMasks_[si];
                                    const auto& pat = scene.terrainLodPatterns[lod][mask];
                                    di.first_index = pat.first_index;
                                    di.index_count = pat.index_count;
                                    di.vertex_offset = sec.base_vertex;
                                    di.shadow_cascade_first_index[0] = pat.first_index;
                                    di.shadow_cascade_index_count[0] = pat.index_count;
                                    sumLod += static_cast<double>(lod);
                                    ++lodSecCount;
                                }
                            }
                            if (lodSecCount > 0u) {
                                lastFramePerf_.terrainLodAvg = static_cast<float>(sumLod / static_cast<double>(lodSecCount));
                            }

                            if (dynamicShadowsActive) {
                                for (uint32_t casc = 1u; casc < 4u; ++casc) {
                                    chrome::renderer::SelectTerrainSectorLods(
                                        scene.terrainSectors, scene.terrainSectorsX, scene.terrainSectorsZ,
                                        modCam->pos, zoomScale, casc, scratchTerrainLods_, scratchTerrainMasks_);
                                    for (size_t si = 0; si < scene.terrainSectors.size(); ++si) {
                                        const size_t drawIdx = scene.terrainStaticDrawIndices[si];
                                        if (drawIdx >= scene.staticDrawItems.size() || !scene.terrainSectors[si].supports_lod) {
                                            continue;
                                        }
                                        const auto& pat = scene.terrainLodPatterns[scratchTerrainLods_[si]][scratchTerrainMasks_[si]];
                                        scene.staticDrawItems[drawIdx].shadow_cascade_first_index[casc] = pat.first_index;
                                        scene.staticDrawItems[drawIdx].shadow_cascade_index_count[casc] = pat.index_count;
                                    }
                                }
                            }
                        }

                        // SRC: ChromeEngine2.c:21153 (FUN_1002f160 CTerrain::RenderHorizon gated by +0x4180 terrainHorizonEnabled)
                        if (mod->terrainHorizonEnabled && scene.hasHorizonDrawItem) {
                            frameDrawItems_.push_back(scene.horizonDrawItem);
                        }
                        for (auto item : scene.staticDrawItems) {
                            if (item.is_tree) {
                                // SRC: ChromeEngine2.c:46314 (FUN_10046250 CTrees FarClip = visFar)
                                item.max_render_distance = treeVisFar;
                            }
                            frameDrawItems_.push_back(item);
                        }

                        // E11-03: Emit spatially batched 60x60 m tree cells with .3da LOD selection (FUN_10046970)
                        // SRC: ChromeEngine2.c:46480-46500 (FUN_10046970: (1 - f8 / (lodFactor * 5.5e-5 * d^2 + f8)) * lodCount),
                        //      46314 (FUN_10046250 CTrees visFar)
                        for (const auto& cell : scene.batchedTreeCells) {
                            uint32_t lodIdx = 0u;
                            if (cell.lodCount > 1u) {
                                const float cx = std::clamp(modCam->pos[0], cell.aabbMin[0], cell.aabbMax[0]);
                                const float cy = std::clamp(modCam->pos[1], cell.aabbMin[1], cell.aabbMax[1]);
                                const float cz = std::clamp(modCam->pos[2], cell.aabbMin[2], cell.aabbMax[2]);
                                const float dx = modCam->pos[0] - cx;
                                const float dy = modCam->pos[1] - cy;
                                const float dz = modCam->pos[2] - cz;
                                const float distSq = dx * dx + dy * dy + dz * dz;
                                const float f8 = std::max(1.0f, cell.avgTreeRadius);
                                const float raw = (1.0f - f8 / (cell.lodFactor * 5.5e-5f * distSq + f8)) *
                                                  static_cast<float>(cell.lodCount);
                                lodIdx = static_cast<uint32_t>(
                                    std::clamp(static_cast<int32_t>(std::floor(raw)), 0,
                                               static_cast<int32_t>(cell.lodCount) - 1));
                            }
                            for (auto item : cell.lodItems[lodIdx]) {
                                item.max_render_distance = treeVisFar;
                                frameDrawItems_.push_back(item);
                            }
                        }

                        // Increment CModule+0x344 render frame counter before main-camera SyncDynamicMeshes (FUN_10058c50)
                        // SRC: ChromeEngine2.c:16434, 20917, 21144, 55313-55317 (FUN_10058c50)
                        ++mod->currentRenderFrameId;
                        const auto tDyn0 = std::chrono::steady_clock::now();
                        SyncDynamicMeshes(scene, bridge, *mod, vkRenderer, gameDir, frameDrawItems_,
                                          modCam, swapW, swapH, dynamicShadowsActive, true);
                        lastFramePerf_.dynMeshMs +=
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDyn0).count();
                        lastFramePerf_.dynMeshEntries += static_cast<uint32_t>(scene.dynamicMeshes.size());
                        activeCamera = modCam;
                        active3DModule = mod;
                        activeCameraSource = modCamSource;
                    }
                    // Pre-HUD 3D sub-viewport views (renderAfterSprites == false, e.g. TalkingHeadModule after
                    // HUDCompNiunia.SetActiveModuleSingle(false) when InGameMenu opens): keep clipped to CLevelView rect,
                    // NEVER promote to fullscreen main 3D scene!
                    // SRC: ChromeEngine2.c:20146-20165 (FUN_1001a5f0), 24332-24340 (FUN_1001fdd0),
                    //      238879-238928 (FUN_101cf1c0 pass 0), JavaChromeGame/HUD/HUDCompNiunia.java:400-423
                    if (!mod->movieState.playing && !mod->movieState.noStop) {
                        for (const auto& view : mod->views) {
                            if (view.active && view.cameraId != 0 && !isMainFullscreenView(view)) {
                                appendSubViewportOverlay(scene, *mod, view, framePreHudOverlayViews_);
                            }
                        }
                    }
                }
            }
        }
    }

    // Collect 2D sprites split by renderAfterSprites (pass 0 before 3D overlays, pass 1 after 3D overlays)
    // SRC: ChromeEngine2.c:238890-238975 (FUN_101cf1c0 CGame::Render: CModule+0xd90 renderAfterSprites)
    bridge.CollectActiveModulesSpritesToHudQuads(frameHudQuads_, false);
    bridge.CollectActiveModulesSpritesToHudQuads(framePostOverlayHudQuads_, true);

    // RE-032: Grass (CGrass), Water (CWater) & Underwater Camera Evaluation
    // SRC: ChromeEngine2.c:40800-41850 (CGrass), 37658-38960 (CWater)
    chrome::env::WaterCameraEval waterEval{};
    chrome::jvm::RuntimeCamera effectiveRenderCam{};
    if (activeCamera) {
        effectiveRenderCam = *activeCamera;
    }
    if (activeCamera && active3DModule) {
        RuntimeModuleGpuScene& envScene = GetOrCreateScene(active3DModule->handleId);
        const std::filesystem::path dataDir = gameDir / "Data";
        const std::string levelName = (active3DModule->levelMap && !active3DModule->levelMap->level_name.empty())
                                          ? active3DModule->levelMap->level_name
                                          : std::string();

        // 1. Grass X-billboard batches (chunk 0x0008 kind == 2)
        bool viewWantsGrass = true;
        for (const auto& v : active3DModule->views) {
            if (v.active) {
                viewWantsGrass = v.renderGrass;
                break;
            }
        }
        if (viewWantsGrass && active3DModule->grassSystem.IsRenderGrassEnabled() &&
            !active3DModule->grassSystem.Instances().empty()) {
            const auto tGrass0 = std::chrono::steady_clock::now();
            chrome::renderer::GpuSceneUniforms grassCamUbo{};
            BuildSceneUniformsFromCamera(*activeCamera, *active3DModule,
                                         static_cast<uint32_t>(swapW), static_cast<uint32_t>(swapH),
                                         bridge.GetElapsedTime(), grassCamUbo);
            const chrome::renderer::FrustumPlanes grassFrustum =
                chrome::renderer::ExtractFrustumPlanesFromViewProj(grassCamUbo.view_proj);
            std::vector<chrome::env::GrassTypeBatch> grassBatches;
            active3DModule->grassSystem.BuildFrameGeometry(
                activeCamera->pos, activeCamera->forward,
                grassFrustum.valid ? grassFrustum.planes : nullptr,
                bridge.GetElapsedTime(), grassBatches);
            active3DModule->grassSystem.ClearTransientPushers();

            auto& gTypes = active3DModule->grassSystem.MutableTypes();
            if (envScene.grassMeshHandles.size() < gTypes.size()) {
                envScene.grassMeshHandles.resize(gTypes.size(), 0u);
                envScene.grassVertexCaps.resize(gTypes.size(), 0u);
            }

            for (size_t ti = 0; ti < grassBatches.size() && ti < gTypes.size(); ++ti) {
                const auto& batch = grassBatches[ti];
                if (batch.vertices.empty() || batch.indices.empty()) continue;

                if (gTypes[ti].materialDirty || gTypes[ti].gpuMaterialBinding == 0) {
                    chrome::renderer::RuntimeMaterialDesc matDesc{};
                    gTypes[ti].gpuMaterialBinding = ResolveOrUploadMaterialBinding(
                        envScene, gTypes[ti].materialPath, 0u, dataDir, levelName, vkRenderer, matDesc);
                    gTypes[ti].materialDirty = false;
                }

                if (envScene.grassMeshHandles[ti] == 0 || batch.vertices.size() > envScene.grassVertexCaps[ti]) {
                    if (envScene.grassMeshHandles[ti] != 0) {
                        vkRenderer.ReleaseMesh(envScene.grassMeshHandles[ti]);
                        envScene.grassMeshHandles[ti] = 0;
                    }
                    const size_t newCap = std::max<size_t>(256u, batch.vertices.size() * 2u);
                    std::vector<chrome::renderer::GpuVertex3D> initV(newCap);
                    std::memcpy(initV.data(), batch.vertices.data(), batch.vertices.size() * sizeof(chrome::renderer::GpuVertex3D));
                    const size_t quadCap = newCap / 4u;
                    std::vector<uint32_t> initI(quadCap * 6u);
                    for (size_t qi = 0; qi < quadCap; ++qi) {
                        const uint32_t bv = static_cast<uint32_t>(qi * 4u);
                        initI[qi * 6u + 0u] = bv + 0u; initI[qi * 6u + 1u] = bv + 1u; initI[qi * 6u + 2u] = bv + 2u;
                        initI[qi * 6u + 3u] = bv + 0u; initI[qi * 6u + 4u] = bv + 2u; initI[qi * 6u + 5u] = bv + 3u;
                    }
                    std::string err;
                    if (vkRenderer.UploadDynamicMesh(initV, initI, envScene.grassMeshHandles[ti], err)) {
                        envScene.grassVertexCaps[ti] = newCap;
                    }
                } else {
                    vkRenderer.UpdateMeshVertices(envScene.grassMeshHandles[ti], batch.vertices);
                }

                if (envScene.grassMeshHandles[ti] != 0) {
                    chrome::renderer::VulkanDrawItem di{};
                    di.mesh_handle = envScene.grassMeshHandles[ti];
                    di.material_binding = gTypes[ti].gpuMaterialBinding;
                    di.cull_mode = chrome::renderer::MaterialCullMode::None;
                    // SRC: Data/Materials/Templates/_Grass.mtt:4,6,24-29 (blended_alphatest, BlendFunc src_alpha/inv_src_alpha,
                    //      AlphaFunc greater 64; no DepthWrite(false) -> DX8 D3DRS_ZWRITEENABLE=TRUE, ChromeEngine2.c:294149,322245)
                    di.unlit = true;
                    di.use_vertex_diffuse_uv1 = true;
                    di.alpha_op = chrome::renderer::AlphaCompareOp::Greater;
                    di.alpha_ref = 64.0f / 255.0f;
                    di.blend_mode = chrome::renderer::BlendMode::AlphaBlend;
                    di.sort_bucket = chrome::renderer::SortBucket::BlendedAlphaTest;
                    di.depth_test = true;
                    di.depth_write = true;
                    di.first_index = 0;
                    di.index_count = static_cast<uint32_t>(batch.indices.size());
                    di.disable_frustum_cull = true; // Grass batches are already frustum & range culled on CPU
                    lastFramePerf_.grassQuads += static_cast<uint32_t>(batch.indices.size() / 6u);
                    frameDrawItems_.push_back(di);
                }
            }
            lastFramePerf_.grassMs +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tGrass0).count();
        }

        // 2. Portal indoor/outdoor visibility & Water plane / underwater camera state (CLevel::Render + CWater)
        // SRC: ChromeEngine2.c:21818-21827 (FUN_1001cb40 checks CLevelView+0x3b renderWater),
        //      21963-22055 (FUN_1001cda0: CLevel::UpdatePortalVisibility sets CLevelView+0x27/+0x58),
        //      58080-58320 (CGroupObject::vtable+0x6c portal graph traversal for outdoor visibility),
        //      Original/ChromeEngine2.dll:0x1001A31C-0x1001A465 (CLevel::Render skips CWater & clears underwater when !bOutdoorVisible),
        //      ChromeEngine2.c:17708-17745 (OnCameraEnvironmentChange priority: 1=indoor > 2=underwater > 0=air),
        //      37690-37758 (FUN_10037390), 38000-38025 (FUN_10037d20),
        //      Original/Data/materials/Templates/_Water.mtt:421-445 (ShaderQuality 1 Tfactor(0.13, 0.27, 0.35, 0.4))
        const auto portalVis = active3DModule->portalSystem.EvaluateCameraVisibility(activeCamera->pos);
        bool viewWantsWater = true;
        chrome::jvm::RuntimeView* activeViewPtr = nullptr;
        for (auto& v : active3DModule->views) {
            if (v.active) {
                viewWantsWater = v.renderWater;
                v.cameraInside = portalVis.cameraInside;
                v.outdoorVisible = portalVis.outdoorVisible;
                activeViewPtr = &v;
                break;
            }
        }
        if (viewWantsWater && active3DModule->waterSystem.IsWaterLoaded() && active3DModule->waterSystem.IsWaterEnabled()) {
            if (portalVis.outdoorVisible) {
                waterEval = active3DModule->waterSystem.EvaluateCamera(activeCamera->pos[1], bridge.GetElapsedTime());
                effectiveRenderCam.pos[1] = waterEval.adjustedCamY;
            } else {
                // Indoor portal sector with no open portal path to outer world: skip CWater & clear underwater state
                // SRC: Original/ChromeEngine2.dll:0x1001A414-0x1001A465
                active3DModule->waterSystem.ClearUnderwaterState();
                waterEval = {};
                waterEval.adjustedCamY = activeCamera->pos[1];
            }
        } else if (!portalVis.outdoorVisible) {
            active3DModule->waterSystem.ClearUnderwaterState();
        }
        if (activeViewPtr) {
            activeViewPtr->cameraUnderwater = waterEval.isUnderwater;
        }
        // SRC: ChromeEngine2.c:17708-17745 (indoor=1 takes priority over underwater=2, else air=0)
        const int32_t newCamEnv = portalVis.cameraInside ? 1 : (waterEval.isUnderwater ? 2 : 0);
        if (active3DModule->lastCameraEnvironment != newCamEnv) {
            active3DModule->lastCameraEnvironment = newCamEnv;
            bridge.InvokeModuleCameraEnvironmentChange(active3DModule->handleId, newCamEnv);
        }

        if (portalVis.outdoorVisible && viewWantsWater &&
            active3DModule->waterSystem.IsWaterLoaded() && active3DModule->waterSystem.IsWaterEnabled()) {
            const auto& ws = active3DModule->waterSystem.State();
            if (envScene.waterMaterialBinding == 0 || envScene.waterLoadedScript != ws.scriptPath) {
                const auto noisePath = chrome::renderer::ResolveChromeTexturePath("ch_t_noiseA.png", dataDir, levelName);
                const uint32_t noiseTex = UploadImageFileToVulkan(envScene, noisePath, true, vkRenderer);
                uint32_t borderTex = 0u;
                if (!ws.borderTexturePath.empty()) {
                    const auto borderPath = chrome::renderer::ResolveChromeTexturePath(ws.borderTexturePath, dataDir, levelName);
                    borderTex = UploadImageFileToVulkan(envScene, borderPath, false, vkRenderer);
                }
                std::string err;
                uint32_t created = 0;
                if (vkRenderer.CreateMaterialBinding(noiseTex, borderTex, 0u, created, err)) {
                    envScene.ownedMaterialBindings.push_back(created);
                    envScene.waterMaterialBinding = created;
                } else {
                    envScene.waterMaterialBinding = vkRenderer.WhiteMaterialBinding();
                }
                envScene.waterLoadedScript = ws.scriptPath;
            }

            // Use CWater world-space bounds [posX, posX + sizeX] x [posZ, posZ + sizeZ] (fallback to [0, terrain.size])
            // SRC: ChromeEngine2.c:37694-37699 (CWater +0x34/+0x3C pos, +0x40/+0x48 size),
            //      ChromeEngine2.dll:0x10038A53-0x10038B85 (outer quads extend from [pos..pos+size] to +-1000000.0f)
            float minX = ws.waterPos[0];
            float minZ = ws.waterPos[2];
            float sizeX = ws.waterSize[0];
            float sizeZ = ws.waterSize[2];
            if ((sizeX <= 1.0f || sizeZ <= 1.0f) &&
                active3DModule->levelMap && active3DModule->levelMap->terrain.present) {
                const auto& t = active3DModule->levelMap->terrain;
                if (sizeX <= 1.0f) sizeX = (t.size[0] > 1.0f) ? t.size[0] : 70000.0f;
                if (sizeZ <= 1.0f) sizeZ = (t.size[2] > 1.0f) ? t.size[2] : 70000.0f;
            }
            const float maxX = minX + sizeX;
            const float maxZ = minZ + sizeZ;
            std::vector<chrome::renderer::GpuVertex3D> waterVerts;
            std::vector<uint32_t> waterIndices;
            active3DModule->waterSystem.BuildWaterSurfaceMesh(minX, maxX, minZ, maxZ,
                                                              bridge.GetElapsedTime(), waterVerts, waterIndices);
            if (!waterVerts.empty() && !waterIndices.empty()) {
                if (envScene.waterMeshHandle == 0 || waterVerts.size() > envScene.waterVertexCap) {
                    if (envScene.waterMeshHandle != 0) {
                        vkRenderer.ReleaseMesh(envScene.waterMeshHandle);
                        envScene.waterMeshHandle = 0;
                    }
                    std::string err;
                    if (vkRenderer.UploadDynamicMesh(waterVerts, waterIndices, envScene.waterMeshHandle, err)) {
                        envScene.waterVertexCap = waterVerts.size();
                    }
                } else {
                    vkRenderer.UpdateMeshVertices(envScene.waterMeshHandle, waterVerts);
                }
                if (envScene.waterMeshHandle != 0) {
                    chrome::renderer::VulkanDrawItem di{};
                    di.mesh_handle = envScene.waterMeshHandle;
                    di.material_binding = envScene.waterMaterialBinding;
                    // SRC: Original/Data/materials/Templates/_Water.mtt:421-445 (ShaderQuality 1: single TMU ch_t_noiseA * Tfactor(0.13, 0.27, 0.35, 0.4), blendfunc src_alpha inv_src_alpha, depthfunc lequal 0)
                    // TODO(RE): Etap 10.5 — implement Water.psh 4-TMU planar reflection & border alpha shader
                    di.use_detail = false;
                    di.unlit = true;
                    di.cull_mode = chrome::renderer::MaterialCullMode::None;
                    di.blend_mode = chrome::renderer::BlendMode::AlphaBlend;
                    di.tint_rgba[0] = 0.13f;
                    di.tint_rgba[1] = 0.27f;
                    di.tint_rgba[2] = 0.35f;
                    di.tint_rgba[3] = 0.40f;
                    di.sort_bucket = chrome::renderer::SortBucket::Translucent;
                    di.depth_test = true;
                    di.depth_write = false;
                    di.disable_frustum_cull = true;
                    di.first_index = 0;
                    di.index_count = static_cast<uint32_t>(waterIndices.size());
                    frameDrawItems_.push_back(di);
                }
            }

            // Fullscreen underwater tint quad (after 3D, before 2D HUD sprites)
            // SRC: ChromeEngine2.c:38665-38790, 38683-38685 (FUN_1003a300: passes +0x15c..+0x168 directly)
            if (waterEval.isUnderwater) {
                chrome::renderer::VulkanHudQuad uwq{};
                uwq.x0 = 0.0f; uwq.y0 = 0.0f;
                uwq.x1 = virtualW; uwq.y1 = virtualH;
                uwq.r = ws.underWaterColor[0];
                uwq.g = ws.underWaterColor[1];
                uwq.b = ws.underWaterColor[2];
                uwq.a = std::clamp(ws.underWaterColor[3], 0.0f, 1.0f);
                uwq.material_binding = vkRenderer.WhiteMaterialBinding();
                frameHudQuads_.insert(frameHudQuads_.begin(), uwq);
            }
        }
    }

    // Collect & submit FX 3D quads, BrokenGlass shards and 2D screen-space quads (LensFlare / Blind) (RE-031 / RE-032)
    // SRC: ChromeEngine2.c:165690-165735 (CFXExplObject::Render), 173517-173680 (CFXManager::FlushQuads),
    //      154370-154470 (CFXBlindManager::Render), 155750-156150 (CFXBrokenGlassManager)
    if (activeCamera && active3DModule && (active3DModule->fxManager || active3DModule->brokenGlassManager.GlassCount() > 0)) {
        frameFxQuads_.clear();
        if (active3DModule->fxManager) {
            // Sync attached FX transforms right before rendering (captures post-CMoviePlayer & OnPostUpdate moves)
            // SRC: ChromeEngine2.c:172319-172395 (FUN_10162210)
            active3DModule->fxManager->SyncAttachedTransforms();

            // Compute horizontal half-FOV from the active camera's actual viewport projection
            // SRC: ChromeEngine2.dll:0x1015CA3D-0x1015CA49 (fpatan(cam+0x208, cam+0x214) = atan(1 / proj[0]))
            chrome::renderer::GpuSceneUniforms fxUbo{};
            BuildSceneUniformsFromCamera(effectiveRenderCam, *active3DModule,
                                         static_cast<uint32_t>(std::max<uint32_t>(1u, swapW)),
                                         static_cast<uint32_t>(std::max<uint32_t>(1u, swapH)),
                                         bridge.GetElapsedTime(), fxUbo);
            const float halfFovXRad = (fxUbo.proj[0] > 1e-4f) ? std::atan(1.0f / fxUbo.proj[0]) : 0.65f;
            active3DModule->fxManager->CollectQuads(
                effectiveRenderCam.pos, effectiveRenderCam.right, effectiveRenderCam.up, effectiveRenderCam.forward,
                fxUbo.view_proj, virtualW, virtualH, frameFxQuads_, halfFovXRad);
        }
        active3DModule->brokenGlassManager.CollectShardQuads(frameFxQuads_);

        RuntimeModuleGpuScene& fxScene = GetOrCreateScene(active3DModule->handleId);
        const std::filesystem::path dataDir = gameDir / "Data";

        auto resolveFxBinding = [&](const std::string& rawTexPath) -> uint32_t {
            if (rawTexPath.empty()) return vkRenderer.WhiteMaterialBinding();
            const std::string key = ToLowerAscii(rawTexPath);
            if (auto it = fxScene.fxTexPathToVkBinding.find(key); it != fxScene.fxTexPathToVkBinding.end()) {
                return it->second;
            }
            std::string texLookupPath = rawTexPath;
            // Resolve .mat material references (e.g. CFXBrokenGlassEffect "glass.mat" -> "ER_T_szybazbita.png")
            // SRC: ChromeEngine2.c:154935 (FUN_1013c1a0 loads "glass.mat"), Data/materials/fx/glass.mat
            if (key.size() > 4u && key.compare(key.size() - 4u, 4u, ".mat") == 0) {
                const auto matPath = chrome::renderer::ResolveChromeMaterialPath(rawTexPath, dataDir);
                if (!matPath.empty()) {
                    chrome::renderer::RuntimeMaterialDesc desc{};
                    std::string matErr;
                    if (chrome::renderer::LoadMaterialFile(matPath, dataDir / "materials", desc, matErr) &&
                        !desc.diffuse_tex.empty()) {
                        texLookupPath = desc.diffuse_tex;
                    }
                }
            }
            std::filesystem::path resolved = bridge.ResolveTexturePath(texLookupPath);
            if (resolved.empty()) {
                resolved = chrome::renderer::ResolveChromeTexturePath(texLookupPath, dataDir, "");
            }
            uint32_t vkTex = UploadImageFileToVulkan(fxScene, resolved, true, vkRenderer);
            uint32_t binding = vkRenderer.WhiteMaterialBinding();
            if (vkTex != 0) {
                std::string err;
                uint32_t created = 0;
                if (vkRenderer.CreateMaterialBinding(vkTex, 0, 0, created, err)) {
                    fxScene.ownedMaterialBindings.push_back(created);
                    binding = created;
                }
            }
            fxScene.fxTexPathToVkBinding[key] = binding;
            return binding;
        };

        // O(1) interned FX texture binding lookup (zero std::string / ToLowerAscii per quad)
        // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.1 & §5.1
        auto resolveFxBindingById = [&](uint32_t texId, const std::string& fallbackPath) -> uint32_t {
            if (texId != 0u && active3DModule->fxManager) {
                if (texId >= fxScene.fxTexIdToVkBinding.size()) {
                    fxScene.fxTexIdToVkBinding.resize(static_cast<size_t>(texId) + 1u, 0xFFFFFFFFu);
                }
                uint32_t& cached = fxScene.fxTexIdToVkBinding[texId];
                if (cached == 0xFFFFFFFFu) {
                    cached = resolveFxBinding(active3DModule->fxManager->GetInternedTexturePath(texId));
                }
                return cached;
            }
            return resolveFxBinding(fallbackPath);
        };

        // E11-03 Pillar 2: Persistent GPU cache for static world-space CFXTraceClipObject decals (25x25 m frustum-culled cells).
        // Zero VB uploads & zero CPU rebuilds on steady frames when StaticTraceRevision() is unchanged.
        // SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920), 190085-190096 (FUN_101800e0), 173517-173680 (FUN_10168ab0),
        //      docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.2
        if (active3DModule->fxManager) {
            const uint64_t curRev = active3DModule->fxManager->StaticTraceRevision();
            if (curRev != fxScene.cachedStaticFxTraceRevision) {
                fxScene.cachedStaticFxTraceRevision = curRev;
                fxScene.cachedStaticFxTraceDrawItems.clear();
                fxScene.cachedStaticFxTraceTriCount = 0u;
                frameStaticFxTris_.clear();
                active3DModule->fxManager->CollectStaticTraceTriangles(frameStaticFxTris_);

                if (!frameStaticFxTris_.empty()) {
                    std::sort(frameStaticFxTris_.begin(), frameStaticFxTris_.end(),
                              [](const chrome::fx::StaticFxTraceTriangle& a,
                                 const chrome::fx::StaticFxTraceTriangle& b) {
                                  if (a.cellX != b.cellX) return a.cellX < b.cellX;
                                  if (a.cellZ != b.cellZ) return a.cellZ < b.cellZ;
                                  if (a.drawPriority != b.drawPriority) return a.drawPriority < b.drawPriority;
                                  if (a.blendMode != b.blendMode) return a.blendMode < b.blendMode;
                                  if (a.flags != b.flags) return a.flags < b.flags;
                                  if (a.fxTexPathId != b.fxTexPathId) return a.fxTexPathId < b.fxTexPathId;
                                  if (a.fxTexPathId == 0u && a.textureFilePath != b.textureFilePath) {
                                      return a.textureFilePath < b.textureFilePath;
                                  }
                                  return a.colorRgba < b.colorRgba;
                              });

                    const size_t triCount = frameStaticFxTris_.size();
                    fxScene.cachedStaticFxTraceTriCount = static_cast<uint32_t>(triCount);
                    frameFxVerts_.clear();
                    frameFxVerts_.reserve(triCount * 3u);

                    int32_t prevCellX = 0;
                    int32_t prevCellZ = 0;
                    uint32_t curTriIdx = 0u;
                    for (const auto& st : frameStaticFxTris_) {
                        float tMin[3] = {st.pos[0][0], st.pos[0][1], st.pos[0][2]};
                        float tMax[3] = {st.pos[0][0], st.pos[0][1], st.pos[0][2]};
                        for (int vi = 0; vi < 3; ++vi) {
                            chrome::renderer::GpuVertex3D v{};
                            v.pos[0] = st.pos[vi][0];
                            v.pos[1] = st.pos[vi][1];
                            v.pos[2] = st.pos[vi][2];
                            v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
                            v.uv0[0] = st.uv[vi][0];
                            v.uv0[1] = st.uv[vi][1];
                            frameFxVerts_.push_back(v);
                            for (int ax = 0; ax < 3; ++ax) {
                                tMin[ax] = std::min(tMin[ax], st.pos[vi][ax]);
                                tMax[ax] = std::max(tMax[ax], st.pos[vi][ax]);
                            }
                        }

                        const uint32_t binding = resolveFxBindingById(st.fxTexPathId, st.textureFilePath);
                        const float fxR = static_cast<float>((st.colorRgba >> 0u) & 0xFFu) / 255.0f;
                        const float fxG = static_cast<float>((st.colorRgba >> 8u) & 0xFFu) / 255.0f;
                        const float fxB = static_cast<float>((st.colorRgba >> 16u) & 0xFFu) / 255.0f;
                        const float fxA = std::max(0.004f, static_cast<float>((st.colorRgba >> 24u) & 0xFFu) / 255.0f);
                        chrome::renderer::BlendMode bm = chrome::renderer::BlendMode::AlphaBlend;
                        if (st.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Add)) {
                            bm = chrome::renderer::BlendMode::Additive;
                        } else if (st.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Mul)) {
                            bm = chrome::renderer::BlendMode::Multiply;
                        }
                        const bool depthTest = ((st.flags & chrome::fx::kFxQuadFlagDepthTestDisable) == 0u);
                        chrome::renderer::FogMode fogMode = chrome::renderer::FogMode::Normal;
                        if ((st.flags & chrome::fx::kFxQuadFlagNoFog) != 0u) {
                            fogMode = chrome::renderer::FogMode::NoFog;
                        } else if (bm == chrome::renderer::BlendMode::Additive) {
                            fogMode = chrome::renderer::FogMode::BlackFog;
                        }

                        auto& items = fxScene.cachedStaticFxTraceDrawItems;
                        if (!items.empty() &&
                            st.cellX == prevCellX && st.cellZ == prevCellZ &&
                            items.back().material_binding == binding &&
                            items.back().blend_mode == bm &&
                            items.back().depth_test == depthTest &&
                            items.back().fog_mode == fogMode &&
                            std::fabs(items.back().tint_rgba[0] - fxR) < 0.02f &&
                            std::fabs(items.back().tint_rgba[1] - fxG) < 0.02f &&
                            std::fabs(items.back().tint_rgba[2] - fxB) < 0.02f &&
                            std::fabs(items.back().tint_rgba[3] - fxA) < 0.02f) {
                            items.back().index_count += 3u;
                            for (int ax = 0; ax < 3; ++ax) {
                                items.back().custom_aabb_min[ax] = std::min(items.back().custom_aabb_min[ax], tMin[ax]);
                                items.back().custom_aabb_max[ax] = std::max(items.back().custom_aabb_max[ax], tMax[ax]);
                            }
                        } else {
                            chrome::renderer::VulkanDrawItem di{};
                            di.material_binding = binding;
                            di.unlit = true;
                            di.cull_mode = chrome::renderer::MaterialCullMode::None;
                            di.blend_mode = bm;
                            di.fog_mode = fogMode;
                            di.sort_bucket = chrome::renderer::SortBucket::Translucent;
                            di.depth_test = depthTest;
                            di.depth_write = false;
                            di.tint_rgba[0] = fxR;
                            di.tint_rgba[1] = fxG;
                            di.tint_rgba[2] = fxB;
                            di.tint_rgba[3] = fxA;
                            di.has_custom_bounds = true;
                            di.disable_frustum_cull = false; // 25x25 m cell frustum culling (FUN_101800e0:190092)
                            for (int ax = 0; ax < 3; ++ax) {
                                di.custom_aabb_min[ax] = tMin[ax];
                                di.custom_aabb_max[ax] = tMax[ax];
                            }
                            di.first_index = curTriIdx * 3u;
                            di.index_count = 3u;
                            items.push_back(di);
                            prevCellX = st.cellX;
                            prevCellZ = st.cellZ;
                        }
                        ++curTriIdx;
                    }

                    if (fxScene.staticFxTraceMeshHandle == 0u || triCount > fxScene.staticFxTraceTriCapacity) {
                        if (fxScene.staticFxTraceMeshHandle != 0u) {
                            vkRenderer.ReleaseMesh(fxScene.staticFxTraceMeshHandle);
                            fxScene.staticFxTraceMeshHandle = 0u;
                        }
                        const size_t newCap = std::max<size_t>(512u, triCount * 2u);
                        std::vector<chrome::renderer::GpuVertex3D> initVerts(newCap * 3u);
                        std::vector<uint32_t> initIndices(newCap * 3u);
                        for (size_t idx = 0u; idx < newCap * 3u; ++idx) {
                            initIndices[idx] = static_cast<uint32_t>(idx);
                        }
                        std::memcpy(initVerts.data(), frameFxVerts_.data(),
                                    frameFxVerts_.size() * sizeof(chrome::renderer::GpuVertex3D));
                        std::string uploadErr;
                        if (vkRenderer.UploadDynamicMesh(initVerts, initIndices, fxScene.staticFxTraceMeshHandle, uploadErr)) {
                            fxScene.staticFxTraceTriCapacity = newCap;
                        }
                    } else {
                        // All static FX draw items carry explicit per-cell custom_aabb_min/max (computeAabb = false)
                        // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.1
                        const bool updated = vkRenderer.UpdateMeshVertices(fxScene.staticFxTraceMeshHandle, frameFxVerts_, false);
                        CHROME_VERIFY(updated, "Failed to update cached static FX trace vertex buffer");
                    }

                    if (fxScene.staticFxTraceMeshHandle != 0u) {
                        for (auto& di : fxScene.cachedStaticFxTraceDrawItems) {
                            di.mesh_handle = fxScene.staticFxTraceMeshHandle;
                        }
                    } else {
                        fxScene.cachedStaticFxTraceDrawItems.clear();
                    }
                }
            }

            if (!fxScene.cachedStaticFxTraceDrawItems.empty()) {
                lastFramePerf_.fxStaticTris += fxScene.cachedStaticFxTraceTriCount;
                frameDrawItems_.insert(frameDrawItems_.end(),
                                       fxScene.cachedStaticFxTraceDrawItems.begin(),
                                       fxScene.cachedStaticFxTraceDrawItems.end());
            }
        }

        if (!frameFxQuads_.empty()) {
            auto& fxVerts = frameFxVerts_;
            auto& fxDrawItems = frameFxDrawItems_;
            fxVerts.clear();
            fxDrawItems.clear();
            size_t quad3DCount = 0;
            for (const auto& q : frameFxQuads_) {
                if ((q.flags & chrome::fx::kFxQuadFlagScreenSpace2D) != 0u) {
                    chrome::renderer::VulkanHudQuad hq{};
                    hq.x0 = q.pos[0][0];
                    hq.y0 = q.pos[0][1];
                    hq.x1 = q.pos[2][0];
                    hq.y1 = q.pos[2][1];
                    hq.u0 = q.uv[0][0];
                    hq.v0 = q.uv[0][1];
                    hq.u1 = q.uv[2][0];
                    hq.v1 = q.uv[2][1];
                    hq.r = static_cast<float>((q.colorRgba >> 0u) & 0xFFu) / 255.0f;
                    hq.g = static_cast<float>((q.colorRgba >> 8u) & 0xFFu) / 255.0f;
                    hq.b = static_cast<float>((q.colorRgba >> 16u) & 0xFFu) / 255.0f;
                    hq.a = static_cast<float>((q.colorRgba >> 24u) & 0xFFu) / 255.0f;
                    hq.material_binding = resolveFxBindingById(q.fxTexPathId, q.textureFilePath);
                    hq.additive_blend = (q.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Add));
                    hq.multiply_blend = (q.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Mul));
                    frameHudQuads_.push_back(hq);
                } else {
                    ++quad3DCount;
                }
            }

            if (quad3DCount > 0) {
                lastFramePerf_.fxQuads3D += static_cast<uint32_t>(quad3DCount);
                fxVerts.reserve(quad3DCount * 4u);
                uint32_t curQuadIdx = 0;
                for (const auto& q : frameFxQuads_) {
                    if ((q.flags & chrome::fx::kFxQuadFlagScreenSpace2D) != 0u) continue;
                    for (int vi = 0; vi < 4; ++vi) {
                        chrome::renderer::GpuVertex3D v{};
                        v.pos[0] = q.pos[vi][0];
                        v.pos[1] = q.pos[vi][1];
                        v.pos[2] = q.pos[vi][2];
                        v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
                        v.uv0[0] = q.uv[vi][0];
                        v.uv0[1] = q.uv[vi][1];
                        fxVerts.push_back(v);
                    }
                    const uint32_t binding = resolveFxBindingById(q.fxTexPathId, q.textureFilePath);
                    // RE-039A #1 & #7: Full RGB+A tint from q.colorRgba & BlackFog on additive FX
                    // SRC: ChromeEngine2.c:173517-173680 (CFXManager::FlushQuads), 322178 (BlackFog on additive)
                    const float fxR = static_cast<float>((q.colorRgba >> 0u) & 0xFFu) / 255.0f;
                    const float fxG = static_cast<float>((q.colorRgba >> 8u) & 0xFFu) / 255.0f;
                    const float fxB = static_cast<float>((q.colorRgba >> 16u) & 0xFFu) / 255.0f;
                    const float fxA = std::max(0.004f, static_cast<float>((q.colorRgba >> 24u) & 0xFFu) / 255.0f);
                    chrome::renderer::BlendMode bm = chrome::renderer::BlendMode::AlphaBlend;
                    if (q.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Add)) {
                        bm = chrome::renderer::BlendMode::Additive;
                    } else if (q.blendMode == static_cast<uint8_t>(chrome::fx::FxBlendMode::Mul)) {
                        bm = chrome::renderer::BlendMode::Multiply;
                    }
                    const bool depthTest = ((q.flags & chrome::fx::kFxQuadFlagDepthTestDisable) == 0u);
                    const bool alwaysOnTop = ((q.flags & chrome::fx::kFxQuadFlagAlwaysOnTop) != 0u);
                    chrome::renderer::FogMode fogMode = chrome::renderer::FogMode::Normal;
                    if ((q.flags & chrome::fx::kFxQuadFlagNoFog) != 0u) {
                        fogMode = chrome::renderer::FogMode::NoFog;
                    } else if (bm == chrome::renderer::BlendMode::Additive ||
                               bm == chrome::renderer::BlendMode::AdditiveOneOne ||
                               bm == chrome::renderer::BlendMode::AdditiveSrcColor) {
                        fogMode = chrome::renderer::FogMode::BlackFog;
                    }

                    // Quad world-space AABB for accurate back-to-front Translucent sorting (RE-039A #3)
                    float qMin[3] = {q.pos[0][0], q.pos[0][1], q.pos[0][2]};
                    float qMax[3] = {q.pos[0][0], q.pos[0][1], q.pos[0][2]};
                    for (int vi = 1; vi < 4; ++vi) {
                        for (int ax = 0; ax < 3; ++ax) {
                            qMin[ax] = std::min(qMin[ax], q.pos[vi][ax]);
                            qMax[ax] = std::max(qMax[ax], q.pos[vi][ax]);
                        }
                    }

                    if (!fxDrawItems.empty() &&
                        fxDrawItems.back().material_binding == binding &&
                        fxDrawItems.back().blend_mode == bm &&
                        fxDrawItems.back().depth_test == depthTest &&
                        fxDrawItems.back().always_on_top == alwaysOnTop &&
                        fxDrawItems.back().fog_mode == fogMode &&
                        std::fabs(fxDrawItems.back().tint_rgba[0] - fxR) < 0.02f &&
                        std::fabs(fxDrawItems.back().tint_rgba[1] - fxG) < 0.02f &&
                        std::fabs(fxDrawItems.back().tint_rgba[2] - fxB) < 0.02f &&
                        std::fabs(fxDrawItems.back().tint_rgba[3] - fxA) < 0.02f) {
                        fxDrawItems.back().index_count += 6u;
                        for (int ax = 0; ax < 3; ++ax) {
                            fxDrawItems.back().custom_aabb_min[ax] = std::min(fxDrawItems.back().custom_aabb_min[ax], qMin[ax]);
                            fxDrawItems.back().custom_aabb_max[ax] = std::max(fxDrawItems.back().custom_aabb_max[ax], qMax[ax]);
                        }
                    } else {
                        chrome::renderer::VulkanDrawItem di{};
                        di.material_binding = binding;
                        di.unlit = true;
                        di.always_on_top = alwaysOnTop;
                        di.cull_mode = chrome::renderer::MaterialCullMode::None;
                        di.blend_mode = bm;
                        di.fog_mode = fogMode;
                        di.sort_bucket = chrome::renderer::SortBucket::Translucent;
                        di.depth_test = depthTest;
                        di.depth_write = false;
                        di.tint_rgba[0] = fxR;
                        di.tint_rgba[1] = fxG;
                        di.tint_rgba[2] = fxB;
                        di.tint_rgba[3] = fxA;
                        di.has_custom_bounds = true;
                        for (int ax = 0; ax < 3; ++ax) {
                            di.custom_aabb_min[ax] = qMin[ax];
                            di.custom_aabb_max[ax] = qMax[ax];
                        }
                        di.first_index = curQuadIdx * 6u;
                        di.index_count = 6u;
                        fxDrawItems.push_back(di);
                    }
                    ++curQuadIdx;
                }

                if (fxScene.fxQuadMeshHandle == 0 || quad3DCount > fxScene.fxQuadCapacity) {
                    if (fxScene.fxQuadMeshHandle != 0) {
                        vkRenderer.ReleaseMesh(fxScene.fxQuadMeshHandle);
                        fxScene.fxQuadMeshHandle = 0;
                    }
                    const size_t newCap = std::max<size_t>(1000u, quad3DCount * 2u);
                    std::vector<chrome::renderer::GpuVertex3D> initVerts(newCap * 4u);
                    std::vector<uint32_t> initIndices(newCap * 6u);
                    for (size_t qi = 0; qi < newCap; ++qi) {
                        const uint32_t baseV = static_cast<uint32_t>(qi * 4u);
                        initIndices[qi * 6u + 0u] = baseV + 0u;
                        initIndices[qi * 6u + 1u] = baseV + 1u;
                        initIndices[qi * 6u + 2u] = baseV + 2u;
                        initIndices[qi * 6u + 3u] = baseV + 0u;
                        initIndices[qi * 6u + 4u] = baseV + 2u;
                        initIndices[qi * 6u + 5u] = baseV + 3u;
                    }
                    std::memcpy(initVerts.data(), fxVerts.data(), fxVerts.size() * sizeof(chrome::renderer::GpuVertex3D));
                    std::string uploadErr;
                    if (vkRenderer.UploadDynamicMesh(initVerts, initIndices, fxScene.fxQuadMeshHandle, uploadErr)) {
                        fxScene.fxQuadCapacity = newCap;
                    }
                } else {
                    // All dynamic FX draw items carry explicit custom_aabb_min/max (computeAabb = false)
                    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.1
                    const bool updated = vkRenderer.UpdateMeshVertices(fxScene.fxQuadMeshHandle, fxVerts, false);
                    CHROME_VERIFY(updated, "Failed to update dynamic FX quad vertex buffer");
                }

                if (fxScene.fxQuadMeshHandle != 0) {
                    for (auto& di : fxDrawItems) {
                        di.mesh_handle = fxScene.fxQuadMeshHandle;
                        di.disable_frustum_cull = true; // FX quads use partial dynamic VB ranges
                        frameDrawItems_.push_back(di);
                    }
                }
            }
        }
    }

    lastFrameDrawItemCount_ = frameDrawItems_.size();
    lastFrameHudQuadCount_ = frameHudQuads_.size() + framePostOverlayHudQuads_.size();

    // Record lightweight read-only debug snapshot for F12 screenshot sidecar (zero heap allocs)
    // SRC: ChromeEngine2.c:238800-239050 (CGame::Render)
    RuntimeFrameDebugSnapshot snap{};
    snap.virtualWidth = virtualW;
    snap.virtualHeight = virtualH;
    snap.totalDrawItems = frameDrawItems_.size();
    snap.hudQuadCount = lastFrameHudQuadCount_;
    for (const auto& item : frameDrawItems_) {
        if (item.is_sky) {
            ++snap.skyDrawItems;
        } else if (item.always_on_top) {
            ++snap.alwaysOnTopDrawItems;
        } else if (item.sort_bucket == chrome::renderer::SortBucket::Translucent) {
            ++snap.translucentDrawItems;
        } else if (item.alpha_op != chrome::renderer::AlphaCompareOp::None) {
            ++snap.alphaTestDrawItems;
        } else {
            ++snap.opaqueDrawItems;
        }
    }
    if (activeCamera && active3DModule) {
        snap.has3D = !frameDrawItems_.empty();
        snap.active3DModuleHandle = active3DModule->handleId;
        snap.activeCameraHandle = activeCamera->handleId;
        snap.cameraSource = activeCameraSource;
        std::memcpy(snap.camPos, activeCamera->pos, sizeof(snap.camPos));
        std::memcpy(snap.camRight, activeCamera->right, sizeof(snap.camRight));
        std::memcpy(snap.camUp, activeCamera->up, sizeof(snap.camUp));
        std::memcpy(snap.camForward, activeCamera->forward, sizeof(snap.camForward));
        snap.fovDeg = activeCamera->fovDeg;
        snap.clipNear = activeCamera->clipNear;
        snap.clipFar = activeCamera->clipFar;
    }
    lastFrameDebug_ = snap;

    if (activeCamera && active3DModule && !frameDrawItems_.empty()) {
        chrome::renderer::GpuSceneUniforms ubo{};
        BuildSceneUniformsFromCamera(effectiveRenderCam, *active3DModule,
                                     vkRenderer.SwapchainWidth(), vkRenderer.SwapchainHeight(),
                                     bridge.GetElapsedTime(), ubo);

        // RE-032: Apply underwater FOV wave & fog override (CWater)
        // SRC: ChromeEngine2.c:38610-38625 (FOV wave), 37750-37758 (underwater fog)
        if (waterEval.isUnderwater) {
            const auto& ws = active3DModule->waterSystem.State();
            ubo.proj[0] *= (1.0f + waterEval.fovWaveScaleX);
            ubo.proj[5] *= (1.0f + waterEval.fovWaveScaleY);
            // Recompute view_proj = proj * view
            for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                    ubo.view_proj[col * 4 + row] =
                        ubo.proj[0 * 4 + row] * ubo.view[col * 4 + 0] +
                        ubo.proj[1 * 4 + row] * ubo.view[col * 4 + 1] +
                        ubo.proj[2 * 4 + row] * ubo.view[col * 4 + 2] +
                        ubo.proj[3 * 4 + row] * ubo.view[col * 4 + 3];
                }
            }
            if (ws.underWaterFogEnabled) {
                // SRC: ChromeEngine2.c:38588-38645 (FUN_1003a300: enable underwater fog mode & mask skybox)
                ubo.fog_color[0] = ws.underWaterFogColor[0];
                ubo.fog_color[1] = ws.underWaterFogColor[1];
                ubo.fog_color[2] = ws.underWaterFogColor[2];
                ubo.fog_color[3] = 1.0f;
                ubo.fog_params[0] = ws.underWaterFogNear;
                ubo.fog_params[1] = ws.underWaterFogFar;
                ubo.fog_params[2] = 1.0f;
                // Mask skybox with underwater fog while submerged so clear sky never bleeds through water
                for (auto& item : frameDrawItems_) {
                    if (item.is_sky) {
                        item.fog_mode = chrome::renderer::FogMode::Normal;
                    }
                }
            }
        }

        // RE-032: Collect & pack dynamic lights (CLightManager + CLightObject + CFXLightObject)
        // SRC: ChromeEngine2.c:39145-39390, 59291-59310 (LightObjectType2LightType), 172045-172220
        active3DModule->lightManager.ClearFrameLights();
        for (uint32_t objH : active3DModule->controlObjectIds) {
            const auto* lo = bridge.FindLightObject(objH);
            if (!lo || lo->deletedInEngine || !lo->activeOnModule || !lo->dynLightEnabled) continue;
            chrome::env::RuntimeDynamicLight dl{};
            dl.id = 0;
            dl.type = chrome::env::LightObjectTypeToLightType(lo->lightType);
            dl.position[0] = lo->worldPos[0];
            dl.position[1] = lo->worldPos[1];
            dl.position[2] = lo->worldPos[2];
            dl.direction[0] = -lo->basisForward[0];
            dl.direction[1] = -lo->basisForward[1];
            dl.direction[2] = -lo->basisForward[2];
            dl.color[0] = lo->color[0];
            dl.color[1] = lo->color[1];
            dl.color[2] = lo->color[2];
            // SRC: JavaChromeEngine/LightObject.java:7 (range derived from object scale),
            //      ChromeEngine2.c:284651-284654 (minDist/maxDist normalized in local light space)
            const float maxScale = std::max({std::fabs(lo->scale[0]), std::fabs(lo->scale[1]), std::fabs(lo->scale[2])});
            dl.range = (maxScale > 1e-4f) ? (lo->maxDistance * maxScale) : lo->maxDistance;
            dl.minDistance = (maxScale > 1e-4f) ? (lo->minDistance * maxScale) : lo->minDistance;
            dl.maxDistance = lo->maxDistance;
            dl.attenuationAtMax = lo->attenuationAtMax;
            dl.enabled = true;
            active3DModule->lightManager.AddFrameLight(dl);
        }
        if (active3DModule->fxManager) {
            std::vector<chrome::fx::FxEvaluatedLight> fxLights;
            active3DModule->fxManager->CollectActiveLights(fxLights);
            for (const auto& fl : fxLights) {
                chrome::env::RuntimeDynamicLight dl{};
                dl.type = chrome::env::RuntimeLightType::Omni;
                dl.position[0] = fl.position[0];
                dl.position[1] = fl.position[1];
                dl.position[2] = fl.position[2];
                dl.color[0] = fl.color[0];
                dl.color[1] = fl.color[1];
                dl.color[2] = fl.color[2];
                dl.range = fl.range;
                dl.enabled = true;
                active3DModule->lightManager.AddFrameLight(dl);
            }
        }
        const size_t packedLights = active3DModule->lightManager.PackGpuLights(
            effectiveRenderCam.pos,
            ubo.dyn_light_pos_range,
            ubo.dyn_light_color_type,
            ubo.dyn_light_dir_min,
            chrome::env::kMaxGpuDynamicLights,
            ubo.dyn_light_extra);
        ubo.dyn_light_meta[0] = static_cast<float>(packedLights);
        // SRC: ChromeEngine2.c:39574-39582 (FUN_1003b580: DefaultLight disabled when color <= 0, e.g. Chrome3DSceneModule.java:41)
        const auto& defLight = active3DModule->lightManager.DefaultLight();
        const bool defaultLightOff = defLight.enabled &&
                                     defLight.color[0] <= 1e-4f &&
                                     defLight.color[1] <= 1e-4f &&
                                     defLight.color[2] <= 1e-4f;
        ubo.dyn_light_meta[1] = defaultLightOff ? 1.0f : 0.0f;

        const auto tVk0 = std::chrono::steady_clock::now();
        // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0), JavaChromeEngine/Module.java:305 (SetMeshCullSize),
        //      ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp)
        vkRenderer.SetMeshCullSize(active3DModule->meshCullSize);
        vkRenderer.SetGammaExponent(chrome::script::ComputeChromeGammaExponent(bridge.videoGamma_));
        const bool ok = vkRenderer.RenderAndPresentFrame(ubo, frameDrawItems_, frameHudQuads_, virtualW, virtualH,
                                                         framePreHudOverlayViews_, frameOverlayViews_,
                                                         framePostOverlayHudQuads_, outError);
        lastFramePerf_.vkCallMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tVk0).count();
        return ok;
    }

    const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const auto tVk0 = std::chrono::steady_clock::now();
    // SRC: ChromeEngine2.c:238867-238975 (FUN_101cf1c0: preserve pass 0/1 sub-viewports + 2D sprites even without fullscreen 3D)
    vkRenderer.SetGammaExponent(chrome::script::ComputeChromeGammaExponent(bridge.videoGamma_));
    const bool ok = vkRenderer.Render2DFrame(clearBlack, frameHudQuads_, virtualW, virtualH,
                                             framePreHudOverlayViews_, frameOverlayViews_,
                                             framePostOverlayHudQuads_, outError);
    lastFramePerf_.vkCallMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tVk0).count();
    return ok;
}

} // namespace chrome::engine
