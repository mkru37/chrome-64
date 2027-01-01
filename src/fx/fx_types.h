#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace chrome::fx {

// Drawing priority levels for FX quads (0..15)
// SRC: JavaChromeEngine/Enums/EFXDrawPriority.java:1-44
enum class FxDrawPriority : uint8_t {
    Traces    = 1,  // _DRAW_TRACES
    Decals    = 2,  // _DRAW_DECALS
    Sequences = 5,  // _DRAW_SEQUENCES (default for Expl)
    Normal    = 8,  // _DRAW_NORMAL
    LensFlare = 13, // _DRAW_LENS_FLARE
    Blinder   = 14, // _DRAW_BLINDER
};

// Rain drop rendering mode
// SRC: JavaChromeEngine/Enums/ERainMode.java:1-23
enum class FxRainMode : int32_t {
    SquareSprites = 0, // _DRAW_SQUARE_SPRITES
    DirectedQuads = 1, // _DRAW_DIRECTED_QUADS
};

// FX blending modes
// SRC: JavaChromeEngine/FX.java:178-183
enum class FxBlendMode : uint8_t {
    Mix = 0, // _BLEND_MIX (SRC_ALPHA, 1-SRC_ALPHA)
    Add = 1, // _BLEND_ADD (SRC_ALPHA, ONE)
    Mul = 2, // _BLEND_MUL (DST_COLOR, ZERO)
};

// Blind screen-space blending queues (0=ADD, 1=MIX, 2=MUL)
// SRC: ChromeEngine2.c:154244-154520 (CFXBlindManager), JavaChromeEngine/FX.java:166-169
enum class FxBlindBlendType : int32_t {
    Add = 0,
    Mix = 1,
    Mul = 2,
};

// Particle types in ParticleSystem (0 = none/trail-only before Particle(...) is called)
// SRC: JavaChromeEngine/FX.java:328-334, ChromeEngine2.c:179150-179164 (FUN_101705e0)
enum class FxParticleType : int32_t {
    None      = 0, // no Particle(...) declared (e.g. trail-only sparks in FXMetalAmmo)
    Quad      = 1, // _PARTICLE_QUAD
    Mesh      = 2, // _PARTICLE_MESH
    PieceMesh = 3, // _PARTICLE_PIECE_MESH
};

// Trace definition kinds matching original ChromeEngine2 type tags
// SRC: ChromeEngine2.c:173134-173165 (FUN_101630c0: 0xA004, 0xA028, 0xA02B)
enum class FxTraceKind : uint32_t {
    Plain     = 0xA004u, // FX.Trace
    Clipped   = 0xA028u, // FX.TraceClipped
    Projected = 0xA02Bu, // FX.TraceProjected
};

// RuntimeFxQuad flags bitmask
// SRC: ChromeEngine2.c:173517-173680 (CFXManager::FlushQuads)
constexpr uint8_t kFxQuadFlagDepthTestDisable = 0x01u;
constexpr uint8_t kFxQuadFlagNoFog            = 0x02u;
constexpr uint8_t kFxQuadFlagScreenSpace2D    = 0x04u;
constexpr uint8_t kFxQuadFlagAlwaysOnTop      = 0x08u; // Attached to EFlags._ALWAYS_ON_TOP object (FPP weapon muzzle flash)

// Animation channel mode for FX keyframe evaluation
// SRC: ChromeEngine2.c:159890-159960 (FUN_10143490), 165180-165350 (FUN_101497a0)
enum class FxChannelMode : uint8_t {
    StaticOrAnim = 0, // Position(), Size(), Rotation(), Alpha(), Scale(), Offset(), BlindColor(), LightColor()
    Random       = 1, // RandomPosition(), RandomSize(), RandomRotation(), RandomAlpha()
    RandomAnim   = 2, // RandomAnimPosition(), RandomAnimSize(), RandomAnimRotation(), RandomAnimAlpha()
};

// Single texture animation frame rectangle (stored in pixel coords from FXTexture.Rect/MultiRect,
// converted to normalized UV [0..1] via texWidth/texHeight)
// SRC: ChromeEngine2.c:187822 (FUN_1017c240), JavaChromeEngine/FXTexture.java:20-37
struct FxTexRect {
    int32_t minX = 0;
    int32_t minY = 0;
    int32_t maxX = 0;
    int32_t maxY = 0;
    bool isPixelCoords = false;

