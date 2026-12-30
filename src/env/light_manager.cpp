#include "env/light_manager.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace chrome::env {

void RuntimeLightManager::Clear() {
    persistentLights_.clear();
    frameLights_.clear();
    defaultLight_ = {};
    nextLightId_ = 1;
}

int32_t RuntimeLightManager::AddLight(const float posOrDir[3], const float color[3], bool isDirectional) {
    // SRC: ChromeEngine2.c:39200-39340 (FUN_1003b120/170), JavaChromeEngine/GameObject.java:3215-3225
    RuntimeDynamicLight l{};
    l.id = nextLightId_++;
    l.type = isDirectional ? RuntimeLightType::Directional : RuntimeLightType::Omni;
    l.position[0] = posOrDir[0];
    l.position[1] = posOrDir[1];
    l.position[2] = posOrDir[2];
    l.color[0] = color[0];
    l.color[1] = color[1];
    l.color[2] = color[2];
    // TODO(RE): verify default omni range for GameObject.AddLight (CLight ctor sets maxDist=1.0f in ChromeEngine2.c:284654)
    l.range = isDirectional ? 1000000.0f : 1000.0f;
    l.minDistance = 0.0f;             // SRC: ChromeEngine2.c:284651 (+0x20C)
    l.maxDistance = l.range;          // SRC: ChromeEngine2.c:284654 (+0x210)
    l.attenuationAtMax = 0.1f;        // SRC: ChromeEngine2.c:284655 (+0x214)
    l.enabled = true;
    const int32_t id = l.id;
    persistentLights_.push_back(l);
    return id;
}

bool RuntimeLightManager::RemoveLight(int32_t id) {
    // SRC: ChromeEngine2.c:39310 (CLightManager::RemoveLight)
    auto it = std::find_if(persistentLights_.begin(), persistentLights_.end(),
                           [id](const RuntimeDynamicLight& l) { return l.id == id; });
    if (it == persistentLights_.end()) {
        return false;
    }
    persistentLights_.erase(it);
    return true;
}

void RuntimeLightManager::SetDefaultLight(const float posOrDir[3], const float color[3], bool isDirectional) {
    // SRC: ChromeEngine2.c:40033-40160 (FUN_1003bf40/c190), JavaChromeEngine/GameObject.java:3200-3214
    defaultLight_.posOrDir[0] = posOrDir[0];
    defaultLight_.posOrDir[1] = posOrDir[1];
    defaultLight_.posOrDir[2] = posOrDir[2];
    defaultLight_.color[0] = color[0];
    defaultLight_.color[1] = color[1];
    defaultLight_.color[2] = color[2];
    defaultLight_.isDirectional = isDirectional;
    defaultLight_.enabled = true;
}

void RuntimeLightManager::SetDefaultLightColor(const float color[3]) {
    // SRC: ChromeEngine2.c:40110 (FUN_1003c190)
    defaultLight_.color[0] = color[0];
    defaultLight_.color[1] = color[1];
    defaultLight_.color[2] = color[2];
}

void RuntimeLightManager::ClearFrameLights() {
    frameLights_.clear();
}

void RuntimeLightManager::AddFrameLight(const RuntimeDynamicLight& light) {
    // SRC: ChromeEngine2.c:39350 (FUN_1003b1c0: per-frame dynamic light submission)
    if (!light.enabled) {
        return;
    }
    if (light.color[0] <= 1e-4f && light.color[1] <= 1e-4f && light.color[2] <= 1e-4f) {
        return;
    }
    frameLights_.push_back(light);
}

size_t RuntimeLightManager::PackGpuLights(const float cameraPos[3],
                                          float outPosRange[kMaxGpuDynamicLights][4],
                                          float outColorType[kMaxGpuDynamicLights][4],
                                          float outDirMin[kMaxGpuDynamicLights][4],
                                          size_t maxLights,
                                          float outExtra[kMaxGpuDynamicLights][4]) const {
    // SRC: ChromeEngine2.c:42027 (CLightManager selects closest active lights), docs/re/RE-032-environment-lights-water-grass-glass-decals.md §3.1
    const size_t cap = std::min(maxLights, kMaxGpuDynamicLights);
    struct Candidate {
        const RuntimeDynamicLight* light = nullptr;
        float distSq = 0.0f;
    };

    std::vector<Candidate> candidates;
    candidates.reserve(persistentLights_.size() + frameLights_.size());

    auto collect = [&](const std::vector<RuntimeDynamicLight>& list) {
        for (const auto& l : list) {
            if (!l.enabled) continue;
            if (l.color[0] <= 1e-4f && l.color[1] <= 1e-4f && l.color[2] <= 1e-4f) continue;
            float distSq = 0.0f;
            if (l.type != RuntimeLightType::Directional) {
                const float dx = l.position[0] - cameraPos[0];
                const float dy = l.position[1] - cameraPos[1];
                const float dz = l.position[2] - cameraPos[2];
                distSq = dx * dx + dy * dy + dz * dz;
            }
            candidates.push_back({&l, distSq});
        }
    };
    collect(persistentLights_);
    collect(frameLights_);

    if (candidates.size() > cap) {
        std::partial_sort(candidates.begin(),
                          candidates.begin() + static_cast<std::ptrdiff_t>(cap),
                          candidates.end(),
                          [](const Candidate& a, const Candidate& b) { return a.distSq < b.distSq; });
        candidates.resize(cap);
    }

    const size_t count = candidates.size();
    for (size_t i = 0; i < count; ++i) {
        const auto& l = *candidates[i].light;
        outPosRange[i][0] = l.position[0];
        outPosRange[i][1] = l.position[1];
        outPosRange[i][2] = l.position[2];
        outPosRange[i][3] = std::max(1.0f, l.range);

        outColorType[i][0] = l.color[0];
        outColorType[i][1] = l.color[1];
        outColorType[i][2] = l.color[2];
        outColorType[i][3] = static_cast<float>(static_cast<int32_t>(l.type));

        outDirMin[i][0] = l.direction[0];
        outDirMin[i][1] = l.direction[1];
        outDirMin[i][2] = l.direction[2];
        outDirMin[i][3] = std::max(0.0f, l.minDistance);

        if (outExtra != nullptr) {
            // SRC: ChromeEngine2.c:284655 (CLight::attenuationAtMax +0x214, default 0.1f)
            // Inverse-square curve 1 / (1 + k * u^2) equals attenuationAtMax at u = 1 => k = (1 / attenAtMax) - 1.
            const float attMax = std::clamp(l.attenuationAtMax, 0.01f, 0.99f);
            outExtra[i][0] = (1.0f / attMax) - 1.0f;
            outExtra[i][1] = 0.0f;
            outExtra[i][2] = 0.0f;
            outExtra[i][3] = 0.0f;
        }
    }
    return count;
}

} // namespace chrome::env
