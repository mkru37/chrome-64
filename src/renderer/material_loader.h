#pragma once

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::renderer {

enum class MaterialCullMode : uint8_t {
    CW = 0,   // Cull clockwise (front = CCW), default in Chrome D3D/Vulkan
    CCW = 1,  // Cull counter-clockwise
    None = 2, // Two-sided
};

enum class AlphaCompareOp : uint8_t {
    None = 0,     // no alpha-test
    Greater,      // a > ref
    GreaterEqual, // a >= ref (trees, fences, @Standard_A.mtt)
    Less,         // a < ref
    LessEqual,    // a <= ref
    Equal,        // a == ref
    NotEqual      // a != ref
};

enum class BlendMode : uint8_t {
    Opaque = 0,          // no blending (one, zero)
    AlphaBlend,          // src_alpha, inv_src_alpha
    Additive,            // src_alpha, one
    AdditiveOneOne,      // one, one (ChromeEngine2.c:294382 s_BlendFunc)
    AdditiveSrcColor,    // src_color, one (e.g. @PlanetGlow.mtt)
    ScreenGlass,         // src_color, inv_src_color
    SrcColorInvSrcAlpha, // src_color, inv_src_alpha
    Multiply,            // zero, src_color / dest_color, zero
    InvMultiply          // zero, inv_src_color
};

enum class CullMode : uint8_t {
    Back = 0,     // Cull("cw") — Chrome default
    None,         // Cull("none") — two-sided
    Front         // Cull("ccw")
};

enum class FogMode : uint8_t {
    Normal = 0,   // mix with level fog color
    NoFog,        // NoFog() — sky, planets
    BlackFog      // BlackFog() — additive effects fade to black
};

enum class SortBucket : uint8_t {
    Background = 0,       // "background" (Skybox, Horizon)
    PreOpaque = 1,        // "preopaque" (drawn after skybox, before opaque — e.g. Systems.mat with DepthFunc("always",0))
    Opaque = 2,           // "opaque", default (including Alpha-Test)
    Decal = 3,            // "decal"
    BlendedAlphaTest = 4, // "blended_alphatest" (after Opaque/Decal, before Translucent; deterministic order, no AABB sort — _Grass.mtt:6)
    Translucent = 5       // "preblended", "translucent0", "translucent1", "foreground"
};

enum class DetailColorOp : uint8_t {
    Multiply = 0,     // ColorOp("mul", ...) — D3DTOP_MODULATE
    Add = 1,          // ColorOp("add", ...) — D3DTOP_ADD
    Multiply2x = 2,   // ColorOp("mul2"|"mul2x", ...) — D3DTOP_MODULATE2X (ChromeEngine2.c:295499)
    AlphaSiNoise = 3,       // PixelShader("Sterowka.psh"|"Tex_Lightmap_AlphaSINoise.psh"): albedo*(lmap + albedo.a*detail)
    AlphaSi = 4,            // PixelShader("LightmapMask.psh"|"Tex2_Lightmap_AlphaSI.psh"|"Tex_Lightmap_AlphaSISin.psh"): albedo*(lmap + albedo.a*tfactor)
    // SRC: ChromeEngine2.c:295499-295545 (ColorOp), 322330-322460 (FUN_10244ff0/FUN_102452f0),
    //      Data/Materials/Templates/_Pulsowanie.mtt:43-46 (ColorOp("mul_add", "texture", "tfactor", "current") after Lightmap())
    PostLightmapMulAdd = 5, // (albedo * lmap) + detail * tfactor
    // SRC: ChromeEngine2.c:294845 (s_PixelShader), Data/materials/Templates/Tex_Lightmap_AlphaEnv&SI.psh:10-16,
    //      Tex_Lightmap_AlphaEnv&SISin.psh:9-15 (DX8 ps.1.1 signed bias-and-scale t0_bx2.a = saturate((a - 0.5) * 2))
    AlphaSiBx2Noise = 6,    // PixelShader("Tex_Lightmap_AlphaEnv&SI.psh"): albedo*(lmap + detail.b*saturate((albedo.a-0.5)*2))
    AlphaSiBx2 = 7,         // PixelShader("Tex_Lightmap_AlphaEnv&SISin.psh"|"AlphaEnv.psh"|"Tex2_Lightmap_AlphaEnv&SI.psh"): albedo*(lmap + tfactor*saturate((albedo.a-0.5)*2))
    // SRC: ChromeEngine2.c:295499-295545 (ColorOp), 322301-322305 (FUN_10244b60 D3DTSS_COLOROP=D3DTOP_SUBTRACT),
    //      Data/Materials/sky/Kosmos1024.mat:29 (ColorOp("sub", "texture", "current", "current"))
    SubtractTexCurrent = 8, // ColorOp("sub", "texture", "current", ...): saturate(detail - albedo)
    SubtractCurrentTex = 9, // ColorOp("sub", "current", "texture", ...): saturate(albedo - detail)
};

// SRC: ChromeEngine2.c:295429 (TexMod), 296601-296725 (FUN_1022a590), 322460-322745 (FUN_102454d0 / FUN_102457c0)
enum class TexModWaveFunc : uint8_t {
    None = 0,
    Const = 1,
    Linear = 2,
    Sin = 3,
    Step = 5, // ChromeEngine2.c:322634, 322668-322672 (floor(freq * t) * ampl + base)
};

// Ordered TexMod opcodes matching ChromeEngine2.c:322615/322649/322694 (FUN_102457c0 CalcTexMods)
enum class TexModOp : uint8_t {
    None = 0,
    Translate = 1, // 1.4013e-45
    Rotate = 2,    // 2.8026e-45 (degrees, PTR_FUN_103006c8, ChromeEngine2.c:57107)
    Scale = 3,     // 4.2039e-45
};

// Maximum ordered TexMod slots per TMU (ChromeEngine2.c:295477-295496, 322610-322745: 4 slots * 9 dwords at tmu+0xb0)
constexpr size_t kMaxTexModSlots = 4u;

struct RuntimeTexModAxis {
    TexModWaveFunc func = TexModWaveFunc::None;
    float p0 = 0.0f; // base / phase
    float p1 = 0.0f; // speed / frequency
    float p2 = 0.0f; // amplitude
};

struct RuntimeTexModSlot {
    TexModOp op = TexModOp::None;
    RuntimeTexModAxis u{};
    RuntimeTexModAxis v{};
};

struct RuntimeTexModDesc {
    // Ordered TexMod pipeline (up to 4 slots per TMU), applied in script order slot[0] -> slot[1] -> slot[2] -> slot[3]
    // SRC: ChromeEngine2.c:295477-295496 (FUN_102285a0), 322592-322745 (FUN_102457c0 CalcTexMods)
    uint8_t slot_count = 0;
    RuntimeTexModSlot slots[kMaxTexModSlots] = {};

    // Legacy summary fields kept in sync with slots[] for compatibility with direct unit-test construction
    bool has_translate = false;
    RuntimeTexModAxis trans_u{};
    RuntimeTexModAxis trans_v{};
    bool has_scale = false;
    RuntimeTexModAxis scale_u{};
    RuntimeTexModAxis scale_v{};
    bool has_rotate = false;
    RuntimeTexModAxis rotate{};
    // True when TexMod("translate",...) precedes TexMod("scale",...) in the same TMU: uv' = (uv + trans) * scale
    // SRC: ChromeEngine2.c:322592-322732 (FUN_102457c0 CalcTexMods multiplies slots in reverse order)
    bool translate_before_scale = false;

    bool AnyActive() const { return slot_count > 0u || has_translate || has_scale || has_rotate; }

    // True when at least one TexMod slot deviates from the UV identity transform (trans=(0,0), scale=(1,1), rot=0).
    // Prevents identity TexMod("translate","lin",0,0,0,"lin",0,0,0) on TMU0 from shadowing an active TMU1 TexMod.
    // SRC: ChromeEngine2.c:322460-322745 (FUN_102454d0/FUN_102457c0), Data/materials/common/Ekran02 MT SI.mat:12-15
    bool IsNonIdentity() const {
        auto axisNotVal = [](const RuntimeTexModAxis& ax, float idVal) -> bool {
            switch (ax.func) {
                case TexModWaveFunc::Const:
                    return std::fabs(ax.p0 - idVal) > 1e-6f;
                case TexModWaveFunc::Linear:
                    return std::fabs(ax.p0 - idVal) > 1e-6f || std::fabs(ax.p1) > 1e-6f;
                case TexModWaveFunc::Sin:
                case TexModWaveFunc::Step:
                    return std::fabs(ax.p0 - idVal) > 1e-6f || std::fabs(ax.p2) > 1e-6f;
                case TexModWaveFunc::None:
                default:
                    return false;
            }
        };
        if (slot_count > 0u) {
            for (uint8_t i = 0; i < slot_count && i < kMaxTexModSlots; ++i) {
                const auto& s = slots[i];
                if (s.op == TexModOp::Translate && (axisNotVal(s.u, 0.0f) || axisNotVal(s.v, 0.0f))) return true;
                if (s.op == TexModOp::Scale && (axisNotVal(s.u, 1.0f) || axisNotVal(s.v, 1.0f))) return true;
                if (s.op == TexModOp::Rotate && (axisNotVal(s.u, 0.0f) || axisNotVal(s.v, 0.0f))) return true;
            }
            return false;
        }
        if (has_translate && (axisNotVal(trans_u, 0.0f) || axisNotVal(trans_v, 0.0f))) return true;
        if (has_scale && (axisNotVal(scale_u, 1.0f) || axisNotVal(scale_v, 1.0f))) return true;
        if (has_rotate && axisNotVal(rotate, 0.0f)) return true;
        return false;
    }
};

struct RuntimeMaterialState {
    CullMode       cull = CullMode::Back;
    AlphaCompareOp alpha_op = AlphaCompareOp::None;
    float          alpha_ref = 0.0f;       // alpha_ref_int / 255.0f clamped to [0, 1]
    BlendMode      blend = BlendMode::Opaque;
    // SRC: ChromeEngine2.c:294479 (BlendFuncFade), 322375 (FUN_10244ff0 SetColorGen)
    bool           has_blend_func_fade = false;
    BlendMode      blend_func_fade = BlendMode::AlphaBlend;
    bool           depth_test = true;      // DepthFunc("always", *) -> false
    bool           depth_write = true;     // second arg of DepthFunc(cmp, write_enable)
    // SRC: ChromeEngine2.c:294312 (DepthBias), 322253 (FUN_10244b60 D3DRS_ZBIAS 0x2f)
    int32_t        depth_bias = 0;
    FogMode        fog = FogMode::Normal;
    SortBucket     bucket = SortBucket::Opaque;
};

// Maximum passes per material Shader() block in original DX8 RD3DMaterial (mat+0x10c[0..3])
// SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass)
constexpr size_t kMaxMaterialPasses = 4u;

// Maximum animated texture frames per TMU Texture() block (Image(...) slots param_2[0x1c..0x23], count param_2[0x24])
// SRC: ChromeEngine2.c:296018-296065 (FUN_10229440: if (7 < uVar14) throw "too many texture frames defined"),
//      321139-321155 (FUN_10242f80 SetTexture: frame = (uint)(int)(timeSec * animFps) % frameCount)
constexpr size_t kMaxMaterialAnimFrames = 8u;

// Secondary pass (#2..#4) state & texture bindings inside the active Shader() block.
// SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass),
//      322168-322326 (FUN_10244b60 RD3DMaterial::SetPass)
struct RuntimeMaterialPass {
    std::string diffuse_tex;
    // Animated diffuse TMU frame list (size 2..8 when AnimFPS > 0 and frames differ)
    // SRC: ChromeEngine2.c:296018-296065 (Image), 296247-296265 (AnimFPS), 321139-321155 (FUN_10242f80)
    std::vector<std::string> diffuse_anim_frames;
    float diffuse_anim_fps = 0.0f;
    std::string detail_tex;
    std::string env_tex;
    float ref_strength = 0.0f;
    bool uses_lightmap = false;
    bool unlit = false;
    bool detail_additive = false;
    DetailColorOp detail_op = DetailColorOp::Multiply;
    // True when Stream() binds the diffuse TMU stage to "SS_TEXCOORD1" instead of "SS_TEXCOORD0"
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    //      Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:13,189
    bool tmu0_uses_uv1 = false;
    // True when Stream() binds the detail TMU stage to "SS_TEXCOORD0" instead of "SS_TEXCOORD1"
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    //      Data/Materials/Templates/_Pulsowanie.mtt:13, Data/materials/Templates/_Tex2_Scroll_NoLightmaps.mtt:11-12
    bool detail_uses_uv0 = false;
    // True for additive passes synthesized from a 3rd+ ColorOp("add") TMU in a single DX8 pass (matches GF3 TMU brightness 1:1)
    // SRC: Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:40-52,185-221
    bool disable_hdr_additive_boost = false;
    // True when a DX8 PixelShader combines TMU0*TMU1 (mul r0, t0, t1) alongside AlphaSi/AlphaSiBx2
    // SRC: ChromeEngine2.c:294845 (s_PixelShader), Data/materials/Templates/Tex2_Lightmap_AlphaEnv&SI.psh:11,
    //      Tex2_Lightmap_AlphaSI.psh:9, Tex2_Lightmap_AlphaSINoise.psh:10 (mul r0, t0, t1)
    bool detail_mul_with_si = false;
    bool diffuse_repeat_wrap = true;
    bool detail_repeat_wrap = true;
    RuntimeTexModDesc tex_mod{};
    // True when tex_mod belongs to the detail TMU (TMU >= 2) rather than TMU0
    // SRC: ChromeEngine2.c:322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/Materials/Templates/_Pulsowanie.mtt:32-33
    bool tex_mod_on_detail = false;
    // Independent detail-TMU TexMod when both TMU0 and detail TMU specify TexMod (e.g. _PowierzchniaPozioma.mtt:19,29)
    // SRC: ChromeEngine2.c:322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29
    RuntimeTexModDesc detail_tex_mod{};
    // Dynamic RGB waveform for ColorGen("tfactor", "sin"|"lin"|"const", p0, p1, p2, ...)
    // SRC: ChromeEngine2.c:294264-294303 (ColorGen "tfactor" -> pass+0xb20), 322405-322460 (FUN_102452f0)
    RuntimeTexModAxis tfactor_colorgen_rgb{};
    float emissive_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    bool has_emissive = false;
    // SRC: ChromeEngine2.c:294222-294241 (SpecularColor +0x29b, SpecularPow +0x2a3),
    //      Data/materials/Templates/@SpecularMask.mtt:33-35, SpecularMask.psh:14 (mad r0.rgb, r0.a, v1, r0)
    float specular_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float specular_power = 40.0f;
    bool has_specular = false;
    bool has_specular_mask = false;
    // SRC: ChromeEngine2.c:294306-294309 (Lighting() |= 1 at pass+0xb40), 322255-322265 (D3DRS_LIGHTING),
    //      322368-322372 (SetMaterial only when Lighting() is enabled), 294845 (PixelShader)
    bool has_lighting = false;
    bool has_pixel_shader = false;
    // TMU0 TexGen("reflection"|"envmap") samples reflection UVs instead of mesh UV0
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), Data/materials/common/Szyba A.mat:20-26, Szklo A 2S.mat:19-24
    bool tmu0_env_texgen = false;
    // TexGen("planar") (enum 1 -> FUN_10243340 case 1): projects world-space (X, Z) as base (U, V) before TexMod
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1),
    //      Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29, _ColorMap.mtt:24
    bool tmu0_planar_texgen = false;
    bool detail_planar_texgen = false;
    // DX8 D3DRS_TEXTUREFACTOR (TFactor(r,g,b,a)) applied when ColorOp/AlphaOp references "tfactor"
    // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
    float tfactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool uses_tfactor_color = false;
    bool uses_tfactor_alpha = false;
    // 6-bit DX8 light-type acceptance mask ((mat+0x154) >> 16): bit i = ELightType i (0..5)
    // SRC: ChromeEngine2.c:293306-293409 (Light(...) |= 1<<(t+16)), 294309 (Lighting() |= 0x70000), 39199-39201 (FUN_1003af90)
    uint8_t light_type_mask = 0x07u;
    bool has_tmu = false;
    // False for DX8 zero-color/no-TMU dummy passes (e.g. @glass1_CUBEENV.mtt:60-112)
    bool has_visible_output = false;
    MaterialCullMode cull_mode = MaterialCullMode::CW;
    RuntimeMaterialState state{};
};

