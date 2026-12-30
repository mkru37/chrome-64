#pragma once

#include "env/env_types.h"

#include <cstdint>
#include <vector>

namespace chrome::env {

// Per-level dynamic light manager (x86 counterpart: CLightManager at level+0x358)
// SRC: ChromeEngine2.c:39145-39390 (FUN_1003ae20/af90/b120/b170/b1c0),
//      40033-40160 (FUN_1003bf40/c190), 42027 (AABB light selection)
class RuntimeLightManager {
public:
    RuntimeLightManager() = default;

    void Clear();

    // Persistent dynamic lights (GameObject.AddLight / RemoveLight)
    // SRC: JavaChromeEngine/GameObject.java:3200-3235, ChromeEngine2.c:39200-39340
    int32_t AddLight(const float posOrDir[3], const float color[3], bool isDirectional);
    bool RemoveLight(int32_t id);

    // Default level light (GameObject.SetDefaultLight / SetDefaultLightColor)
    // SRC: ChromeEngine2.c:40033-40160
    void SetDefaultLight(const float posOrDir[3], const float color[3], bool isDirectional);
    void SetDefaultLightColor(const float color[3]);
    const RuntimeDefaultLight& DefaultLight() const { return defaultLight_; }

    // Per-frame dynamic lights (RuntimeLightObject instances & CFXLightObject FX.Light())
    // SRC: ChromeEngine2.c:39350 (FUN_1003b1c0), 172045-172220 (CFXLightObject)
    void ClearFrameLights();
    void AddFrameLight(const RuntimeDynamicLight& light);

    // Packs up to maxLights (<= kMaxGpuDynamicLights) closest enabled lights into std140 vec4 arrays.
    // outPosRange[i]  = { pos.x, pos.y, pos.z, range }
    // outColorType[i] = { r, g, b, static_cast<float>(type) }
    // outDirMin[i]    = { dir.x, dir.y, dir.z, minDistance }
    // outExtra[i]     = { attenK, 0, 0, 0 } where attenK = (1 / clamp(attenuationAtMax, 0.01, 0.99)) - 1 (optional)
    // Returns number of packed lights.
    size_t PackGpuLights(const float cameraPos[3],
                         float outPosRange[kMaxGpuDynamicLights][4],
                         float outColorType[kMaxGpuDynamicLights][4],
                         float outDirMin[kMaxGpuDynamicLights][4],
                         size_t maxLights = kMaxGpuDynamicLights,
                         float outExtra[kMaxGpuDynamicLights][4] = nullptr) const;

    size_t PersistentLightCount() const { return persistentLights_.size(); }
    size_t FrameLightCount() const { return frameLights_.size(); }

private:
    int32_t nextLightId_ = 1;
    RuntimeDefaultLight defaultLight_{};
    std::vector<RuntimeDynamicLight> persistentLights_;
    std::vector<RuntimeDynamicLight> frameLights_;
};

} // namespace chrome::env
