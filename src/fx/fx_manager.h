#pragma once

#include "fx/fx_registry.h"
#include "scene/collision_world.h"
#include "scene/runtime_camera.h"

#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::fx {

// Original ChromeEngine2.dll FX pool limits & spatial deduplication constants
// SRC: ChromeEngine2.c:190767 (FUN_101799b0(this, 0x200)), 190832-190835 (FUN_10181500 == 0x20),
//      179492 (FUN_101799b0(this, 0x40)), 191020-191075 (FUN_10181560: cos(0.34906584 rad), < 5.0 cm)
constexpr size_t kMaxActiveFxTraces = 512u;
constexpr size_t kMaxActiveProjectedFxTraces = 32u;
constexpr size_t kMaxActiveParticleSystems = 64u;
constexpr float  kProjectedTraceDedupCosAngle = 0.93969262f; // cos(20 deg = 0.34906584 rad)
constexpr float  kProjectedTraceDedupPosCm = 5.0f;

// Callback resolving dynamic Java fields (*Dyn) at FX spawn time
// SRC: ChromeEngine2.c:165180-165350 (FUN_101497a0 / FUN_100a0630)
struct FxDynFieldResolver {
    std::function<bool(const std::string& fieldName, float& outVal)> readFloat;
    std::function<bool(const std::string& fieldName, std::string& outStr)> readString;
};

// Callback resolving attached ControlObject (and optional mesh element) world transform
// SRC: ChromeEngine2.c:173008-173090 (CFXManager::ExecuteSeq attachment)
struct FxObjectTransform {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float right[3] = {1.0f, 0.0f, 0.0f};
    float up[3] = {0.0f, 1.0f, 0.0f};
    float forward[3] = {0.0f, 0.0f, 1.0f};
    bool alwaysOnTop = false; // EFlags._ALWAYS_ON_TOP (0x0200, FPP viewmodel)
    bool isStatic = false;    // Static .map MeshObject rendered in static scene batch (never moves)
    bool valid = false;
};

using FxTransformResolver = std::function<bool(uint32_t objectHandle,
                                               int32_t elementIndex,
                                               const std::string& elementName,
                                               FxObjectTransform& outTransform)>;

// Callback resolving pixel dimensions (width, height) of an FXTexture file for UV computation
// SRC: ChromeEngine2.c:187822 (FUN_1017c240)
using FxTextureDimResolver = std::function<bool(const std::string& filePath,
                                                uint32_t& outWidth,
                                                uint32_t& outHeight)>;

// Callback checking whether a MeshObject element is still visible (not hidden by flag 0x40, e.g. broken glass)
// SRC: ChromeEngine2.c:191130 (CFXTraceProjected element visibility check flag & 0x40)
using FxElementVisibilityResolver = std::function<bool(uint32_t objectHandle, int32_t elementIndex)>;

// Callback checking whether an attached ControlObject was visible in the current render frame (FUN_10058c50)
// SRC: ChromeEngine2.c:55313-55317 (FUN_10058c50: *(obj+0x280) == *(mod+0x344)), 190101, 192500
using FxObjectFrameVisibilityResolver = std::function<bool(uint32_t objectHandle)>;

// Callback returning a monotonic pose revision for an attached MeshObject (anim/movie/world transform)
// so CFXTraceProjectedObject skips re-skinning unchanged poses (e.g. frozen ragdolls / idle NPCs).
// SRC: ChromeEngine2.c:193367-193480 (FUN_10184900 / FUN_101849e0 bone revision cache)
using FxObjectPoseRevisionResolver = std::function<uint64_t(uint32_t objectHandle)>;

// Skinned mesh vertex & triangle input for CFXTraceProjectedObject (0xA02B / 0xA007)
// SRC: ChromeEngine2.c:191797-191940 (FUN_10182560), 193297-193480 (FUN_10184800/FUN_101849e0)
struct FxSkinnedVertex {
    float restPos[3] = {0.0f, 0.0f, 0.0f};
    float worldPos[3] = {0.0f, 0.0f, 0.0f};
    uint8_t boneIdx[2] = {0xFFu, 0xFFu};
    float weight[2] = {1.0f, 0.0f};
};