struct RuntimeMaterialDesc {
    std::string name;
    std::string diffuse_tex;    // $TEXTURE1 / $COLORMAP
    // Animated diffuse TMU frame list (size 2..8 when AnimFPS > 0 and frames differ)
    // SRC: ChromeEngine2.c:296018-296065 (Image), 296247-296265 (AnimFPS), 321139-321155 (FUN_10242f80)
    std::vector<std::string> diffuse_anim_frames;
    float diffuse_anim_fps = 0.0f;
    std::string detail_tex;     // $TEXTURE2 / $DETAILTEXTURE
    std::string colormap_tex;   // $COLORMAP
    std::string env_tex;        // $CUBEMAP_FRONT / $ENVMAP when TexGen("reflection") or CubeMap(...) is used
    float ref_strength = 0.0f;  // $REF_STRENGTH (DiffuseColor.a for D3DTOP_BLENDDIFFUSEALPHA reflection)
    bool uses_lightmap = false; // Explicit Lightmap() directive inside active Shader() Pass() TMU (FUN_10229440)
    // Explicit NoLightmaps() directive before first Pass()/Light() in first Shader() (mat+0x158 = -1);
    // when false, CMaterialMgr::LoadMaterial auto-appends a multiplicative lightmap pass on lightmapped meshes.
    // SRC: ChromeEngine2.c:293427-293544 (FUN_10225c20 s_NoLightmaps), 291864-292045 (CMaterialMgr::LoadMaterial)
    bool no_lightmaps = false;
    bool unlit = false;         // TMU0 ColorOp("arg1", "texture", ...) without diffuse modulation (e.g. @Glass1*.mtt)
    // SRC: ChromeEngine2.c:295499-295545 (ColorOp), Data/materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:37
    bool detail_additive = false; // legacy alias: detail_op == DetailColorOp::Add
    DetailColorOp detail_op = DetailColorOp::Multiply;
    // True when Stream() binds the diffuse TMU stage to "SS_TEXCOORD1" instead of "SS_TEXCOORD0"
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    //      Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:13,189
    bool tmu0_uses_uv1 = false;
    // True when Stream() binds the detail TMU stage to "SS_TEXCOORD0" instead of "SS_TEXCOORD1"
    // SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    //      Data/Materials/Templates/_Pulsowanie.mtt:13, Data/materials/Templates/_Tex2_Scroll_NoLightmaps.mtt:11-12
    bool detail_uses_uv0 = false;
    // True for additive passes synthesized from a 3rd+ ColorOp("add") TMU in a single DX8 pass (matches GF3 TMU brightness 1:1)
    // SRC: Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:40-52,185-221
    bool disable_hdr_additive_boost = false;
    // True when a DX8 PixelShader combines TMU0*TMU1 (mul r0, t0, t1) alongside AlphaSi/AlphaSiBx2
    // SRC: ChromeEngine2.c:294845 (s_PixelShader), Data/materials/Templates/Tex2_Lightmap_AlphaEnv&SI.psh:11,
    //      Tex2_Lightmap_AlphaSI.psh:9, Tex2_Lightmap_AlphaSINoise.psh:10 (mul r0, t0, t1)
    bool detail_mul_with_si = false;
    // SRC: ChromeEngine2.c:296287 (AddressFunc), 321220 (FUN_10242f80 SetTexture)
    bool diffuse_repeat_wrap = true;
    bool detail_repeat_wrap = true;
    // SRC: ChromeEngine2.c:295429 (TexMod), 322460-322650 (FUN_102454d0 SetTexMod)
    RuntimeTexModDesc tex_mod{};
    // True when tex_mod belongs to the detail TMU (TMU >= 2) rather than TMU0
    // SRC: ChromeEngine2.c:322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/Materials/Templates/_Pulsowanie.mtt:32-33
    bool tex_mod_on_detail = false;
    // Independent detail-TMU TexMod when both TMU0 and detail TMU specify TexMod (e.g. _PowierzchniaPozioma.mtt:19,29)
    // SRC: ChromeEngine2.c:322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29
    RuntimeTexModDesc detail_tex_mod{};
    // Dynamic RGB waveform for ColorGen("tfactor", "sin"|"lin"|"const", p0, p1, p2, ...)
    // SRC: ChromeEngine2.c:294264-294303 (ColorGen "tfactor" -> pass+0xb20), 322405-322460 (FUN_102452f0)
    RuntimeTexModAxis tfactor_colorgen_rgb{};
    // SRC: ChromeEngine2.c:294228 (EmissiveColor), 322330-322455 (FUN_10244ff0 SetColorGen)
    float emissive_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    bool has_emissive = false;
    // SRC: ChromeEngine2.c:294222-294241 (SpecularColor +0x29b, SpecularPow +0x2a3),
    //      Data/materials/Templates/@SpecularMask.mtt:33-35, SpecularMask.psh:14 (mad r0.rgb, r0.a, v1, r0)
    float specular_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float specular_power = 40.0f;
    bool has_specular = false;
    bool has_specular_mask = false;
    // SRC: ChromeEngine2.c:294306-294309 (Lighting() |= 1 at pass+0xb40), 322255-322265 (D3DRS_LIGHTING),
    //      322368-322372 (SetMaterial only when Lighting() is enabled), 294845 (PixelShader)
    bool has_lighting = false;
    bool has_pixel_shader = false;
    // TMU0 TexGen("reflection"|"envmap") samples reflection UVs instead of mesh UV0
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), Data/materials/common/Szyba A.mat:20-26, Szklo A 2S.mat:19-24
    bool tmu0_env_texgen = false;
    // TexGen("planar") (enum 1 -> FUN_10243340 case 1): projects world-space (X, Z) as base (U, V) before TexMod
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1),
    //      Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29, _ColorMap.mtt:24
    bool tmu0_planar_texgen = false;
    bool detail_planar_texgen = false;
    // DX8 D3DRS_TEXTUREFACTOR (TFactor(r,g,b,a)) applied when ColorOp/AlphaOp references "tfactor"
    // SRC: ChromeEngine2.c:294243-294262 (TFactor), 295499-295600 (ColorOp/AlphaOp), 322346-322361 (FUN_10244ff0)
    float tfactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool uses_tfactor_color = false;
    bool uses_tfactor_alpha = false;
    // 6-bit DX8 light-type acceptance mask ((mat+0x154) >> 16): bit i = ELightType i (0..5)
    // SRC: ChromeEngine2.c:293306-293409 (Light(...) |= 1<<(t+16)), 294309 (Lighting() |= 0x70000), 39199-39201 (FUN_1003af90)
    uint8_t light_type_mask = 0x07u;
    MaterialCullMode cull_mode = MaterialCullMode::CW;
    bool depth_write = true;
    bool is_sky = false;        // SortWeight("background")
    float terrain_scale = 0.0f; // $TERRAINSIZE
    uint16_t surface_flags = 0; // SurfaceFlag(int) -> material + 0x150 (RE-010)
    uint16_t surface_id = 0;    // SurfaceID(int)   -> material + 0x152 (RE-010)
    RuntimeMaterialState state{};
    // Additional passes #2..#4 (up to kMaxMaterialPasses - 1 entries) from first Shader()
    // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass)
    std::vector<RuntimeMaterialPass> extra_passes;

    size_t PassCount() const { return 1u + extra_passes.size(); }
};

