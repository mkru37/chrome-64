#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace chrome::script {

enum class ShadowMode : int32_t {
    None = 0,
    Blobs = 1,
    ShadowMaps = 2,
};

enum class TextureQuality : int32_t {
    VeryLow = 2,
    Low = 3,
    Normal = 4,
    High = 5,
};

enum class FilteringMode : int32_t {
    NoFiltering = 1,
    BilinearNoMipmaps = 2,
    Bilinear = 4,
    Trilinear = 5,
    Anisotropic = 6,
    AnisotropicTrilinear = 7,
};

// x86 counterpart: CVideoSettings (sizeof == 0x664, defaults from FUN_101d5e00)
struct RuntimeVideoSettings {
    int32_t appliedWidth = 0;
    int32_t appliedHeight = 0;
    int32_t width = 640;
    int32_t height = 480;
    int32_t appliedBpp = 0;
    int32_t bpp = 32;
    bool appliedFullscreen = false;
    bool fullscreen = false;
    bool lightmaps = false;
    int32_t texBpp = 32;
    ShadowMode shadows = ShadowMode::None;
    TextureQuality textureQuality = TextureQuality::Normal;
    FilteringMode filtering = FilteringMode::Trilinear;
    int32_t materialQuality = 3;
    int32_t fxQuality = 3;
    int32_t gamma = 5;
    int32_t maxRefresh = 85;
    bool gammaSaved = false;
    bool cursorHidden = false;
};

bool LoadVideoSettings(const std::filesystem::path& path,
                       RuntimeVideoSettings& outSettings,
                       std::string& outError);

bool SaveVideoSettings(const std::filesystem::path& path,
                       const RuntimeVideoSettings& settings,
                       std::string& outError);

// Computes the original Chrome (2003) gamma ramp exponent from VideoSettings.gamma in [0..10].
// gamma == 5 -> 1.0f (identity); < 5 -> darker (> 1.0f); > 5 -> brighter (< 1.0f).
// SRC: ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp)
float ComputeChromeGammaExponent(int32_t gammaLevel);

void ApplyGammaRamp(const RuntimeVideoSettings& settings);
float GetAppliedGammaExponent();

} // namespace chrome::script
