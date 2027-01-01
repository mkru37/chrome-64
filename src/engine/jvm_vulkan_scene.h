#pragma once

#include "jvm/jni_bridge.h"
#include "level/lightmap_loader.h"
#include "renderer/scene_geometry.h"
#include "renderer/vulkan_renderer.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::engine {

// Struktura wyłącznie w pamięci (Runtime*), nigdy nie zapisywana na dysk.
// Utrzymuje zasoby GPU (Vulkan) dla jednego załadowanego RuntimeModule (3D + 2D).
// SRC: ChromeEngine2.c:238800-238960 (CGame::Render -> moduły 3D + CSpriteManager 2D), RE-028
struct RuntimeModuleGpuScene {
    uint32_t moduleHandle = 0;         // RuntimeHandleTable handle (jint ThisID)
    bool staticSceneUploaded = false;
    size_t uploadedTreeCount = 0;      // RE-037: incremental upload for dynamic Module::AddTree

    // Statyczna geometria z .map (teren .height, skybox CSky, statyczne MeshObject bez instancji JVM, lightmapy)
    std::vector<uint32_t> ownedGpuMeshes;
    std::vector<uint32_t> ownedGpuTextures;
    std::vector<uint32_t> ownedMaterialBindings;
    std::unordered_map<std::string, uint32_t> sceneTexPathToHandle;
    // Cache descriptor setów (albedo, detail, lightmap) -> Vulkan material binding
    // SRC: ChromeEngine2.c:291560-291850 (CMaterialMgr::LoadMaterial caches & shares materials)
    std::unordered_map<uint64_t, uint32_t> materialBindingCache;
    std::vector<chrome::renderer::VulkanDrawItem> staticDrawItems;
    // Terrain horizon draw item (CTerrain::RenderHorizon FUN_1002f160/FUN_1002f1a0; gated by mod.terrainHorizonEnabled)
    chrome::renderer::VulkanDrawItem horizonDrawItem{};
    bool hasHorizonDrawItem = false;

    // E11-03: GeoMipMap terrain LOD metadata (CMipMapTerrainBlock: 6 LODs x 16 stitch masks)
    // SRC: ChromeEngine2.c:32042-32870, 35261-35470, docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.3
    std::vector<chrome::renderer::TerrainSectorRange> terrainSectors;
    chrome::renderer::TerrainLodIndexRange terrainLodPatterns[6][16]{};
    uint32_t terrainSectorsX = 0;
    uint32_t terrainSectorsZ = 0;
    std::vector<size_t> terrainStaticDrawIndices; // indices into staticDrawItems corresponding to terrainSectors

    // E11-03: Spatial Static Batching cells (60x60 m) for trees with per-cell .3da LOD selection
    // SRC: ChromeEngine2.c:46450-46736 (CTrees spatial grid + LOD), 49495 (param_64), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.3
    struct StaticTreeBatchCell {
        float center[3] = {0.0f, 0.0f, 0.0f};
        float aabbMin[3] = {0.0f, 0.0f, 0.0f};
        float aabbMax[3] = {0.0f, 0.0f, 0.0f};
        float avgTreeRadius = 500.0f;
        float lodFactor = 0.3f; // CTrees+0x20e0 (ChromeEngine2.c:45180)
        uint32_t lodCount = 1u; // Available LOD levels from .3da (1..3)
        std::vector<chrome::renderer::VulkanDrawItem> lodItems[3];
    };
    std::vector<StaticTreeBatchCell> batchedTreeCells;