struct FxSkinnedTriangle {
    FxSkinnedVertex v[3];
};

// Collects currently-skinned world-space triangles belonging to boneElemIdx on a skinned MeshObject.
// SRC: ChromeEngine2.c:191797 (FUN_10028e40 bone face bucket), 193430-193480 (FUN_101849e0)
using FxSkinnedMeshCollector = std::function<bool(uint32_t objectHandle,
                                                  int32_t boneElemIdx,
                                                  std::vector<FxSkinnedTriangle>& outTriangles)>;

// Resolves current world-space skinning matrix M_elemWorld * M_inv_bind for a single bone element.
// SRC: ChromeEngine2.c:193430-193480 (FUN_101849e0: FUN_1002a080 * invBind)
using FxBoneSkinMatrixResolver = std::function<bool(uint32_t objectHandle,
                                                    int32_t boneElemIdx,
                                                    float outSkinWorldMat[16])>;

// Active dynamic light emitted by CFXLightObject (0xA009) inside an FX Sequence
// SRC: ChromeEngine2.c:168090-168150, 172045-172220 (FUN_10161db0 / FUN_10156190)
struct FxEvaluatedLight {
    float position[3] = {0.0f, 0.0f, 0.0f};
    float color[3] = {1.0f, 1.0f, 1.0f};
    float range = 500.0f;
};

// Pre-clipped static world-space decal triangle (CFXTraceClipObject on static world geometry).
// Cached on GPU in 25x25 m spatial cells with frustum culling; rebuilt only when StaticTraceRevision() changes.
// SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920 world AABB), 190085-190096 (FUN_101800e0 frustum cull),
//      173517-173680 (FUN_10168ab0 sort order), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.2
struct StaticFxTraceTriangle {
    float pos[3][3] = {};
    float uv[3][2] = {};
    uint32_t colorRgba = 0xFFFFFFFFu;
    uint32_t fxTexPathId = 0u; // E11-03B: Interned FX texture ID (0 => fallback to textureFilePath)
    std::string textureFilePath;
    uint8_t drawPriority = 0u;
    uint8_t blendMode = 0u;
    uint8_t flags = 0u;
    int32_t cellX = 0; // floor(centerX / 2500.0f) -> 25 m spatial frustum culling cell
    int32_t cellZ = 0;
};

// Builds an orthonormal basis from position and normal matching CFXManager::MakeMatrixFromPosNormal.
// Fallback Up=(1,0,0) when |dot(Up, N)| > 0.997.
// SRC: ChromeEngine2.c:173308-173358 (FUN_10163670)
void MakeBasisFromNormal(const float normal[3],
                         float outRight[3],
                         float outUp[3],
                         float outForward[3]);

// Live FX instance manager per level/module (x86 counterpart: CFXManager, CFXBlindManager,
// CFXRainManager, CFXTerrainTraceManager).
// SRC: ChromeEngine2.c:172750-173680 (CFXManager), 154244-154520 (CFXBlindManager),
//      180650-182640 (CFXRainManager), 185970-186280 (CFXTerrainTraceManager)
class RuntimeFxManager {
public:
    explicit RuntimeFxManager(RuntimeFxRegistry* registry = nullptr);

    void SetRegistry(RuntimeFxRegistry* registry) { registry_ = registry; }
    RuntimeFxRegistry* Registry() const { return registry_; }
    void SetTextureDimResolver(FxTextureDimResolver resolver) { texDimResolver_ = std::move(resolver); }
    void SetTransformResolver(FxTransformResolver resolver) { defaultTransformResolver_ = std::move(resolver); }
    void SetElementVisibilityResolver(FxElementVisibilityResolver resolver) { elemVisibilityResolver_ = std::move(resolver); }
    void SetObjectFrameVisibilityResolver(FxObjectFrameVisibilityResolver resolver) { objectFrameVisibilityResolver_ = std::move(resolver); }
    void SetObjectPoseRevisionResolver(FxObjectPoseRevisionResolver resolver) { objectPoseRevisionResolver_ = std::move(resolver); }
    void SetSkinnedMeshCollector(FxSkinnedMeshCollector collector) { skinnedMeshCollector_ = std::move(collector); }
    void SetBoneSkinMatrixResolver(FxBoneSkinMatrixResolver resolver) { boneSkinMatrixResolver_ = std::move(resolver); }

