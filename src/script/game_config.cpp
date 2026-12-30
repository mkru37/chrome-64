#include "script/game_config.h"
#include "script/script_parser.h"

namespace chrome::script {

bool LoadGameIni(const std::filesystem::path& path,
                 RuntimeGameIniConfig& outConfig,
                 std::string& outError) {
    outConfig = RuntimeGameIniConfig{};

    RuntimeScriptParser parser;
    std::vector<RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("JavaGameClassName") && node.params.size() == 1) {
            outConfig.javaGameClassName = node.params[0].AsString();
        } else if (node.NameEquals("JavaClasses") && node.params.size() == 1) {
            outConfig.javaClasses = node.params[0].AsString();
        } else if (node.NameEquals("JavaClassesPacked") && node.params.size() == 1) {
            outConfig.javaClassesPacked = node.params[0].AsString();
        } else if (node.NameEquals("JavaClassSourcePath") && node.params.size() == 1) {
            outConfig.javaClassSourcePaths.push_back(node.params[0].AsString());
        }
    }

    return true;
}

bool LoadRendererInit(const std::filesystem::path& path,
                      RuntimeRendererInitConfig& outConfig,
                      std::string& outError) {
    outConfig = RuntimeRendererInitConfig{};

    RuntimeScriptParser parser;
    std::vector<RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("TexturePath") && node.params.size() == 1) {
            outConfig.texturePaths.push_back(node.params[0].AsString());
        } else if (node.NameEquals("MaterialPath") && node.params.size() == 1) {
            outConfig.materialPaths.push_back(node.params[0].AsString());
        } else if (node.NameEquals("DefaultMaterial") && node.params.size() == 1) {
            outConfig.defaultMaterial = node.params[0].AsString();
        } else if (node.NameEquals("DefaultModel") && node.params.size() == 1) {
            outConfig.defaultModel = node.params[0].AsString();
        } else if (node.NameEquals("BBoxModel") && node.params.size() == 1) {
            outConfig.bboxModel = node.params[0].AsString();
        } else if (node.NameEquals("BSphereModel") && node.params.size() == 1) {
            outConfig.bsphereModel = node.params[0].AsString();
        } else if (node.NameEquals("MonitorTextures")) {
            outConfig.monitorTextures = true;
        }
    }

    return true;
}

} // namespace chrome::script
