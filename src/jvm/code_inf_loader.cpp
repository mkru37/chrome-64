#include "jvm/code_inf_loader.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string_view>

namespace chrome::jvm {

namespace {

std::string_view TrimAscii(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool EndsWithCaseInsensitive(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(text[offset + i]);
        const unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool LoadCodeInfManifest(const std::filesystem::path& path,
                         std::vector<std::string>& outClasses,
                         std::string& outError) {
    outClasses.clear();

    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        outError = "Failed to open code_inf manifest: " + path.string();
        return false;
    }

    std::string line;
    while (std::getline(file, line)) {
        std::string_view trimmed = TrimAscii(line);
        if (trimmed.empty()) {
            continue;
        }
        constexpr std::string_view kClassSuffix = ".class";
        if (EndsWithCaseInsensitive(trimmed, kClassSuffix)) {
            trimmed.remove_suffix(kClassSuffix.size());
        }
        if (!trimmed.empty()) {
            outClasses.emplace_back(trimmed);
        }
    }

    if (outClasses.empty()) {
        outError = "Manifest contains no class entries: " + path.string();
        return false;
    }

    return true;
}

} // namespace chrome::jvm