    // Interns FX texture paths into compact uint32_t IDs (0 = empty) for zero-allocation quad sorting & O(1) GPU lookup.
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.1
    uint32_t InternTexturePath(const std::string& path) const;
    const std::string& GetInternedTexturePath(uint32_t id) const;
    size_t InternedTexturePathCount() const { return internedTexPaths_.size(); }

    // Clears all active runtime instances on level unload/reload while preserving global registry.
    // SRC: docs/re/RE-031-fx-and-particles.md §5
    void ClearActiveInstances();

    // ------------------------------------------------------------------------
    // Spawning & Lifetime Management (stable 32-bit int32_t IDs; -1 on error)
    // ------------------------------------------------------------------------
    int32_t ExecuteFX(const std::string& seqName,
                      const float pos[3],
                      const float* normal,
                      uint32_t attachObjHandle = 0,
                      int32_t attachElemIdx = -1,
                      const std::string& attachElemName = {},
                      const FxDynFieldResolver* dynResolver = nullptr);
    bool DeleteFXSequence(int32_t id);
    void RelinkFX(uint32_t fromObjHandle, uint32_t toObjHandle);
    void DeleteAttachedFXes(uint32_t objHandle);

    int32_t ExecuteParticleSystem(const std::string& psName,
                                  const float pos[3],
                                  const float normal[3],
                                  const float* extraVel = nullptr,
                                  const float* extraForce = nullptr,
                                  uint32_t attachObjHandle = 0,
                                  int32_t attachElemIdx = -1,
                                  const std::string& attachElemName = {},
                                  const FxDynFieldResolver* dynResolver = nullptr);

    int32_t ExecuteFXTrace(const std::string& traceName,
                           const float pos[3],
                           const float normal[3],
                           uint32_t attachObjHandle = 0,
                           int32_t attachElemIdx = -1,
                           const std::string& attachElemName = {},
                           const FxDynFieldResolver* dynResolver = nullptr,
                           const chrome::scene::RuntimeCollisionWorld* collision = nullptr,
                           const chrome::scene::RuntimeTerrainSampler* terrain = nullptr,
                           int32_t projectedBoneElemIdx = -1,
                           int32_t onlyCollisionInstIdx = -1);
    bool DeleteFXTrace(int32_t id);

    int32_t ExecuteFXLensFlare(const std::string& flareName,
                               const float pos[3],
                               uint32_t attachObjHandle = 0,
                               int32_t attachElemIdx = -1,
                               const std::string& attachElemName = {},
                               const FxDynFieldResolver* dynResolver = nullptr);
    bool DeleteFXLensFlare(int32_t id);

    int32_t ExecuteFXBlind(const std::string& blindName,
                           float delaySec,
                           const FxDynFieldResolver* dynResolver = nullptr);
    bool DeleteFXBlind(int32_t id);

    // ------------------------------------------------------------------------
    // Terrain Traces (tire tracks / skid marks on terrain)
    // SRC: ChromeEngine2.c:185970-186280 (CFXTerrainTraceManager)
    // ------------------------------------------------------------------------
    int32_t TerrainTraceBegin(const std::string& texName, float width, float fadeTimeSec);
    void TerrainTraceEnd(int32_t id);
    void TerrainTraceAddPoint(int32_t id, const float pos[3]);
    void TerrainTraceClearAll();
    void TerrainTraceSetWidth(int32_t id, float width);
    void TerrainTraceSetColor(int32_t id, float r, float g, float b, float a);
    void TerrainTraceSetURemap(int32_t id, float uRemap);
    void TerrainTraceSetVRemap(int32_t id, float vRemap);
    void TerrainTraceSetCapacity(int32_t capacity);
    int32_t TerrainTraceGetCapacity() const { return terrainTraceCapacity_; }
    void TerrainTraceSetPolygonOffset(float offset) { terrainTracePolygonOffset_ = offset; }
    float TerrainTraceGetPolygonOffset() const { return terrainTracePolygonOffset_; }

