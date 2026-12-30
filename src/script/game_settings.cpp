#include "script/game_settings.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace chrome::script {

namespace {

std::string ToUpperAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    std::transform(s.begin(), s.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return out;
}

} // namespace

const RuntimeControlBinding* RuntimeControlSettings::FindBinding(std::string_view actionName) const {
    const std::string target = ToUpperAscii(actionName);
    for (const auto& b : bindings) {
        if (ToUpperAscii(b.action_name) == target) {
            return &b;
        }
    }
    return nullptr;
}

RuntimeControlBinding* RuntimeControlSettings::FindBinding(std::string_view actionName) {
    const std::string target = ToUpperAscii(actionName);
    for (auto& b : bindings) {
        if (ToUpperAscii(b.action_name) == target) {
            return &b;
        }
    }
    return nullptr;
}

int32_t RuntimeControlSettings::GetPrimaryKey(std::string_view actionName, int32_t fallbackKey) const {
    if (const auto* b = FindBinding(actionName)) {
        if (b->primary_key != 0) {
            return b->primary_key;
        }
        if (b->secondary_key != 0) {
            return b->secondary_key;
        }
    }
    return fallbackKey;
}

void ResetDefaultAudioSettings(RuntimeAudioSettings& outSettings) {
    outSettings = RuntimeAudioSettings{};
    outSettings.api = "DS3D";
    outSettings.mix_frequency = 44100;
    outSettings.channels = 16;
    outSettings.force_software = false;
    outSettings.use_eax = false; // Default button in ChromeAudioMenu disables EAX
    outSettings.extra_sounds_01 = false;
    outSettings.fx_volume = 10;
    outSettings.wave_volume = 10;
    outSettings.cd_volume = 7;
}

bool LoadAudioSettings(const std::filesystem::path& path,
                       RuntimeAudioSettings& outSettings,
                       std::string& outError) {
    outSettings = RuntimeAudioSettings{};
    outSettings.use_eax = false;
    outSettings.force_software = false;
    outSettings.extra_sounds_01 = false;

    RuntimeScriptParser parser;
    std::vector<RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("API") && node.params.size() == 1) {
            outSettings.api = node.params[0].AsString();
        } else if (node.NameEquals("MixFrequency") && node.params.size() == 1) {
            outSettings.mix_frequency = node.params[0].AsInt();
        } else if (node.NameEquals("Channels") && node.params.size() == 1) {
            outSettings.channels = node.params[0].AsInt();
        } else if (node.NameEquals("ForceSoftware") && node.params.empty()) {
            outSettings.force_software = true;
        } else if (node.NameEquals("UseEAX") && node.params.empty()) {
            outSettings.use_eax = true;
        } else if (node.NameEquals("ExtraSounds01") && node.params.empty()) {
            outSettings.extra_sounds_01 = true;
        } else if (node.NameEquals("CDVolume") && node.params.size() == 1) {
            outSettings.cd_volume = std::clamp(node.params[0].AsInt(), 0, 10);
        } else if (node.NameEquals("FXVolume") && node.params.size() == 1) {
            outSettings.fx_volume = std::clamp(node.params[0].AsInt(), 0, 10);
        } else if (node.NameEquals("WaveVolume") && node.params.size() == 1) {
            outSettings.wave_volume = std::clamp(node.params[0].AsInt(), 0, 10);
        }
    }

    return true;
}

bool SaveAudioSettings(const std::filesystem::path& path,
                       const RuntimeAudioSettings& settings,
                       std::string& outError) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        outError = "Cannot open AudioSettings file for writing: " + path.string();
        return false;
    }

    out << "!API(s)\n"
        << "!MixFrequency(i)\n"
        << "!Channels(i)\n"
        << "!ForceSoftware()\n"
        << "!UseEAX()\n"
        << "!ExtraSounds01()\n"
        << "!CDVolume(i)\n"
        << "!FXVolume(i)\n"
        << "!WaveVolume(i)\n";

    out << "API(\"" << (settings.api.empty() ? "DS3D" : settings.api) << "\")\n";
    out << "MixFrequency(" << (settings.mix_frequency > 0 ? settings.mix_frequency : 44100) << ")\n";
    out << "Channels(" << (settings.channels > 0 ? settings.channels : 16) << ")\n";
    if (settings.force_software) {
        out << "ForceSoftware()\n";
    }
    if (settings.use_eax) {
        out << "UseEAX()\n";
    }
    if (settings.extra_sounds_01) {
        out << "ExtraSounds01()\n";
    }
    out << "FXVolume(" << std::clamp(settings.fx_volume, 0, 10) << ")\n";
    out << "WaveVolume(" << std::clamp(settings.wave_volume, 0, 10) << ")\n";
    out << "CDVolume(" << std::clamp(settings.cd_volume, 0, 10) << ")\n";

    if (!out.good()) {
        outError = "Failed while writing AudioSettings file: " + path.string();
        return false;
    }
    return true;
}