    // Współdzielona geometria GPU dla nie-skinowanych submeshy per meshAssetId (.3da)
    // SRC: ChromeEngine2.c:289222-289310 (FUN_1021c730: CFile3DAMgr::LoadFile shares CFile3DA across CMesh instances)
    struct SharedAssetSubmesh {
        uint32_t gpuMeshHandle = 0; // non-zero for shared static submeshes (owned by ownedGpuMeshes)
        uint32_t elementIndex = 0;
        uint32_t surfaceIndex = 0;
        bool isSkinned = false;
        bool hasRigidAnim = false;
        std::string materialName;
        std::vector<chrome::renderer::GpuVertex3D> baseVertices; // only for skinned submeshes
        std::vector<uint32_t> indices;                           // only for skinned submeshes
        float objectLocalMaxExtent = 0.0f;                       // whole-object AABB max extent (FUN_1001a8e0 / FUN_10058e50)
        float objectLocalCenter[3] = {0.0f, 0.0f, 0.0f};         // whole-object local AABB center (FUN_10058e50)
        float objectLocalHalf[3] = {0.0f, 0.0f, 0.0f};           // whole-object local AABB half-extents (FUN_10058e50)
        bool hasObjectLocalAabb = false;
    };
    std::unordered_map<uint32_t, std::vector<SharedAssetSubmesh>> sharedAssetMeshes;
    // RE-037: Element-local shared submeshes for static .3da meshes that receive procedural rotation / element overrides
    // SRC: ChromeEngine2.c:62263-62407 (FUN_1007f300, FUN_1007f4e0)
    std::unordered_map<uint32_t, std::vector<SharedAssetSubmesh>> sharedAssetMeshesPerElement;

    // Parsed lmaps.zip entries keyed by "<mesh_stem>_<object_id>" (FUN_10218bc0) for both static and dynamic .map MeshObjects
    // SRC: ChromeEngine2.c:286240-286360 (FUN_10218bc0: FUN_101ffbe0(mesh_name) + sprintf("_%d.lmap", object_id))
    std::unordered_map<std::string, chrome::level::RuntimeLightmapFile> parsedLmaps;

    // Dynamiczne instancje RuntimeMeshObject (mapowane po handleId -> uchwyty GPU + skinning CPU)
    struct DynamicMeshGpuEntry {
        uint32_t objectHandle = 0;
        uint32_t meshAssetId = 0;
        std::vector<uint32_t> gpuMeshHandles;          // shared static handles OR per-instance skinned handles
        std::vector<uint32_t> ownedDynamicMeshHandles; // ONLY per-instance skinned handles owned by this entry
        std::vector<uint32_t> submeshElementIndices;
        std::vector<uint32_t> submeshSurfaceIndices;
        std::vector<size_t> submeshSharedIndices;
        std::vector<bool> submeshIsSkinned;
        std::vector<uint32_t> submeshLightmapTexHandles;
        std::vector<std::string> submeshOriginalMaterials;
        std::vector<chrome::renderer::VulkanDrawItem> drawItems;
        // RE-039D: Secondary passes (#2..#4, FUN_102486a0) per submesh index (empty for single-pass materials)
        std::vector<std::vector<chrome::renderer::VulkanDrawItem>> submeshExtraPasses;
        bool isSkinned = false;
        bool hasRigidAnim = false;
        bool builtPerElement = false;
        float objectLocalMaxExtent = 0.0f; // whole-object AABB max extent (FUN_1001a8e0 / FUN_10058e50)
        float objectLocalCenter[3] = {0.0f, 0.0f, 0.0f}; // whole-object local AABB center (FUN_10058e50)
        float objectLocalHalf[3] = {0.0f, 0.0f, 0.0f};   // whole-object local AABB half-extents (FUN_10058e50)
        bool hasObjectLocalAabb = false;
        uint32_t lastMaterialOverrideRevision = 0xFFFFFFFFu;
        float lastSkinnedFrame = -1.0f;
        int32_t lastSkinnedSeqId = -2;
        float lastSkinnedMorphAlpha = -1.0f;
        uint32_t lastSkinnedAnimRevision = 0xFFFFFFFFu;
        uint32_t lastSkinnedMoviePoseRevision = 0xFFFFFFFFu;
        float lastRigidFrame = -1.0f;
        int32_t lastRigidSeqId = -2;
        float lastRigidMorphAlpha = -1.0f;
        uint32_t lastRigidAnimRevision = 0xFFFFFFFFu;
        uint32_t lastRigidMoviePoseRevision = 0xFFFFFFFFu;
        std::vector<std::array<float, 16>> rigidElementMats;
    };
    std::unordered_map<uint32_t, DynamicMeshGpuEntry> dynamicMeshes;