    // ------------------------------------------------------------------------
    // Rain / Weather System (CFXRainManager)
    // SRC: ChromeEngine2.c:180650-182640
    // ------------------------------------------------------------------------
    void AddRain(const std::string& rainName);
    void StartRain(const std::string& rainName);
    void StopRain(const std::string& rainName);
    float RainHMapGetHeight(float x, float z, const chrome::scene::RuntimeTerrainSampler* terrain) const;
    float RainHMapGetMinimalHeight(float x0, float z0, float x1, float z1,
                                   const chrome::scene::RuntimeTerrainSampler* terrain) const;

    void RainSetSortDrops(const std::string& name, bool sort);
    void RainSetMinVelocity(const std::string& name, double v);
    void RainSetMaxVelocity(const std::string& name, double v);
    void RainSetMaterial(const std::string& name, const std::string& mat);
    void RainSetDrawMode(const std::string& name, int32_t mode);
    void RainSetTextureFrames(const std::string& name, int32_t fx, int32_t fy);
    void RainSetFadeDistanceStart(const std::string& name, double dist);
    void RainSetDensity(const std::string& name, double density);
    void RainSetCapacity(const std::string& name, int32_t cap);
    void RainSetTurbulencySpeed(const std::string& name, double speed);
    void RainSetTurbulencyAmplitude(const std::string& name, double amp);
    void RainSetSplashProbability(const std::string& name, double prob);
    void RainSetDirVariationAngle(const std::string& name, double angle);
    void RainSetDirection(const std::string& name, const float dir[3]);
    void RainSetAlpha(const std::string& name, double alpha);
    void RainSetDropSize(const std::string& name, double sx, double sy);
    void RainSetCubeSize(const std::string& name, double size);
    void RainSetWaterSplash(const std::string& name, const std::string& fxName);
    void RainSetConcreteSplash(const std::string& name, const std::string& fxName);
    void RainSetDropsRotation(const std::string& name, double rMin, double rMax);

    // ------------------------------------------------------------------------
    // Per-Frame Simulation & Quad Collection
    // ------------------------------------------------------------------------
    void Update(float dtSec,
                const float cameraPos[3],
                float levelTimeSec,
                const chrome::scene::RuntimeTerrainSampler* terrain = nullptr,
                const chrome::scene::RuntimeCollisionWorld* collision = nullptr,
                const FxTransformResolver& transformResolver = nullptr);

    // Refreshes world transforms of all attached FX instances right before rendering
    // (matches on-demand CFXObject::GetWorldMatrix FUN_10162210 during Render).
    // SRC: ChromeEngine2.c:172319-172395 (FUN_10162210)
    void SyncAttachedTransforms();

    void CollectQuads(const float cameraPos[3],
                      const float camRight[3],
                      const float camUp[3],
                      const float camForward[3],
                      const float viewProj[16],
                      float viewportW,
                      float viewportH,
                      std::vector<RuntimeFxQuad>& outQuads,
                      float halfFovXRad = 0.65f) const;

    // E11-03: Static world-space trace GPU cache API (CFXTraceClipObject on static geometry).
    // StaticTraceRevision() increments ONLY when a static trace is added, removed, expires, or fades/animates.
    // SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920), 190085-190096 (FUN_101800e0), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.2
    uint64_t StaticTraceRevision() const { return staticTraceRevision_; }
    void CollectStaticTraceTriangles(std::vector<StaticFxTraceTriangle>& outTris) const;
    size_t ActiveStaticTraceCount() const;

    // Collects active dynamic lights from running FX Sequences (CFXLightObject 0xA009)
    // SRC: ChromeEngine2.c:168090-168150, 172045-172220 (FUN_10161db0 / FUN_10156190)
    void CollectActiveLights(std::vector<FxEvaluatedLight>& outLights) const;

