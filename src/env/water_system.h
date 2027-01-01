#pragma once

#include "env/env_types.h"
#include "level/level_map_loader.h"
#include "renderer/vulkan_types.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::env {

// Per-frame underwater camera update output
// SRC: ChromeEngine2.c:38456-38464 (10 cm surface guard), 38610-38625 (FOV wave), 38810-38960 (UnderwaterChanged)
struct WaterCameraEval {
    bool isUnderwater = false;
    bool environmentChanged = false;
    int32_t newEnvironment = 0; // 2 = underwater, 0 = above water (Module.OnCameraEnvironmentChange)
    float adjustedCamY = 0.0f;
    float fovWaveScaleX = 0.0f; // sin(dt * speedLR) * amp
    float fovWaveScaleY = 0.0f; // sin(dt * speedTB) * amp
};

// Runtime water plane & underwater effects manager (x86 counterpart: CWater)
// SRC: ChromeEngine2.c:23830-23865, 37658-37760 (FUN_10037390), 38100-38790, 38810-38960
class RuntimeWaterSystem {
public:
    RuntimeWaterSystem() = default;

    void Clear();

    // Parses water script (e.g. Data/materials/water/Level00_Water.mat) for $TERRAINSIZE & $TEXTUREBORDER
    // SRC: Original/Data/materials/water/Level00_Water.mat:1-5, ChromeEngine2.c:37658-37760
    bool LoadWater(const std::string& scriptPath,
                   float waterLevel,
                   const std::filesystem::path& dataDir);

    // Populates CWater state from parsed .map chunk 0x0019 (sub-chunks 0x0046 & 0x0068)
    // SRC: ChromeEngine2.c:18725-18729, 37690-37758 (FUN_10037390)
    bool LoadFromLevelMap(const chrome::level::RuntimeLevelWater& mapWater,
                          const std::filesystem::path& dataDir);

    void SetWaterLevel(float level) { state_.waterLevel = level; }
    float GetWaterLevel() const { return state_.waterLevel; }

    void SetWaterTreeLOD(int32_t lod) { state_.treeLod = lod; }
    int32_t GetWaterTreeLOD() const { return state_.treeLod; }

    void EnableWater(bool enabled) { state_.enabled = enabled; }
    bool IsWaterEnabled() const { return state_.enabled; }
    bool IsWaterLoaded() const { return state_.loaded; }

    // Underwater camera & fog parameters
    // SRC: JavaChromeEngine/Module.java:400-450, ChromeEngine2.c:37735-37758
    void SetUnderWaterFOVWave(float speedLR, float speedTB, float amplitude);
    void SetUnderWaterFog(bool enable, float r, float g, float b, float nearD, float farD);
    void SetUnderWaterParams(float r, float g, float b, float a, bool skyVisible);

    // Evaluates camera immersion, +-10 cm surface guard, FOV wave and environment transitions
    // SRC: ChromeEngine2.c:38456-38464, 38610-38625, 38810-38960
    WaterCameraEval EvaluateCamera(float camY, float elapsedTimeSec);

    // Clears submerged state silently when outdoor/water is not visible from an indoor portal sector
    // SRC: Original/ChromeEngine2.dll:0x1001A414-0x1001A465 (CLevel::Render calls SetCamUnderwater(0) twice when !bOutdoorVisible)
    void ClearUnderwaterState();

    // Builds subdivided water surface mesh at Y = waterLevel + 8 outer ocean quads out to +-outerExtent
    // SRC: Original/Data/materials/Templates/_Water.mtt:421-445, ChromeEngine2.c:38000-38025 (FUN_10037d20),
    //      ChromeEngine2.dll:0x10038A53-0x10038B85 & 0x102A0A04 (outer extent = 1000000.0f)
    void BuildWaterSurfaceMesh(float minX,
                               float maxX,
                               float minZ,
                               float maxZ,
                               float timeSec,
                               std::vector<chrome::renderer::GpuVertex3D>& outVerts,
                               std::vector<uint32_t>& outIndices,
                               float outerExtent = 1000000.0f) const;

    const RuntimeWaterState& State() const { return state_; }
    RuntimeWaterState& MutableState() { return state_; }

private:
    RuntimeWaterState state_{};
};

} // namespace chrome::env