    void ComputeUv(uint32_t texW, uint32_t texH, float& u1, float& v1, float& u2, float& v2) const {
        if (!isPixelCoords || texW == 0 || texH == 0) {
            u1 = 0.0f;
            v1 = 0.0f;
            u2 = 1.0f;
            v2 = 1.0f;
            return;
        }
        const float invW = 1.0f / static_cast<float>(texW);
        const float invH = 1.0f / static_cast<float>(texH);
        u1 = std::clamp(static_cast<float>(minX) * invW, 0.0f, 1.0f);
        v1 = std::clamp(static_cast<float>(minY) * invH, 0.0f, 1.0f);
        u2 = std::clamp(static_cast<float>(maxX) * invW, 0.0f, 1.0f);
        v2 = std::clamp(static_cast<float>(maxY) * invH, 0.0f, 1.0f);
    }
};

// In-memory FXTexture template (x86 counterpart: CFXGlobalManager+0x28 entry)
// SRC: JavaChromeEngine/FXTexture.java:1-38, ChromeEngine2.c:165980-166100
struct RuntimeFxTextureDef {
    std::string name;
    std::string filePath;
    bool highQuality = false;
    uint32_t cachedTexWidth = 0;
    uint32_t cachedTexHeight = 0;
    bool dimsResolved = false; // prevents repeated disk lookups on missing textures
    std::vector<FxTexRect> frames;
};

// Dynamic string field reference for *Dyn methods (evaluated from Java target object via JNI)
// SRC: ChromeEngine2.c:165180-165350 (FUN_101497a0 / FUN_100a0630)
struct FxDynScalar {
    float value = 0.0f;
    std::string dynField;
    bool isDyn = false;
};

struct FxDynInt {
    int32_t value = 0;
    std::string dynField;
    bool isDyn = false;
};

struct FxDynString {
    std::string value;
    std::string dynField;
    bool isDyn = false;
};

struct FxDynVec3 {
    float value[3] = {0.0f, 0.0f, 0.0f};
    std::string dynFields[3];
    bool isDyn = false;
};

// Generic keyframe / random / dynamic value channel (1..4 float components)
// SRC: ChromeEngine2.c:159890-159960 (FUN_10143490), 165180-165350 (FUN_101497a0)
template <size_t N>
struct RuntimeFxAnimChannel {
    struct Key {
        std::array<float, N> val{};
        std::array<std::string, N> dynFields{};
        bool isDyn = false;
    };

    FxChannelMode mode = FxChannelMode::StaticOrAnim;
    std::vector<Key> keys;

    bool Empty() const { return keys.empty(); }

    void AddValue(const std::array<float, N>& v) {
        Key k{};
        k.val = v;
        k.isDyn = false;
        keys.push_back(std::move(k));
    }

    void AddDyn(const std::array<std::string, N>& fields) {
        Key k{};
        k.dynFields = fields;
        k.isDyn = true;
        keys.push_back(std::move(k));
    }
};

// Linear keyframe interpolation matching FUN_10143490: pos = t * (N - 1), lerp(keys[idx], keys[idx+1], frac)
// SRC: ChromeEngine2.c:159890-159960 (FUN_10143490)
template <size_t N>
inline std::array<float, N> EvaluateLinearKeys(const std::vector<std::array<float, N>>& keys, float t) {
    std::array<float, N> out{};
    if (keys.empty()) {
        return out;
    }
    if (keys.size() == 1) {
        return keys[0];
    }
    const float tc = std::clamp(t, 0.0f, 1.0f);
    const float scaled = tc * static_cast<float>(keys.size() - 1);
    const size_t idx0 = static_cast<size_t>(std::floor(scaled));
    const size_t idx1 = std::min(idx0 + 1, keys.size() - 1);
    const float frac = scaled - static_cast<float>(idx0);
    for (size_t i = 0; i < N; ++i) {
        out[i] = keys[idx0][i] + (keys[idx1][i] - keys[idx0][i]) * frac;
    }
    return out;
}

// Explosion / quad billboard sub-effect definition (used in Sequence, LensFlare, ParticleQuad, Trace)
// SRC: ChromeEngine2.c:165510-165750 (CFXExplObject), JavaChromeEngine/FX.java:14-184
struct RuntimeFxExplDef {
    std::vector<std::string> textureNames;
    float delayMs = 0.0f;
    FxDynScalar durationMs{1000.0f, {}, false};
    FxDynScalar repeatMs{0.0f, {}, false};
    float textureRepeat = 1.0f;
    FxDynInt blendMode{static_cast<int32_t>(FxBlendMode::Mix), {}, false};
    uint8_t drawPriority = static_cast<uint8_t>(FxDrawPriority::Sequences);
    FxDynInt symCoords{1, {}, false};
    FxDynInt towardsToCamera{1, {}, false};
    bool depthTestDisable = false;
    bool noFog = false;
    float randomRotationFactorMin = 1.0f;
    float randomRotationFactorMax = 1.0f;

