#pragma once

#include "level/mesh_3da_loader.h"
#include "scene/runtime_camera.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace chrome::scene {

// EFaceFlags.java / surface.def bitmask values (propagated from .mat SurfaceFlag)
constexpr uint16_t kSurfaceFlagNoBlockRay   = 0x0001u;
constexpr uint16_t kSurfaceFlagNoBlockMove  = 0x0002u;
constexpr uint16_t kSurfaceFlagSeeThrough   = 0x0004u;
constexpr uint16_t kSurfaceFlagShootThrough = 0x0008u;

struct WorldTriangle {
    Vec3 v0{};
    Vec3 v1{};
    Vec3 v2{};
    Vec3 normal{};           // normalized (v1 - v0) x (v2 - v0)
    uint16_t mat_flags = 0;
    int16_t surface_id = 0;  // SRC: ChromeEngine2.c:293132 (material +0x152 SurfaceID)
    uint32_t object_id = 0;  // 0 = tree or terrain
};

struct CollisionMeshInstance {
    uint32_t object_id = 0;
    bool is_tree = false;
    bool enabled = true;
    bool blocks_move = true;        // EFlags._BLOCK_MOVE (0x0020)
    bool blocks_trace = true;       // EFlags._BLOCK_TRACE (0x0008)
    bool blocks_fx_particle = true; // EFlags._FXPARTICLE_COLLISION (0x2000) — SRC: ChromeEngine2.c:177992, JavaChromeEngine/Enums/EFlags.java:63
    uint32_t collision_mesh_index = 0;
    float world_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    float inv_world_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    Vec3 world_aabb_min{};
    Vec3 world_aabb_max{};
};

// SRC: ChromeEngine2.c:19300-19335 (FUN_100105d0 TraceObjects tests CControlObject grid only; FUN_10010980 TraceTrees tests CTrees only)
enum class RaycastTargetFilter : uint8_t {
    All = 0,
    ObjectsOnly = 1,
    TreesOnly = 2
};

// Optional callback providing animated element world transform for anim_meshes in CollectTrianglesInAabb
// Return false to skip the element (hidden, collision disabled, or element type 2/3/4)
// SRC: ChromeEngine2.c:28290-28460 (FUN_10025d90)
using ElementMatrixProvider = std::function<bool(uint32_t objectId, uint32_t elementIndex, float outElemWorldMat[16])>;

struct RuntimeCollisionWorld {
    // Shared pool of collision trees (1 entry per unique .3da file)
    std::vector<level::Runtime3daCollisionData> meshes;
    // Collidable instances of buildings, bridges, walls, barriers, and trees
    std::vector<CollisionMeshInstance> instances;

    // 2D XZ broad-phase spatial grid
    float grid_min_x = 0.0f;
    float grid_min_z = 0.0f;
    float cell_size = 1000.0f; // 10 m
    int32_t grid_w = 0;
    int32_t grid_h = 0;
    std::vector<std::vector<uint32_t>> cells;
    std::vector<uint32_t> large_instances;

    // Reused main-thread scratch buffers to avoid per-query heap allocations in physics loops.
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.1
    mutable std::vector<uint32_t> scratchCandidates_;
    mutable std::vector<int32_t> scratchOctreeStack_;

    void Clear();

    uint32_t AddCollisionMesh(level::Runtime3daCollisionData&& data);
    bool AddInstance(uint32_t objectId,
                     bool isTree,
                     uint32_t meshIndex,
                     const float worldMatrix[16],
                     bool blocksMove = true,
                     bool blocksTrace = true,
                     bool blocksFxParticle = true);

    void BuildSpatialGrid(float cellSize = 1000.0f);

    bool Empty() const { return instances.empty(); }

    // Equivalent of FUN_10025d90 -> FUN_10208fb0 -> FUN_102085e0 + animated meshes (FUN_10025d90:28290-28460)
    // When onlyObjectId != 0, collects triangles solely from that ControlObject (FUN_1017eb30:189201).
    // When onlyInstanceIndex >= 0, collects triangles solely from that collision instance (e.g. static .map mesh linked via ParticleTraceLinkToObject).
    void CollectTrianglesInAabb(const Vec3& minPt,
                                const Vec3& maxPt,
                                std::vector<WorldTriangle>& outTris,
                                uint32_t excludeObjectId = 0,
                                bool includeObjects = true,
                                bool includeTrees = true,
                                const ElementMatrixProvider& elemMatProvider = nullptr,
                                uint32_t onlyObjectId = 0,
                                int32_t onlyInstanceIndex = -1) const;

    // Dynamic updates for interactive objects (RE-011: doors, gates, lifts, barriers)
    int32_t FindInstanceByObjectId(uint32_t objectId) const;
    bool SetInstanceEnabled(uint32_t instanceIndex, bool enabled);
    bool SetInstanceTransform(uint32_t instanceIndex, const float worldMatrix[16]);

    // Equivalent of FUN_102083d0 -> FUN_10207ee0 -> FUN_10208210 (and TraceObjectsExclude when excludeObjectId != 0)
    // SRC: ChromeEngine2.c:19301 (FUN_100105d0 pre-filters candidates by flags before accepting bestT),
    //      177992 (CFXParticleObject::Update sets EFlags._FXPARTICLE_COLLISION = 0x2000 -> mask 0x2009)
    bool Raycast(const Vec3& start,
                 const Vec3& end,
                 Vec3& outHitPoint,
                 Vec3& outNormal,
                 float& outT,
                 uint32_t* outObjectId = nullptr,
                 bool twoSided = false,
                 uint32_t excludeObjectId = 0,
                 uint16_t ignoreSurfaceFlags = kSurfaceFlagNoBlockRay,
                 bool checkBlocksMove = false,
                 RaycastTargetFilter targetFilter = RaycastTargetFilter::All,
                 int16_t* outSurfaceId = nullptr,
                 uint16_t* outSurfaceFlags = nullptr,
                 const std::function<bool(uint32_t objectId)>& objectFilter = nullptr,
                 bool requireFxParticleCollision = false,
                 int32_t* outInstanceIndex = nullptr) const;
};

} // namespace chrome::scene
