#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chrome::audio {

// Parses Data/Music.scr (String("M00-B11", "Data/Sounds/Music/Ambience/Ambient Loop 02.ogg"))
// and resolves level music keys to .ogg paths (RE-019).
class RuntimeMusicTable {
public:
    bool LoadFromFile(const std::filesystem::path& musicScrPath, std::string& outError);
    void Clear();

    // Resolves a key (e.g. "M00-B11") to its .ogg path; if not found in table,
    // returns keyOrPath unchanged so direct file paths work transparently.
    std::string ResolveMusicKey(std::string_view keyOrPath) const;

    bool Contains(std::string_view key) const;
    size_t EntryCount() const { return entries_.size(); }

private:
    static std::string NormalizeKey(std::string_view key);

    struct MusicEntry {
        std::string key;
        std::string path;
    };

    std::unordered_map<std::string, std::string> entries_;
    std::vector<MusicEntry> orderedEntries_;
};

} // namespace chrome::audio
