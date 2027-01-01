#pragma once

#include "renderer/material_loader.h"
#include "renderer/vulkan_loader.h"
#include "renderer/vulkan_types.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct SDL_Window;

namespace chrome::renderer {

struct VulkanDrawItem {
    uint32_t mesh_handle = 0;
    uint32_t material_binding = 0;
    float model[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    bool use_lightmap = false;
    // 6-bit DX8 light-type acceptance mask ((mat+0x154) >> 16): bit i = ELightType i (0..5)
    // SRC: ChromeEngine2.c:293306-293409, 294309, 39199-39201 (FUN_1003af90)
    uint8_t light_type_mask = 0x3Fu;
    bool use_detail = false;
    bool detail_additive = false;           // TMU1 ColorOp("add", ...) (D3DTOP_ADD, _Tex3_Rotate_NoLightmaps.mtt:37)
    // SRC: ChromeEngine2.c:295499-295545 (ColorOp D3DTOP_MODULATE/ADD/MODULATE2X), 294845 (s_PixelShader)
    DetailColorOp detail_op = DetailColorOp::Multiply;
    bool detail_mul_with_si = false;        // Tex2_Lightmap_AlphaEnv&SI.psh:11 / AlphaSI.psh:9 (mul r0, t0, t1)
    // True when Stream() binds TMU0 to SS_TEXCOORD1 instead of SS_TEXCOORD0 (_Tex3_Rotate_NoLightmaps.mtt:13,189)
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0)
    bool tmu0_uses_uv1 = false;
    // True when Stream() binds the detail TMU stage to SS_TEXCOORD0 instead of SS_TEXCOORD1
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    //      Data/Materials/Templates/_Pulsowanie.mtt:13, Data/materials/Templates/_Tex2_Scroll_NoLightmaps.mtt:11-12
    bool detail_uses_uv0 = false;
    // True for additive passes synthesized from a 3rd+ ColorOp("add") TMU in a single DX8 pass
    // SRC: Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:40-52,185-221
    bool disable_hdr_additive_boost = false;
    // Animated diffuse TMU bindings (up to 8 frames from Image() + AnimFPS())
    // SRC: ChromeEngine2.c:296018-296065 (s_Image), 296247-296265 (s_AnimFPS), 321139-321155 (FUN_10242f80)
    uint8_t anim_frame_count = 0;
    float anim_fps = 0.0f;
    uint32_t anim_material_bindings[kMaxMaterialAnimFrames] = {};
    bool is_terrain = false;
    bool is_sky = false;
    bool unlit = false;                     // FX 3D quads: full texture brightness without sun/lightmap (RE-031)
    bool follow_camera_translation = false; // Skybox CSky: translate to camera_pos, no rotation
    // Whole-skybox bounding radius in mesh local space for CSky::SetData uniform scaling (1000000.0f / R)
    // SRC: ChromeEngine2.dll:0x10035416-0x10035498 (CSky::SetData), ChromeEngine2.c:285050-285075 (FUN_10217240)
    float sky_bound_radius = 0.0f;
    bool always_on_top = false;             // FPP viewmodel (EFlags._ALWAYS_ON_TOP): clears depth before draw
    MaterialCullMode cull_mode = MaterialCullMode::CW;
    AlphaCompareOp alpha_op = AlphaCompareOp::None;
    float alpha_ref = 0.0f;
    // Per-draw RGBA tint (D3DRS_TEXTUREFACTOR / CMeshObject::meshColor[4] / FX q.colorRgba) & UV transform
    // SRC: ChromeEngine2.c:322330-322455 (FUN_10244ff0 SetColorGen), 294479 (BlendFuncFade), 295429 (TexMod), 294228 (EmissiveColor)
    float tint_rgba[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float uv_transform[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    bool has_tex_mod = false;
    bool tex_mod_on_detail = false;         // True when tex_mod targets TMU>=2 detail_tex (_Pulsowanie.mtt:32-33)
    RuntimeTexModDesc tex_mod{};
    // Independent detail-TMU TexMod when both TMU0 and detail TMU specify TexMod (_PowierzchniaPozioma.mtt:19,29)
    // SRC: ChromeEngine2.c:322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29
    bool has_detail_tex_mod = false;
    RuntimeTexModDesc detail_tex_mod{};
    // Dynamic RGB ColorGen("tfactor", ...) waveform evaluated at camera_pos[3] (timeSec)
    // SRC: ChromeEngine2.c:294264-294303 (ColorGen), 322405-322460 (FUN_102452f0)
    RuntimeTexModAxis tfactor_colorgen_rgb{};
    float emissive_strength = 0.0f;         // max(EmissiveColor.rgb) in [0..1]
    // SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
    float specular_strength = 0.0f;         // max(SpecularColor.rgb) in [0..1] when Lighting() is enabled
    float specular_power = 40.0f;           // SpecularPow exponent (default 40.0f, @SpecularMask.mtt:35)
    bool has_specular_mask = false;         // SpecularMask.psh: albedo.a modulates specular intensity
    bool has_blend_func_fade = false;
    BlendMode blend_func_fade = BlendMode::AlphaBlend;
    float env_reflect_strength = 0.0f;      // >0 => TMU1 reflection envmap blend factor (REF_STRENGTH, @Glass1_CUBEENV.mtt)
    bool tmu0_env_texgen = false;           // TMU0 TexGen("reflection"|"envmap") -> sample albedo with reflection UVs (Szyba A.mat)
    // TexGen("planar") (FUN_10243340 case 1): world-space (X, Z) planar projection before TexMod
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1), _PowierzchniaPozioma.mtt:18-29
    bool tmu0_planar_texgen = false;
    bool detail_planar_texgen = false;
    BlendMode blend_mode = BlendMode::Opaque;
    FogMode fog_mode = FogMode::Normal;
    SortBucket sort_bucket = SortBucket::Opaque;
    bool depth_test = true;
    bool depth_write = true;
    // SRC: ChromeEngine2.c:294312 (DepthBias), 322253 (FUN_10244b60 D3DRS_ZBIAS 0x2f)
    int32_t depth_bias = 0;
    // Multi-pass index (0..3) from RD3DSurface::DrawMultiPass (mat+0x10c[0..3])
    // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0)
    uint8_t pass_index = 0;
    uint32_t first_index = 0;
    uint32_t index_count = 0; // 0 => full mesh index count
    int32_t vertex_offset = 0; // E11-03: Passed as vertexOffset to vkCmdDrawIndexed (terrain GeoMipMap sector base_vertex)
    // E11-03: Optional per-CSM-cascade index range (e.g. GeoMipMap terrain sectors; 0 => use first_index/index_count)
    // SRC: ChromeEngine2.c:35261-35470 (FUN_10031db0), 21104-21107 (DAT_104187d0 minLod), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.3
    uint32_t shadow_cascade_first_index[4] = {0u, 0u, 0u, 0u};
    uint32_t shadow_cascade_index_count[4] = {0u, 0u, 0u, 0u};
    // QA-052: Frustum & distance culling metadata
    // SRC: ChromeEngine2.c:272599-272645 (FUN_10203020/FUN_102030f0), 20209-20246 (FUN_1001a8e0), 46314 (FUN_10046250)
    bool has_custom_bounds = false;
    float custom_aabb_min[3] = {0.0f, 0.0f, 0.0f};
    float custom_aabb_max[3] = {0.0f, 0.0f, 0.0f};
    float max_render_distance = 0.0f; // >0 => distance clip (e.g. CTrees visFar)
    bool is_tree = false;
    // SRC: Data/Materials/Templates/_Grass.mtt:23-24 (ColorOp/AlphaOp mul texture*diffuse; uv1.x=brightness, uv1.y=fade)
    bool use_vertex_diffuse_uv1 = false;
    bool allow_dist_cull = false;
    bool disable_frustum_cull = false;
    // SRC: ChromeEngine2.c:20209-20246 (FUN_1001a8e0 r_dist_cull tests whole CMeshObject AABB via FUN_10058e50)
    float cull_object_max_extent = 0.0f; // >0 => use whole-object max AABB extent instead of per-submesh extent
};

// 6 world-space frustum planes (nx, ny, nz, d) with outward-pointing normals (s > r => outside/culled).
// SRC: ChromeEngine2.c:285334 (FUN_10217a30), 272599-272645 (FUN_10203020 / FUN_102030f0)
struct FrustumPlanes {
    float planes[6][4] = {};
    bool valid = false;
};

FrustumPlanes ExtractFrustumPlanesFromViewProj(const float viewProj[16]);
bool TestWorldAabbInFrustum(const FrustumPlanes& frustum,
                            const float center[3],
                            const float halfExtents[3]);
bool ShouldDistanceCullAabb(const float camPos[3],
                            float proj00,
                            float meshCullSizePx,
                            const float center[3],
                            const float halfExtents[3],
                            float overrideMaxExtent = 0.0f);

// Secondary 3D overlay view rendered after 2D HUD sprites into a sub-viewport
// (e.g. TalkingHeadModule with Module.SetRenderAfterSprites(true))
// SRC: ChromeEngine2.c:238870-238975 (FUN_101cf1c0: CModule+0xd90 renderAfterSprites),
//      JavaChromeGame/HUD/TalkingHeads/TalkingHeadModule.java:91-126
struct VulkanOverlay3DView {
    GpuSceneUniforms uniforms{};
    std::vector<VulkanDrawItem> drawItems;
    float vpX = 0.0f; // sub-viewport top-left X in swapchain pixels
    float vpY = 0.0f; // sub-viewport top-left Y in swapchain pixels
    float vpW = 0.0f; // sub-viewport width in swapchain pixels
    float vpH = 0.0f; // sub-viewport height in swapchain pixels
    bool transparentBackground = true; // !CLevelView::clearColor (+0x78 == 0, FUN_1001f350)
};

struct VulkanDeviceInfo {
    std::string device_name;
    uint32_t api_version = 0;
    VkPhysicalDeviceType device_type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
};

// Lightweight per-frame Vulkan profiling counters (read-only diagnostic telemetry).
// SRC: ChromeEngine2.c:238664-239050 (CGame::Render)
struct VulkanFramePerfStats {
    double acquireMs = 0.0;
    double recordMs = 0.0;
    double submitMs = 0.0;
    double waitFenceMs = 0.0;
    uint32_t drawCalls3D = 0;
    uint64_t triangles3D = 0;
    uint32_t pipelineSwitches3D = 0;
    uint32_t hudDrawCalls = 0;
    uint32_t vbUpdates = 0;
    uint64_t vbUpdateBytes = 0;
    uint32_t meshUploads = 0;
    uint32_t texUploads = 0;
    uint32_t waitIdleCalls = 0;
    // Etap 11.2: Shadow pipeline & local shadow cache telemetry
    // SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/10238280 CShadowMapMgr), docs/re/E11-02-shadow-pipeline-optimization.md §3.4
    uint32_t shadowDrawsOpaque = 0;
    uint32_t shadowDrawsAlphaTest = 0;
    uint64_t shadowTris = 0;
    uint32_t shadowCulledSmall = 0;
    uint32_t localShadowCacheHits = 0;
    uint32_t localShadowCacheMisses = 0;
};

// Global lighting style selectable via --lighting=static|dynamic or F11 hotkey.
enum class LightingMode : uint8_t {
    Static  = 0, // Original Chrome (2003) pre-baked lightmaps & terrain shadow map
    Dynamic = 1, // Experimental real-time directional sun shadow map + de-lighting
};

class RuntimeVulkanRenderer {
public:
    RuntimeVulkanRenderer() = default;
    ~RuntimeVulkanRenderer();

