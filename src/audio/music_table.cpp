#include "audio/music_table.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace chrome::audio {

std::string RuntimeMusicTable::NormalizeKey(std::string_view key) {
    std::string out;
    out.reserve(key.size());
    for (unsigned char c : key) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool RuntimeMusicTable::LoadFromFile(const std::filesystem::path& musicScrPath, std::string& outError) {
    Clear();

    std::ifstream file(musicScrPath, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open Music.scr: " + musicScrPath.string();
        return false;
    }

    std::ostringstream ss;
    // Data/Music.scr is included by LocalizedStrings.scr and uses String(key, path) without !String
    ss << "!String(s, s)\n";
    ss << file.rdbuf();

    script::RuntimeScriptParser parser;
    std::vector<script::RuntimeScriptNode> nodes;
    if (!parser.ParseString(ss.str(), musicScrPath, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("string") && node.params.size() >= 2) {
            const std::string& rawKey = node.params[0].AsString();
            const std::string& rawPath = node.params[1].AsString();
            if (rawKey.empty() || rawPath.empty()) {
                continue;
            }
            const std::string normKey = NormalizeKey(rawKey);
            entries_[normKey] = rawPath;
            orderedEntries_.push_back(MusicEntry{rawKey, rawPath});
        }
    }

    return true;
}

void RuntimeMusicTable::Clear() {
    entries_.clear();
    orderedEntries_.clear();
}

bool RuntimeMusicTable::Contains(std::string_view key) const {
    return entries_.find(NormalizeKey(key)) != entries_.end();
}

std::string RuntimeMusicTable::ResolveMusicKey(std::string_view keyOrPath) const {
    if (keyOrPath.empty()) {
        return {};
    }
    const auto it = entries_.find(NormalizeKey(keyOrPath));
    if (it != entries_.end()) {
        return it->second;
    }
    return std::string(keyOrPath);
}

} // namespace chrome::audio
