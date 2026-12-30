#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace chrome::jvm {

// Loads textual class manifest (e.g., code_inf.pak), strips whitespace and trailing ".class" suffix.
bool LoadCodeInfManifest(const std::filesystem::path& path,
                         std::vector<std::string>& outClasses,
                         std::string& outError);

} // namespace chrome::jvm
