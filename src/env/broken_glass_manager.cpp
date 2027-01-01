#include "env/broken_glass_manager.h"

#include "renderer/material_loader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace chrome::env {

namespace {

constexpr size_t kMaxShardsPerGlass = 256u; // Safety cap (RE-032 §3.4)

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

float Dist3(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void TransformPoint(const float m[16], const float in[3], float out[3]) {
    if (!m) {
        out[0] = in[0];
        out[1] = in[1];
        out[2] = in[2];
        return;
    }
    out[0] = m[0] * in[0] + m[4] * in[1] + m[8]  * in[2] + m[12];
    out[1] = m[1] * in[0] + m[5] * in[1] + m[9]  * in[2] + m[13];
    out[2] = m[2] * in[0] + m[6] * in[1] + m[10] * in[2] + m[14];
}

void RotateEulerXYZ(const float v[3], const float r[3], float out[3]) {
    const float cx = std::cos(r[0]), sx = std::sin(r[0]);
    const float cy = std::cos(r[1]), sy = std::sin(r[1]);
    const float cz = std::cos(r[2]), sz = std::sin(r[2]);
    // X
    const float y1 = v[1] * cx - v[2] * sx;
    const float z1 = v[1] * sx + v[2] * cx;
    const float x1 = v[0];
    // Y
    const float x2 = x1 * cy + z1 * sy;
    const float z2 = -x1 * sy + z1 * cy;
    const float y2 = y1;
    // Z
    out[0] = x2 * cz - y2 * sz;
    out[1] = x2 * sz + y2 * cz;
    out[2] = z2;
}

uint32_t PackRgba8Local(float r, float g, float b, float a) {
    auto c = [](float v) -> uint32_t {
        return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (c(r) << 0u) | (c(g) << 8u) | (c(b) << 16u) | (c(a) << 24u);
}

} // namespace

void RuntimeBrokenGlassManager::Clear() {
    instances_.clear();
    nextGlassId_ = 1;
}

float RuntimeBrokenGlassManager::RandRange(float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return dist(rng_);
}

void RuntimeBrokenGlassManager::SetDefaultGravity(const float g[3]) {
    // SRC: JavaChromeEngine/MeshObject.java:1615 (FXBrokenGlass_SetDefaultGravity)
    defaultGravity_[0] = g[0];
    defaultGravity_[1] = g[1];
    defaultGravity_[2] = g[2];
}

void RuntimeBrokenGlassManager::SetGlassGravity(int32_t glassId, const float g[3]) {
    // SRC: JavaChromeEngine/MeshObject.java:1620 (FXBrokenGlass_SetGlassGravity)
    if (auto* inst = FindGlassMutable(glassId)) {
        inst->gravity[0] = g[0];
        inst->gravity[1] = g[1];
        inst->gravity[2] = g[2];
    }
}

void RuntimeBrokenGlassManager::SubdivideTriangle(const TriWork& tri,
                                                  float maxFragSize,
                                                  int depth,
                                                  std::vector<TriWork>& outTris) {
    // SRC: ChromeEngine2.c:155360-155520 (FUN_1013c440/FUN_1013ca30: split longest edge at t=0.35..0.65)
    if (outTris.size() >= kMaxShardsPerGlass || depth >= 8) {
        outTris.push_back(tri);
        return;
    }

    const float d01 = Dist3(tri.v[0], tri.v[1]);
    const float d12 = Dist3(tri.v[1], tri.v[2]);
    const float d20 = Dist3(tri.v[2], tri.v[0]);
    const float maxEdge = std::max({d01, d12, d20});
    if (maxEdge <= maxFragSize || maxEdge <= 1.0f) {
        outTris.push_back(tri);
        return;
    }

    int a = 0, b = 1, c = 2;
    if (d12 >= d01 && d12 >= d20) {
        a = 1; b = 2; c = 0;
    } else if (d20 >= d01 && d20 >= d12) {
        a = 2; b = 0; c = 1;
    }

    const float t = RandRange(0.35f, 0.65f);
    float midP[3] = {
        tri.v[a][0] + (tri.v[b][0] - tri.v[a][0]) * t,
        tri.v[a][1] + (tri.v[b][1] - tri.v[a][1]) * t,
        tri.v[a][2] + (tri.v[b][2] - tri.v[a][2]) * t
    };
    float midUv[2] = {
        tri.uv[a][0] + (tri.uv[b][0] - tri.uv[a][0]) * t,
        tri.uv[a][1] + (tri.uv[b][1] - tri.uv[a][1]) * t
    };

    TriWork t1{};
    std::memcpy(t1.v[0], tri.v[a], sizeof(float) * 3);
    std::memcpy(t1.v[1], midP, sizeof(float) * 3);
    std::memcpy(t1.v[2], tri.v[c], sizeof(float) * 3);
    std::memcpy(t1.uv[0], tri.uv[a], sizeof(float) * 2);
    std::memcpy(t1.uv[1], midUv, sizeof(float) * 2);
    std::memcpy(t1.uv[2], tri.uv[c], sizeof(float) * 2);

    TriWork t2{};
    std::memcpy(t2.v[0], midP, sizeof(float) * 3);
    std::memcpy(t2.v[1], tri.v[b], sizeof(float) * 3);
    std::memcpy(t2.v[2], tri.v[c], sizeof(float) * 3);
    std::memcpy(t2.uv[0], midUv, sizeof(float) * 2);
    std::memcpy(t2.uv[1], tri.uv[b], sizeof(float) * 2);
    std::memcpy(t2.uv[2], tri.uv[c], sizeof(float) * 2);

    SubdivideTriangle(t1, maxFragSize, depth + 1, outTris);
    SubdivideTriangle(t2, maxFragSize, depth + 1, outTris);
}

void RuntimeBrokenGlassManager::ApplyWorldMatrixToShards(RuntimeGlassInstance& inst,
                                                         const float worldMatrix[16]) {
    // SRC: ChromeEngine2.c:156042-156095 (FUN_1013d940 transforms element-local shard verts +0x20 by FUN_1002a080)
    float minP[3] = {1e30f, 1e30f, 1e30f};
    float maxP[3] = {-1e30f, -1e30f, -1e30f};
    for (auto& s : inst.shards) {
        float wv[3][3]{};
        for (int vi = 0; vi < 3; ++vi) {
            TransformPoint(worldMatrix, s.localSrcVerts[vi], wv[vi]);
        }
        s.worldPos[0] = (wv[0][0] + wv[1][0] + wv[2][0]) / 3.0f;
        s.worldPos[1] = (wv[0][1] + wv[1][1] + wv[2][1]) / 3.0f;
        s.worldPos[2] = (wv[0][2] + wv[1][2] + wv[2][2]) / 3.0f;
        for (int vi = 0; vi < 3; ++vi) {
            for (int c = 0; c < 3; ++c) {
                s.localVerts[vi][c] = wv[vi][c] - s.worldPos[c];
                minP[c] = std::min(minP[c], wv[vi][c]);
                maxP[c] = std::max(maxP[c], wv[vi][c]);
            }
        }
        const float e1[3] = {wv[1][0] - wv[0][0], wv[1][1] - wv[0][1], wv[1][2] - wv[0][2]};
        const float e2[3] = {wv[2][0] - wv[0][0], wv[2][1] - wv[0][1], wv[2][2] - wv[0][2]};
        s.normal[0] = e1[1] * e2[2] - e1[2] * e2[1];
        s.normal[1] = e1[2] * e2[0] - e1[0] * e2[2];
        s.normal[2] = e1[0] * e2[1] - e1[1] * e2[0];
        const float nLen = std::sqrt(s.normal[0] * s.normal[0] + s.normal[1] * s.normal[1] + s.normal[2] * s.normal[2]);
        if (nLen > 1e-5f) {
            s.normal[0] /= nLen; s.normal[1] /= nLen; s.normal[2] /= nLen;
        } else {
            s.normal[0] = 0.0f; s.normal[1] = 0.0f; s.normal[2] = 1.0f;
        }
    }

    if (!inst.shards.empty()) {
        for (int c = 0; c < 3; ++c) {
            inst.centerWorld[c] = 0.5f * (minP[c] + maxP[c]);
        }
        inst.boundingRadius = std::max(10.0f, 0.5f * Dist3(minP, maxP));
    } else if (worldMatrix) {
        inst.centerWorld[0] = worldMatrix[12];
        inst.centerWorld[1] = worldMatrix[13];
        inst.centerWorld[2] = worldMatrix[14];
    }
}

void RuntimeBrokenGlassManager::RefreshShardsWorldTransform(RuntimeGlassInstance& inst) {
    // SRC: ChromeEngine2.c:156042 (FUN_1013d940 -> FUN_1002a080), 156471 (FUN_1013e2f0 -> FUN_1002a080)
    if (!elemMatrixCb_) return;
    float elemWorldMat[16]{};
    if (elemMatrixCb_(inst.meshObjHandle, inst.meshElementIdx, elemWorldMat)) {
        ApplyWorldMatrixToShards(inst, elemWorldMat);
    }
}

void RuntimeBrokenGlassManager::BuildShardsFromMesh(RuntimeGlassInstance& inst,
                                                    const chrome::level::Runtime3daMesh* mesh,
                                                    const float worldMatrix[16]) {
    // SRC: ChromeEngine2.c:155050-155520 (FUN_1013c440 subdivides element-local mesh triangles into shards)
    inst.shards.clear();
    std::vector<TriWork> rawTris;

    if (mesh && inst.meshElementIdx >= 0 &&
        static_cast<size_t>(inst.meshElementIdx) < mesh->elements.size()) {
        const auto& elem = mesh->elements[static_cast<size_t>(inst.meshElementIdx)];
        for (const auto& surf : elem.surfaces) {
            const size_t triCount = surf.indices.size() / 3u;
            const size_t vertCount = surf.positions.size() / 3u;
            const bool hasUv0 = surf.uvs[0].size() >= vertCount * 2u;
            for (size_t t = 0; t < triCount; ++t) {
                const uint32_t i0 = surf.indices[t * 3u + 0u];
                const uint32_t i1 = surf.indices[t * 3u + 1u];
                const uint32_t i2 = surf.indices[t * 3u + 2u];
                if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
                    continue;
                }
                TriWork tw{};
                std::memcpy(tw.v[0], &surf.positions[i0 * 3u], sizeof(float) * 3);
                std::memcpy(tw.v[1], &surf.positions[i1 * 3u], sizeof(float) * 3);
                std::memcpy(tw.v[2], &surf.positions[i2 * 3u], sizeof(float) * 3);
                if (hasUv0) {
                    tw.uv[0][0] = surf.uvs[0][i0 * 2u + 0u]; tw.uv[0][1] = surf.uvs[0][i0 * 2u + 1u];
                    tw.uv[1][0] = surf.uvs[0][i1 * 2u + 0u]; tw.uv[1][1] = surf.uvs[0][i1 * 2u + 1u];
                    tw.uv[2][0] = surf.uvs[0][i2 * 2u + 0u]; tw.uv[2][1] = surf.uvs[0][i2 * 2u + 1u];
                }
                rawTris.push_back(tw);
            }
        }
    }

    std::vector<TriWork> subTris;
    const float maxFrag = std::max(5.0f, inst.maxFragmentSize);
    for (const auto& tw : rawTris) {
        if (subTris.size() >= kMaxShardsPerGlass) break;
        SubdivideTriangle(tw, maxFrag, 0, subTris);
    }

    inst.shards.reserve(subTris.size());
    for (const auto& tw : subTris) {
        RuntimeGlassShard s{};
        s.vertCount = 3;
        for (int vi = 0; vi < 3; ++vi) {
            std::memcpy(s.localSrcVerts[vi], tw.v[vi], sizeof(float) * 3);
            s.uvs[vi][0] = tw.uv[vi][0];
            s.uvs[vi][1] = tw.uv[vi][1];
        }
        inst.shards.push_back(s);
    }

    float elemWorldMat[16]{};
    if (elemMatrixCb_ && elemMatrixCb_(inst.meshObjHandle, inst.meshElementIdx, elemWorldMat)) {
        ApplyWorldMatrixToShards(inst, elemWorldMat);
    } else {
        ApplyWorldMatrixToShards(inst, worldMatrix);
    }
}

int32_t RuntimeBrokenGlassManager::CreateGlass(uint32_t meshObjHandle,
                                               int32_t elemIdx,
                                               float ageSec,
                                               float maxFragmentSize,
                                               const chrome::level::Runtime3daMesh* mesh,
                                               const float worldMatrix[16]) {
    // SRC: ChromeEngine2.c:154850-155520 (FUN_1013c1a0), JavaChromeEngine/MeshObject.java:1625
    if (auto* existing = FindGlassByElementMutable(meshObjHandle, elemIdx)) {
        return existing->id;
    }
    RuntimeGlassInstance inst{};
    inst.id = nextGlassId_++;
    inst.meshObjHandle = meshObjHandle;
    inst.meshElementIdx = elemIdx;
    inst.state = GlassState::Intact;
    inst.ageSec = (ageSec > 0.01f) ? ageSec : 5.0f;
    inst.maxFragmentSize = (maxFragmentSize > 1.0f) ? maxFragmentSize : 60.0f;
    inst.gravity[0] = defaultGravity_[0];
    inst.gravity[1] = defaultGravity_[1];
    inst.gravity[2] = defaultGravity_[2];
    BuildShardsFromMesh(inst, mesh, worldMatrix);
    const int32_t id = inst.id;
    instances_.push_back(std::move(inst));
    return id;
}

size_t RuntimeBrokenGlassManager::AutoRegisterGlassElements(uint32_t meshObjHandle,
                                                            const chrome::level::Runtime3daMesh& mesh,
                                                            const std::filesystem::path& dataDir,
                                                            const float worldMatrix[16]) {
    // SRC: ChromeEngine2.c:60428-60495 (FUN_1007b2a0: *(short*)(mat + 0x152) == 4 SRF_GLASS -> age=5.0f, maxFrag=60.0f)
    const std::filesystem::path matsDir = dataDir / "materials";
    const bool hasCachedSurfaceIds = (mesh.material_surface_ids.size() == mesh.materials.size());
    size_t count = 0;
    for (size_t ei = 0; ei < mesh.elements.size(); ++ei) {
        const auto& elem = mesh.elements[ei];
        bool isGlass = false;
        for (const auto& surf : elem.surfaces) {
            if (surf.material_index >= mesh.materials.size()) continue;
            if (hasCachedSurfaceIds) {
                if (mesh.material_surface_ids[surf.material_index] == 4) {
                    isGlass = true;
                    break;
                }
                continue;
            }
            const std::string& matName = mesh.materials[surf.material_index];
            if (!dataDir.empty()) {
                const auto matPath = chrome::renderer::ResolveChromeMaterialPath(matName, dataDir);
                if (!matPath.empty()) {
                    chrome::renderer::RuntimeMaterialDesc desc{};
                    std::string err;
                    if (chrome::renderer::LoadMaterialFile(matPath, matsDir, desc, err) && desc.surface_id == 4u) {
                        isGlass = true;
                        break;
                    }
                }
            }
        }
        if (isGlass) {
            CreateGlass(meshObjHandle, static_cast<int32_t>(ei), 5.0f, 60.0f, &mesh, worldMatrix);
            ++count;
        }
    }
    return count;
}

int32_t RuntimeBrokenGlassManager::GetGlassFromElement(uint32_t meshObjHandle, int32_t elemIdx) const {
    for (const auto& inst : instances_) {
        if (inst.meshObjHandle == meshObjHandle && inst.meshElementIdx == elemIdx) {
            return inst.id;
        }
    }
    return -1;
}

RuntimeGlassInstance* RuntimeBrokenGlassManager::FindGlassMutable(int32_t glassId) {
    for (auto& inst : instances_) {
        if (inst.id == glassId) return &inst;
    }
    return nullptr;
}

RuntimeGlassInstance* RuntimeBrokenGlassManager::FindGlassByElementMutable(uint32_t meshObjHandle, int32_t elemIdx) {
    for (auto& inst : instances_) {
        if (inst.meshObjHandle == meshObjHandle && inst.meshElementIdx == elemIdx) return &inst;
    }
    return nullptr;
}

const RuntimeGlassInstance* RuntimeBrokenGlassManager::FindGlass(int32_t glassId) const {
    for (const auto& inst : instances_) {
        if (inst.id == glassId) return &inst;
    }
    return nullptr;
}

void RuntimeBrokenGlassManager::TriggerBreak(RuntimeGlassInstance& inst,
                                             const float impactPos[3],
                                             const float impactDir[3],
                                             float velocity,
                                             float radius,
                                             bool isBullet) {
    // SRC: ChromeEngine2.c:155750-156150 (FUN_1013d940: speed = (1 - distSq/r^2) * vel * rand(0.5..1.0))
    if (inst.state != GlassState::Intact) {
        return;
    }
    // Transform local shard vertices by current element world matrix before shattering
    // SRC: ChromeEngine2.c:156042-156095 (FUN_1013d940 -> FUN_1002a080)
    RefreshShardsWorldTransform(inst);
    inst.state = GlassState::Shattering;
    inst.elapsedBrokenSec = 0.0f;

    // SRC: ChromeEngine2.c:156107 (FUN_1013d940: if (param_5 < 0.1) local_38 = 0.1),
    //      156122-156147 (distSq > r^2 -> speed = 0; else (1 - distSq/r^2) * vel * rand(0.5..1.0))
    const float r = std::max(0.1f, radius);
    const float rSq = r * r;
    const float baseVel = std::max(0.0f, velocity);

    for (auto& s : inst.shards) {
        const float dx = s.worldPos[0] - impactPos[0];
        const float dy = s.worldPos[1] - impactPos[1];
        const float dz = s.worldPos[2] - impactPos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        float speed = 0.0f;
        if (distSq <= rSq) {
            const float falloff = 1.0f - (distSq / rSq);
            speed = falloff * baseVel * RandRange(0.5f, 1.0f);
        }

        float dir[3] = {0.0f, 0.0f, 0.0f};
        if (impactDir && isBullet) {
            // TODO(RE): verify exact bullet scatter & shard angular velocity ranges in CFXBrokenGlass (ChromeEngine2.c:155750-156150)
            dir[0] = impactDir[0] + RandRange(-0.25f, 0.25f);
            dir[1] = impactDir[1] + RandRange(-0.25f, 0.25f);
            dir[2] = impactDir[2] + RandRange(-0.25f, 0.25f);
        } else {
            const float d = std::sqrt(distSq);
            if (d > 1e-3f) {
                dir[0] = dx / d; dir[1] = dy / d; dir[2] = dz / d;
            } else {
                dir[0] = s.normal[0]; dir[1] = s.normal[1]; dir[2] = s.normal[2];
            }
        }
        const float dLen = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (dLen > 1e-5f) {
            dir[0] /= dLen; dir[1] /= dLen; dir[2] /= dLen;
        }
        s.velocity[0] = dir[0] * speed;
        s.velocity[1] = dir[1] * speed;
        s.velocity[2] = dir[2] * speed;

        // SRC: ChromeEngine2.c:156122-156135 (FUN_1013d940: rotAxis = cross(rel, impactNormal) if dot < 0.9 else defaultAxis)
        float impactNormal[3] = {s.normal[0], s.normal[1], s.normal[2]};
        if (impactDir) {
            const float il = std::sqrt(impactDir[0] * impactDir[0] + impactDir[1] * impactDir[1] + impactDir[2] * impactDir[2]);
            if (il > 1e-5f) {
                impactNormal[0] = impactDir[0] / il;
                impactNormal[1] = impactDir[1] / il;
                impactNormal[2] = impactDir[2] / il;
            }
        }
        float rotAxis[3] = {s.normal[0], s.normal[1], s.normal[2]};
        const float relLen = std::sqrt(distSq);
        if (relLen > 1e-4f) {
            const float rnx = dx / relLen, rny = dy / relLen, rnz = dz / relLen;
            const float dotVal = rnx * impactNormal[0] + rny * impactNormal[1] + rnz * impactNormal[2];
            if (std::fabs(dotVal) < 0.9f) {
                const float cx = rny * impactNormal[2] - rnz * impactNormal[1];
                const float cy = rnz * impactNormal[0] - rnx * impactNormal[2];
                const float cz = rnx * impactNormal[1] - rny * impactNormal[0];
                const float cl = std::sqrt(cx * cx + cy * cy + cz * cz);
                if (cl > 1e-5f) {
                    rotAxis[0] = cx / cl;
                    rotAxis[1] = cy / cl;
                    rotAxis[2] = cz / cl;
                }
            }
        }
        const float angSpeed = (distSq <= rSq)
                                   ? ((1.0f - distSq / rSq) * (baseVel * 0.02f) * RandRange(0.5f, 1.0f))
                                   : 0.0f;
        s.angularVel[0] = rotAxis[0] * angSpeed;
        s.angularVel[1] = rotAxis[1] * angSpeed;
        s.angularVel[2] = rotAxis[2] * angSpeed;
        s.rotAngles[0] = 0.0f;
        s.rotAngles[1] = 0.0f;
        s.rotAngles[2] = 0.0f;
    }

    if (elemStateCb_) {
        elemStateCb_(inst.meshObjHandle, inst.meshElementIdx, true);
    }
    if (breakCb_) {
        breakCb_(inst.meshObjHandle, inst.meshElementIdx, isBullet, impactPos);
    }
}

void RuntimeBrokenGlassManager::ShotABullet(int32_t glassId,
                                            const float hitPos[3],
                                            const float hitDir[3],
                                            float velocity,
                                            float radius) {
    if (auto* inst = FindGlassMutable(glassId)) {
        TriggerBreak(*inst, hitPos, hitDir, velocity, radius, true);
    }
}

bool RuntimeBrokenGlassManager::ShotABulletToElement(uint32_t meshObjHandle,
                                                     int32_t elemIdx,
                                                     const float hitPos[3],
                                                     const float hitDir[3],
                                                     float velocity,
                                                     float radius) {
    // SRC: ChromeEngine2.c:156037 (FUN_1013d940), JavaChromeGame/Inventory/Objects/Weapons/Weapon.java:986-990
    auto* inst = FindGlassByElementMutable(meshObjHandle, elemIdx);
    if (!inst || inst->state != GlassState::Intact) return false;
    TriggerBreak(*inst, hitPos, hitDir, velocity, radius, true);
    return true;
}

int32_t RuntimeBrokenGlassManager::CauseAnExplosion(uint32_t /*meshObjHandle*/,
                                                    const float center[3],
                                                    float velocity,
                                                    float radius) {
    // SRC: ChromeEngine2.c:156397-156515 (FUN_1013e2f0 iterates all glasses in module CFXBrokenGlassManager),
    //      JavaChromeEngine/MeshObject.java:1646-1656, JavaChromeGame/ChromeActor.java:595
    int32_t brokenCount = 0;
    for (auto& inst : instances_) {
        if (inst.state != GlassState::Intact) continue;
        RefreshShardsWorldTransform(inst);
        const float dist = Dist3(inst.centerWorld, center);
        if (dist <= radius + inst.boundingRadius) {
            TriggerBreak(inst, center, nullptr, velocity, radius, false);
            ++brokenCount;
        }
    }
    return brokenCount;
}

bool RuntimeBrokenGlassManager::CauseAnExplosionToElement(uint32_t meshObjHandle,
                                                          int32_t elemIdx,
                                                          const float center[3],
                                                          float velocity,
                                                          float radius) {
    auto* inst = FindGlassByElementMutable(meshObjHandle, elemIdx);
    if (!inst || inst->state != GlassState::Intact) return false;
    TriggerBreak(*inst, center, nullptr, velocity, radius, false);
    return true;
}

void RuntimeBrokenGlassManager::RespawnAll(uint32_t meshObjHandle) {
    for (auto& inst : instances_) {
        if (inst.meshObjHandle != meshObjHandle) continue;
        inst.state = GlassState::Intact;
        inst.elapsedBrokenSec = 0.0f;
        if (elemStateCb_) {
            elemStateCb_(inst.meshObjHandle, inst.meshElementIdx, false);
        }
    }
}

void RuntimeBrokenGlassManager::RespawnGlassAtElement(uint32_t meshObjHandle, int32_t elemIdx) {
    if (auto* inst = FindGlassByElementMutable(meshObjHandle, elemIdx)) {
        inst->state = GlassState::Intact;
        inst->elapsedBrokenSec = 0.0f;
        if (elemStateCb_) {
            elemStateCb_(inst->meshObjHandle, inst->meshElementIdx, false);
        }
    }
}

void RuntimeBrokenGlassManager::BreakAllQuietly(uint32_t meshObjHandle) {
    for (auto& inst : instances_) {
        if (inst.meshObjHandle != meshObjHandle) continue;
        inst.state = GlassState::BrokenDone;
        inst.elapsedBrokenSec = inst.ageSec;
        if (elemStateCb_) {
            elemStateCb_(inst.meshObjHandle, inst.meshElementIdx, true);
        }
    }
}

void RuntimeBrokenGlassManager::BreakGlassAtElementQuietly(uint32_t meshObjHandle, int32_t elemIdx) {
    if (auto* inst = FindGlassByElementMutable(meshObjHandle, elemIdx)) {
        inst->state = GlassState::BrokenDone;
        inst->elapsedBrokenSec = inst->ageSec;
        if (elemStateCb_) {
            elemStateCb_(inst->meshObjHandle, inst->meshElementIdx, true);
        }
    }
}

void RuntimeBrokenGlassManager::RemoveForMeshObject(uint32_t meshObjHandle) {
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                    [meshObjHandle](const RuntimeGlassInstance& i) {
                                        return i.meshObjHandle == meshObjHandle;
                                    }),
                     instances_.end());
}

