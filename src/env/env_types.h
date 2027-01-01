#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace chrome::env {

// Maximum number of dynamic lights packed into GPU Scene UBO per frame (RE-032 §3.1)
// SRC: ChromeEngine2.c:42027 (CLightManager selects closest active lights), docs/re/RE-032-environment-lights-water-grass-glass-decals.md §3.1
constexpr size_t kMaxGpuDynamicLights = 32u;

// Light types (ELightType enum)
// SRC: ChromeEngine2.c:59355-59375 (CLightObject::GetLightTypeName)
enum class RuntimeLightType : int32_t {
    Directional = 0,         // SRC: ChromeEngine2.c:59360
    Omni = 1,                // SRC: ChromeEngine2.c:59362
    Omni2 = 2,               // SRC: ChromeEngine2.c:59364 (s_omni2)
    SpotShadowMap = 3,       // SRC: ChromeEngine2.c:59366
    SpotSpotMap = 4,         // SRC: ChromeEngine2.c:59368
    SpotSpotMapShadow = 5,   // SRC: ChromeEngine2.c:59370
};

// Maps Java ELightObjectType -> engine ELightType
// SRC: ChromeEngine2.c:59291-59310 (CLightObject::LightObjectType2LightType: 0->0, 1->1, 2->2, 3->4, 4->5)
inline RuntimeLightType LightObjectTypeToLightType(int32_t lightObjectType) {
    switch (lightObjectType) {
        case 0: return RuntimeLightType::Directional;
        case 1: return RuntimeLightType::Omni;
        case 2: return RuntimeLightType::Omni2;
        case 3: return RuntimeLightType::SpotSpotMap;
        case 4: return RuntimeLightType::SpotSpotMapShadow;
        default: return RuntimeLightType::Omni;
    }
}

// Runtime dynamic light entry (x86 counterpart: CLight 0x248 B in CLightManager)
// SRC: ChromeEngine2.c:284643-284735 (FUN_102160e0), docs/re/RE-032-environment-lights-water-grass-glass-decals.md §3.1
struct RuntimeDynamicLight {
    int32_t id = -1;                  // 32-bit handle for AddLight/RemoveLight or 0 for LightObject/FX
    RuntimeLightType type = RuntimeLightType::Omni;
    float position[3] = {0.0f, 0.0f, 0.0f};    // World position (cm) or direction (for Directional)
    float direction[3] = {0.0f, 0.0f, -1.0f};  // Cone direction (for Spot)
    float color[3] = {1.0f, 1.0f, 1.0f};       // RGB (linear 0..1+)
    float range = 500.0f;                      // Influence radius (cm)
    float minDistance = 0.0f;                  // SRC: ChromeEngine2.c:284651 (+0x20C)
    float maxDistance = 1.0f;                  // SRC: ChromeEngine2.c:284654 (+0x210)
    float attenuationAtMax = 0.1f;             // SRC: ChromeEngine2.c:284655 (+0x214)
    bool enabled = true;
};

// Default scene light set via GameObject.SetDefaultLight / SetDefaultLightColor
// SRC: ChromeEngine2.c:40033-40160 (CLightManager::SetDefaultLight), JavaChromeEngine/GameObject.java:3200-3235
struct RuntimeDefaultLight {
    float posOrDir[3] = {0.0f, -1.0f, 0.0f};
    float color[3] = {1.0f, 1.0f, 1.0f};
    bool isDirectional = true;
    bool enabled = false;
};

// Maximum grass types supported by CGrass
// SRC: ChromeEngine2.c:41233 (max 10 types, 0xC4 B per type)
constexpr size_t kMaxGrassTypes = 10u;

// Per-type grass definition from chunk 0x0011->0x0060 or 0x0008->0x000C (kind == 2)
// SRC: ChromeEngine2.c:40665-40690 (FUN_1003cd90), 41264, 42126-42225, 45240-45283 (FUN_10044700)
struct RuntimeGrassType {
    std::string name;                // Original path
    std::string materialPath;        // Resolved data/materials/grass/<stem>.mat or grass.mat
    float visRangeFactor = 0.15f;    // Per-type factor multiplied by visMultiplier (ChromeEngine2.c:40675, 41264)
    float visibilityRange = 3500.0f; // Effective range in cm (visRangeFactor * visMultiplier)
    uint32_t gpuMaterialBinding = 0;
    bool materialDirty = true;
};

// Single grass clump instance from chunk 0x0011->0x0060 (CGrass) or 0x0008->0x000C (kind==2)
// SRC: ChromeEngine2.c:41580-41605 (CGrass quantized instance + brightness), 45240-45283 (FUN_10044700)
struct RuntimeGrassInstance {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float width = 80.0f;
    float height = 80.0f;
    float yaw = 0.0f;
    float brightness = 1.0f; // Baked terrain light/shadow factor (0..1) from DiskGrassInstance::brightness
    uint32_t typeIndex = 0;
};