void ResetDefaultControlSettings(RuntimeControlSettings& outSettings) {
    outSettings = RuntimeControlSettings{};
    outSettings.bindings = {
        {"FORWARD", 17, 0},              // W
        {"BACKWARD", 31, 0},             // S
        {"STRAFE LEFT", 30, 0},          // A
        {"STRAFE RIGHT", 32, 0},         // D
        {"LEAN LEFT", 0, 0},
        {"LEAN RIGHT", 0, 0},
        {"JUMP", 57, 0},                 // SPACE
        {"CROUCH", 42, 0},               // LEFT SHIFT
        {"CROUCH TOGGLE", 0, 0},
        {"PRONE", 29, 0},                // LEFT CTRL
        {"PRONE TOGGLE", 0, 0},
        {"WALK/RUN", 58, 0},             // CAPS LOCK
        {"WALK TOGGLE", 0, 0},
        {"FIRE", 61440, 0},              // MOUSE BUTTON 1
        {"AIM/SPECIAL WEAPON", 61441, 0},// MOUSE BUTTON 2
        {"AIM TOGGLE", 0, 0},
        {"RELOAD", 19, 0},               // R
        {"USE ITEM", 18, 0},             // E
        {"ACTION", 33, 0},               // F
        {"ZOOM IN", 13, 0},              // =
        {"ZOOM OUT", 12, 0},             // -
        {"INVENTORY MODE", 23, 0},       // I
        {"MAP MODE", 50, 0},             // M
        {"IMPLANTS MODE", 36, 0},        // J
        {"LOGS MODE", 38, 0},            // L
        {"SELECT MELEE WEAPON", 2, 0},   // 1
        {"SELECT PISTOL", 3, 0},         // 2
        {"SLECT RIFLE", 4, 0},           // 3 (original typo preserved)
        {"SELECT HEAVY GUN", 5, 0},      // 4
        {"SELECT GRENADE", 6, 0},        // 5
        {"HOLSTER WEAPON", 11, 0},       // 0
        {"NEXT WEAPON", 27, 0},          // ]
        {"PREVIOUS WEAPON", 26, 0},      // [
        {"THROW WEAPON", 14, 0},         // BACKSPACE
        {"NEXT ITEM", 52, 0},            // .
        {"PREVIOUS ITEM", 51, 0},        // ,
        {"QUICKSAVE", 63, 0},            // F5
        {"QUICKLOAD", 66, 0},            // F8
    };
    outSettings.implant_bindings = {};
    outSettings.invert_mouse = false;
    outSettings.mouse_sensitivity = 2;
}

bool LoadControlSettings(const std::filesystem::path& path,
                         RuntimeControlSettings& outSettings,
                         std::string& outError) {
    outSettings = RuntimeControlSettings{};

    RuntimeScriptParser parser;
    std::vector<RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("ActionKey") && node.params.size() >= 3) {
            RuntimeControlBinding b{};
            b.action_name = node.params[0].AsString();
            b.primary_key = node.params[1].AsInt();
            b.secondary_key = node.params[2].AsInt();
            outSettings.bindings.push_back(std::move(b));
        } else if (node.NameEquals("ImplantsBindingF1") && node.params.size() >= 8) {
            for (size_t i = 0; i < 8; ++i) outSettings.implant_bindings[0][i] = node.params[i].AsInt();
        } else if (node.NameEquals("ImplantsBindingF2") && node.params.size() >= 8) {
            for (size_t i = 0; i < 8; ++i) outSettings.implant_bindings[1][i] = node.params[i].AsInt();
        } else if (node.NameEquals("ImplantsBindingF3") && node.params.size() >= 8) {
            for (size_t i = 0; i < 8; ++i) outSettings.implant_bindings[2][i] = node.params[i].AsInt();
        } else if (node.NameEquals("ImplantsBindingF4") && node.params.size() >= 8) {
            for (size_t i = 0; i < 8; ++i) outSettings.implant_bindings[3][i] = node.params[i].AsInt();
        } else if (node.NameEquals("InvertMouse") && node.params.size() == 1) {
            outSettings.invert_mouse = (node.params[0].AsInt() != 0);
        } else if ((node.NameEquals("MouseSensitvity") || node.NameEquals("MouseSensitivity")) &&
                   node.params.size() == 1) {
            outSettings.mouse_sensitivity = std::clamp(node.params[0].AsInt(), 0, 10);
        }
    }

    if (outSettings.bindings.empty()) {
        ResetDefaultControlSettings(outSettings);
    }

    return true;
}

bool SaveControlSettings(const std::filesystem::path& path,
                         const RuntimeControlSettings& settings,
                         std::string& outError) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        outError = "Cannot open UserControls file for writing: " + path.string();
        return false;
    }

    // Preserve original Chrome command spelling "MouseSensitvity"
    out << "!ActionKey(s,i,i)\n"
        << "!ImplantsBindingF1(i,i,i,i,i,i,i,i)\n"
        << "!ImplantsBindingF2(i,i,i,i,i,i,i,i)\n"
        << "!ImplantsBindingF3(i,i,i,i,i,i,i,i)\n"
        << "!ImplantsBindingF4(i,i,i,i,i,i,i,i)\n"
        << "!InvertMouse(i)\n"
        << "!MouseSensitvity(i)\n";

    for (const auto& b : settings.bindings) {
        out << "ActionKey(\"" << b.action_name << "\","
            << b.primary_key << "," << b.secondary_key << ")\n";
    }

    for (size_t row = 0; row < 4; ++row) {
        out << "ImplantsBindingF" << (row + 1) << "(";
        for (size_t col = 0; col < 8; ++col) {
            if (col > 0) out << ", ";
            out << settings.implant_bindings[row][col];
        }
        out << ")\n";
    }

    out << "InvertMouse(" << (settings.invert_mouse ? 1 : 0) << ")\n";
    out << "MouseSensitvity(" << std::clamp(settings.mouse_sensitivity, 0, 10) << ")\n";

    if (!out.good()) {
        outError = "Failed while writing UserControls file: " + path.string();
        return false;
    }
    return true;
}

} // namespace chrome::script