    // Cache tekstur 2D (Sprite / AVI) zmapowanych na Vulkan material binding
    std::unordered_map<std::string, uint32_t> uiTexPathToVkBinding;
    std::unordered_map<std::string, uint32_t> uiTexPathToVkTex;
    std::unordered_map<uint64_t, uint32_t> uiMaskedPairToVkBinding;

    // Dynamic FX 3D quad vertex/index buffer + FX texture material binding cache (RE-031)
    // SRC: ChromeEngine2.c:172750-172995 (CFXManager quad batch buffer)
    uint32_t fxQuadMeshHandle = 0;
    size_t fxQuadCapacity = 0;
    std::unordered_map<std::string, uint32_t> fxTexPathToVkBinding;
    // E11-03B: Flat O(1) lookup table indexed by RuntimeFxManager interned fxTexPathId (0xFFFFFFFF = unresolved)
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.1
    std::vector<uint32_t> fxTexIdToVkBinding;

    // E11-03: Persistent GPU cache for static world-space CFXTraceClipObject decals (25x25 m frustum-culled cells)
    // SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920), 190085-190096 (FUN_101800e0), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.2
    uint32_t staticFxTraceMeshHandle = 0;
    size_t staticFxTraceTriCapacity = 0;
    uint64_t cachedStaticFxTraceRevision = 0;
    std::vector<chrome::renderer::VulkanDrawItem> cachedStaticFxTraceDrawItems;
    uint32_t cachedStaticFxTraceTriCount = 0;

    // RE-032: Dynamic GPU buffers for CGrass (per grass type) and CWater surface plane
    // SRC: ChromeEngine2.c:40800-41500 (CGrass), 37658-38790 (CWater)
    std::vector<uint32_t> grassMeshHandles;
    std::vector<size_t> grassVertexCaps;
    uint32_t waterMeshHandle = 0;
    size_t waterVertexCap = 0;
    uint32_t waterMaterialBinding = 0;
    std::string waterLoadedScript;

    struct AviGpuTex {
        uint32_t vkTexHandle = 0;
        uint32_t vkMatBinding = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t uploadedGen = 0;
    };
    std::unordered_map<uint32_t, AviGpuTex> spriteAviTextures;
};

// Read-only diagnostic snapshot of the last rendered frame (used by F12 screenshot sidecar).
// SRC: ChromeEngine2.c:238800-239050 (CGame::Render), RE-028
struct RuntimeFrameDebugSnapshot {
    bool has3D = false;
    uint32_t active3DModuleHandle = 0;
    uint32_t activeCameraHandle = 0;
    const char* cameraSource = "None";
    float camPos[3] = {0.0f, 0.0f, 0.0f};
    float camRight[3] = {1.0f, 0.0f, 0.0f};
    float camUp[3] = {0.0f, 1.0f, 0.0f};
    float camForward[3] = {0.0f, 0.0f, 1.0f};
    float fovDeg = 75.0f;
    float clipNear = 5.0f;
    float clipFar = 40000.0f;
    float virtualWidth = 0.0f;
    float virtualHeight = 0.0f;
    size_t totalDrawItems = 0;
    size_t opaqueDrawItems = 0;
    size_t alphaTestDrawItems = 0;
    size_t translucentDrawItems = 0;
    size_t skyDrawItems = 0;
    size_t alwaysOnTopDrawItems = 0;
    size_t hudQuadCount = 0;
};

// Lightweight per-frame scene preparation breakdown (read-only diagnostic telemetry).
// SRC: ChromeEngine2.c:238664-239050 (CGame::Render)
struct RuntimeScenePerfStats {
    double uiTexMs = 0.0;
    double dynMeshMs = 0.0;
    double grassMs = 0.0;
    double waterFxLightsMs = 0.0;
    double vkCallMs = 0.0;
    uint32_t dynMeshEntries = 0;
    uint32_t skinnedUpdates = 0;
    uint32_t grassQuads = 0;
    uint32_t fxQuads3D = 0;
    // E11-03: Static FX cache & GeoMipMap terrain LOD telemetry
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.3
    uint32_t fxStaticTris = 0;
    float terrainLodAvg = 0.0f;
};

