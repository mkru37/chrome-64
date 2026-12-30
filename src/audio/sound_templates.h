#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace chrome::audio {

// Normalized sound distance template parsed from Data/Sounds/sounds.ini (RE-020).
struct RuntimeSoundTemplate {
    std::string normalized_name; // lowercase, '/', without extension (matches FUN_101c2470)
    float min_distance = 2000.0f;
    float max_distance = 10000.0f;
};

// Vehicle engine frequency curve parsed from Data/Sounds/Vehicles/{Jeep,Speeder}.scr (RE-020).
struct RuntimeVehicleSoundParams {
    float min_freq = 0.6f;
    float max_freq = 1.3f;
    float max_freq_back = 1.2f;

    float ComputeEngineFreq(float forwardSpeed, float maxForwardSpeed, float maxReverseSpeed) const;
};

// Parses Data/Sounds/sounds.ini (!Wave(s,f,f)) and resolves (fMin, fMax) ranges for 3D sounds.
class RuntimeSoundTemplateTable {
public:
    static std::string NormalizeName(std::string_view rawName);

    bool LoadFromFile(const std::filesystem::path& iniPath, std::string& outError);
    void Clear();

    void SetDefaultRanges(float minDist, float maxDist);
    float DefaultMinDistance() const { return defaultMinDistance_; }
    float DefaultMaxDistance() const { return defaultMaxDistance_; }

    bool Lookup(std::string_view rawName, float& outMinDist, float& outMaxDist) const;
    void ResolveRanges(std::string_view rawName,
                       float explicitMinDist,
                       float explicitMaxDist,
                       float& outMinDist,
                       float& outMaxDist) const;

    size_t EntryCount() const { return templates_.size(); }

private:
    std::unordered_map<std::string, RuntimeSoundTemplate> templates_;
    float defaultMinDistance_ = 2000.0f;
    float defaultMaxDistance_ = 10000.0f;
};

// Loads Data/Sounds/Vehicles/Jeep.scr or Speeder.scr (!MinFreq, !MaxFreq, !MaxFreqBack).
bool LoadVehicleSoundParams(const std::filesystem::path& scrPath,
                            RuntimeVehicleSoundParams& outParams,
                            std::string& outError);

} // namespace chrome::audio