    // Diagnostic counters (used by CLI tests and telemetry)
    size_t ActiveSequenceCount() const { return sequences_.size(); }
    size_t ActiveParticleSystemCount() const { return particleSystems_.size(); }
    size_t ActiveParticleCount() const;
    size_t ActiveTraceCount() const { return traces_.size(); }
    size_t ActiveLensFlareCount() const { return lensFlares_.size(); }
    size_t ActiveBlindCount() const { return blinds_.size(); }
    size_t ActiveRainCount() const;
    size_t ActiveRainDropCount() const;
    size_t ActiveTerrainTraceCount() const { return terrainTraces_.size(); }

    // Inspection helpers for CLI verification
    bool GetFirstParticleSystemSample(float outPos[3], float outVel[3]) const;
    bool GetLensFlareInfo(int32_t id, int32_t& outLensCount, bool& outHasGlowExpl, float& outFadeAlpha) const;
    bool GetBlindInfo(int32_t id, FxBlindBlendType& outBlendType, float& outElapsedMs) const;

private:
    struct EvaluatedExpl {
        std::string textureName;
        float delayMs = 0.0f;
        float durationMs = 1000.0f;
        float repeatMs = 0.0f;
        float textureRepeat = 1.0f;
        uint8_t blendMode = 0;
        uint8_t drawPriority = static_cast<uint8_t>(FxDrawPriority::Sequences);
        bool symCoords = true;
        bool towardsToCamera = true;
        bool depthTestDisable = false;
        bool noFog = false;

        std::vector<std::array<float, 3>> posKeys;
        std::vector<std::array<float, 3>> offsetKeys;
        std::vector<std::array<float, 3>> rotKeys;
        std::vector<std::array<float, 2>> sizeKeys;
        std::vector<std::array<float, 1>> alphaKeys;
    };

    struct ActiveSubExec {
        float delayMs = 0.0f;
        bool isTrace = false;
        bool triggered = false;
        std::string targetName;
    };

    // Evaluated CFXLightObject (0xA009) inside an FX Sequence
    // SRC: ChromeEngine2.c:168090-168150, 172045-172220
    struct EvaluatedLight {
        float delayMs = 0.0f;
        float durationMs = 1000.0f;
        float repeatMs = 0.0f;
        float range = 500.0f;
        std::vector<std::array<float, 3>> posKeys;
        std::vector<std::array<float, 3>> colorKeys;
    };

    struct ActiveSequence {
        int32_t id = -1;
        float elapsedMs = 0.0f;
        float totalDurationMs = 1000.0f;
        float localPos[3] = {0.0f, 0.0f, 0.0f};
        float localRight[3] = {1.0f, 0.0f, 0.0f};
        float localUp[3] = {0.0f, 1.0f, 0.0f};
        float localForward[3] = {0.0f, 0.0f, 1.0f};
        float worldPos[3] = {0.0f, 0.0f, 0.0f};
        float basisRight[3] = {1.0f, 0.0f, 0.0f};
        float basisUp[3] = {0.0f, 1.0f, 0.0f};
        float basisForward[3] = {0.0f, 0.0f, 1.0f};
        uint32_t attachObjHandle = 0;
        int32_t attachElemIdx = -1;
        std::string attachElemName;
        bool alwaysOnTop = false;
        std::vector<EvaluatedExpl> expls;
        std::vector<EvaluatedLight> lights;
        std::vector<ActiveSubExec> subExecs;
    };

    struct LiveParticle {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float vel[3] = {0.0f, 0.0f, 0.0f};
        float ageMs = 0.0f;
        float lifeMs = 1000.0f;
        float tailAccumMs = 0.0f;
        int32_t bounceCount = 0;
        bool alive = true;
        EvaluatedExpl expl;
        std::vector<std::array<float, 3>> trailPoints;
    };

    struct ActiveParticleSystem {
        int32_t id = -1;
        std::string defName;
        float elapsedMs = 0.0f;
        float emiterLifeMs = 1000.0f;
        int32_t particleCount = 10;
        bool continuous = false;
        float spawnAccum = 0.0f;
        int32_t spawnedTotal = 0;

