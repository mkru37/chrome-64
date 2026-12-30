#include "ui/localized_strings.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace chrome::ui {

std::string RuntimeLocalizedStrings::NormalizeKey(std::string_view key) {
    std::string out;
    out.reserve(key.size());
    for (unsigned char c : key) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string RuntimeLocalizedStrings::NormalizePathKey(const std::filesystem::path& path) {
    std::string s = path.lexically_normal().generic_string();
    return NormalizeKey(s);
}

bool RuntimeLocalizedStrings::LoadFromFile(const std::filesystem::path& path, std::string& outError) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open localized strings file: " + path.string();
        return false;
    }

    std::ostringstream fileBuf;
    fileBuf << file.rdbuf();
    std::string rawContent = fileBuf.str();
    if (rawContent.size() >= 3 &&
        static_cast<unsigned char>(rawContent[0]) == 0xEF &&
        static_cast<unsigned char>(rawContent[1]) == 0xBB &&
        static_cast<unsigned char>(rawContent[2]) == 0xBF) {
        rawContent.erase(0, 3);
    }

    std::string fullContent;
    // LocalizedStrings*.scr files invoke String(key, value) without a local !String(s,s) header
    fullContent.reserve(rawContent.size() + 16);
    fullContent.append("!String(s, s)\n");
    fullContent.append(rawContent);

    script::RuntimeScriptParser parser;
    std::vector<script::RuntimeScriptNode> nodes;
    if (!parser.ParseString(fullContent, path, nodes, outError)) {
        return false;
    }

    const std::string pathKey = NormalizePathKey(path);
    auto& keysForFile = fileKeys_[pathKey];

    for (const auto& node : nodes) {
        if (node.NameEquals("string") && node.params.size() >= 2) {
            const std::string& rawKey = node.params[0].AsString();
            const std::string& value = node.params[1].AsString();
            const std::string normKey = NormalizeKey(rawKey);
            entries_[normKey] = value;
            keysForFile.push_back(normKey);
        }
    }

    return true;
}

bool RuntimeLocalizedStrings::UnloadFromFile(const std::filesystem::path& path) {
    const std::string pathKey = NormalizePathKey(path);
    auto it = fileKeys_.find(pathKey);
    if (it == fileKeys_.end()) {
        return false;
    }
    for (const auto& normKey : it->second) {
        entries_.erase(normKey);
    }
    fileKeys_.erase(it);
    return true;
}

void RuntimeLocalizedStrings::Clear() {
    entries_.clear();
    fileKeys_.clear();
}

bool RuntimeLocalizedStrings::Contains(std::string_view key) const {
    return entries_.find(NormalizeKey(key)) != entries_.end();
}

std::string RuntimeLocalizedStrings::Get(std::string_view key) const {
    const auto it = entries_.find(NormalizeKey(key));
    if (it != entries_.end()) {
        return it->second;
    }
    return std::string(key);
}

std::string RuntimeLocalizedStrings::ExpandTokens(std::string_view text) const {
    std::string result;
    result.reserve(text.size());

    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '&') {
            // Handle &&KEY&& (used e.g. for &&GameVersionShort&& in ChromeMenuBackground.scr)
            if (i + 1 < text.size() && text[i + 1] == '&') {
                const size_t closeDouble = text.find("&&", i + 2);
                if (closeDouble != std::string_view::npos && closeDouble > i + 2) {
                    const std::string_view token = text.substr(i + 2, closeDouble - (i + 2));
                    if (Contains(token)) {
                        result += Get(token);
                    } else {
                        result.append(token.data(), token.size());
                    }
                    i = closeDouble + 2;
                    continue;
                }
            }

            const size_t closePos = text.find('&', i + 1);
            if (closePos != std::string_view::npos && closePos > i + 1) {
                const std::string_view token = text.substr(i + 1, closePos - (i + 1));
                result += Get(token);
                i = closePos + 1;
                continue;
            }
        }
        result.push_back(text[i]);
        ++i;
    }

    return result;
}

} // namespace chrome::ui
