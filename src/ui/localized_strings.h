#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chrome::ui {

// x86 / Java counterpart: Text.FromFile / Text.UnloadFromFile / Text.Get
class RuntimeLocalizedStrings {
public:
    bool LoadFromFile(const std::filesystem::path& path, std::string& outError);
    bool UnloadFromFile(const std::filesystem::path& path);
    void Clear();

    // Looks up a key (case-insensitive). Returns the key itself if not found.
    std::string Get(std::string_view key) const;
    bool Contains(std::string_view key) const;

    // Expands &KEY& tokens inside a UI string (e.g. "&SINGLE PLAYER&" -> "SINGLE PLAYER").
    std::string ExpandTokens(std::string_view text) const;

    size_t EntryCount() const { return entries_.size(); }

private:
    static std::string NormalizeKey(std::string_view key);
    static std::string NormalizePathKey(const std::filesystem::path& path);

    std::unordered_map<std::string, std::string> entries_;
    std::unordered_map<std::string, std::vector<std::string>> fileKeys_;
};

} // namespace chrome::ui
