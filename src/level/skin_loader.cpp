#include "level/skin_loader.h"

#include <cctype>
#include <fstream>
#include <sstream>

namespace chrome::level {

namespace {

bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string StripLodSuffix(const std::string& elemName) {
    if (elemName.size() > 2 &&
        elemName[elemName.size() - 2] == '_' &&
        elemName.back() >= '0' && elemName.back() <= '9') {
        return elemName.substr(0, elemName.size() - 2);
    }
    return elemName;
}

std::string StripLineComment(const std::string& line) {
    bool inQuote = false;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"') {
            inQuote = !inQuote;
        } else if (!inQuote && i + 1 < line.size() && line[i] == '/' && line[i + 1] == '/') {
            return line.substr(0, i);
        }
    }
    return line;
}

void ExtractQuotedStrings(const std::string& text, std::vector<std::string>& outArgs) {
    outArgs.clear();
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t q0 = text.find('"', pos);
        if (q0 == std::string::npos) break;
        const size_t q1 = text.find('"', q0 + 1);
        if (q1 == std::string::npos) break;
        outArgs.push_back(text.substr(q0 + 1, q1 - q0 - 1));
        pos = q1 + 1;
    }
}

std::string TrimLeadingIdent(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) {
        ++i;
    }
    size_t start = i;
    while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_' || s[i] == '!')) {
        ++i;
    }
    return s.substr(start, i - start);
}

} // namespace

std::string RuntimeSkinDefinition::ResolveMaterial(const std::string& originalMat) const {
    for (const auto& [fromMat, toMat] : material_replacements) {
        if (EqualsIgnoreCase(fromMat, originalMat)) {
            return toMat;
        }
    }
    return originalMat;
}

bool RuntimeSkinDefinition::IsElementHidden(const std::string& elemName) const {
    const std::string stripped = StripLodSuffix(elemName);
    for (const auto& hidden : hidden_elements) {
        if (EqualsIgnoreCase(hidden, elemName) || EqualsIgnoreCase(hidden, stripped)) {
            return true;
        }
    }
    return false;
}

bool ParseSknMemory(const std::string& text,
                    std::vector<RuntimeSkinDefinition>& outSkins,
                    std::string& outError) {
    outSkins.clear();
    outError.clear();

    std::istringstream iss(text);
    std::string rawLine;
    RuntimeSkinDefinition* currentSkin = nullptr;
    int braceDepth = 0;
    std::vector<std::string> args;

    while (std::getline(iss, rawLine)) {
        const std::string line = StripLineComment(rawLine);
        const std::string ident = TrimLeadingIdent(line);

        if (EqualsIgnoreCase(ident, "Skin")) {
            ExtractQuotedStrings(line, args);
            if (!args.empty()) {
                RuntimeSkinDefinition def{};
                def.name = args[0];
                outSkins.push_back(std::move(def));
                currentSkin = &outSkins.back();
            }
        } else if (currentSkin != nullptr) {
            if (EqualsIgnoreCase(ident, "Replace")) {
                ExtractQuotedStrings(line, args);
                if (args.size() >= 2) {
                    currentSkin->material_replacements.emplace_back(args[0], args[1]);
                }
            } else if (EqualsIgnoreCase(ident, "Hide")) {
                ExtractQuotedStrings(line, args);
                if (!args.empty()) {
                    currentSkin->hidden_elements.push_back(args[0]);
                }
            }
        }

        bool inQuote = false;
        for (char c : line) {
            if (c == '"') {
                inQuote = !inQuote;
            } else if (!inQuote) {
                if (c == '{') {
                    ++braceDepth;
                } else if (c == '}') {
                    --braceDepth;
                    if (braceDepth <= 0) {
                        braceDepth = 0;
                        currentSkin = nullptr;
                    }
                }
            }
        }
    }

    return true;
}

bool ParseSknFile(const std::filesystem::path& path,
                  std::vector<RuntimeSkinDefinition>& outSkins,
                  std::string& outError) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        outError = "Failed to open .skn file: " + path.string();
        return false;
    }
    std::ostringstream oss;
    oss << file.rdbuf();
    return ParseSknMemory(oss.str(), outSkins, outError);
}

const RuntimeSkinDefinition* FindSkinDefinition(const std::vector<RuntimeSkinDefinition>& skins,
                                                const std::string& skinName) {
    if (skinName.empty()) return nullptr;
    for (const auto& s : skins) {
        if (EqualsIgnoreCase(s.name, skinName)) {
            return &s;
        }
    }
    return nullptr;
}

} // namespace chrome::level