// Zarządca scen GPU (Vulkan) dla wszystkich aktywnych modułów JVM (RE-028).
// Zastępuje prototypowe LevelSession i RuntimeMenuScene3D.
class JvmVulkanSceneManager {
public:
    JvmVulkanSceneManager() = default;
    ~JvmVulkanSceneManager() = default;

    // Zwalnia zasoby GPU dla jednego modułu (wywoływane z callbacks.onModuleDestroyed).
    void DestroyModuleScene(uint32_t moduleHandle, chrome::renderer::RuntimeVulkanRenderer& vkRenderer);

    // Zwalnia wszystkie zasoby GPU przed zniszczeniem RuntimeVulkanRenderer.
    void DestroyAll(chrome::renderer::RuntimeVulkanRenderer& vkRenderer);

    // Renderuje wszystkie aktywne moduły JVM w kolejności CGame::Render (3D + 2D CSpriteManager).
    // SRC: ChromeEngine2.c:238664-239050 (FUN_101cf1c0)
    bool RenderActiveModules(chrome::jvm::RuntimeJniBridge& bridge,
                             chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                             const std::filesystem::path& gameDir,
                             std::string& outError);

    // Opcjonalny callback pompujący kolejkę zdarzeń OS podczas ciężkiego uploadu sceny 3D.
    // SRC: ChromeEngine2.c:237853-237900 (CGame::Tick / PeekMessageA), RE-028 Section 3 Invariant #3
    void SetPumpEventsCallback(std::function<void()> cb) { pumpEventsCallback_ = std::move(cb); }

    size_t ActiveGpuSceneCount() const { return scenes_.size(); }
    size_t LastFrameDrawItemCount() const { return lastFrameDrawItemCount_; }
    size_t LastFrameHudQuadCount() const { return lastFrameHudQuadCount_; }
    const RuntimeFrameDebugSnapshot& LastFrameDebugSnapshot() const { return lastFrameDebug_; }
    const RuntimeScenePerfStats& LastFramePerfStats() const { return lastFramePerf_; }
    size_t SceneOwnedMeshCount(uint32_t moduleHandle) const;
    size_t SceneMaterialBindingCount(uint32_t moduleHandle) const;

private:
    RuntimeModuleGpuScene& GetOrCreateScene(uint32_t moduleHandle);
    void EnsureStaticSceneUploaded(RuntimeModuleGpuScene& scene,
                                   const chrome::jvm::RuntimeJniBridge& bridge,
                                   const chrome::jvm::RuntimeModule& mod,
                                   chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                   const std::filesystem::path& gameDir);
    void SyncDynamicMeshes(RuntimeModuleGpuScene& scene,
                           chrome::jvm::RuntimeJniBridge& bridge,
                           const chrome::jvm::RuntimeModule& mod,
                           chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                           const std::filesystem::path& gameDir,
                           std::vector<chrome::renderer::VulkanDrawItem>& outDrawItems,
                           const chrome::jvm::RuntimeCamera* cam = nullptr,
                           uint32_t viewportW = 0,
                           uint32_t viewportH = 0,
                           bool dynamicShadowsActive = false,
                           bool stampVisibilityFrame = false);
    void EnsureModuleUiTexturesUploaded(RuntimeModuleGpuScene& scene,
                                        chrome::jvm::RuntimeJniBridge& bridge,
                                        chrome::jvm::RuntimeModule& mod,
                                        chrome::renderer::RuntimeVulkanRenderer& vkRenderer);
    // Synchronizes process-global bitmap font GPU textures with RuntimeJniBridge::loadedFonts_
    // (frees Vulkan resources released via ReleaseFont/ReleaseFontTexture/ReleaseFontsTextures).
    // SRC: ChromeEngine2.c:119339-119349 (FUN_10107690), 119943-120063 (FUN_10107f10/7fd0/8050),
    //      120114-120118 (FUN_10108110 global CFontMgr DAT_10431a30 -> global CTextureMgr DAT_104bb0a0)
    void SyncGlobalFontGpuResources(const chrome::jvm::RuntimeJniBridge& bridge,
                                    chrome::renderer::RuntimeVulkanRenderer& vkRenderer);
    uint32_t ResolveOrUploadMaterialBinding(RuntimeModuleGpuScene& scene,
                                            const std::string& matName,
                                            uint32_t lightmapTexHandle,
                                            const std::filesystem::path& dataDir,
                                            const std::string& levelName,
                                            chrome::renderer::RuntimeVulkanRenderer& vkRenderer,
                                            chrome::renderer::RuntimeMaterialDesc& outDesc);
    uint32_t UploadMaterialPassBinding(RuntimeModuleGpuScene& scene,
                                       const chrome::renderer::RuntimeMaterialPass& pass,
                                       uint32_t lightmapTexHandle,
                                       const std::filesystem::path& dataDir,
                                       const std::string& levelName,
                                       chrome::renderer::RuntimeVulkanRenderer& vkRenderer);
    void PopulateAnimatedMaterialBindings(RuntimeModuleGpuScene& scene,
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
                                          chrome::renderer::VulkanDrawItem& outItem);
    uint32_t UploadImageFileToVulkan(RuntimeModuleGpuScene& scene,
                                     const std::filesystem::path& path,
                                     bool repeat,
                                     chrome::renderer::RuntimeVulkanRenderer& vkRenderer);

