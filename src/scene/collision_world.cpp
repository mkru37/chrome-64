#include "scene/collision_world.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace chrome::scene {

namespace {

bool InvertMat4(const float m[16], float outInv[16]) {
    float inv[16];

    inv[0] = m[5]  * m[10] * m[15] -
             m[5]  * m[11] * m[14] -
             m[9]  * m[6]  * m[15] +
             m[9]  * m[7]  * m[14] +
             m[13] * m[6]  * m[11] -
             m[13] * m[7]  * m[10];

    inv[4] = -m[4]  * m[10] * m[15] +
              m[4]  * m[11] * m[14] +
              m[8]  * m[6]  * m[15] -
              m[8]  * m[7]  * m[14] -
              m[12] * m[6]  * m[11] +
              m[12] * m[7]  * m[10];

    inv[8] = m[4]  * m[9]  * m[15] -
             m[4]  * m[11] * m[13] -
             m[8]  * m[5]  * m[15] +
             m[8]  * m[7]  * m[13] +
             m[12] * m[5]  * m[11] -
             m[12] * m[7]  * m[9];

    inv[12] = -m[4]  * m[9]  * m[14] +
               m[4]  * m[10] * m[13] +
               m[8]  * m[5]  * m[14] -
               m[8]  * m[6]  * m[13] -
               m[12] * m[5]  * m[10] +
               m[12] * m[6]  * m[9];

    inv[1] = -m[1]  * m[10] * m[15] +
              m[1]  * m[11] * m[14] +
              m[9]  * m[2]  * m[15] -
              m[9]  * m[3]  * m[14] -
              m[13] * m[2]  * m[11] +
              m[13] * m[3]  * m[10];

    inv[5] = m[0]  * m[10] * m[15] -
             m[0]  * m[11] * m[14] -
             m[8]  * m[2]  * m[15] +
             m[8]  * m[3]  * m[14] +
             m[12] * m[2]  * m[11] -
             m[12] * m[3]  * m[10];

    inv[9] = -m[0]  * m[9]  * m[15] +
              m[0]  * m[11] * m[13] +
              m[8]  * m[1]  * m[15] -
              m[8]  * m[3]  * m[13] -
              m[12] * m[1]  * m[11] +
              m[12] * m[3]  * m[9];

    inv[13] = m[0]  * m[9]  * m[14] -
              m[0]  * m[10] * m[13] -
              m[8]  * m[1]  * m[14] +
              m[8]  * m[2]  * m[13] +
              m[12] * m[1]  * m[10] -
              m[12] * m[2]  * m[9];

    inv[2] = m[1]  * m[6]  * m[15] -
             m[1]  * m[7]  * m[14] -
             m[5]  * m[2]  * m[15] +
             m[5]  * m[3]  * m[14] +
             m[13] * m[2]  * m[7]  -
             m[13] * m[3]  * m[6];

    inv[6] = -m[0]  * m[6]  * m[15] +
              m[0]  * m[7]  * m[14] +
              m[4]  * m[2]  * m[15] -
              m[4]  * m[3]  * m[14] -
              m[12] * m[2]  * m[7]  +
              m[12] * m[3]  * m[6];

    inv[10] = m[0]  * m[5]  * m[15] -
              m[0]  * m[7]  * m[13] -
              m[4]  * m[1]  * m[15] +
              m[4]  * m[3]  * m[13] +
              m[12] * m[1]  * m[7]  -
              m[12] * m[3]  * m[5];

    inv[14] = -m[0]  * m[5]  * m[14] +
               m[0]  * m[6]  * m[13] +
               m[4]  * m[1]  * m[14] -
               m[4]  * m[2]  * m[13] -
               m[12] * m[1]  * m[6]  +
               m[12] * m[2]  * m[5];

    inv[3] = -m[1] * m[6] * m[11] +
              m[1] * m[7] * m[10] +
              m[5] * m[2] * m[11] -
              m[5] * m[3] * m[10] -
              m[9] * m[2] * m[7]  +
              m[9] * m[3] * m[6];

    inv[7] = m[0] * m[6] * m[11] -
             m[0] * m[7] * m[10] -
             m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] +
             m[8] * m[2] * m[7]  -
             m[8] * m[3] * m[6];

    inv[11] = -m[0] * m[5] * m[11] +
               m[0] * m[7] * m[9]  +
               m[4] * m[1] * m[11] -
               m[4] * m[3] * m[9]  -
               m[8] * m[1] * m[7]  +
               m[8] * m[3] * m[5];

    inv[15] = m[0] * m[5] * m[10] -
              m[0] * m[6] * m[9]  -
              m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9]  +
              m[8] * m[1] * m[6]  -
              m[8] * m[2] * m[5];

    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!std::isfinite(det) || std::fabs(det) < 1e-12f) {
        return false;
    }
    const float invDet = 1.0f / det;
    for (int i = 0; i < 16; ++i) {
        outInv[i] = inv[i] * invDet;
        if (!std::isfinite(outInv[i])) {
            return false;
        }
    }
    return true;
}

Vec3 TransformPoint(const float m[16], const Vec3& p) {
    return {
        m[0] * p.x + m[4] * p.y + m[8]  * p.z + m[12],
        m[1] * p.x + m[5] * p.y + m[9]  * p.z + m[13],
        m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14],
    };
}

Vec3 TransformHalfExtents(const float m[16], const Vec3& h) {
    return {
        std::fabs(m[0]) * h.x + std::fabs(m[4]) * h.y + std::fabs(m[8])  * h.z,
        std::fabs(m[1]) * h.x + std::fabs(m[5]) * h.y + std::fabs(m[9])  * h.z,
        std::fabs(m[2]) * h.x + std::fabs(m[6]) * h.y + std::fabs(m[10]) * h.z,
    };
}