        float emiterSizeX = 0.0f;
        float emiterSizeY = 0.0f;
        float particleLifeMs = 1000.0f;
        float dirVarXDeg = 0.0f;
        float dirVarYDeg = 0.0f;
        float massKg = 1.0f;
        float velMin = 0.0f;
        float velMax = 0.0f;
        float force[3] = {0.0f, 0.0f, 0.0f};
        float extraVel[3] = {0.0f, 0.0f, 0.0f};

        std::string traceName;
        int32_t traceLinkToObject = 0; // SRC: ChromeEngine2.c:178065 (FUN_10144e30 -> FUN_101708e0 +0x198), FXBlood.java:131
        int32_t traceEvery = 0;
        int32_t reflectionTraceEvery = 0;
        float reflectionSpeedAtten = 0.5f;

        int32_t trailLength = 0;
        float trailWidth = 0.0f;
        std::string trailTexture;
        uint8_t trailBlendMode = 0;

        bool hasTail = false;
        float tailRepeatMs = 100.0f;
        RuntimeFxExplDef tailExplDef;
        // SRC: ChromeEngine2.c:179150-179164 (FUN_101705e0), 177665-177673 (FUN_1016dc30)
        FxParticleType particleType = FxParticleType::None;
        RuntimeFxExplDef particleExplDef;

        float localPos[3] = {0.0f, 0.0f, 0.0f};
        float localRight[3] = {1.0f, 0.0f, 0.0f};
        float localUp[3] = {0.0f, 1.0f, 0.0f};
        float localForward[3] = {0.0f, 0.0f, 1.0f};
        float worldPos[3] = {0.0f, 0.0f, 0.0f};
        float basisRight[3] = {1.0f, 0.0f, 0.0f};
        float basisUp[3] = {0.0f, 1.0f, 0.0f};
        float basisForward[3] = {0.0f, 0.0f, 1.0f};
        uint32_t attachObjHandle = 0;
        int32_t attachElemIdx = -1;
        std::string attachElemName;
        bool alwaysOnTop = false;

        std::vector<LiveParticle> particles;
    };

    // Pre-clipped triangle (stored as degenerate quad) for CFXTraceClipped / CFXTerrainTraceProjected
    // SRC: ChromeEngine2.c:189750-190320 (CFXTraceClipObject), 194183-194510 (CFXTerrainTraceProjectedObject)
    struct ProjectedTraceTri {
        float pos[3][3] = {};
        float uv[3][2] = {};
    };

    // Dynamically re-skinned clipped triangle for CFXTraceProjectedObject (0xA02B / 0xA007)
    // SRC: ChromeEngine2.c:191541-192600 (FUN_10182250/2560/3690/39e0), 193297-193480 (FUN_10184800/49e0)
    struct ProjectedSkinnedTri {
        FxSkinnedVertex srcVerts[3];
        float bary[3][3] = {}; // barycentric weights of each clipped vertex within srcVerts[0..2]
        float uv[3][2] = {};
    };

