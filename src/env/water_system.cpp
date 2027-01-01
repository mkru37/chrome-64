#include "env/water_system.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace chrome::env {

namespace {

std::string TrimQuotesAndSpaces(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::filesystem::path ResolveWaterScriptPath(const std::string& rawPath,
                                             const std::filesystem::path& dataDir) {
    std::error_code ec;
    if (rawPath.empty()) return {};

    auto check = [&](const std::filesystem::path& p) -> std::filesystem::path {
        if (!p.empty() && std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
            return p;
        }
        return {};
    };

    if (auto p = check(std::filesystem::path(rawPath)); !p.empty()) return p;
    if (auto p = check(dataDir / rawPath); !p.empty()) return p;
    if (auto p = check(dataDir.parent_path() / rawPath); !p.empty()) return p;
    if (auto p = check(dataDir / "materials" / "water" / rawPath); !p.empty()) return p;
    if (auto p = check(dataDir / "materials" / rawPath); !p.empty()) return p;
    const std::string leaf = std::filesystem::path(rawPath).filename().string();
    if (!leaf.empty() && leaf != rawPath) {
        if (auto p = check(dataDir / "materials" / "water" / leaf); !p.empty()) return p;
    }
    if (rawPath.find('.') == std::string::npos) {
        if (auto p = check(dataDir / "materials" / "water" / (rawPath + ".mat")); !p.empty()) return p;
    }
    return {};
}

} // namespace

void RuntimeWaterSystem::Clear() {
    state_ = {};
}

bool RuntimeWaterSystem::LoadWater(const std::string& scriptPath,
                                   float waterLevel,
                                   const std::filesystem::path& dataDir) {
    // SRC: Original/Data/materials/water/Level00_Water.mat:1-5, ChromeEngine2.c:37658-37760 (FUN_10037390)
    state_.scriptPath = scriptPath;
    state_.waterLevel = waterLevel;
    state_.waterPos[1] = waterLevel;
    state_.loaded = true;
    state_.enabled = true;
    state_.borderTexturePath.clear();
    state_.terrainSizeUvScale = 1.0f / 70000.0f;

    const std::filesystem::path resolved = ResolveWaterScriptPath(scriptPath, dataDir);
    if (resolved.empty()) {
        return false;
    }

    std::ifstream ifs(resolved);
    if (!ifs.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        const std::string lower = ToLowerAscii(line);
        // Parse $TERRAINSIZE(f, <float>)
        if (lower.find("$terrainsize") != std::string::npos) {
            const size_t comma = line.find(',');
            const size_t rparen = line.find(')', comma != std::string::npos ? comma : 0);
            if (comma != std::string::npos && rparen != std::string::npos && rparen > comma) {
                const std::string valStr = TrimQuotesAndSpaces(line.substr(comma + 1, rparen - comma - 1));
                try {
                    const float v = std::stof(valStr);
                    if (v > 0.0f) {
                        state_.terrainSizeUvScale = v;
                    }
                } catch (...) {
                }
            }
        }
        // Parse $TEXTUREBORDER(s, "<filename>")
        if (lower.find("$textureborder") != std::string::npos) {
            const size_t comma = line.find(',');
            const size_t rparen = line.find(')', comma != std::string::npos ? comma : 0);
            if (comma != std::string::npos && rparen != std::string::npos && rparen > comma) {
                state_.borderTexturePath = TrimQuotesAndSpaces(line.substr(comma + 1, rparen - comma - 1));
            }
        }
    }
    return true;
}

bool RuntimeWaterSystem::LoadFromLevelMap(const chrome::level::RuntimeLevelWater& mapWater,
                                          const std::filesystem::path& dataDir) {
    // SRC: ChromeEngine2.c:18725-18729 (chunk 0x0019), 37690-37758 (FUN_10037390 CWater)
    Clear();
    if (!mapWater.present) {
        return false;
    }
    const bool scriptOk = LoadWater(mapWater.material_path, mapWater.pos[1], dataDir);
    state_.loaded = true;
    state_.enabled = mapWater.enabled;
    state_.waterPos[0] = mapWater.pos[0];
    state_.waterPos[1] = mapWater.pos[1];
    state_.waterPos[2] = mapWater.pos[2];
    state_.waterSize[0] = mapWater.size[0];
    state_.waterSize[1] = mapWater.size[1];
    state_.waterSize[2] = mapWater.size[2];
    state_.waterLevel = mapWater.pos[1];
    if (mapWater.has_underwater_params) {
        SetUnderWaterFOVWave(mapWater.fov_wave_speed_lr, mapWater.fov_wave_speed_tb, mapWater.fov_wave_amplitude);
        SetUnderWaterFog(mapWater.underwater_fog_enabled,
                         mapWater.underwater_fog_color[0],
                         mapWater.underwater_fog_color[1],
                         mapWater.underwater_fog_color[2],
                         mapWater.underwater_fog_near,
                         mapWater.underwater_fog_far);
        SetUnderWaterParams(mapWater.underwater_color[0],
                            mapWater.underwater_color[1],
                            mapWater.underwater_color[2],
                            mapWater.underwater_color[3],
                            mapWater.underwater_sky_visible);
    }
    return scriptOk || state_.loaded;
}

void RuntimeWaterSystem::SetUnderWaterFOVWave(float speedLR, float speedTB, float amplitude) {
    // SRC: ChromeEngine2.c:37745-37748 (+0x170, +0x174, +0x178), Module.java:425
    state_.fovWaveSpeedLR = speedLR;
    state_.fovWaveSpeedTB = speedTB;
    state_.fovWaveAmplitude = amplitude;
}

void RuntimeWaterSystem::SetUnderWaterFog(bool enable, float r, float g, float b, float nearD, float farD) {
    // SRC: ChromeEngine2.c:37750-37758 (+0x1B8..+0x1CC), Module.java:430
    state_.underWaterFogEnabled = enable;
    state_.underWaterFogColor[0] = r;
    state_.underWaterFogColor[1] = g;
    state_.underWaterFogColor[2] = b;
    state_.underWaterFogNear = nearD;
    state_.underWaterFogFar = farD;
}

void RuntimeWaterSystem::SetUnderWaterParams(float r, float g, float b, float a, bool skyVisible) {
    // SRC: ChromeEngine2.c:37735-37744 (+0x15C..+0x16C), Module.java:434
    state_.underWaterColor[0] = r;
    state_.underWaterColor[1] = g;
    state_.underWaterColor[2] = b;
    state_.underWaterColor[3] = a;
    state_.underWaterSkyVisible = skyVisible;
}

WaterCameraEval RuntimeWaterSystem::EvaluateCamera(float camY, float elapsedTimeSec) {
    // SRC: ChromeEngine2.c:38456-38464 (|camY - waterY| < 10.0f guard),
    //      38610-38625 (sin(dt * speed) * amp), 38810-38960 (CLevelView::UnderwaterChanged)
    WaterCameraEval out{};
    out.adjustedCamY = camY;
    if (!state_.loaded || !state_.enabled) {
        if (state_.cameraWasUnderwater) {
            state_.cameraWasUnderwater = false;
            out.environmentChanged = true;
            out.newEnvironment = 0;
        }
        return out;
    }

    constexpr float kWaterSurfaceGuardCm = 10.0f; // SRC: ChromeEngine2.c:38456-38464
    const float diff = camY - state_.waterLevel;
    if (std::fabs(diff) < kWaterSurfaceGuardCm) {
        out.adjustedCamY = (diff < 0.0f)
                               ? (state_.waterLevel - kWaterSurfaceGuardCm)
                               : (state_.waterLevel + kWaterSurfaceGuardCm);
    }

    const bool underwaterNow = (camY < state_.waterLevel);
    out.isUnderwater = underwaterNow;

    if (underwaterNow != state_.cameraWasUnderwater) {
        state_.cameraWasUnderwater = underwaterNow;
        out.environmentChanged = true;
        out.newEnvironment = underwaterNow ? 2 : 0; // SRC: Module.java:438 (2=underwater, 0=air)
        if (underwaterNow) {
            state_.submergedStartTime = elapsedTimeSec;
        }
    }

    if (underwaterNow) {
        const float dt = std::max(0.0f, elapsedTimeSec - state_.submergedStartTime);
        out.fovWaveScaleX = std::sin(dt * state_.fovWaveSpeedLR) * state_.fovWaveAmplitude;
        out.fovWaveScaleY = std::sin(dt * state_.fovWaveSpeedTB) * state_.fovWaveAmplitude;
    }
    return out;
}

void RuntimeWaterSystem::ClearUnderwaterState() {
    // SRC: Original/ChromeEngine2.dll:0x1001A414-0x1001A465 (CLevel::Render resets CLevelView+0x2a/+0x2b to 0 when !bOutdoorVisible)
    state_.cameraWasUnderwater = false;
}

void RuntimeWaterSystem::BuildWaterSurfaceMesh(float minX,
                                               float maxX,
                                               float minZ,
                                               float maxZ,
                                               float timeSec,
                                               std::vector<chrome::renderer::GpuVertex3D>& outVerts,
                                               std::vector<uint32_t>& outIndices,
                                               float outerExtent) const {
    // SRC: Original/Data/materials/Templates/_Water.mtt:421-445 (ShaderQuality 1 planar noise scrolling),
    //      ChromeEngine2.c:38000-38025 (FUN_10037d20 8 outer water quads),
    //      ChromeEngine2.dll:0x10038A53-0x10038B85 & 0x102A0A04 (outer water extent = 1000000.0f)
    outVerts.clear();
    outIndices.clear();
    if (!state_.loaded || !state_.enabled) {
        return;
    }
    if (maxX < minX || maxZ < minZ) {
        return;
    }
    if (maxX == minX && maxZ == minZ && outerExtent <= 0.0f) {
        return;
    }

    // SRC: Original/Data/materials/Templates/_Water.mtt:428-429
    // TexMod("scale", "const", 0.0004, 0, 0, "const", 0.0002, 0, 0)
    // TexMod("translate", "lin", 0, 0.0001, 0, "lin", 0, 0.01, 0)
    const float scrollU = timeSec * 0.0001f;
    const float scrollV = timeSec * 0.01f;
    constexpr float kNoiseScaleU = 0.0004f;
    constexpr float kNoiseScaleV = 0.0002f;

    auto makeWaterVertex = [&](float x, float z) -> chrome::renderer::GpuVertex3D {
        chrome::renderer::GpuVertex3D v{};
        v.pos[0] = x;
        v.pos[1] = state_.waterLevel;
        v.pos[2] = z;
        v.normal[0] = 0.0f;
        v.normal[1] = 1.0f;
        v.normal[2] = 0.0f;
        v.uv0[0] = x * kNoiseScaleU + scrollU;
        v.uv0[1] = z * kNoiseScaleV + scrollV;
        v.uv1[0] = x * state_.terrainSizeUvScale;
        v.uv1[1] = z * state_.terrainSizeUvScale;
        v.uv_lmap[0] = 0.5f;
        v.uv_lmap[1] = 0.5f;
        return v;
    };

    auto appendQuad = [&](float x0, float x1, float z0, float z1) {
        if (x1 <= x0 || z1 <= z0) return;
        const uint32_t base = static_cast<uint32_t>(outVerts.size());
        outVerts.push_back(makeWaterVertex(x0, z0));
        outVerts.push_back(makeWaterVertex(x1, z0));
        outVerts.push_back(makeWaterVertex(x0, z1));
        outVerts.push_back(makeWaterVertex(x1, z1));
        outIndices.push_back(base + 0u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 1u);
        outIndices.push_back(base + 1u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 3u);
    };

    if (maxX > minX && maxZ > minZ) {
        constexpr int kGridN = 16;
        const float dx = (maxX - minX) / static_cast<float>(kGridN);
        const float dz = (maxZ - minZ) / static_cast<float>(kGridN);
        outVerts.reserve(static_cast<size_t>((kGridN + 1) * (kGridN + 1) + 32));
        for (int gz = 0; gz <= kGridN; ++gz) {
            const float z = minZ + dz * static_cast<float>(gz);
            for (int gx = 0; gx <= kGridN; ++gx) {
                const float x = minX + dx * static_cast<float>(gx);
                outVerts.push_back(makeWaterVertex(x, z));
            }
        }
        outIndices.reserve(static_cast<size_t>(kGridN * kGridN * 6 + 48));
        for (int gz = 0; gz < kGridN; ++gz) {
            for (int gx = 0; gx < kGridN; ++gx) {
                const uint32_t i00 = static_cast<uint32_t>(gz * (kGridN + 1) + gx);
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + static_cast<uint32_t>(kGridN + 1);
                const uint32_t i11 = i01 + 1u;
                outIndices.push_back(i00);
                outIndices.push_back(i01);
                outIndices.push_back(i10);
                outIndices.push_back(i10);
                outIndices.push_back(i01);
                outIndices.push_back(i11);
            }
        }
    }

    // 8 surrounding outer ocean quads extending from [minX..maxX] x [minZ..maxZ] out to +-outerExtent
    // SRC: ChromeEngine2.dll:0x10038A53-0x10038B85, 0x102A0A04 (1000000.0f), ChromeEngine2.c:38000-38025 (FUN_10037d20)
    if (outerExtent > 0.0f) {
        const float loX = std::min(-outerExtent, minX);
        const float hiX = std::max(outerExtent, maxX);
        const float loZ = std::min(-outerExtent, minZ);
        const float hiZ = std::max(outerExtent, maxZ);
        appendQuad(maxX, hiX, loZ, minZ); // SE corner (+0x50)
        appendQuad(loX, minX, loZ, minZ); // SW corner (+0x64)
        appendQuad(maxX, hiX, minZ, maxZ); // East strip (+0x78)
        appendQuad(loX, minX, minZ, maxZ); // West strip (+0x8C)
        appendQuad(maxX, hiX, maxZ, hiZ); // NE corner (+0xA0)
        appendQuad(loX, minX, maxZ, hiZ); // NW corner (+0xB4)
        appendQuad(minX, maxX, loZ, minZ); // South strip (+0xC8)
        appendQuad(minX, maxX, maxZ, hiZ); // North strip (+0xDC)
        if (maxX == minX || maxZ == minZ) {
            appendQuad(loX, hiX, loZ, hiZ);
        }
    }
}

} // namespace chrome::env
