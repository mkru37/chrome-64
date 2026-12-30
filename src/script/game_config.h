#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace chrome::script {

struct RuntimeGameIniConfig {
    std::string javaGameClassName = "TestGame";
    std::string javaClasses;       // TODO(RE): Verify 0x004090a0 (default string when omitted)
    std::string javaClassesPacked; // TODO(RE): Verify 0x00409098 (default string when omitted)
    std::vector<std::string> javaClassSourcePaths;
};

struct RuntimeRendererInitConfig {
    std::vector<std::string> texturePaths;
    std::vector<std::string> materialPaths;
    std::string defaultMaterial;
    std::string defaultModel;
    std::string bboxModel;
    std::string bsphereModel;
    bool monitorTextures = false;
};

bool LoadGameIni(const std::filesystem::path& path,
                 RuntimeGameIniConfig& outConfig,
                 std::string& outError);

bool LoadRendererInit(const std::filesystem::path& path,
                      RuntimeRendererInitConfig& outConfig,
                      std::string& outError);

} // namespace chrome::script
