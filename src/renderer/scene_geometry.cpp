#include "renderer/scene_geometry.h"

#include "core/diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>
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

    // Partition into 16x16 sectors of 32x32 quads with shared 6x16 GeoMipMap index patterns (CMipMapTerrainBlock)
    // SRC: ChromeEngine2.c:32042-32495, 32514-32620, 32765-32870 (CMipMapTerrainBlock: 6 LODs 0..5, 16 stitch masks)
    const uint32_t quadsX = w - 1u;
    const uint32_t quadsZ = h - 1u;
    const uint32_t sectorQuads = 32u;
    const uint32_t sectorsX = (quadsX + sectorQuads - 1u) / sectorQuads;
    const uint32_t sectorsZ = (quadsZ + sectorQuads - 1u) / sectorQuads;
    outGeo.sectors_x = sectorsX;
    outGeo.sectors_z = sectorsZ;
    outGeo.sector_world_width = static_cast<float>(sectorQuads) * stepX;
    // SRC: ChromeEngine2.c:35026 (FUN_10031490 CTerrain ctor: *(this+0x1c) = 0x41000000 = 8.0f)
    outGeo.height_error_param = 8.0f;

    // 1. Build 6 x 16 reusable sector-local index patterns (relative to sector base_vertex = z0 * w + x0)
    auto vLocal = [w](uint32_t lx, uint32_t lz) -> uint32_t {
        return lz * w + lx;
    };
    auto pushTri = [&](uint32_t a, uint32_t b, uint32_t c) {
        outGeo.indices.push_back(a);
        outGeo.indices.push_back(b);
        outGeo.indices.push_back(c);
    };

    outGeo.indices.reserve(65536u);
    for (uint32_t lod = 0u; lod < 5u; ++lod) {
        const uint32_t step = 1u << lod; // 1, 2, 4, 8, 16
        const uint32_t pairStep = step * 2u;
        for (uint32_t mask = 0u; mask < 16u; ++mask) {
            const uint32_t startIdx = static_cast<uint32_t>(outGeo.indices.size());

            // 1a. Interior grid [step .. 32-step) x [step .. 32-step) with alternating diagonals
            // SRC: ChromeEngine2.c:32270-32292 (CMipMapTerrainBlock interior strip)
            for (uint32_t lz = step; lz + step <= sectorQuads - step; lz += step) {
                for (uint32_t lx = step; lx + step <= sectorQuads - step; lx += step) {
                    const uint32_t v00 = vLocal(lx, lz);
                    const uint32_t v10 = vLocal(lx + step, lz);
                    const uint32_t v01 = vLocal(lx, lz + step);
                    const uint32_t v11 = vLocal(lx + step, lz + step);
                    const uint32_t gx = lx / step;
                    const uint32_t gz = lz / step;
                    if (((gx ^ gz) & 1u) == 0u) {
                        pushTri(v00, v01, v11);
                        pushTri(v00, v11, v10);
                    } else {
                        pushTri(v00, v01, v10);
                        pushTri(v10, v01, v11);
                    }
                }
            }

            // 1b. Four border stitch strips (-X bit0, +X bit1, -Z bit2, +Z bit3) — zero T-junctions
            // SRC: ChromeEngine2.c:32300-32445 (CMipMapTerrainBlock 4-edge fan stitching)
            // Left edge (-X, x = 0 outer, x = step inner)
            for (uint32_t z0 = 0u; z0 < sectorQuads; z0 += pairStep) {
                const uint32_t zm = z0 + step;
                const uint32_t z1 = z0 + pairStep;
                const uint32_t o0 = vLocal(0u, z0);
                const uint32_t om = vLocal(0u, zm);
                const uint32_t o1 = vLocal(0u, z1);
                const uint32_t im = vLocal(step, zm);
                if ((mask & 1u) != 0u) {
                    pushTri(o0, o1, im);
                } else {
                    pushTri(o0, om, im);
                    pushTri(om, o1, im);
                }
                if (z0 > 0u) {
                    pushTri(o0, im, vLocal(step, z0));
                }
                if (z1 < sectorQuads) {
                    pushTri(im, o1, vLocal(step, z1));
                }
            }

            // Right edge (+X, x = 32 outer, x = 32 - step inner)
            for (uint32_t z0 = 0u; z0 < sectorQuads; z0 += pairStep) {
                const uint32_t zm = z0 + step;
                const uint32_t z1 = z0 + pairStep;
                const uint32_t o0 = vLocal(sectorQuads, z0);
                const uint32_t om = vLocal(sectorQuads, zm);
                const uint32_t o1 = vLocal(sectorQuads, z1);
                const uint32_t im = vLocal(sectorQuads - step, zm);
                if ((mask & 2u) != 0u) {
                    pushTri(o0, im, o1);
                } else {
                    pushTri(o0, im, om);
                    pushTri(om, im, o1);
                }
                if (z0 > 0u) {
                    pushTri(o0, vLocal(sectorQuads - step, z0), im);
                }
                if (z1 < sectorQuads) {
                    pushTri(im, vLocal(sectorQuads - step, z1), o1);
                }
            }

            // Bottom edge (-Z, z = 0 outer, z = step inner)
            for (uint32_t x0 = 0u; x0 < sectorQuads; x0 += pairStep) {
                const uint32_t xm = x0 + step;
                const uint32_t x1 = x0 + pairStep;
                const uint32_t o0 = vLocal(x0, 0u);
                const uint32_t om = vLocal(xm, 0u);
                const uint32_t o1 = vLocal(x1, 0u);
                const uint32_t im = vLocal(xm, step);
                if ((mask & 4u) != 0u) {
                    pushTri(o0, im, o1);
                } else {
                    pushTri(o0, im, om);
                    pushTri(om, im, o1);
                }
                if (x0 > 0u) {
                    pushTri(o0, vLocal(x0, step), im);
                }
                if (x1 < sectorQuads) {
                    pushTri(im, vLocal(x1, step), o1);
                }
            }

            // Top edge (+Z, z = 32 outer, z = 32 - step inner)
            for (uint32_t x0 = 0u; x0 < sectorQuads; x0 += pairStep) {
                const uint32_t xm = x0 + step;
                const uint32_t x1 = x0 + pairStep;
                const uint32_t o0 = vLocal(x0, sectorQuads);
                const uint32_t om = vLocal(xm, sectorQuads);
                const uint32_t o1 = vLocal(x1, sectorQuads);
                const uint32_t im = vLocal(xm, sectorQuads - step);
                if ((mask & 8u) != 0u) {
                    pushTri(o0, o1, im);
                } else {
                    pushTri(o0, om, im);
                    pushTri(om, o1, im);
                }
                if (x0 > 0u) {
                    pushTri(o0, im, vLocal(x0, sectorQuads - step));
                }
                if (x1 < sectorQuads) {
                    pushTri(im, o1, vLocal(x1, sectorQuads - step));
                }
            }

            outGeo.lod_patterns[lod][mask].first_index = startIdx;
            outGeo.lod_patterns[lod][mask].index_count = static_cast<uint32_t>(outGeo.indices.size()) - startIdx;
        }
    }

    // LOD 5 (step = 32): single 2-triangle quad covering entire sector, shared by all 16 masks
    {
        const uint32_t startIdx = static_cast<uint32_t>(outGeo.indices.size());
        const uint32_t v00 = vLocal(0u, 0u);
        const uint32_t v10 = vLocal(sectorQuads, 0u);
        const uint32_t v01 = vLocal(0u, sectorQuads);
        const uint32_t v11 = vLocal(sectorQuads, sectorQuads);
        pushTri(v00, v01, v10);
        pushTri(v10, v01, v11);
        const uint32_t cnt = static_cast<uint32_t>(outGeo.indices.size()) - startIdx;
        for (uint32_t mask = 0u; mask < 16u; ++mask) {
            outGeo.lod_patterns[5][mask].first_index = startIdx;
            outGeo.lod_patterns[5][mask].index_count = cnt;
        }
    }

    outGeo.sectors.reserve(static_cast<size_t>(sectorsX) * sectorsZ);

    for (uint32_t sz = 0; sz < sectorsZ; ++sz) {
        for (uint32_t sx = 0; sx < sectorsX; ++sx) {
            const uint32_t x0 = sx * sectorQuads;
            const uint32_t z0 = sz * sectorQuads;
            const uint32_t x1 = std::min(x0 + sectorQuads, quadsX);
            const uint32_t z1 = std::min(z0 + sectorQuads, quadsZ);
            const bool isFullSector = (x1 - x0 == sectorQuads) && (z1 - z0 == sectorQuads);

            TerrainSectorRange sec{};
            sec.sector_x = sx;
            sec.sector_z = sz;
            sec.supports_lod = isFullSector;
            sec.aabb_min[0] = static_cast<float>(x0) * stepX;
            sec.aabb_min[1] = std::numeric_limits<float>::max();
            sec.aabb_min[2] = static_cast<float>(z0) * stepZ;
            sec.aabb_max[0] = static_cast<float>(x1) * stepX;
            sec.aabb_max[1] = std::numeric_limits<float>::lowest();
            sec.aabb_max[2] = static_cast<float>(z1) * stepZ;

            for (uint32_t iz = z0; iz <= z1; ++iz) {
                for (uint32_t ix = x0; ix <= x1; ++ix) {
                    const float y = outGeo.vertices[static_cast<size_t>(iz) * w + ix].pos[1];
                    sec.aabb_min[1] = std::min(sec.aabb_min[1], y);
                    sec.aabb_max[1] = std::max(sec.aabb_max[1], y);
                }
            }
            sec.center[0] = 0.5f * (sec.aabb_min[0] + sec.aabb_max[0]);
            sec.center[1] = 0.5f * (sec.aabb_min[1] + sec.aabb_max[1]);
            sec.center[2] = 0.5f * (sec.aabb_min[2] + sec.aabb_max[2]);

            if (isFullSector) {
                sec.base_vertex = static_cast<int32_t>(z0 * w + x0);
                sec.first_index = outGeo.lod_patterns[0][0].first_index;
                sec.index_count = outGeo.lod_patterns[0][0].index_count;
            } else {
                // Non-32x32 partial border sector fallback (absolute vertex indices, vertex_offset = 0)
                sec.base_vertex = 0;
                sec.first_index = static_cast<uint32_t>(outGeo.indices.size());
                for (uint32_t iz = z0; iz < z1; ++iz) {
                    for (uint32_t ix = x0; ix < x1; ++ix) {
                        const uint32_t v00 = iz * w + ix;
                        const uint32_t v10 = iz * w + (ix + 1u);
                        const uint32_t v01 = (iz + 1u) * w + ix;
                        const uint32_t v11 = (iz + 1u) * w + (ix + 1u);
                        pushTri(v00, v01, v10);
                        pushTri(v10, v01, v11);
                    }
                }
                sec.index_count = static_cast<uint32_t>(outGeo.indices.size()) - sec.first_index;
            }

            outGeo.sectors.push_back(sec);
        }
    }

    RecalcTerrainSectorErrors(heightMap, desc, outGeo.height_error_param, outGeo.sectors);
    return true;
}