    RuntimeFxAnimChannel<3> position;
    RuntimeFxAnimChannel<3> offset;
    RuntimeFxAnimChannel<3> rotation;
    RuntimeFxAnimChannel<2> size;
    RuntimeFxAnimChannel<1> alpha;
};

// 3D Mesh sub-effect definition inside Sequence or ParticleSystem
// SRC: JavaChromeEngine/FX.java:337-357
struct RuntimeFxMeshDef {
    float delayMs = 0.0f;
    FxDynString meshFile;
    FxDynScalar durationMs{1000.0f, {}, false};
    FxDynScalar repeatMs{0.0f, {}, false};
    float meshPieces[3] = {1.0f, 1.0f, 1.0f};
    RuntimeFxAnimChannel<3> position;
    RuntimeFxAnimChannel<3> rotation;
    RuntimeFxAnimChannel<3> scale;
    RuntimeFxAnimChannel<1> alpha;
};

// Dynamic Light sub-effect definition (stored in registry for Stage 9.4 Vulkan dynamic lights)
// SRC: JavaChromeEngine/FX.java:36-38, 152-158, docs/re/RE-031-fx-and-particles.md §3.1
struct RuntimeFxLightDef {
    float delayMs = 0.0f;
    FxDynScalar durationMs{1000.0f, {}, false};
    FxDynScalar repeatMs{0.0f, {}, false};
    FxDynScalar range{500.0f, {}, false};
    RuntimeFxAnimChannel<3> position;
    RuntimeFxAnimChannel<3> color;
};

// Nested ExecuteFX / ExecuteFXTrace trigger inside Sequence
// SRC: JavaChromeEngine/FX.java:185-196
struct RuntimeFxSubExecDef {
    float delayMs = 0.0f;
    bool isTrace = false;
    FxDynString targetName;
};

// Sequence FX template (x86 counterpart: CFXGlobalManager+0x18 entry)
// SRC: ChromeEngine2.c:173008-173090 (CFXManager::ExecuteSeq)
struct RuntimeFxSequenceDef {
    std::string name;
    FxDynScalar seqDurationMs{0.0f, {}, false};
    std::vector<RuntimeFxExplDef> expls;
    std::vector<RuntimeFxMeshDef> meshes;
    std::vector<RuntimeFxLightDef> lights;
    std::vector<RuntimeFxSubExecDef> subExecs;
};

// ParticleSystem FX template (x86 counterpart: CFXGlobalManager+0x04 entry)
// SRC: ChromeEngine2.c:177920-178080, 179405-179725 (CFXParticleSystem), JavaChromeEngine/FX.java:250-335
struct RuntimeFxParticleSystemDef {
    std::string name;
    FxDynScalar emiterSizeX{0.0f, {}, false};
    FxDynScalar emiterSizeY{0.0f, {}, false};
    FxDynScalar emiterLifeTimeMs{1000.0f, {}, false};
    FxDynInt emiterParticleCount{10, {}, false};
    FxDynInt emiterContinuous{0, {}, false};

    // Default 0 (None) until Particle(...) is called (FUN_101705e0 returns NULL -> this+0xa0 == 0)
    // SRC: ChromeEngine2.c:179150-179164 (FUN_101705e0), 177665-177673 (FUN_1016dc30)
    FxParticleType particleType = FxParticleType::None;
    FxDynScalar particleLifeTimeMs{1000.0f, {}, false};
    FxDynScalar dirVariationX{0.0f, {}, false};
    FxDynScalar dirVariationY{0.0f, {}, false};
    FxDynScalar massKg{1.0f, {}, false};
    FxDynScalar velocityMin{0.0f, {}, false};
    FxDynScalar velocityMax{0.0f, {}, false};
    bool hasRandomVelocity = false;
    FxDynVec3 force{{0.0f, 0.0f, 0.0f}, {}, false};

    FxDynString traceName;
    int32_t traceLinkToObject = 0;
    // SRC: ChromeEngine2.c:178887 (CFXParticleSystemDef ctor: param_1[0x22] = 4, +0x88 traceEvery default = 4)
    int32_t traceEvery = 4;
    int32_t reflectionTraceEvery = 0;
    float reflectionSpeedAttenuation = 0.5f;

    int32_t trailLength = 0;
    float trailWidth = 0.0f;
    std::string trailTexture;
    int32_t trailBlendMode = static_cast<int32_t>(FxBlendMode::Mix);
    float trailLengthenSpeed = 1.0f;