    RuntimeVulkanRenderer(const RuntimeVulkanRenderer&) = delete;
    RuntimeVulkanRenderer& operator=(const RuntimeVulkanRenderer&) = delete;

    bool InitializeHeadless(uint32_t width, uint32_t height, std::string& outError);
    bool InitializeWithSdlWindow(SDL_Window* window, uint32_t width, uint32_t height, std::string& outError);
    void Shutdown();

    bool IsInitialized() const { return device_ != nullptr; }
    uint32_t Width() const { return width_; }
    uint32_t Height() const { return height_; }
    uint32_t SwapchainWidth() const { return swapchainExtent_.width; }
    uint32_t SwapchainHeight() const { return swapchainExtent_.height; }
    uint64_t FramesPresented() const { return framesPresented_; }
    const VulkanDeviceInfo& DeviceInfo() const { return deviceInfo_; }

    // Texture handle 0 is always the built-in 1x1 white texture.
    uint32_t WhiteTextureHandle() const { return 0; }
    // Built-in material binding referencing the 1x1 white texture (for solid-color 2D quads).
    uint32_t WhiteMaterialBinding() const { return whiteMaterialBinding_; }

    // Recreates swapchain and offscreen MRT targets after window resize or fullscreen toggle.
    bool Resize(uint32_t width, uint32_t height, std::string& outError);