void RecalcTerrainSectorErrors(const chrome::level::RuntimeHeightMap& heightMap,
                               const chrome::level::RuntimeTerrainDescriptor& desc,
                               float heightErrorParam,
                               std::vector<TerrainSectorRange>& sectors) {
    // SRC: ChromeEngine2.c:32042-32054 (FUN_1002b890/b8b0), 32765-32870 (FUN_1002c910), 34957-34964 (FUN_10030e40)
    if (heightMap.width < 2u || heightMap.height < 2u ||
        heightMap.heights.size() != static_cast<size_t>(heightMap.width) * heightMap.height) {
        return;
    }
    const uint32_t w = heightMap.width;
    const float sizeX = (desc.size[0] > 0.0f) ? desc.size[0] : 70000.0f;
    const float sizeY = (desc.size[1] > 0.0f) ? desc.size[1] : 10000.0f;
    const float hScale = sizeY / 255.0f;
    const float stepX = sizeX / static_cast<float>(w - 1u);
    const float sectorWorldWidth = 32.0f * stepX;

    // SRC: ChromeEngine2.c:35026 (FUN_10031490: *(this+0x1c) = 0x41000000 = 8.0f),
    //      32042 (FUN_1002b890: 1.3333334f / (errParam * 0.004166667f))
    const float clampedErrParam = std::max(0.1f, (heightErrorParam > 0.0f) ? heightErrorParam : 8.0f);
    const float errScale = 1.3333334f / (clampedErrParam * 0.004166667f);

    auto hAt = [&](uint32_t ix, uint32_t iz) -> float {
        return heightMap.heights[static_cast<size_t>(iz) * w + ix] * hScale;
    };

    for (auto& sec : sectors) {
        sec.lod_error_sq[0] = 0.0f;
        if (!sec.supports_lod) {
            for (int l = 1; l < 6; ++l) sec.lod_error_sq[l] = 0.0f;
            continue;
        }
        const uint32_t x0 = sec.sector_x * 32u;
        const uint32_t z0 = sec.sector_z * 32u;
        float prevD = 0.0f;
        for (uint32_t lod = 1u; lod <= 5u; ++lod) {
            const uint32_t half = 1u << (lod - 1u);
            const uint32_t step = 1u << lod;
            float maxErr = 0.0f;
            // Measure vertical error of horizontal, vertical, and diagonal midpoints vs coarse step grid
            // SRC: ChromeEngine2.c:32795-32856 (FUN_1002c910)
            for (uint32_t lz = 0u; lz <= 32u; lz += step) {
                for (uint32_t lx = 0u; lx < 32u; lx += step) {
                    const float avg = 0.5f * (hAt(x0 + lx, z0 + lz) + hAt(x0 + lx + step, z0 + lz));
                    maxErr = std::max(maxErr, std::fabs(hAt(x0 + lx + half, z0 + lz) - avg));
                }
            }
            for (uint32_t lz = 0u; lz < 32u; lz += step) {
                for (uint32_t lx = 0u; lx <= 32u; lx += step) {
                    const float avg = 0.5f * (hAt(x0 + lx, z0 + lz) + hAt(x0 + lx, z0 + lz + step));
                    maxErr = std::max(maxErr, std::fabs(hAt(x0 + lx, z0 + lz + half) - avg));
                }
            }
            // Diagonal midpoint error against the 2 diagonal corners (*local_28 + *local_2c) * 0.5f
            // SRC: ChromeEngine2.c:32818-32820 (FUN_1002c910)
            for (uint32_t lz = 0u; lz < 32u; lz += step) {
                for (uint32_t lx = 0u; lx < 32u; lx += step) {
                    const float avg = 0.5f * (hAt(x0 + lx + step, z0 + lz) +
                                              hAt(x0 + lx, z0 + lz + step));
                    maxErr = std::max(maxErr, std::fabs(hAt(x0 + lx + half, z0 + lz + half) - avg));
                }
            }
            // SRC: ChromeEngine2.c:32050, 32860 (bias 0.75 * sectorWorldWidth for L=1)
            float d = maxErr * errScale + ((lod == 1u) ? (sectorWorldWidth * 0.75f) : 0.0f);
            d = std::max(d, prevD);
            prevD = d;
            sec.lod_error_sq[lod] = d * d;
        }
    }
}

