#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace chrome::level {

// Parsed entry from a character/model .skn file (!Skin(s), !Replace(s, s), !Hide(s)) — RE-015.
struct RuntimeSkinDefinition {
    std::string name;
    std::vector<std::pair<std::string, std::string>> material_replacements; // old.mat -> new.mat
    std::vector<std::string> hidden_elements;                               // base names without _0 (e.g. "Helm")

    // Returns replacement material name if matched (case-insensitive), otherwise originalMat.
    std::string ResolveMaterial(const std::string& originalMat) const;

    // Returns true if elemName (with or without _0/_1 LOD suffix) is hidden by this skin.
    bool IsElementHidden(const std::string& elemName) const;
};

bool ParseSknMemory(const std::string& text,
                    std::vector<RuntimeSkinDefinition>& outSkins,
                    std::string& outError);

bool ParseSknFile(const std::filesystem::path& path,
                  std::vector<RuntimeSkinDefinition>& outSkins,
                  std::string& outError);

const RuntimeSkinDefinition* FindSkinDefinition(const std::vector<RuntimeSkinDefinition>& skins,
                                                const std::string& skinName);

} // namespace chrome::level
