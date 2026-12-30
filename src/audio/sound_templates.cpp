#include "audio/sound_templates.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace chrome::audio {

float RuntimeVehicleSoundParams::ComputeEngineFreq(float forwardSpeed,
                                                   float maxForwardSpeed,
                                                   float maxReverseSpeed) const {
    const float absSpeed = std::fabs(forwardSpeed);
    if (forwardSpeed >= 0.0f) {
        const float denom = std::max(1.0f, std::fabs(maxForwardSpeed));
        const float ratio = std::clamp(absSpeed / denom, 0.0f, 1.0f);
        return min_freq + (max_freq - min_freq) * ratio;
    } else {
        const float denom = std::max(1.0f, std::fabs(maxReverseSpeed));
        const float ratio = std::clamp(absSpeed / denom, 0.0f, 1.0f);
        return min_freq + (max_freq_back - min_freq) * ratio;
    }
}

std::string RuntimeSoundTemplateTable::NormalizeName(std::string_view rawName) {
    size_t start = 0;
    size_t end = rawName.size();
    while (start < end && std::isspace(static_cast<unsigned char>(rawName[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(rawName[end - 1]))) --end;

    std::string out;
    out.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        char c = rawName[i];
        if (c == '\\') c = '/';
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    // Strip leading ./ or / (matches FUN_101c2470)
    while (!out.empty()) {
        if (out.size() >= 2 && out[0] == '.' && out[1] == '/') {
            out.erase(0, 2);
        } else if (out[0] == '/') {
            out.erase(0, 1);
        } else {
            break;
        }
    }

    // Strip 3-character extension (e.g. .wav, .ogg) after the last '/'
    const size_t dotPos = out.find_last_of('.');
    const size_t slashPos = out.find_last_of('/');
    if (dotPos != std::string::npos && (slashPos == std::string::npos || dotPos > slashPos)) {
        const size_t extLen = out.size() - dotPos - 1;
        if (extLen == 3) {
            out.erase(dotPos);
        }
    }

    return out;
}

bool RuntimeSoundTemplateTable::LoadFromFile(const std::filesystem::path& iniPath, std::string& outError) {
    std::ifstream file(iniPath, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open sound templates file: " + iniPath.string();
        return false;
    }

    std::ostringstream ss;
    ss << file.rdbuf();

    script::RuntimeScriptParser parser;
    std::vector<script::RuntimeScriptNode> nodes;
    if (!parser.ParseString(ss.str(), iniPath, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("wave") && node.params.size() >= 3) {
            const std::string norm = NormalizeName(node.params[0].AsString());
            if (norm.empty()) {
                continue;
            }
            const float fMin = std::max(0.0f, node.params[1].AsFloat());
            const float fMax = std::max(fMin + 1.0f, node.params[2].AsFloat());
            RuntimeSoundTemplate tpl{};
            tpl.normalized_name = norm;
            tpl.min_distance = fMin;
            tpl.max_distance = fMax;
            templates_[norm] = std::move(tpl);
        }
    }

    outError.clear();
    return true;
}

void RuntimeSoundTemplateTable::Clear() {
    templates_.clear();
}

void RuntimeSoundTemplateTable::SetDefaultRanges(float minDist, float maxDist) {
    defaultMinDistance_ = std::max(0.0f, minDist);
    defaultMaxDistance_ = std::max(defaultMinDistance_ + 1.0f, maxDist);
}

bool RuntimeSoundTemplateTable::Lookup(std::string_view rawName,
                                       float& outMinDist,
                                       float& outMaxDist) const {
    const std::string norm = NormalizeName(rawName);
    if (norm.empty()) {
        return false;
    }
    const auto it = templates_.find(norm);
    if (it != templates_.end()) {
        outMinDist = it->second.min_distance;
        outMaxDist = it->second.max_distance;
        return true;
    }
    return false;
}

void RuntimeSoundTemplateTable::ResolveRanges(std::string_view rawName,
                                              float explicitMinDist,
                                              float explicitMaxDist,
                                              float& outMinDist,
                                              float& outMaxDist) const {
    if (explicitMinDist >= 0.0f && explicitMaxDist > explicitMinDist) {
        outMinDist = explicitMinDist;
        outMaxDist = explicitMaxDist;
        return;
    }
    if (Lookup(rawName, outMinDist, outMaxDist)) {
        return;
    }
    outMinDist = defaultMinDistance_;
    outMaxDist = defaultMaxDistance_;
}

bool LoadVehicleSoundParams(const std::filesystem::path& scrPath,
                            RuntimeVehicleSoundParams& outParams,
                            std::string& outError) {
    outParams = RuntimeVehicleSoundParams{};

    std::ifstream file(scrPath, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open vehicle sound script: " + scrPath.string();
        return false;
    }

    std::ostringstream ss;
    ss << file.rdbuf();

    script::RuntimeScriptParser parser;
    std::vector<script::RuntimeScriptNode> nodes;
    if (!parser.ParseString(ss.str(), scrPath, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.params.empty()) continue;
        if (node.NameEquals("minfreq")) {
            outParams.min_freq = std::clamp(node.params[0].AsFloat(), 0.25f, 4.0f);
        } else if (node.NameEquals("maxfreq")) {
            outParams.max_freq = std::clamp(node.params[0].AsFloat(), 0.25f, 4.0f);
        } else if (node.NameEquals("maxfreqback")) {
            outParams.max_freq_back = std::clamp(node.params[0].AsFloat(), 0.25f, 4.0f);
        }
    }

    outError.clear();
    return true;
}

} // namespace chrome::audio
