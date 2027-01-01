#include "renderer/scene_geometry.h"

#include "core/diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace chrome::renderer {

namespace {

bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool StartsWithIgnoreCase(const std::string& s, const char* prefix) {
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (i >= s.size()) return false;
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

void ApplyRestMatrix(const float m[16], float pos[3], float norm[3]) {
    const float px = pos[0], py = pos[1], pz = pos[2];
    pos[0] = m[0] * px + m[4] * py + m[8]  * pz + m[12];
    pos[1] = m[1] * px + m[5] * py + m[9]  * pz + m[13];
    pos[2] = m[2] * px + m[6] * py + m[10] * pz + m[14];

    const float nx = norm[0], ny = norm[1], nz = norm[2];
    float rnx = m[0] * nx + m[4] * ny + m[8]  * nz;
    float rny = m[1] * nx + m[5] * ny + m[9]  * nz;
    float rnz = m[2] * nx + m[6] * ny + m[10] * nz;
    const float len = std::sqrt(rnx * rnx + rny * rny + rnz * rnz);
    if (len > 1e-6f) {
        norm[0] = rnx / len;
        norm[1] = rny / len;
        norm[2] = rnz / len;
    }
}

void ComputeFallbackNormals(std::vector<GpuVertex3D>& verts, const std::vector<uint32_t>& indices) {
    for (auto& v : verts) {
        v.normal[0] = 0.0f;
        v.normal[1] = 0.0f;
        v.normal[2] = 0.0f;
    }
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t i0 = indices[i + 0];
        const uint32_t i1 = indices[i + 1];
        const uint32_t i2 = indices[i + 2];
        if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size()) continue;
        const float ax = verts[i1].pos[0] - verts[i0].pos[0];
        const float ay = verts[i1].pos[1] - verts[i0].pos[1];
        const float az = verts[i1].pos[2] - verts[i0].pos[2];
        const float bx = verts[i2].pos[0] - verts[i0].pos[0];
        const float by = verts[i2].pos[1] - verts[i0].pos[1];
        const float bz = verts[i2].pos[2] - verts[i0].pos[2];
        const float nx = ay * bz - az * by;
        const float ny = az * bx - ax * bz;
        const float nz = ax * by - ay * bx;
        for (uint32_t idx : {i0, i1, i2}) {
            verts[idx].normal[0] += nx;
            verts[idx].normal[1] += ny;
            verts[idx].normal[2] += nz;
        }
    }
    for (auto& v : verts) {
        const float len = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (len > 1e-6f) {
            v.normal[0] /= len;
            v.normal[1] /= len;
            v.normal[2] /= len;
        } else {
            v.normal[0] = 0.0f;
            v.normal[1] = 1.0f;
            v.normal[2] = 0.0f;
        }
    }
}

} // namespace