bool AabbOverlap(const Vec3& minA, const Vec3& maxA, const Vec3& minB, const Vec3& maxB) {
    return (minA.x <= maxB.x && maxA.x >= minB.x) &&
           (minA.y <= maxB.y && maxA.y >= minB.y) &&
           (minA.z <= maxB.z && maxA.z >= minB.z);
}

bool RayIntersectsAabb(const Vec3& origin,
                       const Vec3& dir,
                       const Vec3& boxMin,
                       const Vec3& boxMax,
                       float tMax) {
    float tmin = 0.0f;
    float tmax = tMax;

    const float o[3] = {origin.x, origin.y, origin.z};
    const float d[3] = {dir.x, dir.y, dir.z};
    const float bmin[3] = {boxMin.x, boxMin.y, boxMin.z};
    const float bmax[3] = {boxMax.x, boxMax.y, boxMax.z};

    for (int i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1e-8f) {
            if (o[i] < bmin[i] || o[i] > bmax[i]) {
                return false;
            }
        } else {
            const float invD = 1.0f / d[i];
            float t0 = (bmin[i] - o[i]) * invD;
            float t1 = (bmax[i] - o[i]) * invD;
            if (t0 > t1) {
                std::swap(t0, t1);
            }
            tmin = std::max(tmin, t0);
            tmax = std::min(tmax, t1);
            if (tmax < tmin) {
                return false;
            }
        }
    }
    return true;
}

void GatherCandidates(const RuntimeCollisionWorld& world,
                      const Vec3& minPt,
                      const Vec3& maxPt,
                      std::vector<uint32_t>& outCandidates) {
    outCandidates.clear();
    if (world.instances.empty()) {
        return;
    }

    if (world.grid_w <= 0 || world.grid_h <= 0 || world.cells.empty()) {
        outCandidates.reserve(world.instances.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(world.instances.size()); ++i) {
            outCandidates.push_back(i);
        }
        return;
    }

    outCandidates.insert(outCandidates.end(), world.large_instances.begin(), world.large_instances.end());

    const float invCell = 1.0f / world.cell_size;
    int32_t cx0 = static_cast<int32_t>(std::floor((minPt.x - world.grid_min_x) * invCell));
    int32_t cx1 = static_cast<int32_t>(std::floor((maxPt.x - world.grid_min_x) * invCell));
    int32_t cz0 = static_cast<int32_t>(std::floor((minPt.z - world.grid_min_z) * invCell));
    int32_t cz1 = static_cast<int32_t>(std::floor((maxPt.z - world.grid_min_z) * invCell));

    if (cx1 < 0 || cx0 >= world.grid_w || cz1 < 0 || cz0 >= world.grid_h) {
        return;
    }

    cx0 = std::clamp(cx0, 0, world.grid_w - 1);
    cx1 = std::clamp(cx1, 0, world.grid_w - 1);
    cz0 = std::clamp(cz0, 0, world.grid_h - 1);
    cz1 = std::clamp(cz1, 0, world.grid_h - 1);

    for (int32_t cz = cz0; cz <= cz1; ++cz) {
        const size_t rowBase = static_cast<size_t>(cz) * static_cast<size_t>(world.grid_w);
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            const auto& cell = world.cells[rowBase + static_cast<size_t>(cx)];
            outCandidates.insert(outCandidates.end(), cell.begin(), cell.end());
        }
    }

    // Skip sort+unique when query spans a single grid cell with no large_instances (BuildSpatialGrid inserts each instance once per cell).
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.1
    const bool singleCellOnly = (cx0 == cx1 && cz0 == cz1 && world.large_instances.empty());
    if (!singleCellOnly && outCandidates.size() > 1) {
        std::sort(outCandidates.begin(), outCandidates.end());
        outCandidates.erase(std::unique(outCandidates.begin(), outCandidates.end()), outCandidates.end());
    }
}

} // namespace

void RuntimeCollisionWorld::Clear() {
    meshes.clear();
    instances.clear();
    grid_min_x = 0.0f;
    grid_min_z = 0.0f;
    cell_size = 1000.0f;
    grid_w = 0;
    grid_h = 0;
    cells.clear();
    large_instances.clear();
}

uint32_t RuntimeCollisionWorld::AddCollisionMesh(level::Runtime3daCollisionData&& data) {
    const uint32_t idx = static_cast<uint32_t>(meshes.size());
    meshes.push_back(std::move(data));
    return idx;
}

