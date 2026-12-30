#include "script/video_settings.h"

#include "core/diagnostics.h"
#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string_view>

namespace chrome::script {

namespace {

std::string ToLowerAscii(std::string_view text) {
    std::string result(text.size(), '\0');
    std::transform(text.begin(), text.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return result;
}

bool ParseShadowMode(std::string_view value, ShadowMode& outMode) {
    const std::string lower = ToLowerAscii(value);
    if (lower == "none") {
        outMode = ShadowMode::None;
        return true;
    }
    if (lower == "blobs") {
        outMode = ShadowMode::Blobs;
        return true;
    }
    if (lower == "shadowmaps") {
        outMode = ShadowMode::ShadowMaps;
        return true;
    }
    return false;
}

bool ParseTextureQuality(std::string_view value, TextureQuality& outQuality) {
    const std::string lower = ToLowerAscii(value);
    if (lower == "verylow") {
        outQuality = TextureQuality::VeryLow;
        return true;
    }
    if (lower == "low") {
        outQuality = TextureQuality::Low;
        return true;
    }
    if (lower == "normal") {
        outQuality = TextureQuality::Normal;
        return true;
    }
    if (lower == "high") {
        outQuality = TextureQuality::High;
        return true;
    }
    return false;
}

bool ParseFilteringMode(std::string_view value, FilteringMode& outMode) {
    const std::string lower = ToLowerAscii(value);
    if (lower == "nofiltering") {
        outMode = FilteringMode::NoFiltering;
        return true;
    }
    if (lower == "bilinearnomipmaps") {
        outMode = FilteringMode::BilinearNoMipmaps;
        return true;
    }
    if (lower == "bilinear") {
        outMode = FilteringMode::Bilinear;
        return true;
    }
    if (lower == "trilinear") {
        outMode = FilteringMode::Trilinear;
        return true;
    }
    if (lower == "anisotropic") {
        outMode = FilteringMode::Anisotropic;
        return true;
    }
    if (lower == "anisotropictrilinear") {
        outMode = FilteringMode::AnisotropicTrilinear;
        return true;
    }
    return false;
}

} // namespace

bool LoadVideoSettings(const std::filesystem::path& path,
                       RuntimeVideoSettings& outSettings,
                       std::string& outError) {
    outSettings = RuntimeVideoSettings{};

    RuntimeScriptParser parser;
    std::vector<RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("Resolution") && node.params.size() == 2) {
            outSettings.width = node.params[0].AsInt();
            outSettings.height = node.params[1].AsInt();
        } else if (node.NameEquals("BPP") && node.params.size() == 1) {
            outSettings.bpp = node.params[0].AsInt();
        } else if (node.NameEquals("TexBPP") && node.params.size() == 1) {
            outSettings.texBpp = node.params[0].AsInt();
        } else if (node.NameEquals("TextureQuality") && node.params.size() == 1) {
            TextureQuality parsed{};
            if (!ParseTextureQuality(node.params[0].AsString(), parsed)) {
                outError = "Unknown TextureQuality value: " + node.params[0].AsString();
                return false;
            }
            outSettings.textureQuality = parsed;
        } else if (node.NameEquals("Filtering") && node.params.size() == 1) {
            FilteringMode parsed{};
            if (!ParseFilteringMode(node.params[0].AsString(), parsed)) {
                outError = "Unknown Filtering value: " + node.params[0].AsString();
                return false;
            }
            outSettings.filtering = parsed;
        } else if (node.NameEquals("Gamma") && node.params.size() == 1) {
            outSettings.gamma = node.params[0].AsInt();
        } else if (node.NameEquals("MaxRefresh") && node.params.size() == 1) {
            outSettings.maxRefresh = node.params[0].AsInt();
        } else if (node.NameEquals("Shadows") && node.params.size() == 1) {
            ShadowMode parsed{};
            if (!ParseShadowMode(node.params[0].AsString(), parsed)) {
                outError = "Unknown Shadows value: " + node.params[0].AsString();
                return false;
            }
            outSettings.shadows = parsed;
        } else if (node.NameEquals("Lightmaps") && node.params.empty()) {
            outSettings.lightmaps = true;
        } else if (node.NameEquals("Fullscreen") && node.params.empty()) {
            outSettings.fullscreen = true;
        } else if (node.NameEquals("MaterialQuality") && node.params.size() == 1) {
            outSettings.materialQuality = node.params[0].AsInt();
        } else if (node.NameEquals("FXQuality") && node.params.size() == 1) {
            outSettings.fxQuality = node.params[0].AsInt();
        }
    }