void RuntimeBrokenGlassManager::Update(float dtSec) {
    if (dtSec <= 0.0f) return;
    for (auto& inst : instances_) {
        if (inst.state != GlassState::Shattering) continue;
        inst.elapsedBrokenSec += dtSec;
        if (inst.elapsedBrokenSec >= inst.ageSec) {
            inst.state = GlassState::BrokenDone;
            continue;
        }
        for (auto& s : inst.shards) {
            for (int c = 0; c < 3; ++c) {
                s.velocity[c] += inst.gravity[c] * dtSec;
                s.worldPos[c] += s.velocity[c] * dtSec;
                s.rotAngles[c] += s.angularVel[c] * dtSec;
            }
        }
    }
}

void RuntimeBrokenGlassManager::CollectShardQuads(std::vector<chrome::fx::RuntimeFxQuad>& outQuads) const {
    for (const auto& inst : instances_) {
        if (inst.state != GlassState::Shattering) continue;
        const float remaining = inst.ageSec - inst.elapsedBrokenSec;
        const float alpha = std::clamp(remaining, 0.0f, 1.0f);
        if (alpha <= 1e-3f) continue;

        for (const auto& s : inst.shards) {
            chrome::fx::RuntimeFxQuad q{};
            for (int vi = 0; vi < 4; ++vi) {
                const int srcIdx = (vi < s.vertCount) ? vi : (s.vertCount - 1);
                float rotV[3]{};
                RotateEulerXYZ(s.localVerts[srcIdx], s.rotAngles, rotV);
                q.pos[vi][0] = s.worldPos[0] + rotV[0];
                q.pos[vi][1] = s.worldPos[1] + rotV[1];
                q.pos[vi][2] = s.worldPos[2] + rotV[2];
                q.uv[vi][0] = s.uvs[srcIdx][0];
                q.uv[vi][1] = s.uvs[srcIdx][1];
            }
            q.colorRgba = PackRgba8Local(1.0f, 1.0f, 1.0f, alpha);
            q.textureFilePath = inst.glassTexturePath;
            q.drawPriority = static_cast<uint8_t>(chrome::fx::FxDrawPriority::Sequences);
            q.blendMode = static_cast<uint8_t>(chrome::fx::FxBlendMode::Mix);
            outQuads.push_back(std::move(q));
        }
    }
}