bool RuntimeCollisionWorld::AddInstance(uint32_t objectId,
                                        bool isTree,
                                        uint32_t meshIndex,
                                        const float worldMatrix[16],
                                        bool blocksMove,
                                        bool blocksTrace,
                                        bool blocksFxParticle) {
    if (meshIndex >= meshes.size() || !worldMatrix) {
        return false;
    }
    const auto& colData = meshes[meshIndex];
    const level::Runtime3daCollisionOctree* physOctree = colData.PreferredPhysicsOctree();
    const level::Runtime3daCollisionOctree* rayOctree = colData.PreferredRayOctree();
    const bool hasAnimMeshes = !colData.anim_meshes.empty();
    if ((!physOctree || physOctree->nodes.empty()) && (!rayOctree || rayOctree->nodes.empty()) && !hasAnimMeshes) {
        return false;
    }

    CollisionMeshInstance inst{};
    inst.object_id = objectId;
    inst.is_tree = isTree;
    inst.blocks_move = blocksMove;
    inst.blocks_trace = blocksTrace;
    inst.blocks_fx_particle = isTree ? true : blocksFxParticle;
    inst.collision_mesh_index = meshIndex;
    std::memcpy(inst.world_matrix, worldMatrix, sizeof(inst.world_matrix));

    if (!InvertMat4(inst.world_matrix, inst.inv_world_matrix)) {
        return false;
    }

    auto computeOctreeWorldBounds = [&](const level::Runtime3daCollisionOctree* oct, Vec3& outMin, Vec3& outMax) {
        const auto& root = oct->nodes[0];
        const Vec3 localCenter{root.center[0], root.center[1], root.center[2]};
        const Vec3 localHalf{root.half_extents[0], root.half_extents[1], root.half_extents[2]};
        const Vec3 worldCenter = TransformPoint(inst.world_matrix, localCenter);
        const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, localHalf);
        outMin = Vec3Sub(worldCenter, worldHalf);
        outMax = Vec3Add(worldCenter, worldHalf);
    };

    bool hasBounds = false;
    auto expandBounds = [&](const Vec3& bMin, const Vec3& bMax) {
        if (!hasBounds) {
            inst.world_aabb_min = bMin;
            inst.world_aabb_max = bMax;
            hasBounds = true;
        } else {
            inst.world_aabb_min = {std::min(inst.world_aabb_min.x, bMin.x), std::min(inst.world_aabb_min.y, bMin.y), std::min(inst.world_aabb_min.z, bMin.z)};
            inst.world_aabb_max = {std::max(inst.world_aabb_max.x, bMax.x), std::max(inst.world_aabb_max.y, bMax.y), std::max(inst.world_aabb_max.z, bMax.z)};
        }
    };

    auto isFiniteVec3 = [](const Vec3& v) -> bool {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };

    // Purely animated .3da meshes (e.g. doors) have an empty static octree with NaN root bounds;
    // only use octree bounds when the octree actually contains static triangles and finite bounds.
    // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90), 275325 (FUN_10207c60)
    if (physOctree && !physOctree->nodes.empty() && !physOctree->triangles.empty()) {
        Vec3 bMin{}, bMax{};
        computeOctreeWorldBounds(physOctree, bMin, bMax);
        if (isFiniteVec3(bMin) && isFiniteVec3(bMax)) {
            expandBounds(bMin, bMax);
        }
    }
    if (rayOctree && rayOctree != physOctree && !rayOctree->nodes.empty() && !rayOctree->triangles.empty()) {
        Vec3 rMin{}, rMax{};
        computeOctreeWorldBounds(rayOctree, rMin, rMax);
        if (isFiniteVec3(rMin) && isFiniteVec3(rMax)) {
            expandBounds(rMin, rMax);
        }
    }
    if (hasAnimMeshes) {
        // Expand bounds for animated collision elements (doors/gates/lifts)
        // SRC: ChromeEngine2.c:28290-28460 (FUN_10025d90)
        if (colData.has_anim_bounds) {
            const Vec3 localCenter{
                0.5f * (colData.anim_bounds_min[0] + colData.anim_bounds_max[0]),
                0.5f * (colData.anim_bounds_min[1] + colData.anim_bounds_max[1]),
                0.5f * (colData.anim_bounds_min[2] + colData.anim_bounds_max[2])
            };
            const Vec3 localHalf{
                0.5f * (colData.anim_bounds_max[0] - colData.anim_bounds_min[0]),
                0.5f * (colData.anim_bounds_max[1] - colData.anim_bounds_min[1]),
                0.5f * (colData.anim_bounds_max[2] - colData.anim_bounds_min[2])
            };
            const Vec3 worldCenter = TransformPoint(inst.world_matrix, localCenter);
            const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, localHalf);
            expandBounds(Vec3Sub(worldCenter, worldHalf), Vec3Add(worldCenter, worldHalf));
        } else {
            float maxR = 0.0f;
            for (const auto& am : colData.anim_meshes) {
                const size_t vc = am.vertices.size() / 3u;
                for (size_t vi = 0; vi < vc; ++vi) {
                    const float vx = am.vertices[vi * 3u + 0u];
                    const float vy = am.vertices[vi * 3u + 1u];
                    const float vz = am.vertices[vi * 3u + 2u];
                    const float r = std::sqrt(vx * vx + vy * vy + vz * vz);
                    if (r > maxR) maxR = r;
                }
            }
            const Vec3 worldCenter = TransformPoint(inst.world_matrix, {0.0f, 0.0f, 0.0f});
            const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, {maxR, maxR, maxR});
            expandBounds(Vec3Sub(worldCenter, worldHalf), Vec3Add(worldCenter, worldHalf));
        }
    }
    if (!hasBounds) {
        return false;
    }

    if (!std::isfinite(inst.world_aabb_min.x) || !std::isfinite(inst.world_aabb_max.x)) {
        return false;
    }

    const uint32_t newIdx = static_cast<uint32_t>(instances.size());
    instances.push_back(inst);
    // Keep dynamically spawned instances visible in broad-phase queries when spatial grid is already built
    // SRC: ChromeEngine2.c:14231-14350 (FUN_100093d0 CObjectContainer::Insert), 14655 (FUN_10009b30 queries overflow list this+8)
    if (grid_w > 0 && grid_h > 0) {
        large_instances.push_back(newIdx);
    }
    return true;
}

