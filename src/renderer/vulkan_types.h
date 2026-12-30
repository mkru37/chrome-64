#pragma once

#include <cstdint>

namespace chrome::renderer {

// Unified 3D vertex layout for terrain and .3da meshes (48 bytes)
struct alignas(4) GpuVertex3D {
    float pos[3];      // location 0: VK_FORMAT_R32G32B32_SFLOAT
    float normal[3];   // location 1: VK_FORMAT_R32G32B32_SFLOAT
    float uv0[2];      // location 2: VK_FORMAT_R32G32_SFLOAT (albedo / terrain color UV)
    float uv1[2];      // location 3: VK_FORMAT_R32G32_SFLOAT (detail UV)
    float uv_lmap[2];  // location 4: VK_FORMAT_R32G32_SFLOAT (remapped lightmap UV or terrain shadow UV)
};
static_assert(sizeof(GpuVertex3D) == 48);

// Maximum dynamic lights in Scene UBO (RE-032 §3.1)
// SRC: ChromeEngine2.c:42027 (CLightManager), docs/re/RE-032-environment-lights-water-grass-glass-decals.md §3.1
constexpr uint32_t kMaxSceneDynamicLights = 32u;

// Maximum CSM cascades & local Omni/Spot shadow slots (Etap 10.4)
// SRC: ChromeEngine2.c:311675-311775 (FUN_10238280 CShadowMapMgr), 320726-320890 (FUN_10242670 CLight frustum)
constexpr uint32_t kSunShadowCascadeCount = 4u;
constexpr uint32_t kMaxLocalShadowLights = 4u;
constexpr uint32_t kLocalShadowFacesPerLight = 6u;
constexpr uint32_t kMaxShadowViewProjCount =
    kSunShadowCascadeCount + kMaxLocalShadowLights * kLocalShadowFacesPerLight; // 4 CSM + 4*6 local = 28

// Live ReShade-style graphics enhancement & debug visualization parameters (Etap 10 Studio, F11 overlay).
// Pure Vulkan presentation-layer config (isolated from JVM/code.pak and bypassed in Static DX8 1:1 mode).
enum class GraphicsDebugView : uint8_t {
    Final       = 0, // Full rendered image (or Split-Screen A/B)
    Depth       = 1, // Linearized view-space depth buffer (near=bright, far=dark)
    Normals     = 2, // View-space surface normals (N * 0.5 + 0.5)
    Gtao        = 3, // Pure GTAO contact ambient occlusion (grayscale)
    Ssgi        = 4, // Pure SSGI screen-space global illumination bounce radiance
    Bloom       = 5, // Pure HDR Bloom buffer
    SunShadow   = 6, // Sun CSM shadow visibility + color-coded cascade bands (0..3)
    BaseHdr     = 7, // Raw 3D scene before GTAO/SSGI/Bloom/ToneMap
    DepthPlusFx = 8, // Linear depth map overlaid with active GTAO/SSGI/Bloom effects
};

enum class ToneMapMode : uint8_t {
    ShoulderC1 = 0, // Toe-preserving C1 Filmic Shoulder (1:1 dark interiors, smooth HDR roll-off)
    AcesFilmic = 1, // Narkowicz 2015 ACES Filmic
    Linear     = 2, // Clamped linear (no tone-mapping compression)
};

struct GraphicsEnhancementParams {
    // Shadows (CSM + Local Omni/Spot)
    bool enableSunCsm = true;
    float sunShadowStrength = 0.65f;   // [0.0 .. 1.0]
    float bldgShadowFloor = 0.90f;     // [0.40 .. 1.00]
    bool enableLocalShadows = true;
    float localShadowFloor = 0.06f;    // [0.00 .. 0.60]

    // GTAO (Contact Ambient Occlusion)
    bool enableGtao = true;
    float gtaoStrength = 1.00f;        // [0.0 .. 3.0]
    float gtaoRadiusCm = 110.0f;       // [20.0 .. 300.0] cm
    float gtaoMinFloor = 0.36f;        // [0.05 .. 0.90]