    return true;
}

namespace {
float g_appliedGammaExponent = 1.0f;
} // namespace

float ComputeChromeGammaExponent(int32_t gammaLevel) {
    // SRC: ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp: param_1 clamped to [0..10])
    const int32_t g = std::clamp(gammaLevel, 0, 10);
    if (g == 5) {
        return 1.0f;
    }
    if (g < 5) {
        return 1.0f + static_cast<float>(5 - g) * 0.25f;
    }
    return 1.0f / (1.0f + static_cast<float>((g - 5) + 1) * 0.25f);
}

void ApplyGammaRamp(const RuntimeVideoSettings& settings) {
    // SRC: ChromeEngine2.c:244737-244804 (FUN_101d6a10 SetGammaRamp -> applied in Vulkan composite pass)
    g_appliedGammaExponent = ComputeChromeGammaExponent(settings.gamma);
}

float GetAppliedGammaExponent() {
    return g_appliedGammaExponent;
}

bool SaveVideoSettings(const std::filesystem::path& path,
                       const RuntimeVideoSettings& settings,
                       std::string& outError) {
    const auto shadowToStr = [](ShadowMode m) -> const char* {
        switch (m) {
            case ShadowMode::Blobs: return "Blobs";
            case ShadowMode::ShadowMaps: return "ShadowMaps";
            case ShadowMode::None:
            default: return "None";
        }
    };
    const auto texQualToStr = [](TextureQuality q) -> const char* {
        switch (q) {
            case TextureQuality::VeryLow: return "VeryLow";
            case TextureQuality::Low: return "Low";
            case TextureQuality::High: return "High";
            case TextureQuality::Normal:
            default: return "Normal";
        }
    };
    const auto filterToStr = [](FilteringMode f) -> const char* {
        switch (f) {
            case FilteringMode::NoFiltering: return "NoFiltering";
            case FilteringMode::BilinearNoMipmaps: return "BilinearNoMipmaps";
            case FilteringMode::Bilinear: return "Bilinear";
            case FilteringMode::Anisotropic: return "Anisotropic";
            case FilteringMode::AnisotropicTrilinear: return "AnisotropicTrilinear";
            case FilteringMode::Trilinear:
            default: return "Trilinear";
        }
    };

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        outError = "Cannot open VideoSettings file for writing: " + path.string();
        return false;
    }

    out << "!Resolution(i,i)\n"
        << "!BPP(i)\n"
        << "!TexBPP(i)\n"
        << "!TextureQuality(s)\n"
        << "!Filtering(s)\n"
        << "!Gamma(i)\n"
        << "!MaxRefresh(i)\n"
        << "!Shadows(s)\n"
        << "!Lightmaps()\n"
        << "!Fullscreen()\n"
        << "!MaterialQuality(i)\n"
        << "!FXQuality(i)\n\n";

    out << "Resolution(" << std::max(320, settings.width) << "," << std::max(240, settings.height) << ")\n";
    out << "BPP(" << (settings.bpp > 0 ? settings.bpp : 32) << ")\n";
    out << "TexBPP(" << (settings.texBpp == 16 ? 16 : 32) << ")\n";
    out << "TextureQuality(\"" << texQualToStr(settings.textureQuality) << "\")\n";
    out << "Filtering(\"" << filterToStr(settings.filtering) << "\")\n";
    if (settings.fullscreen) {
        out << "Fullscreen()\n";
    }
    if (settings.lightmaps) {
        out << "Lightmaps()\n";
    }
    out << "Shadows(\"" << shadowToStr(settings.shadows) << "\")\n";
    out << "Gamma(" << std::clamp(settings.gamma, 0, 10) << ")\n";
    out << "MaxRefresh(" << (settings.maxRefresh > 0 ? settings.maxRefresh : 85) << ")\n";
    out << "MaterialQuality(" << std::clamp(settings.materialQuality, 1, 5) << ")\n";
    out << "FXQuality(" << std::clamp(settings.fxQuality, 0, 3) << ")\n";

    if (!out.good()) {
        outError = "Failed while writing VideoSettings file: " + path.string();
        return false;
    }
    return true;
}

} // namespace chrome::script