void RuntimeCollisionWorld::BuildSpatialGrid(float cellSize) {
    cells.clear();
    large_instances.clear();
    grid_w = 0;
    grid_h = 0;
    cell_size = std::max(cellSize, 100.0f);

    if (instances.empty()) {
        return;
    }

    float minX = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();

    for (const auto& inst : instances) {
        // Ignore extreme off-map outliers when sizing the grid
        if (std::fabs(inst.world_aabb_min.x) > 500000.0f || std::fabs(inst.world_aabb_max.x) > 500000.0f ||
            std::fabs(inst.world_aabb_min.z) > 500000.0f || std::fabs(inst.world_aabb_max.z) > 500000.0f) {
            continue;
        }
        minX = std::min(minX, inst.world_aabb_min.x);
        minZ = std::min(minZ, inst.world_aabb_min.z);
        maxX = std::max(maxX, inst.world_aabb_max.x);
        maxZ = std::max(maxZ, inst.world_aabb_max.z);
    }

    if (minX >= maxX || minZ >= maxZ) {
        return;
    }

    grid_min_x = minX;
    grid_min_z = minZ;
    const float spanX = maxX - minX;
    const float spanZ = maxZ - minZ;

    // Cap grid dimensions to 256x256 to keep memory bounded
    if (spanX / cell_size > 256.0f) {
        cell_size = spanX / 256.0f;
    }
    if (spanZ / cell_size > 256.0f) {
        cell_size = std::max(cell_size, spanZ / 256.0f);
    }

    grid_w = std::max(1, static_cast<int32_t>(std::ceil(spanX / cell_size)));
    grid_h = std::max(1, static_cast<int32_t>(std::ceil(spanZ / cell_size)));
    cells.resize(static_cast<size_t>(grid_w) * static_cast<size_t>(grid_h));

    const float invCell = 1.0f / cell_size;
    for (uint32_t i = 0; i < static_cast<uint32_t>(instances.size()); ++i) {
        const auto& inst = instances[i];
        int32_t cx0 = static_cast<int32_t>(std::floor((inst.world_aabb_min.x - grid_min_x) * invCell));
        int32_t cx1 = static_cast<int32_t>(std::floor((inst.world_aabb_max.x - grid_min_x) * invCell));
        int32_t cz0 = static_cast<int32_t>(std::floor((inst.world_aabb_min.z - grid_min_z) * invCell));
        int32_t cz1 = static_cast<int32_t>(std::floor((inst.world_aabb_max.z - grid_min_z) * invCell));

        if (cx0 < 0 || cx1 >= grid_w || cz0 < 0 || cz1 >= grid_h ||
            (cx1 - cx0 + 1) * (cz1 - cz0 + 1) > 64) {
            large_instances.push_back(i);
            continue;
        }

        for (int32_t cz = cz0; cz <= cz1; ++cz) {
            const size_t rowBase = static_cast<size_t>(cz) * static_cast<size_t>(grid_w);
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                cells[rowBase + static_cast<size_t>(cx)].push_back(i);
            }
        }
    }
}

