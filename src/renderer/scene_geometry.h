#pragma once

#include "level/heightmap_loader.h"
#include "level/level_map_loader.h"
#include "level/lightmap_loader.h"
#include "level/mesh_3da_loader.h"
#include "renderer/lightmap_atlas.h"
#include "renderer/vulkan_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace chrome::renderer {

struct TerrainSectorRange {
    uint32_t sector_x = 0;
    uint32_t sector_z = 0;
    uint32_t first_index = 0;
    uint32_t index_count = 0;
    float aabb_min[3] = {0.0f, 0.0f, 0.0f};
    float aabb_max[3] = {0.0f, 0.0f, 0.0f};
};

struct BuiltTerrainGeometry {
    std::vector<GpuVertex3D> vertices;
    std::vector<uint32_t> indices;
    std::vector<TerrainSectorRange> sectors; // 16x16 sectors of 32x32 quads
    float height_scale_applied = 1.0f;
    float world_min_y = 0.0f;
    float world_max_y = 0.0f;
};

struct BuiltSubmesh {
    std::string material_name;
    std::string element_name;
    uint32_t element_index = 0;
    uint32_t surface_index = 0;
    bool is_skinned = false;
    std::vector<GpuVertex3D> vertices;
    std::vector<uint32_t> indices;
    bool has_lightmap = false;
    uint32_t lightmap_bank_index = 0;
};

// Builds 3D terrain mesh from RuntimeHeightMap (513x513) and RuntimeTerrainDescriptor (16x16 sectors)
bool BuildTerrainGeometry(const chrome::level::RuntimeHeightMap& heightMap,
                          const chrome::level::RuntimeTerrainDescriptor& desc,
                          BuiltTerrainGeometry& outGeo,
                          std::string& outError);

// Builds CTerrain infinite horizon plane: 4 outer strips at Y=0 extending from [0..sizeX]x[0..sizeZ]
// out to +-outerExtent (1000000 cm) plus base quad at Y=-1 under the heightmap.
// SRC: ChromeEngine2.c:33620-34470 (FUN_1002f160 CTerrain::RenderHorizon, FUN_1002f1a0)
bool BuildTerrainHorizonGeometry(const chrome::level::RuntimeTerrainDescriptor& desc,
                                 std::vector<GpuVertex3D>& outVerts,
                                 std::vector<uint32_t>& outIndices,
                                 float outerExtent = 1000000.0f);

// Builds renderable submeshes from a .3da mesh, optionally applying baked lightmap geometry & remapped UVs.
// Set bakeElementRestTransform=false for keyframe-animated objects (doors, gates) whose element matrices are updated per frame.
bool Build3daSubmeshes(const chrome::level::Runtime3daMesh& mesh,
                       const chrome::level::RuntimeLightmapFile* optionalLmap,
                       RuntimeLightmapAtlas* optionalAtlas,
                       std::vector<BuiltSubmesh>& outSubmeshes,
                       std::string& outError,
                       bool bakeElementRestTransform = true);

// 2-bone Q15 Linear Blend Skinning on CPU for skinned .3da surfaces (type == 2)
// SRC: ChromeEngine2.c:287993-288010, RE-015
void SkinSurfaceCpu(const chrome::level::Runtime3daSurface& surface,
                    const std::vector<std::array<float, 16>>& boneSkinPalette,
                    std::vector<float>& outPositions,
                    std::vector<float>& outNormals);

// Computes whole-object local AABB (center, half-extents, max axis extent) across all built submeshes.
// For unbaked rigid-animated elements (type == 1 with has_rest_transform), applies element rest_matrix
// so the local AABB matches model rest space.
// SRC: ChromeEngine2.c:55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB),
//      20222-20228 (FUN_1001a8e0 whole-object AABB extent)
inline bool ComputeSubmeshesLocalAabb(const chrome::level::Runtime3daMesh& mesh,
                                      const std::vector<BuiltSubmesh>& subs,
                                      bool restTransformBaked,
                                      float outCenter[3],
                                      float outHalf[3],
                                      float& outMaxExtent) {
    float objMin[3] = {1e30f, 1e30f, 1e30f};
    float objMax[3] = {-1e30f, -1e30f, -1e30f};
    bool hasVerts = false;
    for (const auto& sub : subs) {
        const chrome::level::Runtime3daElement* restElem = nullptr;
        if (!restTransformBaked && !sub.is_skinned && sub.element_index < mesh.elements.size()) {
            const auto& el = mesh.elements[sub.element_index];
            if (el.type == 1u && el.has_rest_transform) {
                restElem = &el;
            }
        }
        for (const auto& v : sub.vertices) {
            float px = v.pos[0];
            float py = v.pos[1];
            float pz = v.pos[2];
            if (restElem != nullptr) {
                const float* m = restElem->rest_matrix;
                const float tx = m[0] * px + m[4] * py + m[8]  * pz + m[12];
                const float ty = m[1] * px + m[5] * py + m[9]  * pz + m[13];
                const float tz = m[2] * px + m[6] * py + m[10] * pz + m[14];
                px = tx;
                py = ty;
                pz = tz;
            }
            objMin[0] = std::min(objMin[0], px);
            objMin[1] = std::min(objMin[1], py);
            objMin[2] = std::min(objMin[2], pz);
            objMax[0] = std::max(objMax[0], px);
            objMax[1] = std::max(objMax[1], py);
            objMax[2] = std::max(objMax[2], pz);
            hasVerts = true;
        }
    }
    if (!hasVerts) {
        outCenter[0] = outCenter[1] = outCenter[2] = 0.0f;
        outHalf[0] = outHalf[1] = outHalf[2] = 0.0f;
        outMaxExtent = 0.0f;
        return false;
    }
    outCenter[0] = (objMin[0] + objMax[0]) * 0.5f;
    outCenter[1] = (objMin[1] + objMax[1]) * 0.5f;
    outCenter[2] = (objMin[2] + objMax[2]) * 0.5f;
    outHalf[0] = (objMax[0] - objMin[0]) * 0.5f;
    outHalf[1] = (objMax[1] - objMin[1]) * 0.5f;
    outHalf[2] = (objMax[2] - objMin[2]) * 0.5f;
    outMaxExtent = std::max({objMax[0] - objMin[0], objMax[1] - objMin[1], objMax[2] - objMin[2]});
    return true;
}