bool BuildTerrainGeometry(const chrome::level::RuntimeHeightMap& heightMap,
                          const chrome::level::RuntimeTerrainDescriptor& desc,
                          BuiltTerrainGeometry& outGeo,
                          std::string& outError) {
    outGeo = BuiltTerrainGeometry{};
    if (heightMap.width < 2 || heightMap.height < 2 ||
        heightMap.heights.size() != static_cast<size_t>(heightMap.width) * heightMap.height) {
        outError = "Invalid heightmap dimensions";
        return false;
    }

    const uint32_t w = heightMap.width;
    const uint32_t h = heightMap.height;
    const float sizeX = (desc.size[0] > 0.0f) ? desc.size[0] : 70000.0f;
    const float sizeY = (desc.size[1] > 0.0f) ? desc.size[1] : 10000.0f;
    const float sizeZ = (desc.size[2] > 0.0f) ? desc.size[2] : 70000.0f;
    const float detailTile = (desc.detail_tile > 0.0f) ? desc.detail_tile : 65.0f;

    // ChromeEngine2.dll FUN_100318f0 multiplies raw .height samples ([0..255]) by 1/255 (0.003921569f),
    // and CTerrain FUN_10033a70 scales normalized [0..1] heights by terrain size_y (desc.size[1]).
    const float hScale = sizeY / 255.0f;
    outGeo.height_scale_applied = hScale;

    const float stepX = sizeX / static_cast<float>(w - 1u);
    const float stepZ = sizeZ / static_cast<float>(h - 1u);
    const float invWm1 = 1.0f / static_cast<float>(w - 1u);
    const float invHm1 = 1.0f / static_cast<float>(h - 1u);

    auto sampleY = [&](int ix, int iz) -> float {
        const uint32_t cx = static_cast<uint32_t>(std::clamp(ix, 0, static_cast<int>(w) - 1));
        const uint32_t cz = static_cast<uint32_t>(std::clamp(iz, 0, static_cast<int>(h) - 1));
        return heightMap.heights[static_cast<size_t>(cz) * w + cx] * hScale;
    };

    outGeo.vertices.resize(static_cast<size_t>(w) * h);
    float minY = std::numeric_limits<float>::max();
    float maxY = std::numeric_limits<float>::lowest();

    for (uint32_t iz = 0; iz < h; ++iz) {
        for (uint32_t ix = 0; ix < w; ++ix) {
            const float wx = static_cast<float>(ix) * stepX;
            const float wz = static_cast<float>(iz) * stepZ;
            const float wy = sampleY(static_cast<int>(ix), static_cast<int>(iz));
            minY = std::min(minY, wy);
            maxY = std::max(maxY, wy);

            // Central-difference normal: n = normalize(vec3(hL - hR, 2*step_xz, hD - hU))
            const float hL = sampleY(static_cast<int>(ix) - 1, static_cast<int>(iz));
            const float hR = sampleY(static_cast<int>(ix) + 1, static_cast<int>(iz));
            const float hD = sampleY(static_cast<int>(ix), static_cast<int>(iz) - 1);
            const float hU = sampleY(static_cast<int>(ix), static_cast<int>(iz) + 1);
            const float nx = hL - hR;
            const float ny = 2.0f * (0.5f * (stepX + stepZ));
            const float nz = hD - hU;
            const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
            const float invN = (nLen > 1e-6f) ? (1.0f / nLen) : 1.0f;

            const float u = static_cast<float>(ix) * invWm1;
            const float v = static_cast<float>(iz) * invHm1;

            GpuVertex3D& vert = outGeo.vertices[static_cast<size_t>(iz) * w + ix];
            vert.pos[0] = wx;
            vert.pos[1] = wy;
            vert.pos[2] = wz;
            vert.normal[0] = nx * invN;
            vert.normal[1] = ny * invN;
            vert.normal[2] = nz * invN;
            vert.uv0[0] = u;
            vert.uv0[1] = v;
            vert.uv1[0] = u * detailTile;
            vert.uv1[1] = v * detailTile;
            vert.uv_lmap[0] = u;
            vert.uv_lmap[1] = v;
        }
    }
    outGeo.world_min_y = minY;
    outGeo.world_max_y = maxY;

    // Partition into 16x16 sectors of 32x32 quads (matching CTerrain FUN_10033a70)
    const uint32_t quadsX = w - 1u;
    const uint32_t quadsZ = h - 1u;
    const uint32_t sectorQuads = 32u;
    const uint32_t sectorsX = (quadsX + sectorQuads - 1u) / sectorQuads;
    const uint32_t sectorsZ = (quadsZ + sectorQuads - 1u) / sectorQuads;

    outGeo.indices.reserve(static_cast<size_t>(quadsX) * quadsZ * 6u);
    outGeo.sectors.reserve(static_cast<size_t>(sectorsX) * sectorsZ);

    for (uint32_t sz = 0; sz < sectorsZ; ++sz) {
        for (uint32_t sx = 0; sx < sectorsX; ++sx) {
            const uint32_t x0 = sx * sectorQuads;
            const uint32_t z0 = sz * sectorQuads;
            const uint32_t x1 = std::min(x0 + sectorQuads, quadsX);
            const uint32_t z1 = std::min(z0 + sectorQuads, quadsZ);

            TerrainSectorRange sec{};
            sec.sector_x = sx;
            sec.sector_z = sz;
            sec.first_index = static_cast<uint32_t>(outGeo.indices.size());
            sec.aabb_min[0] = static_cast<float>(x0) * stepX;
            sec.aabb_min[1] = std::numeric_limits<float>::max();
            sec.aabb_min[2] = static_cast<float>(z0) * stepZ;
            sec.aabb_max[0] = static_cast<float>(x1) * stepX;
            sec.aabb_max[1] = std::numeric_limits<float>::lowest();
            sec.aabb_max[2] = static_cast<float>(z1) * stepZ;

            for (uint32_t iz = z0; iz < z1; ++iz) {
                for (uint32_t ix = x0; ix < x1; ++ix) {
                    const uint32_t v00 = iz * w + ix;
                    const uint32_t v10 = iz * w + (ix + 1u);
                    const uint32_t v01 = (iz + 1u) * w + ix;
                    const uint32_t v11 = (iz + 1u) * w + (ix + 1u);

                    // CCW from above (+Y normal in RH Y-up): (v00, v01, v10), (v10, v01, v11)
                    outGeo.indices.push_back(v00);
                    outGeo.indices.push_back(v01);
                    outGeo.indices.push_back(v10);
                    outGeo.indices.push_back(v10);
                    outGeo.indices.push_back(v01);
                    outGeo.indices.push_back(v11);

                    for (uint32_t vi : {v00, v10, v01, v11}) {
                        const float y = outGeo.vertices[vi].pos[1];
                        sec.aabb_min[1] = std::min(sec.aabb_min[1], y);
                        sec.aabb_max[1] = std::max(sec.aabb_max[1], y);
                    }
                }
            }

            sec.index_count = static_cast<uint32_t>(outGeo.indices.size()) - sec.first_index;
            outGeo.sectors.push_back(sec);
        }
    }

    return true;
}