void RuntimeCollisionWorld::CollectTrianglesInAabb(const Vec3& minPt,
                                                   const Vec3& maxPt,
                                                   std::vector<WorldTriangle>& outTris,
                                                   uint32_t excludeObjectId,
                                                   bool includeObjects,
                                                   bool includeTrees,
                                                   const ElementMatrixProvider& elemMatProvider,
                                                   uint32_t onlyObjectId,
                                                   int32_t onlyInstanceIndex) const {
    if (instances.empty()) {
        return;
    }

    auto& candidates = scratchCandidates_;
    GatherCandidates(*this, minPt, maxPt, candidates);

    const Vec3 cW = Vec3Scale(Vec3Add(minPt, maxPt), 0.5f);
    const Vec3 hW = Vec3Scale(Vec3Sub(maxPt, minPt), 0.5f);

    auto& stack = scratchOctreeStack_;
    if (stack.capacity() < 64u) {
        stack.reserve(64u);
    }

    for (uint32_t instIdx : candidates) {
        const auto& inst = instances[instIdx];
        // SRC: ChromeEngine2.c:189186-189205 (FUN_1017eb30: attached CFXTraceClipObject clips solely against attachObj)
        if (onlyInstanceIndex >= 0) {
            if (!inst.enabled || static_cast<int32_t>(instIdx) != onlyInstanceIndex) {
                continue;
            }
        } else if (onlyObjectId != 0u) {
            if (!inst.enabled || inst.is_tree || inst.object_id != onlyObjectId) {
                continue;
            }
        } else {
            if (!inst.enabled || !inst.blocks_move) {
                continue;
            }
        }
        // SRC: ChromeEngine2.c:211386-211465 (OBJCOL_FLAG_NOOBJECTS 0x2000, OBJCOL_FLAG_NOTREES 0x4000)
        if (inst.is_tree && !includeTrees) {
            continue;
        }
        if (!inst.is_tree && !includeObjects) {
            continue;
        }
        if (excludeObjectId != 0 && !inst.is_tree && inst.object_id == excludeObjectId) {
            continue;
        }

        const auto& colData = meshes[inst.collision_mesh_index];
        const bool hasAnimMeshes = !colData.anim_meshes.empty();
        // Animated meshes can move outside the static rest-pose AABB; check AABB for static octree only
        if (!hasAnimMeshes && !AabbOverlap(minPt, maxPt, inst.world_aabb_min, inst.world_aabb_max)) {
            continue;
        }

        const level::Runtime3daCollisionOctree* octree = colData.PreferredPhysicsOctree();
        if (octree && !octree->nodes.empty() && AabbOverlap(minPt, maxPt, inst.world_aabb_min, inst.world_aabb_max)) {
            // Transform world query AABB into local .3da space (matches ChromeEngine2.c:28268-28277)
            const Vec3 cL = TransformPoint(inst.inv_world_matrix, cW);
            const Vec3 hL = TransformHalfExtents(inst.inv_world_matrix, hW);
            const Vec3 localMin{cL.x - hL.x - 0.01f, cL.y - hL.y - 0.01f, cL.z - hL.z - 0.01f};
            const Vec3 localMax{cL.x + hL.x + 0.01f, cL.y + hL.y + 0.01f, cL.z + hL.z + 0.01f};

            stack.clear();
            stack.push_back(0);
            while (!stack.empty()) {
                const int32_t nodeIdx = stack.back();
                stack.pop_back();
                if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= octree->nodes.size()) {
                    continue;
                }
                const auto& node = octree->nodes[static_cast<size_t>(nodeIdx)];

                if (std::fabs(cL.x - node.center[0]) > hL.x + node.half_extents[0] ||
                    std::fabs(cL.y - node.center[1]) > hL.y + node.half_extents[1] ||
                    std::fabs(cL.z - node.center[2]) > hL.z + node.half_extents[2]) {
                    continue;
                }

                if (node.tri_count > 0) {
                    const size_t start = node.tri_offset;
                    const size_t end = std::min(start + node.tri_count, octree->triangles.size());
                    for (size_t t = start; t < end; ++t) {
                        const auto& tri = octree->triangles[t];
                        if ((tri.material_flags & kSurfaceFlagNoBlockMove) != 0u) {
                            continue;
                        }
                        const Vec3 lv0{tri.v0[0], tri.v0[1], tri.v0[2]};
                        const Vec3 lv1{tri.v0[0] + tri.edge1[0], tri.v0[1] + tri.edge1[1], tri.v0[2] + tri.edge1[2]};
                        const Vec3 lv2{tri.v0[0] + tri.edge2[0], tri.v0[1] + tri.edge2[1], tri.v0[2] + tri.edge2[2]};

                        const float tMinX = std::min({lv0.x, lv1.x, lv2.x});
                        const float tMaxX = std::max({lv0.x, lv1.x, lv2.x});
                        if (tMaxX < localMin.x || tMinX > localMax.x) continue;

                        const float tMinY = std::min({lv0.y, lv1.y, lv2.y});
                        const float tMaxY = std::max({lv0.y, lv1.y, lv2.y});
                        if (tMaxY < localMin.y || tMinY > localMax.y) continue;

                        const float tMinZ = std::min({lv0.z, lv1.z, lv2.z});
                        const float tMaxZ = std::max({lv0.z, lv1.z, lv2.z});
                        if (tMaxZ < localMin.z || tMinZ > localMax.z) continue;

                        const Vec3 wv0 = TransformPoint(inst.world_matrix, lv0);
                        const Vec3 wv1 = TransformPoint(inst.world_matrix, lv1);
                        const Vec3 wv2 = TransformPoint(inst.world_matrix, lv2);
                        const Vec3 crossN = Vec3Cross(Vec3Sub(wv1, wv0), Vec3Sub(wv2, wv0));
                        const float nLen = Vec3Length(crossN);
                        if (nLen < 1e-6f) {
                            continue;
                        }

                        WorldTriangle wt{};
                        wt.v0 = wv0;
                        wt.v1 = wv1;
                        wt.v2 = wv2;
                        wt.normal = Vec3Scale(crossN, 1.0f / nLen);
                        wt.mat_flags = tri.material_flags;
                        wt.surface_id = tri.surface_id;
                        wt.object_id = inst.is_tree ? 0u : inst.object_id;
                        outTris.push_back(wt);
                    }
                }

                for (int c = 0; c < 8; ++c) {
                    if (node.children[c] >= 0) {
                        stack.push_back(node.children[c]);
                    }
                }
            }
        }

        // Animated element collision meshes (doors, gates, lifts)
        // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90 / FUN_10026810)
        if (hasAnimMeshes) {
            for (const auto& am : colData.anim_meshes) {
                const size_t vertCount = am.vertices.size() / 3u;
                const size_t faceCount = am.indices.size() / 3u;
                if (vertCount == 0u || faceCount == 0u) {
                    continue;
                }
                float elemMat[16]{};
                if (elemMatProvider && !inst.is_tree && inst.object_id != 0u) {
                    if (!elemMatProvider(inst.object_id, am.element_index, elemMat)) {
                        continue;
                    }
                } else {
                    std::memcpy(elemMat, inst.world_matrix, sizeof(elemMat));
                }

                // Quick world-space AABB rejection for animated element mesh before per-triangle loop
                // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90)
                float lMinX = am.vertices[0], lMaxX = am.vertices[0];
                float lMinY = am.vertices[1], lMaxY = am.vertices[1];
                float lMinZ = am.vertices[2], lMaxZ = am.vertices[2];
                for (size_t vi = 1; vi < vertCount; ++vi) {
                    const float vx = am.vertices[vi * 3u + 0u];
                    const float vy = am.vertices[vi * 3u + 1u];
                    const float vz = am.vertices[vi * 3u + 2u];
                    if (vx < lMinX) lMinX = vx; else if (vx > lMaxX) lMaxX = vx;
                    if (vy < lMinY) lMinY = vy; else if (vy > lMaxY) lMaxY = vy;
                    if (vz < lMinZ) lMinZ = vz; else if (vz > lMaxZ) lMaxZ = vz;
                }
                const Vec3 lC{(lMinX + lMaxX) * 0.5f, (lMinY + lMaxY) * 0.5f, (lMinZ + lMaxZ) * 0.5f};
                const Vec3 lH{(lMaxX - lMinX) * 0.5f, (lMaxY - lMinY) * 0.5f, (lMaxZ - lMinZ) * 0.5f};
                const Vec3 wC = TransformPoint(elemMat, lC);
                const Vec3 wH = TransformHalfExtents(elemMat, lH);
                if (wC.x + wH.x < minPt.x || wC.x - wH.x > maxPt.x ||
                    wC.y + wH.y < minPt.y || wC.y - wH.y > maxPt.y ||
                    wC.z + wH.z < minPt.z || wC.z - wH.z > maxPt.z) {
                    continue;
                }

                for (size_t fi = 0; fi < faceCount; ++fi) {
                    const uint16_t mflags = (fi < am.mat_flags.size()) ? am.mat_flags[fi] : 0u;
                    if ((mflags & kSurfaceFlagNoBlockMove) != 0u) {
                        continue;
                    }
                    const uint16_t i0 = am.indices[fi * 3u + 0u];
                    const uint16_t i1 = am.indices[fi * 3u + 1u];
                    const uint16_t i2 = am.indices[fi * 3u + 2u];
                    if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
                        continue;
                    }
                    const Vec3 lv0{am.vertices[i0 * 3u], am.vertices[i0 * 3u + 1u], am.vertices[i0 * 3u + 2u]};
                    const Vec3 lv1{am.vertices[i1 * 3u], am.vertices[i1 * 3u + 1u], am.vertices[i1 * 3u + 2u]};
                    const Vec3 lv2{am.vertices[i2 * 3u], am.vertices[i2 * 3u + 1u], am.vertices[i2 * 3u + 2u]};

                    const Vec3 wv0 = TransformPoint(elemMat, lv0);
                    const Vec3 wv1 = TransformPoint(elemMat, lv1);
                    const Vec3 wv2 = TransformPoint(elemMat, lv2);

                    const float tMinX = std::min({wv0.x, wv1.x, wv2.x});
                    const float tMaxX = std::max({wv0.x, wv1.x, wv2.x});
                    if (tMaxX < minPt.x || tMinX > maxPt.x) continue;

                    const float tMinY = std::min({wv0.y, wv1.y, wv2.y});
                    const float tMaxY = std::max({wv0.y, wv1.y, wv2.y});
                    if (tMaxY < minPt.y || tMinY > maxPt.y) continue;

                    const float tMinZ = std::min({wv0.z, wv1.z, wv2.z});
                    const float tMaxZ = std::max({wv0.z, wv1.z, wv2.z});
                    if (tMaxZ < minPt.z || tMinZ > maxPt.z) continue;

                    const Vec3 crossN = Vec3Cross(Vec3Sub(wv1, wv0), Vec3Sub(wv2, wv0));
                    const float nLen = Vec3Length(crossN);
                    if (nLen < 1e-6f) {
                        continue;
                    }

                    WorldTriangle wt{};
                    wt.v0 = wv0;
                    wt.v1 = wv1;
                    wt.v2 = wv2;
                    wt.normal = Vec3Scale(crossN, 1.0f / nLen);
                    wt.mat_flags = mflags;
                    wt.surface_id = (fi < am.mat_surface_ids.size()) ? am.mat_surface_ids[fi] : 0;
                    wt.object_id = inst.is_tree ? 0u : inst.object_id;
                    outTris.push_back(wt);
                }
            }
        }
    }
}

