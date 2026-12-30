#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::level {

#pragma pack(push, 1)
struct DiskHeightHeader {
    uint32_t width;   // e.g. 513 (2^9 + 1)
    uint32_t height;  // e.g. 513 (2^9 + 1)
};
#pragma pack(pop)
static_assert(sizeof(DiskHeightHeader) == 8);

struct RuntimeHeightMap {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> heights;
    float min_h = 0.0f;
    float max_h = 0.0f;
};

bool LoadHeightMapMemory(const uint8_t* data, size_t size, RuntimeHeightMap& outMap, std::string& outError);
bool LoadHeightMapFile(const std::filesystem::path& path, RuntimeHeightMap& outMap, std::string& outError);

} // namespace chrome::level