bool BuildTerrainHorizonGeometry(const chrome::level::RuntimeTerrainDescriptor& desc,
                                 std::vector<GpuVertex3D>& outVerts,
                                 std::vector<uint32_t>& outIndices,
                                 float outerExtent) {
    // SRC: ChromeEngine2.c:33728-33736 (TexMtx0 = 1/sizeX, 1/sizeZ; TexMtx1 = detail_tile/sizeX, detail_tile/sizeZ),
    //      33850-34460 (FUN_1002f1a0: 4 outer horizon strips at Y=0 out to 0x49742400 = 1e6 + base quad at Y=-1.0)
    outVerts.clear();
    outIndices.clear();
    const float sizeX = (desc.size[0] > 0.0f) ? desc.size[0] : 70000.0f;
    const float sizeZ = (desc.size[2] > 0.0f) ? desc.size[2] : 70000.0f;
    const float detailTile = (desc.detail_tile > 0.0f) ? desc.detail_tile : 65.0f;
    const float invSizeX = 1.0f / sizeX;
    const float invSizeZ = 1.0f / sizeZ;
    const float L = (outerExtent > 0.0f) ? outerExtent : 1000000.0f;

    auto makeVert = [&](float x, float y, float z) -> GpuVertex3D {
        GpuVertex3D v{};
        v.pos[0] = x;
        v.pos[1] = y;
        v.pos[2] = z;
        v.normal[0] = 0.0f;
        v.normal[1] = 1.0f;
        v.normal[2] = 0.0f;
        v.uv0[0] = x * invSizeX;
        v.uv0[1] = z * invSizeZ;
        v.uv1[0] = x * detailTile * invSizeX;
        v.uv1[1] = z * detailTile * invSizeZ;
        v.uv_lmap[0] = 0.5f;
        v.uv_lmap[1] = 0.5f;
        return v;
    };

    auto pushQuad = [&](const GpuVertex3D& v0, const GpuVertex3D& v1,
                        const GpuVertex3D& v2, const GpuVertex3D& v3) {
        const uint32_t base = static_cast<uint32_t>(outVerts.size());
        outVerts.push_back(v0);
        outVerts.push_back(v1);
        outVerts.push_back(v2);
        outVerts.push_back(v3);
        outIndices.push_back(base + 0u);
        outIndices.push_back(base + 1u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 0u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 3u);
    };

    outVerts.reserve(20);
    outIndices.reserve(30);

    // 4 outer trapezoids at Y = 0.0f surrounding [0, sizeX] x [0, sizeZ] out to [-L, sizeX+L] x [-L, sizeZ+L]
    const GpuVertex3D i0 = makeVert(0.0f, 0.0f, 0.0f);
    const GpuVertex3D i1 = makeVert(sizeX, 0.0f, 0.0f);
    const GpuVertex3D i2 = makeVert(sizeX, 0.0f, sizeZ);
    const GpuVertex3D i3 = makeVert(0.0f, 0.0f, sizeZ);
    const GpuVertex3D o0 = makeVert(-L, 0.0f, -L);
    const GpuVertex3D o1 = makeVert(sizeX + L, 0.0f, -L);
    const GpuVertex3D o2 = makeVert(sizeX + L, 0.0f, sizeZ + L);
    const GpuVertex3D o3 = makeVert(-L, 0.0f, sizeZ + L);

    pushQuad(o0, o3, i3, i0); // -X West horizon strip (FUN_1002f1a0:33850-33978)
    pushQuad(i3, o3, o2, i2); // +Z North horizon strip (FUN_1002f1a0:33980-34106)
    pushQuad(i1, i2, o2, o1); // +X East horizon strip (FUN_1002f1a0:34108-34234)
    pushQuad(o0, i0, i1, o1); // -Z South horizon strip (FUN_1002f1a0:34236-34362)

    // Base quad underneath [0, sizeX] x [0, sizeZ] at Y = -1.0f (0xbf800000, FUN_1002f1a0:34365-34460)
    pushQuad(makeVert(0.0f, -1.0f, 0.0f),
             makeVert(0.0f, -1.0f, sizeZ),
             makeVert(sizeX, -1.0f, sizeZ),
             makeVert(sizeX, -1.0f, 0.0f));

    return true;
}

