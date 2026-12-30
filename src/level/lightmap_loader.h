#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace chrome::level {

inline constexpr uint32_t kLmapMagic = 0x12FE1001u;

#pragma pack(push, 1)
struct DiskLmapHeader {
    uint32_t object_id; // Matches map object ID (e.g. 1266 for Drzwi_1266.lmap)
    uint32_t magic;     // 0x12FE1001
};
#pragma pack(pop)
static_assert(sizeof(DiskLmapHeader) == 8);

struct RuntimeLightmapSurface {
    uint32_t material_index = 0;
    uint32_t vertex_count = 0;
    uint32_t index_count = 0;
    std::vector<float> positions;          // 3 * vertex_count
    std::vector<float> normals;            // 3 * vertex_count
    std::array<std::vector<float>, 4> uvs; // 2 * vertex_count each
    std::vector<uint16_t> indices;         // index_count
};

struct RuntimeLightmapPatch {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t surface_index = 0;
    std::vector<uint16_t> face_indices;
    std::vector<uint8_t> rgb_pixels; // width * height * 3
};

struct RuntimeLightmapEntity {
    std::string element_name;
    std::vector<RuntimeLightmapSurface> surfaces;
    std::vector<RuntimeLightmapPatch> patches;
};

struct RuntimeLightmapFile {
    uint32_t object_id = 0;
    uint32_t magic = 0;
    size_t bytes_consumed = 0;
    size_t total_bytes = 0;
    std::vector<RuntimeLightmapEntity> entities;
};

bool LoadLightmapMemory(const uint8_t* data, size_t size, RuntimeLightmapFile& outLmap, std::string& outError);
size_t ComputeLightmapPatchCount(const RuntimeLightmapFile& lmap);

} // namespace chrome::level
