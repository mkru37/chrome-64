#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace chrome::script {

// x64 counterpart of CAudioSettings (Data/AudioSettings.scr) — RE-018
struct RuntimeAudioSettings {
    std::string api = "DS3D"; // "NoSound" | "DS3D"
    int32_t mix_frequency = 44100; // 11025 | 22050 | 44100
    int32_t channels = 16;         // 8 | 16
    bool force_software = false;
    bool use_eax = true;
    bool extra_sounds_01 = false;
    int32_t fx_volume = 10;   // 0..10
    int32_t wave_volume = 10; // 0..10
    int32_t cd_volume = 7;    // 0..10 (music)
};

// x64 counterpart of ControlLoadSave (Data/UserControls.scr) — RE-018
struct RuntimeControlBinding {
    std::string action_name; // e.g. "FORWARD", "FIRE"
    int32_t primary_key = 0;   // DIK (EKey) or EMouse (0xF000 + btn)
    int32_t secondary_key = 0;
};

struct RuntimeControlSettings {
    std::vector<RuntimeControlBinding> bindings;
    std::array<std::array<int32_t, 8>, 4> implant_bindings{}; // F1..F4
    bool invert_mouse = false;
    int32_t mouse_sensitivity = 2; // 0..10 (saved as MouseSensitvity!)

    const RuntimeControlBinding* FindBinding(std::string_view actionName) const;
    RuntimeControlBinding* FindBinding(std::string_view actionName);
    int32_t GetPrimaryKey(std::string_view actionName, int32_t fallbackKey = 0) const;
};

bool LoadAudioSettings(const std::filesystem::path& path,
                       RuntimeAudioSettings& outSettings,
                       std::string& outError);

bool SaveAudioSettings(const std::filesystem::path& path,
                       const RuntimeAudioSettings& settings,
                       std::string& outError);

void ResetDefaultAudioSettings(RuntimeAudioSettings& outSettings);

bool LoadControlSettings(const std::filesystem::path& path,
                         RuntimeControlSettings& outSettings,
                         std::string& outError);

bool SaveControlSettings(const std::filesystem::path& path,
                         const RuntimeControlSettings& settings,
                         std::string& outError);

void ResetDefaultControlSettings(RuntimeControlSettings& outSettings);

} // namespace chrome::script