bool Build3daSubmeshes(const chrome::level::Runtime3daMesh& mesh,
                       const chrome::level::RuntimeLightmapFile* optionalLmap,
                       RuntimeLightmapAtlas* optionalAtlas,
                       std::vector<BuiltSubmesh>& outSubmeshes,
                       std::string& outError,
                       bool bakeElementRestTransform) {
    outSubmeshes.clear();

    // Collect base names of LOD 0 elements (<base>_0) so lower LOD duplicates (<base>_1..9) are skipped.
    std::unordered_set<std::string> lod0Bases;
    for (const auto& elem : mesh.elements) {
        if ((elem.type != 1u && elem.type != 2u) || elem.surfaces.empty()) {
            continue;
        }
        if (elem.name.size() > 2 &&
            elem.name[elem.name.size() - 2] == '_' &&
            elem.name.back() == '0') {
            lod0Bases.insert(ToLowerAscii(elem.name.substr(0, elem.name.size() - 2)));
        }
    }

    for (size_t elemIdx = 0; elemIdx < mesh.elements.size(); ++elemIdx) {
        const auto& elem = mesh.elements[elemIdx];
        if ((elem.type != 1u && elem.type != 2u) || elem.surfaces.empty()) {
            continue;
        }
        // Skip physics-only CollisionHull elements (ChromeEngine2.c:26755, 288676)
        if (StartsWithIgnoreCase(elem.name, "CollisionHull")) {
            continue;
        }
        // Skip lower LOD variants (<base>_1..9) when <base>_0 is present in the same 3DA
        if (elem.name.size() > 2 &&
            elem.name[elem.name.size() - 2] == '_' &&
            elem.name.back() >= '1' && elem.name.back() <= '9') {
            if (lod0Bases.find(ToLowerAscii(elem.name.substr(0, elem.name.size() - 2))) != lod0Bases.end()) {
                continue;
            }
        }
        // Skinned meshes (type == 2) store vertices directly in model bind-pose space
        // (bone_world * inv_bind == Identity at rest pose, ChromeEngine2.c:287993-288010);
        // do NOT apply elem.rest_matrix to type == 2.
        const bool applyRestTransform = bakeElementRestTransform && (elem.type == 1u) && elem.has_rest_transform;

        const chrome::level::RuntimeLightmapEntity* matchedLmap = nullptr;
        if (optionalLmap && optionalAtlas) {
            for (const auto& ent : optionalLmap->entities) {
                if (EqualsIgnoreCase(ent.element_name, elem.name)) {
                    matchedLmap = &ent;
                    break;
                }
            }
        }

        if (matchedLmap && !matchedLmap->surfaces.empty()) {
            std::vector<PackedLightmapPatch> packedLocs;
            if (!optionalAtlas->PackEntity(*matchedLmap, packedLocs, outError)) {
                return false;
            }

            for (uint32_t sIdx = 0; sIdx < matchedLmap->surfaces.size(); ++sIdx) {
                const auto& lsurf = matchedLmap->surfaces[sIdx];
                if (lsurf.vertex_count == 0 || lsurf.indices.empty()) continue;

                std::vector<float> remappedUv;
                uint32_t bankIdx = 0;
                RuntimeLightmapAtlas::RemapSurfaceUVs(lsurf, sIdx, matchedLmap->patches, packedLocs, remappedUv, bankIdx);

                BuiltSubmesh sub{};
                if (lsurf.material_index < mesh.materials.size()) {
                    sub.material_name = mesh.materials[lsurf.material_index];
                }
                sub.element_name = elem.name;
                sub.element_index = static_cast<uint32_t>(elemIdx);
                sub.has_lightmap = true;
                sub.lightmap_bank_index = bankIdx;
                sub.vertices.resize(lsurf.vertex_count);
                sub.indices.reserve(lsurf.indices.size());
                for (uint16_t idx : lsurf.indices) {
                    sub.indices.push_back(idx);
                }

                const bool hasNorm = lsurf.normals.size() >= static_cast<size_t>(lsurf.vertex_count) * 3u;
                const bool hasUv0 = lsurf.uvs[0].size() >= static_cast<size_t>(lsurf.vertex_count) * 2u;
                const bool hasUv1 = lsurf.uvs[1].size() >= static_cast<size_t>(lsurf.vertex_count) * 2u;

                for (uint32_t v = 0; v < lsurf.vertex_count; ++v) {
                    GpuVertex3D& dst = sub.vertices[v];
                    dst.pos[0] = lsurf.positions[static_cast<size_t>(v) * 3u + 0u];
                    dst.pos[1] = lsurf.positions[static_cast<size_t>(v) * 3u + 1u];
                    dst.pos[2] = lsurf.positions[static_cast<size_t>(v) * 3u + 2u];
                    if (hasNorm) {
                        dst.normal[0] = lsurf.normals[static_cast<size_t>(v) * 3u + 0u];
                        dst.normal[1] = lsurf.normals[static_cast<size_t>(v) * 3u + 1u];
                        dst.normal[2] = lsurf.normals[static_cast<size_t>(v) * 3u + 2u];
                    } else {
                        dst.normal[0] = 0.0f;
                        dst.normal[1] = 1.0f;
                        dst.normal[2] = 0.0f;
                    }
                    dst.uv0[0] = hasUv0 ? lsurf.uvs[0][static_cast<size_t>(v) * 2u + 0u] : 0.0f;
                    dst.uv0[1] = hasUv0 ? lsurf.uvs[0][static_cast<size_t>(v) * 2u + 1u] : 0.0f;
                    dst.uv1[0] = hasUv1 ? lsurf.uvs[1][static_cast<size_t>(v) * 2u + 0u] : dst.uv0[0];
                    dst.uv1[1] = hasUv1 ? lsurf.uvs[1][static_cast<size_t>(v) * 2u + 1u] : dst.uv0[1];
                    dst.uv_lmap[0] = remappedUv[static_cast<size_t>(v) * 2u + 0u];
                    dst.uv_lmap[1] = remappedUv[static_cast<size_t>(v) * 2u + 1u];
                    if (applyRestTransform) {
                        ApplyRestMatrix(elem.rest_matrix, dst.pos, dst.normal);
                    }
                }
                if (!hasNorm) {
                    ComputeFallbackNormals(sub.vertices, sub.indices);
                }
                outSubmeshes.push_back(std::move(sub));
            }
        } else {
            for (uint32_t surfIdx = 0; surfIdx < elem.surfaces.size(); ++surfIdx) {
                const auto& surf = elem.surfaces[surfIdx];
                if (surf.vertex_count == 0 || surf.indices.empty()) continue;

                BuiltSubmesh sub{};
                if (surf.material_index < mesh.materials.size()) {
                    sub.material_name = mesh.materials[surf.material_index];
                }
                sub.element_name = elem.name;
                sub.element_index = static_cast<uint32_t>(elemIdx);
                sub.surface_index = surfIdx;
                sub.is_skinned = (elem.type == 2u) && !surf.skin_vertices.empty();
                sub.has_lightmap = false;
                sub.vertices.resize(surf.vertex_count);
                sub.indices.reserve(surf.indices.size());
                for (uint16_t idx : surf.indices) {
                    sub.indices.push_back(idx);
                }

                const bool hasNorm = surf.normals.size() >= static_cast<size_t>(surf.vertex_count) * 3u;
                const bool hasUv0 = surf.uvs[0].size() >= static_cast<size_t>(surf.vertex_count) * 2u;
                const bool hasUv1 = surf.uvs[1].size() >= static_cast<size_t>(surf.vertex_count) * 2u;

                for (uint32_t v = 0; v < surf.vertex_count; ++v) {
                    GpuVertex3D& dst = sub.vertices[v];
                    dst.pos[0] = surf.positions[static_cast<size_t>(v) * 3u + 0u];
                    dst.pos[1] = surf.positions[static_cast<size_t>(v) * 3u + 1u];
                    dst.pos[2] = surf.positions[static_cast<size_t>(v) * 3u + 2u];
                    if (hasNorm) {
                        dst.normal[0] = surf.normals[static_cast<size_t>(v) * 3u + 0u];
                        dst.normal[1] = surf.normals[static_cast<size_t>(v) * 3u + 1u];
                        dst.normal[2] = surf.normals[static_cast<size_t>(v) * 3u + 2u];
                    } else {
                        dst.normal[0] = 0.0f;
                        dst.normal[1] = 1.0f;
                        dst.normal[2] = 0.0f;
                    }
                    dst.uv0[0] = hasUv0 ? surf.uvs[0][static_cast<size_t>(v) * 2u + 0u] : 0.0f;
                    dst.uv0[1] = hasUv0 ? surf.uvs[0][static_cast<size_t>(v) * 2u + 1u] : 0.0f;
                    dst.uv1[0] = hasUv1 ? surf.uvs[1][static_cast<size_t>(v) * 2u + 0u] : dst.uv0[0];
                    dst.uv1[1] = hasUv1 ? surf.uvs[1][static_cast<size_t>(v) * 2u + 1u] : dst.uv0[1];
                    dst.uv_lmap[0] = 0.5f;
                    dst.uv_lmap[1] = 0.5f;
                    if (applyRestTransform) {
                        ApplyRestMatrix(elem.rest_matrix, dst.pos, dst.normal);
                    }
                }
                if (!hasNorm) {
                    ComputeFallbackNormals(sub.vertices, sub.indices);
                }
                outSubmeshes.push_back(std::move(sub));
            }
        }
    }

    return true;
}

