#pragma once

#include "env/env_types.h"
#include "level/level_map_loader.h"
#include "renderer/vulkan_types.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::env {

// Per-type grass draw batch emitted by RuntimeGrassSystem::BuildFrameGeometry
struct GrassTypeBatch {
    uint32_t typeIndex = 0;
    std::vector<chrome::renderer::GpuVertex3D> vertices;
    std::vector<uint32_t> indices;
};

// Runtime grass / vegetation system from .map chunk 0x0008 (x86 counterpart: CGrass)
// SRC: ChromeEngine2.c:40800-41500, 41700-41850, 42105-42360, 45240-45283 (FUN_10044700)
class RuntimeGrassSystem {
public:
    RuntimeGrassSystem() = default;

    void Clear();

    // Populates grass types (kind == 2, max 10) and instances from parsed RuntimeLevelMap
    // SRC: ChromeEngine2.c:41233, 42126-42225, 45240-45283
    bool LoadFromLevelMap(const chrome::level::RuntimeLevelMap& map,
                          const std::filesystem::path& dataDir);

    // Case-insensitive pattern match to replace grass type material (Module.ReplaceGrassMaterial)
    // SRC: JavaChromeEngine/Module.java:250-265, ChromeEngine2.c:42126-42225
    size_t ReplaceGrassMaterial(const std::string& pattern,
                                const std::string& materialName,
                                const std::filesystem::path& dataDir);

    void SetRenderGrass(bool enabled) { renderGrass_ = enabled; }
    bool IsRenderGrassEnabled() const { return renderGrass_; }

    void SetVisibilityRangeMultiplier(float mult);
    float GetVisibilityRangeMultiplier() const { return visibilityRangeMultiplier_; }

    // Returns number of grass triangles rendered in the last BuildFrameGeometry call
    // SRC: JavaChromeEngine/GameObject.java:2881 (GetFacesGrass)
    int32_t GetFacesGrass() const { return lastFacesGrass_; }

    // GrassPushers (MeshObject.GrassPusher_*)
    // SRC: JavaChromeEngine/MeshObject.java:1775-1790
    void RegisterPusher(uint32_t meshObjHandle, int32_t elemIdx, float radius);
    void UnregisterPusher(uint32_t meshObjHandle, int32_t elemIdx);
    void UnregisterPushersForMesh(uint32_t meshObjHandle);
    void UpdatePusherPosition(uint32_t meshObjHandle, int32_t elemIdx, const float worldPos[3]);
    void DropSphere(const float worldPos[3], float radius);
    void ClearTransientPushers();

    // Builds Y-axis camera-facing billboard geometry per grass type with frustum + distance culling,
    // quadratic alpha fade (1 - distSq * invRangeSq), wind sway & pusher bending.
    // SRC: ChromeEngine2.c:40665-40690, 41264-41271, 41353, 41857-41893, 41932-42050
    void BuildFrameGeometry(const float cameraPos[3],
                            const float cameraForward[3],
                            const float (*frustumPlanes)[4],
                            float timeSec,
                            std::vector<GrassTypeBatch>& outBatches);

    std::vector<RuntimeGrassType>& MutableTypes() { return types_; }
    const std::vector<RuntimeGrassType>& Types() const { return types_; }
    const std::vector<RuntimeGrassInstance>& Instances() const { return instances_; }
    const std::vector<RuntimeGrassCell>& Cells() const { return cells_; }
    const std::vector<RuntimeGrassPusher>& Pushers() const { return pushers_; }

private:
    static std::string ResolveGrassMaterialPath(const std::string& rawName,
                                                const std::filesystem::path& dataDir);

    bool renderGrass_ = true;
    float visibilityRangeMultiplier_ = 1.0f;
    int32_t lastFacesGrass_ = 0;
    std::vector<RuntimeGrassType> types_;
    std::vector<RuntimeGrassCell> cells_;
    std::vector<RuntimeGrassInstance> instances_;
    std::vector<RuntimeGrassPusher> pushers_;
};

} // namespace chrome::env
