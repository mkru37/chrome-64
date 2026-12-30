#include "env/grass_system.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

namespace chrome::env {

namespace {

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool WildcardMatchIcase(const std::string& text, const std::string& pattern) {
    const std::string t = ToLowerAscii(text);
    const std::string p = ToLowerAscii(pattern);
    if (p.empty() || p == "*") return true;
    if (p.find('*') == std::string::npos && p.find('?') == std::string::npos) {
        return t.find(p) != std::string::npos;
    }
    size_t ti = 0, pi = 0, starIdx = std::string::npos, matchIdx = 0;
    while (ti < t.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
            ++ti;
            ++pi;
        } else if (pi < p.size() && p[pi] == '*') {
            starIdx = pi++;
            matchIdx = ti;
        } else if (starIdx != std::string::npos) {
            pi = starIdx + 1;
            ti = ++matchIdx;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

} // namespace

void RuntimeGrassSystem::Clear() {
    types_.clear();
    cells_.clear();
    instances_.clear();
    pushers_.clear();
    lastFacesGrass_ = 0;
}

std::string RuntimeGrassSystem::ResolveGrassMaterialPath(const std::string& rawName,
                                                         const std::filesystem::path& dataDir) {
    // SRC: ChromeEngine2.c:42126-42225 (data\materials\grass\<stem>.mat with fallback grass.mat)
    const std::filesystem::path grassDir = dataDir / "materials" / "grass";
    const std::filesystem::path rawPath(rawName);
    const std::string stem = rawPath.stem().string();

    auto tryCandidate = [&](const std::filesystem::path& p) -> std::string {
        std::error_code ec;
        if (!p.empty() && std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
            return p.string();
        }
        return {};
    };

    if (!rawName.empty()) {
        if (auto found = tryCandidate(dataDir / rawName); !found.empty()) return found;
        if (auto found = tryCandidate(grassDir / rawName); !found.empty()) return found;
        if (!stem.empty()) {
            if (auto found = tryCandidate(grassDir / (stem + ".mat")); !found.empty()) return found;
            if (auto found = tryCandidate(grassDir / (stem + "_lit.mat")); !found.empty()) return found;
        }
    }
    if (auto found = tryCandidate(grassDir / "grass.mat"); !found.empty()) return found;
    return "grass.mat";
}

bool RuntimeGrassSystem::LoadFromLevelMap(const chrome::level::RuntimeLevelMap& map,
                                          const std::filesystem::path& dataDir) {
    // SRC: ChromeEngine2.c:18721 (chunk 0x0011 CGrass), 41217-41264 (max 10 types, visRange=factor*visMult),
    //      41580-41605 (quantized instances + brightness), 45240-45283 (FUN_10044700: kind==2 fallback)
    Clear();

    // Primary path: serialized CGrass quadtree from root chunk 0x0011 -> 0x0060
    if (map.grass.loaded && !map.grass.types.empty() && !map.grass.instances.empty()) {
        const float visMult = (map.grass.vis_multiplier > 1.0f) ? map.grass.vis_multiplier : 50000.0f;
        const size_t nTypes = std::min<size_t>(map.grass.types.size(), kMaxGrassTypes);
        types_.reserve(nTypes);
        for (size_t i = 0; i < nTypes; ++i) {
            const auto& src = map.grass.types[i];
            RuntimeGrassType gt{};
            gt.name = src.path;
            gt.materialPath = ResolveGrassMaterialPath(src.path, dataDir);
            gt.visRangeFactor = (src.vis_range_factor > 1e-4f) ? src.vis_range_factor : 0.15f;
            const float vr = gt.visRangeFactor * visMult;
            gt.visibilityRange = (vr > 50.0f && vr < 100000.0f) ? vr : 7500.0f;
            gt.materialDirty = true;
            types_.push_back(std::move(gt));
        }

        cells_.reserve(map.grass.cells.size());
        for (const auto& sc : map.grass.cells) {
            RuntimeGrassCell c{};
            std::memcpy(c.aabbMin, sc.aabb_min, sizeof(c.aabbMin));
            std::memcpy(c.aabbMax, sc.aabb_max, sizeof(c.aabbMax));
            c.firstInstance = sc.first_instance;
            c.instanceCount = sc.instance_count;
            cells_.push_back(c);
        }

        instances_.reserve(map.grass.instances.size());
        for (const auto& si : map.grass.instances) {
            RuntimeGrassInstance gi{};
            gi.pos[0] = si.pos[0];
            gi.pos[1] = si.pos[1];
            gi.pos[2] = si.pos[2];
            gi.width = si.width;
            gi.height = si.height;
            // Deterministic pseudo-random yaw from world XZ so crossed billboards vary naturally
            const uint32_t hx = static_cast<uint32_t>(std::fabs(si.pos[0]) * 13.0f) * 2654435761u;
            const uint32_t hz = static_cast<uint32_t>(std::fabs(si.pos[2]) * 17.0f) * 2246822519u;
            gi.yaw = static_cast<float>((hx ^ hz) & 0x3FFu) * (6.2831853f / 1024.0f);
            gi.brightness = si.brightness;
            gi.typeIndex = std::min<uint32_t>(si.type_index, static_cast<uint32_t>(types_.size() - 1u));
            instances_.push_back(gi);
        }
        return !instances_.empty();
    }

    // Fallback path: unbaked kind==2 grass instances in chunk 0x0008 -> 0x000C
    std::unordered_map<uint32_t, uint32_t> treeTypeToGrassType;
    for (uint32_t ti = 0; ti < map.tree_types.size(); ++ti) {
        const auto& tt = map.tree_types[ti];
        if ((tt.kind & 2u) == 0u) {
            continue;
        }
        if (types_.size() >= kMaxGrassTypes) {
            break;
        }
        RuntimeGrassType gt{};
        gt.name = tt.path;
        gt.materialPath = ResolveGrassMaterialPath(tt.path, dataDir);
        gt.visibilityRange = (tt.param_84 > 10.0f && tt.param_84 < 100000.0f) ? tt.param_84 : 3500.0f;
        gt.materialDirty = true;
        const uint32_t grassIdx = static_cast<uint32_t>(types_.size());
        types_.push_back(std::move(gt));
        treeTypeToGrassType[ti] = grassIdx;
    }

    if (types_.empty()) {
        return false;
    }

    for (const auto& inst : map.trees) {
        auto it = treeTypeToGrassType.find(inst.tree_type_index);
        if (it == treeTypeToGrassType.end()) {
            continue;
        }
        const float* m = inst.world_matrix;
        const float sx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        const float sy = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
        RuntimeGrassInstance gi{};
        gi.pos[0] = m[12];
        gi.pos[1] = m[13];
        gi.pos[2] = m[14];
        gi.width = (sx > 1e-3f) ? (sx * 80.0f) : 80.0f;
        gi.height = (sy > 1e-3f) ? (sy * 80.0f) : 80.0f;
        gi.yaw = std::atan2(m[2], m[0]);
        gi.brightness = (inst.param_64 > 0.0f && inst.param_64 <= 1.0f) ? inst.param_64 : 1.0f;
        gi.typeIndex = it->second;
        instances_.push_back(gi);
    }
    return !instances_.empty();
}

size_t RuntimeGrassSystem::ReplaceGrassMaterial(const std::string& pattern,
                                                const std::string& materialName,
                                                const std::filesystem::path& dataDir) {
    // SRC: JavaChromeEngine/Module.java:250-265, ChromeEngine2.c:42126-42225
    const std::string resolved = ResolveGrassMaterialPath(materialName, dataDir);
    size_t replaced = 0;
    for (auto& gt : types_) {
        if (WildcardMatchIcase(gt.name, pattern) ||
            WildcardMatchIcase(gt.materialPath, pattern)) {
            gt.materialPath = resolved;
            gt.gpuMaterialBinding = 0;
            gt.materialDirty = true;
            ++replaced;
        }
    }
    return replaced;
}

void RuntimeGrassSystem::SetVisibilityRangeMultiplier(float mult) {
    // SRC: ChromeEngine2.c:40665-40690 (FUN_1003cd90 CGrass::SetVisibilityRange replaces this+0x44)
    if (mult > 10.0f) {
        // Absolute range parameter (e.g. 50000.0f from Module.SetGrassVisibilityRange)
        visibilityRangeMultiplier_ = 1.0f;
        for (auto& gt : types_) {
            const float vr = gt.visRangeFactor * mult;
            if (vr > 50.0f && vr < 100000.0f) {
                gt.visibilityRange = vr;
            }
        }
    } else if (mult > 1e-3f) {
        visibilityRangeMultiplier_ = mult;
    }
}

void RuntimeGrassSystem::RegisterPusher(uint32_t meshObjHandle, int32_t elemIdx, float radius) {
    // SRC: JavaChromeEngine/MeshObject.java:1775-1790
    for (auto& p : pushers_) {
        if (!p.isTransientDrop && p.meshObjHandle == meshObjHandle && p.meshElementIdx == elemIdx) {
            p.radius = std::max(1.0f, radius);
            return;
        }
    }
    RuntimeGrassPusher p{};
    p.meshObjHandle = meshObjHandle;
    p.meshElementIdx = elemIdx;
    p.radius = std::max(1.0f, radius);
    p.isTransientDrop = false;
    pushers_.push_back(p);
}

void RuntimeGrassSystem::UnregisterPusher(uint32_t meshObjHandle, int32_t elemIdx) {
    pushers_.erase(std::remove_if(pushers_.begin(), pushers_.end(),
                                  [&](const RuntimeGrassPusher& p) {
                                      return !p.isTransientDrop &&
                                             p.meshObjHandle == meshObjHandle &&
                                             p.meshElementIdx == elemIdx;
                                  }),
                   pushers_.end());
}

void RuntimeGrassSystem::UnregisterPushersForMesh(uint32_t meshObjHandle) {
    pushers_.erase(std::remove_if(pushers_.begin(), pushers_.end(),
                                  [&](const RuntimeGrassPusher& p) {
                                      return !p.isTransientDrop && p.meshObjHandle == meshObjHandle;
                                  }),
                   pushers_.end());
}

void RuntimeGrassSystem::UpdatePusherPosition(uint32_t meshObjHandle, int32_t elemIdx, const float worldPos[3]) {
    for (auto& p : pushers_) {
        if (!p.isTransientDrop && p.meshObjHandle == meshObjHandle && p.meshElementIdx == elemIdx) {
            p.worldPos[0] = worldPos[0];
            p.worldPos[1] = worldPos[1];
            p.worldPos[2] = worldPos[2];
        }
    }
}

void RuntimeGrassSystem::DropSphere(const float worldPos[3], float radius) {
    // SRC: JavaChromeEngine/MeshObject.java:1788 (GrassPusher_DropSphere)
    RuntimeGrassPusher p{};
    p.worldPos[0] = worldPos[0];
    p.worldPos[1] = worldPos[1];
    p.worldPos[2] = worldPos[2];
    p.radius = std::max(1.0f, radius);
    p.isTransientDrop = true;
    pushers_.push_back(p);
}

void RuntimeGrassSystem::ClearTransientPushers() {
    pushers_.erase(std::remove_if(pushers_.begin(), pushers_.end(),
                                  [](const RuntimeGrassPusher& p) { return p.isTransientDrop; }),
                   pushers_.end());
}

void RuntimeGrassSystem::BuildFrameGeometry(const float cameraPos[3],
                                            const float cameraForward[3],
                                            const float (*frustumPlanes)[4],
                                            float timeSec,
                                            std::vector<GrassTypeBatch>& outBatches) {
    // SRC: ChromeEngine2.c:40665-40690 (FUN_1003cd90 invRangeSq), 41353 (half-width pal[i][0]),
    //      41857-41893 (Y-axis cylindrical camera-facing single billboard quad), 41932-42050 (frustum cull)
    outBatches.clear();
    lastFacesGrass_ = 0;
    if (!renderGrass_ || types_.empty() || instances_.empty()) {
        return;
    }

    const float globalRange = (visibilityRangeMultiplier_ > 1e-3f) ? visibilityRangeMultiplier_ : 1.0f;
    outBatches.resize(types_.size());
    float invRangeSq[kMaxGrassTypes]{};
    float rangeSq[kMaxGrassTypes]{};
    float maxEffectiveRange = 0.0f;
    for (uint32_t ti = 0; ti < types_.size(); ++ti) {
        outBatches[ti].typeIndex = ti;
        const float r = std::max(types_[ti].visibilityRange * globalRange, 1.0f);
        rangeSq[ti] = r * r;
        invRangeSq[ti] = 1.0f / (r * r);
        maxEffectiveRange = std::max(maxEffectiveRange, r);
    }
    const float maxRangeSq = maxEffectiveRange * maxEffectiveRange;

    // Y-axis cylindrical camera-facing billboard right vector: right = normalize((-fwd.z, 0, fwd.x))
    // SRC: ChromeEngine2.c:41857-41893 (FUN_1003e270: fStack_4c = -fwdZ, fStack_44 = fwdX)
    float fwdX = cameraForward ? cameraForward[0] : 0.0f;
    float fwdZ = cameraForward ? cameraForward[2] : -1.0f;
    const float fwdLen = std::sqrt(fwdX * fwdX + fwdZ * fwdZ);
    if (fwdLen > 1e-4f) {
        fwdX /= fwdLen;
        fwdZ /= fwdLen;
    } else {
        fwdX = 0.0f;
        fwdZ = -1.0f;
    }
    const float rightX = -fwdZ;
    const float rightZ = fwdX;

    // AlphaFunc("greater", 64) cutoff: skip clumps whose quadratic fade already falls below 64/255
    // SRC: Data/Materials/Templates/_Grass.mtt:28, ChromeEngine2.c:40682, 41271 (invRangeSq)
    constexpr float kAlphaCutoff = 64.0f / 255.0f;
    const bool hasPushers = !pushers_.empty();

    auto emitInstance = [&](const RuntimeGrassInstance& inst) {
        const uint32_t ti = inst.typeIndex;
        if (ti >= types_.size()) return;
        const float dx = inst.pos[0] - cameraPos[0];
        const float dy = inst.pos[1] - cameraPos[1];
        const float dz = inst.pos[2] - cameraPos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq >= rangeSq[ti]) {
            return;
        }
        const float distFade = 1.0f - distSq * invRangeSq[ti];
        if (distFade <= kAlphaCutoff) {
            return;
        }

        const float phase = timeSec * 1.8f + (inst.pos[0] + inst.pos[2]) * 0.005f;
        float bendX = std::sin(phase) * (inst.height * 0.06f);
        float bendZ = std::cos(phase * 0.85f) * (inst.height * 0.04f);

        if (hasPushers) {
            for (const auto& pusher : pushers_) {
                const float px = inst.pos[0] - pusher.worldPos[0];
                const float py = inst.pos[1] - pusher.worldPos[1];
                const float pz = inst.pos[2] - pusher.worldPos[2];
                const float dSq = px * px + py * py + pz * pz;
                const float rSq = pusher.radius * pusher.radius;
                if (dSq < rSq && dSq > 1e-4f) {
                    const float d = std::sqrt(dSq);
                    const float factor = (1.0f - d / pusher.radius) * inst.height * 0.75f;
                    const float horizLen = std::sqrt(px * px + pz * pz);
                    if (horizLen > 1e-3f) {
                        bendX += (px / horizLen) * factor;
                        bendZ += (pz / horizLen) * factor;
                    }
                }
            }
        }

        auto& batch = outBatches[ti];
        // SRC: ChromeEngine2.c:41353 (size_palette[i][0] is half-width: [pos.x - fVar3 .. pos.x + fVar3])
        const float halfW = inst.width;
        const float h = inst.height;
        const float rx = rightX * halfW;
        const float rz = rightZ * halfW;

        const uint32_t baseV = static_cast<uint32_t>(batch.vertices.size());
        chrome::renderer::GpuVertex3D v[4]{};
        // Bottom-left
        v[0].pos[0] = inst.pos[0] - rx; v[0].pos[1] = inst.pos[1];     v[0].pos[2] = inst.pos[2] - rz;
        v[0].normal[1] = 1.0f; v[0].uv0[0] = 0.0f; v[0].uv0[1] = 1.0f;
        v[0].uv1[0] = inst.brightness; v[0].uv1[1] = distFade;
        // Bottom-right
        v[1].pos[0] = inst.pos[0] + rx; v[1].pos[1] = inst.pos[1];     v[1].pos[2] = inst.pos[2] + rz;
        v[1].normal[1] = 1.0f; v[1].uv0[0] = 1.0f; v[1].uv0[1] = 1.0f;
        v[1].uv1[0] = inst.brightness; v[1].uv1[1] = distFade;
        // Top-right (with wind sway & pusher bend)
        v[2].pos[0] = inst.pos[0] + rx + bendX; v[2].pos[1] = inst.pos[1] + h; v[2].pos[2] = inst.pos[2] + rz + bendZ;
        v[2].normal[1] = 1.0f; v[2].uv0[0] = 1.0f; v[2].uv0[1] = 0.0f;
        v[2].uv1[0] = inst.brightness; v[2].uv1[1] = distFade;
        // Top-left (with wind sway & pusher bend)
        v[3].pos[0] = inst.pos[0] - rx + bendX; v[3].pos[1] = inst.pos[1] + h; v[3].pos[2] = inst.pos[2] - rz + bendZ;
        v[3].normal[1] = 1.0f; v[3].uv0[0] = 0.0f; v[3].uv0[1] = 0.0f;
        v[3].uv1[0] = inst.brightness; v[3].uv1[1] = distFade;

        batch.vertices.push_back(v[0]);
        batch.vertices.push_back(v[1]);
        batch.vertices.push_back(v[2]);
        batch.vertices.push_back(v[3]);
        batch.indices.push_back(baseV + 0u);
        batch.indices.push_back(baseV + 1u);
        batch.indices.push_back(baseV + 2u);
        batch.indices.push_back(baseV + 0u);
        batch.indices.push_back(baseV + 2u);
        batch.indices.push_back(baseV + 3u);
        lastFacesGrass_ += 2;
    };

    auto aabbInFrustum = [&](const float aMin[3], const float aMax[3]) -> bool {
        if (!frustumPlanes) return true;
        // Outward-pointing frustum planes (s > r => outside/culled), matching FUN_10203140 / TestWorldAabbInFrustum
        // SRC: ChromeEngine2.c:41940 (FUN_1003e750), 272599-272645 (FUN_102030f0)
        const float cx = (aMin[0] + aMax[0]) * 0.5f;
        const float cy = (aMin[1] + aMax[1]) * 0.5f;
        const float cz = (aMin[2] + aMax[2]) * 0.5f;
        const float hx = (aMax[0] - aMin[0]) * 0.5f;
        const float hy = (aMax[1] - aMin[1]) * 0.5f;
        const float hz = (aMax[2] - aMin[2]) * 0.5f;
        for (int p = 0; p < 6; ++p) {
            const float* pl = frustumPlanes[p];
            const float s = pl[0] * cx + pl[1] * cy + pl[2] * cz + pl[3];
            const float r = std::fabs(pl[0]) * hx + std::fabs(pl[1]) * hy + std::fabs(pl[2]) * hz;
            if (s > r) return false;
        }
        return true;
    };

    if (!cells_.empty()) {
        // Fast spatial cell AABB range + frustum culling (CGrass quadtree leaves, ChromeEngine2.c:41932-42050)
        for (const auto& cell : cells_) {
            const float cx = std::clamp(cameraPos[0], cell.aabbMin[0], cell.aabbMax[0]) - cameraPos[0];
            const float cy = std::clamp(cameraPos[1], cell.aabbMin[1], cell.aabbMax[1]) - cameraPos[1];
            const float cz = std::clamp(cameraPos[2], cell.aabbMin[2], cell.aabbMax[2]) - cameraPos[2];
            if (cx * cx + cy * cy + cz * cz > maxRangeSq) {
                continue;
            }
            if (!aabbInFrustum(cell.aabbMin, cell.aabbMax)) {
                continue;
            }
            const uint32_t endIdx = std::min<uint32_t>(
                cell.firstInstance + cell.instanceCount, static_cast<uint32_t>(instances_.size()));
            for (uint32_t i = cell.firstInstance; i < endIdx; ++i) {
                emitInstance(instances_[i]);
            }
        }
    } else {
        for (const auto& inst : instances_) {
            emitInstance(inst);
        }
    }
}

} // namespace chrome::env