bool RuntimeCollisionWorld::Raycast(const Vec3& start,
                                    const Vec3& end,
                                    Vec3& outHitPoint,
                                    Vec3& outNormal,
                                    float& outT,
                                    uint32_t* outObjectId,
                                    bool twoSided,
                                    uint32_t excludeObjectId,
                                    uint16_t ignoreSurfaceFlags,
                                    bool checkBlocksMove,
                                    RaycastTargetFilter targetFilter,
                                    int16_t* outSurfaceId,
                                    uint16_t* outSurfaceFlags,
                                    const std::function<bool(uint32_t objectId)>& objectFilter,
                                    bool requireFxParticleCollision,
                                    int32_t* outInstanceIndex) const {
    if (instances.empty()) {
        return false;
    }

    const Vec3 rayDir = Vec3Sub(end, start);
    const Vec3 rayMin{std::min(start.x, end.x), std::min(start.y, end.y), std::min(start.z, end.z)};
    const Vec3 rayMax{std::max(start.x, end.x), std::max(start.y, end.y), std::max(start.z, end.z)};

    std::vector<uint32_t> candidates;
    GatherCandidates(*this, rayMin, rayMax, candidates);

    bool hitAny = false;
    float bestT = 1.0f;
    Vec3 bestHit{};
    Vec3 bestNormal{0.0f, 1.0f, 0.0f};
    uint32_t bestObjId = 0;
    int32_t bestInstIdx = -1;
    int16_t bestSurfaceId = 0;
    uint16_t bestSurfaceFlags = 0;

    std::vector<int32_t> stack;
    stack.reserve(64);

    for (uint32_t instIdx : candidates) {
        const auto& inst = instances[instIdx];
        if (!inst.enabled || (checkBlocksMove ? !inst.blocks_move : !inst.blocks_trace)) {
            continue;
        }
        // SRC: ChromeEngine2.c:177992 (FUN_1016e180 sets local_128[1] = 0x2000), 19184/19300 (FUN_100105d0 mask 0x2009),
        //      19409 (FUN_10010ab0 always tests CTrees via FUN_10010980 without 0x2000), JavaChromeEngine/Enums/EFlags.java:63
        if (requireFxParticleCollision && !inst.is_tree && !inst.blocks_fx_particle) {
            continue;
        }
        // SRC: ChromeEngine2.c:19300-19335 (FUN_100105d0 TraceObjects skips CTrees; FUN_10010980 TraceTrees tests CTrees only)
        if (targetFilter == RaycastTargetFilter::ObjectsOnly && inst.is_tree) {
            continue;
        }
        if (targetFilter == RaycastTargetFilter::TreesOnly && !inst.is_tree) {
            continue;
        }
        if (excludeObjectId != 0 && !inst.is_tree && inst.object_id == excludeObjectId) {
            continue;
        }
        // SRC: ChromeEngine2.c:19301 (FUN_100105d0 pre-filters object flags before accepting hit)
        if (objectFilter && !inst.is_tree && !objectFilter(inst.object_id)) {
            continue;
        }
        if (!RayIntersectsAabb(start, rayDir, inst.world_aabb_min, inst.world_aabb_max, bestT)) {
            continue;
        }

        const level::Runtime3daCollisionOctree* octree = checkBlocksMove
            ? meshes[inst.collision_mesh_index].PreferredPhysicsOctree()
            : meshes[inst.collision_mesh_index].PreferredRayOctree();
        if (!octree || octree->nodes.empty()) {
            continue;
        }

        const Vec3 localStart = TransformPoint(inst.inv_world_matrix, start);
        const Vec3 localEnd = TransformPoint(inst.inv_world_matrix, end);
        const Vec3 localDir = Vec3Sub(localEnd, localStart);

        stack.clear();
        stack.push_back(0);
        while (!stack.empty()) {
            const int32_t nodeIdx = stack.back();
            stack.pop_back();
            if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= octree->nodes.size()) {
                continue;
            }
            const auto& node = octree->nodes[static_cast<size_t>(nodeIdx)];
            const Vec3 nodeMin{
                node.center[0] - node.half_extents[0],
                node.center[1] - node.half_extents[1],
                node.center[2] - node.half_extents[2]
            };
            const Vec3 nodeMax{
                node.center[0] + node.half_extents[0],
                node.center[1] + node.half_extents[1],
                node.center[2] + node.half_extents[2]
            };
            if (!RayIntersectsAabb(localStart, localDir, nodeMin, nodeMax, bestT)) {
                continue;
            }

            if (node.tri_count > 0) {
                const size_t tStart = node.tri_offset;
                const size_t tEnd = std::min(tStart + node.tri_count, octree->triangles.size());
                for (size_t ti = tStart; ti < tEnd; ++ti) {
                    const auto& tri = octree->triangles[ti];
                    if (ignoreSurfaceFlags != 0u && (tri.material_flags & ignoreSurfaceFlags) != 0u) {
                        continue;
                    }
                    const Vec3 v0{tri.v0[0], tri.v0[1], tri.v0[2]};
                    const Vec3 e1{tri.edge1[0], tri.edge1[1], tri.edge1[2]};
                    const Vec3 e2{tri.edge2[0], tri.edge2[1], tri.edge2[2]};

                    const Vec3 pvec = Vec3Cross(localDir, e2);
                    const float det = Vec3Dot(e1, pvec);
                    if (twoSided) {
                        if (std::fabs(det) < 1e-7f) continue;
                    } else {
                        if (det < 1e-7f) continue;
                    }

                    const float invDet = 1.0f / det;
                    const Vec3 tvec = Vec3Sub(localStart, v0);
                    const float u = Vec3Dot(tvec, pvec) * invDet;
                    if (u < -1e-5f || u > 1.0f + 1e-5f) continue;

                    const Vec3 qvec = Vec3Cross(tvec, e1);
                    const float v = Vec3Dot(localDir, qvec) * invDet;
                    if (v < -1e-5f || u + v > 1.0f + 1e-5f) continue;

                    const float t = Vec3Dot(e2, qvec) * invDet;
                    if (t >= 0.0f && t < bestT) {
                        const Vec3 wv0 = TransformPoint(inst.world_matrix, v0);
                        const Vec3 wv1 = TransformPoint(inst.world_matrix, Vec3Add(v0, e1));
                        const Vec3 wv2 = TransformPoint(inst.world_matrix, Vec3Add(v0, e2));
                        Vec3 wNormal = Vec3Normalize(Vec3Cross(Vec3Sub(wv1, wv0), Vec3Sub(wv2, wv0)), {0.0f, 1.0f, 0.0f});
                        if (twoSided && Vec3Dot(wNormal, rayDir) > 0.0f) {
                            wNormal = Vec3Scale(wNormal, -1.0f);
                        }

                        bestT = t;
                        bestHit = Vec3Add(start, Vec3Scale(rayDir, t));
                        bestNormal = wNormal;
                        bestObjId = inst.is_tree ? 0u : inst.object_id;
                        bestInstIdx = static_cast<int32_t>(instIdx);
                        bestSurfaceId = tri.surface_id;
                        bestSurfaceFlags = tri.material_flags;
                        hitAny = true;
                    }
                }
            }

            for (int c = 0; c < 8; ++c) {
                if (node.children[c] >= 0) {
                    stack.push_back(node.children[c]);
                }
            }
        }
    }

    if (hitAny) {
        outHitPoint = bestHit;
        outNormal = bestNormal;
        outT = bestT;
        if (outObjectId) {
            *outObjectId = bestObjId;
        }
        if (outInstanceIndex) {
            *outInstanceIndex = bestInstIdx;
        }
        if (outSurfaceId) {
            *outSurfaceId = bestSurfaceId;
        }
        if (outSurfaceFlags) {
            *outSurfaceFlags = bestSurfaceFlags;
        }
    }
    return hitAny;
}