    bool hasTail = false;
    FxDynScalar tailRepeatMs{100.0f, {}, false};
    RuntimeFxExplDef tailExplDef;

    RuntimeFxExplDef particleExplDef;
    RuntimeFxMeshDef particleMeshDef;
};

// Trace FX template (x86 counterpart: CFXGlobalManager+0x10 entry)
// SRC: ChromeEngine2.c:173095-173168 (CFXManager::ExecuteTrace)
struct RuntimeFxTraceDef {
    std::string name;
    FxTraceKind kind = FxTraceKind::Plain;
    RuntimeFxExplDef explDef;
};

// Blind FX template (x86 counterpart: CFXGlobalManager+0x0C entry)
// SRC: ChromeEngine2.c:154244-154520 (CFXBlindManager), 173255-173296
struct RuntimeFxBlindDef {
    std::string name;
    FxBlindBlendType blendType = FxBlindBlendType::Add;
    bool renderLast = false;
    FxDynScalar durationMs{1000.0f, {}, false};
    RuntimeFxAnimChannel<4> blindColor;
};

// LensFlare FX template (x86 counterpart: CFXGlobalManager+0x20 entry)
// SRC: ChromeEngine2.c:171158-171460 (CFXLensFlareObject), JavaChromeEngine/FX.java:363-434
struct RuntimeFxLensFlareDef {
    std::string name;
    std::string textureName;
    RuntimeFxAnimChannel<3> position;
    int32_t lensCount = 1;
    float fadeInMs = 200.0f;
    float fadeOutMs = 200.0f;
    float range = 10000.0f;
    float attenuationRange = 0.0f;
    float lensSize = 0.1f;
    float lensSizeAdd = 0.0f;
    std::string firstLenTexture;
    float firstLenSize = 0.0f;
    bool noRaytrace = false;
    std::optional<RuntimeFxExplDef> glowExpl;
};

// Rain / Snow FX template (x86 counterpart: CFXGlobalManager+0x08 entry)
// SRC: ChromeEngine2.c:180650-180800, 182475-182640 (CFXRainManager/CFXRainObject)
struct RuntimeFxRainDef {
    std::string name;
    std::string textureName;
    FxRainMode rainType = FxRainMode::SquareSprites;
    FxDynInt capacity{1000, {}, false};
    FxDynScalar density{100.0f, {}, false};
    FxDynVec3 direction{{0.0f, -1.0f, 0.0f}, {}, false};
    FxDynScalar dirVariationAngle{0.0f, {}, false};
    FxDynScalar minVelocity{200.0f, {}, false};
    FxDynScalar maxVelocity{400.0f, {}, false};
    FxDynScalar turbulencySpeed{0.0f, {}, false};
    FxDynScalar turbulencyAmplitude{0.0f, {}, false};
    FxDynScalar cubeSize{1000.0f, {}, false};
    float dropSizeX = 10.0f;
    float dropSizeY = 10.0f;
    float alpha = 1.0f;
    float fadeDistanceStart = 0.0f;
    std::string waterSplashFx;
    std::string concreteSplashFx;
    float splashProbability = 0.0f;
    bool sortDrops = false;
    float dropRotMin = 0.0f;
    float dropRotMax = 0.0f;
    int32_t texFramesX = 1;
    int32_t texFramesY = 1;
};

// Output quad emitted by RuntimeFxManager::CollectQuads to Vulkan renderer
// SRC: ChromeEngine2.c:165690-165735 (CFXExplObject::Render), 173517-173680 (CFXManager::FlushQuads)
struct RuntimeFxQuad {
    float pos[4][3] = {};         // 4 vertices XYZ in world space (or screen pixels when ScreenSpace2D)
    float uv[4][2] = {};          // (u1,v2), (u2,v2), (u2,v1), (u1,v1)
    uint32_t colorRgba = 0xFFFFFFFFu; // R | (G<<8) | (B<<16) | (A<<24)
    uint32_t textureId = 0;       // optional cached GPU texture handle
    uint32_t fxTexPathId = 0u;    // E11-03B: Interned FX texture ID (0 => fallback to textureFilePath)
    std::string textureFilePath;  // fallback path for non-interned external emitters (e.g. BrokenGlass)
    uint8_t drawPriority = static_cast<uint8_t>(FxDrawPriority::Sequences);
    uint8_t blendMode = static_cast<uint8_t>(FxBlendMode::Mix);
    uint8_t flags = 0;            // kFxQuadFlag*
};

} // namespace chrome::fx