    bool UploadTextureRgba8(uint32_t width,
                            uint32_t height,
                            const uint8_t* rgbaPixels,
                            bool repeatWrap,
                            uint32_t& outHandle,
                            std::string& outError);

    // Updates an existing RGBA8 texture in-place (same width/height) for dynamic video streaming (RE-021).
    bool UpdateTextureRgba8(uint32_t texHandle,
                            uint32_t width,
                            uint32_t height,
                            const uint8_t* rgbaPixels,
                            std::string& outError);

    bool UploadMesh(const std::vector<GpuVertex3D>& vertices,
                    const std::vector<uint32_t>& indices,
                    uint32_t& outHandle,
                    std::string& outError);

    // Uploads a mesh whose vertex buffer is HOST_VISIBLE for per-frame CPU skinning updates (RE-015).
    bool UploadDynamicMesh(const std::vector<GpuVertex3D>& vertices,
                           const std::vector<uint32_t>& indices,
                           uint32_t& outHandle,
                           std::string& outError);

    // Updates vertices of a dynamic mesh uploaded via UploadDynamicMesh.
    // Pass computeAabb=false for FX buffers whose draw items carry explicit custom_aabb_min/max.
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3
    bool UpdateMeshVertices(uint32_t meshHandle,
                            const std::vector<GpuVertex3D>& vertices,
                            bool computeAabb = true);

    // Zero-copy direct write into the active double-buffered HOST_VISIBLE VB slot for single-pass CPU skinning.
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3 & §5.3
    bool BeginDynamicMeshVertexWrite(uint32_t meshHandle,
                                     GpuVertex3D*& outMappedVerts,
                                     uint32_t& outVertexCapacity);
    void EndDynamicMeshVertexWrite(uint32_t meshHandle,
                                   size_t writtenVertexCount,
                                   bool hasAabb,
                                   const float aabbMin[3],
                                   const float aabbMax[3]);

    // Frees GPU memory for a previously uploaded mesh, texture, or material binding (handle 0 is built-in and ignored).
    void ReleaseMesh(uint32_t meshHandle);
    void ReleaseTexture(uint32_t texHandle);
    void ReleaseMaterialBinding(uint32_t bindingHandle);
    // Returns true iff bindingHandle points to a live, non-released Vulkan descriptor set.
    // SRC: ChromeEngine2.c:292397-292460 (FUN_10225650 CMaterialMgr::ReleaseMaterial),
    //      ChromeEngine2.c:316410-316451 (FUN_1023e0a0 CTextureMgr::ReleaseTexture)
    bool IsMaterialBindingValid(uint32_t bindingHandle) const;