void SelectTerrainSectorLods(const std::vector<TerrainSectorRange>& sectors,
                             uint32_t sectorsX,
                             uint32_t sectorsZ,
                             const float camPos[3],
                             float proj00,
                             uint32_t minLod,
                             std::vector<uint8_t>& outLods,
                             std::vector<uint8_t>& outMasks) {
    // SRC: ChromeEngine2.c:35261-35470 (FUN_10031b80 / FUN_10031db0), 21062 (FOV error scale), 21104-21107 (minLod)
    const size_t total = static_cast<size_t>(sectorsX) * static_cast<size_t>(sectorsZ);
    outLods.assign(sectors.size(), 0u);
    outMasks.assign(sectors.size(), 0u);
    if (sectors.empty() || sectorsX == 0u || sectorsZ == 0u || sectors.size() != total) {
        return;
    }

    const uint8_t clampedMinLod = static_cast<uint8_t>(std::min<uint32_t>(minLod, 5u));
    const float fovScale = 1.0f / std::max(0.25f, proj00 * proj00);

    for (size_t i = 0; i < total; ++i) {
        const auto& sec = sectors[i];
        if (!sec.supports_lod) {
            outLods[i] = 0u;
            continue;
        }
        const float dx = sec.center[0] - camPos[0];
        const float dy = sec.center[1] - camPos[1];
        const float dz = sec.center[2] - camPos[2];
        const float distSqScaled = (dx * dx + dy * dy + dz * dz) * fovScale;
        uint8_t lod = clampedMinLod;
        while (lod < 5u && distSqScaled > sec.lod_error_sq[lod + 1u]) {
            ++lod;
        }
        outLods[i] = lod;
    }

    // 4-way neighbor LOD relaxation so adjacent sectors differ by at most 1 LOD level (|lod[A]-lod[B]| <= 1)
    // SRC: ChromeEngine2.c:35449-35468 (FUN_10031db0)
    for (uint8_t passLod = 0u; passLod < 5u; ++passLod) {
        const uint8_t maxNb = static_cast<uint8_t>(passLod + 1u);
        for (uint32_t sz = 0u; sz < sectorsZ; ++sz) {
            const size_t rowBase = static_cast<size_t>(sz) * sectorsX;
            for (uint32_t sx = 0u; sx < sectorsX; ++sx) {
                const size_t idx = rowBase + sx;
                if (!sectors[idx].supports_lod || outLods[idx] != passLod) continue;
                if (sx > 0u && sectors[idx - 1u].supports_lod && outLods[idx - 1u] > maxNb) {
                    outLods[idx - 1u] = maxNb;
                }
                if (sx + 1u < sectorsX && sectors[idx + 1u].supports_lod && outLods[idx + 1u] > maxNb) {
                    outLods[idx + 1u] = maxNb;
                }
                if (sz > 0u && sectors[idx - sectorsX].supports_lod && outLods[idx - sectorsX] > maxNb) {
                    outLods[idx - sectorsX] = maxNb;
                }
                if (sz + 1u < sectorsZ && sectors[idx + sectorsX].supports_lod && outLods[idx + sectorsX] > maxNb) {
                    outLods[idx + sectorsX] = maxNb;
                }
            }
        }
    }

    // Compute 4-bit stitch masks (bit0=-X, bit1=+X, bit2=-Z, bit3=+Z when neighbor has coarser LOD)
    for (uint32_t sz = 0u; sz < sectorsZ; ++sz) {
        const size_t rowBase = static_cast<size_t>(sz) * sectorsX;
        for (uint32_t sx = 0u; sx < sectorsX; ++sx) {
            const size_t idx = rowBase + sx;
            if (!sectors[idx].supports_lod) continue;
            const uint8_t lod = outLods[idx];
            uint8_t mask = 0u;
            if (sx > 0u && sectors[idx - 1u].supports_lod && outLods[idx - 1u] > lod) mask |= 1u;
            if (sx + 1u < sectorsX && sectors[idx + 1u].supports_lod && outLods[idx + 1u] > lod) mask |= 2u;
            if (sz > 0u && sectors[idx - sectorsX].supports_lod && outLods[idx - sectorsX] > lod) mask |= 4u;
            if (sz + 1u < sectorsZ && sectors[idx + sectorsX].supports_lod && outLods[idx + sectorsX] > lod) mask |= 8u;
            outMasks[idx] = mask;
        }
    }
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

uint32_t Count3daLodLevels(const chrome::level::Runtime3daMesh& mesh) {
    // SRC: ChromeEngine2.c:26340-26380 (CMesh::CreateTree: +0x268 = maxChar - '0' + 1 for _0.._9 suffixes on type==1 elements)
    int32_t maxDigit = 0;
    bool hasLod0 = false;
    for (const auto& elem : mesh.elements) {
        if (elem.type != 1u || elem.surfaces.empty()) continue;
        if (StartsWithIgnoreCase(elem.name, "CollisionHull")) continue;
        if (elem.name.size() > 2u &&
            elem.name[elem.name.size() - 2u] == '_' &&
            elem.name.back() >= '0' && elem.name.back() <= '9') {
            const int32_t d = elem.name.back() - '0';
            if (d == 0) hasLod0 = true;
            if (d > maxDigit) maxDigit = d;
        }
    }
    return hasLod0 ? static_cast<uint32_t>(std::clamp(maxDigit + 1, 1, 10)) : 1u;
}

void AppendTransformedVerticesForBatch(const std::vector<GpuVertex3D>& srcVerts,
                                       const std::vector<uint32_t>& srcIndices,
                                       const float worldMatrix[16],
                                       bool bakeVertexDiffuseUv1,
                                       float treeShade,
                                       std::vector<GpuVertex3D>& dstVerts,
                                       std::vector<uint32_t>& dstIndices,
                                       float inOutAabbMin[3],
                                       float inOutAabbMax[3]) {
    // SRC: ChromeEngine2.c:49495 (param_64 tree shade), Data/Materials/Templates/_Grass.mtt:23-24,
    //      scripts/build_shaders_spv.py:493 (worldNormal = normalize(model * vec4(n, 0))), 717-725 (bit 9 uv1 diffuse)
    if (srcVerts.empty() || srcIndices.empty()) return;
    const uint32_t baseVertex = static_cast<uint32_t>(dstVerts.size());
    const float* m = worldMatrix;

    // Upper 3x3 inverse-transpose (cofactor matrix) for accurate normals even under non-uniform scale
    const float c00 = m[5] * m[10] - m[9] * m[6];
    const float c01 = -(m[1] * m[10] - m[9] * m[2]);
    const float c02 = m[1] * m[6] - m[5] * m[2];
    const float c10 = -(m[4] * m[10] - m[8] * m[6]);
    const float c11 = m[0] * m[10] - m[8] * m[2];
    const float c12 = -(m[0] * m[6] - m[4] * m[2]);
    const float c20 = m[4] * m[9] - m[8] * m[5];
    const float c21 = -(m[0] * m[9] - m[8] * m[1]);
    const float c22 = m[0] * m[5] - m[4] * m[1];
    const float det = m[0] * c00 + m[4] * c01 + m[8] * c02;
    const float normSign = (det < 0.0f) ? -1.0f : 1.0f;
    const bool useCofactor = std::isfinite(det) && std::fabs(det) > 1e-8f;

    dstVerts.reserve(dstVerts.size() + srcVerts.size());
    for (const auto& sv : srcVerts) {
        GpuVertex3D v = sv;
        const float px = sv.pos[0], py = sv.pos[1], pz = sv.pos[2];
        v.pos[0] = m[0] * px + m[4] * py + m[8]  * pz + m[12];
        v.pos[1] = m[1] * px + m[5] * py + m[9]  * pz + m[13];
        v.pos[2] = m[2] * px + m[6] * py + m[10] * pz + m[14];

        const float nx = sv.normal[0], ny = sv.normal[1], nz = sv.normal[2];
        float rnx, rny, rnz;
        if (useCofactor) {
            rnx = (c00 * nx + c10 * ny + c20 * nz) * normSign;
            rny = (c01 * nx + c11 * ny + c21 * nz) * normSign;
            rnz = (c02 * nx + c12 * ny + c22 * nz) * normSign;
        } else {
            rnx = m[0] * nx + m[4] * ny + m[8]  * nz;
            rny = m[1] * nx + m[5] * ny + m[9]  * nz;
            rnz = m[2] * nx + m[6] * ny + m[10] * nz;
        }
        const float nLen = std::sqrt(rnx * rnx + rny * rny + rnz * rnz);
        if (nLen > 1e-6f) {
            v.normal[0] = rnx / nLen;
            v.normal[1] = rny / nLen;
            v.normal[2] = rnz / nLen;
        } else {
            v.normal[0] = 0.0f;
            v.normal[1] = 1.0f;
            v.normal[2] = 0.0f;
        }

        if (bakeVertexDiffuseUv1) {
            v.uv1[0] = treeShade;
            v.uv1[1] = 1.0f;
        }

        for (int ax = 0; ax < 3; ++ax) {
            inOutAabbMin[ax] = std::min(inOutAabbMin[ax], v.pos[ax]);
            inOutAabbMax[ax] = std::max(inOutAabbMax[ax], v.pos[ax]);
        }
        dstVerts.push_back(v);
    }

    dstIndices.reserve(dstIndices.size() + srcIndices.size());
    for (uint32_t idx : srcIndices) {
        dstIndices.push_back(baseVertex + idx);
    }
}

bool Build3daSubmeshes(const chrome::level::Runtime3daMesh& mesh,
                       const chrome::level::RuntimeLightmapFile* optionalLmap,
                       RuntimeLightmapAtlas* optionalAtlas,
                       std::vector<BuiltSubmesh>& outSubmeshes,
                       std::string& outError,
                       bool bakeElementRestTransform,
                       int32_t requestedLod) {
    outSubmeshes.clear();

    // Map each LOD-suffixed base element name (<base>_<0..9>) to its available LOD digits.
    // SRC: ChromeEngine2.c:26340-26380 (CMesh::CreateTree), 27063-27195 (FUN_10024220/FUN_100242e0)
    std::unordered_map<std::string, uint32_t> lodMaskByBase;
    for (const auto& elem : mesh.elements) {
        if ((elem.type != 1u && elem.type != 2u) || elem.surfaces.empty()) {
            continue;
        }
        if (elem.name.size() > 2 &&
            elem.name[elem.name.size() - 2] == '_' &&
            elem.name.back() >= '0' && elem.name.back() <= '9') {
            const uint32_t digit = static_cast<uint32_t>(elem.name.back() - '0');
            lodMaskByBase[ToLowerAscii(elem.name.substr(0, elem.name.size() - 2))] |= (1u << digit);
        }
    }

    const int32_t clampedReqLod = std::clamp(requestedLod, 0, 9);
    auto pickDigitForBase = [&](uint32_t availMask) -> int32_t {
        if ((availMask & 1u) == 0u) return -1; // Only treat as LOD group when _0 is present
        for (int32_t d = clampedReqLod; d >= 0; --d) {
            if ((availMask & (1u << static_cast<uint32_t>(d))) != 0u) {
                return d;
            }
        }
        return 0;
    };

    for (size_t elemIdx = 0; elemIdx < mesh.elements.size(); ++elemIdx) {
        const auto& elem = mesh.elements[elemIdx];
        if ((elem.type != 1u && elem.type != 2u) || elem.surfaces.empty()) {
            continue;
        }
        // Skip physics-only CollisionHull elements (ChromeEngine2.c:26755, 288676)
        if (StartsWithIgnoreCase(elem.name, "CollisionHull")) {
            continue;
        }
        // Select only the chosen LOD variant (<base>_<target>) when <base>_0 exists in the same 3DA
        if (elem.name.size() > 2 &&
            elem.name[elem.name.size() - 2] == '_' &&
            elem.name.back() >= '0' && elem.name.back() <= '9') {
            const std::string base = ToLowerAscii(elem.name.substr(0, elem.name.size() - 2));
            if (auto it = lodMaskByBase.find(base); it != lodMaskByBase.end()) {
                const int32_t chosenDigit = pickDigitForBase(it->second);
                if (chosenDigit >= 0 && (elem.name.back() - '0') != chosenDigit) {
                    continue;
                }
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

void SkinSurfaceToGpuVerticesDirect(const chrome::level::Runtime3daSurface& surface,
                                    const std::vector<GpuVertex3D>& baseVertices,
                                    const std::vector<std::array<float, 16>>& boneSkinPalette,
                                    GpuVertex3D* outMappedVerts,
                                    float outAabbMin[3],
                                    float outAabbMax[3]) {
    // Single-pass 2-bone Q15 LBS directly into mapped GPU VB + simultaneous AABB in registers.
    // SRC: ChromeEngine2.c:29554, 29605, 287993-288010 (RE-015 Q15 LBS: 1/32768.0),
    //      docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3 & §5.3
    constexpr float kInvQ15 = 1.0f / 32768.0f;
    const size_t vCount = std::min(baseVertices.size(), static_cast<size_t>(surface.vertex_count));
    if (vCount == 0u || outMappedVerts == nullptr) {
        outAabbMin[0] = outAabbMin[1] = outAabbMin[2] = 0.0f;
        outAabbMax[0] = outAabbMax[1] = outAabbMax[2] = 0.0f;
        return;
    }

    const bool hasPos = (surface.positions.size() >= vCount * 3u);
    const bool hasNormals = (surface.normals.size() >= vCount * 3u);
    const bool hasSkin = hasPos && (surface.skin_vertices.size() >= vCount) && !boneSkinPalette.empty();

    float minX = 1e30f, minY = 1e30f, minZ = 1e30f;
    float maxX = -1e30f, maxY = -1e30f, maxZ = -1e30f;

    if (!hasSkin) {
        for (size_t v = 0; v < vCount; ++v) {
            GpuVertex3D dst = baseVertices[v];
            if (hasPos) {
                dst.pos[0] = surface.positions[v * 3u + 0u];
                dst.pos[1] = surface.positions[v * 3u + 1u];
                dst.pos[2] = surface.positions[v * 3u + 2u];
            }
            if (hasNormals) {
                dst.normal[0] = surface.normals[v * 3u + 0u];
                dst.normal[1] = surface.normals[v * 3u + 1u];
                dst.normal[2] = surface.normals[v * 3u + 2u];
            } else {
                dst.normal[0] = 0.0f;
                dst.normal[1] = 1.0f;
                dst.normal[2] = 0.0f;
            }
            if (dst.pos[0] < minX) minX = dst.pos[0];
            if (dst.pos[1] < minY) minY = dst.pos[1];
            if (dst.pos[2] < minZ) minZ = dst.pos[2];
            if (dst.pos[0] > maxX) maxX = dst.pos[0];
            if (dst.pos[1] > maxY) maxY = dst.pos[1];
            if (dst.pos[2] > maxZ) maxZ = dst.pos[2];
            outMappedVerts[v] = dst;
        }
        outAabbMin[0] = minX; outAabbMin[1] = minY; outAabbMin[2] = minZ;
        outAabbMax[0] = maxX; outAabbMax[1] = maxY; outAabbMax[2] = maxZ;
        return;
    }

    const size_t paletteCount = boneSkinPalette.size();
    const float* __restrict srcPos = surface.positions.data();
    const float* __restrict srcNorm = hasNormals ? surface.normals.data() : nullptr;
    const auto* __restrict skinVerts = surface.skin_vertices.data();
    const GpuVertex3D* __restrict basePtr = baseVertices.data();

    for (size_t v = 0; v < vCount; ++v) {
        const float px = srcPos[v * 3u + 0u];
        const float py = srcPos[v * 3u + 1u];
        const float pz = srcPos[v * 3u + 2u];
        const float nx = srcNorm ? srcNorm[v * 3u + 0u] : 0.0f;
        const float ny = srcNorm ? srcNorm[v * 3u + 1u] : 1.0f;
        const float nz = srcNorm ? srcNorm[v * 3u + 2u] : 0.0f;

        const auto& sv = skinVerts[v];
        const uint8_t b0 = sv.bone_indices[0];
        const uint8_t b1 = sv.bone_indices[1];
        const bool valid0 = (b0 < paletteCount);
        const bool valid1 = (b1 < paletteCount) && (sv.weights[1] != 0u);

        GpuVertex3D dst = basePtr[v];
        float outX = px, outY = py, outZ = pz;
        float rnx = nx, rny = ny, rnz = nz;

        if (valid0 && !valid1) {
            // Fast 1-bone path: zero blending, zero weight division (matches ChromeEngine2.c:287993-288010)
            const float* m = boneSkinPalette[b0].data();
            outX = m[0] * px + m[4] * py + m[8]  * pz + m[12];
            outY = m[1] * px + m[5] * py + m[9]  * pz + m[13];
            outZ = m[2] * px + m[6] * py + m[10] * pz + m[14];
            rnx  = m[0] * nx + m[4] * ny + m[8]  * nz;
            rny  = m[1] * nx + m[5] * ny + m[9]  * nz;
            rnz  = m[2] * nx + m[6] * ny + m[10] * nz;
        } else if (!valid0 && valid1) {
            const float* m = boneSkinPalette[b1].data();
            outX = m[0] * px + m[4] * py + m[8]  * pz + m[12];
            outY = m[1] * px + m[5] * py + m[9]  * pz + m[13];
            outZ = m[2] * px + m[6] * py + m[10] * pz + m[14];
            rnx  = m[0] * nx + m[4] * ny + m[8]  * nz;
            rny  = m[1] * nx + m[5] * ny + m[9]  * nz;
            rnz  = m[2] * nx + m[6] * ny + m[10] * nz;
        } else if (valid0 && valid1) {
            float w0 = static_cast<float>(sv.weights[0]) * kInvQ15;
            float w1 = static_cast<float>(sv.weights[1]) * kInvQ15;
            const float sum = w0 + w1;
            if (sum > 1e-6f) {
                const float invSum = 1.0f / sum;
                w0 *= invSum;
                w1 *= invSum;
            } else {
                w0 = 1.0f;
                w1 = 0.0f;
            }
            const float* m0 = boneSkinPalette[b0].data();
            const float* m1 = boneSkinPalette[b1].data();
            const float m00 = w0 * m0[0]  + w1 * m1[0];
            const float m01 = w0 * m0[1]  + w1 * m1[1];
            const float m02 = w0 * m0[2]  + w1 * m1[2];
            const float m04 = w0 * m0[4]  + w1 * m1[4];
            const float m05 = w0 * m0[5]  + w1 * m1[5];
            const float m06 = w0 * m0[6]  + w1 * m1[6];
            const float m08 = w0 * m0[8]  + w1 * m1[8];
            const float m09 = w0 * m0[9]  + w1 * m1[9];
            const float m10 = w0 * m0[10] + w1 * m1[10];
            const float m12 = w0 * m0[12] + w1 * m1[12];
            const float m13 = w0 * m0[13] + w1 * m1[13];
            const float m14 = w0 * m0[14] + w1 * m1[14];

            outX = m00 * px + m04 * py + m08 * pz + m12;
            outY = m01 * px + m05 * py + m09 * pz + m13;
            outZ = m02 * px + m06 * py + m10 * pz + m14;
            rnx  = m00 * nx + m04 * ny + m08 * nz;
            rny  = m01 * nx + m05 * ny + m09 * nz;
            rnz  = m02 * nx + m06 * ny + m10 * nz;
        }

        dst.pos[0] = outX;
        dst.pos[1] = outY;
        dst.pos[2] = outZ;
        if (valid0 || valid1) {
            const float nLen = std::sqrt(rnx * rnx + rny * rny + rnz * rnz);
            if (nLen > 1e-6f) {
                const float invN = 1.0f / nLen;
                dst.normal[0] = rnx * invN;
                dst.normal[1] = rny * invN;
                dst.normal[2] = rnz * invN;
            } else {
                dst.normal[0] = 0.0f;
                dst.normal[1] = 1.0f;
                dst.normal[2] = 0.0f;
            }
        } else {
            dst.normal[0] = nx;
            dst.normal[1] = ny;
            dst.normal[2] = nz;
        }

        if (outX < minX) minX = outX;
        if (outY < minY) minY = outY;
        if (outZ < minZ) minZ = outZ;
        if (outX > maxX) maxX = outX;
        if (outY > maxY) maxY = outY;
        if (outZ > maxZ) maxZ = outZ;

        // Sequential 48-byte write into write-combined HOST_VISIBLE GPU memory
        outMappedVerts[v] = dst;
    }

    outAabbMin[0] = minX; outAabbMin[1] = minY; outAabbMin[2] = minZ;
    outAabbMax[0] = maxX; outAabbMax[1] = maxY; outAabbMax[2] = maxZ;
}

} // namespace chrome::renderer