int32_t RuntimeCollisionWorld::FindInstanceByObjectId(uint32_t objectId) const {
    if (objectId == 0) {
        return -1;
    }
    for (size_t i = 0; i < instances.size(); ++i) {
        if (!instances[i].is_tree && instances[i].object_id == objectId) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

bool RuntimeCollisionWorld::SetInstanceEnabled(uint32_t instanceIndex, bool enabled) {
    if (instanceIndex >= instances.size()) {
        return false;
    }
    instances[instanceIndex].enabled = enabled;
    return true;
}

bool RuntimeCollisionWorld::SetInstanceTransform(uint32_t instanceIndex, const float worldMatrix[16]) {
    if (instanceIndex >= instances.size() || !worldMatrix) {
        return false;
    }
    auto& inst = instances[instanceIndex];
    const auto& colData = meshes[inst.collision_mesh_index];
    const level::Runtime3daCollisionOctree* physOctree = colData.PreferredPhysicsOctree();
    const level::Runtime3daCollisionOctree* rayOctree = colData.PreferredRayOctree();
    const bool hasAnimMeshes = !colData.anim_meshes.empty();
    if ((!physOctree || physOctree->nodes.empty()) && (!rayOctree || rayOctree->nodes.empty()) && !hasAnimMeshes) {
        return false;
    }

    float invM[16];
    if (!InvertMat4(worldMatrix, invM)) {
        return false;
    }

    std::memcpy(inst.world_matrix, worldMatrix, sizeof(inst.world_matrix));
    std::memcpy(inst.inv_world_matrix, invM, sizeof(inst.inv_world_matrix));

    auto computeOctreeWorldBounds = [&](const level::Runtime3daCollisionOctree* oct, Vec3& outMin, Vec3& outMax) {
        const auto& root = oct->nodes[0];
        const Vec3 localCenter{root.center[0], root.center[1], root.center[2]};
        const Vec3 localHalf{root.half_extents[0], root.half_extents[1], root.half_extents[2]};
        const Vec3 worldCenter = TransformPoint(inst.world_matrix, localCenter);
        const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, localHalf);
        outMin = Vec3Sub(worldCenter, worldHalf);
        outMax = Vec3Add(worldCenter, worldHalf);
    };

    bool hasBounds = false;
    auto expandBounds = [&](const Vec3& bMin, const Vec3& bMax) {
        if (!hasBounds) {
            inst.world_aabb_min = bMin;
            inst.world_aabb_max = bMax;
            hasBounds = true;
        } else {
            inst.world_aabb_min = {std::min(inst.world_aabb_min.x, bMin.x), std::min(inst.world_aabb_min.y, bMin.y), std::min(inst.world_aabb_min.z, bMin.z)};
            inst.world_aabb_max = {std::max(inst.world_aabb_max.x, bMax.x), std::max(inst.world_aabb_max.y, bMax.y), std::max(inst.world_aabb_max.z, bMax.z)};
        }
    };

    auto isFiniteVec3 = [](const Vec3& v) -> bool {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };

    // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90), 275325 (FUN_10207c60)
    if (physOctree && !physOctree->nodes.empty() && !physOctree->triangles.empty()) {
        Vec3 bMin{}, bMax{};
        computeOctreeWorldBounds(physOctree, bMin, bMax);
        if (isFiniteVec3(bMin) && isFiniteVec3(bMax)) {
            expandBounds(bMin, bMax);
        }
    }
    if (rayOctree && rayOctree != physOctree && !rayOctree->nodes.empty() && !rayOctree->triangles.empty()) {
        Vec3 rMin{}, rMax{};
        computeOctreeWorldBounds(rayOctree, rMin, rMax);
        if (isFiniteVec3(rMin) && isFiniteVec3(rMax)) {
            expandBounds(rMin, rMax);
        }
    }
    if (hasAnimMeshes) {
        if (colData.has_anim_bounds) {
            const Vec3 localCenter{
                0.5f * (colData.anim_bounds_min[0] + colData.anim_bounds_max[0]),
                0.5f * (colData.anim_bounds_min[1] + colData.anim_bounds_max[1]),
                0.5f * (colData.anim_bounds_min[2] + colData.anim_bounds_max[2])
            };
            const Vec3 localHalf{
                0.5f * (colData.anim_bounds_max[0] - colData.anim_bounds_min[0]),
                0.5f * (colData.anim_bounds_max[1] - colData.anim_bounds_min[1]),
                0.5f * (colData.anim_bounds_max[2] - colData.anim_bounds_min[2])
            };
            const Vec3 worldCenter = TransformPoint(inst.world_matrix, localCenter);
            const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, localHalf);
            expandBounds(Vec3Sub(worldCenter, worldHalf), Vec3Add(worldCenter, worldHalf));
        } else {
            float maxR = 0.0f;
            for (const auto& am : colData.anim_meshes) {
                const size_t vc = am.vertices.size() / 3u;
                for (size_t vi = 0; vi < vc; ++vi) {
                    const float vx = am.vertices[vi * 3u + 0u];
                    const float vy = am.vertices[vi * 3u + 1u];
                    const float vz = am.vertices[vi * 3u + 2u];
                    const float r = std::sqrt(vx * vx + vy * vy + vz * vz);
                    if (r > maxR) maxR = r;
                }
            }
            const Vec3 worldCenter = TransformPoint(inst.world_matrix, {0.0f, 0.0f, 0.0f});
            const Vec3 worldHalf = TransformHalfExtents(inst.world_matrix, {maxR, maxR, maxR});
            expandBounds(Vec3Sub(worldCenter, worldHalf), Vec3Add(worldCenter, worldHalf));
        }
    }

    // Ensure moved dynamic instances are always visible to broad-phase queries
    if (grid_w > 0 && grid_h > 0) {
        if (std::find(large_instances.begin(), large_instances.end(), instanceIndex) == large_instances.end()) {
            large_instances.push_back(instanceIndex);
        }
    }
    return true;
}

} // namespace chrome::scene