    bool CreateMaterialBinding(uint32_t albedoTex,
                               uint32_t detailTex,
                               uint32_t lightmapTex,
                               uint32_t& outBindingHandle,
                               std::string& outError);

    bool RenderOffscreenFrame(const GpuSceneUniforms& uniforms,
                              const std::vector<VulkanDrawItem>& drawItems,
                              std::string& outError);

    // Renders Offscreen MRT pass + Fullscreen Composite pass to the SDL Vulkan swapchain
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               std::string& outError);

    // Renders Offscreen MRT pass + Fullscreen Composite pass + 2D HUD overlay quads to the swapchain.
    // hudCoordWidth/hudCoordHeight define virtual 2D UI coordinates (0 => swapchain pixels).
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               const std::vector<VulkanHudQuad>& hudQuads,
                               std::string& outError);
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               const std::vector<VulkanHudQuad>& hudQuads,
                               float hudCoordWidth,
                               float hudCoordHeight,
                               std::string& outError);
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               const std::vector<VulkanHudQuad>& hudQuads,
                               float hudCoordWidth,
                               float hudCoordHeight,
                               const std::vector<VulkanOverlay3DView>& overlayViews,
                               std::string& outError);
    // SRC: ChromeEngine2.c:238890-238975 (FUN_101cf1c0 CGame::Render: pass 0 HUD before overlayViews, pass 1 HUD after overlayViews)
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               const std::vector<VulkanHudQuad>& hudQuads,
                               float hudCoordWidth,
                               float hudCoordHeight,
                               const std::vector<VulkanOverlay3DView>& overlayViews,
                               const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                               std::string& outError);
    // SRC: ChromeEngine2.c:238867-238975 (FUN_101cf1c0 CGame::Render), 20146-20165 (FUN_1001a5f0 CLevel::Render),
    //      24332-24340 (FUN_1001fdd0 sub-viewport CLevelView for both pass 0 pre-HUD and pass 1 post-HUD)
    bool RenderAndPresentFrame(const GpuSceneUniforms& uniforms,
                               const std::vector<VulkanDrawItem>& drawItems,
                               const std::vector<VulkanHudQuad>& hudQuads,
                               float hudCoordWidth,
                               float hudCoordHeight,
                               const std::vector<VulkanOverlay3DView>& preHudOverlayViews,
                               const std::vector<VulkanOverlay3DView>& postHudOverlayViews,
                               const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                               std::string& outError);

    // Renders a pure 2D frame (Main Menu / Loading Screen) directly to the swapchain.
    // coordWidth/coordHeight define the virtual 2D coordinate space mapped onto the full swapchain
    // (0 => use swapchain pixel dimensions directly).
    bool Render2DFrame(const float clearColorRgba[4],
                       const std::vector<VulkanHudQuad>& quads,
                       float coordWidth,
                       float coordHeight,
                       std::string& outError);
    // SRC: ChromeEngine2.c:238867-238975 (FUN_101cf1c0 CGame::Render: pass 0/1 sub-viewport 3D views + 2D sprites without main 3D scene)
    bool Render2DFrame(const float clearColorRgba[4],
                       const std::vector<VulkanHudQuad>& quads,
                       float coordWidth,
                       float coordHeight,
                       const std::vector<VulkanOverlay3DView>& preHudOverlayViews,
                       const std::vector<VulkanOverlay3DView>& postHudOverlayViews,
                       const std::vector<VulkanHudQuad>& postOverlayHudQuads,
                       std::string& outError);

    // Reads back offscreen Color (RGBA float), View-Space Normals (RGBA float), and Depth (float)
    bool ReadbackOffscreenTargets(std::vector<float>& outColorRgba,
                                  std::vector<float>& outNormalsRgba,
                                  std::vector<float>& outDepth,
                                  std::string& outError);

    // Arms capture of the next presented swapchain frame (includes 3D + FPP weapon + 2D HUD/UI).
    // SRC: ChromeEngine2.c:209627-209867 (ScreenShotGL / TakeScreenShot)
    void RequestNextFrameCapture() { captureNextFrame_ = true; }
    bool HasCapturedFrame() const { return hasCapturedFrame_; }
    bool SwapchainSupportsTransferSrc() const { return swapchainSupportsTransferSrc_; }
    bool ConsumeCapturedFrame(uint32_t& outWidth, uint32_t& outHeight, std::vector<uint8_t>& outRgba8);

    void BeginFramePerfCounters();
    const VulkanFramePerfStats& LastFramePerfStats() const { return framePerf_; }
    void SetMeshCullSize(float px) { meshCullSizePx_ = px; }
    float MeshCullSize() const { return meshCullSizePx_; }
    void SetLightingMode(LightingMode mode) {
        if (mode != lightingMode_) {
            lightingMode_ = mode;
            InvalidateLocalShadowCache();
        }
    }
    LightingMode GetLightingMode() const { return lightingMode_; }
    void SetGraphicsParams(const GraphicsEnhancementParams& params) {
        if (params.enableLocalShadows != gfxParams_.enableLocalShadows) {
            InvalidateLocalShadowCache();
        }
        gfxParams_ = params;
    }
    const GraphicsEnhancementParams& GetGraphicsParams() const { return gfxParams_; }
    GraphicsEnhancementParams& MutableGraphicsParams() { return gfxParams_; }
    // Sets native swapchain-pixel 2D overlay quads (ReShade-style F11 Graphics Studio) drawn on top of all HUD/3D.
    void SetDebugOverlayQuads(std::vector<VulkanHudQuad> quads) { debugOverlayQuads_ = std::move(quads); }
    void ClearDebugOverlayQuads() { debugOverlayQuads_.clear(); }
    // Display gamma exponent from CVideoSettings::ApplyGammaRamp (1.0f at default gamma=5)
    // SRC: ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp)
    void SetGammaExponent(float gammaExp) { gammaExponent_ = (gammaExp > 0.05f && gammaExp < 10.0f) ? gammaExp : 1.0f; }
    float GetGammaExponent() const { return gammaExponent_; }
    // Headless GPU readback of Etap 10.2/10.3 post-processing targets (gtaoSsgiBlur_ + bloomMips_[0])
    bool ReadbackPostProcessTargets(std::vector<float>& outGtaoSsgiRgba,
                                    uint32_t& outGtaoW,
                                    uint32_t& outGtaoH,
                                    std::vector<float>& outBloomRgba,
                                    uint32_t& outBloomW,
                                    uint32_t& outBloomH,
                                    std::string& outError);
    // Mipmap & anisotropic filtering diagnostics (RE-039C)
    // SRC: ChromeEngine2.c:321121-321288 (FUN_10242f80 RD3DMaterial::SetTexture)
    uint32_t TextureMipLevels(uint32_t texHandle) const {
        return (texHandle < textures_.size()) ? textures_[texHandle].image.mipLevels : 0u;
    }
    bool IsSamplerAnisotropyEnabled() const { return samplerAnisotropyEnabled_; }
    float MaxSamplerAnisotropy() const { return maxSamplerAnisotropy_; }
    bool SupportsRgba8MipmapBlit() const { return rgba8SupportsLinearBlit_; }