// Transforms local AABB (center, half-extents) into world-space AABB center & half-extents (Arvo method).
// SRC: ChromeEngine2.c:55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB)
inline void ComputeWorldAabbCenterHalf(const float localCenter[3],
                                       const float localHalf[3],
                                       const float basisRight[3],
                                       const float basisUp[3],
                                       const float basisForward[3],
                                       const float scale[3],
                                       const float worldPos[3],
                                       float outWorldCenter[3],
                                       float outWorldHalf[3]) {
    const float sx = (scale[0] != 0.0f) ? scale[0] : 1.0f;
    const float sy = (scale[1] != 0.0f) ? scale[1] : 1.0f;
    const float sz = (scale[2] != 0.0f) ? scale[2] : 1.0f;
    const float m00 = basisRight[0] * sx,   m10 = basisRight[1] * sx,   m20 = basisRight[2] * sx;
    const float m01 = basisUp[0] * sy,      m11 = basisUp[1] * sy,      m21 = basisUp[2] * sy;
    const float m02 = basisForward[0] * sz, m12 = basisForward[1] * sz, m22 = basisForward[2] * sz;

    outWorldCenter[0] = localCenter[0] * m00 + localCenter[1] * m01 + localCenter[2] * m02 + worldPos[0];
    outWorldCenter[1] = localCenter[0] * m10 + localCenter[1] * m11 + localCenter[2] * m12 + worldPos[1];
    outWorldCenter[2] = localCenter[0] * m20 + localCenter[1] * m21 + localCenter[2] * m22 + worldPos[2];

    outWorldHalf[0] = std::fabs(m00) * localHalf[0] + std::fabs(m01) * localHalf[1] + std::fabs(m02) * localHalf[2];
    outWorldHalf[1] = std::fabs(m10) * localHalf[0] + std::fabs(m11) * localHalf[1] + std::fabs(m12) * localHalf[2];
    outWorldHalf[2] = std::fabs(m20) * localHalf[0] + std::fabs(m21) * localHalf[1] + std::fabs(m22) * localHalf[2];
}

// Whole-object camera frustum + r_dist_cull test centered on world-space AABB center.
// SRC: ChromeEngine2.c:20193-20246 (FUN_1001a8e0 -> FUN_10039af0 frustum + r_dist_cull),
//      55453-55515 (FUN_10058e50 CControlObject::GetWorldAABB)
inline bool ShouldCullObjectByCameraFrustum(const float worldCenter[3],
                                            float objRadius,
                                            float objWorldMaxExtent,
                                            const float camPos[3],
                                            const float camLook[3],
                                            const float camRight[3],
                                            const float camUp[3],
                                            float effectiveFar,
                                            float camProj00,
                                            float camInvProj00,
                                            float camInvF,
                                            float camHorizRadiusScale,
                                            float camVertRadiusScale,
                                            bool meshCullSizeEnable,
                                            float meshCullSizePx,
                                            bool dynamicShadowsActive) {
    const float dx = worldCenter[0] - camPos[0];
    const float dy = worldCenter[1] - camPos[1];
    const float dz = worldCenter[2] - camPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    const float dist = std::sqrt(distSq);

    // SRC: ChromeEngine2.c:285041-285075 (FUN_10217240 infinite-far projection), 15205-15224 (FUN_1000a940)
    // effectiveFar <= 0 disables far-plane distance culling (only side/near frustum & r_dist_cull apply).
    const bool culledByFar = (effectiveFar > 0.0f) && (dist > effectiveFar + objRadius);
    const bool culledByDistSize =
        meshCullSizeEnable &&
        objWorldMaxExtent > 0.0f &&
        distSq >= 1.225e+07f &&
        (objWorldMaxExtent * std::fabs(camProj00)) < (dist * meshCullSizePx * 0.003125f);

    bool culledByFrustum = false;
    if (!culledByFar && !culledByDistSize) {
        const float zCam = dx * camLook[0] + dy * camLook[1] + dz * camLook[2];
        if (zCam < -objRadius) {
            culledByFrustum = true;
        } else {
            const float xCam = dx * camRight[0] + dy * camRight[1] + dz * camRight[2];
            const float yCam = dx * camUp[0] + dy * camUp[1] + dz * camUp[2];
            const float zPos = std::max(0.0f, zCam);
            if (std::fabs(xCam) > zPos * camInvProj00 + objRadius * camHorizRadiusScale ||
                std::fabs(yCam) > zPos * camInvF + objRadius * camVertRadiusScale) {
                culledByFrustum = true;
            }
        }
    }

    // Keep dynamic shadow casters within sun shadow ortho radius (kShadowRadius=6000 + 1800 ahead = 7800 cm)
    const bool inShadowRange = dynamicShadowsActive && (dist <= 8000.0f + objRadius);
    return (culledByFar || culledByDistSize || culledByFrustum) && !inShadowRange;
}

} // namespace chrome::renderer