void RuntimeBrokenGlassManager::CaptureSaveState(int32_t& outNextGlassId,
                                                 std::vector<RuntimeGlassSaveRecord>& outRecords) const {
    // SRC: ChromeEngine2.c:157464-157750 (FUN_1013fe60/FUN_10140060: CFXBrokenGlassManager save)
    outNextGlassId = nextGlassId_;
    outRecords.clear();
    outRecords.reserve(instances_.size());
    for (const auto& inst : instances_) {
        RuntimeGlassSaveRecord rec{};
        rec.glassId = inst.id;
        rec.state = static_cast<int32_t>(inst.state);
        rec.meshObjHandle = inst.meshObjHandle;
        rec.meshElementIdx = inst.meshElementIdx;
        rec.elapsedBrokenSec = inst.elapsedBrokenSec;
        rec.ageSec = inst.ageSec;
        rec.maxFragmentSize = inst.maxFragmentSize;
        rec.gravity[0] = inst.gravity[0];
        rec.gravity[1] = inst.gravity[1];
        rec.gravity[2] = inst.gravity[2];
        outRecords.push_back(rec);
    }
}

void RuntimeBrokenGlassManager::RestoreSaveState(int32_t savedNextGlassId,
                                                 const std::vector<RuntimeGlassSaveRecord>& records) {
    // SRC: ChromeEngine2.c:157464-157750 (FUN_10140470: CFXBrokenGlassManager load + element hidden/collision sync)
    if (savedNextGlassId > nextGlassId_) {
        nextGlassId_ = savedNextGlassId;
    }

    // First reset all existing instances that are not listed as broken back to Intact
    for (const auto& rec : records) {
        if (rec.meshObjHandle == 0u || rec.meshElementIdx < 0) continue;
        RuntimeGlassInstance* inst = FindGlassByElementMutable(rec.meshObjHandle, rec.meshElementIdx);
        if (!inst) {
            RuntimeGlassInstance created{};
            created.id = (rec.glassId > 0) ? rec.glassId : nextGlassId_++;
            created.meshObjHandle = rec.meshObjHandle;
            created.meshElementIdx = rec.meshElementIdx;
            instances_.push_back(std::move(created));
            inst = &instances_.back();
        }
        inst->id = (rec.glassId > 0) ? rec.glassId : inst->id;
        const int32_t clampedState = std::clamp(rec.state, 0, 2);
        inst->state = static_cast<GlassState>(clampedState);
        inst->elapsedBrokenSec = rec.elapsedBrokenSec;
        inst->ageSec = (rec.ageSec > 0.01f) ? rec.ageSec : 5.0f;
        inst->maxFragmentSize = (rec.maxFragmentSize > 1.0f) ? rec.maxFragmentSize : 60.0f;
        inst->gravity[0] = rec.gravity[0];
        inst->gravity[1] = rec.gravity[1];
        inst->gravity[2] = rec.gravity[2];
        if (elemStateCb_) {
            const bool hidden = (inst->state != GlassState::Intact);
            elemStateCb_(inst->meshObjHandle, inst->meshElementIdx, hidden);
        }
    }
}

} // namespace chrome::env