void SkinSurfaceCpu(const chrome::level::Runtime3daSurface& surface,
                    const std::vector<std::array<float, 16>>& boneSkinPalette,
                    std::vector<float>& outPositions,
                    std::vector<float>& outNormals) {
    // SRC: ChromeEngine2.c:287993-288010, RE-015 (2-bone Q15 LBS)
    constexpr float kInvQ15 = 1.0f / 32768.0f;
    const size_t vCount = surface.vertex_count;
    outPositions.resize(vCount * 3u);
    outNormals.resize(vCount * 3u);

    const bool hasNormals = (surface.normals.size() >= vCount * 3u);
    const bool hasSkin = (surface.skin_vertices.size() >= vCount) && !boneSkinPalette.empty();

    if (!hasSkin) {
        if (surface.positions.size() >= vCount * 3u) {
            std::memcpy(outPositions.data(), surface.positions.data(), vCount * 3u * sizeof(float));
        }
        if (hasNormals) {
            std::memcpy(outNormals.data(), surface.normals.data(), vCount * 3u * sizeof(float));
        } else {
            for (size_t v = 0; v < vCount; ++v) {
                outNormals[v * 3 + 0] = 0.0f;
                outNormals[v * 3 + 1] = 1.0f;
                outNormals[v * 3 + 2] = 0.0f;
            }
        }
        return;
    }

    const size_t paletteCount = boneSkinPalette.size();
    for (size_t v = 0; v < vCount; ++v) {
        const float px = surface.positions[v * 3 + 0];
        const float py = surface.positions[v * 3 + 1];
        const float pz = surface.positions[v * 3 + 2];
        const float nx = hasNormals ? surface.normals[v * 3 + 0] : 0.0f;
        const float ny = hasNormals ? surface.normals[v * 3 + 1] : 1.0f;
        const float nz = hasNormals ? surface.normals[v * 3 + 2] : 0.0f;

        const auto& sv = surface.skin_vertices[v];
        const uint8_t b0 = sv.bone_indices[0];
        const uint8_t b1 = sv.bone_indices[1];
        float w0 = static_cast<float>(sv.weights[0]) * kInvQ15;
        float w1 = static_cast<float>(sv.weights[1]) * kInvQ15;

        const bool valid0 = (b0 < paletteCount);
        const bool valid1 = (b1 < paletteCount) && (w1 > 1e-6f);

        if (!valid0 && !valid1) {
            outPositions[v * 3 + 0] = px;
            outPositions[v * 3 + 1] = py;
            outPositions[v * 3 + 2] = pz;
            outNormals[v * 3 + 0] = nx;
            outNormals[v * 3 + 1] = ny;
            outNormals[v * 3 + 2] = nz;
            continue;
        }

        if (valid0 && !valid1) {
            w0 = 1.0f;
            w1 = 0.0f;
        } else if (!valid0 && valid1) {
            w0 = 0.0f;
            w1 = 1.0f;
        } else {
            const float sum = w0 + w1;
            if (sum > 1e-6f) {
                const float invSum = 1.0f / sum;
                w0 *= invSum;
                w1 *= invSum;
            } else {
                w0 = 1.0f;
                w1 = 0.0f;
            }
        }

        float m[16];
        if (valid0 && valid1 && w1 > 1e-6f) {
            const float* m0 = boneSkinPalette[b0].data();
            const float* m1 = boneSkinPalette[b1].data();
            for (int k = 0; k < 16; ++k) {
                m[k] = w0 * m0[k] + w1 * m1[k];
            }
        } else {
            const float* ms = valid0 ? boneSkinPalette[b0].data() : boneSkinPalette[b1].data();
            std::memcpy(m, ms, sizeof(m));
        }

        outPositions[v * 3 + 0] = m[0] * px + m[4] * py + m[8]  * pz + m[12];
        outPositions[v * 3 + 1] = m[1] * px + m[5] * py + m[9]  * pz + m[13];
        outPositions[v * 3 + 2] = m[2] * px + m[6] * py + m[10] * pz + m[14];

        float rnx = m[0] * nx + m[4] * ny + m[8]  * nz;
        float rny = m[1] * nx + m[5] * ny + m[9]  * nz;
        float rnz = m[2] * nx + m[6] * ny + m[10] * nz;
        const float nLen = std::sqrt(rnx * rnx + rny * rny + rnz * rnz);
        if (nLen > 1e-6f) {
            const float invN = 1.0f / nLen;
            outNormals[v * 3 + 0] = rnx * invN;
            outNormals[v * 3 + 1] = rny * invN;
            outNormals[v * 3 + 2] = rnz * invN;
        } else {
            outNormals[v * 3 + 0] = 0.0f;
            outNormals[v * 3 + 1] = 1.0f;
            outNormals[v * 3 + 2] = 0.0f;
        }
    }
}

} // namespace chrome::renderer