private:
    struct GpuBuffer {
        VkBuffer buffer = nullptr;
        VkDeviceMemory memory = nullptr;
        VkDeviceSize size = 0;
    };

    struct GpuImage {
        VkImage image = nullptr;
        VkDeviceMemory memory = nullptr;
        VkImageView view = nullptr;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipLevels = 1;
    };

    struct GpuTexture {
        GpuImage image;
        bool repeat_wrap = true;
    };

    // Etap 11.1: Double-buffered CPU/GPU frames-in-flight for parallel simulation and GPU rendering
    // SRC: ChromeEngine2.c:238664-239050 (CGame::Render presentation loop; Vulkan host-GPU pipelining)
    static constexpr uint32_t kMaxFramesInFlight = 2u;

    struct GpuMesh {
        GpuBuffer vertex_buffer;
        GpuBuffer dynamic_vertex_buffers[kMaxFramesInFlight]{};
        void* dynamic_vb_mapped[kMaxFramesInFlight] = {nullptr, nullptr};
        uint32_t active_vb_slot = 0u;
        uint64_t last_update_frame_id = UINT64_MAX;
        GpuBuffer index_buffer;
        uint32_t vertex_count = 0;
        uint32_t index_count = 0;
        bool is_dynamic = false;
        // Incremented in UploadMesh, UploadDynamicMesh & UpdateMeshVertices to detect skinned/ragdoll shadow changes
        // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §3.3
        uint64_t vertex_revision = 0u;
        float aabb_min[3] = {0.0f, 0.0f, 0.0f};
        float aabb_max[3] = {0.0f, 0.0f, 0.0f};
        bool has_aabb = false;
    };

    VkBuffer ActiveVertexBuffer(const GpuMesh& mesh) const {
        return mesh.is_dynamic ? mesh.dynamic_vertex_buffers[mesh.active_vb_slot].buffer : mesh.vertex_buffer.buffer;
    }
    void EnsureCurrentFrameSlotIdle();
    void WaitForSwapchainImageInFlight(uint32_t imageIndex);

    bool InitCore(uint32_t width,
                  uint32_t height,
                  const std::vector<const char*>& instanceExtensions,
                  SDL_Window* sdlWindow,
                  std::string& outError);

    uint32_t FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const;
    bool CreateBuffer(VkDeviceSize size,
                      VkBufferUsageFlags usage,
                      VkMemoryPropertyFlags memProps,
                      GpuBuffer& outBuf,
                      std::string& outError);
    void DestroyBuffer(GpuBuffer& buf);

    bool CreateImage2D(uint32_t width,
                       uint32_t height,
                       VkFormat format,
                       VkImageUsageFlags usage,
                       VkImageAspectFlags aspect,
                       GpuImage& outImg,
                       std::string& outError,
                       uint32_t mipLevels = 1u);
    void DestroyImage(GpuImage& img);

    bool ExecuteImmediateCommands(const std::function<void(VkCommandBuffer)>& recordFn, std::string& outError);
    void TransitionImageLayout(VkCommandBuffer cmd,
                               VkImage image,
                               VkImageAspectFlags aspect,
                               VkImageLayout oldLayout,
                               VkImageLayout newLayout,
                               VkPipelineStageFlags srcStage,
                               VkPipelineStageFlags dstStage,
                               VkAccessFlags srcAccess,
                               VkAccessFlags dstAccess,
                               uint32_t baseMipLevel = 0u,
                               uint32_t levelCount = 1u);
    void RecordGenerateMipmaps(VkCommandBuffer cmd,
                               VkImage image,
                               uint32_t width,
                               uint32_t height,
                               uint32_t mipLevels);

    struct HudBatch {
        uint32_t material_binding = 0;
        uint32_t first_vertex = 0;
        uint32_t vertex_count = 0;
        bool additive_blend = false;
        bool additive_one_one = false;
        bool multiply_blend = false;
    };

    bool CreateOffscreenTargets(std::string& outError);
    bool CreateOffscreenRenderPassAndFramebuffer(std::string& outError);
    bool CreateShadowResources(std::string& outError);
    bool CreateDescriptorsAndPipelines(std::string& outError);
    bool CreatePostProcessResources(std::string& outError);
    bool CreatePostProcessTargetsAndFramebuffers(std::string& outError);
    void DestroyPostProcessTargetsAndFramebuffers();
    void UpdatePostProcessDescriptorSets();
    bool CreateSwapchainAndComposite(std::string& outError);
    bool RecreateSwapchainAndOffscreen(uint32_t requestedWidth, uint32_t requestedHeight, std::string& outError);
    void DestroySwapchainImagesAndViews();
    void UpdateCompositeDescriptorSet();
    void BuildHud2DBatches(const std::vector<VulkanHudQuad>& quads,
                           float coordWidth,
                           float coordHeight,
                           bool extendFullscreenEdges,
                           std::vector<HudBatch>& outBatches,
                           uint32_t baseVertex = 0u,
                           uint32_t* outNextVertex = nullptr);
    void BuildScreenSpaceQuads(const std::vector<VulkanHudQuad>& quads,
                               std::vector<HudBatch>& outBatches,
                               uint32_t baseVertex,
                               uint32_t* outNextVertex = nullptr);
    void FillGraphicsParamsUbo(GpuSceneUniforms& ubo, bool dynamicMode) const;
    void RecordHud2DBatches(VkCommandBuffer cmd, const std::vector<HudBatch>& batches);
    // Etap 11.2: Shared shadow caster entry collected once per frame & split into opaque vs alpha-test lists
    // SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/10238280 CShadowMapMgr), 323909-324007 (FUN_102486a0 DrawMultiPass),
    //      docs/re/E11-02-shadow-pipeline-optimization.md §3.3 & §4.1
    struct ShadowCasterEntry {
        const VulkanDrawItem* item = nullptr;
        uint32_t idx_count = 0u;
        uint32_t mesh_handle = 0u;
        uint32_t material_binding = 0u; // Resolved frame binding for animated alpha-test materials
        bool has_aabb = false;
        bool is_terrain = false;
        float wc[3] = {0.0f, 0.0f, 0.0f};
        float wh[3] = {0.0f, 0.0f, 0.0f};
        float world_max_extent = 0.0f; // 2.0f * max(wh[0], wh[1], wh[2])
        float world_radius = 0.0f;     // sqrt(wh[0]^2 + wh[1]^2 + wh[2]^2)
    };

    struct LocalShadowSlotInfo {
        uint32_t light_index = 0u;
        uint32_t slot_index = 0u;
        bool is_omni = false;
        bool matched_cached_projection = false;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float dir[3] = {0.0f, 0.0f, -1.0f}; // Normalized spot direction
        float range = 0.0f;
        float near_plane = 0.0f;
    };

    struct LocalShadowCacheSlot {
        bool valid = false;
        bool is_omni = false;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float dir[3] = {0.0f, 0.0f, -1.0f};
        float range = 0.0f;
        float near_plane = 0.0f;
        uint64_t casters_hash = 0u;
        uint32_t caster_count = 0u;
        uint64_t last_used_frame = 0u;
    };

    void InvalidateLocalShadowCache();
    void PrepareDynamicShadowUniforms(GpuSceneUniforms& ubo,
                                      float outCascadeTexelWorld[kSunShadowCascadeCount],
                                      std::vector<LocalShadowSlotInfo>& outLocalSlots);
    void CollectShadowCasters(const GpuSceneUniforms& uniforms,
                              const std::vector<VulkanDrawItem>& drawItems);
    void RecordShadowPass(VkCommandBuffer cmd,
                          const GpuSceneUniforms& uniforms,
                          const float cascadeTexelWorld[kSunShadowCascadeCount]);
    void RecordLocalShadowPass(VkCommandBuffer cmd,
                               const GpuSceneUniforms& uniforms,
                               const std::vector<LocalShadowSlotInfo>& localSlots);
    void RecordOffscreenPass(VkCommandBuffer cmd,
                             const GpuSceneUniforms& uniforms,
                             const std::vector<VulkanDrawItem>& drawItems,
                             bool transparentClear = false);
    void RecordOverlay3DViews(VkCommandBuffer cmd,
                              uint32_t imageIndex,
                              const std::vector<VulkanOverlay3DView>& overlayViews);
    void RecordPostProcessPasses(VkCommandBuffer cmd);
    void BeginDebugLabel(VkCommandBuffer cmd, const char* name, float r, float g, float b) const;
    void EndDebugLabel(VkCommandBuffer cmd) const;

    VulkanLoader loader_;
    VulkanFramePerfStats framePerf_{};
    float meshCullSizePx_ = 5.0f; // SRC: ChromeEngine2.c:16438 (0x40a00000 = 5.0f)
    VkInstance instance_ = nullptr;
    VkSurfaceKHR surface_ = nullptr;
    VkPhysicalDevice physicalDevice_ = nullptr;
    VkDevice device_ = nullptr;
    VkQueue graphicsQueue_ = nullptr;
    uint32_t graphicsQueueFamily_ = 0;
    VkPhysicalDeviceMemoryProperties memProps_{};
    VulkanDeviceInfo deviceInfo_{};

    uint32_t width_ = 0;
    uint32_t height_ = 0;

    VkCommandPool commandPool_ = nullptr;
    VkCommandBuffer renderCmds_[kMaxFramesInFlight] = {nullptr, nullptr};
    VkFence renderFences_[kMaxFramesInFlight] = {nullptr, nullptr};
    bool frameSlotInFlight_[kMaxFramesInFlight] = {false, false};
    uint32_t currentFrame_ = 0u;
    uint64_t frameCounter_ = 0u;

    // Offscreen MRT targets
    GpuImage offscreenColor_{};
    GpuImage offscreenNormals_{};
    GpuImage offscreenDepth_{};
    VkRenderPass offscreenRenderPass_ = nullptr;
    VkFramebuffer offscreenFramebuffer_ = nullptr;

    // Etap 10.4: 4-Cascade Sun CSM Atlas (2048x2048 = 2x2 tiles of 1024x1024) + Local Omni/Spot Shadow Atlas (3072x2048 = 6x4 tiles of 512x512)
    // SRC: ChromeEngine2.c:311675-311775 (FUN_10238280 CShadowMapMgr), 320726-320890 (FUN_10242670 CLight frustum)
    static constexpr uint32_t kShadowMapSize = 2048u;
    static constexpr uint32_t kShadowCascadeTileSize = 1024u;
    static constexpr uint32_t kLocalShadowTileSize = 512u;
    static constexpr uint32_t kLocalShadowAtlasWidth = kLocalShadowTileSize * kLocalShadowFacesPerLight; // 3072
    static constexpr uint32_t kLocalShadowAtlasHeight = kLocalShadowTileSize * kMaxLocalShadowLights;    // 2048
    LightingMode lightingMode_ = LightingMode::Static;
    GraphicsEnhancementParams gfxParams_{};
    std::vector<VulkanHudQuad> debugOverlayQuads_;
    float gammaExponent_ = 1.0f;
    GpuImage shadowDepth_{};
    GpuImage localShadowDepth_{};
    VkSampler shadowSampler_ = nullptr;
    VkRenderPass shadowRenderPass_ = nullptr;
    VkRenderPass localShadowRenderPass_ = nullptr; // LOAD_OP_LOAD + selective vkCmdClearAttachments for sticky cache (E11-02)
    VkFramebuffer shadowFramebuffer_ = nullptr;
    VkFramebuffer localShadowFramebuffer_ = nullptr;
    VkPipeline shadowOpaquePipeline_ = nullptr;    // Depth-only, no FS, position-only VS (E11-02)
    VkPipeline shadowAlphaTestPipeline_ = nullptr; // Alpha-test VS+FS for foliage/fences (E11-02)
    uint64_t nextMeshRevision_ = 1u;
    LocalShadowCacheSlot localShadowCache_[kMaxLocalShadowLights]{};
    std::vector<ShadowCasterEntry> shadowOpaqueCasters_;
    std::vector<ShadowCasterEntry> shadowAlphaTestCasters_;

    // Etap 10.2 & 10.3 Post-Processing (HDR Bloom Pyramid + Half-Res GTAO & SSGI)
    static constexpr uint32_t kBloomMipCount = 4u;
    GpuImage gtaoSsgiRaw_{};
    GpuImage gtaoSsgiBlur_{};
    GpuImage bloomMips_[kBloomMipCount]{};
    VkRenderPass postRenderPass_ = nullptr;
    VkRenderPass postAdditiveRenderPass_ = nullptr;
    VkFramebuffer gtaoSsgiRawFb_ = nullptr;
    VkFramebuffer gtaoSsgiBlurFb_ = nullptr;
    VkFramebuffer bloomMipFbs_[kBloomMipCount]{};
    VkPipelineLayout postPipelineLayout_ = nullptr;
    VkPipeline gtaoSsgiPipeline_ = nullptr;
    VkPipeline gtaoSsgiBlurPipeline_ = nullptr;
    VkPipeline bloomBrightPipeline_ = nullptr;
    VkPipeline bloomDownPipeline_ = nullptr;
    VkPipeline bloomUpPipeline_ = nullptr;
    VkDescriptorSet gtaoSsgiSet_ = nullptr;
    VkDescriptorSet gtaoSsgiBlurSet_ = nullptr;
    VkDescriptorSet gtaoSsgiBlurPingSet_ = nullptr;
    VkDescriptorSet bloomBrightSet_ = nullptr;
    VkDescriptorSet bloomMipSets_[kBloomMipCount]{};
    VkDescriptorSetLayout compositeSetLayout_ = nullptr;

    // Samplers
    VkSampler samplerRepeat_ = nullptr;
    VkSampler samplerClamp_ = nullptr;
    bool samplerAnisotropyEnabled_ = false;
    float maxSamplerAnisotropy_ = 1.0f;
    bool rgba8SupportsLinearBlit_ = false;

    // Descriptors & Uniforms
    VkDescriptorSetLayout sceneSetLayout_ = nullptr;
    VkDescriptorSetLayout materialSetLayout_ = nullptr;
    VkDescriptorPool descriptorPool_ = nullptr;
    VkDescriptorSet sceneDescriptorSets_[kMaxFramesInFlight] = {nullptr, nullptr};
    GpuBuffer sceneUboBuffers_[kMaxFramesInFlight]{};
    void* sceneUboMapped_[kMaxFramesInFlight] = {nullptr, nullptr};

    // Pipelines
    static constexpr size_t kBlendModeCount = 9u; // BlendMode::Opaque (0) .. BlendMode::InvMultiply (8)
    VkPipelineLayout pipelineLayout_ = nullptr;
    VkPipeline pipelineCullCw_ = nullptr;
    VkPipeline pipelineCullCcw_ = nullptr;
    VkPipeline pipelineCullNone_ = nullptr;
    // SRC: ChromeEngine2.c:322168-322326 (FUN_10244b60: independent ZWriteEnable, ZBias for Decal, NoDepthBlend for all 8 modes)
    VkPipeline pipelineOpaqueNoZWrite_[3] = {nullptr, nullptr, nullptr}; // [0]=Back(CW), [1]=None, [2]=Front(CCW)
    VkPipeline pipelineSky_ = nullptr;
    VkPipeline pipelineAlphaBlend_[3] = {nullptr, nullptr, nullptr};  // [0]=Back(CW), [1]=None, [2]=Front(CCW)
    VkPipeline pipelineAdditive_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineAdditiveOneOne_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineAdditiveSrcColor_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineScreenGlass_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineSrcColorInvSrcAlpha_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineMultiply_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineInvMultiply_[3] = {nullptr, nullptr, nullptr};
    VkPipeline pipelineBlendZWrite_[kBlendModeCount][3] = {};         // Translucent with DepthFunc("lequal", 1)
    VkPipeline pipelineDecal_[kBlendModeCount][3] = {};               // SortBucket::Decal with Reversed-Z depth bias
    // RE-031 / RE-039A #8: DepthTestDisable pipelines for all 8 BlendMode variants (indexed by BlendMode enum 1..8)
    // SRC: ChromeEngine2.c:173517-173680 (CFXManager::FlushQuads), Data/materials/Movies/Systems.mat:18-20
    VkPipeline pipelineNoDepthBlend_[kBlendModeCount] = {};

    // Windowed Swapchain + Composite Pass
    VkSwapchainKHR swapchain_ = nullptr;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchainExtent_{};
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainImageViews_;
    std::vector<VkFramebuffer> swapchainFramebuffers_;
    VkRenderPass swapchainRenderPass_ = nullptr;
    VkRenderPass swapchainOverlayRenderPass_ = nullptr;
    VkDescriptorSet compositeDescriptorSet_ = nullptr;
    VkPipelineLayout compositePipelineLayout_ = nullptr;
    VkPipeline compositePipeline_ = nullptr;
    VkPipeline compositeOverlayPipeline_ = nullptr;
    VkPipelineLayout hudPipelineLayout_ = nullptr;
    VkPipeline hudPipeline_ = nullptr;
    VkPipeline hudAdditivePipeline_ = nullptr;
    VkPipeline hudAdditiveOneOnePipeline_ = nullptr;
    VkPipeline hudMultiplyPipeline_ = nullptr;
    GpuBuffer hudVertexBuffers_[kMaxFramesInFlight]{};
    void* hudVertexMapped_[kMaxFramesInFlight] = {nullptr, nullptr};
    uint32_t hudVertexCapacity_ = 0;
    VkSemaphore imageAvailableSems_[kMaxFramesInFlight] = {nullptr, nullptr};
    std::vector<VkSemaphore> swapchainRenderFinishedSems_;
    std::vector<VkFence> swapchainImagesInFlight_;
    uint32_t whiteMaterialBinding_ = 0;
    uint64_t framesPresented_ = 0;
    bool swapchainSupportsTransferSrc_ = false;
    bool captureNextFrame_ = false;
    bool hasCapturedFrame_ = false;
    uint32_t capturedWidth_ = 0;
    uint32_t capturedHeight_ = 0;
    std::vector<uint8_t> capturedRgba8_;

    bool RecordSwapchainCapture(VkCommandBuffer cmd, uint32_t imageIndex, GpuBuffer& outStagingBuf);
    void FinalizeSwapchainCapture(GpuBuffer& stagingBuf);

    // Uploaded resources
    std::vector<GpuTexture> textures_;
    std::vector<GpuMesh> meshes_;
    std::vector<VkDescriptorSet> materialSets_;
};

} // namespace chrome::renderer