    // SSGI (Screen-Space Global Illumination)
    bool enableSsgi = true;
    float ssgiIntensity = 0.72f;       // [0.0 .. 3.0]
    float ssgiFalloffCm = 360.0f;      // [80.0 .. 900.0] cm
    float ssgiEmissiveGain = 1.35f;    // [0.0 .. 4.0]

    // HDR Bloom & Emissive
    bool enableBloom = true;
    float bloomIntensity = 0.24f;      // [0.0 .. 1.5]
    float bloomThreshold = 1.05f;      // [0.35 .. 2.0]
    float emissiveHdrBoost = 1.85f;    // [1.0 .. 4.0]

    // Specular & Tone Mapping
    bool enableSpecular = true;
    float specularIntensity = 1.35f;   // [0.0 .. 3.0]
    ToneMapMode toneMapMode = ToneMapMode::ShoulderC1;
    float exposure = 1.00f;            // [0.50 .. 2.00]
    float userGamma = 1.00f;           // [0.50 .. 2.20]

    // Debug View & ReShade Split-Screen A/B
    GraphicsDebugView debugView = GraphicsDebugView::Final;
    bool splitScreen = false;
    float splitPosition = 0.50f;       // [0.05 .. 0.95]
    float depthVisMaxCm = 4000.0f;     // [400.0 .. 20000.0] cm
};

// Global Scene UBO (set 0, binding 0) — std140 (4240 bytes)
struct alignas(16) GpuSceneUniforms {
    float view[16];        // +0x00: world -> view matrix (column-major)
    float proj[16];        // +0x40: Vulkan RH_ZO projection matrix (Y-flip)
    float view_proj[16];   // +0x80: proj * view
    float camera_pos[4];   // +0xC0: xyz = camera world pos, w = time_sec
    float clip_params[4];  // +0xD0: x = near, y = far, z = fov_deg, w = debug_view_mode
    float sun_dir[4];      // +0xE0: xyz = sun direction (toward sun), w = ambient
    float fog_color[4];    // +0xF0: rgb = level fog color, w = fog_enabled (0/1)
    float fog_params[4];   // +0x100: x = fog_near, y = fog_far, z = fog_type, w = fog_density
    // Dynamic lights (RE-032 §3.1: CLightManager / CLightObject / CFXLightObject)
    // SRC: ChromeEngine2.c:39145-39390, 59360-59370, 284643-284735
    float dyn_light_meta[4];                           // +0x110: x = active light count (0..32)
    float dyn_light_pos_range[kMaxSceneDynamicLights][4];  // +0x120: xyz = pos (or dir), w = range
    float dyn_light_color_type[kMaxSceneDynamicLights][4]; // +0x320: rgb = color, w = RuntimeLightType (0..5)
    float dyn_light_dir_min[kMaxSceneDynamicLights][4];    // +0x520: xyz = spot dir, w = minDistance
    // Shadow view-projection matrices (Etap 10.4): [0..3] = Sun CSM cascades, [4 + slot*6 + face] = Local Spot/Omni faces
    // SRC: ChromeEngine2.c:311579-311640 (FUN_10238020 CShadowMap), 320726-320890 (FUN_10242670 CLight frustum)
    float shadow_vp[kMaxShadowViewProjCount][16];      // +0x720: 28 * 64 B = 1792 B (column-major, Vulkan Z [0..1])
    float sun_shadow_params[4];                        // +0xE20: x = strength, y = invSunAtlasSize, z = baseBias, w = enabled (0/1)
    // Per-light extended params for Etap 10.1 & 10.4:
    // x = attenK (CLight::attenuationAtMax +0x214), y = localShadowSlotPlusOne (0=none, 1..4=slot 0..3),
    // z = localShadowNear (cm), w = localShadowNormalBias (cm)
    // SRC: ChromeEngine2.c:284651-284655 (FUN_102160e0 CLight minDist/maxDist/attenuationAtMax)
    float dyn_light_extra[kMaxSceneDynamicLights][4];  // +0xE30: 32 * 16 B = 512 B
    // Sun CSM view-space split distances (cm) & per-cascade world-space normal bias (cm)
    float sun_cascade_splits[4];                       // +0x1030: x=c0Far, y=c1Far, z=c2Far, w=c3Far
    float sun_cascade_bias[4];                         // +0x1040: normal bias (cm) for cascades 0..3
    // Live Graphics Studio / Debug View parameters (4x vec4 = 64 B):
    // [0] = (gtaoScale, gtaoMinFloor, ssgiEmissiveGain, ssgiIntensity)
    // [1] = (bloomIntensity, emissiveHdrBoost, specularIntensity, localShadowFloor)
    // [2] = (bldgShadowFloor, exposure, toneMapMode, depthVisMaxCm)
    // [3] = (debugView, splitScreenEnabled, splitPosition, csmEnabled)
    float fx_params[4][4];                             // +0x1050: 64 B
};
static_assert(sizeof(GpuSceneUniforms) == 4240);

// Per-draw Push Constants (128 bytes == Vulkan 1.0 maxPushConstantsSize guarantee)
// SRC: docs/re/RE-039-dx8-vs-vulkan-render-loop.md §5, ChromeEngine2.c:322330-322455 (FUN_10244ff0 SetColorGen)
struct alignas(16) GpuDrawPushConstants {
    float model[16];           // +0x00: 4x4 world matrix (64 B) — directly from RuntimeMapObject::world_matrix
    float material_params[4];  // +0x40: x=use_lightmap(0/1), y=TMU1(0=off,1=mul,2=add,3=mul2x,<0=-env), z=is_terrain(0/1), w=<0=>sky/unlit, >=0=>emissive_strength
    float state_params[4];     // +0x50: x=alpha_op(0..6), y=alpha_ref(0..1), z=fog_mode(0=Normal,1=NoFog,2=BlackFog), w=<0=>opaque(a=1), >=0=>blend
    float tint_rgba[4];        // +0x60: RGB+A tint from CMeshObject::meshColor[4] / FX q.colorRgba (D3DRS_TEXTUREFACTOR)
    float uv_transform[4];     // +0x70: xy=scroll_uv, z=scale_u, w=scale_v (TexMod, RE-039B)
};
static_assert(sizeof(GpuDrawPushConstants) == 128);

// 2D HUD overlay vertex layout (40 bytes)
// SRC: Data/materials/sprites/mask.mat:8-13 (position + texcoord0 + texcoord1)
struct alignas(4) GpuVertex2D {
    float pos[2];     // location 0: NDC [-1..1]
    float uv[2];      // location 1: texture UV (TMU 0)
    float color[4];   // location 2: RGBA tint
    float mask_uv[2]; // location 3: mask texture UV (TMU 1, FUN_10101aa0)
};
static_assert(sizeof(GpuVertex2D) == 40);

// Horizontal edge anchoring mode for widescreen HUD/UI layout.
// Center keeps the element in the centered 4:3 region (menus, radar, crosshair, 3D-projected markers).
// Left / Right shift composite root HUD panels (e.g. HUDCompass, HUDPlayer, HUDCommunicator, TalkingHead)
// flush to the left / right swapchain edges while preserving exact 4:3 element proportions.
// SRC: Data/HUD/HUDCompass.scr:120, Data/HUD/HUDPlayer.scr:120, Data/HUD/HUDCommunicator.scr:29
enum class HudAnchorX : uint8_t {
    Center = 0,
    Left   = 1,
    Right  = 2,
};

// 2D sprite/HUD quad submitted to RuntimeVulkanRenderer::Render2DFrame / RenderAndPresentFrame
// SRC: ChromeEngine2.c:117980-118290 (CSprite::SetupRendering), JavaChromeEngine/Menu/Sprite.java
struct VulkanHudQuad {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f; // screen-space pixels (or virtual UI coordinates)
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f; // texture UV [0..1]
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;     // RGBA color multiplier
    uint32_t material_binding = 0;                     // material binding handle (binding 0 = texture, binding 1 = mask/white)
    float angle_rad = 0.0f;                            // optional rotation around (pivot_x, pivot_y)
    float pivot_x = 0.0f;
    float pivot_y = 0.0f;
    bool additive_blend = false;                       // false = Alpha blend, true = Additive blend (SRC_ALPHA, ONE)
    bool additive_one_one = false;                     // true = Pure additive blend (ONE, ONE — sprite_blend_add.mat)
    bool multiply_blend = false;                       // true = Multiply blend (DST_COLOR, ZERO — sprite_blend_mul_wrap.mat, S_BLEND_MUL 0x2500)
    bool has_mask = false;                             // true = use mask_uv[4][2] on TMU 1 (ChromeEngine2.c:118024, 119151)
    HudAnchorX anchor_x = HudAnchorX::Center;          // horizontal edge anchor on widescreen surfaces
    float mask_uv[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
};

// Aspect-preserving 4:3 HUD/UI viewport rectangle inside a target surface (swapchain / window).
// Original Chrome (2003) authored all UI/HUD scripts in 4:3 normalized coordinates (e.g. Data/HUD/HUDPlayer.scr:120
// LogicSize(0.1825, 0.241666666667) = 146x145 px at 800x600), and UIWindow.CalculatePos/CalculateSize multiplies
// them directly by GetScreenWidth()/GetScreenHeight() without aspect compensation.
// Mapping the virtual UI canvas into a centered 4:3 rectangle matches the 3D Hor+ 4:3 FOV projection
// (FUN_102a3220) pixel-for-pixel while preventing horizontal stretching of circles/fonts on 16:10, 16:9, 21:9.
// SRC: JavaChromeEngine/MenuNew/UIWindow.java:322-358 (CalculatePos/CalculateSize),
//      ChromeEngine2.c:117980-118290 (CSprite::SetupRendering),
//      ChromeEngine2.c:476956-476969 (FUN_102a3220: 4:3 horizontal FOV reference)
constexpr float kHudReferenceAspect = 4.0f / 3.0f;

struct HudAspectRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

inline HudAspectRect ComputeAspectPreservingHudRect(float targetW,
                                                    float targetH,
                                                    float refAspect = kHudReferenceAspect) {
    HudAspectRect r{};
    if (targetW <= 0.0f || targetH <= 0.0f || refAspect <= 0.0f) {
        return r;
    }
    const float targetAspect = targetW / targetH;
    if (targetAspect > refAspect) {
        r.h = targetH;
        r.w = targetH * refAspect;
        r.x = (targetW - r.w) * 0.5f;
        r.y = 0.0f;
    } else if (targetAspect < refAspect) {
        r.w = targetW;
        r.h = targetW / refAspect;
        r.x = 0.0f;
        r.y = (targetH - r.h) * 0.5f;
    } else {
        r.x = 0.0f;
        r.y = 0.0f;
        r.w = targetW;
        r.h = targetH;
    }
    return r;
}

// Classifies a composite HUD panel's normalized X span [normX0, normX1] into Left/Right/Center edge anchoring.
// Fullscreen 0..1 interfaces (menus, inventory, loading screen) and centered elements (radar, crosshair) stay Center.
// SRC: Data/HUD/HUDCompass.scr:120, Data/HUD/HUDPlayer.scr:120, Data/HUD/HUDCommunicator.scr:29,
//      Data/Menu/ChromeMainMenu.scr:6-7
inline HudAnchorX ClassifyHudHorizontalAnchor(float normX0, float normX1) {
    if (normX0 < 0.15f && normX1 < 0.60f) {
        return HudAnchorX::Left;
    }
    if (normX0 > 0.40f && normX1 > 0.85f) {
        return HudAnchorX::Right;
    }
    return HudAnchorX::Center;
}

inline float HudAnchorOffsetX(HudAnchorX anchor, const HudAspectRect& uiRect) {
    switch (anchor) {
        case HudAnchorX::Left:  return 0.0f;
        case HudAnchorX::Right: return uiRect.x * 2.0f;
        default:                return uiRect.x;
    }
}

} // namespace chrome::renderer