// Spatial quadtree leaf cell grouping grass instances for fast range culling
// SRC: ChromeEngine2.c:40873-40965 (FUN_1003d210), 41932-42050 (FUN_1003e750/e8d0)
struct RuntimeGrassCell {
    float aabbMin[3] = {0.0f, 0.0f, 0.0f};
    float aabbMax[3] = {0.0f, 0.0f, 0.0f};
    uint32_t firstInstance = 0;
    uint32_t instanceCount = 0;
};

// Sphere pushing/bending grass clumps (GrassPusher_RegisterPusher / GrassPusher_DropSphere)
// SRC: JavaChromeEngine/MeshObject.java:1775-1790, docs/re/RE-032-environment-lights-water-grass-glass-decals.md §3.2
struct RuntimeGrassPusher {
    uint32_t meshObjHandle = 0;
    int32_t meshElementIdx = -1;
    float worldPos[3] = {0.0f, 0.0f, 0.0f};
    float radius = 50.0f;
    bool isTransientDrop = false;
};

// Water & underwater camera state (x86 counterpart: CWater)
// SRC: ChromeEngine2.c:37658-37760 (FUN_10037390), 38100-38790, 38810-38960
struct RuntimeWaterState {
    bool loaded = false;
    bool enabled = true;
    std::string scriptPath;
    std::string borderTexturePath;
    float terrainSizeUvScale = 1.0f / 70000.0f; // From $TERRAINSIZE in *_Water.mat
    float waterLevel = 1.0f;                    // SRC: ChromeEngine2.c:37691 (+0x38)
    float waterPos[3] = {0.0f, 1.0f, 0.0f};     // SRC: ChromeEngine2.c:37694-37696 (+0x34..+0x3C)
    float waterSize[3] = {10000.0f, 0.0f, 10000.0f}; // SRC: ChromeEngine2.c:37697-37699 (+0x40..+0x48)
    int32_t treeLod = 0;

    // Underwater defaults from FUN_10037390 (ChromeEngine2.c:37735-37758)
    float underWaterColor[4] = {0.234375f, 0.32421875f, 0.33984375f, 1.0f}; // +0x15C..+0x168
    bool underWaterSkyVisible = false;          // +0x16C
    float fovWaveSpeedLR = 3.0f;                // +0x170
    float fovWaveSpeedTB = 3.3f;                // +0x174
    float fovWaveAmplitude = 0.01f;             // +0x178
    bool underWaterFogEnabled = true;           // +0x1CC
    float underWaterFogColor[3] = {0.234375f, 0.32421875f, 0.33984375f}; // +0x1B8..+0x1C0
    float underWaterFogNear = 0.0f;             // +0x1C4
    float underWaterFogFar = 100.0f;            // +0x1C8

    // Runtime camera immersion state
    bool cameraWasUnderwater = false;
    float submergedStartTime = 0.0f;
};

// Glass pane shatter state machine (0=Intact, 1=Shattering, 2=BrokenDone)
// SRC: ChromeEngine2.c:154850-155520 (CFXBrokenGlassManager)
enum class GlassState : int32_t {
    Intact = 0,
    Shattering = 1,
    BrokenDone = 2,
};

// Single glass shard simulated under gravity
// SRC: ChromeEngine2.c:155360-155520 (FUN_1013c440/FUN_1013ca30), 155750-156150 (FUN_1013d940)
struct RuntimeGlassShard {
    float localSrcVerts[3][3] = {}; // Element-local triangle vertices (+0x20 in CFXBrokenGlassEffect shard)
    float localVerts[4][3] = {};
    float uvs[4][2] = {};
    int32_t vertCount = 3;
    float worldPos[3] = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 0.0f, 1.0f};
    float velocity[3] = {0.0f, 0.0f, 0.0f};
    float angularVel[3] = {0.0f, 0.0f, 0.0f};
    float rotAngles[3] = {0.0f, 0.0f, 0.0f};
};

// Registered breakable glass pane bound to a MeshObject element
// SRC: ChromeEngine2.c:60430-60500 (FUN_1007b2a0), 154850-156150 (CFXBrokenGlassManager)
struct RuntimeGlassInstance {
    int32_t id = -1;
    uint32_t meshObjHandle = 0;
    int32_t meshElementIdx = -1;
    GlassState state = GlassState::Intact;
    float ageSec = 5.0f;              // SRC: ChromeEngine2.c:60467 (default 5.0f)
    float maxFragmentSize = 60.0f;    // SRC: ChromeEngine2.c:60467 (default 60.0f cm)
    float elapsedBrokenSec = 0.0f;
    float gravity[3] = {0.0f, -981.0f, 0.0f};
    float centerWorld[3] = {0.0f, 0.0f, 0.0f};
    float boundingRadius = 100.0f;
    std::string glassTexturePath = "glass.mat";
    std::vector<RuntimeGlassShard> shards;
};

} // namespace chrome::env
