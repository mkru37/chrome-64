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
    if (auto p = check(dataDir / "materials" / "water" / rawPath); !p.empty()) return p;
    if (auto p = check(dataDir / "materials" / rawPath); !p.empty()) return p;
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

void RuntimeWaterSystem::BuildWaterSurfaceMesh(float minX,
                                               float maxX,
                                               float minZ,
                                               float maxZ,
                                               float timeSec,
                                               std::vector<chrome::renderer::GpuVertex3D>& outVerts,
                                               std::vector<uint32_t>& outIndices) const {
    // SRC: Original/Data/materials/Templates/_Water.mtt:1-447 (two-layer scrolling noise + border UV)
    outVerts.clear();
    outIndices.clear();
    if (!state_.loaded || !state_.enabled || maxX <= minX || maxZ <= minZ) {
        return;
    }

    constexpr int kGridN = 16;
    const float dx = (maxX - minX) / static_cast<float>(kGridN);
    const float dz = (maxZ - minZ) / static_cast<float>(kGridN);
    // SRC: Original/Data/materials/Templates/_Water.mtt:22-23
    // TexMod("scale", "const", 0.0002, 0, 0, "const", 0.0001, 0, 0)
    // TexMod("translate", "lin", 0, 0.0001, 0, "lin", 0, 0.01, 0)
    const float scrollU = timeSec * 0.0001f;
    const float scrollV = timeSec * 0.01f;
    constexpr float kNoiseScaleU = 0.0002f;
    constexpr float kNoiseScaleV = 0.0001f;

    outVerts.reserve(static_cast<size_t>((kGridN + 1) * (kGridN + 1)));
    for (int gz = 0; gz <= kGridN; ++gz) {
        const float z = minZ + dz * static_cast<float>(gz);
        for (int gx = 0; gx <= kGridN; ++gx) {
            const float x = minX + dx * static_cast<float>(gx);
            chrome::renderer::GpuVertex3D v{};
            v.pos[0] = x;
            v.pos[1] = state_.waterLevel;
            v.pos[2] = z;
            v.normal[0] = 0.0f;
            v.normal[1] = 1.0f;
            v.normal[2] = 0.0f;
            v.uv0[0] = x * kNoiseScaleU + scrollU;
            v.uv0[1] = z * kNoiseScaleV + scrollV;
            v.uv1[0] = (x - minX) * state_.terrainSizeUvScale;
            v.uv1[1] = (z - minZ) * state_.terrainSizeUvScale;
            v.uv_lmap[0] = 0.5f;
            v.uv_lmap[1] = 0.5f;
            outVerts.push_back(v);
        }
    }

    outIndices.reserve(static_cast<size_t>(kGridN * kGridN * 6));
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

} // namespace chrome::env