// Evaluates TMU0/detail TexMod 2D affine UV matrix at timeSec:
//   u' = m00 * u + m10 * v + tx,  v' = m01 * u + m11 * v + ty
//   outUvTransform = {tx, ty, m00, m11},  outCrossTerms = {m10, m01}
// SRC: ChromeEngine2.c:295429-295496 (TexMod), 296601-296725 (FUN_1022a590), 322592-322745 (FUN_102457c0 CalcTexMods)
void EvaluateMaterialUvAffine(const RuntimeTexModDesc& tm,
                              float timeSec,
                              float outUvTransform[4],
                              float outCrossTerms[2]);

// Evaluates TMU0/detail TexMod UV transform (xy = tx,ty, z = m00, w = m11) at timeSec.
// SRC: ChromeEngine2.c:295429 (TexMod), 322460-322745 (FUN_102454d0 / FUN_102457c0 SetTexMod)
void EvaluateMaterialUvTransform(const RuntimeTexModDesc& tm, float timeSec, float outUvTransform[4]);

// Evaluates ColorGen("tfactor", ...) RGB scalar multiplier in [0, 1] at timeSec.
// SRC: ChromeEngine2.c:294264-294303 (ColorGen), 322405-322460 (FUN_102452f0)
float EvaluateColorGenScalar(const RuntimeTexModAxis& cg, float timeSec);

bool LoadMaterialFile(const std::filesystem::path& matPath,
                      const std::filesystem::path& materialsDir,
                      RuntimeMaterialDesc& outMat,
                      std::string& outError);

// Resolves a Chrome material filename (e.g. "GlazLevel00 MT.mat") recursively under Data/materials/
std::filesystem::path ResolveChromeMaterialPath(const std::string& materialName,
                                                const std::filesystem::path& dataDir);

// Resolves a Chrome texture name (e.g. "Glaz01.tex" or "CH_C_Level00") across standard VFS search paths.
// Returns empty path if not found.
std::filesystem::path ResolveChromeTexturePath(const std::string& textureName,
                                               const std::filesystem::path& dataDir,
                                               const std::string& levelName);

} // namespace chrome::renderer

namespace chrome::scene {
using chrome::renderer::AlphaCompareOp;
using chrome::renderer::BlendMode;
using chrome::renderer::CullMode;
using chrome::renderer::FogMode;
using chrome::renderer::RuntimeMaterialState;
using chrome::renderer::SortBucket;
} // namespace chrome::scene