    struct ActiveTrace {
        int32_t id = -1;
        FxTraceKind kind = FxTraceKind::Plain;
        bool isProjectedMeshTrace = false; // CFXTraceProjectedObject (0xA007) on skinned mesh
        bool clippedInAttachLocalSpace = false; // CFXTraceClipObject attached to moving object (ChromeEngine2.c:190160-190190)
        // E11-03: Static world-space clipped trace cached in static GPU buffer (FUN_1017e920 / FUN_101800e0)
        // SRC: ChromeEngine2.c:188985-189130, 190085-190096, docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.2
        bool isStaticWorldTrace = false;
        float worldAabbMin[3] = {0.0f, 0.0f, 0.0f};
        float worldAabbMax[3] = {0.0f, 0.0f, 0.0f};
        uint8_t lastBakedAlphaBucket = 0xFFu; // curAlphaU8 >> 4 (16 discrete fade buckets, E11-03B)
        uint16_t lastBakedTexFrame = 0u;
        // Spatial deduplication parameters for CFXTraceProjectedObject (FUN_10181560: cos 20 deg, 5 cm)
        // SRC: ChromeEngine2.c:190868-190872, 191020-191075
        float dedupDir[3] = {0.0f, 0.0f, 1.0f};
        float dedupPos[3] = {0.0f, 0.0f, 0.0f};
        // Skinned / attached trace world-space vertex & AABB cache (FUN_10184900 / FUN_101849e0)
        // SRC: ChromeEngine2.c:193367-193480, 190105, 192638
        mutable uint64_t cachedPoseRevision = 0xFFFFFFFFFFFFFFFFull;
        mutable std::vector<std::array<float, 9>> cachedSkinnedTriPos;
        mutable float cachedWorldAabbMin[3] = {0.0f, 0.0f, 0.0f};
        mutable float cachedWorldAabbMax[3] = {0.0f, 0.0f, 0.0f};
        mutable bool hasCachedSkinnedPose = false;
        mutable float cachedAttachOrigin[3] = {0.0f, 0.0f, 0.0f};
        mutable float cachedAttachRight[3] = {1.0f, 0.0f, 0.0f};
        mutable float cachedAttachUp[3] = {0.0f, 1.0f, 0.0f};
        mutable float cachedAttachForward[3] = {0.0f, 0.0f, 1.0f};
        mutable std::vector<std::array<float, 9>> cachedAttachedWorldTriPos;
        mutable bool hasCachedAttachedWorld = false;
        float elapsedMs = 0.0f;
        float localPos[3] = {0.0f, 0.0f, 0.0f};
        float localRight[3] = {1.0f, 0.0f, 0.0f};
        float localUp[3] = {0.0f, 1.0f, 0.0f};
        float localForward[3] = {0.0f, 0.0f, 1.0f};
        float worldPos[3] = {0.0f, 0.0f, 0.0f};
        float normal[3] = {0.0f, 1.0f, 0.0f};
        float basisRight[3] = {1.0f, 0.0f, 0.0f};
        float basisUp[3] = {0.0f, 1.0f, 0.0f};
        float basisForward[3] = {0.0f, 0.0f, 1.0f};
        float attachOrigin[3] = {0.0f, 0.0f, 0.0f};
        float attachRight[3] = {1.0f, 0.0f, 0.0f};
        float attachUp[3] = {0.0f, 1.0f, 0.0f};
        float attachForward[3] = {0.0f, 0.0f, 1.0f};
        uint32_t attachObjHandle = 0;
        int32_t attachElemIdx = -1;
        int32_t projectedBoneElemIdx = -1;
        std::string attachElemName;
        EvaluatedExpl expl;
        std::vector<ProjectedTraceTri> projectedTris;
        std::vector<ProjectedSkinnedTri> projectedSkinnedTris;
    };

    struct ActiveLensFlare {
        int32_t id = -1;
        std::string textureName;
        std::string firstLenTexture;
        int32_t lensCount = 1;
        float fadeInMs = 200.0f;
        float fadeOutMs = 200.0f;
        float range = 10000.0f;
        float attenuationRange = 0.0f;
        float lensSize = 0.1f;
        float lensSizeAdd = 0.0f;
        float firstLenSize = 0.0f;
        bool noRaytrace = false;
        bool visible = true;
        float fadeAlpha = 0.0f;
        float distAtten = 1.0f;
        float elapsedMs = 0.0f;
        float localPos[3] = {0.0f, 0.0f, 0.0f};
        float worldPos[3] = {0.0f, 0.0f, 0.0f};
        uint32_t attachObjHandle = 0;
        int32_t attachElemIdx = -1;
        std::string attachElemName;
        std::optional<EvaluatedExpl> glowExpl;
    };

    struct ActiveBlind {
        int32_t id = -1;
        FxBlindBlendType blendType = FxBlindBlendType::Add;
        bool renderLast = false;
        float delayMs = 0.0f;
        float elapsedMs = 0.0f;
        float durationMs = 1000.0f;
        std::vector<std::array<float, 4>> colorKeys;
    };

    struct RainDrop {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float vel[3] = {0.0f, -300.0f, 0.0f};
        float phase = 0.0f;
        float rotDeg = 0.0f;
        int32_t frameIdx = 0;
    };

    struct ActiveRain {
        std::string name;
        RuntimeFxRainDef config;
        bool active = false;
        bool initialized = false;
        std::vector<RainDrop> drops;
    };