    // Process-global bitmap font GPU resources owned independently of per-module scenes so
    // DestroyModuleScene() on level transitions never invalidates shared font textures.
    // SRC: ChromeEngine2.c:119339-119349 (FUN_10107690), 120114-120118 (FUN_10108110 global CFontMgr DAT_10431a30)
    struct GlobalFontGpuResource {
        uint32_t vkTexHandle = 0;
        uint32_t vkMatBinding = 0;
        std::string resolvedDatPath;
    };
    std::unordered_map<std::string, GlobalFontGpuResource> globalFontGpuResources_;

    std::unordered_map<uint32_t, RuntimeModuleGpuScene> scenes_;
    std::unordered_map<std::string, chrome::renderer::RuntimeMaterialDesc> materialCache_;
    std::vector<chrome::renderer::VulkanDrawItem> frameDrawItems_;
    std::vector<chrome::renderer::VulkanHudQuad> frameHudQuads_;
    std::vector<chrome::renderer::VulkanHudQuad> framePostOverlayHudQuads_;
    std::vector<chrome::renderer::VulkanOverlay3DView> framePreHudOverlayViews_;
    std::vector<chrome::renderer::VulkanOverlay3DView> frameOverlayViews_;
    std::vector<chrome::fx::RuntimeFxQuad> frameFxQuads_;
    // E11-03: Reused scratch buffers for FX & CPU skinning (zero per-frame heap allocations)
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.2, §4.3.3
    std::vector<chrome::fx::StaticFxTraceTriangle> frameStaticFxTris_;
    std::vector<chrome::renderer::GpuVertex3D> frameFxVerts_;
    std::vector<chrome::renderer::VulkanDrawItem> frameFxDrawItems_;
    std::vector<std::array<float, 16>> scratchEvaluatedWorldMats_;
    std::vector<std::array<float, 16>> scratchSkinPalette_;
    std::vector<std::array<float, 16>> scratchRefObjMats_;
    std::vector<std::array<float, 16>> scratchFinalObjMats_;
    std::vector<uint8_t> scratchDrivenBones_;
    std::vector<float> scratchSkinnedPos_;
    std::vector<float> scratchSkinnedNorm_;
    std::vector<chrome::renderer::GpuVertex3D> scratchWorkingVerts_;
    std::vector<uint8_t> scratchTerrainLods_;
    std::vector<uint8_t> scratchTerrainMasks_;
    std::function<void()> pumpEventsCallback_;
    size_t lastFrameDrawItemCount_ = 0;
    size_t lastFrameHudQuadCount_ = 0;
    RuntimeFrameDebugSnapshot lastFrameDebug_{};
    RuntimeScenePerfStats lastFramePerf_{};
};

} // namespace chrome::engine