    struct TerrainTracePoint {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float ageSec = 0.0f;
    };

    struct ActiveTerrainTrace {
        int32_t id = -1;
        std::string textureFilePath;
        float width = 30.0f;
        float fadeTimeSec = 10.0f;
        float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        float uRemap = 1.0f;
        float vRemap = 1.0f;
        bool ended = false;
        std::vector<TerrainTracePoint> points;
    };

    int32_t AllocId() { return nextId_++; }
    float RandUnit();
    float RandRange(float lo, float hi);

    float EvalDynScalar(const FxDynScalar& s, const FxDynFieldResolver* r) const;
    int32_t EvalDynInt(const FxDynInt& s, const FxDynFieldResolver* r) const;
    std::string EvalDynString(const FxDynString& s, const FxDynFieldResolver* r) const;
    void EvalDynVec3(const FxDynVec3& s, const FxDynFieldResolver* r, float out[3]) const;

    template <size_t N>
    std::vector<std::array<float, N>> EvaluateChannel(const RuntimeFxAnimChannel<N>& ch,
                                                      const FxDynFieldResolver* r,
                                                      const std::array<float, N>& defaultVal,
                                                      bool isSizeChannel = false);

    EvaluatedExpl EvaluateExplDef(const RuntimeFxExplDef& def, const FxDynFieldResolver* r);
    void SpawnParticleInSystem(ActiveParticleSystem& ps);
    ActiveRain* FindOrCreateRain(const std::string& name);

    void EmitExplQuad(const EvaluatedExpl& expl,
                      float localTimeMs,
                      const float originPos[3],
                      const float basisRight[3],
                      const float basisUp[3],
                      const float basisForward[3],
                      const float cameraPos[3],
                      const float camRight[3],
                      const float camUp[3],
                      const float camForward[3],
                      float extraAlphaScale,
                      bool alwaysOnTop,
                      std::vector<RuntimeFxQuad>& outQuads) const;

    void ResolveTextureUv(const std::string& texName,
                          float animT,
                          float texRepeat,
                          uint32_t& outTexPathId,
                          float& u1, float& v1, float& u2, float& v2) const;

    // Resolves exact frame index UV and total frame count for FXTexture (CFXLensFlareObject::Render).
    // SRC: ChromeEngine2.dll:0x1015CA9C-0x1015CB57, 0x1015CCC0-0x1015CCC8
    size_t ResolveTextureUvByFrame(const std::string& texName,
                                   size_t frameIndex,
                                   uint32_t& outTexPathId,
                                   float& u1, float& v1, float& u2, float& v2) const;
    uint16_t ComputeTextureFrameIndex(const std::string& texName, float animT, float texRepeat) const;

    RuntimeFxRegistry* registry_ = nullptr;
    FxTextureDimResolver texDimResolver_;
    FxTransformResolver defaultTransformResolver_;
    FxElementVisibilityResolver elemVisibilityResolver_;
    FxObjectFrameVisibilityResolver objectFrameVisibilityResolver_;
    FxObjectPoseRevisionResolver objectPoseRevisionResolver_;
    FxSkinnedMeshCollector skinnedMeshCollector_;
    FxBoneSkinMatrixResolver boneSkinMatrixResolver_;
    mutable std::vector<std::string> internedTexPaths_;
    mutable std::unordered_map<std::string, uint32_t> texPathToId_;
    std::mt19937 rng_{0xC403E64u};
    int32_t nextId_ = 1;
    float lastLevelTimeMs_ = 0.0f;
    uint64_t staticTraceRevision_ = 1u;

    std::vector<ActiveSequence> sequences_;
    std::vector<ActiveParticleSystem> particleSystems_;
    std::vector<ActiveTrace> traces_;
    std::vector<ActiveLensFlare> lensFlares_;
    std::vector<ActiveBlind> blinds_;
    std::unordered_map<std::string, ActiveRain> rains_;
    std::vector<ActiveTerrainTrace> terrainTraces_;

    int32_t terrainTraceCapacity_ = 512;
    float terrainTracePolygonOffset_ = 1.0f;
};

} // namespace chrome::fx
